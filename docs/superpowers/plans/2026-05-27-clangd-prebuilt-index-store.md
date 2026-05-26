# Clangd Prebuilt Index Store First Phase Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a first-phase Prebuilt Index Store workflow where `clangd-indexer` produces a directory store and local `clangd` loads the definition-ready layer synchronously, so go-to-definition can return implementation locations without waiting for Dex construction.

**Architecture:** Add a small `index/PrebuiltIndexStore` API in `clangDaemon`, backed initially by a store manifest plus a definition RIFF payload loaded as `MemIndex` with Dex disabled. Wire the same API into `clangd-indexer --index-store=<dir>` and `clangd --index-store=<dir>`, then validate the OpenHarmony `Schedule` lookup before increasing sample size. `clangd-index-server` remains out of scope for this phase.

**Tech Stack:** C++17, LLVM support libraries, clangd index slabs, clangd `MemIndex`, LLVM lit, clangd unit tests, Ninja/CMake.

---

## File Structure

- Create `clang-tools-extra/clangd/index/PrebuiltIndexStore.h`
  - Public store API used by `clangd`, `clangd-indexer`, and tests.
  - Owns the first-phase store contract: manifest validation, definition payload path, and synchronous load into a `SymbolIndex`.

- Create `clang-tools-extra/clangd/index/PrebuiltIndexStore.cpp`
  - Writes `manifest.json` last.
  - Writes `definition/index.riff` atomically using existing `IndexFileOut`.
  - Reads and validates `manifest.json`.
  - Loads `definition/index.riff` with `UseDex=false`, returning a `MemIndex`.

- Create `clang-tools-extra/clangd/unittests/PrebuiltIndexStoreTests.cpp`
  - Round-trip unit tests for lookup, refs, relations, manifest metadata, and corrupt or missing store behavior.

- Modify `clang-tools-extra/clangd/CMakeLists.txt`
  - Add `index/PrebuiltIndexStore.cpp` to `clangDaemon`.

- Modify `clang-tools-extra/clangd/unittests/CMakeLists.txt`
  - Add `PrebuiltIndexStoreTests.cpp` to `ClangdTests`.

- Modify `clang-tools-extra/clangd/indexer/IndexerMain.cpp`
  - Add `--index-store=<dir>`.
  - When set, write the store directory instead of streaming an old monolithic index to stdout.

- Modify `clang-tools-extra/clangd/Config.h`
  - Add `Store` as an external index kind and update comments.

- Modify `clang-tools-extra/clangd/tool/ClangdMain.cpp`
  - Add `--index-store=<dir>`.
  - Reject incompatible index source combinations.
  - Load store synchronously in `loadExternalIndex()`.

- Create `clang-tools-extra/clangd/test/index-store.test`
  - Lit regression using a tiny project where the declaration is in a header and the definition is in a `.cpp`.
  - Verifies `clangd --index-store` returns the `.cpp` definition.

- Use local validation artifacts outside the repo for OpenHarmony scale tests:
  - `/tmp/ohos.clangd-store`
  - `/tmp/clangd-index-store-validation/`
  - `/tmp/clangd-index-store-results.tsv`

---

## Build Setup

Use a separate build directory for this worktree because existing build outputs may point at the original checkout.
All Ninja commands in this plan should be run with the grpc-tools runtime library path:

```bash
export LD_LIBRARY_PATH=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/lib/x86_64-linux-gnu:${LD_LIBRARY_PATH}
```

- [ ] **Step 1: Configure the worktree build**

Run:

```bash
PATH=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/bin:$PATH \
/home/mkl/llvm-ohos/master/prebuilts/cmake/linux-x86/bin/cmake \
  -S /home/mkl/.config/superpowers/worktrees/llvm-project/clangd-index-load-redesign/llvm \
  -B /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_ENABLE_PROJECTS="clang;clang-tools-extra" \
  -DLLVM_TARGETS_TO_BUILD="X86;ARM;AArch64" \
  -DLLVM_ENABLE_ASSERTIONS=OFF \
  -DCLANGD_ENABLE_REMOTE=ON \
  -DPROTOC=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/bin/protoc \
  -DGRPC_CPP_PLUGIN=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/bin/grpc_cpp_plugin \
  -DCMAKE_LIBRARY_PATH=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/lib/x86_64-linux-gnu \
  -DCMAKE_INCLUDE_PATH=/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/include \
  -DCMAKE_C_COMPILER=/home/mkl/llvm-ohos/master/prebuilts/clang/ohos/linux-x86_64/llvm/bin/clang \
  -DCMAKE_CXX_COMPILER=/home/mkl/llvm-ohos/master/prebuilts/clang/ohos/linux-x86_64/llvm/bin/clang++ \
  -DCMAKE_C_FLAGS="--sysroot=/home/mkl/llvm-ohos/master/host-sysroot -fstack-protector-strong" \
  -DCMAKE_CXX_FLAGS="--sysroot=/home/mkl/llvm-ohos/master/host-sysroot -fstack-protector-strong -I/home/mkl/llvm-ohos/master/host-sysroot/usr/include/c++/11 -I/home/mkl/llvm-ohos/master/host-sysroot/usr/include/x86_64-linux-gnu/c++/11 -I/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/include" \
  -DCMAKE_EXE_LINKER_FLAGS="--sysroot=/home/mkl/llvm-ohos/master/host-sysroot -fuse-ld=lld --rtlib=compiler-rt -L/home/mkl/llvm-ohos/master/host-sysroot/usr/lib/gcc/x86_64-linux-gnu/11 -L/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/lib/x86_64-linux-gnu -Wl,-rpath,\$ORIGIN/../lib -Wl,-rpath-link,/home/mkl/llvm-ohos/master/local-debs/grpc-tools/root/usr/lib/x86_64-linux-gnu -Wl,--disable-new-dtags -Wl,-z,relro,-z,now -pie -Wl,-z,noexecstack" \
  -DCMAKE_MAKE_PROGRAM=/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja
```

