//===--- PrebuiltIndexStore.cpp ---------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "index/PrebuiltIndexStore.h"
#include "support/Logger.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace clang {
namespace clangd {
namespace {

constexpr unsigned StoreFormatVersion = 1;
constexpr llvm::StringLiteral StoreFormatName("clangd-prebuilt-index-store");
constexpr llvm::StringLiteral
    DefinitionEncoding("clangd-definition-locations-v1");
constexpr llvm::StringLiteral DefinitionRelativePath("definition/index.def");
constexpr llvm::StringLiteral DefinitionPayloadMagic("CLNGDDEF");
constexpr uint32_t DefinitionPayloadVersion = 1;
constexpr uint64_t DefinitionRecordSize =
    SymbolID::RawSize + 6 * sizeof(uint32_t);

llvm::Error storeError(llvm::Twine Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Message);
}

std::string pathInStore(llvm::StringRef StorePath, llvm::StringRef Relative) {
  llvm::SmallString<256> Result(StorePath);
  llvm::sys::path::append(Result, Relative);
  return Result.str().str();
}

void write32(uint32_t Value, llvm::raw_ostream &OS) {
  char Buffer[sizeof(Value)];
  llvm::support::endian::write32le(Buffer, Value);
  OS.write(Buffer, sizeof(Buffer));
}

void write64(uint64_t Value, llvm::raw_ostream &OS) {
  char Buffer[sizeof(Value)];
  llvm::support::endian::write64le(Buffer, Value);
  OS.write(Buffer, sizeof(Buffer));
}

class DefinitionPayloadReader {
public:
  explicit DefinitionPayloadReader(llvm::StringRef Data) : Rest(Data) {}

  bool err() const { return Err; }
  bool empty() const { return Rest.empty(); }
  uint64_t remaining() const { return Rest.size(); }

  llvm::StringRef consume(size_t Size) {
    if (Size > Rest.size()) {
      Err = true;
      return "";
    }
    llvm::StringRef Result = Rest.take_front(Size);
    Rest = Rest.drop_front(Size);
    return Result;
  }

  uint32_t consume32() {
    llvm::StringRef Bytes = consume(sizeof(uint32_t));
    if (Err)
      return 0;
    return llvm::support::endian::read32le(Bytes.data());
  }

  uint64_t consume64() {
    llvm::StringRef Bytes = consume(sizeof(uint64_t));
    if (Err)
      return 0;
    return llvm::support::endian::read64le(Bytes.data());
  }

private:
  llvm::StringRef Rest;
  bool Err = false;
};

SymbolLocation::Position positionFromRep(uint32_t Rep) {
  SymbolLocation::Position Result;
  Result.setLine(Rep >> SymbolLocation::Position::ColumnBits);
  Result.setColumn(Rep & SymbolLocation::Position::MaxColumn);
  return Result;
}

llvm::Expected<SymbolLocation>
readLocation(DefinitionPayloadReader &Reader,
             llvm::ArrayRef<std::string> FileURIs) {
  uint32_t FileURIIndex = Reader.consume32();
  uint32_t Start = Reader.consume32();
  uint32_t End = Reader.consume32();
  if (Reader.err())
    return storeError("prebuilt index store definition payload is truncated");
  if (FileURIIndex >= FileURIs.size())
    return storeError(
        "prebuilt index store definition payload has an invalid URI index");

  SymbolLocation Result;
  Result.FileURI = FileURIs[FileURIIndex].c_str();
  Result.Start = positionFromRep(Start);
  Result.End = positionFromRep(End);
  return Result;
}

struct DefinitionPayloadData {
  std::vector<const Symbol *> Symbols;
  std::vector<std::string> FileURIs;
  llvm::StringMap<uint32_t> FileURIIndexes;

  llvm::Error internFileURI(llvm::StringRef FileURI) {
    if (FileURI.size() > std::numeric_limits<uint32_t>::max())
      return storeError("prebuilt index store definition URI is too large");
    if (FileURIIndexes.find(FileURI) != FileURIIndexes.end())
      return llvm::Error::success();
    if (FileURIs.size() == std::numeric_limits<uint32_t>::max())
      return storeError("prebuilt index store definition URI table is too "
                        "large");
    uint32_t Index = FileURIs.size();
    FileURIIndexes.try_emplace(FileURI, Index);
    FileURIs.push_back(FileURI.str());
    return llvm::Error::success();
  }

