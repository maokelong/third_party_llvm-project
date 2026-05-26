//===--- PrebuiltIndexStore.cpp ---------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "index/PrebuiltIndexStore.h"
#include "support/Logger.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include <utility>

namespace clang {
namespace clangd {
namespace {

constexpr unsigned StoreFormatVersion = 1;
constexpr llvm::StringLiteral StoreFormatName("clangd-prebuilt-index-store");
constexpr llvm::StringLiteral DefinitionEncoding("riff-index-file-v17");
constexpr llvm::StringLiteral DefinitionRelativePath("definition/index.riff");

llvm::Error storeError(llvm::Twine Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Message);
}

std::string pathInStore(llvm::StringRef StorePath, llvm::StringRef Relative) {
  llvm::SmallString<256> Result(StorePath);
  llvm::sys::path::append(Result, Relative);
  return Result.str().str();
}

llvm::Expected<uint64_t> getCount(const llvm::json::Object &Manifest,
                                  llvm::StringRef Field) {
  auto *Value = Manifest.get(Field);
  if (!Value)
    return storeError(llvm::Twine("prebuilt index store manifest is missing ") +
                      Field + " count");
  auto Count = Value->getAsUINT64();
  if (!Count)
    return storeError(
        llvm::Twine("prebuilt index store manifest has invalid ") + Field +
        " count");
  return *Count;
}

llvm::Expected<llvm::json::Object> readManifest(llvm::StringRef StorePath) {
  auto ManifestPath = pathInStore(StorePath, "manifest.json");
  auto Buffer = llvm::MemoryBuffer::getFile(ManifestPath);
  if (!Buffer)
    return llvm::errorCodeToError(Buffer.getError());

  auto Parsed = llvm::json::parse(Buffer->get()->getBuffer());
  if (!Parsed)
    return Parsed.takeError();

  auto *Object = Parsed->getAsObject();
  if (!Object)
    return storeError("prebuilt index store manifest must be a JSON object");
  return std::move(*Object);
}

class DefinitionOnlyIndex : public SymbolIndex {
public:
  explicit DefinitionOnlyIndex(SymbolSlab Symbols)
      : Symbols(std::move(Symbols)) {}

  bool fuzzyFind(const FuzzyFindRequest &,
                 llvm::function_ref<void(const Symbol &)>) const override {
    return false;
  }

  void
  lookup(const LookupRequest &Req,
         llvm::function_ref<void(const Symbol &)> Callback) const override {
    for (const SymbolID &ID : Req.IDs) {
      auto It = Symbols.find(ID);
      if (It != Symbols.end())
        Callback(*It);
    }
  }

  bool refs(const RefsRequest &,
            llvm::function_ref<void(const Ref &)>) const override {
    return false;
  }

  void relations(const RelationsRequest &,
                 llvm::function_ref<void(const SymbolID &, const Symbol &)>)
      const override {}

  IndexedFiles indexedFiles() const override {
    return [](llvm::StringRef) { return IndexContents::None; };
  }