Expected: CMake configures successfully and writes build files to `/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign`.

- [ ] **Step 2: Build existing targets before changes**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  clangd clangd-indexer ClangdTests
```

Expected: existing targets build successfully before implementation begins.

- [ ] **Step 3: Commit no-op baseline only if CMake files changed**

Run:

```bash
git status --short
```

Expected: no source changes from build setup.

---

### Task 1: Add Failing Store Unit Tests

**Files:**
- Create: `clang-tools-extra/clangd/unittests/PrebuiltIndexStoreTests.cpp`
- Modify: `clang-tools-extra/clangd/unittests/CMakeLists.txt`

- [ ] **Step 1: Add the test source to CMake**

Modify `clang-tools-extra/clangd/unittests/CMakeLists.txt` by inserting `PrebuiltIndexStoreTests.cpp` after `PreambleTests.cpp`:

```cmake
  PreambleTests.cpp
  PrebuiltIndexStoreTests.cpp
  PrintASTTests.cpp
```

- [ ] **Step 2: Write failing round-trip tests**

Create `clang-tools-extra/clangd/unittests/PrebuiltIndexStoreTests.cpp`:

```cpp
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
#include "gmock/gmock.h"
#include "gtest/gtest.h"

using ::testing::ElementsAre;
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

class TempStore {
public:
  TempStore() {
    EXPECT_FALSE(llvm::sys::fs::createUniqueDirectory("prebuilt-index-store",
                                                      Path));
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

TEST(PrebuiltIndexStoreTest, RoundTripLookupRefsAndRelations) {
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
  EXPECT_FALSE(Loaded->refs(RefsReq, [&](const Ref &R) {
    FoundRefs.push_back(R);
  }));
  ASSERT_THAT(FoundRefs, SizeIs(1));
  EXPECT_EQ(llvm::StringRef(FoundRefs.front().Location.FileURI),
            "file:///project/target.cc");

  RelationsRequest RelationsReq;
  RelationsReq.Subjects.insert(BaseID);
  RelationsReq.Predicate = RelationKind::BaseOf;
  std::vector<std::string> RelationObjects;
  Loaded->relations(RelationsReq, [&](const SymbolID &, const Symbol &Object) {
    RelationObjects.push_back(getQualifiedName(Object));
  });
  EXPECT_THAT(RelationObjects, ElementsAre("ns::Derived"));
}

TEST(PrebuiltIndexStoreTest, WritesAndReadsManifestMetadata) {
  TempStore Store;
  assertNoError(writePrebuiltIndexStore(Store.str(), sampleIndex()));

  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  ASSERT_TRUE(bool(Metadata)) << llvm::toString(Metadata.takeError());
  EXPECT_EQ(Metadata->FormatVersion, 1u);
  EXPECT_EQ(Metadata->DefinitionEncoding, "riff-index-file-v17");
  EXPECT_EQ(Metadata->SymbolCount, 3u);
  EXPECT_EQ(Metadata->RefCount, 1u);
  EXPECT_EQ(Metadata->RelationCount, 1u);
}

TEST(PrebuiltIndexStoreTest, MissingManifestIsRejected) {
  TempStore Store;
  auto Metadata = readPrebuiltIndexStoreMetadata(Store.str());
  EXPECT_ERROR(Metadata);
  EXPECT_FALSE(loadPrebuiltIndexStore(Store.str(), SymbolOrigin::Static));
}

} // namespace
} // namespace clangd
} // namespace clang
```

- [ ] **Step 3: Run the new test and confirm it fails to compile**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  ClangdTests
```

Expected: build fails because `index/PrebuiltIndexStore.h` does not exist.

- [ ] **Step 4: Commit the failing test**

Run:

```bash
git add clang-tools-extra/clangd/unittests/CMakeLists.txt \
        clang-tools-extra/clangd/unittests/PrebuiltIndexStoreTests.cpp
git commit -m "test: add prebuilt index store unit coverage"
```

Expected: commit succeeds with only test/CMake changes.

---

### Task 2: Implement Prebuilt Index Store API

**Files:**
- Create: `clang-tools-extra/clangd/index/PrebuiltIndexStore.h`
- Create: `clang-tools-extra/clangd/index/PrebuiltIndexStore.cpp`
- Modify: `clang-tools-extra/clangd/CMakeLists.txt`

- [ ] **Step 1: Add the implementation file to clangDaemon**

Modify `clang-tools-extra/clangd/CMakeLists.txt` by inserting `index/PrebuiltIndexStore.cpp` after `index/MemIndex.cpp`:

