# Clangd Prebuilt Index Store Design

## Goal

Reduce the end-to-end latency from receiving a compile database to serving
accurate cross-file symbol definitions in `clangd`.

The primary success case is the OpenHarmony `Schedule` lookup:

- Source: `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/mod_fileio/class_dir/dir_n_exporter.cpp`
- Cursor: `NAsyncWorkCallback(...).Schedule(...)`
- Expected definition:
  `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.cpp`
  at line 83
- Incorrect result:
  `/home/mkl/ohos/openharmony_full/foundation/filemanagement/file_api/interfaces/kits/js/src/common/napi/n_async/n_async_work_callback.h`
  at line 28

The first-phase target is a 10x improvement in the time until accurate
definitions are available in local `clangd`, compared with the current
monolithic index-file load and digest path. Compatibility with existing index
files is not required.

`clangd-index-server` is not part of the first phase. It may be added later as
an optional consumer of the same store once the local `clangd` path meets the
correctness and latency targets.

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
the tools shipped with this clangd build, and is consumed directly by local
`clangd`. It replaces the existing monolithic index-file workflow for the first
phase.

The store is intentionally not compatible with existing `.idx` files.

The store has two readiness levels:

1. Definition-ready
2. Search-ready

Definition-ready data is loaded synchronously before `clangd` reports the
external index as available for definition queries. This prevents serving stale
or incomplete declaration-only results when a complete prebuilt index exists.

Search-ready data covers fuzzy find, global symbols, and completion-oriented Dex
queries. It can be prebuilt and memory-mapped or restored after definition-ready
data, so accurate go-to-definition is not blocked on all search structures.

## First-Phase User Workflow

The first-phase workflow uses two tools: `clangd-indexer` and `clangd`.
`clangd-index-server` is not required.

The user starts with a compile database:

```text
compile_commands.json
```

The provided indexing tool produces a store:

```text
clangd-indexer --index-store=/path/to/store compile_commands.json
```

This is an offline step. It can be run manually, by a script, or by a build
system hook after the CDB is generated.

`clangd` consumes the store directly:

```text
clangd --index-store=/path/to/store --compile-commands-dir=/path/to/cdb
```

For the OpenHarmony tree, the intended shape is:

```bash
clangd-indexer \
  --index-store=/tmp/ohos.clangd-store \
  /home/mkl/ohos/openharmony_full/out/rk3568/compile_commands.json

clangd \
  --compile-commands-dir=/home/mkl/ohos/openharmony_full/out/rk3568 \
  --index-store=/tmp/ohos.clangd-store \
  --background-index=0
```

The editor connects to `clangd` normally. After `clangd` loads the
definition-ready layer, cross-file go-to-definition should be accurate without
starting any separate index service.

Later phases may add:

```text
clangd-index-server --index-store=/path/to/store --project-root=/path/to/source
```

That server mode is optional and should not block first-phase delivery.

## Store Layout

The store is a directory, not a single large file:

```text
store/
  manifest.json
  definition/
    index.def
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
- symbol count, ref count, relation count;
- checksums for store files.

The first-phase `definition/` section is mandatory and intentionally stores only
definition-bearing symbol locations. Its payload is the incompatible compact
`clangd-definition-locations-v1` format, not the legacy RIFF index format.
`refs` and `relations` are recorded as zero for that layer. The `search/`
section is optional for early milestones, but should become the default once Dex
serialization is stable. The `shards/` section is optional and can be used for
incremental rebuilds and debuggability.

`clangd` must reject a first-phase manifest that declares nonzero refs or
relations, and must reject a payload whose symbol count differs from the
manifest. This avoids silently accepting stale stores produced by incompatible
tools.

## Definition-Ready Data

Definition-ready data must be sufficient for:

- `lookup`;
- go-to-definition;

First-phase definition-ready data is not required to serve fuzzy search,
references, relations, or file coverage. Those queries may fall back to normal
clangd behavior or wait for later search/xref-ready layers.

This layer should avoid rebuilding Dex and avoid building a `MemIndex` hash
table. It should load compact symbol data directly:

- `SymbolID -> Symbol` with canonical declaration and definition locations;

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
In the first phase it owns this offline work:

- running static indexing for TUs;
- merging duplicate symbols;
- writing a compact definition-ready layer for low-latency lookup;
- writing manifest and data files atomically.

Later phases may add refs/relations collection and search-ready Dex data to the
same store, but those are intentionally not part of the first-phase
`--index-store` path.

`clangd` gains an external index kind for the store. On startup it:

1. validates the manifest;
2. synchronously loads the compact definition-ready layer;
3. exposes lookup behavior for definition queries;
4. reports readiness in logs and trace events.

`clangd-index-server` integration is deferred. It should reuse the same store
loader later, but first-phase code should not depend on server behavior.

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

`clangd-index-server` does not need to pass this test in the first phase because
the first-phase user workflow does not start the server.

Unit tests should cover:

- manifest validation;
- missing or corrupt sections;
- loading definition tables;
- lookup behavior;
- first-phase refs, relations, fuzzy search, and file coverage are absent from
  the definition-ready layer.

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

The headline metric is time from launching `clangd` with an already built store
to accurate definition response. Store generation time is a separate offline
metric.

## Milestones

1. Add a test-only store reader and writer for definition-ready data.
2. Add an index implementation backed by definition-ready tables.
3. Add `clangd-indexer --index-store=<dir>` support for generating the store
   from a CDB.
4. Add `clangd --index-store=<dir>` support for loading the store and serving
   accurate definitions.
5. Add the OpenHarmony `Schedule` end-to-end test for local `clangd`.
6. Scale definition-ready performance validation from small samples to full CDB.
7. Add search-ready Dex serialization and loading.
8. Optionally add `clangd-index-server` support for the store.

The first useful milestone is definition-ready support. It should already fix
the user-visible header-vs-implementation behavior without waiting for full Dex
search readiness.

## Non-Goals

- Supporting old index files.
- Preserving exact background-index shard format.
- Reusing the old monolithic `.idx` file as the primary user workflow.
- Adding `clangd-index-server` support in the first phase.
- Making fuzzy search ready before accurate go-to-definition.
- Changing xref ranking to mask incomplete index loading.

## Implementation Defaults

The first implementation will use these defaults:

- The flag spelling is `--index-store=<dir>`.
- The first-phase consuming tools are `clangd-indexer` and `clangd`.
  `clangd-index-server` support is explicitly deferred.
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
