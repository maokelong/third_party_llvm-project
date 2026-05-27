//===-- PrebuiltIndexStoreTests.cpp --------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Matchers.h"
#include "TestIndex.h"
#include "index/PrebuiltIndexStore.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

using ::testing::IsEmpty;
using ::testing::SizeIs;

namespace clang {
namespace clangd {
namespace {

SymbolLocation loc(llvm::StringRef URI, uint32_t Line, uint32_t StartColumn,
                   uint32_t EndColumn) {
  SymbolLocation Result;
  Result.FileURI = URI.data();
  Result.Start.setLine(Line);
  Result.Start.setColumn(StartColumn);
  Result.End.setLine(Line);
  Result.End.setColumn(EndColumn);
  return Result;
}

void assertNoError(llvm::Error Err) {
  if (Err)
    FAIL() << llvm::toString(std::move(Err));
}

void expectError(llvm::Error Err) {
  if (!Err) {
    ADD_FAILURE() << "expected an error";
    return;
  }
  llvm::consumeError(std::move(Err));
}

std::string pathInStore(llvm::StringRef StorePath, llvm::StringRef Relative) {
  llvm::SmallString<256> Result(StorePath);
  llvm::sys::path::append(Result, Relative);
  return Result.str().str();
}

void writeManifest(llvm::StringRef StorePath, llvm::StringRef Manifest) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(pathInStore(StorePath, "manifest.json"), EC);
  ASSERT_FALSE(EC) << EC.message();
  OS << Manifest;
}

std::string manifestWithDefinition(llvm::StringRef Path,
                                   llvm::StringRef Encoding) {
  return R"json({
    "format": "clangd-prebuilt-index-store",
    "version": 1,
    "definition": {
      "encoding": ")json" +
         Encoding.str() +
         R"json(",
      "path": ")json" +
         Path.str() +
         R"json("
    },
    "symbols": 3,
    "refs": 0,
    "relations": 0
  })json";
}

std::string manifestWithDefinitionPath(llvm::StringRef Path) {
  return manifestWithDefinition(Path, "clangd-definition-locations-v1");
}

class TempStore {
public:
  TempStore() {
    EXPECT_FALSE(
        llvm::sys::fs::createUniqueDirectory("prebuilt-index-store", Path));
  }

  ~TempStore() { llvm::sys::fs::remove_directories(Path); }

  llvm::StringRef str() const { return Path.str(); }

private:
  llvm::SmallString<256> Path;
};

IndexFileIn sampleIndex() {
  Symbol Target = func("ns::target");
  Target.CanonicalDeclaration = loc("file:///project/target.h", 2, 6, 12);
  Target.Definition = loc("file:///project/target.cc", 7, 5, 11);

  Symbol Base = cls("ns::Base");
  Base.CanonicalDeclaration = loc("file:///project/base.h", 1, 7, 11);
  Base.Definition = loc("file:///project/base.h", 1, 7, 11);

  Symbol Derived = cls("ns::Derived");
  Derived.CanonicalDeclaration = loc("file:///project/derived.h", 3, 7, 14);
  Derived.Definition = loc("file:///project/derived.h", 3, 7, 14);

  SymbolSlab::Builder Symbols;
  Symbols.insert(Target);
  Symbols.insert(Base);
  Symbols.insert(Derived);

  RefSlab::Builder Refs;
  Ref Definition;
  Definition.Kind = RefKind::Definition | RefKind::Spelled;
  Definition.Location = Target.Definition;
  Refs.insert(Target.ID, Definition);

  RelationSlab::Builder Relations;
  Relations.insert(Relation{Base.ID, RelationKind::BaseOf, Derived.ID});

  IndexFileIn Data;
  Data.Symbols = std::move(Symbols).build();
  Data.Refs = std::move(Refs).build();
  Data.Relations = std::move(Relations).build();
  return Data;
}

IndexFileIn sampleIndexWithDeclarationOnlySymbol() {
  IndexFileIn Data = sampleIndex();

  SymbolSlab::Builder Symbols;
  for (const Symbol &S : *Data.Symbols)
    Symbols.insert(S);

  Symbol DeclOnly = func("ns::declOnly");
  DeclOnly.CanonicalDeclaration = loc("file:///project/decl_only.h", 4, 8, 16);
  Symbols.insert(DeclOnly);

  Data.Symbols = std::move(Symbols).build();
  return Data;
}