```cmake
  index/MemIndex.cpp
  index/PrebuiltIndexStore.cpp
  index/Merge.cpp
```

- [ ] **Step 2: Add the public header**

Create `clang-tools-extra/clangd/index/PrebuiltIndexStore.h`:

```cpp
//===--- PrebuiltIndexStore.h -----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_TOOLS_EXTRA_CLANGD_INDEX_PREBUILTINDEXSTORE_H
#define LLVM_CLANG_TOOLS_EXTRA_CLANGD_INDEX_PREBUILTINDEXSTORE_H

#include "index/Index.h"
#include "index/Serialization.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include <cstdint>
#include <memory>
#include <string>

namespace clang {
namespace clangd {

struct PrebuiltIndexStoreMetadata {
  unsigned FormatVersion = 0;
  std::string DefinitionEncoding;
  std::string DefinitionPath;
  uint64_t SymbolCount = 0;
  uint64_t RefCount = 0;
  uint64_t RelationCount = 0;
};

llvm::Error writePrebuiltIndexStore(llvm::StringRef StorePath,
                                    const IndexFileIn &Data);

llvm::Expected<PrebuiltIndexStoreMetadata>
readPrebuiltIndexStoreMetadata(llvm::StringRef StorePath);

std::unique_ptr<SymbolIndex>
loadPrebuiltIndexStore(llvm::StringRef StorePath, SymbolOrigin Origin);

} // namespace clangd
} // namespace clang

#endif // LLVM_CLANG_TOOLS_EXTRA_CLANGD_INDEX_PREBUILTINDEXSTORE_H
```

- [ ] **Step 3: Add the store implementation**

Create `clang-tools-extra/clangd/index/PrebuiltIndexStore.cpp`:

```cpp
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
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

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

uint64_t countRefs(const RefSlab *Refs) {
  return Refs ? Refs->numRefs() : 0;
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

llvm::Expected<PrebuiltIndexStoreMetadata>
metadataFromManifest(llvm::json::Object Manifest) {
  auto Format = Manifest.getString("format");
  if (!Format || *Format != StoreFormatName)
    return storeError("prebuilt index store manifest has an unknown format");

  auto Version = Manifest.getInteger("version");
  if (!Version || *Version != StoreFormatVersion)
    return storeError("prebuilt index store manifest has an unsupported version");

  auto *Definition = Manifest.getObject("definition");
  if (!Definition)
    return storeError("prebuilt index store manifest is missing definition data");

  auto Encoding = Definition->getString("encoding");
  if (!Encoding || *Encoding != DefinitionEncoding)
    return storeError("prebuilt index store definition encoding is unsupported");

  auto Path = Definition->getString("path");
  if (!Path || Path->empty())
    return storeError("prebuilt index store definition path is missing");

  PrebuiltIndexStoreMetadata Result;
  Result.FormatVersion = *Version;
  Result.DefinitionEncoding = Encoding->str();
  Result.DefinitionPath = Path->str();
  Result.SymbolCount = Manifest.getInteger("symbols").value_or(0);
  Result.RefCount = Manifest.getInteger("refs").value_or(0);
  Result.RelationCount = Manifest.getInteger("relations").value_or(0);
  return Result;
}

std::string manifestText(const IndexFileIn &Data) {
  uint64_t SymbolCount = Data.Symbols ? Data.Symbols->size() : 0;
  uint64_t RefCount = countRefs(Data.Refs ? Data.Refs.getPointer() : nullptr);
  uint64_t RelationCount = Data.Relations ? Data.Relations->size() : 0;

  llvm::json::Object Manifest{
      {"format", StoreFormatName},
      {"version", StoreFormatVersion},
      {"definition",
       llvm::json::Object{
           {"encoding", DefinitionEncoding},
           {"path", DefinitionRelativePath},
       }},
      {"symbols", static_cast<int64_t>(SymbolCount)},
      {"refs", static_cast<int64_t>(RefCount)},
      {"relations", static_cast<int64_t>(RelationCount)},
  };

  std::string Text;
  llvm::raw_string_ostream OS(Text);
  OS << llvm::formatv("{0:2}", llvm::json::Value(std::move(Manifest)));
  OS << '\n';
  return OS.str();
}

} // namespace

llvm::Error writePrebuiltIndexStore(llvm::StringRef StorePath,
                                    const IndexFileIn &Data) {
  if (StorePath.empty())
    return storeError("prebuilt index store path is empty");
  if (!Data.Symbols)
    return storeError("prebuilt index store requires symbols");
  if (!Data.Refs)
    return storeError("prebuilt index store requires refs");
  if (!Data.Relations)
    return storeError("prebuilt index store requires relations");

  if (auto EC = llvm::sys::fs::create_directories(StorePath))
    return llvm::errorCodeToError(EC);
  if (auto EC =
          llvm::sys::fs::create_directories(pathInStore(StorePath, "definition")))
    return llvm::errorCodeToError(EC);

  IndexFileOut Out(Data);
  Out.Format = IndexFileFormat::RIFF;

  auto DefinitionPath = pathInStore(StorePath, DefinitionRelativePath);
  if (auto Err = llvm::writeFileAtomically(
          DefinitionPath + ".tmp.%%%%%%%%", DefinitionPath,
          [&Out](llvm::raw_ostream &OS) {
            OS << Out;
            return llvm::Error::success();
          }))
    return Err;

  auto ManifestPath = pathInStore(StorePath, "manifest.json");
  return llvm::writeFileAtomically(ManifestPath + ".tmp.%%%%%%%%", ManifestPath,
                                   manifestText(Data));
}

llvm::Expected<PrebuiltIndexStoreMetadata>
readPrebuiltIndexStoreMetadata(llvm::StringRef StorePath) {
  auto Manifest = readManifest(StorePath);
  if (!Manifest)
    return Manifest.takeError();
  return metadataFromManifest(std::move(*Manifest));
}

std::unique_ptr<SymbolIndex>
loadPrebuiltIndexStore(llvm::StringRef StorePath, SymbolOrigin Origin) {
  auto Metadata = readPrebuiltIndexStoreMetadata(StorePath);
  if (!Metadata) {
    elog("Failed to read prebuilt index store {0}: {1}", StorePath,
         Metadata.takeError());
    return nullptr;
  }

  auto DefinitionPath = pathInStore(StorePath, Metadata->DefinitionPath);
  auto Index = loadIndex(DefinitionPath, Origin, /*UseDex=*/false);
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
```

