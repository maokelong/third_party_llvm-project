# Clangd Prebuilt Index Store Design

## Goal

Reduce the end-to-end latency from receiving a compile database to serving
accurate cross-file symbol definitions in `clangd` and
`clangd-index-server`.

The primary success case is the OpenHarmony `Schedule` lookup:

- Source: `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/mod_fileio/class_dir/dir_n_exporter.cpp`
- Cursor: `NAsyncWorkCallback(...).Schedule(...)`
- Expected definition:
  `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.cpp`
  at line 83
- Incorrect result:
  `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.h`
  at line 28

The target is a 10x improvement in the time until accurate definitions are
available, compared with the current monolithic index-file load and digest path.
Compatibility with existing index files is not required.

## Current Findings

The existing external index file path loads asynchronously in `clangd`. During
that window, definition requests may be answered from AST and preamble data only.
For the `Schedule` case, this returns the header declaration. Once the external
index has finished loading and building Dex, the same request returns the `.cpp`
definition.

The existing background index path can load disk shards, but it still rebuilds a
serving index from shard contents. That means it can be part of the solution, but
the current disk shard format and rebuild behavior do not provide immediate
definition readiness.

The existing monolithic index file path also pays the full cost of:

- reading and parsing symbols, refs, relations, and include graph data;
- merging and deduplicating symbols and references;
- computing Dex quality and symbol order;
- tokenizing symbols;
- building compressed posting lists;
- building lookup, refs, and relation tables.

For the user-facing definition case, only a subset of that work is required
before the first accurate answer can be served.

## Proposed Approach

Introduce a new directory-based Prebuilt Index Store. This store is produced by
the tools shipped with this clangd build, and is consumed by `clangd` and
`clangd-index-server`. It replaces the existing monolithic index-file workflow
for this use case.

The store is intentionally not compatible with existing `.idx` files.

The store has two readiness levels:

1. Definition-ready
2. Search-ready

Definition-ready data is loaded synchronously before `clangd` or
`clangd-index-server` reports the index as available for definition queries. This
prevents serving stale or incomplete declaration-only results when a complete
prebuilt index exists.

Search-ready data covers fuzzy find, global symbols, and completion-oriented Dex
queries. It can be prebuilt and memory-mapped or restored after definition-ready
data, so accurate go-to-definition is not blocked on all search structures.

## User Workflow

The user starts with a compile database:

```text
compile_commands.json
```

The provided indexing tool produces a store:

```text
clangd-indexer --index-store=/path/to/store compile_commands.json
```

`clangd` consumes the store:

```text
clangd --index-store=/path/to/store --compile-commands-dir=/path/to/cdb
```

`clangd-index-server` consumes the same store:

```text
clangd-index-server --index-store=/path/to/store --project-root=/path/to/source
```

The command-line interface will use `--index-store=<dir>` for all three tools.
`clangd-index-server` will accept `--project-root=<path>` when used with
`--index-store`, rather than relying on positional index-file arguments.

## Store Layout

The store is a directory, not a single large file:

```text
store/
  manifest.json
  definition/
    symbols.bin
    lookup.bin
    refs.bin
    relations.bin
    files.bin
  search/
    dex-symbols.bin
    dex-postings.bin
    dex-lookup.bin
    dex-meta.bin
  shards/
    ...
```

`manifest.json` records:

- format version;
- producer version;
- source root;
- compile database identity;
- target triple and relevant driver/resource-dir metadata;
- store contents and readiness sections;
- file count, symbol count, ref count, relation count;
- checksums for store files.

The `definition/` section is mandatory. The `search/` section is optional for
early milestones, but should become the default once Dex serialization is stable.
The `shards/` section is optional and can be used for incremental rebuilds and
debuggability.

## Definition-Ready Data

Definition-ready data must be sufficient for:

- `lookup`;
- go-to-definition;
- references needed by definition and xref flows;
- relation queries needed by existing clangd behavior;
- determining whether a file is covered by the index.

This layer should avoid rebuilding Dex. It should load compact tables directly:

- `SymbolID -> Symbol` with canonical declaration and definition locations;
- `SymbolID -> refs`;
- `(Subject, Predicate) -> Object SymbolID list`;
- indexed file coverage and content digests.

Definition-ready loading must be deterministic and complete before the external
index is exposed for definition queries.

## Search-Ready Data