TEST(PrebuiltIndexStoreTest, LoadsDefinitionLayerForLookupOnly) {
  TempStore Store;
  IndexFileIn Data = sampleIndex();

  SymbolID TargetID = func("ns::target").ID;
  SymbolID BaseID = cls("ns::Base").ID;

  assertNoError(writePrebuiltIndexStore(Store.str(), Data));
  auto Loaded = loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static);
  ASSERT_TRUE(Loaded);

  LookupRequest Lookup;
  Lookup.IDs.insert(TargetID);
  std::vector<Symbol> FoundSymbols;
  Loaded->lookup(Lookup, [&](const Symbol &S) { FoundSymbols.push_back(S); });
  ASSERT_THAT(FoundSymbols, SizeIs(1));
  EXPECT_EQ(llvm::StringRef(FoundSymbols.front().CanonicalDeclaration.FileURI),
            "file:///project/target.h");
  EXPECT_EQ(llvm::StringRef(FoundSymbols.front().Definition.FileURI),
            "file:///project/target.cc");
  EXPECT_EQ(FoundSymbols.front().Definition.Start.line(), 7u);

  RefsRequest RefsReq;
  RefsReq.IDs.insert(TargetID);
  RefsReq.Filter = RefKind::Definition;
  std::vector<Ref> FoundRefs;
  EXPECT_FALSE(
      Loaded->refs(RefsReq, [&](const Ref &R) { FoundRefs.push_back(R); }));
  EXPECT_THAT(FoundRefs, IsEmpty());

  RelationsRequest RelationsReq;
  RelationsReq.Subjects.insert(BaseID);
  RelationsReq.Predicate = RelationKind::BaseOf;
  std::vector<std::string> RelationObjects;
  Loaded->relations(RelationsReq, [&](const SymbolID &, const Symbol &Object) {
    RelationObjects.push_back(getQualifiedName(Object));
  });
  EXPECT_THAT(RelationObjects, IsEmpty());

  FuzzyFindRequest FuzzyReq;
  FuzzyReq.Query = "target";
  FuzzyReq.AnyScope = true;
  std::vector<Symbol> FuzzyMatches;
  EXPECT_FALSE(Loaded->fuzzyFind(
      FuzzyReq, [&](const Symbol &S) { FuzzyMatches.push_back(S); }));
  EXPECT_THAT(FuzzyMatches, IsEmpty());
}

TEST(PrebuiltIndexStoreTest, WritesAndReadsManifestMetadata) {
  TempStore Store;
  assertNoError(writePrebuiltIndexStore(Store.str(), sampleIndex()));

  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  ASSERT_TRUE(bool(Metadata)) << llvm::toString(Metadata.takeError());
  EXPECT_EQ(Metadata->FormatVersion, 1u);
  EXPECT_EQ(Metadata->DefinitionEncoding, "clangd-definition-locations-v1");
  EXPECT_EQ(Metadata->DefinitionPath, "definition/index.def");
  EXPECT_EQ(Metadata->SymbolCount, 3u);
  EXPECT_EQ(Metadata->RefCount, 0u);
  EXPECT_EQ(Metadata->RelationCount, 0u);
  EXPECT_TRUE(
      llvm::sys::fs::exists(pathInStore(Store.str(), "definition/index.def")));
  EXPECT_FALSE(
      llvm::sys::fs::exists(pathInStore(Store.str(), "definition/index.riff")));
}

TEST(PrebuiltIndexStoreTest, WritesOnlySymbolsWithDefinitions) {
  TempStore Store;
  IndexFileIn Data = sampleIndexWithDeclarationOnlySymbol();
  SymbolID DeclOnlyID = func("ns::declOnly").ID;

  assertNoError(writePrebuiltIndexStore(Store.str(), Data));

  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  ASSERT_TRUE(bool(Metadata)) << llvm::toString(Metadata.takeError());
  EXPECT_EQ(Metadata->SymbolCount, 3u);

  auto Loaded = loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static);
  ASSERT_TRUE(Loaded);

  LookupRequest Lookup;
  Lookup.IDs.insert(DeclOnlyID);
  std::vector<Symbol> FoundSymbols;
  Loaded->lookup(Lookup, [&](const Symbol &S) { FoundSymbols.push_back(S); });
  EXPECT_THAT(FoundSymbols, IsEmpty());
}

TEST(PrebuiltIndexStoreTest, MissingManifestIsRejected) {
  TempStore Store;
  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  EXPECT_ERROR(Metadata);
  EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
}

TEST(PrebuiltIndexStoreTest, RejectsInvalidWriteInputs) {
  expectError(writePrebuiltIndexStore("", sampleIndex()));

  TempStore Store;
  IndexFileIn MissingSymbols = sampleIndex();
  MissingSymbols.Symbols.reset();
  expectError(writePrebuiltIndexStore(Store.str(), MissingSymbols));

  IndexFileIn MissingRefs = sampleIndex();
  MissingRefs.Refs.reset();
  assertNoError(writePrebuiltIndexStore(Store.str(), MissingRefs));

  IndexFileIn MissingRelations = sampleIndex();
  MissingRelations.Relations.reset();
  assertNoError(writePrebuiltIndexStore(Store.str(), MissingRelations));
}