- [ ] **Step 4: Run focused tests**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  ClangdTests
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/tools/clang/tools/extra/clangd/unittests/ClangdTests \
  --gtest_filter=PrebuiltIndexStoreTest.*
```

Expected: `PrebuiltIndexStoreTest.*` passes.

- [ ] **Step 5: Commit the store API**

Run:

```bash
git add clang-tools-extra/clangd/CMakeLists.txt \
        clang-tools-extra/clangd/index/PrebuiltIndexStore.h \
        clang-tools-extra/clangd/index/PrebuiltIndexStore.cpp
git commit -m "feat: add prebuilt index store loader"
```

Expected: commit contains only `clangDaemon` store API changes.

---

### Task 3: Add `clangd-indexer --index-store`

**Files:**
- Modify: `clang-tools-extra/clangd/indexer/IndexerMain.cpp`

- [ ] **Step 1: Include the new store API**

Modify the include block in `clang-tools-extra/clangd/indexer/IndexerMain.cpp`:

```cpp
#include "index/PrebuiltIndexStore.h"
```

Place it after:

```cpp
#include "index/Merge.h"
```

- [ ] **Step 2: Add the command-line option**

Add this option after the existing `Format` option:

```cpp
static llvm::cl::opt<std::string> IndexStore(
    "index-store",
    llvm::cl::desc("Directory where a clangd prebuilt index store is written. "
                   "When set, clangd-indexer writes the store and does not "
                   "write the legacy monolithic index to stdout."),
    llvm::cl::init(""));
```

- [ ] **Step 3: Write the store instead of stdout when requested**

Replace the final emit block:

```cpp
  // Emit collected data.
  clang::clangd::IndexFileOut Out(Data);
  Out.Format = clang::clangd::Format;
  llvm::outs() << Out;
  return 0;
```

with:

```cpp
  if (!clang::clangd::IndexStore.empty()) {
    if (auto StoreErr =
            clang::clangd::writePrebuiltIndexStore(clang::clangd::IndexStore,
                                                   Data)) {
      clang::clangd::elog("Failed to write prebuilt index store {0}: {1}",
                          clang::clangd::IndexStore, std::move(StoreErr));
      return 1;
    }
    return 0;
  }

  // Emit collected data.
  clang::clangd::IndexFileOut Out(Data);
  Out.Format = clang::clangd::Format;
  llvm::outs() << Out;
  return 0;
```

- [ ] **Step 4: Build and smoke-test the indexer**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  clangd-indexer
rm -rf /tmp/clangd-prebuilt-store-smoke
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd-indexer \
  --index-store=/tmp/clangd-prebuilt-store-smoke \
  /home/mkl/.config/superpowers/worktrees/llvm-project/clangd-index-load-redesign/clang-tools-extra/clangd/test/Inputs/BenchmarkSource.cpp \
  -- \
  -I/home/mkl/.config/superpowers/worktrees/llvm-project/clangd-index-load-redesign/clang-tools-extra/clangd/test/Inputs
test -f /tmp/clangd-prebuilt-store-smoke/manifest.json
test -f /tmp/clangd-prebuilt-store-smoke/definition/index.riff
```

Expected: both `test -f` commands succeed and the indexer writes nothing to stdout except normal logs.

- [ ] **Step 5: Commit indexer support**

Run:

```bash
git add clang-tools-extra/clangd/indexer/IndexerMain.cpp
git commit -m "feat: teach clangd-indexer to write index stores"
```

Expected: commit contains only indexer CLI wiring.

---

### Task 4: Add `clangd --index-store`

**Files:**
- Modify: `clang-tools-extra/clangd/Config.h`
- Modify: `clang-tools-extra/clangd/tool/ClangdMain.cpp`

- [ ] **Step 1: Extend external index config kind**

Modify `clang-tools-extra/clangd/Config.h`:

