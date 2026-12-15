#!/usr/bin/env node
// Smoke-test dist/neko-fake-indexeddb.js in a bare classic-script context.
// It verifies the globals required by apps/browser/js and runs a small
// IndexedDB transaction.  Usage: node tools/verify_bundle.mjs

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const bundlePath = path.resolve(HERE, "../dist/neko-fake-indexeddb.js");
const source = fs.readFileSync(bundlePath, "utf8");

// A browser-like global: window is an alias of globalThis, structuredClone
// is provided by the JS runtime shim, and no Node globals are visible.
const sandbox = {
  console,
  DOMException,
  structuredClone,
  queueMicrotask,
  setTimeout,
  clearTimeout,
};
sandbox.globalThis = sandbox;
sandbox.window = sandbox;
const context = vm.createContext(sandbox);
vm.runInContext(source, context, { filename: "neko-fake-indexeddb.js" });

const expected = [
  "indexedDB", "IDBCursor", "IDBCursorWithValue", "IDBDatabase",
  "IDBFactory", "IDBIndex", "IDBKeyRange", "IDBObjectStore",
  "IDBOpenDBRequest", "IDBRecord", "IDBRequest", "IDBTransaction",
  "IDBVersionChangeEvent",
];
const missing = expected.filter((name) => typeof sandbox[name] === "undefined");
if (missing.length) {
  console.error("missing globals:", missing.join(", "));
  process.exit(1);
}
if (!vm.runInContext("indexedDB instanceof IDBFactory", context)) {
  console.error("indexedDB is not an IDBFactory instance");
  process.exit(1);
}

const request = sandbox.indexedDB.open("neko-smoke", 1);
request.onupgradeneeded = () => {
  const store = request.result.createObjectStore("kv", { keyPath: "id" });
  store.put({ id: "answer", value: 42 });
};
request.onerror = () => {
  console.error("open failed:", request.error);
  process.exit(1);
};
request.onsuccess = () => {
  const db = request.result;
  const tx = db.transaction("kv", "readonly");
  const get = tx.objectStore("kv").get("answer");
  get.onsuccess = () => {
    if (!get.result || get.result.value !== 42) {
      console.error("unexpected get result:", get.result);
      process.exit(1);
    }
    console.log("fake-indexeddb bundle OK: 13 globals, structuredClone round-trip succeeded");
    db.close();
  };
};
setTimeout(() => {
  console.error("timed out waiting for IndexedDB transaction");
  process.exit(1);
}, 5000).unref();
