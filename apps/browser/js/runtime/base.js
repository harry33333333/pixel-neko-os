/* Neko Browse v3 runtime shim: base.js
 * Original code (MIT).  Executed as a classic script right after the native
 * bindings are installed (precompiled to bytecode at build time).
 * Adds iteration helpers that are naturally written in JS and structuredClone.
 */
(function () {
  'use strict';
  var g = globalThis;

  function def(obj, name, fn) {
    try {
      Object.defineProperty(obj, name, { value: fn, writable: true, configurable: true });
    } catch (e) { /* ignore */ }
  }

  function installIndexedIterators(proto) {
    if (!proto) return;
    def(proto, Symbol.iterator, function* () {
      for (var i = 0; i < this.length; i++) yield this[i];
    });
  }

  if (typeof NodeList !== 'undefined') {
    installIndexedIterators(NodeList.prototype);
    def(NodeList.prototype, 'forEach', function (cb, thisArg) {
      if (typeof cb !== 'function') throw new TypeError('forEach callback is not a function');
      for (var i = 0; i < this.length; i++) cb.call(thisArg, this[i], i, this);
    });
    def(NodeList.prototype, 'entries', function* () {
      for (var i = 0; i < this.length; i++) yield [i, this[i]];
    });
    def(NodeList.prototype, 'keys', function* () {
      for (var i = 0; i < this.length; i++) yield i;
    });
    def(NodeList.prototype, 'values', function* () {
      for (var i = 0; i < this.length; i++) yield this[i];
    });
  }
  if (typeof HTMLCollection !== 'undefined') {
    installIndexedIterators(HTMLCollection.prototype);
  }
  if (typeof DOMTokenList !== 'undefined') {
    installIndexedIterators(DOMTokenList.prototype);
    if (!DOMTokenList.prototype.toString) {
      def(DOMTokenList.prototype, 'toString', function () { return this.value; });
    }
    def(DOMTokenList.prototype, 'forEach', function (cb, thisArg) {
      for (var i = 0; i < this.length; i++) cb.call(thisArg, this.item(i), i, this);
    });
  }
  if (typeof NamedNodeMap !== 'undefined') {
    installIndexedIterators(NamedNodeMap.prototype);
    def(NamedNodeMap.prototype, 'getNamedItemNS', NamedNodeMap.prototype.getNamedItemNS);
  }
  if (typeof CSSStyleDeclaration !== 'undefined') {
    def(CSSStyleDeclaration.prototype, Symbol.iterator, function* () {
      for (var i = 0; i < this.length; i++) yield this.item(i);
    });
  }

  /* Headers / URLSearchParams iteration built on their native forEach */
  function installForEachIterators(Ctor) {
    if (typeof Ctor === 'undefined' || !Ctor.prototype) return;
    var proto = Ctor.prototype;
    def(proto, 'entries', function () {
      var out = [];
      this.forEach(function (value, key) { out.push([key, value]); });
      return out[Symbol.iterator]();
    });
    def(proto, 'keys', function () {
      var out = [];
      this.forEach(function (value, key) { out.push(key); });
      return out[Symbol.iterator]();
    });
    def(proto, 'values', function () {
      var out = [];
      this.forEach(function (value) { out.push(value); });
      return out[Symbol.iterator]();
    });
    def(proto, Symbol.iterator, function () { return this.entries(); });
  }
  if (typeof Headers !== 'undefined') installForEachIterators(Headers);
  if (typeof URLSearchParams !== 'undefined') {
    installForEachIterators(URLSearchParams);
    /* The IDL-generated C++ dispatch implements append/delete/get/getAll/has/
     * set/sort/forEach/toString/size; iteration helpers come from above. */
  }

  if (typeof g.structuredClone !== 'function') {
    var sc = function structuredClone(value, options) {
      var seen = new Map();
      function clone(v) {
        if (v === null) return null;
        var t = typeof v;
        if (t === 'function' || t === 'symbol') {
          throw new Error('DataCloneError: ' + t + ' could not be cloned');
        }
        if (t !== 'object') return v;
        if (seen.has(v)) return seen.get(v);
        var tag = Object.prototype.toString.call(v);
        if (tag === '[object Date]') return new Date(v.getTime());
        if (tag === '[object RegExp]') return new RegExp(v.source, v.flags);
        if (tag === '[object ArrayBuffer]') {
          var ab = v.slice(0);
          seen.set(v, ab);
          return ab;
        }
        if (ArrayBuffer.isView(v)) {
          var buf = v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength);
          var copy;
          if (tag === '[object DataView]') copy = new DataView(buf);
          else copy = new v.constructor(buf);
          seen.set(v, copy);
          return copy;
        }
        if (tag === '[object Map]') {
          var m = new Map();
          seen.set(v, m);
          v.forEach(function (val, key) { m.set(clone(key), clone(val)); });
          return m;
        }
        if (tag === '[object Set]') {
          var s = new Set();
          seen.set(v, s);
          v.forEach(function (val) { s.add(clone(val)); });
          return s;
        }
        if (Array.isArray(v)) {
          var a = [];
          seen.set(v, a);
          for (var i = 0; i < v.length; i++) a.push(clone(v[i]));
          return a;
        }
        if (tag === '[object Object]') {
          var o = {};
          seen.set(v, o);
          var keys = Object.keys(v);
          for (var k = 0; k < keys.length; k++) o[keys[k]] = clone(v[keys[k]]);
          return o;
        }
        if (typeof Error !== 'undefined' && v instanceof Error) {
          var e = new Error(v.message);
          e.name = v.name;
          seen.set(v, e);
          return e;
        }
        throw new Error('DataCloneError: object of type ' + tag + ' could not be cloned');
      }
      var result = clone(value);
      return result;
    };
    try {
      Object.defineProperty(g, 'structuredClone', { value: sc, writable: true, configurable: true });
    } catch (e) { g.structuredClone = sc; }
  }

  /* window.setImmediate fallback used by some legacy bundles */
  if (typeof g.setImmediate !== 'function' && typeof g.setTimeout === 'function') {
    var immId = 1;
    try {
      Object.defineProperty(g, 'setImmediate', {
        value: function (fn) {
          var args = Array.prototype.slice.call(arguments, 1);
          return g.setTimeout.apply(null, [fn, 0].concat(args));
        }, writable: true, configurable: true
      });
      Object.defineProperty(g, 'clearImmediate', {
        value: function (id) { g.clearTimeout(id); }, writable: true, configurable: true
      });
    } catch (e) {}
  }
})();