```cpp
  struct ExternalIndexSpec {
    enum { None, File, Store, Server } Kind = None;
    /// This is one of:
    /// - Address of a clangd-index-server, in the form of "ip:port".
    /// - Absolute path to an index produced by clangd-indexer.
    /// - Absolute path to a directory produced by clangd-indexer --index-store.
    std::string Location;
```

- [ ] **Step 2: Include the store API in clangd main**

Modify `clang-tools-extra/clangd/tool/ClangdMain.cpp` include block:

```cpp
#include "index/PrebuiltIndexStore.h"
```

Place it next to the existing index includes.

- [ ] **Step 3: Add the command-line option**

Add this option immediately after `IndexFile`:

```cpp
opt<Path> IndexStore{
    "index-store",
    cat(Misc),
    desc("Prebuilt index store directory produced by clangd-indexer "
         "--index-store. The definition-ready layer is loaded synchronously."),
    init(""),
};
```

- [ ] **Step 4: Load the store synchronously**

Add a `Store` case to `loadExternalIndex()` between `File` and `Server`:

```cpp
  case Config::ExternalIndexSpec::Store:
    log("Associating {0} with prebuilt index store at {1}.",
        External.MountPoint, External.Location);
    if (auto Idx =
            loadPrebuiltIndexStore(External.Location, SymbolOrigin::Static))
      return Idx;
    return std::make_unique<MemIndex>();
```

Keep the existing `File` case asynchronous. The new `Store` case must not schedule an async load task because the user-visible correctness target is definition readiness before external index queries are served.

- [ ] **Step 5: Wire flags into `FlagsConfigProvider`**

In `FlagsConfigProvider::FlagsConfigProvider()`, replace:

```cpp
    if (!IndexFile.empty()) {
      Config::ExternalIndexSpec Spec;
      Spec.Kind = Spec.File;
      Spec.Location = IndexFile;
      IndexSpec = std::move(Spec);
    }
```

with:

```cpp
    if (!IndexFile.empty()) {
      Config::ExternalIndexSpec Spec;
      Spec.Kind = Spec.File;
      Spec.Location = IndexFile;
      IndexSpec = std::move(Spec);
    }
    if (!IndexStore.empty()) {
      Config::ExternalIndexSpec Spec;
      Spec.Kind = Spec.Store;
      Spec.Location = IndexStore;
      IndexSpec = std::move(Spec);
    }
```

- [ ] **Step 6: Reject incompatible index sources in `main()`**

Replace the remote-index conflict block around `RemoteIndexAddress` and `IndexFile` with:

```cpp
  unsigned ExternalIndexSources = 0;
  if (!IndexFile.empty())
    ++ExternalIndexSources;
  if (!IndexStore.empty())
    ++ExternalIndexSources;
#if CLANGD_ENABLE_REMOTE
  if (!RemoteIndexAddress.empty())
    ++ExternalIndexSources;
  if (RemoteIndexAddress.empty() != ProjectRoot.empty()) {
    llvm::errs() << "remote-index-address and project-path have to be "
                    "specified at the same time.";
    return 1;
  }
  if (!RemoteIndexAddress.empty())
    log("Connecting to remote index at {0}", RemoteIndexAddress);
#endif
  if (ExternalIndexSources > 1) {
    llvm::errs() << "--index-file, --index-store, and --remote-index-address "
                    "are mutually exclusive.\n";
    return 1;
  }
```

This keeps config-file `Index.External` behavior unchanged and makes only command-line external index sources mutually exclusive.

- [ ] **Step 7: Build clangd and focused tests**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  clangd ClangdTests
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/tools/clang/tools/extra/clangd/unittests/ClangdTests \
  --gtest_filter=PrebuiltIndexStoreTest.*
```

Expected: build succeeds and `PrebuiltIndexStoreTest.*` still passes.

- [ ] **Step 8: Commit clangd support**

Run:

```bash
git add clang-tools-extra/clangd/Config.h \
        clang-tools-extra/clangd/tool/ClangdMain.cpp
git commit -m "feat: load prebuilt index stores in clangd"
```

Expected: commit contains only clangd CLI/config wiring.

---

### Task 5: Add Lit Regression for Definition Accuracy

**Files:**
- Create: `clang-tools-extra/clangd/test/index-store.test`

- [ ] **Step 1: Create the lit test**

Create `clang-tools-extra/clangd/test/index-store.test`:

```text
# REQUIRES: shell
# RUN: rm -rf %/t.store %/t.project
# RUN: mkdir -p %/t.project
# RUN: cat > %/t.project/foo.h <<'EOF'
# RUN: int foo();
# RUN: EOF
# RUN: cat > %/t.project/foo.cpp <<'EOF'
# RUN: #include "foo.h"
# RUN: int foo() { return 42; }
# RUN: EOF
# RUN: cat > %/t.project/bar.cpp <<'EOF'
# RUN: #include "foo.h"
# RUN: int main() {
# RUN:   return foo();
# RUN: }
# RUN: EOF
# RUN: cat > %/t.project/compile_commands.json <<'EOF'
# RUN: [
# RUN:   {
# RUN:     "directory": "%/t.project",
# RUN:     "command": "clang -I. -std=c++17 foo.cpp",
# RUN:     "file": "%/t.project/foo.cpp"
# RUN:   }
# RUN: ]
# RUN: EOF
# RUN: cat > %/t.request <<'EOF'
# RUN: {"jsonrpc":"2.0","id":0,"method":"initialize","params":{"processId":123,"rootPath":"clangd","capabilities":{},"trace":"off"}}
# RUN: ---
# RUN: {"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file://%/t.project/bar.cpp","languageId":"cpp","version":1,"text":"#include \"foo.h\"\nint main() {\n  return foo();\n}\n"}}}
# RUN: ---
# RUN: {"jsonrpc":"2.0","id":1,"method":"sync","params":null}
# RUN: ---
# RUN: {"jsonrpc":"2.0","id":2,"method":"textDocument/definition","params":{"textDocument":{"uri":"file://%/t.project/bar.cpp"},"position":{"line":2,"character":9}}}
# RUN: ---
# RUN: {"jsonrpc":"2.0","id":3,"method":"shutdown"}
# RUN: ---
# RUN: {"jsonrpc":"2.0","method":"exit"}
# RUN: EOF
# RUN: clangd-indexer --executor=all-TUs --index-store=%/t.store %/t.project/compile_commands.json
# RUN: clangd --compile-commands-dir=%/t.project --index-store=%/t.store -background-index=0 -lit-test < %/t.request | FileCheck %s