Search-ready data restores Dex-oriented query structures without redoing the full
symbol scoring, sorting, tokenization, and posting-list compression at clangd
startup.

The serialized data should include:

- Dex symbol order;
- symbol quality scores;
- lookup table;
- token keys;
- compressed posting-list chunks;
- file proximity data.

This can be loaded after definition-ready data, but the final design should make
it possible to restore search-ready data faster than rebuilding Dex from raw
slabs.

## Integration Points

`clangd-indexer` gains a mode to produce the Prebuilt Index Store from a CDB.
It owns the expensive offline work:

- running static indexing for TUs;
- merging duplicate symbols;
- collecting refs and relations;
- building definition-ready tables;
- building search-ready Dex data;
- writing manifest and data files atomically.

`clangd` gains an external index kind for the store. On startup it:

1. validates the manifest;
2. synchronously loads definition-ready data;
3. exposes definition-ready index behavior;
4. loads or maps search-ready data;
5. reports readiness in logs and trace events.

`clangd-index-server` gains the same store loader. It should expose the service
only after definition-ready data is loaded. Search-ready loading can be separate
if server APIs need it.

## Error Handling

If the store is missing, corrupt, or built for the wrong source root, clangd
should emit a clear error and continue without that external index. It should not
silently serve the store as complete.

If definition-ready data is present but search-ready data is missing, clangd
serves definition queries and logs that search data is unavailable. It does not
pretend the search layer is complete.

If a file is not covered by the store, clangd should fall back to normal AST,
preamble, dynamic, or background-index behavior for that file.

## Correctness Tests

The main end-to-end test uses the OpenHarmony `Schedule` case:

1. Build a small store from a CDB containing:
   - `dir_n_exporter.cpp`;
   - `n_async_work_callback.cpp`;
   - related headers through the compile commands.
2. Start `clangd` with the store.
3. Wait for definition-ready readiness.
4. Send `textDocument/definition` for
   `NAsyncWorkCallback(...).Schedule(...)`.
5. Assert the returned URI is `n_async_work_callback.cpp`.
6. Assert the returned range points to line 83 in user-facing one-based terms.
7. Assert the returned result is not `n_async_work_callback.h:28`.

The same scenario must be verified through `clangd-index-server` once the server
store loader is implemented.

Unit tests should cover:

- manifest validation;
- missing or corrupt sections;
- loading definition tables;
- lookup behavior;
- refs behavior;
- relation behavior;
- file coverage behavior.

## Performance Tests

Measure these phases separately:

- CDB to store generation time;
- store size on disk;
- definition-ready load wall time;
- search-ready load wall time;
- maximum resident set size during load;
- time from clangd start to accurate definition response.

Use staged data sets:

- minimal `Schedule` verification set;
- 500 TU sample;
- 2000 TU sample;
- 5000 TU sample;
- 10000 TU sample;
- 10 percent OpenHarmony sample;
- full OpenHarmony compile database.

The headline metric is time from launching clangd or clangd-index-server with an
already built store to accurate definition response. Store generation time is a
separate offline metric.

## Milestones

1. Add a test-only store reader and writer for definition-ready data.
2. Add an index implementation backed by definition-ready tables.
3. Add `clangd` support for loading the store and serving accurate definitions.
4. Add the OpenHarmony `Schedule` end-to-end test.
5. Add `clangd-index-server` support for the store.
6. Add search-ready Dex serialization and loading.
7. Scale performance validation from small samples to full CDB.

The first useful milestone is definition-ready support. It should already fix
the user-visible header-vs-implementation behavior without waiting for full Dex
search readiness.

## Non-Goals

- Supporting old index files.
- Preserving exact background-index shard format.
- Reusing the old monolithic `.idx` file as the primary user workflow.
- Making fuzzy search ready before accurate go-to-definition.
- Changing xref ranking to mask incomplete index loading.

## Implementation Defaults

The first implementation will use these defaults:

- The flag spelling is `--index-store=<dir>`.
- Definition-ready tables are eagerly read into compact owned data structures.
  Memory mapping can be added later if measurement shows that copying dominates
  load time.
- Definition-ready data is mandatory.
- Search-ready Dex data is optional in the first milestone and becomes the
  default once its serialization is implemented.
- Store generation bypasses existing background-index shard storage for the main
  data path. It may reuse lower-level collectors and sharding helpers, but the
  on-disk format is owned by the Prebuilt Index Store.
- Store writes are atomic at the file level, and the manifest is written last.