  size_t estimateMemoryUsage() const override { return Symbols.bytes(); }

private:
  SymbolSlab Symbols;
};

llvm::Expected<PrebuiltIndexStoreMetadata>
metadataFromManifest(llvm::json::Object Manifest) {
  auto Format = Manifest.getString("format");
  if (!Format || *Format != StoreFormatName)
    return storeError("prebuilt index store manifest has an unknown format");

  auto Version = Manifest.getInteger("version");
  if (!Version || *Version != StoreFormatVersion)
    return storeError(
        "prebuilt index store manifest has an unsupported version");

  auto *Definition = Manifest.getObject("definition");
  if (!Definition)
    return storeError(
        "prebuilt index store manifest is missing definition data");

  auto Encoding = Definition->getString("encoding");
  if (!Encoding || *Encoding != DefinitionEncoding)
    return storeError(
        "prebuilt index store definition encoding is unsupported");

  auto Path = Definition->getString("path");
  if (!Path || *Path != DefinitionRelativePath)
    return storeError("prebuilt index store definition path is unsupported");

  auto SymbolCount = getCount(Manifest, "symbols");
  if (!SymbolCount)
    return SymbolCount.takeError();
  auto RefCount = getCount(Manifest, "refs");
  if (!RefCount)
    return RefCount.takeError();
  auto RelationCount = getCount(Manifest, "relations");
  if (!RelationCount)
    return RelationCount.takeError();
  if (*RefCount != 0 || *RelationCount != 0)
    return storeError(
        "prebuilt index store definition layer must not contain refs or "
        "relations");

  PrebuiltIndexStoreMetadata Result;
  Result.FormatVersion = *Version;
  Result.DefinitionEncoding = Encoding->str();
  Result.DefinitionPath = Path->str();
  Result.SymbolCount = *SymbolCount;
  Result.RefCount = *RefCount;
  Result.RelationCount = *RelationCount;
  return Result;
}

std::string manifestText(uint64_t SymbolCount) {
  llvm::json::Object Manifest{
      {"format", StoreFormatName},
      {"version", StoreFormatVersion},
      {"definition",
       llvm::json::Object{
           {"encoding", DefinitionEncoding},
           {"path", DefinitionRelativePath},
       }},
      {"symbols", SymbolCount},
      {"refs", 0},
      {"relations", 0},
  };

  std::string Text;
  llvm::raw_string_ostream OS(Text);
  OS << llvm::formatv("{0:2}", llvm::json::Value(std::move(Manifest)));
  OS << '\n';
  return OS.str();
}

std::unique_ptr<SymbolIndex> loadDefinitionOnlyIndex(llvm::StringRef Path,
                                                     SymbolOrigin Origin,
                                                     uint64_t ExpectedSymbols) {
  auto Buffer = llvm::MemoryBuffer::getFile(Path);
  if (!Buffer) {
    elog("Can't open {0}: {1}", Path, Buffer.getError().message());
    return nullptr;
  }

  auto Parsed = readIndexFile(Buffer->get()->getBuffer(), Origin);
  if (!Parsed) {
    elog("Bad definition-ready index file: {0}", Parsed.takeError());
    return nullptr;
  }
  if (!Parsed->Symbols) {
    elog("Definition-ready index file has no symbols: {0}", Path);
    return nullptr;
  }
  if (Parsed->Symbols->size() != ExpectedSymbols) {
    elog("Definition-ready index symbol count mismatch in {0}: manifest has "
         "{1}, payload has {2}",
         Path, ExpectedSymbols, Parsed->Symbols->size());
    return nullptr;
  }

  auto SymbolCount = Parsed->Symbols->size();
  auto Index =
      std::make_unique<DefinitionOnlyIndex>(std::move(*Parsed->Symbols));
  vlog("Loaded lookup-only index from {0} with estimated memory usage {1} "
       "bytes\n  - number of symbols: {2}",
       Path, Index->estimateMemoryUsage(), SymbolCount);
  return Index;
}

} // namespace

llvm::Error writePrebuiltIndexStore(llvm::StringRef StorePath,
                                    const IndexFileIn &Data) {
  if (StorePath.empty())
    return storeError("prebuilt index store path is empty");
  if (!Data.Symbols)
    return storeError("prebuilt index store requires symbols");

  if (auto EC = llvm::sys::fs::create_directories(StorePath))
    return llvm::errorCodeToError(EC);
  if (auto EC = llvm::sys::fs::create_directories(
          pathInStore(StorePath, "definition")))
    return llvm::errorCodeToError(EC);

  auto ManifestPath = pathInStore(StorePath, "manifest.json");
  if (auto EC = llvm::sys::fs::remove(ManifestPath))
    return llvm::errorCodeToError(EC);

  IndexFileOut Out;
  Out.Symbols = Data.Symbols.getPointer();
  Out.Format = IndexFileFormat::RIFF;

  auto DefinitionPath = pathInStore(StorePath, DefinitionRelativePath);
  if (auto Err = llvm::writeFileAtomically(DefinitionPath + ".tmp.%%%%%%%%",
                                           DefinitionPath,
                                           [&Out](llvm::raw_ostream &OS) {
                                             OS << Out;
                                             return llvm::Error::success();
                                           }))
    return Err;

  return llvm::writeFileAtomically(ManifestPath + ".tmp.%%%%%%%%", ManifestPath,
                                   manifestText(Data.Symbols->size()));
}

llvm::Expected<PrebuiltIndexStoreMetadata>
readPrebuiltIndexStoreMetadata(llvm::StringRef StorePath) {
  auto Manifest = readManifest(StorePath);
  if (!Manifest)
    return Manifest.takeError();
  return metadataFromManifest(std::move(*Manifest));
}

std::unique_ptr<SymbolIndex> loadPrebuiltIndexStore(llvm::StringRef StorePath,
                                                    SymbolOrigin Origin) {
  auto Metadata = readPrebuiltIndexStoreMetadata(StorePath);
  if (!Metadata) {
    elog("Failed to read prebuilt index store {0}: {1}", StorePath,
         Metadata.takeError());
    return nullptr;
  }

  auto DefinitionPath = pathInStore(StorePath, Metadata->DefinitionPath);
  auto Index =
      loadDefinitionOnlyIndex(DefinitionPath, Origin, Metadata->SymbolCount);
  if (!Index) {
    elog("Failed to load definition-ready index from prebuilt index store {0}",
         StorePath);
    return nullptr;
  }

  vlog("Loaded prebuilt index store {0}: symbols={1}, refs={2}, relations={3}",
       StorePath, Metadata->SymbolCount, Metadata->RefCount,
       Metadata->RelationCount);
  return Index;
}

} // namespace clangd
} // namespace clang