# CHECK: "id": 2
# CHECK: "uri": "file://{{.*}}/foo.cpp"
# CHECK-NOT: "uri": "file://{{.*}}/foo.h"
```

- [ ] **Step 2: Run the lit test**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  check-clangd
```

Expected: `index-store.test` passes and FileCheck sees `foo.cpp`, not `foo.h`.

- [ ] **Step 3: Commit the lit test**

Run:

```bash
git add clang-tools-extra/clangd/test/index-store.test
git commit -m "test: cover index store definition lookup"
```

Expected: commit contains only the lit regression test.

---

### Task 6: Validate the OpenHarmony `Schedule` Case

**Files:**
- No committed files.

- [ ] **Step 1: Confirm the target cursor on disk**

Run:

```bash
nl -ba /home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/mod_fileio/class_dir/dir_n_exporter.cpp | sed -n '198,208p'
```

Expected: the `NAsyncWorkCallback(...).Schedule(...)` call is visible near line 205. Use LSP zero-based line `204` for the validation request if the call remains on line 205.

- [ ] **Step 2: Generate a store from the smallest known CDB that covers both files**

Run:

```bash
rm -rf /tmp/ohos-schedule.clangd-store
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd-indexer \
  --executor=all-TUs \
  --index-store=/tmp/ohos-schedule.clangd-store \
  /tmp/clangd_schedule_case/compile_commands.json
```

Expected:

```text
/tmp/ohos-schedule.clangd-store/manifest.json
/tmp/ohos-schedule.clangd-store/definition/index.riff
```

- [ ] **Step 3: Start clangd with the generated store and verbose logs**

Run this as a local process for LSP probing:

```bash
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd \
  --compile-commands-dir=/tmp/clangd_schedule_case \
  --index-store=/tmp/ohos-schedule.clangd-store \
  --background-index=0 \
  --input-style=delimited \
  --pretty \
  --sync \
  --log=verbose \
  < /tmp/clangd_schedule_case/schedule-definition.jsonrpc \
  > /tmp/clangd_schedule_case/schedule-definition.out \
  2> /tmp/clangd_schedule_case/schedule-definition.log
```

Expected log line:

```text
Loaded prebuilt index store /tmp/ohos-schedule.clangd-store
```

- [ ] **Step 4: Check the returned definition**

Run:

```bash
rg -n "n_async_work_callback\\.(cpp|h)|\"line\"" /tmp/clangd_schedule_case/schedule-definition.out
```

Expected:

```text
n_async_work_callback.cpp
"line": 82
```

Forbidden result:

```text
n_async_work_callback.h
"line": 27
```

The expected user-facing location is `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.cpp:83`; the LSP JSON line is zero-based `82`.

- [ ] **Step 5: Commit only if a committed validation fixture was created**

Run:

```bash
git status --short
```

Expected: no source changes from local OpenHarmony validation.

---

### Task 7: Measure Staged Performance

**Files:**
- No committed files.

- [ ] **Step 1: Record baseline monolithic index load behavior**

Run with the old monolithic path on the same small Schedule data set:

```bash
/usr/bin/time -f "baseline_clangd_elapsed=%e max_rss_kb=%M" \
  /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd \
  --compile-commands-dir=/tmp/clangd_schedule_case \
  --index-file=/tmp/clangd_schedule_case/legacy.idx \
  --background-index=0 \
  --input-style=delimited \
  --pretty \
  --sync \
  --log=verbose \
  < /tmp/clangd_schedule_case/schedule-definition.jsonrpc \
  > /tmp/clangd_schedule_case/baseline.out \
  2> /tmp/clangd_schedule_case/baseline.log
```

Expected: baseline output is captured even if it returns the header before async load completes. Record whether the first definition response is `.h` or `.cpp`.

- [ ] **Step 2: Record prebuilt store behavior**

Run:

