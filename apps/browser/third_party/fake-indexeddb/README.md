# fake-indexeddb 6.2.9 (vendored for Neko Browse v3)

Pure-JavaScript in-memory implementation of the IndexedDB API, used so pages
that feature-detect `window.indexedDB` do not fall back to degraded content.

- Upstream: <https://github.com/dumbmatter/fakeIndexedDB>
- npm package: `fake-indexeddb@6.2.9`
- Tarball: <https://registry.npmjs.org/fake-indexeddb/-/fake-indexeddb-6.2.9.tgz>
  - npm shasum (SHA-1): `137b8c54d76f61ecbc45d8703cbf0ffa753ab056`
- License: **Apache-2.0** (`LICENSE` in this directory; full text also at
  `system/licenses/fake-indexeddb-LICENSE.txt`). Copyright Jeremy Scheff and
  contributors; the upstream LICENSE is the unmodified Apache-2.0 text.
- Upstream README kept as `UPSTREAM_README.md`.

## What is vendored

| File | Origin |
| :--- | :--- |
| `package.json` | upstream, unmodified (version/provenance) |
| `LICENSE` | upstream, unmodified |
| `UPSTREAM_README.md` | upstream `README.md`, unmodified |
| `auto/index.js` | upstream, unmodified (entry that installs the globals) |
| `build/cjs/**` | upstream compiled CommonJS output, unmodified (43 JS files + package.json) |
| `tools/build_bundle.mjs` | Pixel Neko build helper (not upstream) |
| `tools/verify_bundle.mjs` | Pixel Neko host smoke test (not upstream) |
| `precompile-hook.txt` | manifest fragment for the JS bytecode precompiler |
| `dist/neko-fake-indexeddb.js` | **generated** single classic IIFE bundle |

The upstream ESM `build/esm/**`, TypeScript `types.d.ts`, `lib/` and the
upstream test suite are not vendored.  The JS sources in this directory are
not modified by Pixel Neko.

## JS runtime contract (agreed with js-dev)

The browser's JS runtime loads `dist/neko-fake-indexeddb.js` as **one classic
script**, before any page script:

  * no ESM `import`/`export`, no `import.meta`, no Node.js built-ins, no DOM;
  * it assigns `indexedDB`, `IDBCursor`, `IDBCursorWithValue`, `IDBDatabase`,
    `IDBFactory`, `IDBIndex`, `IDBKeyRange`, `IDBObjectStore`,
    `IDBOpenDBRequest`, `IDBRecord`, `IDBRequest`, `IDBTransaction` and
    `IDBVersionChangeEvent` on `window` when present, otherwise on the global
    object.  `window === globalThis` works;
  * required host globals: `DOMException` (QuickJS-NG's
    `JS_AddIntrinsicDOMException` — the runtime already enables it),
    `structuredClone`, `setTimeout`/`clearTimeout` (task scheduling; no
    `setImmediate`/`scheduler` needed).  `navigator` and `scheduler` are
    optional.  If the bundle is not loaded, no `indexedDB*` globals exist and
    feature detection returns false;
  * IndexedDB has no durable storage: it is a per-`IDBFactory` in-memory
    shim, so databases are gone after a browser process restart (this is
    sufficient for site feature detection and in-tab use).

The host smoke test runs the bundle in a bare `node:vm` context with only
those browser globals:

```sh
node tools/build_bundle.mjs      # regenerate dist/neko-fake-indexeddb.js
node tools/build_bundle.mjs --check
node tools/verify_bundle.mjs     # 13 globals + a put/get transaction
```

## Bytecode precompile hook

`apps/browser/js/tools/precompile_runtime.py` consumes
`apps/browser/js/runtime/manifest.txt` (`<name> <relative-js-path>` per
line, execution order).  The single fragment required for this component is
in `precompile-hook.txt`:

```text
fake-indexeddb ../../third_party/fake-indexeddb/dist/neko-fake-indexeddb.js
```

The runtime owner copies that line into the manifest and compiles it with
QuickJS; no bytecode C is stored here.  The bundle only touches
`third_party/fake-indexeddb/dist/neko-fake-indexeddb.js` and the upstream
files listed above, so it can be regenerated with plain Node.js 18+ and the
vendored CJS tree.

## Updating

1. Download the new npm tarball, replace `package.json`, `LICENSE`,
   `auto/index.js` and `build/cjs/**` (keep `tools/` and this README).
2. `node tools/build_bundle.mjs && node tools/verify_bundle.mjs`.
3. Update the version/shasum here and the `fake-indexeddb` row in
   `docs/THIRD_PARTY_LICENSES.md` plus `system/licenses/fake-indexeddb-LICENSE.txt`
   and its `system/licenses/MANIFEST.tsv` row.