TEST(PrebuiltIndexStoreTest, RejectsUnexpectedDefinitionPaths) {
  const char *Paths[] = {
      "/tmp/index.def",
      "../definition/index.def",
      "definition/index.riff",
      "other/index.def",
  };
  for (llvm::StringRef Path : Paths) {
    TempStore Store;
    writeManifest(Store.str(), manifestWithDefinitionPath(Path));
    auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
    EXPECT_ERROR(Metadata);
  }
}

TEST(PrebuiltIndexStoreTest, RejectsUnsupportedDefinitionEncoding) {
  TempStore Store;
  writeManifest(Store.str(), manifestWithDefinition("definition/index.def",
                                                    "riff-index-file-v17"));
  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  EXPECT_ERROR(Metadata);
}

TEST(PrebuiltIndexStoreTest, RejectsInvalidManifestCounts) {
  const char *Manifests[] = {
      R"json({
        "format": "clangd-prebuilt-index-store",
        "version": 1,
        "definition": {
          "encoding": "clangd-definition-locations-v1",
          "path": "definition/index.def"
        },
        "refs": 1,
        "relations": 1
      })json",
      R"json({
        "format": "clangd-prebuilt-index-store",
        "version": 1,
        "definition": {
          "encoding": "clangd-definition-locations-v1",
          "path": "definition/index.def"
        },
        "symbols": 3,
        "refs": -1,
        "relations": 1
      })json",
      R"json({
        "format": "clangd-prebuilt-index-store",
        "version": 1,
        "definition": {
          "encoding": "clangd-definition-locations-v1",
          "path": "definition/index.def"
        },
        "symbols": 3,
        "refs": 1,
        "relations": "many"
      })json",
  };
  for (llvm::StringRef Manifest : Manifests) {
    TempStore Store;
    writeManifest(Store.str(), Manifest);
    auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
    EXPECT_ERROR(Metadata);
  }
}

TEST(PrebuiltIndexStoreTest, RejectsUnsupportedNonzeroDefinitionCounts) {
  const char *Manifests[] = {
      R"json({
        "format": "clangd-prebuilt-index-store",
        "version": 1,
        "definition": {
          "encoding": "clangd-definition-locations-v1",
          "path": "definition/index.def"
        },
        "symbols": 3,
        "refs": 1,
        "relations": 0
      })json",
      R"json({
        "format": "clangd-prebuilt-index-store",
        "version": 1,
        "definition": {
          "encoding": "clangd-definition-locations-v1",
          "path": "definition/index.def"
        },
        "symbols": 3,
        "refs": 0,
        "relations": 1
      })json",
  };
  for (llvm::StringRef Manifest : Manifests) {
    TempStore Store;
    writeManifest(Store.str(), Manifest);
    auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
    EXPECT_ERROR(Metadata);
    EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
  }
}

TEST(PrebuiltIndexStoreTest, LoadRejectsManifestPayloadSymbolCountMismatch) {
  TempStore Store;
  assertNoError(writePrebuiltIndexStore(Store.str(), sampleIndex()));
  writeManifest(Store.str(), R"json({
    "format": "clangd-prebuilt-index-store",
    "version": 1,
    "definition": {
      "encoding": "clangd-definition-locations-v1",
      "path": "definition/index.def"
    },
    "symbols": 2,
    "refs": 0,
    "relations": 0
  })json");

  EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
}

TEST(PrebuiltIndexStoreTest, LoadReturnsNullForMissingDefinitionPayload) {
  TempStore Store;
  writeManifest(Store.str(),
                manifestWithDefinitionPath("definition/index.def"));
  EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
}

TEST(PrebuiltIndexStoreTest, LoadRejectsCorruptDefinitionPayload) {
  TempStore Store;
  assertNoError(writePrebuiltIndexStore(Store.str(), sampleIndex()));

  std::error_code EC;
  llvm::raw_fd_ostream OS(pathInStore(Store.str(), "definition/index.def"), EC);
  ASSERT_FALSE(EC) << EC.message();
  OS << "not a compact definition payload";
  OS.close();

  EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
}

TEST(PrebuiltIndexStoreTest, FailedRewriteRemovesExistingManifest) {
  TempStore Store;
  assertNoError(writePrebuiltIndexStore(Store.str(), sampleIndex()));

  EXPECT_FALSE(
      llvm::sys::fs::remove(pathInStore(Store.str(), "definition/index.def")));
  EXPECT_FALSE(llvm::sys::fs::create_directory(
      pathInStore(Store.str(), "definition/index.def")));

  expectError(writePrebuiltIndexStore(Store.str(), sampleIndex()));
  EXPECT_FALSE(
      llvm::sys::fs::exists(pathInStore(Store.str(), "manifest.json")));
}

} // namespace
} // namespace clangd
} // namespace clang