```bash
/usr/bin/time -f "store_clangd_elapsed=%e max_rss_kb=%M" \
  /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd \
  --compile-commands-dir=/tmp/clangd_schedule_case \
  --index-store=/tmp/ohos-schedule.clangd-store \
  --background-index=0 \
  --input-style=delimited \
  --pretty \
  --sync \
  --log=verbose \
  < /tmp/clangd_schedule_case/schedule-definition.jsonrpc \
  > /tmp/clangd_schedule_case/store.out \
  2> /tmp/clangd_schedule_case/store.log
```

Expected: first definition response is `.cpp:83` and logs include `Loaded MemIndex`.

- [ ] **Step 3: Append small-set metrics**

Run:

```bash
{
  printf "dataset\tmode\tdefinition_result\telapsed_s\tmax_rss_kb\n"
  printf "schedule\tbaseline\t"
  if rg -q "n_async_work_callback.cpp" /tmp/clangd_schedule_case/baseline.out; then printf "cpp\t"; else printf "not_cpp\t"; fi
  rg -o "baseline_clangd_elapsed=[0-9.]+" /tmp/clangd_schedule_case/baseline.log | sed 's/baseline_clangd_elapsed=//'
  printf "\n"
  printf "schedule\tstore\t"
  if rg -q "n_async_work_callback.cpp" /tmp/clangd_schedule_case/store.out; then printf "cpp\t"; else printf "not_cpp\t"; fi
  rg -o "store_clangd_elapsed=[0-9.]+" /tmp/clangd_schedule_case/store.log | sed 's/store_clangd_elapsed=//'
  printf "\n"
} > /tmp/clangd-index-store-results.tsv
```

Expected: `/tmp/clangd-index-store-results.tsv` contains one baseline row and one store row.

- [ ] **Step 4: Scale through fixed CDB sample sizes**

Use the same binary and the same validation request. For each sample size, build a sampled CDB that includes the Schedule caller TU and the Schedule implementation TU, then run store generation and clangd probing:

```bash
for n in 500 2000 5000 10000; do
  sample_dir="/tmp/clangd-index-store-validation/sample-${n}"
  store_dir="/tmp/clangd-index-store-validation/store-${n}"
  rm -rf "${sample_dir}" "${store_dir}"
  mkdir -p "${sample_dir}"
  N="${n}" SAMPLE_DIR="${sample_dir}" python3 - <<'PY'
import json
import os
from pathlib import Path

full_cdb = Path("/home/mkl/ohos/openharmony_full/out/rk3568/compile_commands.json")
sample_dir = Path(os.environ["SAMPLE_DIR"])
limit = int(os.environ["N"])
must_contain = [
    "foundation/filemanagement/file_api/interfaces/kits/js/src/mod_fileio/class_dir/dir_n_exporter.cpp",
    "foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.cpp",
]

entries = json.loads(full_cdb.read_text())
selected = []
seen = set()

def add(entry):
    file_path = entry.get("file", "")
    if file_path in seen:
        return
    seen.add(file_path)
    selected.append(entry)

for needle in must_contain:
    for entry in entries:
        if needle in entry.get("file", ""):
            add(entry)
            break

for entry in entries:
    if len(selected) >= limit:
        break
    add(entry)

(sample_dir / "compile_commands.json").write_text(
    json.dumps(selected, indent=2) + "\n")

source = Path("/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/mod_fileio/class_dir/dir_n_exporter.cpp")
request = [
    {"jsonrpc": "2.0", "id": 0, "method": "initialize",
     "params": {"processId": 123, "rootPath": "clangd",
                "capabilities": {}, "trace": "off"}},
    {"jsonrpc": "2.0", "method": "textDocument/didOpen",
     "params": {"textDocument": {"uri": "file://" + str(source),
                                  "languageId": "cpp", "version": 1,
                                  "text": source.read_text()}}},
    {"jsonrpc": "2.0", "id": 1, "method": "sync", "params": None},
    {"jsonrpc": "2.0", "id": 2, "method": "textDocument/definition",
     "params": {"textDocument": {"uri": "file://" + str(source)},
                "position": {"line": 204, "character": 53}}},
    {"jsonrpc": "2.0", "id": 3, "method": "shutdown"},
    {"jsonrpc": "2.0", "method": "exit"},
]
(sample_dir / "schedule-definition.jsonrpc").write_text(
    "\n---\n".join(json.dumps(message) for message in request) + "\n")
PY
  /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd-indexer \
    --executor=all-TUs \
    --index-store="${store_dir}" \
    "${sample_dir}/compile_commands.json"
  /usr/bin/time -f "sample=${n} store_clangd_elapsed=%e max_rss_kb=%M" \
    /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd \
    --compile-commands-dir="${sample_dir}" \
    --index-store="${store_dir}" \
    --background-index=0 \
    --input-style=delimited \
    --pretty \
    --sync \
    --log=verbose \
    < "${sample_dir}/schedule-definition.jsonrpc" \
    > "${sample_dir}/store.out" \
    2> "${sample_dir}/store.log"
  rg -q "n_async_work_callback.cpp" "${sample_dir}/store.out"
done
```

Expected: every sample returns `n_async_work_callback.cpp` on the first definition response.

- [ ] **Step 5: Run the 10 percent and full CDB stages after samples pass**

Run:

