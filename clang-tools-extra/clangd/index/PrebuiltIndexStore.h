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

std::unique_ptr<SymbolIndex> loadPrebuiltIndexStore(llvm::StringRef StorePath,
                                                    SymbolOrigin Origin);

} // namespace clangd
} // namespace clang

#endif // LLVM_CLANG_TOOLS_EXTRA_CLANGD_INDEX_PREBUILTINDEXSTORE_H