  uint32_t fileURIIndex(const char *FileURI) const {
    auto It = FileURIIndexes.find(FileURI ? llvm::StringRef(FileURI) : "");
    assert(It != FileURIIndexes.end());
    return It->second;
  }
};

llvm::Expected<DefinitionPayloadData>
collectDefinitionPayloadData(const SymbolSlab &Symbols) {
  DefinitionPayloadData Result;
  if (auto Err = Result.internFileURI(""))
    return std::move(Err);

  for (const Symbol &S : Symbols) {
    if (!S.Definition)
      continue;
    Result.Symbols.push_back(&S);
    if (auto Err = Result.internFileURI(S.CanonicalDeclaration.FileURI))
      return std::move(Err);
    if (auto Err = Result.internFileURI(S.Definition.FileURI))
      return std::move(Err);
  }
  return std::move(Result);
}

void writeLocation(const SymbolLocation &Location,
                   const DefinitionPayloadData &Data, llvm::raw_ostream &OS) {
  write32(Data.fileURIIndex(Location.FileURI), OS);
  write32(Location.Start.rep(), OS);
  write32(Location.End.rep(), OS);
}

void writeDefinitionPayload(const DefinitionPayloadData &Data,
                            llvm::raw_ostream &OS) {
  OS << DefinitionPayloadMagic;
  write32(DefinitionPayloadVersion, OS);
  write64(Data.Symbols.size(), OS);
  write32(Data.FileURIs.size(), OS);

  for (llvm::StringRef FileURI : Data.FileURIs) {
    write32(FileURI.size(), OS);
    OS << FileURI;
  }

  for (const Symbol *S : Data.Symbols) {
    OS << S->ID.raw();
    writeLocation(S->CanonicalDeclaration, Data, OS);
    writeLocation(S->Definition, Data, OS);
  }
}

llvm::Expected<SymbolSlab> readDefinitionPayload(llvm::StringRef Data,
                                                 SymbolOrigin Origin,
                                                 uint64_t ExpectedSymbols) {
  DefinitionPayloadReader Reader(Data);
  if (Reader.consume(DefinitionPayloadMagic.size()) != DefinitionPayloadMagic)
    return storeError("prebuilt index store definition payload has an invalid "
                      "magic");

  uint32_t Version = Reader.consume32();
  if (Reader.err())
    return storeError("prebuilt index store definition payload is truncated");
  if (Version != DefinitionPayloadVersion)
    return storeError("prebuilt index store definition payload has an "
                      "unsupported version");

  uint64_t PayloadSymbols = Reader.consume64();
  if (Reader.err())
    return storeError("prebuilt index store definition payload is truncated");
  if (PayloadSymbols != ExpectedSymbols)
    return storeError(
        llvm::formatv("prebuilt index store definition payload symbol count "
                      "mismatch: manifest has {0}, payload has {1}",
                      ExpectedSymbols, PayloadSymbols));

  uint32_t FileURICount = Reader.consume32();
  if (Reader.err())
    return storeError("prebuilt index store definition payload is truncated");
  if (FileURICount == 0)
    return storeError(
        "prebuilt index store definition payload has no URI table");
  if (FileURICount > Reader.remaining() / sizeof(uint32_t))
    return storeError("prebuilt index store definition payload URI table is "
                      "truncated");

  std::vector<std::string> FileURIs;
  FileURIs.reserve(FileURICount);
  for (uint32_t I = 0; I < FileURICount; ++I) {
    uint32_t Size = Reader.consume32();
    llvm::StringRef FileURI = Reader.consume(Size);
    if (Reader.err())
      return storeError("prebuilt index store definition payload URI table is "
                        "truncated");
    FileURIs.push_back(FileURI.str());
  }
  if (!FileURIs.front().empty())
    return storeError(
        "prebuilt index store definition payload has an invalid URI table");

  if (PayloadSymbols > Reader.remaining() / DefinitionRecordSize)
    return storeError(
        "prebuilt index store definition payload records are truncated");

  SymbolSlab::Builder Symbols;
  for (uint64_t I = 0; I < PayloadSymbols; ++I) {
    Symbol S;
    S.ID = SymbolID::fromRaw(Reader.consume(SymbolID::RawSize));
    auto Declaration = readLocation(Reader, FileURIs);
    if (!Declaration)
      return Declaration.takeError();
    auto Definition = readLocation(Reader, FileURIs);
    if (!Definition)
      return Definition.takeError();
    if (!*Definition)
      return storeError("prebuilt index store definition payload contains a "
                        "symbol without a definition");

    S.CanonicalDeclaration = *Declaration;
    S.Definition = *Definition;
    S.Origin = Origin;
    Symbols.insert(S);
  }
  if (Reader.err())
    return storeError("prebuilt index store definition payload is truncated");
  if (!Reader.empty())
    return storeError(
        "prebuilt index store definition payload has trailing data");

  SymbolSlab Slab = std::move(Symbols).build();
  if (Slab.size() != ExpectedSymbols)
    return storeError(
        llvm::formatv("prebuilt index store definition payload symbol count "
                      "mismatch after deduplication: manifest has {0}, "
                      "payload has {1}",
                      ExpectedSymbols, Slab.size()));
  return Slab;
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

  auto Symbols = readDefinitionPayload(Buffer->get()->getBuffer(), Origin,
                                       ExpectedSymbols);
  if (!Symbols) {
    elog("Bad definition-ready index file: {0}", Symbols.takeError());
    return nullptr;
  }

  auto SymbolCount = Symbols->size();
  auto Index = std::make_unique<DefinitionOnlyIndex>(std::move(*Symbols));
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

  auto PayloadData = collectDefinitionPayloadData(*Data.Symbols);
  if (!PayloadData)
    return PayloadData.takeError();

  auto DefinitionPath = pathInStore(StorePath, DefinitionRelativePath);
  if (auto Err = llvm::writeFileAtomically(
          DefinitionPath + ".tmp.%%%%%%%%", DefinitionPath,
          [&PayloadData](llvm::raw_ostream &OS) {
            writeDefinitionPayload(*PayloadData, OS);
            return llvm::Error::success();
          }))
    return Err;

  return llvm::writeFileAtomically(ManifestPath + ".tmp.%%%%%%%%", ManifestPath,
                                   manifestText(PayloadData->Symbols.size()));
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