```bash
for label in ohos-10-percent ohos-full; do
  cdb="/tmp/clangd-index-store-validation/${label}/compile_commands.json"
  store="/tmp/clangd-index-store-validation/${label}.store"
  rm -rf "${store}"
  /usr/bin/time -f "${label}_indexer_elapsed=%e max_rss_kb=%M" \
    /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd-indexer \
    --executor=all-TUs \
    --index-store="${store}" \
    "${cdb}" \
    > "/tmp/clangd-index-store-validation/${label}.indexer.out" \
    2> "/tmp/clangd-index-store-validation/${label}.indexer.log"
  /usr/bin/time -f "${label}_clangd_elapsed=%e max_rss_kb=%M" \
    /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/bin/clangd \
    --compile-commands-dir="$(dirname "${cdb}")" \
    --index-store="${store}" \
    --background-index=0 \
    --input-style=delimited \
    --pretty \
    --sync \
    --log=verbose \
    < "/tmp/clangd-index-store-validation/${label}/schedule-definition.jsonrpc" \
    > "/tmp/clangd-index-store-validation/${label}.clangd.out" \
    2> "/tmp/clangd-index-store-validation/${label}.clangd.log"
  rg -q "n_async_work_callback.cpp" "/tmp/clangd-index-store-validation/${label}.clangd.out"
done
```

Expected: 10 percent passes before full CDB is attempted. Full CDB is attempted only after the smaller stages return `.cpp:83` and have recorded load-time metrics.

- [ ] **Step 6: Commit nothing from local performance data**

Run:

```bash
git status --short
```

Expected: local benchmark outputs are in `/tmp` and no source files changed.

---

### Task 8: Full Verification and Packaging Readiness

**Files:**
- No new source files unless a failure requires a code fix in earlier tasks.

- [ ] **Step 1: Run formatting checks on touched source**

Run:

```bash
git clang-format origin/master -- clang-tools-extra/clangd/index/PrebuiltIndexStore.h \
  clang-tools-extra/clangd/index/PrebuiltIndexStore.cpp \
  clang-tools-extra/clangd/indexer/IndexerMain.cpp \
  clang-tools-extra/clangd/tool/ClangdMain.cpp \
  clang-tools-extra/clangd/Config.h \
  clang-tools-extra/clangd/unittests/PrebuiltIndexStoreTests.cpp
```

Expected: either no changes or only formatting changes in touched files.

- [ ] **Step 2: Run final source checks**

Run:

```bash
git diff --check
```

Expected: no whitespace errors.

- [ ] **Step 3: Build the three user-facing tools**

Run:

```bash
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  clangd clangd-indexer clangd-index-server
```

Expected: all three binaries build. `clangd-index-server` is built for packaging continuity but has no new first-phase behavior.

- [ ] **Step 4: Run unit and lit verification**

Run:

```bash
/home/mkl/llvm-ohos/master/out/clangd-index-store-redesign/tools/clang/tools/extra/clangd/unittests/ClangdTests \
  --gtest_filter=PrebuiltIndexStoreTest.*
/home/mkl/llvm-ohos/master/prebuilts/build-tools/linux-x86/bin/ninja \
  -C /home/mkl/llvm-ohos/master/out/clangd-index-store-redesign \
  check-clangd
```

Expected: focused unit tests and clangd lit tests pass.

- [ ] **Step 5: Commit final fixes if formatting changed**

Run:

```bash
git status --short
git add clang-tools-extra/clangd
git commit -m "style: format prebuilt index store changes"
```

Expected: commit is needed only when `git clang-format` changed files.

---

## User Workflow After Implementation

The first-phase user flow is:

```bash
/path/to/clangd-indexer \
  --executor=all-TUs \
  --index-store=/tmp/ohos.clangd-store \
  /home/mkl/ohos/openharmony_full/out/rk3568/compile_commands.json

/path/to/clangd \
  --compile-commands-dir=/home/mkl/ohos/openharmony_full/out/rk3568 \
  --index-store=/tmp/ohos.clangd-store \
  --background-index=0
```

Expected behavior:

- Store generation is offline and may take time.
- `clangd` startup synchronously loads the definition-ready layer.
- The first `textDocument/definition` for the OpenHarmony `Schedule` call returns `n_async_work_callback.cpp:83`.
- No `clangd-index-server` process is required.

---

## Self-Review

- Spec coverage:
  - New directory store: Task 2 writes `manifest.json` and `definition/index.riff`.
  - `clangd-indexer --index-store`: Task 3.
  - `clangd --index-store`: Task 4.
  - Synchronous definition-ready load: Task 4, Step 4.
  - `clangd-index-server` deferred: architecture header and Task 8 packaging note.
  - OpenHarmony `Schedule` correctness: Task 6.
  - Staged performance validation: Task 7.

- Placeholder scan:
  - The plan avoids empty implementation steps. Local sample CDB generation is specified with a parser-based command that includes the Schedule caller and implementation files.

- Type consistency:
  - Public API names are consistent across tests, indexer wiring, and clangd loader wiring:
    - `writePrebuiltIndexStore`
    - `readPrebuiltIndexStoreMetadata`
    - `loadPrebuiltIndexStore`
    - `PrebuiltIndexStoreMetadata`
  - External index kind is consistently named `Store`.
