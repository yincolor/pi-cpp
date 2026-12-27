#include "pi_ext_virtual_modules.hpp"

#include <string>

#include "pi_ext_unsupported_js.hpp"
#include "pi_ext_node_vendor_js.hpp"

namespace pi::runtime::detail {

namespace {

const char* kBootstrap = R"PIJS((function () {
  if (!globalThis.global) globalThis.global = globalThis;
  const state = globalThis.__pi_host_bootstrap = {
    extensions: [],
    tools: [],
    commands: [],
    messageRenderers: {},
    entryRenderers: {},
    toolRenderers: [],
    toolResultExpanders: [],
    markdownTransformers: [],
    virtualModels: {},
    autocompleteProviders: [],
    terminalInputHandlers: new Map(),
    extProviders: {},
    userBashOperations: new Map(),
    nextUserBashOperationId: 1,
    nextHandlerId: 1,
    customs: new Map(),
    nextCustomId: 1,
    editorFactory: null,
    editorComponent: null,
    terminalInputEnabled: false,
  };

  const info = piHost.call("ext.sync", "node.process.info", {}) || {};

  const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  function b64FromBytes(bytes) {
    let out = "";
    for (let i = 0; i < bytes.length; i += 3) {
      const b0 = bytes[i], b1 = i + 1 < bytes.length ? bytes[i + 1] : 0, b2 = i + 2 < bytes.length ? bytes[i + 2] : 0;
      out += B64[b0 >> 2] + B64[((b0 & 3) << 4) | (b1 >> 4)];
      out += i + 1 < bytes.length ? B64[((b1 & 15) << 2) | (b2 >> 6)] : "=";
      out += i + 2 < bytes.length ? B64[b2 & 63] : "=";
    }
    return out;
  }
  function b64ToBytes(text) {
    const clean = String(text).replace(/[-_]/g, (c) => (c === "-" ? "+" : "/")).replace(/[^A-Za-z0-9+/=]/g, "");
    const out = [];
    let val = 0, bits = -8;
    for (let i = 0; i < clean.length; i++) {
      const c = clean[i];
      if (c === "=") break;
      const idx = B64.indexOf(c);
      if (idx < 0) continue;
      val = (val << 6) + idx;
      bits += 6;
      if (bits >= 0) { out.push((val >> bits) & 255); bits -= 8; }
    }
    return out;
  }
  function decodeUtf16Le(bytes) {
    let out = "";
    for (let i = 0; i + 1 < bytes.length; i += 2) out += String.fromCharCode(bytes[i] | (bytes[i + 1] << 8));
    return out;
  }
  function encodeUtf16Le(str) {
    const out = [];
    for (let i = 0; i < str.length; i++) { const c = str.charCodeAt(i); out.push(c & 255, c >> 8); }
    return out;
  }

  class Buffer extends Uint8Array {
    constructor(value, encoding, length) {
      let init;
      if (typeof value === "string") init = Buffer.from(value, encoding);
      else if (typeof value === "number") init = new Uint8Array(Math.max(0, value));
      else if (value instanceof ArrayBuffer) {
        const offset = typeof encoding === "number" ? encoding : 0;
        init = length === undefined ? new Uint8Array(value, offset) : new Uint8Array(value, offset, Number(length));
      }
      else if (value && typeof value.length === "number") {
        init = new Uint8Array(value.length);
        for (let i = 0; i < value.length; i++) init[i] = Number(value[i]) & 255;
      } else init = new Uint8Array(0);
      super(init);
    }
    get length() { return super.length; }
    toString(encoding, start, end) {
      const enc = String(encoding || "utf8").toLowerCase();
      const s = start === undefined ? 0 : Math.max(0, start);
      const e = end === undefined ? this.length : Math.min(this.length, end);
      const view = this.subarray(s, e);
      if (enc === "base64") return b64FromBytes(view);
      if (enc === "base64url") return b64FromBytes(view).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
      if (enc === "hex") {
        let out = "";
        for (let i = 0; i < view.length; i++) out += view[i].toString(16).padStart(2, "0");
        return out;
      }
      if (enc === "latin1" || enc === "binary") {
        let out = "";
        for (let i = 0; i < view.length; i++) out += String.fromCharCode(view[i]);
        return out;
      }
      if (enc === "utf16le" || enc === "ucs2" || enc === "ucs-2") return decodeUtf16Le(view);
      if (enc === "ascii") {
        let out = "";
        for (let i = 0; i < view.length; i++) out += String.fromCharCode(view[i] & 127);
        return out;
      }
      return decodeUtf8(view);
    }
    write(string, offset, length, encoding) {
      if (typeof offset === "string") { encoding = offset; offset = 0; length = this.length; }
      if (typeof length === "string") { encoding = length; length = undefined; }
      offset = offset === undefined ? 0 : offset;
      if (length === undefined) length = this.length - offset;
      const bytes = Buffer.from(String(string), encoding);
      let n = Math.max(0, Math.min(bytes.length, length, this.length - offset));
      if (n < bytes.length) {
        while (n > 0 && (bytes[n] & 0xc0) === 0x80) n--;
      }
      for (let i = 0; i < n; i++) this[offset + i] = bytes[i];
      return n;
    }
    _dv() { return new DataView(this.buffer, this.byteOffset, this.byteLength); }
    readUInt8(o = 0) { return this[o]; }
    readInt8(o = 0) { const v = this[o]; return v > 127 ? v - 256 : v; }
    readUInt16BE(o = 0) { return (this[o] << 8) | this[o + 1]; }
    readUInt16LE(o = 0) { return this[o] | (this[o + 1] << 8); }
    readInt16BE(o = 0) { const v = this.readUInt16BE(o); return v > 32767 ? v - 65536 : v; }
    readInt16LE(o = 0) { const v = this.readUInt16LE(o); return v > 32767 ? v - 65536 : v; }
    readUInt32BE(o = 0) { return ((this[o] << 24) >>> 0) + (this[o + 1] << 16) + (this[o + 2] << 8) + this[o + 3]; }
    readUInt32LE(o = 0) { return this[o] + (this[o + 1] << 8) + (this[o + 2] << 16) + ((this[o + 3] << 24) >>> 0); }
    readInt32BE(o = 0) { return this._dv().getInt32(o, false); }
    readInt32LE(o = 0) { return this._dv().getInt32(o, true); }
    readDoubleLE(o = 0) { return this._dv().getFloat64(o, true); }
    readDoubleBE(o = 0) { return this._dv().getFloat64(o, false); }
    readFloatLE(o = 0) { return this._dv().getFloat32(o, true); }
    readFloatBE(o = 0) { return this._dv().getFloat32(o, false); }
    readUIntBE(o, len) { let v = 0; for (let i = 0; i < len; i++) v = v * 256 + this[o + i]; return v; }
    readUIntLE(o, len) { let v = 0, mul = 1; for (let i = 0; i < len; i++) { v += this[o + i] * mul; mul *= 256; } return v; }
    readIntBE(o, len) { let v = this.readUIntBE(o, len); const lim = Math.pow(2, len * 8 - 1); return v >= lim ? v - lim * 2 : v; }
    readIntLE(o, len) { let v = this.readUIntLE(o, len); const lim = Math.pow(2, len * 8 - 1); return v >= lim ? v - lim * 2 : v; }
    readBigUInt64LE(o = 0) {
      const lo = BigInt(this.readUInt32LE(o)); const hi = BigInt(this.readUInt32LE(o + 4));
      return (hi << 32n) | lo;
    }
    readBigUInt64BE(o = 0) {
      const hi = BigInt(this.readUInt32BE(o)); const lo = BigInt(this.readUInt32BE(o + 4));
      return (hi << 32n) | lo;
    }
    writeUInt8(v, o = 0) { this[o] = v & 255; return o + 1; }
    writeInt8(v, o = 0) { this[o] = v & 255; return o + 1; }
    writeUInt16BE(v, o = 0) { this[o] = (v >>> 8) & 255; this[o + 1] = v & 255; return o + 2; }
    writeUInt16LE(v, o = 0) { this[o] = v & 255; this[o + 1] = (v >>> 8) & 255; return o + 2; }
    writeInt16BE(v, o = 0) { return this.writeUInt16BE(v & 65535, o); }
    writeInt16LE(v, o = 0) { return this.writeUInt16LE(v & 65535, o); }
    writeUInt32BE(v, o = 0) { this._dv().setUint32(o, v >>> 0, false); return o + 4; }
    writeUInt32LE(v, o = 0) { this._dv().setUint32(o, v >>> 0, true); return o + 4; }
    writeInt32BE(v, o = 0) { this._dv().setInt32(o, v | 0, false); return o + 4; }
    writeInt32LE(v, o = 0) { this._dv().setInt32(o, v | 0, true); return o + 4; }
    writeDoubleLE(v, o = 0) { this._dv().setFloat64(o, v, true); return o + 8; }
    writeDoubleBE(v, o = 0) { this._dv().setFloat64(o, v, false); return o + 8; }
    writeFloatLE(v, o = 0) { this._dv().setFloat32(o, v, true); return o + 4; }
    writeFloatBE(v, o = 0) { this._dv().setFloat32(o, v, false); return o + 4; }
    writeUIntBE(v, o, len) { for (let i = len - 1; i >= 0; i--) { this[o + i] = v % 256; v = Math.floor(v / 256); } return o + len; }
    writeUIntLE(v, o, len) { for (let i = 0; i < len; i++) { this[o + i] = v % 256; v = Math.floor(v / 256); } return o + len; }
    indexOf(value, byteOffset, encoding) {
      const needle = typeof value === "number" ? [value & 255] : Buffer.from(value, encoding);
      const start = byteOffset === undefined ? 0 : (byteOffset < 0 ? Math.max(0, this.length + byteOffset) : byteOffset);
      outer: for (let i = start; i + needle.length <= this.length; i++) {
        for (let j = 0; j < needle.length; j++) if (this[i + j] !== needle[j]) continue outer;
        return i;
      }
      return needle.length === 0 ? Math.min(start, this.length) : -1;
    }
    lastIndexOf(value, byteOffset, encoding) {
      const needle = typeof value === "number" ? [value & 255] : Buffer.from(value, encoding);
      let start = byteOffset === undefined ? this.length - needle.length : byteOffset;
      start = Math.min(start, this.length - needle.length);
      outer: for (let i = start; i >= 0; i--) {
        for (let j = 0; j < needle.length; j++) if (this[i + j] !== needle[j]) continue outer;
        return i;
      }
      return -1;
    }
    includes(value, byteOffset, encoding) { return this.indexOf(value, byteOffset, encoding) !== -1; }
    equals(other) { if (!other || this.length !== other.length) return false; for (let i = 0; i < this.length; i++) if (this[i] !== other[i]) return false; return true; }
    compare(other) { const n = Math.min(this.length, other.length); for (let i = 0; i < n; i++) if (this[i] !== other[i]) return this[i] < other[i] ? -1 : 1; return this.length === other.length ? 0 : (this.length < other.length ? -1 : 1); }
    copy(target, targetStart = 0, start = 0, end = this.length) {
      const n = Math.max(0, Math.min(end - start, target.length - targetStart));
      for (let i = 0; i < n; i++) target[targetStart + i] = this[start + i];
      return n;
    }
    fill(value, offset = 0, end = this.length, encoding) {
      const bytes = typeof value === "number" ? [value & 255] : Buffer.from(value, encoding);
      if (bytes.length === 0) return this;
      for (let i = offset, j = 0; i < end; i++, j = (j + 1) % bytes.length) this[i] = bytes[j];
      return this;
    }
    swap16() { for (let i = 0; i + 1 < this.length; i += 2) { const t = this[i]; this[i] = this[i + 1]; this[i + 1] = t; } return this; }
    swap32() { for (let i = 0; i + 3 < this.length; i += 4) { const a = this[i], b = this[i+1]; this[i] = this[i+3]; this[i+1] = this[i+2]; this[i+2] = b; this[i+3] = a; } return this; }
    swap64() { for (let i = 0; i + 7 < this.length; i += 8) { for (let j = 0; j < 4; j++) { const t = this[i+j]; this[i+j] = this[i+7-j]; this[i+7-j] = t; } } return this; }
    slice(start, end) { return new Buffer(super.slice(start, end)); }
    subarray(start, end) { return new Buffer(super.subarray(start, end)); }
    toJSON() { return { type: "Buffer", data: Array.from(this) }; }
    static isBuffer(value) { return value instanceof Buffer || value instanceof Uint8Array; }
    static isEncoding(enc) { return ["utf8","utf-8","hex","base64","base64url","latin1","binary","ascii","utf16le","ucs2"].includes(String(enc).toLowerCase()); }
    static from(value, encoding) {
      if (value instanceof Buffer) return new Buffer(value);
      if (typeof value === "string") {
        const enc = String(encoding || "utf8").toLowerCase();
        if (enc === "base64" || enc === "base64url") return new Buffer(b64ToBytes(value));
        if (enc === "hex") {
          const out = [];
          const s = String(value);
          for (let i = 0; i + 1 < s.length; i += 2) out.push(parseInt(s.slice(i, i + 2), 16) || 0);
          return new Buffer(out);
        }
        if (enc === "utf16le" || enc === "ucs2" || enc === "ucs-2") return new Buffer(encodeUtf16Le(value));
        if (enc === "latin1" || enc === "binary" || enc === "ascii") {
          const out = [];
          for (let i = 0; i < value.length; i++) out.push(value.charCodeAt(i) & 255);
          return new Buffer(out);
        }
        return new Buffer(encodeUtf8(value));
      }
      if (value instanceof ArrayBuffer) return new Buffer(value);
      if (value && value.buffer instanceof ArrayBuffer && typeof value.byteLength === "number") {
        const view = new Uint8Array(value.buffer, value.byteOffset || 0, value.byteLength);
        return new Buffer(view);
      }
      if (Array.isArray(value)) return new Buffer(value);
      if (value && typeof value.length === "number") return new Buffer(value);
      return new Buffer([]);
    }
    static alloc(size, fill, encoding) {
      const out = new Buffer(Number(size) || 0);
      if (fill !== undefined && out.length > 0) out.fill(fill, 0, out.length, encoding);
      return out;
    }
    static allocUnsafe(size) { return new Buffer(Number(size) || 0); }
    static allocUnsafeSlow(size) { return Buffer.allocUnsafe(size); }
    static concat(list, totalLength) {
      let total = totalLength;
      if (total === undefined) {
        total = 0;
        for (const item of list) total += item.length;
      }
      const out = new Buffer(total);
      let offset = 0;
      for (const item of list) {
        const n = Math.min(item.length, total - offset);
        for (let i = 0; i < n; i++) out[offset + i] = item[i];
        offset += n;
        if (offset >= total) break;
      }
      return out;
    }
    static byteLength(value, encoding) {
      if (typeof value === "string") return Buffer.from(value, encoding).length;
      return value && typeof value.byteLength === "number" ? value.byteLength : (value && value.length) || 0;
    }
    static compare(a, b) { return Buffer.from(a).compare(Buffer.from(b)); }
    static of(...values) { return new Buffer(values); }
  }

  function encodeUtf8(str) {
    const out = [];
    for (let i = 0; i < str.length; i++) {
      let code = str.codePointAt(i);
      if (code > 0xffff) i++;
      if (code < 0x80) out.push(code);
      else if (code < 0x800) out.push(0xc0 | (code >> 6), 0x80 | (code & 63));
      else if (code < 0x10000) out.push(0xe0 | (code >> 12), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
      else out.push(0xf0 | (code >> 18), 0x80 | ((code >> 12) & 63), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
    }
    return out;
  }

  function decodeUtf8(bytes) {
    let out = "";
    let i = 0;
    while (i < bytes.length) {
      const b = bytes[i++];
      if (b < 0x80) out += String.fromCharCode(b);
      else if (b >= 0xc0 && b < 0xe0 && i < bytes.length)
        out += String.fromCharCode(((b & 31) << 6) | (bytes[i++] & 63));
      else if (b >= 0xe0 && b < 0xf0 && i + 1 < bytes.length)
        out += String.fromCharCode(((b & 15) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63));
      else if (b >= 0xf0 && i + 2 < bytes.length) {
        const cp = ((b & 7) << 18) | ((bytes[i++] & 63) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63);
        out += String.fromCodePoint(cp);
      } else out += "\ufffd";
    }
    return out;
  }

  class TextEncoder {
    constructor() { this.encoding = "utf-8"; }
    encode(input) { return new Uint8Array(encodeUtf8(String(input === undefined ? "" : input))); }
    encodeInto(input, destination) {
      const bytes = encodeUtf8(String(input === undefined ? "" : input));
      const n = Math.min(bytes.length, destination.length);
      for (let i = 0; i < n; i++) destination[i] = bytes[i];
      let read = 0;
      for (let i = 1; i <= n; i++) {
        if ((bytes[i] & 0xC0) !== 0x80) read = i;
      }
      // Map written UTF-8 bytes back to UTF-16 code units.
      let readChars = 0, consumed = 0;
      while (readChars < String(input).length && consumed < n) {
        const code = String(input).charCodeAt(readChars);
        const size = code < 0x80 ? 1 : code < 0x800 ? 2 : (code >= 0xD800 && code <= 0xDBFF) ? 4 : 3;
        if (consumed + size > n) break;
        consumed += size;
        readChars += (code >= 0xD800 && code <= 0xDBFF) ? 2 : 1;
      }
      return { read: readChars, written: consumed };
    }
  }
  class TextDecoder {
    constructor(label, options) {
      this.encoding = String(label || "utf-8").toLowerCase();
      this.fatal = !!(options && options.fatal);
      this.ignoreBOM = !!(options && options.ignoreBOM);
      this._pending = new Uint8Array(0);
      this._bomChecked = false;
    }
    decode(input, options) {
      if (!input) input = new Uint8Array(0);
      const bytes = input instanceof Uint8Array ? input : new Uint8Array(input.buffer || input, input.byteOffset || 0, input.byteLength || input.length || 0);
      let data = bytes;
      if (this._pending.length > 0) {
        const combined = new Uint8Array(this._pending.length + bytes.length);
        combined.set(this._pending, 0);
        combined.set(bytes, this._pending.length);
        data = combined;
      }
      this._pending = new Uint8Array(0);
      const stream = !!(options && options.stream);
      let validLen = data.length;
      if (stream) {
        // Back off up to 3 bytes of an incomplete UTF-8 sequence.
        for (let back = 1; back <= 3 && back <= data.length; back++) {
          const b = data[data.length - back];
          if ((b & 0xC0) === 0x80) continue;
          const need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
          if (need > back) validLen = data.length - back;
          break;
        }
        this._pending = data.slice(validLen);
      }
      const view = data.subarray(0, validLen);
      let out = this.encoding === "utf-16le" || this.encoding === "utf16le" ? decodeUtf16Le(view) : decodeUtf8(view);
      if (!this.ignoreBOM && !this._bomChecked) {
        this._bomChecked = true;
        if (out.charCodeAt(0) === 0xFEFF) out = out.slice(1);
      }
      return out;
    }
  }

  class EventEmitter {
    constructor() { this._listeners = {}; this._maxListeners = undefined; }
    on(name, fn) { (this._listeners[name] ||= []).push(fn); return this; }
    addListener(name, fn) { return this.on(name, fn); }
    prependListener(name, fn) { (this._listeners[name] ||= []).unshift(fn); return this; }
    once(name, fn) {
      const wrap = (...args) => { this.off(name, wrap); fn(...args); };
      wrap.listener = fn;
      return this.on(name, wrap);
    }
    prependOnceListener(name, fn) {
      const wrap = (...args) => { this.off(name, wrap); fn(...args); };
      wrap.listener = fn;
      return this.prependListener(name, wrap);
    }
    off(name, fn) {
      const list = this._listeners[name];
      if (list) {
        const idx = list.findIndex((f) => f === fn || f.listener === fn);
        if (idx >= 0) list.splice(idx, 1);
      }
      return this;
    }
    removeListener(name, fn) { return this.off(name, fn); }
    removeAllListeners(name) {
      if (name === undefined) this._listeners = {};
      else delete this._listeners[name];
      return this;
    }
    emit(name, ...args) {
      const list = this._listeners[name];
      if (!list || list.length === 0) {
        if (name === "error") throw (args[0] instanceof Error ? args[0] : new Error("Unhandled error."));
        return false;
      }
      for (const fn of list.slice()) fn(...args);
      return true;
    }
    listenerCount(name) { return (this._listeners[name] || []).length; }
    listeners(name) { return (this._listeners[name] || []).map((f) => f.listener || f); }
    rawListeners(name) { return (this._listeners[name] || []).slice(); }
    eventNames() { return Object.keys(this._listeners).filter((k) => this._listeners[k].length > 0); }
    setMaxListeners(n) { this._maxListeners = n; return this; }
    getMaxListeners() { return this._maxListeners === undefined ? EventEmitter.defaultMaxListeners : this._maxListeners; }
    static once(emitter, name) {
      return new Promise((resolve, reject) => {
        const onEvent = (...args) => { cleanup(); resolve(args); };
        const onError = (err) => { cleanup(); reject(err); };
        const cleanup = () => { emitter.removeListener(name, onEvent); emitter.removeListener("error", onError); };
        emitter.once(name, onEvent);
        emitter.once("error", onError);
      });
    }
    static on(emitter, name, options) {
      const queue = [];
      const waiters = [];
      let done = false;
      const signal = options && options.signal;
      const push = (value) => {
        if (waiters.length > 0) waiters.shift()({ value, done: false });
        else queue.push(value);
      };
      const finish = (err) => {
        if (done) return;
        done = true;
        if (waiters.length > 0) waiters.shift()(err ? Promise.reject(err) : { value: undefined, done: true });
      };
      const onEvent = (...args) => push(args.length <= 1 ? args[0] : args);
      emitter.on(name, onEvent);
      if (signal) {
        if (signal.aborted) finish(signal.reason || new Error("AbortError"));
        else signal.addEventListener("abort", () => finish(signal.reason || Object.assign(new Error("The operation was aborted"), { name: "AbortError" })), { once: true });
      }
      return {
        [Symbol.asyncIterator]() {
          return {
            next() {
              if (queue.length > 0) return Promise.resolve({ value: queue.shift(), done: false });
              if (done) return Promise.resolve({ value: undefined, done: true });
              return new Promise((resolve) => waiters.push(resolve));
            },
            return() {
              emitter.removeListener(name, onEvent);
              done = true;
              return Promise.resolve({ value: undefined, done: true });
            },
          };
        },
      };
    }
  }
  EventEmitter.defaultMaxListeners = 10;

  class AbortSignal {
    constructor() { this.aborted = false; this.reason = undefined; this._listeners = {}; }
    addEventListener(name, fn, options) {
      (this._listeners[name] ||= []).push(fn);
      if (options && options.once) {
        const idx = this._listeners[name].length - 1;
        this._listeners[name][idx] = (...args) => { this.removeEventListener(name, fn); fn(...args); };
      }
    }
    removeEventListener(name, fn) { if (this._listeners[name]) this._listeners[name] = this._listeners[name].filter((f) => f !== fn); }
    dispatchEvent(ev) { for (const fn of (this._listeners[ev.type] || []).slice()) fn(ev); return true; }
    throwIfAborted() { if (this.aborted) throw (this.reason || new Error("AbortError")); }
  }
  class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(reason) {
      if (this.signal.aborted) return;
      this.signal.aborted = true;
      this.signal.reason = reason === undefined ? Object.assign(new Error("This operation was aborted"), { name: "AbortError" }) : reason;
      this.signal.dispatchEvent({ type: "abort", target: this.signal });
    }
  }
  globalThis.AbortController = AbortController;
  globalThis.AbortSignal = AbortSignal;
  if (!globalThis.Event) {
    class Event {
      constructor(type, options) {
        options = options || {};
        this.type = String(type); this.bubbles = !!options.bubbles; this.cancelable = !!options.cancelable;
        this.composed = !!options.composed; this.defaultPrevented = false; this.target = null;
        this.currentTarget = null; this.eventPhase = 0; this.isTrusted = false;
        this.timeStamp = Date.now();
        this._stop = false; this._stopImmediate = false;
      }
      preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
      stopPropagation() { this._stop = true; }
      stopImmediatePropagation() { this._stop = true; this._stopImmediate = true; }
      composedPath() { return []; }
    }
    globalThis.Event = Event;
  }
  if (!globalThis.CustomEvent) {
    class CustomEvent extends globalThis.Event {
      constructor(type, options) { super(type, options); this.detail = options && options.detail !== undefined ? options.detail : null; }
    }
    globalThis.CustomEvent = CustomEvent;
  }
  if (!globalThis.EventTarget) {
    class EventTarget {
      constructor() { this._listeners = {}; }
      addEventListener(type, fn, options) {
        const list = (this._listeners[type] ||= []);
        if (!list.includes(fn)) list.push(fn);
      }
      removeEventListener(type, fn) {
        const list = this._listeners[type];
        if (list) this._listeners[type] = list.filter((f) => f !== fn);
      }
      dispatchEvent(event) {
        if (!event || !event.type) return true;
        event.target = this; event.currentTarget = this;
        for (const fn of (this._listeners[event.type] || []).slice()) {
          if (typeof fn === "function") fn.call(this, event);
          else if (fn && typeof fn.handleEvent === "function") fn.handleEvent(event);
        }
        return !event.defaultPrevented;
      }
    }
    globalThis.EventTarget = EventTarget;
  }
  if (!globalThis.structuredClone) {
    globalThis.structuredClone = function structuredClone(value) {
      const seen = new WeakMap();
      function clone(v) {
        if (v === null || typeof v !== "object") return v;
        if (seen.has(v)) return seen.get(v);
        if (v instanceof Date) return new Date(v.getTime());
        if (v instanceof RegExp) return new RegExp(v.source, v.flags);
        if (v instanceof ArrayBuffer) return v.slice(0);
        if (ArrayBuffer.isView(v)) {
          if (v instanceof DataView) return new DataView(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength));
          return new v.constructor(v);
        }
        if (Array.isArray(v)) {
          const arr = [];
          seen.set(v, arr);
          for (let i = 0; i < v.length; i++) arr[i] = clone(v[i]);
          return arr;
        }
        if (v instanceof Map) {
          const m = new Map(); seen.set(v, m);
          for (const [k, val] of v) m.set(clone(k), clone(val));
          return m;
        }
        if (v instanceof Set) {
          const st = new Set(); seen.set(v, st);
          for (const val of v) st.add(clone(val));
          return st;
        }
        const out = {};
        seen.set(v, out);
        for (const k of Object.keys(v)) out[k] = clone(v[k]);
        return out;
      }
      return clone(value);
    };
  }
  if (!globalThis.ReadableStream) {
    class PiReadableStream {
      constructor(source) {
        this._queue = []; this._waiters = []; this._closed = false; this._errored = null;
        this._controller = { enqueue: (c) => this._enqueue(c), close: () => this._close(), error: (e) => this._error(e) };
        if (source && typeof source.start === "function") { try { source.start(this._controller); } catch (e) { this._error(e); } }
      }
      _enqueue(c) { if (this._waiters.length) this._waiters.shift()({ value: c, done: false }); else this._queue.push(c); }
      _close() { this._closed = true; while (this._waiters.length) this._waiters.shift()({ value: undefined, done: true }); }
      _error(e) { this._errored = e; while (this._waiters.length) this._waiters.shift()(Promise.reject(e)); }
      getReader() {
        return {
          read: () => {
            if (this._queue.length) return Promise.resolve({ value: this._queue.shift(), done: false });
            if (this._errored) return Promise.reject(this._errored);
            if (this._closed) return Promise.resolve({ value: undefined, done: true });
            return new Promise((resolve) => this._waiters.push(resolve));
          },
          releaseLock: () => {}, cancel: async () => { this._close(); },
        };
      }
      [Symbol.asyncIterator]() { const r = this.getReader(); return { next: () => r.read(), return: async () => ({ value: undefined, done: true }) }; }
    }
    globalThis.ReadableStream = PiReadableStream;
  }
  if (!globalThis.WritableStream) {
    class PiWritableStream {
      constructor(sink) { this._sink = sink || {}; this._closed = false; this._controller = { error: (e) => { if (this._sink.abort) this._sink.abort(e); } }; }
      getWriter() {
        return {
          write: async (chunk) => { if (this._sink.write) await this._sink.write(chunk, this._controller); },
          close: async () => { this._closed = true; if (this._sink.close) await this._sink.close(); },
          abort: async (reason) => { if (this._sink.abort) await this._sink.abort(reason); },
          releaseLock: () => {},
        };
      }
      async abort(reason) { if (this._sink.abort) await this._sink.abort(reason); }
      async close() { this._closed = true; if (this._sink.close) await this._sink.close(); }
    }
    globalThis.WritableStream = PiWritableStream;
  }
  if (!globalThis.TransformStream) {
    class PiTransformStream {
      constructor(transformer) {
        this._transformer = transformer || {};
        this.readable = new globalThis.ReadableStream();
        this.writable = new globalThis.WritableStream({
          write: async (chunk) => {
            if (this._transformer.transform) await this._transformer.transform(chunk, { enqueue: (c) => this.readable._enqueue(c), error: (e) => this.readable._error(e), terminate: () => {} });
            else this.readable._enqueue(chunk);
          },
          close: async () => { if (this._transformer.flush) await this._transformer.flush({ enqueue: (c) => this.readable._enqueue(c) }); this.readable._close(); },
          abort: async (err) => { this.readable._error(err); },
        });
      }
    }
    globalThis.TransformStream = PiTransformStream;
  }

  function formatArgs(fmt, args) {
    let i = 0;
    const text = String(fmt).replace(/%[sdjio%]/g, (m) => {
      if (m === "%%") return "%";
      if (i >= args.length) return m;
      const value = args[i++];
      if (m === "%d" || m === "%i") return String(parseInt(value, 10));
      if (m === "%f") return String(Number(value));
      if (m === "%j") { try { return JSON.stringify(value); } catch (_) { return "[Circular]"; } }
      if (m === "%o") return (() => { try { return JSON.stringify(value); } catch (_) { return String(value); } })();
      return String(value);
    });
    if (i >= args.length) return text;
    const rest = args.slice(i).map((v) => typeof v === "string" ? v : (() => { try { return JSON.stringify(v); } catch (_) { return String(v); } })());
    return fmt === undefined ? rest.join(" ") : text + (text ? " " : "") + rest.join(" ");
  }
  const consoleState = { times: {}, counts: {} };
  const consoleObj = {
    log(...args) { piHost.call("ext.sync", "node.stdout.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    info(...args) { consoleObj.log(...args); },
    debug(...args) { consoleObj.log(...args); },
    warn(...args) { piHost.call("ext.sync", "node.stderr.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    error(...args) { piHost.call("ext.sync", "node.stderr.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    dir(value) { consoleObj.log(value); },
    trace(...args) { piHost.call("ext.sync", "node.stderr.write", { text: "Trace: " + formatArgs(args.shift(), args) + "\n" }); },
    assert(cond, ...args) { if (!cond) piHost.call("ext.sync", "node.stderr.write", { text: "Assertion failed" + (args.length ? ": " + formatArgs(args.shift(), args) : "") + "\n" }); },
    time(label = "default") { consoleState.times[label] = Date.now(); },
    timeEnd(label = "default") { const start = consoleState.times[label]; delete consoleState.times[label]; if (start !== undefined) consoleObj.log(label + ": " + (Date.now() - start) + "ms"); },
    count(label = "default") { consoleState.counts[label] = (consoleState.counts[label] || 0) + 1; consoleObj.log(label + ": " + consoleState.counts[label]); },
    countReset(label = "default") { delete consoleState.counts[label]; },
    group(...args) { if (args.length) consoleObj.log(...args); },
    groupEnd() {},
    table(value) { consoleObj.log(value); },
  };
  globalThis.console = consoleObj;

  globalThis.btoa = (value) => b64FromBytes(encodeUtf8(String(value)));
  globalThis.atob = (value) => decodeUtf8(b64ToBytes(String(value)));

  class Blob {
    constructor(parts, options) {
      const bytes = [];
      for (const part of (parts || [])) {
        if (part instanceof Blob) for (const b of part._bytes) bytes.push(b);
        else if (part instanceof Uint8Array) for (const b of part) bytes.push(b);
        else if (typeof part === "string") for (const b of encodeUtf8(part)) bytes.push(b);
        else for (const b of encodeUtf8(String(part))) bytes.push(b);
      }
      this._bytes = new Uint8Array(bytes);
      this.size = this._bytes.length;
      this.type = String((options && options.type) || "").toLowerCase();
    }
    async text() { return decodeUtf8(this._bytes); }
    async arrayBuffer() { const copy = new Uint8Array(this._bytes); return copy.buffer; }
    slice(start = 0, end = this.size, type = "") { return new Blob([this._bytes.subarray(start, end)], { type }); }
  }
  globalThis.Blob = Blob;

  class HeaderList {
    constructor(init) {
      this._map = {};
      if (init instanceof HeaderList) for (const [k, v] of init.entries()) this.append(k, v);
      else if (Array.isArray(init)) for (const pair of init) this.append(pair[0], pair[1]);
      else if (init && typeof init === "object") for (const k of Object.keys(init)) this.append(k, init[k]);
    }
    append(k, v) { const key = String(k).toLowerCase(); const val = String(v); this._map[key] = this._map[key] ? this._map[key] + ", " + val : val; }
    set(k, v) { this._map[String(k).toLowerCase()] = String(v); }
    get(k) { const v = this._map[String(k).toLowerCase()]; return v === undefined ? null : v; }
    has(k) { return Object.prototype.hasOwnProperty.call(this._map, String(k).toLowerCase()); }
    delete(k) { delete this._map[String(k).toLowerCase()]; }
    forEach(fn) { for (const [k, v] of this.entries()) fn(v, k, this); }
    entries() { return Object.keys(this._map).map((k) => [k, this._map[k]])[Symbol.iterator](); }
    keys() { return Object.keys(this._map)[Symbol.iterator](); }
    values() { return Object.keys(this._map).map((k) => this._map[k])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
  }
  class Headers extends HeaderList {}
  globalThis.Headers = Headers;

  class Request {
    constructor(input, init) {
      init = init || {};
      if (input instanceof Request) {
        this.url = input.url; this.method = init.method || input.method;
        this.headers = new Headers(init.headers || input.headers);
        this._body = init.body !== undefined ? init.body : input._body;
      } else {
        this.url = String(input);
        this.method = String(init.method || "GET").toUpperCase();
        this.headers = new Headers(init.headers);
        this._body = init.body;
      }
      this.signal = init.signal;
    }
    async text() { return this._body === undefined || this._body === null ? "" : (this._body instanceof Blob ? this._body.text() : String(this._body)); }
    async json() { return JSON.parse(await this.text()); }
  }
class URLSearchParams {
  constructor(init) {
    this._entries = [];
    if (init instanceof URLSearchParams) this._entries = init._entries.map((e) => [e[0], e[1]]);
    else if (typeof init === "string") this._parse(init);
    else if (Array.isArray(init)) for (const pair of init) this.append(pair[0], pair[1]);
    else if (init && typeof init === "object") for (const k of Object.keys(init)) this.append(k, init[k]);
  }
  _parse(text) {
    const s = String(text || "").replace(/^\?/, "");
    if (!s) return;
    for (const pair of s.split("&")) {
      if (!pair) continue;
      const idx = pair.indexOf("=");
      const rawK = idx >= 0 ? pair.slice(0, idx) : pair;
      const rawV = idx >= 0 ? pair.slice(idx + 1) : "";
      this.append(decodeURIComponent(rawK.replace(/\+/g, " ")), decodeURIComponent(rawV.replace(/\+/g, " ")));
    }
  }
  append(name, value) { this._entries.push([String(name), String(value)]); }
  set(name, value) {
    const key = String(name), val = String(value);
    let found = false;
    this._entries = this._entries.filter((e) => {
      if (e[0] !== key) return true;
      if (!found) { found = true; e[1] = val; return true; }
      return false;
    });
    if (!found) this._entries.push([key, val]);
  }
  get(name) { const found = this._entries.find((e) => e[0] === String(name)); return found ? found[1] : null; }
  getAll(name) { return this._entries.filter((e) => e[0] === String(name)).map((e) => e[1]); }
  has(name) { return this._entries.some((e) => e[0] === String(name)); }
  delete(name) { this._entries = this._entries.filter((e) => e[0] !== String(name)); }
  sort() { this._entries.sort((a, b) => a[0] < b[0] ? -1 : (a[0] > b[0] ? 1 : 0)); }
  forEach(fn) { for (const [k, v] of this._entries) fn(v, k, this); }
  entries() { return this._entries.map((e) => [e[0], e[1]])[Symbol.iterator](); }
  keys() { return this._entries.map((e) => e[0])[Symbol.iterator](); }
  values() { return this._entries.map((e) => e[1])[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  toString() {
    return this._entries.map(([k, v]) => encodeURIComponent(k).replace(/%20/g, "+") + "=" + encodeURIComponent(v).replace(/%20/g, "+")).join("&");
  }
  get size() { return this._entries.length; }
}
class URL {
  constructor(input, base) {
    let value = String(input);
    if (base) {
      const b = new URL(base);
      if (!/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(value)) {
        if (value.startsWith("/")) value = b.protocol + "//" + b.host + value;
        else value = b.protocol + "//" + b.host + (b.pathname.substring(0, b.pathname.lastIndexOf("/") + 1)) + value;
      }
    }
    const match = /^([a-zA-Z][a-zA-Z0-9+.-]*:)\/\/([^/?#]*)([^?#]*)(?:\?([^#]*))?(?:#(.*))?$/.exec(value);
    if (match) {
      this.protocol = match[1];
      this.host = match[2];
      const at = this.host.lastIndexOf("@");
      this.username = at >= 0 ? this.host.slice(0, at).split(":")[0] : "";
      this.password = at >= 0 ? (this.host.slice(0, at).split(":")[1] || "") : "";
      const hostPart = at >= 0 ? this.host.slice(at + 1) : this.host;
      const colon = hostPart.lastIndexOf(":");
      this.hostname = colon > 0 ? hostPart.slice(0, colon) : hostPart;
      this.port = colon > 0 ? hostPart.slice(colon + 1) : "";
      this.pathname = match[3] || "/";
      this.search = match[4] !== undefined ? "?" + match[4] : "";
      this.hash = match[5] !== undefined ? "#" + match[5] : "";
    } else {
      this.protocol = ""; this.host = ""; this.username = ""; this.password = "";
      this.hostname = ""; this.port = ""; this.pathname = value; this.search = ""; this.hash = "";
    }
    this._searchParams = new URLSearchParams(this.search);
  }
  get searchParams() { return this._searchParams; }
  get search() { const s = this._searchParams ? this._searchParams.toString() : ""; return s ? "?" + s : ""; }
  set search(value) { this._searchParams = new URLSearchParams(value); }
  get href() {
    const auth = this.username ? (this.username + (this.password ? ":" + this.password : "") + "@") : "";
    const port = this.port ? ":" + this.port : "";
    return this.protocol + "//" + auth + this.hostname + port + this.pathname + this.search + this.hash;
  }
  set href(v) {
    const copy = new URL(v);
    this.protocol = copy.protocol; this.host = copy.host; this.hostname = copy.hostname;
    this.port = copy.port; this.pathname = copy.pathname; this.search = copy.search;
    this.hash = copy.hash; this._searchParams = new URLSearchParams(this.search);
  }
  get origin() { return this.protocol && this.host ? this.protocol + "//" + this.host : "null"; }
  toString() { return this.href; }
  toJSON() { return this.href; }
  static canParse(input, base) { try { new URL(input, base); return true; } catch (_) { return false; } }
}
  globalThis.URLSearchParams = URLSearchParams;
  globalThis.URL = URL;

  globalThis.Request = Request;

  class Response {
    constructor(body, init) {
      init = init || {};
      this.status = init.status === undefined ? 200 : init.status;
      this.statusText = init.statusText || "";
      this.ok = this.status >= 200 && this.status < 300;
      this.headers = new Headers(init.headers);
      this.url = init.url || "";
      this.redirected = !!init.redirected;
      this.bodyUsed = false;
      this._streamBody = body && typeof body.getReader === "function" ? body : null;
      this._bodyStream = null;
      this._body = body === undefined || body === null ? "" : body;
    }
    get body() {
      if (this._streamBody) return this._streamBody;
      if (this._bodyStream) return this._bodyStream;
      const value = this._body;
      let bytes;
      if (value instanceof Blob) bytes = new Uint8Array(value._bytes);
      else if (value instanceof Uint8Array) bytes = new Uint8Array(value);
      else bytes = new Uint8Array(encodeUtf8(String(value)));
      this._bodyStream = new globalThis.ReadableStream({
        start(controller) {
          if (bytes.length > 0) controller.enqueue(bytes);
          controller.close();
        },
      });
      return this._bodyStream;
    }
    async _consumeBytes() {
      if (this.bodyUsed) throw new TypeError("Body is unusable: Body has already been read");
      this.bodyUsed = true;
      if (this._streamBody) {
        const reader = this._streamBody.getReader();
        const chunks = [];
        let total = 0;
        while (true) {
          const step = await reader.read();
          if (!step || step.done) break;
          const chunk = step.value instanceof Uint8Array ? step.value : new Uint8Array(step.value || []);
          chunks.push(chunk);
          total += chunk.length;
        }
        const out = new Uint8Array(total);
        let offset = 0;
        for (const chunk of chunks) { out.set(chunk, offset); offset += chunk.length; }
        return out;
      }
      const value = this._body;
      if (value instanceof Blob) return new Uint8Array(value._bytes);
      if (value instanceof Uint8Array) return new Uint8Array(value);
      if (value instanceof ArrayBuffer) return new Uint8Array(value.slice(0));
      return new Uint8Array(encodeUtf8(String(value)));
    }
    async text() { return decodeUtf8(await this._consumeBytes()); }
    async json() { return JSON.parse(await this.text()); }
    async arrayBuffer() {
      const bytes = await this._consumeBytes();
      return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
    }
    clone() {
      if (this._streamBody) throw new TypeError("Response.clone is not supported for streaming bodies");
      return new Response(this._body, { status: this.status, statusText: this.statusText, headers: this.headers, url: this.url, redirected: this.redirected });
    }
  }
  globalThis.Response = Response;

  class FormData {
    constructor() { this._entries = []; }
    append(name, value) { this._entries.push([String(name), value]); }
    set(name, value) { this.delete(name); this.append(name, value); }
    get(name) { const found = this._entries.find((e) => e[0] === String(name)); return found ? found[1] : null; }
    getAll(name) { return this._entries.filter((e) => e[0] === String(name)).map((e) => e[1]); }
    has(name) { return this._entries.some((e) => e[0] === String(name)); }
    delete(name) { this._entries = this._entries.filter((e) => e[0] !== String(name)); }
    forEach(fn) { for (const [k, v] of this._entries) fn(v, k, this); }
    entries() { return this._entries[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
  }
  globalThis.FormData = FormData;

  globalThis.fetch = async (input, init) => {
    const request = input instanceof Request ? input : new Request(input, init);
    let bodyBase64 = "";
    if (request._body !== undefined && request._body !== null) {
      if (request._body instanceof Uint8Array) bodyBase64 = b64FromBytes(request._body);
      else if (request._body instanceof Blob) bodyBase64 = b64FromBytes(await new Uint8Array(await request._body.arrayBuffer()));
      else bodyBase64 = b64FromBytes(encodeUtf8(String(request._body)));
    }
    const headers = [];
    for (const [k, v] of request.headers.entries()) headers.push({ name: k, value: v });
    const timeoutMs = init && init.timeout ? Number(init.timeout) : (request.timeout ? Number(request.timeout) : 30000);
    const signal = (init && init.signal) || request.signal || undefined;
    const started = piHost.call("ext.sync", "node.fetchStart", {
      url: request.url, method: request.method, headers, bodyBase64, timeoutMs,
    });
    if (!started || typeof started.streamId !== "number") {
      const result = piHost.call("ext.sync", "node.fetch", {
        url: request.url, method: request.method, headers, bodyBase64, timeoutMs,
      }) || {};
      if (result.error) {
        const err = new TypeError("fetch failed: " + result.error);
        err.cause = result.error;
        throw err;
      }
      const responseHeaders = new Headers();
      for (const h of result.headers || []) responseHeaders.append(h.name, h.value);
      const bytes = Buffer.from(String(result.bodyBase64 || ""), "base64");
      return new Response(bytes, { status: result.status, headers: responseHeaders, url: request.url });
    }
    const streamId = started.streamId;
    const callHost = (op, payload) => {
      try { return piHost.call("ext.sync", op, payload); } catch (_) { return undefined; }
    };
    let disposed = false;
    let abortListener = null;
    const abortRequest = () => { callHost("node.fetchAbort", { streamId }); };
    if (signal) {
      if (signal.aborted) abortRequest();
      else if (typeof signal.addEventListener === "function") {
        abortListener = abortRequest;
        signal.addEventListener("abort", abortListener);
      }
    }
    const dispose = () => {
      if (disposed) return;
      disposed = true;
      if (signal && abortListener && typeof signal.removeEventListener === "function") {
        try { signal.removeEventListener("abort", abortListener); } catch (_) {}
      }
      callHost("node.fetchDispose", { streamId });
    };
    const abortError = () => {
      const err = new Error("The operation was aborted");
      err.name = "AbortError";
      return err;
    };
    const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
    let pending = null;
    while (true) {
      if (signal && signal.aborted) { abortRequest(); dispose(); throw abortError(); }
      const poll = callHost("node.fetchPoll", { streamId });
      if (!poll) { dispose(); const err = new TypeError("fetch failed: stream poll unavailable"); throw err; }
      if (poll.ready) { pending = poll; break; }
      await delay(2);
    }
    if (pending.error && !pending.status) {
      dispose();
      const err = (pending.error === "aborted" || (signal && signal.aborted)) ? abortError() : new TypeError("fetch failed: " + pending.error);
      if (pending.error !== "aborted") err.cause = pending.error;
      throw err;
    }
    const responseHeaders = new Headers();
    for (const h of pending.headers || []) responseHeaders.append(h.name, h.value);
    let chunks = Array.isArray(pending.chunks) ? pending.chunks.slice() : [];
    let streamDone = !!pending.done;
    let streamError = pending.error ? String(pending.error) : "";
    let bodyClosed = false;
    let bodyDisposed = false;
    const disposeBody = () => {
      if (bodyDisposed) return;
      bodyDisposed = true;
      dispose();
    };
    const bodyStream = new globalThis.ReadableStream({
      start(controller) {
        const pump = () => {
          if (bodyClosed) return;
          try {
            while (chunks.length > 0) {
              const buf = Buffer.from(String(chunks.shift()), "base64");
              const bytes = new Uint8Array(buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength));
              if (bytes.length > 0) controller.enqueue(bytes);
            }
            if (streamError) {
              bodyClosed = true;
              disposeBody();
              const err = streamError === "aborted" ? abortError() : new Error(streamError);
              controller.error(err);
              return;
            }
            if (streamDone) {
              bodyClosed = true;
              disposeBody();
              controller.close();
              return;
            }
            if (signal && signal.aborted) {
              bodyClosed = true;
              disposeBody();
              controller.error(abortError());
              return;
            }
            const poll = callHost("node.fetchPoll", { streamId }) || { done: true, error: "fetch stream disposed" };
            if (Array.isArray(poll.chunks)) chunks = poll.chunks.slice();
            if (poll.error) streamError = String(poll.error);
            if (poll.done) streamDone = true;
            setTimeout(pump, streamDone ? 0 : 2);
          } catch (error) {
            bodyClosed = true;
            disposeBody();
            controller.error(error);
          }
        };
        setTimeout(pump, 0);
      },
      cancel() {
        bodyClosed = true;
        disposeBody();
      },
    });
    return new Response(bodyStream, {
      status: pending.status || 200,
      headers: responseHeaders,
      url: request.url,
    });
  };

  globalThis.Buffer = Buffer;
  globalThis.TextEncoder = TextEncoder;
  globalThis.TextDecoder = TextDecoder;
  globalThis.EventEmitter = EventEmitter;

  const processStart = Date.now();
  let currentCwd = info.cwd;
  const proc = {
    cwd: () => currentCwd,
    chdir: (dir) => { const next = piHost.call("ext.sync", "node.process.chdir", String(dir)); if (next) currentCwd = next; },
    env: info.env || {},
    argv: info.argv || [],
    execArgv: info.execArgv || [],
    argv0: info.argv0 || "pi-cpp",
    platform: info.platform || "linux",
    arch: info.arch || "x64",
    version: info.version || "v20.0.0-pi-cpp",
    versions: info.versions || {},
    pid: info.pid || 1,
    ppid: info.ppid || 1,
    title: "pi-cpp",
    exitCode: undefined,
    nextTick: (fn, ...args) => { Promise.resolve().then(() => fn(...args)); },
    hrtime: Object.assign((prev) => {
      const ms = Date.now();
      const sec = Math.floor(ms / 1000);
      const nano = (ms % 1000) * 1000000;
      if (prev) return [sec - prev[0], nano - prev[1]];
      return [sec, nano];
    }, { bigint: () => BigInt(Date.now()) * 1000000n }),
    on: () => proc,
    once: () => proc,
    off: () => proc,
    addListener: () => proc,
    removeListener: () => proc,
    removeAllListeners: () => proc,
    emit: () => false,
    listeners: () => [],
    emitWarning: () => {},
    stdout: { write: (s) => { piHost.call("ext.sync", "node.stdout.write", String(s)); return true; } },
    stderr: { write: (s) => { piHost.call("ext.sync", "node.stderr.write", String(s)); return true; } },
    exit: (code) => { const err = new Error("process.exit(" + (code === undefined ? 0 : code) + ")"); err.code = "ERR_PI_UNSUPPORTED"; throw err; },
    binding: (name) => { const err = new Error("process.binding(" + name + ") is not supported in pi-cpp QuickJS extensions"); err.code = "ERR_PI_UNSUPPORTED"; throw err; },
    dlopen: (filename) => { const err = new Error("process.dlopen(" + (filename || "") + ") is not supported in pi-cpp QuickJS extensions"); err.code = "ERR_PI_UNSUPPORTED"; throw err; },
    kill: () => true,
    umask: () => 18,
    uptime: () => (Date.now() - processStart) / 1000,
    memoryUsage: () => ({ rss: 0, heapTotal: 0, heapUsed: 0, external: 0, arrayBuffers: 0 }),
    cpuUsage: () => ({ user: 0, system: 0 }),
    release: { name: "node" },
    features: {},
    noDeprecation: false,
  };
  globalThis.process = proc;

  const __piNativeSetTimeout = globalThis.setTimeout;
  const __piNativeClearTimeout = globalThis.clearTimeout;
  globalThis.setTimeout = function(fn, ms, ...args) {
    const id = __piNativeSetTimeout(fn, ms, ...args);
    const handle = { id, unref() { return this; }, ref() { return this; }, hasRef() { return false; }, refresh() { return this; } };
    handle[Symbol.toPrimitive] = () => id;
    return handle;
  };
  globalThis.clearTimeout = function(handle) {
    if (handle && typeof handle === "object" && handle.id !== undefined) __piNativeClearTimeout(handle.id);
    else __piNativeClearTimeout(handle);
  };
  globalThis.setImmediate = (fn, ...args) => setTimeout(fn, 0, ...args);
  globalThis.clearImmediate = (id) => clearTimeout(id);
  globalThis.queueMicrotask = (fn) => Promise.resolve().then(fn);
  globalThis.setInterval = (fn, ms, ...args) => {
    let stopped = false;
    let handle = 0;
    const tick = () => {
      if (stopped) return;
      fn(...args);
      if (!stopped) handle = setTimeout(tick, Math.max(1, Number(ms) || 0));
    };
    handle = setTimeout(tick, Math.max(1, Number(ms) || 0));
    return { id: handle, unref() { return this; }, ref() { return this; } };
  };
  globalThis.clearInterval = (handle) => {
    if (handle && typeof handle === "object") {
      handle.unref = () => handle;
      clearTimeout(handle.id);
    }
  };

  function makeModelRegistry(snap) {
    const models = Array.isArray(snap.allModels) ? snap.allModels : (Array.isArray(snap.models) ? snap.models : []);
    function modelCallAsync(op, params) {
      return Promise.resolve().then(() => {
        if (typeof piHost === "undefined") return {};
        if (typeof piHost.callAsync === "function") return piHost.callAsync("ext.sync", op, params || {});
        if (typeof piHost.call === "function") return piHost.call("ext.sync", op, params || {});
        return {};
      });
    }
    function find(provider, id) {
      if (provider && typeof provider === "object") {
        id = provider.id;
        provider = provider.provider;
      }
      const direct = models.find((m) => m && m.provider === provider && m.id === id);
      if (direct) return direct;
      const reg = state.extProviders && state.extProviders[provider];
      const list = reg && reg.config && Array.isArray(reg.config.models) ? reg.config.models : [];
      return list.find((m) => m && (m.id === id || m === id));
    }
    function providerView(name) {
      const base = models.filter((m) => m && m.provider === name);
      const reg = state.extProviders && state.extProviders[name];
      if (reg && reg.config) {
        const out = Object.assign({ id: name, name: name, models: base }, reg.config);
        if (!Array.isArray(out.models) || out.models.length === 0) out.models = base;
        return out;
      }
      if (base.length > 0) return { id: name, name: name, models: base };
      if (name === "anthropic") return { id: name, name: "Anthropic", api: "anthropic-messages", models: [] };
      return undefined;
    }
    return {
      find,
      get: (provider, id) => find(provider, id),
      getAll: () => models.slice(),
      getAvailable: () => models.slice(),
      getModelsOfType: (type, provider) => {
        const wanted = type === undefined || type === null || type === "" ? "chat" : String(type);
        return models.filter((m) => m && String(m.type || "chat") === wanted &&
          (provider === undefined || provider === null || m.provider === String(provider)));
      },
      getAvailableOfType: async function(type, provider) { return this.getModelsOfType(type, provider); },
      getModelOfType: function(type, provider, id) {
        if (typeof provider !== "string" || typeof id !== "string") {
          throw new Error("models.getModelOfType(type, provider, id) expects three strings");
        }
        return this.getModelsOfType(type, provider).find((m) => m.id === id);
      },
      classify: async function(model, context, options) {
        if (!model || typeof model !== "object" || typeof model.provider !== "string" || typeof model.id !== "string") {
          throw new Error("models.classify() expects a classifier model as its first argument");
        }
        const opts = options && typeof options === "object" ? options : {};
        const command = Object.assign({}, opts, { provider: model.provider, model: model.id, context: context && typeof context === "object" ? context : {} });
        try {
          const out = await modelCallAsync("models.classify", command);
          if (out && typeof out === "object" && out.error) {
            return { api: String(model.api || ""), provider: model.provider, model: model.id, answers: {}, stopReason: "error", errorMessage: String(out.error), timestamp: Date.now() };
          }
          return out;
        } catch (error) {
          return { api: String(model.api || ""), provider: model.provider, model: model.id, answers: {}, stopReason: "error", errorMessage: error && error.message ? error.message : String(error), timestamp: Date.now() };
        }
      },
      generateImages: async function(model, context, options) {
        if (!model || typeof model !== "object" || typeof model.provider !== "string" || typeof model.id !== "string") {
          throw new Error("models.generateImages() expects an image model as its first argument");
        }
        const opts = options && typeof options === "object" ? options : {};
        const command = Object.assign({}, opts, { provider: model.provider, model: model.id });
        if (context && typeof context === "object") {
          if (Array.isArray(context.input)) command.input = context.input;
          else if (context.prompt !== undefined) command.prompt = context.prompt;
        }
        try {
          const out = await modelCallAsync("models.generateImages", command);
          if (out && typeof out === "object" && out.error) {
            return { api: String(model.api || ""), provider: model.provider, model: model.id, output: [], stopReason: "error", errorMessage: String(out.error), timestamp: Date.now() };
          }
          return out;
        } catch (error) {
          return { api: String(model.api || ""), provider: model.provider, model: model.id, output: [], stopReason: "error", errorMessage: error && error.message ? error.message : String(error), timestamp: Date.now() };
        }
      },
      getProvider: (name) => providerView(String(name || "")),
      getRegisteredProviderConfig: (name) => {
        const reg = state.extProviders && state.extProviders[String(name || "")];
        return reg ? reg.config : undefined;
      },
      getRegisteredNativeProvider: (name) => {
        const reg = state.extProviders && state.extProviders[String(name || "")];
        return reg ? reg.native : undefined;
      },
      getRegisteredProviderIds: () => Object.keys(state.extProviders || {}),
      registerProvider: (providerOrName, config) => {
        if (typeof providerOrName === "string") {
          state.extProviders[String(providerOrName)] = { config: config === undefined ? {} : config, native: undefined };
        } else if (providerOrName && typeof providerOrName === "object") {
          const name = String(providerOrName.name || providerOrName.id || "");
          if (name) state.extProviders[name] = { config: providerOrName, native: undefined };
        }
      },
      unregisterProvider: (name) => { delete state.extProviders[String(name || "")]; },
      resolve(query) {
        if (!query) return undefined;
        if (typeof query === "string") {
          const slash = query.indexOf("/");
          if (slash > 0) {
            const found = find(query.slice(0, slash), query.slice(slash + 1));
            if (found) return found;
          }
          return models.find((m) => m && (m.id === query || m.name === query));
        }
        if (typeof query === "object") return find(query.provider, query.id);
        return undefined;
      },
    };
  }

  const noopTheme = new Proxy({}, {
    get(_t, prop) {
      if (prop === "fg" || prop === "bg") return (_color, text) => String(text === undefined ? "" : text);
      if (prop === "bold" || prop === "italic" || prop === "underline" || prop === "dim" ||
          prop === "inverse" || prop === "strikethrough") return (text) => String(text === undefined ? "" : text);
      return (...args) => String(args.length ? args[args.length - 1] : "");
    },
  });
  const noopKeybindings = {
    getKeys: () => [],
    getResolvedBindings: () => ({}),
    matches: () => false,
    getKeybindings: () => ({}),
  };
  function terminalSize() {
    const snap = piHost.call("ext.sync", "host.snapshot", {}) || {};
    const size = snap.terminalSize || {};
    return { columns: Number(size.columns) || 80, rows: Number(size.rows) || 24 };
  }
  function makeTuiStub(onRender) {
    return {
      requestRender() { if (onRender) { try { onRender(); } catch (_) {} } },
      stop() {},
      start() {},
      get terminal() {
        const size = terminalSize();
        return { columns: size.columns, rows: size.rows,
          get width() { return size.columns; }, get height() { return size.rows; } };
      },
      get columns() { return terminalSize().columns; },
      get rows() { return terminalSize().rows; },
      get mode() { const snap = piHost.call("ext.sync", "host.snapshot", {}) || {}; return snap.mode || "rpc"; },
    };
  }
  function normalizeLines(value, width) {
    const w = width || 80;
    if (value === undefined || value === null) return [];
    if (typeof value === "string") return value.split("\n");
    if (Array.isArray(value)) return value.flatMap((item) => normalizeLines(item, w));
    if (typeof value === "object") {
      if (typeof value.render === "function") {
        try { return normalizeLines(value.render(w), w); } catch (_) { return []; }
      }
      if (typeof value.text === "string") return value.text.split("\n");
    }
    return [String(value)];
  }
  function callRenderer(fn, args, width) {
    try {
      const result = typeof fn === "function" ? fn(...args) : undefined;
      if (result && typeof result.then === "function") return [];
      return normalizeLines(result, width);
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "renderer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return [];
    }
  }
  function renderCustom(kind, customType, payload, options, width) {
    const map = kind === "entry" ? state.entryRenderers : state.messageRenderers;
    const renderer = map[String(customType)];
    if (typeof renderer !== "function") return { found: false, lines: [] };
    const renderOptions = Object.assign({ expanded: false, outputPad: 0,
      keyText: () => "", keyHint: (k, d) => String(k) + " to " + String(d) }, options || {});
    return { found: true, lines: callRenderer(renderer, [payload, renderOptions, noopTheme], width) };
  }
  function renderTool(toolName, phase, payload, options, context, width) {
    let base = null;
    const record = state.tools.find((item) => item && item.name === String(toolName));
    if (record && record.def) {
      const def = record.def;
      if (phase === "call" && typeof def.renderCall === "function") {
        base = { renderCall: def.renderCall };
      } else if (phase === "result" && typeof def.renderResult === "function") {
        base = { renderResult: def.renderResult };
      }
      if (def.renderShell) base = Object.assign({ renderShell: def.renderShell }, base || {});
    }
    let renderers = base || {};
    for (const resolver of state.toolRenderers) {
      try {
        const next = () => renderers;
        const result = resolver(String(toolName), next);
        if (result) renderers = result;
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "tool renderer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      }
    }
    let lines = [];
    let found = false;
    try {
      if (phase === "call" && typeof renderers.renderCall === "function") {
        found = true;
        lines = normalizeLines(renderers.renderCall(payload.args === undefined ? {} : payload.args,
          noopTheme, Object.assign({}, context || {}, { lastComponent: null, invalidate() {} })), width);
      } else if (phase === "result" && typeof renderers.renderResult === "function") {
        found = true;
        lines = normalizeLines(renderers.renderResult(payload.result === undefined ? {} : payload.result,
          options || {}, noopTheme, Object.assign({}, context || {}, { lastComponent: null, invalidate() {} })), width);
      }
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "tool renderer call error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
    }
    if (typeof renderers.renderShell === "string") {
      return { found, lines, renderShell: renderers.renderShell };
    }
    return { found, lines };
  }
  function transformMarkdown(text, context) {
    let current = String(text === undefined ? "" : text);
    const ctx = context && typeof context === "object" ? context : {};
    const messageType = String(ctx.messageType || "assistant");
    for (const item of state.markdownTransformers) {
      if (!item || typeof item.fn !== "function") continue;
      const types = Array.isArray(item.messageTypes) && item.messageTypes.length
        ? item.messageTypes
        : ["user", "assistant", "assistant-thinking"];
      if (!types.includes(messageType)) continue;
      try {
        const result = item.fn(current, ctx);
        if (typeof result === "string") current = result;
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "markdown transformer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      }
    }
    return current;
  }
  function baseAutocompleteProvider() {
    return {
      triggerCharacters: [],
      getSuggestions: async () => null,
      applyCompletion: (lines, cursorLine, cursorCol) => ({ lines, cursorLine, cursorCol }),
      shouldTriggerFileCompletion: () => true,
    };
  }
  function autocompleteChain() {
    let provider = baseAutocompleteProvider();
    const triggers = new Set();
    for (const factory of state.autocompleteProviders) {
      try {
        const next = factory(provider);
        if (next) provider = next;
        if (provider && Array.isArray(provider.triggerCharacters)) {
          for (const t of provider.triggerCharacters) triggers.add(String(t));
        }
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "autocomplete provider error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      }
    }
    const triggerCharacters = Array.from(triggers);
    try { provider.triggerCharacters = triggerCharacters; } catch (_) {}
    return { provider, triggerCharacters };
  }
  async function autocompleteGet(lines, cursorLine, cursorCol, force) {
    const { provider } = autocompleteChain();
    if (!provider || typeof provider.getSuggestions !== "function") return null;
    try {
      const result = await provider.getSuggestions(Array.isArray(lines) ? lines : [String(lines || "")],
        Number(cursorLine) || 0, Number(cursorCol) || 0, { force: !!force });
      return result === undefined ? null : result;
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "autocomplete getSuggestions error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return null;
    }
  }
  function autocompleteApply(lines, cursorLine, cursorCol, item, prefix) {
    const { provider } = autocompleteChain();
    if (!provider || typeof provider.applyCompletion !== "function") {
      return { lines: lines || [], cursorLine: Number(cursorLine) || 0, cursorCol: Number(cursorCol) || 0 };
    }
    try {
      const result = provider.applyCompletion(Array.isArray(lines) ? lines : [String(lines || "")],
        Number(cursorLine) || 0, Number(cursorCol) || 0, item, String(prefix === undefined ? "" : prefix));
      if (result && Array.isArray(result.lines)) return result;
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "autocomplete applyCompletion error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
    }
    return { lines: lines || [], cursorLine: Number(cursorLine) || 0, cursorCol: Number(cursorCol) || 0 };
  }
  function autocompleteTriggers() {
    return autocompleteChain().triggerCharacters;
  }
  function terminalInput(data) {
    let current = String(data === undefined ? "" : data);
    const changed = current;
    for (const handler of Array.from(state.terminalInputHandlers.values())) {
      try {
        const result = handler(current);
        if (result && result.consume) return { consume: true };
        if (result && typeof result.data === "string") current = result.data;
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "terminal input handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      }
    }
    return current === changed ? null : { consume: false, data: current };
  }
  function presentCustom(record, initial) {
    if (!record || record.closed || !record.component) return;
    try {
      const lines = normalizeLines(record.component.render(80), 80);
      record.lastLines = lines;
      let overlayOptions = record.options.overlayOptions;
      if (typeof overlayOptions === "function") { try { overlayOptions = overlayOptions(); } catch (_) { overlayOptions = undefined; } }
      piHost.call("ext.sync", "ui.custom.present", {
        customId: record.id,
        lines,
        overlay: !!record.options.overlay,
        overlayOptions: overlayOptions === undefined ? null : overlayOptions,
        initial: !!initial,
      });
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "custom component render error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
    }
  }
  function closeCustom(record, result) {
    if (!record) return;
    record.closed = true;
    state.customs.delete(record.id);
    try { piHost.call("ext.sync", "ui.custom.close", { customId: record.id, result: result === undefined ? null : result }); } catch (_) {}
    try { if (record.component && typeof record.component.dispose === "function") record.component.dispose(); } catch (_) {}
  }
  function makeOverlayHandle(id) {
    let hidden = false, focused = true;
    const op = (method, arg) => piHost.call("ext.sync", "ui.overlay", { customId: id, method, arg: arg === undefined ? null : arg });
    return {
      hide() { hidden = true; op("hide"); },
      setHidden(value) { hidden = !!value; op("setHidden", hidden); },
      isHidden() { return hidden; },
      focus() { focused = true; op("focus"); },
      unfocus() { focused = false; op("unfocus"); },
      isFocused() { return focused; },
      getBounds() { const b = op("getBounds"); return b === null || b === undefined ? undefined : b; },
    };
  }
  function renderEditorLines(width, context) {
    if (!state.editorFactory) return null;
    try {
      if (!state.editorComponent) {
        const factory = state.editorFactory;
        state.editorComponent = factory(makeTuiStub(() => {
          try { piHost.call("ext.sync", "ui.editorRender", { lines: renderEditorLines(80, {}) || [] }); } catch (_) {}
        }), noopTheme, noopKeybindings);
        const comp = state.editorComponent;
        if (comp && typeof comp === "object") {
          try {
            comp.onSubmit = (text) => { piHost.call("ext.sync", "ui.editorEvent", { kind: "submit", value: String(text) }); };
            comp.onChange = (text) => { piHost.call("ext.sync", "ui.editorEvent", { kind: "change", value: String(text ?? "") }); };
            comp.onEscape = () => { piHost.call("ext.sync", "ui.editorEvent", { kind: "escape", value: null }); };
            comp.onCtrlD = () => { piHost.call("ext.sync", "ui.editorEvent", { kind: "ctrlD", value: null }); };
          } catch (_) {}
        }
      }
      const comp = state.editorComponent;
      if (!comp) return [];
      if (context && typeof context === "object" && typeof comp.setText === "function" && typeof context.text === "string" && !comp.getText?.()) {
        comp.setText(context.text);
      }
      return normalizeLines(typeof comp.render === "function" ? comp.render(width || 80) : [], width || 80);
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "editor render error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return [];
    }
  }
  function callHostAsync(op, params) {
    const payload = params === undefined ? {} : params;
    if (typeof piHost.callAsync === "function") return piHost.callAsync("ext.sync", op, payload);
    return Promise.resolve(piHost.call("ext.sync", op, payload));
  }
  function makeCtx(extIndex) {
    const ext = state.extensions[extIndex] || { cwd: info.cwd, projectTrusted: true };
    const snap = piHost.call("ext.sync", "host.snapshot", {}) || {};
    const session = snap.session && typeof snap.session === "object" ? snap.session : {};
    const cwd = ext.cwd || snap.cwd || info.cwd;
    const makeSessionManager = () => ({
      getSessionId: () => session.id || ext.sessionId || "",
      getSessionFile: () => session.file || ext.sessionFile || null,
      getSessionName: () => session.name || ext.sessionName || "",
      getCwd: () => session.cwd || cwd,
      getSessionDir: () => session.dir || "",
      getLeafId: () => session.leafId || "",
      getEntries: () => Array.isArray(session.entries) ? session.entries.slice() : [],
      getBranch: () => Array.isArray(session.branch) ? session.branch.slice() : [],
      getTree: () => Array.isArray(session.tree) ? session.tree.slice() : [],
    });
    const callHost = (op, params) => piHost.call("ext.sync", op, params === undefined ? {} : params);
    const ctx = {
      __piCodemodeHosted: true,
      cwd,
      mode: snap.mode || "rpc",
      hasUI: snap.hasUI === undefined ? true : !!snap.hasUI,
      sessionManager: makeSessionManager(),
      modelRegistry: makeModelRegistry(snap),
      model: snap.model,
      scopedModels: Array.isArray(snap.scopedModels) ? snap.scopedModels.slice() : [],
      thinkingLevel: snap.thinkingLevel,
      isIdle: () => (snap.idle === undefined ? true : !!snap.idle),
      isProjectTrusted: () => (snap.projectTrusted === undefined ? ext.projectTrusted !== false : !!snap.projectTrusted),
      signal: undefined,
      abort: () => { callHost("host.abort", {}); },
      hasPendingMessages: () => !!snap.hasPendingMessages,
      shutdown: () => { callHost("host.shutdown", {}); },
      getContextUsage: () => snap.contextUsage,
      compact: (options) => Promise.resolve(callHost("host.compact", { options: options === undefined ? null : options })),
      getSystemPrompt: () => (snap.systemPrompt !== undefined ? String(snap.systemPrompt) : (callHost("host.getSystemPrompt", {}) || "")),
      getSystemPromptOptions: () => snap.systemPromptOptions || {},
      waitForIdle: () => Promise.resolve(),
      newSession: async (options) => callHost("session.new", { options: options === undefined ? null : options }) || { cancelled: false },
      fork: async (entryId, options) => callHost("session.fork", { entryId: entryId === undefined ? null : entryId, options: options === undefined ? null : options }) || { cancelled: false },
      navigateTree: async (targetId, options) => callHost("session.navigateTree", { targetId: targetId === undefined ? null : targetId, options: options === undefined ? null : options }) || { cancelled: false },
      switchSession: async (sessionPath, options) => callHost("session.switch", { sessionPath: sessionPath === undefined ? null : String(sessionPath), options: options === undefined ? null : options }) || { cancelled: false },
      reload: async () => callHost("host.reload", {}),
      sendMessage: (message, options) => Promise.resolve(callHost("host.sendMessage", {
        message: message === undefined ? null : message,
        options: options === undefined ? null : options,
      })),
      sendUserMessage: (text, options) => Promise.resolve(callHost("host.sendUserMessage", {
        text: String(text),
        options: options === undefined ? null : options,
      })),
      appendEntry: (type, data) => { callHost("session.appendEntry", { type: String(type), data: data === undefined ? null : data }); },
      appendUsage: (record) => {
        const rec = record && typeof record === "object" ? record : {};
        callHost("session.appendUsage", {
          kind: rec.kind === undefined ? "extension" : String(rec.kind),
          provider: rec.provider === undefined ? "" : String(rec.provider),
          model: rec.model === undefined ? "" : String(rec.model),
          usage: rec.usage && typeof rec.usage === "object" ? rec.usage : {},
          note: rec.note === undefined || rec.note === null ? null : String(rec.note),
        });
      },
      setSessionName: (name) => { callHost("session.setName", { name: String(name) }); },
      setLabel: (entryId, label) => { callHost("session.setLabel", {
        entryId: entryId === undefined || entryId === null ? "" : String(entryId),
        label: label === undefined || label === null ? null : String(label),
      }); },
      executeTool: (name, args, options) => {
        if (String(name) === "codemode" && ext.api && typeof ext.api.__piCodemodeRunner === "function") {
          return Promise.resolve(ext.api.__piCodemodeRunner(args === undefined ? {} : args, options));
        }
        return callHostAsync("tools.execute", {
          name: String(name),
          args: args === undefined ? {} : args,
          options: options === undefined ? null : options,
        });
      },
      ui: {
        theme: noopTheme,
        select: async (title, options, opts) => {
          const value = callHost("ui.select", {
            title: String(title),
            options: Array.isArray(options) ? options.map(String) : [],
            timeout: opts && opts.timeout,
          });
          return value === null || value === undefined ? undefined : value;
        },
        confirm: async (title, message, opts) => {
          return !!callHost("ui.confirm", {
            title: String(title),
            message: String(message),
            timeout: opts && opts.timeout,
          });
        },
        input: async (title, placeholder) => {
          const value = callHost("ui.input", {
            title: String(title),
            placeholder: placeholder === undefined ? undefined : String(placeholder),
          });
          return value === null || value === undefined ? undefined : value;
        },
        editor: async (title, prefill) => {
          const value = callHost("ui.editor", {
            title: String(title),
            prefill: prefill === undefined ? undefined : String(prefill),
          });
          return value === null || value === undefined ? undefined : value;
        },
        notify: (message, notifyType) => {
          callHost("ui.notify", {
            message: String(message),
            notifyType: notifyType ? String(notifyType) : "info",
          });
        },
        setStatus: (statusKey, statusText) => {
          callHost("ui.setStatus", {
            statusKey: String(statusKey),
            statusText: statusText === undefined ? "" : String(statusText),
          });
        },
        setWidget: (widgetKey, lines, opts) => {
          if (typeof lines === "function") {
            try {
              const comp = lines(makeTuiStub(), noopTheme);
              const rendered = normalizeLines(comp && comp.render ? comp.render(80) : comp, 80);
              callHost("ui.setWidget", {
                widgetKey: String(widgetKey),
                widgetLines: rendered,
                widgetPlacement: opts && opts.placement,
              });
            } catch (error) {
              callHost("ui.setWidget", { widgetKey: String(widgetKey), widgetLines: [], widgetPlacement: opts && opts.placement });
            }
            return;
          }
          callHost("ui.setWidget", {
            widgetKey: String(widgetKey),
            widgetLines: Array.isArray(lines) ? lines.map(String) : (lines === undefined || lines === null ? [] : [String(lines)]),
            widgetPlacement: opts && opts.placement,
          });
        },
        setTitle: (title) => { callHost("ui.setTitle", { title: String(title) }); },
        setEditorText: (text) => { callHost("ui.setEditorText", { text: String(text) }); },
        custom: (factory, options) => new Promise((resolve, reject) => {
          if (typeof factory !== "function") { reject(new TypeError("ctx.ui.custom expects a factory function")); return; }
          const id = state.nextCustomId++;
          const opts = options && typeof options === "object" ? options : {};
          const record = { id, factory, options: opts, resolve, reject, component: null, closed: false };
          state.customs.set(id, record);
          let settled = false;
          const done = (result) => {
            if (settled) return;
            settled = true;
            closeCustom(record, result);
            resolve(result);
          };
          Promise.resolve().then(async () => {
            const tui = makeTuiStub(() => presentCustom(record, false));
            const component = await factory(tui, noopTheme, noopKeybindings, done);
            record.component = component;
            if (typeof opts.onHandle === "function") {
              try { opts.onHandle(makeOverlayHandle(id)); } catch (error) { try { piHost.call("ext.sync", "log.error", { message: "custom onHandle error: " + String(error) }); } catch (_) {} }
            }
            presentCustom(record, true);
          }).catch((error) => {
            if (settled) return;
            settled = true;
            state.customs.delete(id);
            reject(error);
          });
        }),
        onTerminalInput: (handler) => {
          if (typeof handler !== "function") return () => {};
          const id = state.nextHandlerId++;
          state.terminalInputHandlers.set(id, handler);
          if (!state.terminalInputEnabled) {
            state.terminalInputEnabled = true;
            callHost("ui.terminalInput", { enabled: true });
          }
          return () => {
            state.terminalInputHandlers.delete(id);
            if (state.terminalInputHandlers.size === 0 && state.terminalInputEnabled) {
              state.terminalInputEnabled = false;
              callHost("ui.terminalInput", { enabled: false });
            }
          };
        },
        setWorkingMessage: (message) => { callHost("ui.setWorkingMessage", { message: message === undefined ? null : String(message) }); },
        setWorkingVisible: (visible) => { callHost("ui.setWorkingVisible", { visible: !!visible }); },
        setWorkingIndicator: (options) => {
          callHost("ui.setWorkingIndicator", { options: options === undefined ? null : options });
        },
        setHiddenThinkingLabel: (label) => { callHost("ui.setHiddenThinkingLabel", { label: label === undefined ? null : String(label) }); },
        setFooter: (factory) => {
          if (typeof factory === "function") {
            try {
              const comp = factory(makeTuiStub(), noopTheme, { getGitBranch: () => null, getExtensionStatuses: () => new Map(), getAvailableProviderCount: () => 0, getSessionStats: () => null, getRunState: () => "idle" });
              callHost("ui.setFooter", { lines: normalizeLines(comp && comp.render ? comp.render(80) : comp, 80) });
            } catch (error) { callHost("ui.setFooter", { lines: [] }); }
          } else callHost("ui.setFooter", { lines: null });
        },
        setHeader: (factory) => {
          if (typeof factory === "function") {
            try {
              const comp = factory(makeTuiStub(), noopTheme);
              callHost("ui.setHeader", { lines: normalizeLines(comp && comp.render ? comp.render(80) : comp, 80) });
            } catch (_) { callHost("ui.setHeader", { lines: [] }); }
          } else callHost("ui.setHeader", { lines: null });
        },
        pasteToEditor: (text) => { callHost("ui.pasteToEditor", { text: String(text) }); },
        getEditorText: () => { const v = callHost("ui.getEditorText", {}); return typeof v === "string" ? v : ""; },
        addAutocompleteProvider: (factory) => {
          if (typeof factory !== "function") return;
          state.autocompleteProviders.push(factory);
          callHost("ui.addAutocompleteProvider", { enabled: true });
        },
        setEditorComponent: (factory) => {
          state.editorFactory = typeof factory === "function" ? factory : null;
          state.editorComponent = null;
          callHost("ui.setEditorComponent", { enabled: !!state.editorFactory });
        },
        getEditorComponent: () => state.editorFactory || undefined,
        setToolsExpanded: (expanded) => { callHost("ui.setToolsExpanded", { expanded: !!expanded }); },
        getToolsExpanded: () => false,
        theme: noopTheme,
        getAllThemes: () => [],
        getTheme: () => undefined,
        setTheme: () => ({ success: false, error: "Themes are not supported in pi-cpp" }),
      },
    };
    return ctx;
  }

  function makeEventBus() {
    const listeners = new Map();
    return {
      on(name, handler) {
        if (typeof handler !== "function") return () => {};
        if (!listeners.has(name)) listeners.set(name, new Set());
        listeners.get(name).add(handler);
        return () => { const set = listeners.get(name); if (set) set.delete(handler); };
      },
      off(name, handler) { const set = listeners.get(name); if (set) set.delete(handler); },
      once(name, handler) {
        const off = this.on(name, (data) => { off(); handler(data); });
        return off;
      },
      emit(name, data) {
        for (const fn of Array.from(listeners.get(name) || [])) {
          try { fn(data); } catch (e) { piHost.call("ext.sync", "log.error", { message: "event bus handler error: " + String(e) }); }
        }
      },
    };
  }
  function createApi(extIndex, extPath, extName, sessionId, sessionFile, projectTrusted) {
    const ext = state.extensions[extIndex] = {
      index: extIndex,
      path: extPath,
      name: extName,
      cwd: info.cwd,
      sessionId: sessionId || "",
      sessionFile: sessionFile || "",
      projectTrusted: projectTrusted !== false,
      handlers: {},
      flags: [],
      shortcuts: [],
    };
    const api = {
      on(event, handler) {
        if (typeof handler !== "function") return () => {};
        (ext.handlers[String(event)] ||= []).push(handler);
        return () => {
          const list = ext.handlers[String(event)];
          if (!list) return;
          const idx = list.indexOf(handler);
          if (idx >= 0) list.splice(idx, 1);
        };
      },
      registerTool(defOrFactory) {
        let def = defOrFactory;
        if (typeof def === "function") def = def();
        if (!def || typeof def !== "object") throw new TypeError("registerTool expects a tool definition");
        if (!def.name) throw new TypeError("registerTool requires a name");
        const handle = state.tools.length;
        state.tools.push({ def, extIndex, name: String(def.name) });
        const params = def.parameters && typeof def.parameters === "object"
          ? def.parameters
          : { type: "object", properties: {} };
        piHost.call("ext.sync", "tool.register", {
          extensionIndex: extIndex,
          handle,
          name: String(def.name),
          label: def.label === undefined ? String(def.name) : String(def.label),
          description: def.description === undefined ? "" : String(def.description),
          parameters: params,
          exposure: def.exposure,
          namespace: def.namespace,
          defaultActive: def.defaultActive,
          promptSnippet: def.promptSnippet,
          promptGuidelines: Array.isArray(def.promptGuidelines) ? def.promptGuidelines : undefined,
          outputSchema: def.outputSchema,
          reachesTools: def.reachesTools,
        });
      },
      registerCommand(name, options) {
        if (typeof options !== "object" || options === null) options = {};
        if (typeof options.handler !== "function") throw new TypeError("registerCommand requires a handler");
        const handle = state.commands.length;
        state.commands.push({ extIndex, name: String(name), options });
        piHost.call("ext.sync", "command.register", {
          extensionIndex: extIndex,
          handle,
          name: String(name),
          description: options.description === undefined ? "" : String(options.description),
          argumentHint: options.argumentHint === undefined ? "" : String(options.argumentHint),
        });
      },
      registerFlag(name, options) {
        ext.flags.push({ name: String(name), options });
        piHost.call("ext.sync", "flag.register", {
          extensionIndex: extIndex,
          name: String(name),
          description: options && options.description ? String(options.description) : "",
          type: options && options.type ? String(options.type) : "boolean",
          defaultValue: options && options.default !== undefined ? options.default : undefined,
        });
      },
      registerShortcut(shortcut, options) {
        ext.shortcuts.push({ shortcut: String(shortcut), options });
        piHost.call("ext.sync", "shortcut.register", {
          extensionIndex: extIndex,
          shortcut: String(shortcut),
          description: options && options.description ? String(options.description) : "",
        });
      },
      registerMessageRenderer(customType, renderer) {
        if (typeof customType !== "string" || typeof renderer !== "function") return;
        state.messageRenderers[customType] = renderer;
        piHost.call("ext.sync", "renderer.register", { kind: "message", customType });
      },
      registerToolRenderer(resolver) {
        if (typeof resolver !== "function") return;
        state.toolRenderers.push(resolver);
        piHost.call("ext.sync", "renderer.register", { kind: "tool" });
      },
      registerEntryRenderer(customType, renderer) {
        if (typeof customType !== "string" || typeof renderer !== "function") return;
        state.entryRenderers[customType] = renderer;
        piHost.call("ext.sync", "renderer.register", { kind: "entry", customType });
      },
      registerMarkdownTransformer(transformer, options) {
        if (typeof transformer !== "function") return;
        const messageTypes = options && Array.isArray(options.messageTypes) ? options.messageTypes.map(String) : null;
        state.markdownTransformers.push({ fn: transformer, messageTypes });
        piHost.call("ext.sync", "renderer.register", { kind: "markdown" });
      },
      registerToolResultExpander(expander) {
        if (typeof expander !== "function") return;
        state.toolResultExpanders.push(expander);
      },
      registerProvider(providerOrName, config) {
        if (typeof providerOrName === "string") {
          const pname = String(providerOrName);
          state.extProviders[pname] = { config: config === undefined ? {} : config, native: undefined };
          piHost.call("ext.sync", "provider.register", { name: pname, config: config === undefined ? null : config });
        } else if (providerOrName && typeof providerOrName === "object") {
          const pname = String(providerOrName.name || providerOrName.id || "");
          if (pname) state.extProviders[pname] = { config: providerOrName, native: undefined };
          piHost.call("ext.sync", "provider.register", { name: pname, config: providerOrName });
        }
      },
      unregisterProvider(name) {
        const pname = String(name);
        delete state.extProviders[pname];
        piHost.call("ext.sync", "provider.unregister", { name: pname });
      },
      registerVirtualModel(model) {
        const def = model && typeof model === "object" ? model : {};
        const provider = String(def.provider || "");
        const id = String(def.id || "");
        if (!provider || !id) throw new TypeError("registerVirtualModel requires provider and id");
        const metadata = {};
        for (const key of Object.keys(def)) {
          if (typeof def[key] !== "function" && key !== "route") metadata[key] = def[key];
        }
        metadata.thinkingLevels = Array.isArray(def.thinkingLevels) ? def.thinkingLevels.slice() : ["off"];
        state.virtualModels[provider + "/" + id] = { extIndex, route: typeof def.route === "function" ? def.route : null };
        piHost.call("ext.sync", "model.registerVirtual", { provider, id, model: metadata });
      },
      unregisterVirtualModel(provider, id) {
        delete state.virtualModels[String(provider) + "/" + String(id)];
        piHost.call("ext.sync", "model.unregisterVirtual", { provider: String(provider), id: String(id) });
      },
      registerMcpServer(name, config) {
        piHost.call("ext.sync", "mcp.register", { name: String(name), config: config === undefined ? null : config });
      },
      unregisterMcpServer(name) {
        piHost.call("ext.sync", "mcp.unregister", { name: String(name) });
      },
      registerOAuthProvider() {},
      registerModel() {},
      getCommands() { return piHost.call("ext.sync", "commands.list", {}) || []; },
      events: makeEventBus(),
      getActiveTools() { return piHost.call("ext.sync", "tools.listActive", {}) || []; },
      setActiveTools(names) { piHost.call("ext.sync", "tools.setActive", { names: Array.isArray(names) ? names.map(String) : [] }); },
      setModel(model) {
        const result = piHost.call("ext.sync", "model.set", { model: model === undefined ? null : model });
        return Promise.resolve(result === undefined || result === null ? true : !!result);
      },
      getThinkingLevel() {
        const snap = piHost.call("ext.sync", "host.snapshot", {}) || {};
        return snap.thinkingLevel;
      },
      setThinkingLevel(level) {
        piHost.call("ext.sync", "thinking.set", { level: String(level) });
      },
      sendMessage(message, options) {
        return Promise.resolve(piHost.call("ext.sync", "host.sendMessage", {
          message: message === undefined ? null : message,
          options: options === undefined ? null : options,
        }));
      },
      sendUserMessage(text, options) {
        return Promise.resolve(piHost.call("ext.sync", "host.sendUserMessage", {
          text: String(text),
          options: options === undefined ? null : options,
        }));
      },
      appendEntry(type, data) {
        piHost.call("ext.sync", "session.appendEntry", { type: String(type), data: data === undefined ? null : data });
      },
      appendUsage(record) {
        const rec = record && typeof record === "object" ? record : {};
        piHost.call("ext.sync", "session.appendUsage", {
          kind: rec.kind === undefined ? "extension" : String(rec.kind),
          provider: rec.provider === undefined ? "" : String(rec.provider),
          model: rec.model === undefined ? "" : String(rec.model),
          usage: rec.usage && typeof rec.usage === "object" ? rec.usage : {},
          note: rec.note === undefined || rec.note === null ? null : String(rec.note),
        });
      },
      setSessionName(name) { piHost.call("ext.sync", "session.setName", { name: String(name) }); },
      getSessionName() { return piHost.call("ext.sync", "session.getName", {}) || ""; },
      setLabel(entryId, label) { piHost.call("ext.sync", "session.setLabel", {
        entryId: entryId === undefined || entryId === null ? "" : String(entryId),
        label: label === undefined || label === null ? null : String(label),
      }); },
      getModel() {
        const snap = piHost.call("ext.sync", "host.snapshot", {}) || {};
        return snap.model;
      },
      getAllTools() { return piHost.call("ext.sync", "tools.listAll", {}) || []; },
      getSettings() { return piHost.call("ext.sync", "settings.get", {}) || {}; },
      getMcpServers() { return piHost.call("ext.sync", "mcp.list", {}) || []; },
      getFlag(name) { const value = piHost.call("ext.sync", "flag.get", { name: String(name) }); return value === null ? undefined : value; },
      getFlags() { return piHost.call("ext.sync", "flag.list", {}) || []; },
      exec(command, args, options) {
        const opts = options && typeof options === "object" ? options : {};
        const params = {
          file: String(command),
          args: Array.isArray(args) ? args.map(String) : [],
          cwd: opts.cwd ? String(opts.cwd) : (ext.cwd || info.cwd),
          timeout: opts.timeout ? Number(opts.timeout) : 0,
          input: opts.input !== undefined ? String(opts.input) : "",
        };
        if (opts.env && typeof opts.env === "object") {
          const envObj = {};
          for (const key of Object.keys(opts.env)) {
            const value = opts.env[key];
            if (value !== undefined && value !== null) envObj[key] = String(value);
          }
          params.env = envObj;
        }
        try {
          const result = piHost.call("ext.sync", "node.child_process.execSync", params) || {};
          const status = result.status === null || result.status === undefined ? 1 : result.status;
          return Promise.resolve({
            code: status,
            stdout: typeof result.stdout === "string" ? result.stdout : "",
            stderr: typeof result.stderr === "string" ? result.stderr : (result.error ? String(result.error.message || result.error) : ""),
            killed: !!result.killed,
          });
        } catch (error) {
          return Promise.resolve({
            code: 1,
            stdout: "",
            stderr: String(error && error.message ? error.message : error),
            killed: false,
          });
        }
      },
      registerPendingNamespace(namespace, ready) {
        const name = namespace && namespace.name ? String(namespace.name) : "";
        if (name) state.pendingNamespaces = state.pendingNamespaces || new Map();
        return Promise.resolve(ready).then(() => undefined, () => undefined);
      },
      getPendingNamespaces() { return []; },
    };
    ext.api = api;
    ext.ctx = makeCtx(extIndex);
    return api;
  }

  async function callTool(handle, toolCallId, params, ctxJson) {
    const record = state.tools[handle];
    if (!record) throw new Error("Unknown extension tool handle");
    const def = record.def;
    const execute = def.execute || def.handler;
    if (typeof execute !== "function") throw new Error("Tool " + record.name + " has no execute function");
    let input = params;
    if (typeof def.prepareArguments === "function") {
      const prepared = def.prepareArguments(params);
      if (prepared !== undefined) input = prepared;
    }
    const toolCtx = makeCtx(record.extIndex);
    if (ctxJson && typeof ctxJson === "object") {
      if (ctxJson.cwd !== undefined) toolCtx.cwd = ctxJson.cwd;
      if (ctxJson.toolCallId !== undefined) toolCtx.toolCallId = ctxJson.toolCallId;
    }
    toolCtx.tools = toolCtx.getAllTools ? toolCtx.getAllTools() : [];
    const recordExt = state.extensions[record.extIndex];
    toolCtx.executeTool = (name, args, options) => {
      if (String(name) === "codemode" && recordExt && recordExt.api && typeof recordExt.api.__piCodemodeRunner === "function") {
        return Promise.resolve(recordExt.api.__piCodemodeRunner(args === undefined ? {} : args, options));
      }
      return callHostAsync("tools.execute", {
        name: String(name),
        args: args === undefined ? {} : args,
        toolCallId: toolCallId,
        options: options === undefined ? null : options,
      });
    };
    const onUpdate = (partial) => {
      try { piHost.call("ext.sync", "tool.update", { toolCallId, partial }); } catch (_) {}
    };
    return await execute.call(def, toolCallId, input, undefined, onUpdate, toolCtx);
  }

  async function callCommand(handle, args, rawInput, ctxJson) {
    const record = state.commands[handle];
    if (!record) throw new Error("Unknown extension command handle");
    const ctx = makeCtx(record.extIndex);
    if (ctxJson && typeof ctxJson === "object") {
      if (ctxJson.cwd !== undefined) ctx.cwd = ctxJson.cwd;
      if (ctxJson.sessionId !== undefined) {
        ctx.sessionId = ctxJson.sessionId;
        ctx.sessionManager = Object.assign({}, ctx.sessionManager, {
          getSessionId: () => ctxJson.sessionId || "",
        });
      }
    }
    const handler = record.options.handler;
    return await handler(args, ctx);
  }

  async function callShortcut(shortcut, ctxJson) {
    const key = String(shortcut || "").toLowerCase();
    let match = null;
    for (const ext of state.extensions) {
      if (!ext || !Array.isArray(ext.shortcuts)) continue;
      for (const item of ext.shortcuts) {
        if (String(item.shortcut || "").toLowerCase() === key) {
          match = { extIndex: ext.index, item };
        }
      }
    }
    if (!match) throw new Error("Unknown shortcut: " + key);
    const handler = match.item.options && match.item.options.handler;
    if (typeof handler !== "function") throw new Error("Shortcut has no handler: " + key);
    const ctx = makeCtx(match.extIndex);
    if (ctxJson && typeof ctxJson === "object") {
      if (ctxJson.cwd !== undefined) ctx.cwd = ctxJson.cwd;
      if (ctxJson.sessionId !== undefined) {
        ctx.sessionId = ctxJson.sessionId;
        ctx.sessionManager = Object.assign({}, ctx.sessionManager, {
          getSessionId: () => ctxJson.sessionId || "",
        });
      }
    }
    return await handler(ctx);
  }

  async function dispatchEvent(eventName, eventJson) {
    const event = eventJson && typeof eventJson === "object" ? Object.assign({}, eventJson) : {};
    event.type = eventName;
    for (let ei = 0; ei < state.extensions.length; ei++) {
      const ext = state.extensions[ei];
      const list = ext.handlers && ext.handlers[eventName];
      if (!list || list.length === 0) continue;
      const ctx = makeCtx(ei);
      for (const handler of list.slice()) {
        try {
          await handler(event, ctx);
        } catch (error) {
          try {
            piHost.call("ext.sync", "log.error", {
              message: "[" + ext.name + "] " + eventName + " handler error: " + (error && error.stack ? error.stack : String(error)),
            });
          } catch (_) {}
        }
      }
    }
    return true;
  }

  function isUserBashEventResult(value) {
    if (!value || typeof value !== "object") return false;
    const hasOperations = value.operations !== undefined;
    const hasResult = value.result !== undefined;
    if (hasOperations === hasResult) return false;
    if (hasOperations) {
      const operations = value.operations;
      if (!operations || typeof operations !== "object") return false;
      return typeof operations.exec === "function";
    }
    const result = value.result;
    if (!result || typeof result !== "object") return false;
    return typeof result.output === "string" &&
      "exitCode" in result &&
      (result.exitCode === undefined || typeof result.exitCode === "number") &&
      typeof result.cancelled === "boolean" &&
      typeof result.truncated === "boolean" &&
      (result.fullOutputPath === undefined || typeof result.fullOutputPath === "string") &&
      (result.fullOutputError === undefined || typeof result.fullOutputError === "string");
  }

  async function dispatchHook(eventName, eventJson) {
    if (eventName === "tool_call") {
      const event = Object.assign({ input: {} }, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "tool_call";
      let terminate = false;
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["tool_call"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(event, ctx);
            if (result && typeof result === "object") {
              if (result.block) {
                return { block: true, reason: result.reason === undefined ? "" : String(result.reason), terminate: !!result.terminate, input: event.input };
              }
              if (result.terminate) terminate = true;
            }
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] tool_call handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return { block: false, terminate, input: event.input };
    }
    if (eventName === "tool_result") {
      const event = Object.assign({ content: [] }, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "tool_result";
      let modified = false;
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["tool_result"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(event, ctx);
            if (!result || typeof result !== "object") continue;
            if (result.content !== undefined) {
              event.content = result.content;
              if (result.structuredContent === undefined) delete event.structuredContent;
              modified = true;
            }
            if (result.details !== undefined) { event.details = result.details; modified = true; }
            if (result.structuredContent !== undefined) { event.structuredContent = result.structuredContent; modified = true; }
            if (result.isError !== undefined) { event.isError = result.isError; modified = true; }
            if (result.usage !== undefined) { event.usage = result.usage; modified = true; }
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] tool_result handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      if (!modified) return null;
      const out = {};
      for (const key of ["content", "details", "structuredContent", "isError", "usage"]) {
        if (event[key] !== undefined) out[key] = event[key];
      }
      return out;
    }
    if (eventName === "input") {
      const event = Object.assign({}, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "input";
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["input"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(event, ctx);
            if (result && result.action === "handled") return { action: "handled" };
            if (result && result.action === "transform") {
              event.text = String(result.text === undefined ? event.text : result.text);
              if (result.images !== undefined) event.images = result.images;
              continue;
            }
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] input handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return { action: "transform", text: event.text, images: event.images };
    }
    if (eventName === "before_provider_request") {
      const event = Object.assign({ type: "before_provider_request", payload: null }, eventJson && typeof eventJson === "object" ? eventJson : {});
      let payload = event.payload;
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["before_provider_request"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(Object.assign({}, event, { payload }), ctx);
            if (result !== undefined) payload = result;
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] before_provider_request handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return { payload };
    }
    if (eventName === "before_provider_headers") {
      const event = Object.assign({ type: "before_provider_headers", headers: {} }, eventJson && typeof eventJson === "object" ? eventJson : {});
      const headers = Object.assign({}, event.headers || {});
      const sharedEvent = { type: "before_provider_headers", headers };
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["before_provider_headers"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try { await handler(sharedEvent, ctx); } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] before_provider_headers handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return { headers };
    }
    if (eventName === "message_end") {
      const event = Object.assign({ type: "message_end" }, eventJson && typeof eventJson === "object" ? eventJson : {});
      let currentMessage = event.message;
      let modified = false;
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["message_end"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(Object.assign({}, event, { message: currentMessage }), ctx);
            if (!result || !result.message) continue;
            if (currentMessage && result.message.role !== currentMessage.role) {
              try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] message_end handlers must return a message with the same role" }); } catch (_) {}
              continue;
            }
            currentMessage = result.message;
            modified = true;
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] message_end handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return modified ? { message: currentMessage } : null;
    }
    if (eventName === "user_bash") {
      const event = Object.assign({ type: "user_bash" }, eventJson && typeof eventJson === "object" ? eventJson : {});
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["user_bash"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(event, ctx);
            if (result === undefined) continue;
            if (!isUserBashEventResult(result)) {
              throw new Error("Invalid user_bash handler result: return undefined for local execution or exactly one valid { operations } or { result } object");
            }
            if (result.operations !== undefined) {
              const handle = "ub_" + (state.nextUserBashOperationId++);
              state.userBashOperations.set(handle, result.operations);
              return { operationsHandle: handle };
            }
            return { result: result.result };
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] user_bash handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
            throw error;
          }
        }
      }
      return null;
    }
    if (eventName === "resources_discover") {
      const event = Object.assign({ type: "resources_discover" }, eventJson && typeof eventJson === "object" ? eventJson : {});
      const skillPaths = [], promptPaths = [], themePaths = [];
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers["resources_discover"];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const result = await handler(event, ctx);
            if (result && Array.isArray(result.skillPaths)) for (const p of result.skillPaths) skillPaths.push({ path: String(p), extensionPath: ext.path });
            if (result && Array.isArray(result.promptPaths)) for (const p of result.promptPaths) promptPaths.push({ path: String(p), extensionPath: ext.path });
            if (result && Array.isArray(result.themePaths)) for (const p of result.themePaths) themePaths.push({ path: String(p), extensionPath: ext.path });
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] resources_discover handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
        }
      }
      return { skillPaths, promptPaths, themePaths };
    }
    if (eventName === "turn_end" || eventName === "agent_before_settle") {
      const base = Object.assign({ type: eventName }, eventJson && typeof eventJson === "object" ? eventJson : {});
      let entries = Array.isArray(base.entries) ? base.entries : [];
      let shouldContinue = !!base.continue;
      const buildContext = () => {
        try { return piHost.call("ext.sync", "session.boundaryContext", { entries }) || base.context || {}; }
        catch (_) { return base.context || {}; }
      };
      let context = buildContext();
      for (let ei = 0; ei < state.extensions.length; ei++) {
        const ext = state.extensions[ei];
        const list = ext.handlers && ext.handlers[eventName];
        if (!list || list.length === 0) continue;
        const ctx = makeCtx(ei);
        for (const handler of list.slice()) {
          try {
            const event = Object.assign({}, base, { type: eventName, entries, continue: shouldContinue, context });
            const result = await handler(event, ctx);
            if (result && result.entries !== undefined) entries = result.entries;
            if (result && result.continue !== undefined) shouldContinue = !!result.continue;
          } catch (error) {
            try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] " + eventName + " handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
          }
          context = buildContext();
        }
      }
      return { entries, continue: shouldContinue, context, valid: true };
    }
    if (eventName === "after_provider_response") {
      return dispatchEvent(eventName, eventJson);
    }
    // Generic hook events: run handlers and return the last defined result.
    let last;
    const event = Object.assign({ type: eventName }, eventJson && typeof eventJson === "object" ? eventJson : {});
    for (let ei = 0; ei < state.extensions.length; ei++) {
      const ext = state.extensions[ei];
      const list = ext.handlers && ext.handlers[eventName];
      if (!list || list.length === 0) continue;
      const ctx = makeCtx(ei);
      for (const handler of list.slice()) {
        try {
          const result = await handler(event, ctx);
          if (result !== undefined) last = result;
        } catch (error) {
          try { piHost.call("ext.sync", "log.error", { message: "[" + ext.name + "] " + eventName + " handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
        }
      }
    }
    return last === undefined ? null : last;
  }

  globalThis.__pi_route_virtual_model = async function(request) {
    const req = request && typeof request === "object" ? request : {};
    const model = req.model && typeof req.model === "object" ? req.model : req;
    const provider = String(model.provider || "");
    const id = String(model.id || "");
    const record = state.virtualModels[provider + "/" + id];
    if (!record || typeof record.route !== "function") {
      throw new Error("Virtual model " + provider + "/" + id + " is not registered or has no route function");
    }
    return await record.route(req, makeCtx(record.extIndex));
  };
  function userBashChunkToUtf8(data) {
    if (typeof data === "string") return data;
    if (data === undefined || data === null) return "";
    try { return Buffer.from(data).toString("utf8"); } catch (_) {}
    try {
      if (data instanceof ArrayBuffer) return decodeUtf8(new Uint8Array(data));
      if (ArrayBuffer.isView(data)) return decodeUtf8(new Uint8Array(data.buffer, data.byteOffset, data.byteLength));
      return decodeUtf8(new Uint8Array(data));
    } catch (_) {
      return String(data);
    }
  }

  async function runUserBashOperations(handle, command, cwd, execId) {
    const key = String(handle);
    const ops = state.userBashOperations.get(key);
    if (!ops || typeof ops.exec !== "function") {
      throw new Error("user_bash operations handle is not available");
    }
    state.userBashOperations.delete(key);
    const controller = new AbortController();
    const id = String(execId);
    const checkCancelled = () => {
      try {
        if (piHost.call("ext.sync", "bash.isCancelled", { execId: id })) {
          try { controller.abort(); } catch (_) {}
        }
      } catch (_) {}
    };
    checkCancelled();
    if (controller.signal.aborted) return { exitCode: null, cancelled: true };
    const timer = setInterval(checkCancelled, 25);
    if (timer && typeof timer.unref === "function") timer.unref();
    const abortedPromise = new Promise((_, reject) => {
      const onAbort = () => reject(new Error("aborted"));
      if (controller.signal.aborted) onAbort();
      else controller.signal.addEventListener("abort", onAbort, { once: true });
    });
    try {
      const result = await Promise.race([
        Promise.resolve().then(() => ops.exec(String(command), String(cwd), {
          onData: (data) => {
            const text = userBashChunkToUtf8(data);
            if (text.length > 0) {
              piHost.call("ext.sync", "bash.onData", { execId: id, data: text });
            }
          },
          signal: controller.signal,
        })),
        abortedPromise,
      ]);
      if (controller.signal.aborted) return { exitCode: null, cancelled: true };
      if (!result || typeof result !== "object" ||
          (result.exitCode !== undefined && result.exitCode !== null && typeof result.exitCode !== "number")) {
        throw new Error("user_bash operations.exec must resolve to { exitCode: number | null }");
      }
      return { exitCode: result.exitCode === undefined ? null : result.exitCode, cancelled: false };
    } catch (error) {
      if (controller.signal.aborted) return { exitCode: null, cancelled: true };
      throw error;
    } finally {
      clearInterval(timer);
    }
  }

  globalThis.__pi_create_api = createApi;
  globalThis.__pi_run_user_bash_operations = runUserBashOperations;
  globalThis.__pi_call_tool = callTool;
  globalThis.__pi_call_command = callCommand;
  globalThis.__pi_call_shortcut = callShortcut;
  globalThis.__pi_dispatch_event = dispatchEvent;
  globalThis.__pi_dispatch_hook = dispatchHook;
  globalThis.__pi_render_custom = renderCustom;
  globalThis.__pi_render_tool = renderTool;
  globalThis.__pi_transform_markdown = transformMarkdown;
  globalThis.__pi_autocomplete_get = autocompleteGet;
  globalThis.__pi_autocomplete_apply = autocompleteApply;
  globalThis.__pi_autocomplete_triggers = autocompleteTriggers;
  globalThis.__pi_terminal_input = terminalInput;
  globalThis.__pi_custom_input = (id, data) => {
    const record = state.customs.get(Number(id));
    if (!record || !record.component) return false;
    try {
      if (typeof record.component.handleInput === "function") record.component.handleInput(String(data));
      presentCustom(record, false);
      return true;
    } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "custom component input error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return false;
    }
  };
  globalThis.__pi_custom_cancel = (id) => {
    const record = state.customs.get(Number(id));
    if (!record) return false;
    record.closed = true;
    state.customs.delete(record.id);
    try { piHost.call("ext.sync", "ui.custom.close", { customId: record.id, result: null }); } catch (_) {}
    record.resolve(undefined);
    return true;
  };
  globalThis.__pi_editor_input = (data) => {
    const comp = state.editorComponent;
    if (!comp || typeof comp.handleInput !== "function") return false;
    try { comp.handleInput(String(data)); return true; } catch (error) {
      try { piHost.call("ext.sync", "log.error", { message: "editor input error: " + String(error) }); } catch (_) {}
      return false;
    }
  };
  globalThis.__pi_render_editor = renderEditorLines;
  if (typeof globalThis.Intl === "undefined") {
    const makeSupported = () => ({ supportedLocalesOf: (locales) => Array.isArray(locales) ? locales : (locales ? [locales] : []) });
    class DateTimeFormat {
      constructor(locales, options) { this.locales = locales; this.options = options || {}; }
      format(date) {
        const d = date === undefined ? new Date() : new Date(date);
        if (this.options && this.options.dateStyle === undefined && this.options.timeStyle === undefined &&
            this.options.year === undefined && this.options.month === undefined && this.options.day === undefined) {
          return d.toLocaleString ? d.toLocaleString() : d.toString();
        }
        const y = d.getFullYear(), m = String(d.getMonth() + 1).padStart(2, "0"), day = String(d.getDate()).padStart(2, "0");
        return y + "-" + m + "-" + day;
      }
      formatToParts(date) { return [{ type: "literal", value: this.format(date) }]; }
    }
    Object.assign(DateTimeFormat, makeSupported());
    class NumberFormat {
      constructor(locales, options) { this.locales = locales; this.options = options || {}; }
      format(value) {
        const n = Number(value);
        if (!Number.isFinite(n)) return String(n);
        const opts = this.options || {};
        if (opts.maximumFractionDigits !== undefined) return n.toFixed(Math.max(0, Number(opts.maximumFractionDigits)),);
        if (opts.minimumFractionDigits !== undefined) return n.toFixed(Math.max(0, Number(opts.minimumFractionDigits)));
        return String(n);
      }
      formatToParts(value) { return [{ type: "integer", value: this.format(value) }]; }
      resolvedOptions() { return Object.assign({ locale: "en-US", numberingSystem: "latn" }, this.options || {}); }
    }
    Object.assign(NumberFormat, makeSupported());
    class Collator {
      constructor(locales, options) { this.locales = locales; this.options = options || {}; }
      compare(a, b) {
        const x = String(a), y = String(b);
        if (this.options && this.options.numeric) {
          const re = /(\d+)|(\D+)/g;
          const ax = x.match(re) || [], by = y.match(re) || [];
          const len = Math.max(ax.length, by.length);
          for (let i = 0; i < len; i++) {
            const p = ax[i] || "", q = by[i] || "";
            if (p === q) continue;
            const pn = /^\d+$/.test(p), qn = /^\d+$/.test(q);
            if (pn && qn) { const d = Number(p) - Number(q); if (d !== 0) return d; }
            else {
              const pl = p.toLowerCase(), ql = q.toLowerCase();
              if (pl !== ql) return pl < ql ? -1 : 1;
              if (p !== q) return p < q ? -1 : 1;
            }
          }
          return 0;
        }
        const sensitivity = this.options && this.options.sensitivity;
        const xx = sensitivity === "base" ? x.toLowerCase() : x;
        const yy = sensitivity === "base" ? y.toLowerCase() : y;
        return xx === yy ? 0 : (xx < yy ? -1 : 1);
      }
      resolvedOptions() { return Object.assign({ locale: "en", sensitivity: "variant" }, this.options || {}); }
    }
    Object.assign(Collator, makeSupported());
    class PluralRules {
      constructor(locales, options) { this.locales = locales; this.options = options || {}; }
      select(n) { return Number(n) === 1 ? "one" : "other"; }
      selectRange() { return "other"; }
      resolvedOptions() { return Object.assign({ locale: "en", type: "cardinal" }, this.options || {}); }
    }
    Object.assign(PluralRules, makeSupported());
    class RelativeTimeFormat {
      constructor(locales, options) { this.locales = locales; this.options = options || {}; }
      format(value, unit) { return String(value) + " " + String(unit) + (Math.abs(Number(value)) === 1 ? "" : "s"); }
      formatToParts(value, unit) { return [{ type: "literal", value: this.format(value, unit) }]; }
    }
    Object.assign(RelativeTimeFormat, makeSupported());
    const baseIntl = {
      DateTimeFormat, NumberFormat, Collator, PluralRules, RelativeTimeFormat,
      ListFormat: class ListFormat {
        constructor(locales, options) { this.locales = locales; this.options = options || {}; }
        format(items) { const arr = Array.isArray(items) ? items.map(String) : [String(items)]; return arr.join(", "); }
      },
      DisplayNames: class DisplayNames {
        constructor(locales, options) { this.locales = locales; this.options = options || {}; }
        of(code) { return String(code); }
      },
      Segmenter: class Segmenter {
        constructor(locales, options) { this.locales = locales; this.options = options || {}; }
        segment(input) { return Array.from(String(input)).map((s) => ({ segment: s, index: 0, input: String(input), isWordLike: /\p{L}/u.test(s) })); }
      },
      getCanonicalLocales: (locales) => Array.isArray(locales) ? locales.map(String) : (locales ? [String(locales)] : []),
      Locale: class Locale {
        constructor(tag, options) { this.language = String(tag || "en"); this.baseName = this.language; this.options = options || {}; }
        toString() { return this.language; }
      },
    };
    globalThis.Intl = baseIntl;
  }
})();
)PIJS";

const char* kTypeBox = R"PIJS(export const Kind = Symbol.for("TypeBox.Kind");
export const OptionalKind = Symbol.for("TypeBox.Optional");
function opt(schema) { return Object.assign({}, schema, { [OptionalKind]: true }); }
function clean(schema) {
  if (!schema || typeof schema !== "object") return schema;
  if (Array.isArray(schema)) return schema.map(clean);
  const out = {};
  for (const key of Object.keys(schema)) out[key] = clean(schema[key]);
  return out;
}
export const Type = {
  String(options) { return Object.assign({ type: "string" }, options || {}); },
  Number(options) { return Object.assign({ type: "number" }, options || {}); },
  Integer(options) { return Object.assign({ type: "integer" }, options || {}); },
  Boolean(options) { return Object.assign({ type: "boolean" }, options || {}); },
  Null(options) { return Object.assign({ type: "null" }, options || {}); },
  Any(options) { return Object.assign({}, options || {}); },
  Unknown(options) { return Object.assign({}, options || {}); },
  Never(options) { return Object.assign({ not: {} }, options || {}); },
  Not(schema, options) { return Object.assign({ not: schema }, options || {}); },
  Unsafe(schema, options) { return Object.assign({}, schema || {}, options || {}); },
  Undefined(options) { return Object.assign({ type: "undefined" }, options || {}); },
  Void(options) { return Object.assign({ type: "void" }, options || {}); },
  BigInt(options) { return Object.assign({ type: "bigint" }, options || {}); },
  Symbol(options) { return Object.assign({ type: "symbol" }, options || {}); },
  Literal(value, options) { return Object.assign({ const: value }, options || {}); },
  Array(items, options) { return Object.assign({ type: "array", items }, options || {}); },
  Tuple(items, options) { return Object.assign({ type: "array", items, minItems: items.length }, options || {}); },
  Object(properties, options) {
    const props = properties || {};
    const outProps = {};
    const required = [];
    for (const key of Object.keys(props)) {
      const prop = props[key];
      if (prop && typeof prop === "object" && prop[OptionalKind]) {
        outProps[key] = clean(prop);
      } else {
        outProps[key] = clean(prop);
        required.push(key);
      }
    }
    const out = Object.assign({ type: "object", properties: outProps }, options || {});
    if (required.length > 0) out.required = required;
    return out;
  },
  Optional(schema) { return opt(schema); },
  Union(items, options) { return Object.assign({ anyOf: items }, options || {}); },
  Intersect(items, options) { return Object.assign({ allOf: items }, options || {}); },
  Record(key, value, options) { return Object.assign({ type: "object", additionalProperties: value }, options || {}); },
  Enum(values, options) { return Object.assign({ enum: values }, options || {}); },
  Readonly(schema) { return schema; },
  Partial(schema) {
    const out = Object.assign({}, schema);
    delete out.required;
    return out;
  },
  Required(schema) {
    const out = Object.assign({}, schema);
    if (out.properties) out.required = Object.keys(out.properties);
    return out;
  },
  Pick(schema, keys) {
    const out = Object.assign({}, schema, { properties: {} });
    for (const k of keys) if (schema.properties && schema.properties[k]) out.properties[k] = schema.properties[k];
    out.required = (schema.required || []).filter((k) => keys.includes(k));
    return out;
  },
  Omit(schema, keys) {
    const out = Object.assign({}, schema, { properties: {} });
    for (const k of Object.keys(schema.properties || {})) if (!keys.includes(k)) out.properties[k] = schema.properties[k];
    out.required = (schema.required || []).filter((k) => !keys.includes(k));
    return out;
  },
  Ref(name) { return { $ref: name }; },
  RegExp(value, options) { return Object.assign({ type: "string", pattern: value.source }, options || {}); },
  Date(options) { return Object.assign({ type: "string", format: "date-time" }, options || {}); },
};
const __piTypeString = Type.String;
const __piTypeNumber = Type.Number;
const __piTypeInteger = Type.Integer;
const __piTypeBoolean = Type.Boolean;
const __piTypeNull = Type.Null;
const __piTypeAny = Type.Any;
const __piTypeUnknown = Type.Unknown;
const __piTypeNever = Type.Never;
const __piTypeNot = Type.Not;
const __piTypeUnsafe = Type.Unsafe;
const __piTypeUndefined = Type.Undefined;
const __piTypeVoid = Type.Void;
const __piTypeBigInt = Type.BigInt;
const __piTypeSymbol = Type.Symbol;
const __piTypeLiteral = Type.Literal;
const __piTypeArray = Type.Array;
const __piTypeTuple = Type.Tuple;
const __piTypeObject = Type.Object;
const __piTypeOptional = Type.Optional;
const __piTypeUnion = Type.Union;
const __piTypeIntersect = Type.Intersect;
const __piTypeRecord = Type.Record;
const __piTypeEnum = Type.Enum;
const __piTypeReadonly = Type.Readonly;
const __piTypePartial = Type.Partial;
const __piTypeRequired = Type.Required;
const __piTypePick = Type.Pick;
const __piTypeOmit = Type.Omit;
const __piTypeRef = Type.Ref;
const __piTypeRegExp = Type.RegExp;
const __piTypeDate = Type.Date;
export { __piTypeString as String, __piTypeNumber as Number, __piTypeInteger as Integer, __piTypeBoolean as Boolean, __piTypeNull as Null, __piTypeAny as Any, __piTypeUnknown as Unknown, __piTypeNever as Never, __piTypeNot as Not, __piTypeUnsafe as Unsafe, __piTypeUndefined as Undefined, __piTypeVoid as Void, __piTypeBigInt as BigInt, __piTypeSymbol as Symbol, __piTypeLiteral as Literal, __piTypeArray as Array, __piTypeTuple as Tuple, __piTypeObject as Object, __piTypeOptional as Optional, __piTypeUnion as Union, __piTypeIntersect as Intersect, __piTypeRecord as Record, __piTypeEnum as Enum, __piTypeReadonly as Readonly, __piTypePartial as Partial, __piTypeRequired as Required, __piTypePick as Pick, __piTypeOmit as Omit, __piTypeRef as Ref, __piTypeRegExp as RegExp, __piTypeDate as Date };
export default { Type, Kind, String: __piTypeString, Number: __piTypeNumber, Integer: __piTypeInteger, Boolean: __piTypeBoolean, Null: __piTypeNull, Any: __piTypeAny, Unknown: __piTypeUnknown, Never: __piTypeNever, Not: __piTypeNot, Unsafe: __piTypeUnsafe, Undefined: __piTypeUndefined, Void: __piTypeVoid, BigInt: __piTypeBigInt, Symbol: __piTypeSymbol, Literal: __piTypeLiteral, Array: __piTypeArray, Tuple: __piTypeTuple, Object: __piTypeObject, Optional: __piTypeOptional, Union: __piTypeUnion, Intersect: __piTypeIntersect, Record: __piTypeRecord, Enum: __piTypeEnum, Readonly: __piTypeReadonly, Partial: __piTypePartial, Required: __piTypeRequired, Pick: __piTypePick, Omit: __piTypeOmit, Ref: __piTypeRef, RegExp: __piTypeRegExp, Date: __piTypeDate };
)PIJS";

const char* kTypeBoxValue = R"PIJS(function check(schema, value) {
  if (!schema || typeof schema !== "object") return true;
  if (schema.anyOf) return schema.anyOf.some((s) => check(s, value));
  if (schema.allOf) return schema.allOf.every((s) => check(s, value));
  if (schema.const !== undefined) return JSON.stringify(value) === JSON.stringify(schema.const);
  if (schema.enum) return schema.enum.some((v) => JSON.stringify(v) === JSON.stringify(value));
  if (schema.type === "string") return typeof value === "string";
  if (schema.type === "number") return typeof value === "number" && Number.isFinite(value);
  if (schema.type === "integer") return typeof value === "number" && Math.floor(value) === value;
  if (schema.type === "boolean") return typeof value === "boolean";
  if (schema.type === "null") return value === null;
  if (schema.type === "array") return Array.isArray(value) && (!schema.items || value.every((v) => check(schema.items, v)));
  if (schema.type === "object") {
    if (!value || typeof value !== "object" || Array.isArray(value)) return false;
    for (const key of schema.required || []) if (!(key in value)) return false;
    for (const key of Object.keys(value)) {
      if (schema.properties && schema.properties[key]) {
        if (!check(schema.properties[key], value[key])) return false;
      } else if (schema.additionalProperties === false) {
        return false;
      } else if (schema.additionalProperties && typeof schema.additionalProperties === "object") {
        if (!check(schema.additionalProperties, value[key])) return false;
      }
    }
    return true;
  }
  return true;
}
export const Check = (schema, value) => check(schema, value);
export const Errors = (schema, value) => check(schema, value) ? [] : [{ type: 0, schema, path: "", value }];
export const Value = {
  Check,
  Errors,
  Default(schema, value) { return value === undefined ? schema && schema.default : value; },
};
export function Compile(schema) {
  return { Check(value) { return check(schema, value); }, Errors(value) { return check(schema, value) ? [] : []; } };
}
export default { Value, Check, Errors, Compile };
)PIJS";

const char* kTypeBoxCompile = R"PIJS(export function Compile(schema) {
  function check(value) {
    if (!schema || typeof schema !== "object") return true;
    if (schema.anyOf) return schema.anyOf.some(check);
    if (schema.allOf) return schema.allOf.every(check);
    if (schema.type === "string") return typeof value === "string";
    if (schema.type === "number") return typeof value === "number";
    if (schema.type === "boolean") return typeof value === "boolean";
    if (schema.type === "object") {
      if (!value || typeof value !== "object") return false;
      for (const key of schema.required || []) if (!(key in value)) return false;
      return true;
    }
    return true;
  }
  return { Check(value) { return check(value); }, Errors(value) { return check(value) ? [] : [{}]; } };
}
export default { Compile };
)PIJS";

const char* kPiAi = R"PIJS(import { Type } from "typebox";
export function StringEnum(values, options) {
  return Object.assign({ type: "string", enum: Array.isArray(values) ? values : [] }, options || {});
}
export function uuidv7() {
  const hex = () => Math.floor(Math.random() * 16).toString(16);
  let out = "";
  for (let i = 0; i < 32; i++) out += hex();
  return out.slice(0, 8) + "-" + out.slice(8, 12) + "-" + out.slice(12, 16) + "-" + out.slice(16, 20) + "-" + out.slice(20);
}
export function uuidv4() { return uuidv7(); }
export function randomUUID() { return uuidv7(); }
export { Type };
export const isImageContent = (block) => block && block.type === "image";
export const isTextContent = (block) => block && block.type === "text";
export const isToolCall = (block) => block && block.type === "toolCall";
export function contentText(content, separator = "\n") {
  if (typeof content === "string") return content;
  if (!Array.isArray(content)) return "";
  return content.filter((block) => block && block.type === "text" && typeof block.text === "string").map((block) => block.text).join(separator);
}
export const CACHE_WARMING_MAX_IDLE_AGE_MS = 30 * 60 * 1000;
export function clampThinkingLevel(level) { return level; }
export function createProvider(options) { return Object.assign({}, options || {}); }
export function envApiKeyAuth(name) { return { type: "api_key", env: String(name || "") }; }
export function isContextOverflow(error) {
  const msg = String(error && error.message || error || "").toLowerCase();
  return msg.includes("context length") || msg.includes("context_length") || msg.includes("too many tokens") || msg.includes("maximum context");
}
export function getSupportedThinkingLevels() { return ["off", "minimal", "low", "medium", "high", "xhigh"]; }
export function calculateCost() { return { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 }; }
export function collapseSystemMessages(context) {
  const messages = context && Array.isArray(context.messages) ? context.messages : [];
  const head = getCurrentSystemMessage(messages);
  const rest = messages.filter((message) => message && message.role !== "system");
  return Object.assign({}, context || {}, { messages: head ? [head, ...rest] : rest });
}
export function getCurrentSystemMessage(messages) {
  if (!Array.isArray(messages)) return undefined;
  const content = []; const sections = new Map(); let timestamp;
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    if (timestamp === undefined) timestamp = message.timestamp;
    const text = contentText(message.content);
    if (text.length > 0) content.push(text);
    for (const [name, value] of Object.entries(message.sections || {})) {
      if (value === null || value === undefined) sections.delete(name); else sections.set(name, value);
    }
  }
  const tools = getCurrentTools(messages);
  if (timestamp === undefined && tools.length === 0) return undefined;
  const out = { role: "system", content: content.join("\n\n"), timestamp: timestamp === undefined ? 0 : timestamp };
  if (sections.size > 0) out.sections = Object.fromEntries(sections);
  if (tools.length > 0) out.toolsAdded = tools;
  return out;
}
export function getCurrentSystemPrompt(messages) {
  const message = getCurrentSystemMessage(messages);
  return message ? getSystemMessageText(message) : "";
}
export function getSystemMessageText(message) {
  if (!message || typeof message === "string") return "";
  const parts = [contentText(message.content)];
  for (const text of Object.values(message.sections || {})) { if (text !== null && text !== undefined) parts.push(text); }
  return parts.filter((part) => part.length > 0).join("\n\n");
}
export function renderSystemMessageUpdate(message) {
  const parts = [];
  if (!message) return "";
  const text = contentText(message.content);
  if (text.length > 0) parts.push(text);
  for (const [name, value] of Object.entries(message.sections || {})) {
    parts.push(value === null || value === undefined ? `Removed system prompt section "${name}".` : `Updated system prompt section "${name}":\n\n${value}`);
  }
  return parts.join("\n\n");
}
export class ToolCallArgumentsStream {
  constructor(callback) { this.callback = callback; this.arguments = ""; this.closed = false; }
  push(delta) { this.arguments += String(delta || ""); }
  end() { this.closed = true; return this.arguments; }
  get value() { return this.arguments; }
}
export function getCurrentTools(messages) {
  const tools = new Map();
  if (!Array.isArray(messages)) return [];
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    for (const tool of message.toolsRemoved || []) {
      const name = typeof tool === "string" ? tool : (tool && tool.name);
      if (name !== undefined) tools.delete(name);
    }
    for (const tool of message.toolsAdded || []) {
      if (tool && tool.name !== undefined) tools.set(tool.name, tool);
    }
  }
  return [...tools.values()];
}
export function getDeclaredTools(messages) {
  const definitions = new Map();
  if (!Array.isArray(messages)) return [];
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    for (const tool of message.toolsAdded || []) {
      if (tool && tool.name !== undefined) definitions.set(tool.name, tool);
    }
  }
  return [...definitions.values()];
}
export function hasToolRedefinitions(messages) {
  const declared = new Map();
  if (!Array.isArray(messages)) return false;
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    for (const tool of message.toolsAdded || []) {
      if (!tool || tool.name === undefined) continue;
      const prev = declared.get(tool.name);
      if (prev !== undefined && !declarationsEqual(prev, tool)) return true;
      declared.set(tool.name, tool);
    }
  }
  return false;
}
export function toToolDeclaration(tool) { return tool && (tool.declaration || tool); }
export function declarationsEqual(a, b) { return JSON.stringify(a) === JSON.stringify(b); }
export function isRetryableAssistantError(error) {
  const status = error && (error.status || error.statusCode);
  if (typeof status === "number") return status === 408 || status === 409 || status === 429 || status >= 500;
  const msg = String(error && error.message || error || "").toLowerCase();
  return msg.includes("timeout") || msg.includes("overloaded") || msg.includes("rate limit") || msg.includes("econnreset");
}
const sessionResourceCleanups = [];
export function registerSessionResourceCleanup(fn) { if (typeof fn === "function") { sessionResourceCleanups.push(fn); return () => { const i = sessionResourceCleanups.indexOf(fn); if (i >= 0) sessionResourceCleanups.splice(i, 1); }; } return () => {}; }
export function cleanupSessionResources() { for (const fn of sessionResourceCleanups.splice(0)) { try { fn(); } catch (_) {} } }
export function createAssistantMessageEventStream() {
  const queue = [], waiters = [];
  let ended = false;
  let finalMessage;
  let resolveResult;
  let resultSettled = false;
  const resultPromise = new Promise((resolve) => { resolveResult = resolve; });
  const settle = (message) => {
    if (resultSettled) return;
    resultSettled = true;
    finalMessage = message;
    resolveResult(message);
  };
  const deliver = (value) => {
    if (waiters.length) waiters.shift()({ value, done: false });
    else queue.push(value);
  };
  const close = () => {
    ended = true;
    while (waiters.length) waiters.shift()({ value: undefined, done: true });
  };
  const push = (event) => {
    if (ended) return;
    deliver(event);
    if (event && event.type === "done") {
      settle(event.message !== undefined ? event.message : event.partial);
      close();
    } else if (event && event.type === "error") {
      settle(event.error !== undefined ? event.error : event.message);
      close();
    }
  };
  const end = (message) => {
    if (ended) return;
    if (message !== undefined) settle(message);
    else settle(finalMessage || { role: "assistant", content: [], stopReason: "stop" });
    close();
  };
  return {
    push,
    end,
    result() { return resultPromise; },
    [Symbol.asyncIterator]() {
      return {
        next() {
          if (queue.length) return Promise.resolve({ value: queue.shift(), done: false });
          if (ended) return Promise.resolve({ value: undefined, done: true });
          return new Promise((resolve) => waiters.push(resolve));
        },
        return() { close(); return Promise.resolve({ value: undefined, done: true }); },
      };
    },
  };
}
export function registerApiProvider() {}
function hostAiNormalizeModel(model) {
  const m = model && typeof model === "object" ? model : {};
  return Object.assign({}, m, {
    id: m.id !== undefined ? String(m.id) : "unknown",
    name: m.name !== undefined ? String(m.name) : (m.id !== undefined ? String(m.id) : "unknown"),
    provider: m.provider !== undefined ? String(m.provider) : "unknown",
    api: m.api !== undefined ? String(m.api) : "openai-completions",
    baseUrl: m.baseUrl !== undefined ? String(m.baseUrl) : "",
    reasoning: !!m.reasoning,
    input: Array.isArray(m.input) ? m.input.slice() : ["text"],
    contextWindow: Number(m.contextWindow) || 0,
    maxTokens: Number(m.maxTokens) || 0,
  });
}
function hostAiErrorAssistant(model, text, reason) {
  const m = hostAiNormalizeModel(model);
  return {
    role: "assistant", content: [], api: m.api, provider: m.provider, model: m.id,
    usage: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0,
      cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } },
    stopReason: reason || "error", errorMessage: String(text && text.message ? text.message : text),
    timestamp: Date.now(),
  };
}
function hostAiStreamFromMessage(stream, model, message) {
  const m = hostAiNormalizeModel(model);
  const msg = message && typeof message === "object" && message.role === "assistant" ? message : hostAiErrorAssistant(m, "No response from host model runtime");
  const partialBase = Object.assign({}, msg, { content: [], stopReason: "pending" });
  const accumulated = [];
  const blocks = Array.isArray(msg.content) ? msg.content : [];
  for (let i = 0; i < blocks.length; i++) {
    const block = blocks[i];
    if (!block || typeof block !== "object") continue;
    if (block.type === "text") {
      stream.push({ type: "text_start", contentIndex: i, partial: Object.assign({}, partialBase, { content: accumulated.slice() }) });
      accumulated.push(block);
      const partial = Object.assign({}, partialBase, { content: accumulated.slice() });
      stream.push({ type: "text_delta", contentIndex: i, delta: String(block.text || ""), partial });
      stream.push({ type: "text_end", contentIndex: i, content: String(block.text || ""), partial });
    } else if (block.type === "thinking") {
      stream.push({ type: "thinking_start", contentIndex: i, partial: Object.assign({}, partialBase, { content: accumulated.slice() }) });
      accumulated.push(block);
      const partial = Object.assign({}, partialBase, { content: accumulated.slice() });
      stream.push({ type: "thinking_delta", contentIndex: i, delta: String(block.thinking || block.text || ""), partial });
      stream.push({ type: "thinking_end", contentIndex: i, content: String(block.thinking || block.text || ""), partial });
    } else if (block.type === "toolCall") {
      accumulated.push(block);
      stream.push({ type: "toolcall_end", contentIndex: i, toolCall: block, partial: Object.assign({}, partialBase, { content: accumulated.slice() }) });
    } else {
      accumulated.push(block);
    }
  }
  if (msg.stopReason === "error" || msg.stopReason === "aborted") {
    stream.push({ type: "error", reason: msg.stopReason, error: msg });
    stream.end(msg);
  } else {
    stream.push({ type: "done", reason: msg.stopReason || "stop", message: msg });
    stream.end(msg);
  }
}

const PI_VALIDATION_FORMATS = {
  email: (v) => /^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(v),
  uri: (v) => { try { new URL(v); return true; } catch (_) { return /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(v); } },
  url: (v) => { try { new URL(v); return true; } catch (_) { return false; } },
  uuid: (v) => /^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/.test(v),
  "date-time": (v) => !Number.isNaN(Date.parse(v)),
  date: (v) => /^\d{4}-\d{2}-\d{2}$/.test(v) && !Number.isNaN(Date.parse(v)),
  time: (v) => /^\d{2}:\d{2}:\d{2}(\.\d+)?(Z|[+-]\d{2}:\d{2})?$/.test(v),
  hostname: (v) => /^[a-zA-Z0-9]([a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(\.[a-zA-Z0-9]([a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$/.test(v),
  ipv4: (v) => /^((25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$/.test(v),
};
function validationHasOwn(obj, key) { return Object.prototype.hasOwnProperty.call(obj, key); }
function validationTypeName(value) {
  if (value === null) return "null";
  if (Array.isArray(value)) return "array";
  if (typeof value === "number" && !Number.isFinite(value)) return String(value);
  if (value instanceof Uint8Array) return "bytes";
  return typeof value;
}
function validationPlainObject(value) { return value !== null && typeof value === "object" && !Array.isArray(value) && !(value instanceof Uint8Array); }
function validationEqual(a, b) {
  if (a === b) return true;
  if (typeof a === "number" && typeof b === "number" && Number.isNaN(a) && Number.isNaN(b)) return true;
  if (Array.isArray(a) && Array.isArray(b)) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (!validationEqual(a[i], b[i])) return false;
    return true;
  }
  if (validationPlainObject(a) && validationPlainObject(b)) {
    const ka = Object.keys(a), kb = Object.keys(b);
    if (ka.length !== kb.length) return false;
    for (const key of ka) if (!validationHasOwn(b, key) || !validationEqual(a[key], b[key])) return false;
    return true;
  }
  return false;
}
function validationMatchesType(value, type) {
  if (type === "number") return typeof value === "number" && Number.isFinite(value);
  if (type === "integer") return typeof value === "number" && Number.isInteger(value);
  if (type === "string") return typeof value === "string";
  if (type === "boolean") return typeof value === "boolean";
  if (type === "null") return value === null;
  if (type === "array") return Array.isArray(value);
  if (type === "object") return validationPlainObject(value);
  if (type === "bytes") return value instanceof Uint8Array;
  if (type === "bigint") return typeof value === "bigint";
  if (type === "undefined") return value === undefined;
  return true;
}
function validationTypes(schema) {
  if (typeof schema.type === "string") return [schema.type];
  if (Array.isArray(schema.type)) return schema.type.filter((t) => typeof t === "string");
  return [];
}
function validationResolveRef(root, ref) {
  if (typeof ref !== "string" || !ref.startsWith("#")) return { found: false, node: false };
  if (ref === "#") return { found: true, node: root };
  if (!ref.startsWith("#/")) return { found: false, node: false };
  let node = root;
  const parts = ref.slice(2).split("/");
  for (const raw of parts) {
    const part = raw.replace(/~1/g, "/").replace(/~0/g, "~");
    if (node && typeof node === "object" && validationHasOwn(node, part)) node = node[part];
    else return { found: false, node: false };
  }
  return { found: true, node };
}
function validationNode(schema, root) {
  if (schema && typeof schema === "object" && typeof schema.$ref === "string") {
    const resolved = validationResolveRef(root, schema.$ref);
    if (resolved.found) return resolved.node;
  }
  return schema;
}
function validationAllowsNull(schema, root, depth) {
  if (depth > 32 || !schema || typeof schema !== "object") return false;
  const node = validationNode(schema, root);
  if (node !== schema) return validationAllowsNull(node, root, depth + 1);
  const types = validationTypes(schema);
  if (types.includes("null")) return true;
  if (validationHasOwn(schema, "const") && schema.const === null) return true;
  if (Array.isArray(schema.enum) && schema.enum.some((v) => v === null)) return true;
  if (Array.isArray(schema.anyOf) && schema.anyOf.some((s) => validationAllowsNull(s, root, depth + 1))) return true;
  if (Array.isArray(schema.oneOf) && schema.oneOf.some((s) => validationAllowsNull(s, root, depth + 1))) return true;
  if (Array.isArray(schema.allOf) && schema.allOf.length > 0 && schema.allOf.every((s) => validationAllowsNull(s, root, depth + 1))) return true;
  return false;
}
function validationDropOptionalNulls(value, schema, root, depth) {
  if (depth > 64 || !schema || typeof schema !== "object") return value;
  const node = validationNode(schema, root);
  if (node !== schema) return validationDropOptionalNulls(value, node, root, depth + 1);
  if (Array.isArray(value)) {
    let changed = false;
    const out = value.map((item, index) => {
      let itemSchema = schema.items;
      if (Array.isArray(schema.items)) itemSchema = index < schema.items.length ? schema.items[index] : schema.additionalItems;
      else if (Array.isArray(schema.prefixItems)) itemSchema = index < schema.prefixItems.length ? schema.prefixItems[index] : schema.items;
      const next = itemSchema === undefined ? item : validationDropOptionalNulls(item, itemSchema, root, depth + 1);
      if (next !== item) changed = true;
      return next;
    });
    return changed ? out : value;
  }
  if (!validationPlainObject(value)) return value;
  const properties = schema.properties && typeof schema.properties === "object" ? schema.properties : null;
  if (!properties && !schema.patternProperties && schema.additionalProperties === undefined) return value;
  const required = new Set(Array.isArray(schema.required) ? schema.required : []);
  let out;
  const set = (key, next) => { if (!out) out = Object.assign({}, value); out[key] = next; };
  const drop = (key) => { if (!out) out = Object.assign({}, value); delete out[key]; };
  for (const key of Object.keys(value)) {
    let propSchema = properties && validationHasOwn(properties, key) ? properties[key] : undefined;
    if (propSchema === undefined && schema.patternProperties && typeof schema.patternProperties === "object") {
      for (const [pattern, candidate] of Object.entries(schema.patternProperties)) {
        try { if (new RegExp(pattern).test(key)) { propSchema = candidate; break; } } catch (_) {}
      }
    }
    if (propSchema === undefined && schema.additionalProperties && typeof schema.additionalProperties === "object") propSchema = schema.additionalProperties;
    if (value[key] === null && propSchema !== undefined && properties && validationHasOwn(properties, key) && !required.has(key) && !validationAllowsNull(propSchema, root, 0)) {
      drop(key);
      continue;
    }
    if (propSchema !== undefined) {
      const next = validationDropOptionalNulls(value[key], propSchema, root, depth + 1);
      if (next !== value[key]) set(key, next);
    }
  }
  return out || value;
}
function validationTryNumber(value) {
  if (typeof value === "number" && Number.isFinite(value)) return value;
  if (typeof value === "boolean") return value ? 1 : 0;
  if (value === null || value === undefined) return 0;
  if (typeof value === "string") {
    if (value.trim() === "") return 0;
    const n = Number(value);
    if (Number.isFinite(n)) return n;
    const lower = value.toLowerCase();
    if (lower === "true") return 1;
    if (lower === "false") return 0;
  }
  return undefined;
}
function validationTryBoolean(value) {
  if (typeof value === "boolean") return value;
  if (typeof value === "number") { if (value === 0) return false; if (value === 1) return true; return undefined; }
  if (value === null || value === undefined) return false;
  if (typeof value === "string") {
    const lower = value.toLowerCase();
    if (lower === "true" || value === "1") return true;
    if (lower === "false" || value === "0") return false;
  }
  return undefined;
}
function validationTryString(value) {
  if (typeof value === "string") return value;
  if (typeof value === "number" || typeof value === "boolean") return String(value);
  if (value === null) return "null";
  if (value === undefined) return "";
  return undefined;
}
function validationTryNull(value) {
  if (value === null) return null;
  if (typeof value === "string") {
    const lower = value.toLowerCase();
    if (lower === "null" || lower === "undefined" || value === "" || value === "0") return null;
  }
  if (value === "" || value === 0 || value === false) return null;
  return undefined;
}
function validationPrimitiveCoerce(value, type) {
  if (type === "number" || type === "integer") {
    if (value === null) return 0;
    if (typeof value === "string" && value.trim() !== "") {
      const parsed = Number(value);
      if (type === "number" ? Number.isFinite(parsed) : Number.isInteger(parsed)) return parsed;
    }
    if (typeof value === "boolean") return value ? 1 : 0;
    return value;
  }
  if (type === "boolean") {
    if (value === null) return false;
    if (value === "true" || value === 1) return true;
    if (value === "false" || value === 0) return false;
    return value;
  }
  if (type === "string") {
    if (value === null) return "";
    if (typeof value === "number" || typeof value === "boolean") return String(value);
    return value;
  }
  if (type === "null") return value === "" || value === 0 || value === false ? null : value;
  return value;
}
function validationConvert(schema, value, root, depth) {
  if (depth > 64 || schema === true || schema === false || !schema || typeof schema !== "object") return value;
  if (typeof schema.$ref === "string") {
    const resolved = validationResolveRef(root, schema.$ref);
    if (resolved.found) value = validationConvert(resolved.node, value, root, depth + 1);
    if (!schema.type && !schema.properties && !schema.items && !schema.anyOf && !schema.oneOf && !schema.allOf) return value;
  }
  if (validationHasOwn(schema, "const")) {
    if (validationEqual(value, schema.const)) return value;
    const literal = schema.const;
    let converted;
    if (literal === null) converted = validationTryNull(value);
    else if (typeof literal === "number") { converted = validationTryNumber(value); if (typeof literal === "number" && Number.isInteger(literal) && converted !== undefined) converted = Math.trunc(converted); }
    else if (typeof literal === "boolean") converted = validationTryBoolean(value);
    else if (typeof literal === "string") converted = validationTryString(value);
    if (converted !== undefined && validationEqual(converted, literal)) return converted;
    return value;
  }
  if (Array.isArray(schema.enum) && schema.enum.length > 0) {
    if (schema.enum.some((v) => validationEqual(v, value))) return value;
    for (const candidate of schema.enum) {
      let converted;
      if (typeof candidate === "number") converted = validationTryNumber(value);
      else if (typeof candidate === "boolean") converted = validationTryBoolean(value);
      else if (typeof candidate === "string") converted = validationTryString(value);
      else if (candidate === null) converted = validationTryNull(value);
      else continue;
      if (converted !== undefined && validationEqual(converted, candidate)) return converted;
    }
    return value;
  }
  if (Array.isArray(schema.allOf)) {
    for (const member of schema.allOf) value = validationConvert(member, value, root, depth + 1);
  }
  if (Array.isArray(schema.anyOf) || Array.isArray(schema.oneOf)) {
    const branches = Array.isArray(schema.anyOf) ? schema.anyOf : schema.oneOf;
    for (const branch of branches) {
      const converted = validationConvert(branch, value, root, depth + 1);
      const errors = [];
      validationCollect(branch, converted, root, "", errors, depth + 1);
      if (errors.length === 0) return converted;
    }
  }
  const types = validationTypes(schema);
  const matches = types.length === 0 || types.some((t) => validationMatchesType(value, t));
  if (!matches) {
    for (const type of types) {
      if ((type === "object" || type === "array") && type === "array" && !Array.isArray(value)) {
        const itemConverted = validationConvertArrayItem(schema, [value], root, depth + 1);
        if (Array.isArray(itemConverted)) return itemConverted;
        return [value];
      }
      let converted;
      if (type === "number" || type === "integer") converted = validationTryNumber(value);
      else if (type === "boolean") converted = validationTryBoolean(value);
      else if (type === "string") converted = validationTryString(value);
      else if (type === "null") converted = validationTryNull(value);
      else if (type === "array") converted = [value];
      if (converted !== undefined && validationMatchesType(converted, type)) {
        return validationConvertSchemaBody(schema, converted, root, depth + 1);
      }
    }
    return value;
  }
  if (types.length === 0) {
    if (value === null) return value;
    for (const type of ["null", "boolean", "number", "string", "array", "object"]) {
      if (validationMatchesType(value, type)) break;
    }
  }
  return validationConvertSchemaBody(schema, value, root, depth + 1);
}
function validationConvertArrayItem(schema, value, root, depth) {
  const out = value.slice();
  for (let i = 0; i < out.length; i++) {
    let itemSchema = schema.items;
    if (Array.isArray(schema.items)) itemSchema = i < schema.items.length ? schema.items[i] : schema.additionalItems;
    else if (Array.isArray(schema.prefixItems)) itemSchema = i < schema.prefixItems.length ? schema.prefixItems[i] : schema.items;
    if (itemSchema !== undefined) out[i] = validationConvert(itemSchema, out[i], root, depth + 1);
  }
  return out;
}
function validationConvertSchemaBody(schema, value, root, depth) {
  if (typeof schema.$ref === "string") {
    const resolved = validationResolveRef(root, schema.$ref);
    if (resolved.found) value = validationConvertSchemaBody(resolved.node, value, root, depth + 1);
  }
  if (Array.isArray(value)) {
    let out = value.slice();
    for (let i = 0; i < out.length; i++) {
      let itemSchema = schema.items;
      if (Array.isArray(schema.items)) itemSchema = i < schema.items.length ? schema.items[i] : schema.additionalItems;
      else if (Array.isArray(schema.prefixItems)) itemSchema = i < schema.prefixItems.length ? schema.prefixItems[i] : schema.items;
      if (itemSchema !== undefined) out[i] = validationConvert(itemSchema, out[i], root, depth + 1);
    }
    return out;
  }
  if (validationPlainObject(value)) {
    let out = value;
    const properties = schema.properties && typeof schema.properties === "object" ? schema.properties : {};
    const patterns = schema.patternProperties && typeof schema.patternProperties === "object" ? Object.entries(schema.patternProperties) : [];
    for (const key of Object.keys(value)) {
      let matched = validationHasOwn(properties, key);
      let next = value[key];
      if (matched) next = validationConvert(properties[key], next, root, depth + 1);
      for (const [pattern, propSchema] of patterns) {
        try {
          if (new RegExp(pattern).test(key)) {
            matched = true;
            next = validationConvert(propSchema, next, root, depth + 1);
          }
        } catch (_) {}
      }
      if (!matched && schema.additionalProperties && typeof schema.additionalProperties === "object") {
        next = validationConvert(schema.additionalProperties, next, root, depth + 1);
      }
      if (next !== value[key]) {
        if (out === value) out = Object.assign({}, value);
        out[key] = next;
      }
    }
    return out;
  }
  // pass 3 primitive coercion for type arrays / leftover values
  const types = validationTypes(schema);
  for (const type of types) {
    if (validationMatchesType(value, type)) return value;
  }
  for (const type of types) {
    const coerced = validationPrimitiveCoerce(value, type);
    if (coerced !== value && validationMatchesType(coerced, type)) return coerced;
  }
  return value;
}
function validationPush(out, path, message) { out.push({ path, message: message }); }
function validationCollect(schema, value, root, path, out, depth) {
  if (depth > 64) return;
  if (schema === true) return;
  if (schema === false) { validationPush(out, path, "no value is allowed here"); return; }
  if (!schema || typeof schema !== "object") return;
  if (typeof schema.$ref === "string") {
    const resolved = validationResolveRef(root, schema.$ref);
    if (!resolved.found) validationPush(out, path, "unresolved reference " + schema.$ref);
    else validationCollect(resolved.node, value, root, path, out, depth + 1);
  }
  if (schema.type !== undefined) {
    const types = Array.isArray(schema.type) ? schema.type : [schema.type];
    if (!types.some((type) => validationMatchesType(value, type))) {
      validationPush(out, path, "expected " + types.join(" or ") + ", got " + validationTypeName(value));
      return;
    }
  }
  if (Array.isArray(schema.enum) && !schema.enum.some((v) => validationEqual(v, value))) {
    validationPush(out, path, "expected one of " + schema.enum.map((v) => JSON.stringify(v)).join(", "));
  }
  if (validationHasOwn(schema, "const") && !validationEqual(schema.const, value)) {
    validationPush(out, path, "expected " + JSON.stringify(schema.const));
  }
  if (typeof value === "string") {
    const length = Array.from(value).length;
    if (typeof schema.minLength === "number" && length < schema.minLength) validationPush(out, path, "expected at least " + schema.minLength + " characters");
    if (typeof schema.maxLength === "number" && length > schema.maxLength) validationPush(out, path, "expected at most " + schema.maxLength + " characters");
    if (typeof schema.pattern === "string") {
      let ok = true;
      try { ok = new RegExp(schema.pattern).test(value); } catch (_) { ok = true; }
      if (!ok) validationPush(out, path, "expected to match " + schema.pattern);
    }
    if (typeof schema.format === "string" && validationHasOwn(PI_VALIDATION_FORMATS, schema.format)) {
      if (!PI_VALIDATION_FORMATS[schema.format](value)) validationPush(out, path, "expected format " + schema.format);
    }
  }
  if (typeof value === "number") {
    if (typeof schema.minimum === "number" && value < schema.minimum) validationPush(out, path, "expected >= " + schema.minimum);
    if (typeof schema.maximum === "number" && value > schema.maximum) validationPush(out, path, "expected <= " + schema.maximum);
    if (typeof schema.exclusiveMinimum === "number" && value <= schema.exclusiveMinimum) validationPush(out, path, "expected > " + schema.exclusiveMinimum);
    if (typeof schema.exclusiveMaximum === "number" && value >= schema.exclusiveMaximum) validationPush(out, path, "expected < " + schema.exclusiveMaximum);
    if (typeof schema.multipleOf === "number" && schema.multipleOf !== 0) {
      const quotient = value / schema.multipleOf;
      if (Math.abs(quotient - Math.round(quotient)) > 1e-9) validationPush(out, path, "expected a multiple of " + schema.multipleOf);
    }
  }
  if (validationPlainObject(value)) {
    const properties = schema.properties && typeof schema.properties === "object" ? schema.properties : {};
    const required = Array.isArray(schema.required) ? schema.required : [];
    for (const key of required) {
      if (typeof key !== "string") continue;
      let accepted = false;
      if (validationHasOwn(value, key) && value[key] === undefined && validationHasOwn(properties, key)) {
        const probe = [];
        validationCollect(properties[key], undefined, root, path + "/" + key, probe, depth + 1);
        accepted = probe.length === 0;
      }
      if (!validationHasOwn(value, key) || (value[key] === undefined && !accepted)) {
        validationPush(out, path + "/" + key, "missing");
      }
    }
    for (const key of Object.keys(properties)) {
      if (validationHasOwn(value, key) && value[key] !== undefined) {
        validationCollect(properties[key], value[key], root, path + "/" + key, out, depth + 1);
      }
    }
    const patterns = schema.patternProperties && typeof schema.patternProperties === "object" ? Object.entries(schema.patternProperties) : [];
    for (const key of Object.keys(value)) {
      let matched = validationHasOwn(properties, key);
      for (const [pattern, propSchema] of patterns) {
        let test = false;
        try { test = new RegExp(pattern).test(key); } catch (_) {}
        if (test) { matched = true; validationCollect(propSchema, value[key], root, path + "/" + key, out, depth + 1); }
      }
      if (!matched && schema.additionalProperties !== undefined) {
        if (schema.additionalProperties === false) validationPush(out, path + "/" + key, "unknown field");
        else validationCollect(schema.additionalProperties, value[key], root, path + "/" + key, out, depth + 1);
      }
      if (schema.propertyNames !== undefined) {
        const probe = [];
        validationCollect(schema.propertyNames, key, root, path + "/" + key, probe, depth + 1);
        if (probe.length > 0) validationPush(out, path + "/" + key, "invalid property name");
      }
    }
    const count = Object.keys(value).length;
    if (typeof schema.minProperties === "number" && count < schema.minProperties) validationPush(out, path, "expected at least " + schema.minProperties + " properties");
    if (typeof schema.maxProperties === "number" && count > schema.maxProperties) validationPush(out, path, "expected at most " + schema.maxProperties + " properties");
    const dependencies = Object.assign({}, schema.dependentRequired && typeof schema.dependentRequired === "object" ? schema.dependentRequired : {}, schema.dependencies && typeof schema.dependencies === "object" ? schema.dependencies : {});
    for (const [key, dep] of Object.entries(dependencies)) {
      if (!validationHasOwn(value, key)) continue;
      if (Array.isArray(dep)) {
        for (const requiredKey of dep) if (!validationHasOwn(value, requiredKey)) validationPush(out, path + "/" + requiredKey, "required when " + key + " is present");
      } else {
        validationCollect(dep, value, root, path, out, depth + 1);
      }
    }
    if (schema.dependentSchemas && typeof schema.dependentSchemas === "object") {
      for (const [key, depSchema] of Object.entries(schema.dependentSchemas)) {
        if (validationHasOwn(value, key)) validationCollect(depSchema, value, root, path, out, depth + 1);
      }
    }
  }
  if (Array.isArray(value)) {
    let prefix = [];
    let rest;
    if (Array.isArray(schema.items)) { prefix = schema.items; rest = schema.additionalItems; }
    else { if (Array.isArray(schema.prefixItems)) prefix = schema.prefixItems; rest = schema.items; }
    for (let i = 0; i < value.length; i++) {
      const itemSchema = i < prefix.length ? prefix[i] : rest;
      if (itemSchema !== undefined) validationCollect(itemSchema, value[i], root, path + "/" + i, out, depth + 1);
    }
    if (typeof schema.minItems === "number" && value.length < schema.minItems) validationPush(out, path, "expected at least " + schema.minItems + " items");
    if (typeof schema.maxItems === "number" && value.length > schema.maxItems) validationPush(out, path, "expected at most " + schema.maxItems + " items");
    if (schema.uniqueItems === true) {
      for (let i = 0; i < value.length; i++) for (let j = i + 1; j < value.length; j++) {
        if (validationEqual(value[i], value[j])) { validationPush(out, path, "expected unique items"); i = value.length; break; }
      }
    }
    if (schema.contains !== undefined) {
      const min = typeof schema.minContains === "number" ? schema.minContains : 1;
      const max = typeof schema.maxContains === "number" ? schema.maxContains : Infinity;
      let matches = 0;
      for (const item of value) {
        const probe = [];
        validationCollect(schema.contains, item, root, path, probe, depth + 1);
        if (probe.length === 0) matches++;
      }
      if (matches < min || matches > max) validationPush(out, path, "expected " + (max === Infinity ? "at least " + min : "between " + min + " and " + max) + " matching items");
    }
  }
  if (Array.isArray(schema.allOf)) for (const member of schema.allOf) validationCollect(member, value, root, path, out, depth + 1);
  const unionCheck = (branches, exactlyOne, keyword) => {
    let matches = 0;
    let bestErrors;
    let bestScore = -1;
    for (const branch of branches) {
      const errors = [];
      validationCollect(branch, value, root, path, errors, depth + 1);
      if (errors.length === 0) { matches++; continue; }
      let declared = 0;
      const resolved = validationNode(branch, root);
      if (validationPlainObject(value) && resolved && resolved.properties && typeof resolved.properties === "object") {
        for (const key of Object.keys(value)) if (validationHasOwn(resolved.properties, key)) declared++;
      }
      const score = declared * 10000 + (errors[0] ? errors[0].path.length : 0);
      if (bestErrors === undefined || score > bestScore) { bestErrors = errors; bestScore = score; }
    }
    if (exactlyOne ? matches === 1 : matches > 0) return;
    if (matches > 1) { validationPush(out, path, "matches more than one alternative"); return; }
    if (bestErrors && bestErrors.length) for (const error of bestErrors) out.push(error);
    else validationPush(out, path, "matches no alternative");
  };
  if (Array.isArray(schema.anyOf)) unionCheck(schema.anyOf, false, "anyOf");
  if (Array.isArray(schema.oneOf)) unionCheck(schema.oneOf, true, "oneOf");
  if (schema.not !== undefined) {
    const probe = [];
    validationCollect(schema.not, value, root, path, probe, depth + 1);
    if (probe.length === 0) validationPush(out, path, "must not match the schema in not");
  }
  if (schema.if !== undefined) {
    const probe = [];
    validationCollect(schema.if, value, root, path, probe, depth + 1);
    const branch = probe.length === 0 ? schema.then : schema.else;
    if (branch !== undefined) validationCollect(branch, value, root, path, out, depth + 1);
  }
}
function validationFormatPath(pointer) {
  if (!pointer) return "root";
  return pointer.endsWith("/") ? pointer.slice(1, -1).replace(/~1/g, "/").replace(/~0/g, "~").split("/").join(".") : pointer.slice(1).split("/").map((segment) => segment.replace(/~1/g, "/").replace(/~0/g, "~")).join(".");
}
export function validateToolArguments(tool, toolCall) {
  if (toolCall && toolCall.argumentsError) {
    throw new Error('Invalid arguments for tool "' + (toolCall.name !== undefined ? toolCall.name : (tool && tool.name)) + '": ' + toolCall.argumentsError);
  }
  const rawArguments = toolCall && toolCall.arguments !== undefined ? toolCall.arguments : toolCall;
  let cloned;
  try { cloned = typeof structuredClone === "function" ? structuredClone(rawArguments) : JSON.parse(JSON.stringify(rawArguments)); }
  catch (_) { cloned = rawArguments; }
  const schema = tool && tool.parameters;
  if (schema === undefined || schema === null) return cloned;
  const dropped = validationDropOptionalNulls(cloned, schema, schema, 0);
  const converted = validationConvert(schema, dropped, schema, 0);
  const errors = [];
  validationCollect(schema, converted, schema, "", errors, 0);
  if (errors.length === 0) return converted;
  const toolName = toolCall && toolCall.name !== undefined ? toolCall.name : (tool && tool.name);
  const lines = errors.map((error) => "  - " + validationFormatPath(error.path) + ": " + error.message).join("\n");
  throw new Error('Validation failed for tool "' + toolName + '":\n' + lines + "\n\nReceived arguments:\n" + JSON.stringify(rawArguments, null, 2));
}
export function validateToolCall(tools, toolCall) {
  const list = Array.isArray(tools) ? tools : [];
  const tool = list.find((t) => t && t.name === toolCall.name);
  if (!tool) throw new Error('Tool "' + toolCall.name + '" not found');
  return validateToolArguments(tool, toolCall);
}

export function streamSimple(model, context, options) {
  const stream = createAssistantMessageEventStream();
  const modelObj = hostAiNormalizeModel(model);
  const opts = options || {};
  const params = {
    model: modelObj, context: context || { messages: [] }, options: opts,
    hooks: {
      onPayload: typeof opts.onPayload === "function",
      onResponse: typeof opts.onResponse === "function",
    },
  };
  let started;
  try { started = piHost.call("ext.sync", "sdk.streamStart", params); } catch (_) { started = undefined; }
  if (started && typeof started === "object" && started.error && started.streamId === undefined) {
    const message = started.message || hostAiErrorAssistant(modelObj, started.error);
    stream.push({ type: "error", reason: "error", error: message });
    stream.end(message);
    return stream;
  }
  if (started && typeof started === "object" && started.streamId !== undefined) {
    const streamId = started.streamId;
    let finished = false;
    let timer = null;
    const signal = opts.signal;
    const cleanup = () => {
      if (timer !== null) { try { clearTimeout(timer); } catch (_) {} timer = null; }
      if (signal && typeof signal.removeEventListener === "function" && onAbort) {
        try { signal.removeEventListener("abort", onAbort); } catch (_) {}
      }
    };
    const callHost = (op, payload) => {
      try { return piHost.call("ext.sync", op, payload); } catch (_) { return undefined; }
    };
    const finish = (message) => {
      if (finished) return;
      finished = true;
      cleanup();
      callHost("sdk.streamDispose", { streamId });
    };
    const notifyStreamEvent = (event) => {
      if (opts && typeof opts.onProviderStreamEvent === "function") {
        try {
          const result = opts.onProviderStreamEvent(event, modelObj);
          if (result && typeof result.catch === "function") result.catch(() => {});
        } catch (_) {}
      }
    };
    const onAbort = () => { callHost("sdk.streamAbort", { streamId }); };
    if (signal) {
      if (signal.aborted) onAbort();
      else if (typeof signal.addEventListener === "function") signal.addEventListener("abort", onAbort, { once: true });
    }
    const poll = async () => {
      if (finished) return;
      timer = null;
      const result = callHost("sdk.streamPoll", { streamId });
      if (!result || typeof result !== "object") {
        const message = hostAiErrorAssistant(modelObj, "Host model stream unavailable");
        stream.push({ type: "error", reason: "error", error: message });
        stream.end(message);
        finish(message);
        return;
      }
      const events = Array.isArray(result.events) ? result.events : [];
      for (const event of events) {
        if (finished) return;
        if (!event || typeof event !== "object") continue;
        if (event.type === "payload" && typeof opts.onPayload === "function") {
          let next;
          let hookError = "";
          try {
            next = await opts.onPayload(event.payload, modelObj);
          } catch (error) {
            hookError = String(error && error.message ? error.message : error);
          }
          callHost("sdk.streamContinue", {
            streamId,
            replace: !hookError && next !== undefined && next !== null,
            payload: next === undefined ? null : next,
            error: hookError || undefined,
          });
          continue;
        }
        if (event.type === "response" && typeof opts.onResponse === "function") {
          let hookError = "";
          try {
            await opts.onResponse(event.response, modelObj);
          } catch (error) {
            hookError = String(error && error.message ? error.message : error);
          }
          callHost("sdk.streamContinue", { streamId, error: hookError || undefined });
          continue;
        }
        notifyStreamEvent(event);
        if (event.type === "done") {
          const message = event.message || event.partial || hostAiErrorAssistant(modelObj, "Empty model response");
          stream.push({ type: "done", reason: event.reason || message.stopReason || "stop", message });
          stream.end(message);
          finish(message);
          return;
        }
        if (event.type === "error") {
          const message = event.error || event.message || hostAiErrorAssistant(modelObj, "Model stream failed");
          stream.push({ type: "error", reason: event.reason || message.stopReason || "error", error: message });
          stream.end(message);
          finish(message);
          return;
        }
        stream.push(event);
      }
      if (result.done) {
        const message = result.message || hostAiErrorAssistant(modelObj, result.error || "Model stream ended without result");
        stream.push({ type: "error", reason: message.stopReason || "error", error: message });
        stream.end(message);
        finish(message);
        return;
      }
      if (!finished) timer = setTimeout(poll, 5);
    };
    timer = setTimeout(poll, 0);
    return stream;
  }
  let message;
  try {
    const result = piHost.call("ext.sync", "sdk.streamSimple", params);
    message = result && typeof result === "object" && result.role === "assistant"
      ? result
      : hostAiErrorAssistant(modelObj, "No response from host model runtime");
  } catch (error) {
    message = hostAiErrorAssistant(modelObj, error);
  }
  hostAiStreamFromMessage(stream, modelObj, message);
  return stream;
}
export function stream(model, context, options) { return streamSimple(model, context, options); }
export function completeSimple(model, context, options) { return streamSimple(model, context, options).result(); }
export function complete(model, context, options) { return stream(model, context, options).result(); }
export const PI_AI_VERSION = "1.11.0";
export const PI_ATTRIBUTION = { name: "pi", url: "https://pi.dev", categories: ["cli-agent"] };
export function mergeClientIdentity(...sources) {
  let merged;
  for (const source of sources) {
    if (!source || typeof source !== "object") continue;
    merged = Object.assign({}, merged);
    for (const key of ["userAgent", "attribution", "version", "client"]) {
      if (source[key] !== undefined) merged[key] = source[key];
    }
  }
  return merged;
}
export function getClientVersion(identity) {
  return identity && identity.version !== undefined ? identity.version : PI_AI_VERSION;
}
function identityRuntimeDescription() {
  const versions = typeof process !== "undefined" && process.versions ? process.versions : {};
  if (versions.bun) return "bun/" + versions.bun;
  if (versions.node) return "node/" + (typeof process !== "undefined" ? process.version : "");
  return undefined;
}
function formatUserAgentWithClient(identity, client) {
  const mode = identity && identity.userAgent !== undefined ? identity.userAgent : "detailed";
  if (mode && typeof mode === "object") return String(mode.custom !== undefined ? mode.custom : "");
  const suffix = client === "" ? "" : " " + client;
  if (mode === "short") return "pi" + suffix;
  const product = "pi/" + getClientVersion(identity);
  const runtime = identityRuntimeDescription();
  const platform = typeof process !== "undefined" && process.platform ? process.platform : "browser";
  const arch = typeof process !== "undefined" && process.arch ? process.arch : "";
  const base = runtime ? product + " (" + platform + "; " + runtime + "; " + arch + ")" : product + " (browser)";
  return base + suffix;
}
export function formatUserAgent(identity) {
  return formatUserAgentWithClient(identity, identity && identity.client !== undefined ? identity.client : "pi-ai");
}
function identityHost(baseUrl) {
  try { return new URL(String(baseUrl || "")).hostname; } catch (_) { return ""; }
}
function isFirstPartyTarget(target) {
  const host = identityHost(target && target.baseUrl);
  return host === "pi.dev" || host.endsWith(".pi.dev");
}
function isOpenRouterTarget(target) {
  return (target && target.provider === "openrouter") || String(target && target.baseUrl || "").includes("openrouter.ai");
}
function isNvidiaTarget(target) {
  return (target && target.provider === "nvidia") || identityHost(target && target.baseUrl) === "integrate.api.nvidia.com";
}
function isOpenCodeTarget(target) {
  const p = target && target.provider;
  return p === "opencode" || p === "opencode-go" || identityHost(target && target.baseUrl) === "opencode.ai";
}
export function getAttributionHeaders(target, identity) {
  const attribution = identity && identity.attribution;
  if (!attribution) return {};
  if (isOpenRouterTarget(target)) {
    const out = { "HTTP-Referer": attribution.url, "X-OpenRouter-Title": attribution.name };
    if (Array.isArray(attribution.categories) && attribution.categories.length > 0) {
      out["X-OpenRouter-Categories"] = attribution.categories.join(",");
    }
    return out;
  }
  if (isNvidiaTarget(target)) {
    const name = String(attribution.name || "");
    return { "X-BILLING-INVOKE-ORIGIN": name.length ? name[0].toUpperCase() + name.slice(1) : name };
  }
  if (isOpenCodeTarget(target)) return { "x-opencode-client": attribution.name };
  return {};
}
export function getOpenCodeSessionHeaders(target, sessionId) {
  if (sessionId && isOpenCodeTarget(target)) return { "x-opencode-session": sessionId };
  return undefined;
}
export function getIdentityHeaders(target, identity) {
  const client = isFirstPartyTarget(target)
    ? (identity && identity.client !== undefined ? identity.client : "pi-ai") : "";
  return Object.assign({ "User-Agent": formatUserAgentWithClient(identity, client) }, getAttributionHeaders(target, identity));
}
export function withClientIdentity(models, identity) {
  if (!models || typeof models !== "object") return models;
  const wrapOptions = (options) => Object.assign({}, options || {}, { identity: mergeClientIdentity(identity, options && options.identity) });
  const wrapped = Object.assign({}, models);
  for (const name of ["stream", "streamSimple", "complete", "completeSimple", "streamDeferred", "fetchDeferred", "cancelDeferred", "generateImages", "classify"]) {
    if (typeof models[name] === "function") {
      wrapped[name] = (model, context, options) => models[name](model, context, wrapOptions(options));
    }
  }
  return wrapped;
}
export default { Type, StringEnum, uuidv7, uuidv4, randomUUID, CACHE_WARMING_MAX_IDLE_AGE_MS, clampThinkingLevel, getSupportedThinkingLevels, createProvider, envApiKeyAuth, isContextOverflow, contentText, calculateCost, collapseSystemMessages, getCurrentSystemPrompt, getCurrentSystemMessage, getSystemMessageText, renderSystemMessageUpdate, ToolCallArgumentsStream, getCurrentTools, getDeclaredTools, hasToolRedefinitions, toToolDeclaration, declarationsEqual, isRetryableAssistantError, registerSessionResourceCleanup, cleanupSessionResources, createAssistantMessageEventStream, registerApiProvider, stream, streamSimple, complete, completeSimple, PI_AI_VERSION, PI_ATTRIBUTION, mergeClientIdentity, getClientVersion, formatUserAgent, getAttributionHeaders, getIdentityHeaders, getOpenCodeSessionHeaders, withClientIdentity, validateToolArguments, validateToolCall };
)PIJS";

const char* kPiAiCompat = R"PIJS(import { stream as aiStream, streamSimple as aiStreamSimple, complete as aiComplete, completeSimple as aiCompleteSimple, getCurrentSystemMessage, getCurrentSystemPrompt, getCurrentTools, getDeclaredTools, contentText } from "@earendil-works/pi-ai";
const anthropicModels = [
  "claude-fable-5-2", "claude-fable-5-1", "claude-mythos-5-2", "claude-mythos-5-1",
  "claude-opus-5-6", "claude-opus-5-5", "claude-opus-5", "claude-opus-4-8", "claude-opus-4-7", "claude-opus-4-6",
  "claude-sonnet-5-6", "claude-sonnet-5-5", "claude-sonnet-5", "claude-sonnet-4-6",
  "claude-haiku-5-5", "claude-haiku-4-5",
].map((id) => ({
  id, name: id.replace(/-/g, " ").replace(/\b\w/g, (c) => c.toUpperCase()),
  reasoning: true, input: ["text", "image"], contextWindow: 200000, maxTokens: 32000,
}));
export function getModels(provider) { return String(provider || "") === "anthropic" ? anthropicModels.map((m) => ({ ...m })) : []; }
export function getModel() { return undefined; }
export function getProviders() { return []; }
export function registerApiProvider() {}
export function stream(model, context, options) { return aiStream(model, context, options); }
export function streamSimple(model, context, options) { return aiStreamSimple(model, context, options); }
export function complete(model, context, options) { return aiComplete(model, context, options); }
export function completeSimple(model, context, options) { return aiCompleteSimple(model, context, options); }
export function normalizeContext(context) { return context || { messages: [] }; }
export function retryAssistantCall(produce) { return produce(); }
export { getCurrentSystemMessage, getCurrentSystemPrompt, getCurrentTools, getDeclaredTools, contentText };
export function setBedrockProviderModule() {}
export function anthropicMessagesApi() {
  return {
    streamSimple() { throw new Error("pi-cpp: anthropicMessagesApi streamSimple is not available in extensions"); },
    stream() { throw new Error("pi-cpp: anthropicMessagesApi stream is not available in extensions"); },
  };
}
export default { getModels, getModel, getProviders, registerApiProvider, stream, streamSimple, complete, completeSimple, normalizeContext, retryAssistantCall, getCurrentSystemMessage, getCurrentSystemPrompt, getCurrentTools, getDeclaredTools, contentText, setBedrockProviderModule, anthropicMessagesApi };
)PIJS";

const char* kPiAiConstrainedSampling = "export function createGrammarToolInputProperties() { return {}; }\n";
const char* kPiAiOpenAIPromptCache = "export function clampOpenAIPromptCacheKey(key) { return key; }\n";
const char* kPiAiOpenAIResponsesShared = R"PIJS(export function convertResponsesMessages(messages) { return Array.isArray(messages) ? messages : []; }
export function convertResponsesTools(tools) { return Array.isArray(tools) ? tools : []; }
export function processResponsesStream(stream) { return stream; }
export default { convertResponsesMessages, convertResponsesTools, processResponsesStream };
)PIJS";
const char* kPiAiSimpleOptions = R"PIJS(export const MIN_ANSWER_TOKENS = 1024;
export const DEFAULT_THINKING_BUDGETS = { minimal: 1024, low: 2048, medium: 8192, high: 16384 };
const CONTEXT_SAFETY_TOKENS = 4096;
const CONTEXT_SAFETY_RATIO = 0.15;
const MIN_OUTPUT_WITH_RATIO_MARGIN = 32768;
const MIN_MAX_TOKENS = 1;
function estimateContextTokens(context) {
  let tokens = 0;
  const messages = context && Array.isArray(context.messages) ? context.messages : [];
  for (const message of messages) {
    const content = message && Array.isArray(message.content) ? message.content : [];
    for (const block of content) {
      if (block && typeof block === "object") {
        if (typeof block.text === "string") tokens += Math.ceil(block.text.length / 4);
        else if (typeof block.thinking === "string") tokens += Math.ceil(block.thinking.length / 4);
        else if (block.type === "image") tokens += 1024;
        else if (block.type === "toolCall") tokens += Math.ceil(JSON.stringify(block.arguments || {}).length / 4) + 8;
      }
    }
    tokens += 4;
  }
  if (context && context.systemPrompt) tokens += Math.ceil(String(context.systemPrompt).length / 4);
  if (context && Array.isArray(context.tools)) {
    for (const tool of context.tools) tokens += Math.ceil(JSON.stringify(tool || {}).length / 4);
  }
  return { tokens };
}
export function clampMaxTokensToContext(model, context, maxTokens) {
  const contextWindow = Number(model && model.contextWindow) || 0;
  if (contextWindow <= 0) return Math.max(MIN_MAX_TOKENS, Number(maxTokens) || 0);
  const input = estimateContextTokens(context).tokens;
  const margin = Math.max(CONTEXT_SAFETY_TOKENS, Math.ceil(input * CONTEXT_SAFETY_RATIO));
  let room = contextWindow - input - margin;
  if (room < MIN_OUTPUT_WITH_RATIO_MARGIN) {
    room = Math.min(MIN_OUTPUT_WITH_RATIO_MARGIN, contextWindow - input - CONTEXT_SAFETY_TOKENS);
  }
  return Math.min(Number(maxTokens) || 0, Math.max(MIN_MAX_TOKENS, room));
}
export function resolveSamplingParams(model, thinkingLevel, requestParams) {
  const level = thinkingLevel || "off";
  const byLevel = model && model.samplingParamsByThinkingLevel && typeof model.samplingParamsByThinkingLevel === "object"
    ? model.samplingParamsByThinkingLevel[level] : undefined;
  if ((model && model.samplingParams) || byLevel || requestParams) {
    return Object.assign({}, model && model.samplingParams, byLevel, requestParams);
  }
  return undefined;
}
export function buildBaseOptions(model, context, options, apiKey) {
  const opts = options || {};
  const samplingParams = resolveSamplingParams(model, opts.reasoning || "off", opts.samplingParams);
  return {
    temperature: opts.temperature,
    samplingParams,
    maxTokens: clampMaxTokensToContext(model, context, opts.maxTokens !== undefined ? opts.maxTokens : (model && model.maxTokens)),
    signal: opts.signal,
    telemetry: opts.telemetry,
    apiKey: apiKey || opts.apiKey,
    fetch: opts.fetch,
    transport: opts.transport,
    cacheRetention: opts.cacheRetention,
    sessionId: opts.sessionId,
    disableContinuation: opts.disableContinuation,
    headers: opts.headers,
    identity: opts.identity,
    onPayload: opts.onPayload,
    onResponse: opts.onResponse,
    onProviderStreamEvent: opts.onProviderStreamEvent,
    timeoutMs: opts.timeoutMs,
    websocketConnectTimeoutMs: opts.websocketConnectTimeoutMs,
    maxRetries: opts.maxRetries,
    maxRetryDelayMs: opts.maxRetryDelayMs,
    metadata: opts.metadata,
    env: opts.env,
  };
}
export function clampReasoning(effort) { return effort === "xhigh" || effort === "max" ? "high" : effort; }
export function thinkingBudgetForLevel(reasoningLevel, customBudgets) {
  const budgets = Object.assign({}, DEFAULT_THINKING_BUDGETS, customBudgets || {});
  const level = clampReasoning(reasoningLevel) || "medium";
  return budgets[level];
}
export function clampThinkingBudgetToAnswerRoom(thinkingBudget, ceiling) {
  return Math.min(thinkingBudget, Math.max(0, ceiling - MIN_ANSWER_TOKENS));
}
export function adjustMaxTokensForThinking(baseMaxTokens, modelMaxTokens, reasoningLevel, customBudgets) {
  let thinkingBudget = thinkingBudgetForLevel(reasoningLevel, customBudgets);
  const maxTokens = baseMaxTokens === undefined ? modelMaxTokens : Math.min(baseMaxTokens + thinkingBudget, modelMaxTokens);
  if (maxTokens <= thinkingBudget) thinkingBudget = clampThinkingBudgetToAnswerRoom(thinkingBudget, maxTokens);
  return { maxTokens, thinkingBudget };
}
export const clampMaxTokens = clampMaxTokensToContext;
)PIJS";
const char* kPiAiProvidersAll = R"PIJS(export const builtinModels = {};
export function getBuiltinModel(provider, id) {
  if (provider && typeof provider === "object") return undefined;
  const list = builtinModels[String(provider || "")];
  return Array.isArray(list) ? list.find((m) => m && m.id === id) : undefined;
}
export function getBuiltinModels(provider) {
  const list = builtinModels[String(provider || "")];
  return Array.isArray(list) ? list.slice() : [];
}
export function getBuiltinProviders() { return Object.keys(builtinModels); }
export default { builtinModels, getBuiltinModel, getBuiltinModels, getBuiltinProviders };
)PIJS";
const char* kPiAgentCore = R"PIJS(
import { validateToolArguments as aiValidateToolArguments, validateToolCall as aiValidateToolCall } from "@earendil-works/pi-ai";
const EMPTY_USAGE = {
  input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0,
  cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 },
};
const DEFAULT_MODEL = {
  id: "unknown", name: "unknown", api: "unknown", provider: "unknown", baseUrl: "",
  reasoning: false, input: [], cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0 },
  contextWindow: 0, maxTokens: 0,
};
const PI_AGENT_ATTRIBUTION = { name: "pi", url: "https://pi.dev", categories: ["cli-agent"] };
export const DEFAULT_AGENT_IDENTITY = { attribution: PI_AGENT_ATTRIBUTION, client: "pi-agent-core" };
function mergeAgentIdentity(base, override) {
  const out = Object.assign({}, base || {});
  if (override && typeof override === "object") {
    for (const key of ["userAgent", "attribution", "version", "client"]) {
      if (override[key] !== undefined) out[key] = override[key];
    }
  }
  return out;
}
let defaultStreamFn;
export function setDefaultStreamFn(streamFn) { defaultStreamFn = streamFn; }
export function getDefaultStreamFn() {
  if (!defaultStreamFn) throw new Error("No default stream function configured. Pass streamFn explicitly or call setDefaultStreamFn().");
  return defaultStreamFn;
}
export function streamSimple() { throw new Error("pi-cpp: streamSimple is not available in extensions"); }

function errorMessageOf(error) { return error && error.message !== undefined ? String(error.message) : String(error); }
function contentTextOf(content, separator = "\n") {
  if (typeof content === "string") return content;
  if (!Array.isArray(content)) return "";
  return content.filter((b) => b && b.type === "text" && typeof b.text === "string").map((b) => b.text).join(separator);
}
function messageText(message) {
  if (!message) return "";
  const parts = [contentTextOf(message.content)];
  for (const value of Object.values(message.sections || {})) {
    if (value !== null && value !== undefined) parts.push(String(value));
  }
  return parts.filter((p) => p.length > 0).join("\n\n");
}
function getCurrentSystemPrompt(messages) {
  if (!Array.isArray(messages)) return "";
  let prompt = "";
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    const parts = [contentTextOf(message.content)];
    for (const value of Object.values(message.sections || {})) {
      if (value !== null && value !== undefined) parts.push(String(value));
    }
    const text = parts.filter((p) => p.length > 0).join("\n\n");
    if (text.length > 0) prompt = prompt.length > 0 ? prompt + "\n\n" + text : text;
  }
  return prompt;
}
function toToolDeclaration(tool) {
  const d = tool && tool.declaration ? tool.declaration : (tool || {});
  return { name: d.name, description: d.description || "", parameters: d.parameters || { type: "object", properties: {} } };
}
function declarationsEqual(a, b) { return JSON.stringify(a) === JSON.stringify(b); }
function getCurrentTools(messages) {
  const declared = new Map();
  if (!Array.isArray(messages)) return [];
  for (const message of messages) {
    if (!message || message.role !== "system") continue;
    for (const tool of message.toolsAdded || []) {
      if (tool && tool.name !== undefined) declared.set(tool.name, tool);
    }
    for (const tool of message.toolsRemoved || []) {
      const name = typeof tool === "string" ? tool : (tool && tool.name);
      if (name !== undefined) declared.delete(name);
    }
  }
  return [...declared.values()];
}
function declareToolChanges(context, pendingMessages) {
  const list = Array.isArray(pendingMessages) ? pendingMessages.slice() : [];
  let systemIndex = -1;
  for (let i = list.length - 1; i >= 0; i--) {
    if (list[i] && list[i].role === "system") { systemIndex = i; break; }
  }
  const pending = systemIndex >= 0 ? list[systemIndex] : undefined;
  const baseline = pending
    ? list.map((m, i) => {
        if (i !== systemIndex) return m;
        const copy = Object.assign({}, m);
        delete copy.toolsAdded;
        delete copy.toolsRemoved;
        return copy;
      })
    : list;
  const existing = getCurrentTools([...(context.messages || []), ...baseline]);
  const target = (context.tools || []).map(toToolDeclaration);
  const existingByName = new Map(existing.map((t) => [t.name, t]));
  const targetByName = new Map(target.map((t) => [t.name, t]));
  const toolsAdded = target.filter((t) => !existingByName.has(t.name) || !declarationsEqual(existingByName.get(t.name), t));
  const toolsRemoved = existing.filter((t) => !targetByName.has(t.name));
  if (toolsAdded.length === 0 && toolsRemoved.length === 0) return list;
  const apply = (message) => {
    const copy = Object.assign({}, message);
    if (toolsAdded.length > 0) copy.toolsAdded = toolsAdded; else delete copy.toolsAdded;
    if (toolsRemoved.length > 0) copy.toolsRemoved = toolsRemoved; else delete copy.toolsRemoved;
    return copy;
  };
  if (pending) return baseline.map((m, i) => (i === systemIndex ? apply(pending) : m));
  const update = apply({ role: "system", content: "", timestamp: Date.now() });
  const insertIndex = list.findIndex((m) => !m || m.role !== "system");
  const index = insertIndex === -1 ? list.length : insertIndex;
  return [...list.slice(0, index), update, ...list.slice(index)];
}
function normalizeToolResult(result) {
  if (!result || typeof result !== "object") return { content: [], details: {} };
  return Object.assign({}, result, {
    content: Array.isArray(result.content) ? result.content : [],
    details: result.details === undefined ? {} : result.details,
  });
}
function createErrorToolResult(message) {
  return { content: [{ type: "text", text: String(message) }], details: {} };
}
function typeMatches(value, expected) {
  if (expected === "integer") return typeof value === "number" && Number.isInteger(value);
  if (expected === "number") return typeof value === "number";
  if (expected === "string") return typeof value === "string";
  if (expected === "boolean") return typeof value === "boolean";
  if (expected === "array") return Array.isArray(value);
  if (expected === "object") return value !== null && typeof value === "object" && !Array.isArray(value);
  if (expected === "null") return value === null;
  return true;
}
function validateToolArguments(tool, args) {
  if (args === null || args === undefined) throw new Error("Tool arguments must be an object");
  if (typeof args !== "object" || Array.isArray(args)) throw new Error("Tool arguments must be an object");
  const schema = tool && tool.parameters;
  if (!schema || typeof schema !== "object") return args;
  if (Array.isArray(schema.required)) {
    for (const key of schema.required) {
      if (!(key in args)) throw new Error("Validation failed: missing required property \"" + key + "\"");
    }
  }
  if (schema.properties && typeof schema.properties === "object") {
    for (const [key, prop] of Object.entries(schema.properties)) {
      if (args[key] === undefined || !prop || typeof prop !== "object") continue;
      if (Array.isArray(prop.type)) {
        if (!prop.type.some((t) => typeMatches(args[key], t))) throw new Error("Validation failed: property \"" + key + "\" has wrong type");
      } else if (prop.type && !typeMatches(args[key], prop.type)) {
        throw new Error("Validation failed: property \"" + key + "\" has wrong type");
      }
    }
  }
  return args;
}
function normalizeAssistantMessage(message, model, stopReason) {
  const m = message && typeof message === "object" ? message : {};
  const out = {
    role: "assistant",
    content: Array.isArray(m.content) ? m.content : [],
    api: m.api !== undefined ? m.api : ((model && model.api) || "unknown"),
    provider: m.provider !== undefined ? m.provider : ((model && model.provider) || "unknown"),
    model: m.model !== undefined ? m.model : ((model && model.id) || "unknown"),
    usage: m.usage || EMPTY_USAGE,
    stopReason: m.stopReason || stopReason || "stop",
    timestamp: m.timestamp !== undefined ? m.timestamp : Date.now(),
  };
  if (m.errorMessage !== undefined) out.errorMessage = m.errorMessage;
  if (m.thinkingLevel !== undefined) out.thinkingLevel = m.thinkingLevel;
  return out;
}
function createAssistantFailureMessage(model, error, aborted) {
  return normalizeAssistantMessage({
    role: "assistant", content: [{ type: "text", text: "" }], usage: EMPTY_USAGE,
    stopReason: aborted ? "aborted" : "error", errorMessage: errorMessageOf(error),
  }, model);
}
function createToolResultMessage(finalized) {
  const result = finalized.result || {};
  const msg = {
    role: "toolResult",
    toolCallId: finalized.toolCall.id,
    toolName: finalized.toolCall.name,
    content: result.content !== undefined && result.content !== null ? result.content : [],
    details: result.details,
    timestamp: Date.now(),
  };
  msg.isError = finalized.isError === true;
  if (finalized.durationMs !== undefined) msg.durationMs = finalized.durationMs;
  if (result.structuredContent !== undefined) msg.structuredContent = result.structuredContent;
  if (result.usage !== undefined) msg.usage = result.usage;
  return msg;
}
async function prepareToolCall(context, assistantMessage, toolCall, config, signal, tools) {
  if (signal && signal.aborted) return { kind: "immediate", result: createErrorToolResult("Operation aborted"), isError: true };
  const list = tools || context.tools || [];
  const tool = list.find((t) => t && t.name === toolCall.name);
  if (!tool) {
    const message = typeof config.missingToolError === "function" ? config.missingToolError(toolCall) : undefined;
    return { kind: "immediate", result: createErrorToolResult(message !== undefined && message !== null ? message : ("Tool " + toolCall.name + " not found")), isError: true };
  }
  try {
    let preparedToolCall = toolCall;
    if (typeof tool.prepareArguments === "function") {
      const preparedArgs = tool.prepareArguments(toolCall.arguments);
      if (preparedArgs !== toolCall.arguments) preparedToolCall = Object.assign({}, toolCall, { arguments: preparedArgs });
    }
    const args = aiValidateToolArguments(tool, preparedToolCall);
    if (typeof config.beforeToolCall === "function") {
      const before = await config.beforeToolCall({ assistantMessage, toolCall, args, context }, signal);
      if (signal && signal.aborted) return { kind: "immediate", result: createErrorToolResult("Operation aborted"), isError: true };
      if (before && before.block) {
        const result = createErrorToolResult(before.reason || "Tool execution was blocked");
        if (before.terminate === true) result.terminate = true;
        return { kind: "immediate", result, isError: true };
      }
    }
    return { kind: "prepared", toolCall, tool, args };
  } catch (error) {
    return { kind: "immediate", result: createErrorToolResult(errorMessageOf(error)), isError: true };
  }
}
async function executePreparedToolCall(prepared, signal, onUpdate) {
  const now = () => (typeof performance !== "undefined" && typeof performance.now === "function" ? performance.now() : Date.now());
  const startedAt = now();
  const updateEvents = [];
  let accepting = true;
  try {
    const result = await prepared.tool.execute(
      prepared.toolCall.id,
      prepared.args,
      signal,
      (partialResult) => {
        if (!accepting) return;
        updateEvents.push(Promise.resolve((typeof onUpdate === "function" ? onUpdate : () => {})(partialResult)));
      },
    );
    const durationMs = Math.round(now() - startedAt);
    accepting = false;
    await Promise.all(updateEvents);
    return { result, isError: result && result.isError === true, durationMs };
  } catch (error) {
    const durationMs = Math.round(now() - startedAt);
    accepting = false;
    await Promise.all(updateEvents);
    return { result: createErrorToolResult(errorMessageOf(error)), isError: true, durationMs };
  } finally {
    accepting = false;
  }
}
async function finalizeExecutedToolCall(context, assistantMessage, prepared, executed, config, signal) {
  let result = executed.result;
  let isError = executed.isError;
  if (typeof config.afterToolCall === "function") {
    try {
      const after = await config.afterToolCall({
        assistantMessage, toolCall: prepared.toolCall, args: prepared.args, result, isError, context,
      }, signal);
      if (after && typeof after === "object") {
        const pick = (value, fallback) => (value !== undefined && value !== null ? value : fallback);
        const contentValue = pick(after.content, result.content);
        const structuredContent = pick(after.structuredContent, after.content ? undefined : result.structuredContent);
        result = Object.assign({}, result, {
          content: contentValue,
          details: pick(after.details, result.details),
          usage: pick(after.usage, result.usage),
          terminate: pick(after.terminate, result.terminate),
        });
        if (structuredContent === undefined) delete result.structuredContent;
        else result.structuredContent = structuredContent;
        isError = pick(after.isError, isError);
      }
    } catch (error) {
      result = createErrorToolResult(errorMessageOf(error));
      isError = true;
    }
  }
  return { toolCall: prepared.toolCall, result, isError, durationMs: executed.durationMs };
}
function emitToolExecutionEnd(finalized, emit) {
  const event = {
    type: "tool_execution_end", toolCallId: finalized.toolCall.id, toolName: finalized.toolCall.name,
    result: finalized.result, isError: finalized.isError,
  };
  if (finalized.durationMs !== undefined) event.durationMs = finalized.durationMs;
  return emit(event);
}
function emitToolResultMessage(message, emit) {
  return (async () => {
    await emit({ type: "message_start", message: Object.assign({}, message) });
    await emit({ type: "message_end", message });
  })();
}
async function executeToolCallsSequential(context, assistantMessage, toolCalls, config, signal, emit) {
  const finalizedCalls = [];
  const messages = [];
  for (const toolCall of toolCalls) {
    await emit({ type: "tool_execution_start", toolCallId: toolCall.id, toolName: toolCall.name, args: toolCall.arguments });
    const preparation = await prepareToolCall(context, assistantMessage, toolCall, config, signal);
    let finalized;
    if (preparation.kind === "immediate") {
      finalized = { toolCall, result: preparation.result, isError: preparation.isError };
    } else {
      const executed = await executePreparedToolCall(preparation, signal, (partialResult) => emit({
        type: "tool_execution_update", toolCallId: toolCall.id, toolName: toolCall.name,
        args: toolCall.arguments, partialResult,
      }));
      finalized = await finalizeExecutedToolCall(context, assistantMessage, preparation, executed, config, signal);
    }
    await emitToolExecutionEnd(finalized, emit);
    const toolResultMessage = createToolResultMessage(finalized);
    await emitToolResultMessage(toolResultMessage, emit);
    finalizedCalls.push(finalized);
    messages.push(toolResultMessage);
  }
  return {
    messages,
    terminate: finalizedCalls.length > 0 && finalizedCalls.every((f) => f.result && f.result.terminate === true),
  };
}
async function executeToolCallsParallel(context, assistantMessage, toolCalls, config, signal, emit) {
  const entries = [];
  for (const toolCall of toolCalls) {
    await emit({ type: "tool_execution_start", toolCallId: toolCall.id, toolName: toolCall.name, args: toolCall.arguments });
    const preparation = await prepareToolCall(context, assistantMessage, toolCall, config, signal);
    if (preparation.kind === "immediate") {
      const finalized = { toolCall, result: preparation.result, isError: preparation.isError };
      await emitToolExecutionEnd(finalized, emit);
      entries.push(finalized);
    } else {
      entries.push(async () => {
        if (signal && signal.aborted) {
          const aborted = { toolCall, result: createErrorToolResult("Operation aborted"), isError: true };
          await emitToolExecutionEnd(aborted, emit);
          return aborted;
        }
        const executed = await executePreparedToolCall(preparation, signal, (partialResult) => emit({
          type: "tool_execution_update", toolCallId: toolCall.id, toolName: toolCall.name,
          args: toolCall.arguments, partialResult,
        }));
        const finalized = await finalizeExecutedToolCall(context, assistantMessage, preparation, executed, config, signal);
        await emitToolExecutionEnd(finalized, emit);
        return finalized;
      });
    }
  }
  const finalizedCalls = await Promise.all(entries.map((entry) => (typeof entry === "function" ? entry() : Promise.resolve(entry))));
  const messages = [];
  for (const finalized of finalizedCalls) {
    const toolResultMessage = createToolResultMessage(finalized);
    await emitToolResultMessage(toolResultMessage, emit);
    messages.push(toolResultMessage);
  }
  return {
    messages,
    terminate: finalizedCalls.length > 0 && finalizedCalls.every((f) => f.result && f.result.terminate === true),
  };
}
async function executeToolCalls(context, assistantMessage, config, signal, emit) {
  const toolCalls = (assistantMessage.content || []).filter((c) => c && c.type === "toolCall");
  const hasSequentialTool = toolCalls.some((tc) => {
    const tool = (context.tools || []).find((t) => t && t.name === tc.name);
    return tool && tool.executionMode === "sequential";
  });
  const mode = config.toolExecution || "parallel";
  if (mode === "sequential" || hasSequentialTool) {
    return executeToolCallsSequential(context, assistantMessage, toolCalls, config, signal, emit);
  }
  return executeToolCallsParallel(context, assistantMessage, toolCalls, config, signal, emit);
}
async function failToolCallsFromTruncatedMessage(toolCalls, emit) {
  const messages = [];
  for (const toolCall of toolCalls) {
    await emit({ type: "tool_execution_start", toolCallId: toolCall.id, toolName: toolCall.name, args: toolCall.arguments });
    const finalized = {
      toolCall, isError: true,
      result: createErrorToolResult("Tool call \"" + toolCall.name + "\" was not executed: the response hit the output token limit, so its arguments may be truncated. Re-issue the tool call with complete arguments."),
    };
    await emitToolExecutionEnd(finalized, emit);
    const message = createToolResultMessage(finalized);
    await emitToolResultMessage(message, emit);
    messages.push(message);
  }
  return { messages, terminate: false };
}
async function streamAssistantResponse(context, config, signal, emit, streamFunction) {
  let messages = context.messages || [];
  if (typeof config.transformContext === "function") messages = await config.transformContext(messages, signal);
  const llmMessages = typeof config.convertToLlm === "function" ? await config.convertToLlm(messages) : messages;
  const llmContext = { messages: llmMessages, tools: (context.tools || []).map(toToolDeclaration) };
  const resolvedApiKey = (typeof config.getApiKey === "function" ? await config.getApiKey(config.model.provider) : undefined) || config.apiKey;
  const options = Object.assign({}, config, {
    apiKey: resolvedApiKey,
    identity: mergeAgentIdentity(DEFAULT_AGENT_IDENTITY, config.identity),
    signal,
  });
  const response = await streamFunction(config.model, llmContext, options);
  if (!response) throw new Error("streamFn returned no response");
  const finalizeMessage = async (candidate, stopReason) => {
    let message = candidate;
    if (!message && response && typeof response.result === "function") {
      try { message = await response.result(); } catch (_) { message = undefined; }
    }
    if (!message && response && response.role === "assistant") message = response;
    const normalized = normalizeAssistantMessage(message || {}, config.model, stopReason);
    normalized.thinkingLevel = config.reasoning || "off";
    return normalized;
  };
  const publishFinal = async (finalMessage, addedPartial, emitStart) => {
    if (addedPartial && context.messages.length > 0) context.messages[context.messages.length - 1] = finalMessage;
    else context.messages.push(finalMessage);
    if (!addedPartial || emitStart) await emit({ type: "message_start", message: Object.assign({}, finalMessage) });
    await emit({ type: "message_end", message: finalMessage });
    return finalMessage;
  };
  if (typeof response[Symbol.asyncIterator] !== "function") {
    if (response.role === "assistant") {
      const finalMessage = normalizeAssistantMessage(response, config.model);
      context.messages.push(finalMessage);
      await emit({ type: "message_start", message: Object.assign({}, finalMessage) });
      await emit({ type: "message_end", message: finalMessage });
      return finalMessage;
    }
    throw new Error("streamFn response is not an async iterable");
  }
  let partial = null;
  let addedPartial = false;
  try {
    for await (const event of response) {
      if (!event || typeof event !== "object") continue;
      if (event.type === "start") {
        partial = normalizeAssistantMessage(event.partial || event.message || {}, config.model, "pending");
        context.messages.push(partial);
        addedPartial = true;
        await emit({ type: "message_start", message: Object.assign({}, partial) });
      } else if (event.type === "text_start" || event.type === "text_delta" || event.type === "text_end" ||
                 event.type === "thinking_start" || event.type === "thinking_delta" || event.type === "thinking_end" ||
                 event.type === "toolcall_start" || event.type === "toolcall_delta" || event.type === "toolcall_end") {
        if (!partial) {
          partial = normalizeAssistantMessage(event.partial || event.message || {}, config.model, "pending");
          context.messages.push(partial);
          addedPartial = true;
          await emit({ type: "message_start", message: Object.assign({}, partial) });
        }
        if (event.partial || event.message) partial = normalizeAssistantMessage(event.partial || event.message, config.model, partial.stopReason);
        else partial = Object.assign({}, partial);
        context.messages[context.messages.length - 1] = partial;
        await emit({ type: "message_update", message: Object.assign({}, partial), assistantMessageEvent: event });
      } else if (event.type === "done" || event.type === "error") {
        const candidate = event.type === "error" ? (event.error || event.message || event.partial) : (event.message || event.partial);
        const reason = event.type === "error" ? (event.reason || "error") : (event.reason || (candidate && candidate.stopReason) || "stop");
        const finalMessage = await finalizeMessage(candidate, reason);
        return publishFinal(finalMessage, addedPartial, false);
      }
    }
  } catch (error) {
    const finalMessage = createAssistantFailureMessage(config.model, error, !!(signal && signal.aborted));
    return publishFinal(finalMessage, addedPartial, false);
  }
  const finalMessage = await finalizeMessage(partial, "stop");
  return publishFinal(finalMessage, addedPartial, false);
}
async function runLoop(initialContext, newMessages, initialConfig, signal, emit, streamFunction) {
  let currentContext = Object.assign({}, initialContext, { messages: (initialContext.messages || []).slice() });
  let config = initialConfig;
  let lastCompletedTurn;
  let explicitContinuation = false;
  let pendingMessages = typeof config.getSteeringMessages === "function" ? ((await config.getSteeringMessages()) || []) : [];
  while (true) {
    let hasMoreToolCalls = true;
    while (hasMoreToolCalls || pendingMessages.length > 0) {
      let preparedMessages = [];
      if (lastCompletedTurn) {
        if (typeof config.prepareNextTurn === "function") {
          const next = await config.prepareNextTurn(lastCompletedTurn, signal);
          if (next) {
            currentContext = next.context || currentContext;
            preparedMessages = next.messages || [];
            config = Object.assign({}, config, { model: next.model || config.model });
            if (next.thinkingLevel !== undefined) {
              config = Object.assign({}, config, { reasoning: next.thinkingLevel === "off" ? undefined : next.thinkingLevel });
            }
          }
        }
        if (pendingMessages.length === 0 && typeof config.getSteeringMessages === "function") {
          pendingMessages = (await config.getSteeringMessages()) || [];
        }
        await emit({ type: "turn_start" });
      }
      const incoming = declareToolChanges(currentContext, [...preparedMessages, ...pendingMessages]);
      for (const message of incoming) {
        await emit({ type: "message_start", message });
        await emit({ type: "message_end", message });
        currentContext.messages.push(message);
        newMessages.push(message);
      }
      pendingMessages = [];
      if (typeof config.prepareRequest === "function") {
        const requestUpdate = await config.prepareRequest({
          context: currentContext, model: config.model, thinkingLevel: config.reasoning || "off",
        }, signal);
        if (requestUpdate) {
          currentContext = requestUpdate.context || currentContext;
          config = Object.assign({}, config, { model: requestUpdate.model || config.model });
          if (requestUpdate.thinkingLevel !== undefined) {
            config = Object.assign({}, config, { reasoning: requestUpdate.thinkingLevel === "off" ? undefined : requestUpdate.thinkingLevel });
          }
        }
      }
      const message = await streamAssistantResponse(currentContext, config, signal, emit, streamFunction || getDefaultStreamFn());
      newMessages.push(message);
      if (message.stopReason === "error" || message.stopReason === "aborted") {
        lastCompletedTurn = { message, toolResults: [], context: currentContext, newMessages };
        if (typeof config.finishTurn === "function") await config.finishTurn(lastCompletedTurn, signal);
        await emit({ type: "turn_end", message, toolResults: [] });
        await emit({ type: "agent_end", messages: newMessages });
        return;
      }
      const toolCalls = (message.content || []).filter((c) => c && c.type === "toolCall");
      const toolResults = [];
      hasMoreToolCalls = false;
      if (toolCalls.length > 0) {
        const executed = message.stopReason === "length"
          ? await failToolCallsFromTruncatedMessage(toolCalls, emit)
          : await executeToolCalls(currentContext, message, config, signal, emit);
        for (const result of executed.messages) {
          currentContext.messages.push(result);
          newMessages.push(result);
          toolResults.push(result);
        }
        hasMoreToolCalls = !executed.terminate;
      }
      lastCompletedTurn = { message, toolResults, context: currentContext, newMessages };
      const decision = typeof config.finishTurn === "function" ? await config.finishTurn(lastCompletedTurn, signal) : undefined;
      await emit({ type: "turn_end", message, toolResults });
      if (decision && decision.action === "end") {
        await emit({ type: "agent_end", messages: newMessages });
        return;
      }
      explicitContinuation = !!(decision && decision.action === "continue");
      pendingMessages = typeof config.getSteeringMessages === "function" ? ((await config.getSteeringMessages()) || []) : [];
      if (hasMoreToolCalls || pendingMessages.length > 0) explicitContinuation = false;
    }
    const followUpMessages = typeof config.getFollowUpMessages === "function" ? ((await config.getFollowUpMessages()) || []) : [];
    if (followUpMessages.length > 0) {
      explicitContinuation = false;
      pendingMessages = followUpMessages;
      continue;
    }
    if (explicitContinuation) { explicitContinuation = false; continue; }
    break;
  }
  await emit({ type: "agent_end", messages: newMessages });
}
export async function runAgentLoop(prompts, context, config, emit, signal, streamFn) {
  const initialMessages = declareToolChanges(context, prompts || []);
  const newMessages = [...initialMessages];
  const currentContext = Object.assign({}, context, { messages: [...(context.messages || []), ...initialMessages] });
  await emit({ type: "agent_start" });
  await emit({ type: "turn_start" });
  for (const message of initialMessages) {
    await emit({ type: "message_start", message });
    await emit({ type: "message_end", message });
  }
  await runLoop(currentContext, newMessages, config, signal, emit, streamFn || getDefaultStreamFn());
  return newMessages;
}
export async function runAgentLoopContinue(context, config, emit, signal, streamFn) {
  if (!context.messages || context.messages.length === 0) throw new Error("Cannot continue: no messages in context");
  if (context.messages[context.messages.length - 1].role === "assistant") throw new Error("Cannot continue from message role: assistant");
  const newMessages = [];
  const currentContext = Object.assign({}, context, { messages: (context.messages || []).slice() });
  await emit({ type: "agent_start" });
  await emit({ type: "turn_start" });
  await runLoop(currentContext, newMessages, config, signal, emit, streamFn || getDefaultStreamFn());
  return newMessages;
}
function createEventStream() {
  const queue = [];
  const waiters = [];
  let ended = false;
  let finalValue;
  let resolveResult;
  let settled = false;
  const resultPromise = new Promise((resolve) => { resolveResult = resolve; });
  const settle = (value) => { if (settled) return; settled = true; finalValue = value; resolveResult(value); };
  const deliver = (value) => { if (waiters.length) waiters.shift().resolve({ value, done: false }); else queue.push(value); };
  const close = () => { ended = true; while (waiters.length) waiters.shift().resolve({ value: undefined, done: true }); };
  return {
    push(event) { if (!ended) deliver(event); },
    end(value) { if (ended) return; settle(value); close(); },
    fail(error) { if (!settled) { settled = true; resolveResult(Promise.reject(error)); } close(); },
    result() { return resultPromise; },
    [Symbol.asyncIterator]() {
      return {
        next() {
          if (queue.length) return Promise.resolve({ value: queue.shift(), done: false });
          if (ended) return Promise.resolve({ value: undefined, done: true });
          return new Promise((resolve) => waiters.push({ resolve }));
        },
        return() { close(); return Promise.resolve({ value: undefined, done: true }); },
      };
    },
  };
}
export function agentLoop(prompts, context, config, signal, streamFn) {
  const stream = createEventStream();
  runAgentLoop(prompts, context, config, (event) => { stream.push(event); }, signal, streamFn)
    .then((messages) => stream.end(messages))
    .catch((error) => stream.fail(error));
  return stream;
}
export function agentLoopContinue(context, config, signal, streamFn) {
  if (!context.messages || context.messages.length === 0) throw new Error("Cannot continue: no messages in context");
  if (context.messages[context.messages.length - 1].role === "assistant") throw new Error("Cannot continue from message role: assistant");
  const stream = createEventStream();
  runAgentLoopContinue(context, config, (event) => { stream.push(event); }, signal, streamFn)
    .then((messages) => stream.end(messages))
    .catch((error) => stream.fail(error));
  return stream;
}
export async function runToolCall(toolCall, options) {
  const opts = options || {};
  const context = opts.context || { messages: [], tools: opts.tools || [] };
  const assistantMessage = opts.assistantMessage || { role: "assistant", content: [] };
  const preparation = await prepareToolCall(context, assistantMessage, toolCall, opts, opts.signal, opts.tools);
  if (preparation.kind === "immediate") return { toolCall, result: preparation.result, isError: preparation.isError };
  const executed = await executePreparedToolCall(preparation, opts.signal, opts.onUpdate || (() => {}));
  return finalizeExecutedToolCall(context, assistantMessage, preparation, executed, opts, opts.signal);
}
export function streamProxy(model, context, options) {
  const stream = createAssistantMessageEventStreamLazy();
  (async () => {
    const emptyUsage = { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0,
      cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } };
    const partial = {
      role: "assistant", stopReason: "pending", content: [],
      api: model && model.api, provider: model && model.provider, model: model && model.id,
      usage: emptyUsage, timestamp: Date.now(),
    };
    let reader;
    const abortHandler = () => {
      if (reader && typeof reader.cancel === "function") {
        try { const p = reader.cancel("Request aborted by user"); if (p && p.catch) p.catch(() => {}); } catch (_) {}
      }
    };
    if (options && options.signal) options.signal.addEventListener("abort", abortHandler);
    const requestOptions = {};
    const optionKeys = ["temperature", "samplingParams", "maxTokens", "reasoning", "cacheRetention",
      "sessionId", "disableContinuation", "headers", "metadata", "transport", "thinkingBudgets", "maxRetryDelayMs"];
    if (options) {
      for (const key of optionKeys) {
        if (options[key] !== undefined) requestOptions[key] = options[key];
      }
    }
    let buffer = "";
    let sawTerminalEvent = false;
    const toolArguments = new Map();
    const processLine = (line) => {
      if (!line.startsWith("data: ")) return;
      const data = line.slice(6).trim();
      if (!data) return;
      const proxyEvent = JSON.parse(data);
      const event = processProxyEvent(proxyEvent, partial, toolArguments);
      if (event) {
        if (event.type === "done" || event.type === "error") sawTerminalEvent = true;
        stream.push(event);
      }
    };
    try {
      const response = await fetch(String((options && options.proxyUrl) || "").replace(/\/$/, "") + "/api/stream", {
        method: "POST",
        headers: { Authorization: "Bearer " + String((options && options.authToken) || ""), "Content-Type": "application/json" },
        body: JSON.stringify({ model, context, options: requestOptions }),
        signal: options ? options.signal : undefined,
      });
      if (!response.ok) {
        let errorMessage = "Proxy error: " + response.status + " " + response.statusText;
        try {
          const errorData = await response.json();
          if (errorData && errorData.error) errorMessage = "Proxy error: " + errorData.error;
        } catch (_) {}
        throw new Error(errorMessage);
      }
      const decoder = new TextDecoder();
      if (response.body && typeof response.body.getReader === "function") {
        reader = response.body.getReader();
        while (true) {
          const step = await reader.read();
          if (step.done) break;
          if (options && options.signal && options.signal.aborted) throw new Error("Request aborted by user");
          const text = decoder.decode(step.value, { stream: true });
          const lines = text.split("\n");
          lines[0] = buffer + lines[0];
          buffer = lines.pop() || "";
          for (const line of lines) processLine(line);
        }
        if (options && options.signal && options.signal.aborted) throw new Error("Request aborted by user");
        buffer += decoder.decode();
        if (buffer) processLine(buffer);
      } else {
        const text = await response.text();
        const lines = text.split("\n");
        lines[0] = buffer + lines[0];
        buffer = lines.pop() || "";
        for (const line of lines) processLine(line);
        if (buffer) processLine(buffer);
      }
      if (!sawTerminalEvent) {
        partial.stopReason = "error";
        partial.errorMessage = "Connection closed by proxy server before the response completed";
        stream.push({ type: "error", reason: "error", error: partial });
      }
      stream.end();
    } catch (error) {
      const errorMessage = error && error.message ? error.message : String(error);
      const reason = options && options.signal && options.signal.aborted ? "aborted" : "error";
      partial.stopReason = reason;
      partial.errorMessage = errorMessage;
      stream.push({ type: "error", reason, error: partial });
      stream.end();
    } finally {
      if (options && options.signal) options.signal.removeEventListener("abort", abortHandler);
    }
  })();
  return stream;
}
function processProxyEvent(proxyEvent, partial, toolArguments) {
  switch (proxyEvent.type) {
    case "start":
      return { type: "start", partial };
    case "text_start":
      partial.content[proxyEvent.contentIndex] = { type: "text", text: "" };
      return { type: "text_start", contentIndex: proxyEvent.contentIndex, partial };
    case "text_delta": {
      const content = partial.content[proxyEvent.contentIndex];
      if (content && content.type === "text") {
        content.text += proxyEvent.delta;
        return { type: "text_delta", contentIndex: proxyEvent.contentIndex, delta: proxyEvent.delta, partial };
      }
      throw new Error("Received text_delta for non-text content");
    }
    case "text_end": {
      const content = partial.content[proxyEvent.contentIndex];
      if (content && content.type === "text") {
        content.textSignature = proxyEvent.contentSignature;
        return { type: "text_end", contentIndex: proxyEvent.contentIndex, content: content.text, partial };
      }
      throw new Error("Received text_end for non-text content");
    }
    case "thinking_start":
      partial.content[proxyEvent.contentIndex] = { type: "thinking", thinking: "" };
      return { type: "thinking_start", contentIndex: proxyEvent.contentIndex, partial };
    case "thinking_delta": {
      const content = partial.content[proxyEvent.contentIndex];
      if (content && content.type === "thinking") {
        content.thinking += proxyEvent.delta;
        return { type: "thinking_delta", contentIndex: proxyEvent.contentIndex, delta: proxyEvent.delta, partial };
      }
      throw new Error("Received thinking_delta for non-thinking content");
    }
    case "thinking_end": {
      const content = partial.content[proxyEvent.contentIndex];
      if (content && content.type === "thinking") {
        content.thinkingSignature = proxyEvent.contentSignature;
        return { type: "thinking_end", contentIndex: proxyEvent.contentIndex, content: content.thinking, partial };
      }
      throw new Error("Received thinking_end for non-thinking content");
    }
    case "toolcall_start": {
      partial.content[proxyEvent.contentIndex] = {
        type: "toolCall", id: proxyEvent.id, name: proxyEvent.toolName, arguments: {},
      };
      toolArguments.set(proxyEvent.contentIndex, new ProxyToolArgumentsStream());
      return { type: "toolcall_start", contentIndex: proxyEvent.contentIndex, partial };
    }
    case "toolcall_delta": {
      const content = partial.content[proxyEvent.contentIndex];
      const args = toolArguments.get(proxyEvent.contentIndex);
      if (content && content.type === "toolCall" && args !== undefined) {
        partial.content[proxyEvent.contentIndex] = Object.assign({}, content, { arguments: args.append(proxyEvent.delta) });
        return { type: "toolcall_delta", contentIndex: proxyEvent.contentIndex, delta: proxyEvent.delta, partial };
      }
      throw new Error("Received toolcall_delta for non-toolCall content");
    }
    case "toolcall_end": {
      const content = partial.content[proxyEvent.contentIndex];
      if (content && content.type === "toolCall") {
        Object.assign(content, proxyEvent.toolCall);
        toolArguments.delete(proxyEvent.contentIndex);
        return { type: "toolcall_end", contentIndex: proxyEvent.contentIndex, toolCall: content, partial };
      }
      return undefined;
    }
    case "done":
      partial.stopReason = proxyEvent.reason;
      partial.usage = proxyEvent.usage;
      if (proxyEvent.providerThinkingLevel !== undefined) partial.providerThinkingLevel = proxyEvent.providerThinkingLevel;
      return { type: "done", reason: proxyEvent.reason, message: partial };
    case "error":
      partial.stopReason = proxyEvent.reason;
      partial.errorMessage = proxyEvent.errorMessage;
      partial.usage = proxyEvent.usage;
      if (proxyEvent.providerThinkingLevel !== undefined) partial.providerThinkingLevel = proxyEvent.providerThinkingLevel;
      return { type: "error", reason: proxyEvent.reason, error: partial };
    default:
      console.warn("Unhandled proxy event type: " + (proxyEvent && proxyEvent.type));
      return undefined;
  }
}
class ProxyToolArgumentsStream {
  constructor() { this.raw = ""; this.value = {}; }
  append(delta) {
    this.raw += String(delta || "");
    try { this.value = JSON.parse(this.raw); } catch (_) {}
    return this.value;
  }
}
function createAssistantMessageEventStreamLazy() {
  const queue = [], waiters = [];
  let ended = false, finalMessage, resolveResult, settled = false;
  const resultPromise = new Promise((resolve) => { resolveResult = resolve; });
  const settle = (m) => { if (settled) return; settled = true; finalMessage = m; resolveResult(m); };
  const deliver = (v) => { if (waiters.length) waiters.shift()({ value: v, done: false }); else queue.push(v); };
  const close = () => { ended = true; while (waiters.length) waiters.shift()({ value: undefined, done: true }); };
  return {
    push(event) { if (ended) return; deliver(event); if (event && (event.type === "done" || event.type === "error")) settle(event.message || event.error); },
    end(message) { if (ended) return; settle(message !== undefined ? message : finalMessage); close(); },
    result() { return resultPromise; },
    [Symbol.asyncIterator]() {
      return {
        next() { if (queue.length) return Promise.resolve({ value: queue.shift(), done: false }); if (ended) return Promise.resolve({ value: undefined, done: true }); return new Promise((resolve) => waiters.push(resolve)); },
        return() { close(); return Promise.resolve({ value: undefined, done: true }); },
      };
    },
  };
}
class PendingMessageQueue {
  constructor(mode) { this.mode = mode || "one-at-a-time"; this.messages = []; }
  enqueue(message) { this.messages.push(message); }
  hasItems() { return this.messages.length > 0; }
  peek() {
    if (this.mode === "all") return this.messages.slice();
    return this.messages.length > 0 ? [this.messages[0]] : [];
  }
  drain() {
    const drained = this.peek();
    this.messages = this.messages.slice(drained.length);
    return drained;
  }
  clear() { this.messages = []; }
}
function createMutableAgentState(initialState) {
  const initial = initialState || {};
  let tools = Array.isArray(initial.tools) ? initial.tools.slice() : [];
  let messages = Array.isArray(initial.messages) ? initial.messages.slice() : [];
  if ((messages.length === 0 || messages[0].role !== "system") && (initial.systemPrompt !== undefined || tools.length > 0)) {
    const systemMessage = { role: "system", content: initial.systemPrompt || "", timestamp: Date.now() };
    if (tools.length > 0) systemMessage.toolsAdded = tools.map(toToolDeclaration);
    messages.unshift(systemMessage);
  }
  return {
    get systemPrompt() { return getCurrentSystemPrompt(messages); },
    model: initial.model || DEFAULT_MODEL,
    thinkingLevel: initial.thinkingLevel || "off",
    get tools() { return tools; },
    set tools(next) { tools = Array.isArray(next) ? next.slice() : []; },
    get messages() { return messages; },
    set messages(next) { messages = Array.isArray(next) ? next.slice() : []; },
    isStreaming: false,
    streamingMessage: undefined,
    pendingToolCalls: new Set(),
    errorMessage: undefined,
  };
}
function normalizePromptInput(input, images) {
  if (Array.isArray(input)) return input;
  if (typeof input !== "string") return [input];
  const content = [{ type: "text", text: input }];
  if (Array.isArray(images) && images.length > 0) content.push(...images);
  return [{ role: "user", content, timestamp: Date.now() }];
}
export class Agent {
  constructor(options) {
    const runtimeOptions = options || {};
    this._state = createMutableAgentState(runtimeOptions.initialState);
    this.listeners = new Set();
    this.convertToLlm = runtimeOptions.convertToLlm || ((messages) => messages.filter((m) => m && (m.role === "system" || m.role === "user" || m.role === "assistant" || m.role === "toolResult")));
    this.transformContext = runtimeOptions.transformContext;
    this.streamFunction = runtimeOptions.streamFn || getDefaultStreamFn();
    this.getApiKey = runtimeOptions.getApiKey;
    this.onPayload = runtimeOptions.onPayload;
    this.onResponse = runtimeOptions.onResponse;
    this.onProviderStreamEvent = runtimeOptions.onProviderStreamEvent;
    this.beforeToolCall = runtimeOptions.beforeToolCall;
    this.afterToolCall = runtimeOptions.afterToolCall;
    this.missingToolError = runtimeOptions.missingToolError;
    this.finishTurn = runtimeOptions.finishTurn;
    this.prepareRequest = runtimeOptions.prepareRequest;
    this.prepareNextTurn = runtimeOptions.prepareNextTurn;
    this.prepareNextTurnWithContext = runtimeOptions.prepareNextTurnWithContext;
    this.steeringQueue = new PendingMessageQueue(runtimeOptions.steeringMode || "one-at-a-time");
    this.followUpQueue = new PendingMessageQueue(runtimeOptions.followUpMode || "one-at-a-time");
    this.sessionId = runtimeOptions.sessionId;
    this.thinkingBudgets = runtimeOptions.thinkingBudgets;
    this.transport = runtimeOptions.transport || "auto";
    this.maxRetryDelayMs = runtimeOptions.maxRetryDelayMs;
    this.toolExecution = runtimeOptions.toolExecution || "parallel";
    this.identity = runtimeOptions.identity;
    this.activeRun = undefined;
  }
  subscribe(listener) { this.listeners.add(listener); return () => this.listeners.delete(listener); }
  get state() { return this._state; }
  set steeringMode(mode) { this.steeringQueue.mode = mode; }
  get steeringMode() { return this.steeringQueue.mode; }
  set followUpMode(mode) { this.followUpQueue.mode = mode; }
  get followUpMode() { return this.followUpQueue.mode; }
  steer(message) { this.steeringQueue.enqueue(message); }
  followUp(message) { this.followUpQueue.enqueue(message); }
  clearSteeringQueue() { this.steeringQueue.clear(); }
  clearFollowUpQueue() { this.followUpQueue.clear(); }
  clearAllQueues() { this.clearSteeringQueue(); this.clearFollowUpQueue(); }
  hasQueuedMessages() { return this.steeringQueue.hasItems() || this.followUpQueue.hasItems(); }
  peekQueuedMessages() {
    const steering = this.steeringQueue.peek();
    return steering.length > 0 ? steering : this.followUpQueue.peek();
  }
  get signal() { return this.activeRun ? this.activeRun.abortController.signal : undefined; }
  abort() { if (this.activeRun) this.activeRun.abortController.abort(); }
  waitForIdle() { return this.activeRun ? this.activeRun.promise : Promise.resolve(); }
  reset() {
    if (this.activeRun) throw new Error("Agent is already processing. Wait for completion before resetting.");
    const sys = getCurrentSystemPrompt(this._state.messages);
    const firstSystem = this._state.messages.find((m) => m && m.role === "system");
    this._state.messages = firstSystem ? [Object.assign({}, firstSystem, { content: sys || firstSystem.content })] : [];
    this._state.isStreaming = false;
    this._state.streamingMessage = undefined;
    this._state.pendingToolCalls = new Set();
    this._state.errorMessage = undefined;
    this.clearAllQueues();
  }
  async prompt(input, images) {
    if (this.activeRun) throw new Error("Agent is already processing a prompt. Use steer() or followUp() to queue messages, or wait for completion.");
    const messages = normalizePromptInput(input, images);
    await this.runPromptMessages(messages);
  }
  async continue() {
    if (this.activeRun) throw new Error("Agent is already processing. Wait for completion before continuing.");
    const messages = this._state.messages;
    const last = messages[messages.length - 1];
    if (!last || messages.every((m) => m.role === "system")) throw new Error("No messages to continue from");
    if (last.role === "assistant") {
      const queuedSteering = this.steeringQueue.drain();
      if (queuedSteering.length > 0) { await this.runPromptMessages(queuedSteering, { skipInitialSteeringPoll: true }); return; }
      const queuedFollowUps = this.followUpQueue.drain();
      if (queuedFollowUps.length > 0) { await this.runPromptMessages(queuedFollowUps); return; }
      throw new Error("Cannot continue from message role: assistant");
    }
    await this.runWithLifecycle(async (signal) => {
      await runAgentLoopContinue(this.createContextSnapshot(), this.createLoopConfig(), (event) => this.processEvents(event), signal, this.streamFunction);
    });
  }
  async runPromptMessages(messages, options) {
    const opts = options || {};
    await this.runWithLifecycle(async (signal) => {
      await runAgentLoop(messages, this.createContextSnapshot(), this.createLoopConfig(opts), (event) => this.processEvents(event), signal, this.streamFunction);
    });
  }
  createContextSnapshot() {
    return { messages: this._state.messages.slice(), tools: this._state.tools.slice() };
  }
  createLoopConfig(options) {
    const opts = options || {};
    let skipInitialSteeringPoll = opts.skipInitialSteeringPoll === true;
    const self = this;
    const config = {
      model: this._state.model,
      reasoning: this._state.thinkingLevel === "off" ? undefined : this._state.thinkingLevel,
      sessionId: this.sessionId,
      onPayload: this.onPayload,
      onResponse: this.onResponse,
      onProviderStreamEvent: this.onProviderStreamEvent,
      transport: this.transport,
      thinkingBudgets: this.thinkingBudgets,
      maxRetryDelayMs: this.maxRetryDelayMs,
      identity: this.identity,
      toolExecution: this.toolExecution,
      beforeToolCall: this.beforeToolCall,
      afterToolCall: this.afterToolCall,
      missingToolError: this.missingToolError,
      finishTurn: this.finishTurn,
      prepareRequest: this.prepareRequest,
      convertToLlm: (messages) => self.convertToLlm(messages),
      transformContext: this.transformContext,
      getApiKey: this.getApiKey,
      getSteeringMessages: async () => {
        if (skipInitialSteeringPoll) { skipInitialSteeringPoll = false; return []; }
        return self.steeringQueue.drain();
      },
      getFollowUpMessages: async () => self.followUpQueue.drain(),
    };
    if (this.prepareNextTurnWithContext || this.prepareNextTurn) {
      config.prepareNextTurn = async (context, signal) => {
        if (this.prepareNextTurnWithContext) return await this.prepareNextTurnWithContext(context, signal);
        return await this.prepareNextTurn(signal);
      };
    }
    return config;
  }
  async runWithLifecycle(executor) {
    if (this.activeRun) throw new Error("Agent is already processing.");
    const abortController = new AbortController();
    let resolvePromise;
    const promise = new Promise((resolve) => { resolvePromise = resolve; });
    this.activeRun = { promise, resolve: resolvePromise, abortController };
    this._state.isStreaming = true;
    this._state.streamingMessage = undefined;
    this._state.errorMessage = undefined;
    try {
      await executor(abortController.signal);
    } catch (error) {
      await this.handleRunFailure(error, abortController.signal.aborted);
    } finally {
      this.finishRun();
    }
  }
  async handleRunFailure(error, aborted) {
    const failureMessage = createAssistantFailureMessage(this._state.model, error, aborted);
    await this.processEvents({ type: "message_start", message: failureMessage });
    await this.processEvents({ type: "message_end", message: failureMessage });
    await this.processEvents({ type: "turn_end", message: failureMessage, toolResults: [] });
    await this.processEvents({ type: "agent_end", messages: [failureMessage] });
  }
  finishRun() {
    this._state.isStreaming = false;
    this._state.streamingMessage = undefined;
    this._state.pendingToolCalls = new Set();
    if (this.activeRun) { this.activeRun.resolve(); this.activeRun = undefined; }
  }
  async processEvents(event) {
    const state = this._state;
    if (event.type === "message_start") state.streamingMessage = event.message;
    else if (event.type === "message_update") state.streamingMessage = event.message;
    else if (event.type === "message_end") { state.streamingMessage = undefined; state.messages.push(event.message); }
    else if (event.type === "tool_execution_start") { const next = new Set(state.pendingToolCalls); next.add(event.toolCallId); state.pendingToolCalls = next; }
    else if (event.type === "tool_execution_end") { const next = new Set(state.pendingToolCalls); next.delete(event.toolCallId); state.pendingToolCalls = next; }
    else if (event.type === "turn_end") {
      if (event.message && event.message.role === "assistant" && event.message.errorMessage) state.errorMessage = event.message.errorMessage;
    } else if (event.type === "agent_end") state.streamingMessage = undefined;
    const signal = this.activeRun ? this.activeRun.abortController.signal : undefined;
    for (const listener of this.listeners) await listener(event, signal);
  }
}
export class AgentTool {}
export class AgentHarnessTool {}
export class InMemorySessionRepo {
  constructor() { this.sessions = new Map(); this.nextId = 1; }
  async create(options) {
    const opts = options || {};
    const id = opts.id || ("session-" + this.nextId++);
    const entries = Array.isArray(opts.entries) ? opts.entries.slice() : [];
    const session = {
      id,
      entries,
      getSessionId() { return id; },
      getCwd() { return opts.cwd || process.cwd(); },
      getSessionDir() { return opts.sessionDir || ""; },
      getSessionFile() { return opts.sessionFile; },
      getEntries() { return entries.slice(); },
      getAllEntries() { return entries.slice(); },
      getBranch() { return entries.slice(); },
      getLeafId() { return entries.length > 0 ? (entries[entries.length - 1].id || null) : null; },
      getSessionName() { return opts.name; },
      setSessionName(name) { opts.name = name; },
      appendEntry(entry) {
        const record = entry && typeof entry === "object" ? entry : { type: "custom", data: entry };
        if (record.id === undefined) record.id = "e" + entries.length;
        entries.push(record);
        return record;
      },
      appendMessage(message) { return session.appendEntry({ type: "message", message }); },
      subscribe() { return () => {}; },
    };
    this.sessions.set(id, session);
    return session;
  }
  get(id) { return this.sessions.get(id); }
  set(id, value) { this.sessions.set(id, value); }
  delete(id) { return this.sessions.delete(id); }
  list() { return [...this.sessions.values()]; }
}
export class AgentHarness {
  constructor(options) {
    const opts = options || {};
    this.options = opts;
    this.session = opts.session;
    this.model = opts.model;
    this.models = opts.models;
    this.tools = Array.isArray(opts.tools) ? opts.tools.slice() : [];
    this.activeToolNames = Array.isArray(opts.activeToolNames) ? opts.activeToolNames.slice() : undefined;
    this.systemPrompt = opts.systemPrompt;
    this.toolContext = opts.toolContext;
    this.listeners = new Set();
    this.handlers = new Map();
    this.agent = null;
  }
  on(eventName, handler) {
    if (!this.handlers.has(eventName)) this.handlers.set(eventName, new Set());
    this.handlers.get(eventName).add(handler);
    return () => { const set = this.handlers.get(eventName); if (set) set.delete(handler); };
  }
  async runHandlers(eventName, event, signal) {
    const results = [];
    for (const handler of this.handlers.get(eventName) || []) {
      results.push(await handler(event, signal));
    }
    return results;
  }
  subscribe(listener) {
    this.listeners.add(listener);
    if (this.agent) this.agent.subscribe(listener);
    return () => { this.listeners.delete(listener); };
  }
  async emit(event, signal) {
    for (const listener of this.listeners) await listener(event, signal);
  }
  getStreamFunction() {
    if (typeof this.options.streamFn === "function") return this.options.streamFn;
    if (this.models && typeof this.models.streamSimple === "function") {
      const models = this.models;
      return (model, context, options) => models.streamSimple(model, context, options);
    }
    return getDefaultStreamFn();
  }
  wrapTool(tool) {
    if (!tool || typeof tool !== "object") return tool;
    const harness = this;
    return Object.assign({}, tool, {
      execute(toolCallId, params, signal, onUpdate) {
        const context = typeof harness.toolContext === "function" ? harness.toolContext() : harness.toolContext;
        return tool.execute(toolCallId, params, signal, onUpdate, context);
      },
    });
  }
  effectiveTools() {
    if (Array.isArray(this.activeToolNames)) {
      const active = new Set(this.activeToolNames);
      this.tools = this.tools.filter((t) => active.has(t.name));
      this.activeToolNames = undefined;
    }
    return this.tools.map((t) => this.wrapTool(t));
  }
  ensureAgent() {
    if (this.agent) return this.agent;
    const harness = this;
    const agent = new Agent({
      initialState: {
        systemPrompt: this.systemPrompt,
        model: this.model,
        thinkingLevel: this.options.thinkingLevel || "off",
        tools: this.effectiveTools(),
      },
      streamFn: (model, context, options) => harness.getStreamFunction()(model, context, options),
      convertToLlm: this.options.convertToLlm,
      transformContext: this.options.transformContext,
      beforeToolCall: async (context, signal) => {
        const event = {
          type: "tool_call", toolName: context.toolCall.name, toolCallId: context.toolCall.id,
          args: context.args, input: context.args, toolCall: context.toolCall,
          assistantMessage: context.assistantMessage, context: context.context,
        };
        const results = await harness.runHandlers("tool_call", event, signal);
        for (const result of results) {
          if (result && typeof result === "object" && result.block) return result;
        }
        return undefined;
      },
      afterToolCall: async (context, signal) => {
        const event = {
          type: "tool_result", toolName: context.toolCall.name, toolCallId: context.toolCall.id,
          args: context.args, input: context.args, content: context.result.content,
          details: context.result.details, result: context.result, isError: context.isError,
          toolCall: context.toolCall, assistantMessage: context.assistantMessage, context: context.context,
        };
        const results = await harness.runHandlers("tool_result", event, signal);
        const override = {};
        for (const result of results) {
          if (result && typeof result === "object") {
            if (result.isError !== undefined) override.isError = result.isError;
            if (result.content !== undefined) override.content = result.content;
            if (result.details !== undefined) override.details = result.details;
          }
        }
        return Object.keys(override).length > 0 ? override : undefined;
      },
    });
    this.agent = agent;
    for (const listener of this.listeners) agent.subscribe(listener);
    return agent;
  }
  getModel() { return this.model || (this.agent && this.agent._state.model); }
  async setModel(model) {
    this.model = model;
    if (this.agent) this.agent._state.model = model;
    await this.emit({ type: "model_changed", model });
  }
  getTools() { return this.tools.slice(); }
  getActiveToolNames() { return this.tools.map((t) => t.name); }
  async setTools(tools, activeToolNames) {
    const list = Array.isArray(tools) ? tools.slice() : [];
    if (Array.isArray(activeToolNames)) {
      const active = new Set(activeToolNames);
      this.tools = list.filter((t) => active.has(t.name));
      this.activeToolNames = undefined;
    } else {
      this.tools = list;
      this.activeToolNames = undefined;
    }
    if (this.agent) this.agent._state.tools = this.tools.map((t) => this.wrapTool(t));
    await this.emit({ type: "tools_changed", tools: this.getTools(), activeToolNames: this.getActiveToolNames() });
  }
  async prompt(input, images) {
    await this.runHandlers("before_agent_start", {
      type: "before_agent_start", prompt: input, images,
      messages: this.agent ? this.agent._state.messages : [],
    });
    const agent = this.ensureAgent();
    await agent.prompt(input, images);
  }
  async followUp(message) {
    const agent = this.ensureAgent();
    agent.followUp(message);
    await this.emit({ type: "queue_update", steer: agent.steeringQueue.messages.slice(), followUp: agent.followUpQueue.messages.slice() });
  }
  async steer(message) {
    const agent = this.ensureAgent();
    agent.steer(message);
    await this.emit({ type: "queue_update", steer: agent.steeringQueue.messages.slice(), followUp: agent.followUpQueue.messages.slice() });
  }
  abort() { if (this.agent) this.agent.abort(); }
  waitForIdle() { return this.agent ? this.agent.waitForIdle() : Promise.resolve(); }
  dispose() { this.abort(); this.handlers.clear(); this.listeners.clear(); this.agent = null; }
}
export function wrapToolDefinition(definition, ctxFactory) {
  if (!definition || typeof definition !== "object") throw new TypeError("wrapToolDefinition expects a tool definition");
  return {
    name: definition.name,
    label: definition.label === undefined ? definition.name : definition.label,
    description: definition.description === undefined ? "" : definition.description,
    parameters: definition.parameters || { type: "object", properties: {} },
    execute: async (toolCallId, params, signal, onUpdate) => {
      const ctx = typeof ctxFactory === "function" ? ctxFactory(toolCallId, signal) : undefined;
      if (typeof definition.execute !== "function") throw new TypeError("tool definition has no execute function");
      return await definition.execute(toolCallId, params, signal, onUpdate, ctx);
    },
  };
}
export function wrapToolDefinitions(definitions, ctxFactory) {
  return (definitions || []).map((d) => wrapToolDefinition(d, ctxFactory));
}
export default {
  DEFAULT_AGENT_IDENTITY, setDefaultStreamFn, getDefaultStreamFn, streamSimple,
  Agent, AgentHarness, AgentHarnessTool, AgentTool, InMemorySessionRepo,
  agentLoop, agentLoopContinue, runAgentLoop, runAgentLoopContinue, runToolCall, streamProxy,
  wrapToolDefinition, wrapToolDefinitions,
};
)PIJS";

const char* kPiTui = R"PIJS(
export class Text {
  constructor(text, x, y) { this.text = String(text === undefined ? "" : text); this.x = x; this.y = y; }
  setText(text) { this.text = String(text === undefined ? "" : text); }
  render(width) {
    const w = width || 80;
    const raw = String(this.text).split("\n");
    const pad = typeof this.x === "number" && this.x > 0 ? " ".repeat(this.x) : "";
    return raw.flatMap((line) => {
      const visible = line.replace(/\x1b\[[0-9;]*m/g, "");
      const max = Math.max(1, w - pad.length);
      if (!w || visible.length <= max) return [pad + line];
      const out = [];
      for (let i = 0; i < line.length; i += max) out.push(pad + line.slice(i, i + max));
      return out;
    });
  }
}
export class Box {
  constructor(child, paddingX, paddingY, bgFn) { this.child = child; this.paddingX = paddingX; this.paddingY = paddingY; this.bgFn = bgFn; }
  render(width) {
    const lines = this.child && this.child.render ? this.child.render(width) : (typeof this.child === "string" ? this.child.split("\n") : []);
    const px = typeof this.paddingX === "number" ? this.paddingX : 0;
    const py = typeof this.paddingY === "number" ? this.paddingY : 0;
    const pad = " ".repeat(Math.max(0, px));
    const out = [];
    for (let i = 0; i < py; i++) out.push("");
    for (const line of lines) out.push(pad + line);
    for (let i = 0; i < py; i++) out.push("");
    return out;
  }
  addChild(child) { this.child = child; }
  removeChild() { this.child = null; }
  setBgFn(fn) { this.bgFn = fn; }
}
export class Spacer { constructor(lines = 1) { this.lines = lines; } render() { return new Array(Math.max(1, Number(this.lines) || 1)).fill(""); } }
export class Container {
  constructor() { this.children = []; }
  addChild(c) { this.children.push(c); return c; }
  removeChild(c) { this.children = this.children.filter((x) => x !== c); }
  clear() { this.children = []; }
  render(w) { return this.children.flatMap((c) => c && c.render ? c.render(w) : (typeof c === "string" ? c.split("\n") : [])); }
}
export class HStack {
  constructor(children = [], options = {}) { this.children = children; this.options = options; }
  addChild(c) { this.children.push(c); return c; }
  removeChild(c) { this.children = this.children.filter((x) => x !== c); }
  render(w) { return this.children.length ? (this.children[0].render ? this.children[0].render(w) : []) : []; }
}
export class VStack extends Container {
  constructor(children = [], options = {}) { super(); this.children = Array.isArray(children) ? children.slice() : []; this.options = options; }
}
export class TruncatedText {
  constructor(text, paddingX = 0) { this.text = String(text === undefined ? "" : text); this.paddingX = paddingX; }
  setText(text) { this.text = String(text === undefined ? "" : text); }
  render(width) { const w = (width || 80) - (this.paddingX || 0); return [truncateToWidth(this.text, Math.max(1, w))]; }
}
export class Input {
  constructor() { this.value = ""; this.onSubmit = undefined; this.onChange = undefined; this.focused = false; }
  setValue(v) { this.value = String(v === undefined ? "" : v); }
  getValue() { return this.value; }
  setText(v) { this.setValue(v); }
  getText() { return this.value; }
  handleInput(data) {
    if (data === "\r" || data === "\n") { if (typeof this.onSubmit === "function") this.onSubmit(this.value); return; }
    if (data === "\x7f" || data === "\b") { this.value = this.value.slice(0, -1); }
    else if (typeof data === "string" && data.length === 1 && data >= " ") this.value += data;
    if (typeof this.onChange === "function") this.onChange(this.value);
  }
  render() { return [" > " + this.value]; }
  dispose() {}
}
export class Editor {
  constructor(options) { this.options = options || {}; this.text = ""; this.onSubmit = undefined; this.onChange = undefined; this.onEscape = undefined; this.onCtrlD = undefined; this.focused = false; }
  setText(t) { this.text = String(t === undefined ? "" : t); if (typeof this.onChange === "function") this.onChange(this.text); }
  getText() { return this.text; }
  setValue(v) { this.setText(v); }
  getValue() { return this.getText(); }
  handleInput(data) {
    if (data === "\r" || data === "\n") { if (typeof this.onSubmit === "function") this.onSubmit(this.text); return; }
    if (data === "\x1b") { if (typeof this.onEscape === "function") this.onEscape(); return; }
    if (data === "\x7f" || data === "\b") { this.text = this.text.slice(0, -1); }
    else if (typeof data === "string" && data.length === 1 && data >= " ") this.text += data;
    if (typeof this.onChange === "function") this.onChange(this.text);
  }
  render(width) { return [this.text]; }
  dispose() {}
  insertTextAtCursor(text) { this.text += String(text); }
  getCursor() { return { line: 0, col: this.text.length }; }
  setCursor() {}
  isShowingAutocomplete() { return false; }
}
export class CustomEditor extends Editor {}
export class SelectList {
  constructor(items = [], maxVisible = 10, theme) { this.items = items || []; this.maxVisible = maxVisible; this.theme = theme; this.selectedIndex = 0; this.filter = ""; this.onSelect = undefined; this.onCancel = undefined; }
  setFilter(v) { this.filter = String(v || ""); }
  setSelectedIndex(i) { this.selectedIndex = Math.max(0, Math.min(this.items.length - 1, Number(i) || 0)); }
  getSelectedItem() { return this.items[this.selectedIndex]; }
  getSelectedIndex() { return this.selectedIndex; }
  handleInput(data) {
    if (data === "\x1b[A") { this.selectedIndex = Math.max(0, this.selectedIndex - 1); return; }
    if (data === "\x1b[B") { this.selectedIndex = Math.min(Math.max(0, this.items.length - 1), this.selectedIndex + 1); return; }
    if ((data === "\r" || data === "\n") && typeof this.onSelect === "function") { this.onSelect(this.getSelectedItem()); return; }
    if (data === "\x1b" && typeof this.onCancel === "function") this.onCancel();
  }
  render() { return this.items.slice(0, this.maxVisible).map((item, i) => (i === this.selectedIndex ? "> " : "  ") + (item.label || item.value || String(item))); }
  dispose() {}
}
export class SettingsList {
  constructor(items = [], maxVisible = 10, theme, onChange) { this.items = items || []; this.maxVisible = maxVisible; this.theme = theme; this.onChange = onChange; this.selectedIndex = 0; this.onClose = undefined; }
  getSelectedIndex() { return this.selectedIndex; }
  setSelectedIndex(i) { this.selectedIndex = Math.max(0, i); }
  handleInput(data) {
    if (data === "\x1b[A") { this.selectedIndex = Math.max(0, this.selectedIndex - 1); return; }
    if (data === "\x1b[B") { this.selectedIndex = Math.min(Math.max(0, this.items.length - 1), this.selectedIndex + 1); return; }
    if ((data === "\r" || data === "\n") && typeof this.onChange === "function") this.onChange(this.items[this.selectedIndex], this.selectedIndex);
    if (data === "\x1b" && typeof this.onClose === "function") this.onClose();
  }
  render() { return this.items.slice(0, this.maxVisible).map((item, i) => (i === this.selectedIndex ? "> " : "  ") + (item.label || item.value || String(item))); }
  dispose() {}
}
export class Markdown {
  constructor(text = "", paddingX = 0, paddingY = 0, theme, options) { this.text = String(text === undefined ? "" : text); this.paddingX = paddingX; this.paddingY = paddingY; this.theme = theme; this.options = options || {}; }
  setText(text) { this.text = String(text === undefined ? "" : text); }
  render(width) { return new Text(this.text, this.paddingX, this.paddingY).render(width); }
}
export class Loader {
  constructor(ui, spinnerColor, message) { this.ui = ui; this.message = message || ""; this.running = false; }
  start() { this.running = true; }
  stop() { this.running = false; }
  setMessage(m) { this.message = String(m === undefined ? "" : m); }
  render() { return [this.message]; }
  dispose() { this.stop(); }
}
export class CancellableLoader extends Loader {
  constructor(ui, spinnerColor, message) { super(ui, spinnerColor, message); this.abortController = new AbortController(); this.signal = this.abortController.signal; }
  cancel() { this.abortController.abort(); this.stop(); }
  handleInput(data) { if (data === "\x1b") this.cancel(); }
}
export class Image { constructor(src, options) { this.src = src; this.options = options || {}; } render() { return ["[image]"]; } }
export class MouseRegion { constructor(ui, handler) { this.ui = ui; this.handler = handler; } render() { return []; } dispose() {} }
export class ScrollView { constructor(children = []) { this.children = children || []; this.scrollTop = 0; } addChild(c) { this.children.push(c); } removeChild(c) { this.children = this.children.filter((x) => x !== c); } scrollTo() {} render(w) { return this.children.flatMap((c) => c.render ? c.render(w) : []); } dispose() {} }
export class TUI { requestRender() {} start() {} stop() {} get terminal() { return { columns: 80, rows: 24, width: 80, height: 24 }; } }
export class ProcessTerminal {}
export class StdinBuffer { constructor() { this.buffer = ""; } write(d) { this.buffer += String(d); } dispose() {} }
export class Marked {
  parse(src) { return { raw: String(src), tokens: [], links: {} }; }
  lexer(src) { return [{ type: "text", raw: String(src), text: String(src) }]; }
  use() { return this; }
  static parse(src) { return new Marked().parse(src); }
}
export const CURSOR_MARKER = "\x1b[?25h";
export function renderFakeCursor() { return ""; }
export function isFocusable(c) { return !!(c && typeof c.focused === "boolean"); }
export function compositeTuiLine() { return ""; }
export function isViewportTUI() { return false; }
export function truncateToWidth(text, width, ellipsis = "") {
  const clean = String(text === undefined ? "" : text);
  const max = Math.max(0, Number(width) || 0);
  if (visibleWidth(clean) <= max) return clean;
  const suffix = String(ellipsis || "");
  const room = Math.max(0, max - visibleWidth(suffix));
  return clean.replace(/\x1b\[[0-9;]*m/g, "").slice(0, room) + suffix;
}
export function visibleWidth(text) {
  const clean = String(text === undefined ? "" : text).replace(/\x1b\[[0-9;]*m/g, "").replace(/\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)/g, "");
  let width = 0;
  for (const ch of clean) {
    const cp = ch.codePointAt(0);
    if (cp < 32 || (cp >= 0x7f && cp < 0xa0)) continue;
    width += (cp >= 0x1100 && (cp <= 0x115f || (cp >= 0x2e80 && cp <= 0xa4cf) || (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xfe10 && cp <= 0xfe6f) || (cp >= 0xff00 && cp <= 0xff60) || (cp >= 0x1f300 && cp <= 0x1faff))) ? 2 : 1;
  }
  return width;
}
export function stripTerminalSequences(text) { return String(text === undefined ? "" : text).replace(/\x1b\[[0-9;?]*[A-Za-z]/g, "").replace(/\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)/g, ""); }
export function replaceControlCharacters(text, replacement = "?") { return String(text === undefined ? "" : text).replace(/[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/g, replacement); }
export function sliceByColumn(text, start, length) { return String(text === undefined ? "" : text).slice(Number(start) || 0, (Number(start) || 0) + (Number(length) || 0)); }
export function getOsc8LinkAtColumn() { return undefined; }
export function wrapTextWithAnsi(text, width) {
  const value = String(text === undefined ? "" : text);
  const max = Math.max(1, Number(width) || 80);
  const out = [];
  for (const raw of value.split("\n")) {
    const plain = raw.replace(/\x1b\[[0-9;]*m/g, "");
    if (visibleWidth(plain) <= max) { out.push(raw); continue; }
    let current = "", currentWidth = 0;
    for (const ch of raw) {
      const cw = visibleWidth(ch);
      if (currentWidth + cw > max && current) { out.push(current); current = ""; currentWidth = 0; }
      current += ch; currentWidth += cw;
    }
    if (current) out.push(current);
  }
  return out;
}
const keyValues = {
  escape: "\x1b", enter: "\r", return: "\r", tab: "\t", backspace: "\x7f", delete: "\x1b[3~",
  up: "\x1b[A", down: "\x1b[B", right: "\x1b[C", left: "\x1b[D",
  home: "\x1b[H", end: "\x1b[F", pageUp: "\x1b[5~", pageDown: "\x1b[6~",
  shiftTab: "\x1b[Z", ctrlA: "\x01", ctrlC: "\x03", ctrlD: "\x04", ctrlE: "\x05",
  ctrlK: "\x0b", ctrlL: "\x0c", ctrlM: "\r", ctrlO: "\x0f", ctrlR: "\x12", ctrlU: "\x15", ctrlW: "\x17",
};
function keyModifier(prefix, key) {
  const name = String(key === undefined ? "" : key);
  if (prefix === "ctrl" && name.length === 1) {
    const code = name.toUpperCase().charCodeAt(0);
    if (code >= 64 && code <= 95) return String.fromCharCode(code - 64);
  }
  if (prefix === "shift" && keyValues[name] !== undefined) return keyValues[name];
  return prefix + "+" + name;
}
export const Key = new Proxy(keyValues, {
  get(target, prop) {
    if (prop in target) return target[prop];
    if (prop === "ctrl") return (key) => keyModifier("ctrl", key);
    if (prop === "shift") return (key) => keyModifier("shift", key);
    if (prop === "alt") return (key) => "alt+" + String(key);
    if (prop === "ctrlShift") return (key) => keyModifier("ctrl+shift", key);
    if (prop === "ctrlAlt") return (key) => keyModifier("ctrl+alt", key);
    if (prop === "shiftAlt") return (key) => keyModifier("shift+alt", key);
    if (prop === "ctrlShiftAlt") return (key) => keyModifier("ctrl+shift+alt", key);
    if (typeof prop === "string") return prop;
    return undefined;
  },
});
const keyAliases = {
  esc: ["escape"], return: ["enter"], backspace: ["backspace"], del: ["delete"],
  arrowup: ["up"], arrowdown: ["down"], arrowleft: ["left"], arrowright: ["right"],
};
function normalizeKeyName(name) {
  let n = String(name || "").toLowerCase().replace(/^key\./, "").replace(/^ctrl\+/, "ctrl+");
  if (keyAliases[n]) n = keyAliases[n][0];
  return n;
}
export function parseKey(data) {
  const raw = String(data === undefined ? "" : data);
  const map = {
    "\x1b": "escape", "\r": "enter", "\n": "enter", "\t": "tab", "\x7f": "backspace", "\x08": "backspace",
    "\x1b[A": "up", "\x1b[B": "down", "\x1b[C": "right", "\x1b[D": "left", "\x1b[3~": "delete",
    "\x1b[H": "home", "\x1b[F": "end", "\x1b[5~": "pageUp", "\x1b[6~": "pageDown", "\x1b[Z": "shift+tab",
  };
  if (map[raw]) return { name: map[raw], raw, ctrl: raw.length === 1 && raw.charCodeAt(0) < 32 && raw !== "\r" && raw !== "\t" };
  if (raw.length === 1 && raw >= " ") return { name: raw, raw, printable: true };
  const m = /^\x1b\[(\d+);(\d+)~$/.exec(raw);
  if (m) return { name: "key" + m[1], raw, modifiers: Number(m[2]) };
  return { name: raw, raw, unknown: true };
}
export function decodePrintableKey(data) { const raw = String(data === undefined ? "" : data); return raw.length === 1 && raw >= " " ? raw : undefined; }
export function decodeKittyPrintable(data) { return decodePrintableKey(data); }
export function isKeyRelease() { return false; }
export function isKeyRepeat() { return false; }
let kittyProtocolActive = false;
export function isKittyProtocolActive() { return kittyProtocolActive; }
export function setKittyProtocolActive(value) { kittyProtocolActive = !!value; }
export function matchesKey(data, keyId) {
  const raw = String(data === undefined ? "" : data);
  const wanted = normalizeKeyName(keyId);
  if (wanted === "escape" || wanted === "esc") return raw === "\x1b";
  if (wanted === "enter" || wanted === "return") return raw === "\r" || raw === "\n";
  if (wanted === "tab") return raw === "\t";
  if (wanted === "shift+tab") return raw === "\x1b[Z";
  if (wanted === "space") return raw === " ";
  if (wanted === "backspace") return raw === "\x7f" || raw === "\b";
  if (wanted === "delete" || wanted === "del") return raw === "\x1b[3~";
  if (wanted === "up") return raw === "\x1b[A";
  if (wanted === "down") return raw === "\x1b[B";
  if (wanted === "right") return raw === "\x1b[C";
  if (wanted === "left") return raw === "\x1b[D";
  if (wanted === "home") return raw === "\x1b[H" || raw === "\x1b[1~";
  if (wanted === "end") return raw === "\x1b[F" || raw === "\x1b[4~";
  if (wanted === "pageup") return raw === "\x1b[5~";
  if (wanted === "pagedown") return raw === "\x1b[6~";
  if (wanted.startsWith("ctrl+")) {
    const ch = wanted.slice(5);
    if (ch.length === 1) return raw === String.fromCharCode(ch.toUpperCase().charCodeAt(0) - 64);
  }
  if (wanted.startsWith("alt+")) {
    const ch = wanted.slice(4);
    return raw === "\x1b" + ch;
  }
  if (wanted.length === 1) return raw === wanted;
  if (Key[keyId] !== undefined) return raw === Key[keyId];
  return false;
}
export function fuzzyMatch(query, text) {
  const q = String(query || "").toLowerCase(), t = String(text || "").toLowerCase();
  let qi = 0;
  for (let i = 0; i < t.length && qi < q.length; i++) if (t[i] === q[qi]) qi++;
  return qi === q.length ? { score: 1, matches: [] } : undefined;
}
export function fuzzyFilter(items, query, getText) {
  const get = typeof getText === "function" ? getText : (x) => x && (x.label || x.value || String(x));
  const q = String(query || "").toLowerCase();
  if (!q) return (items || []).slice();
  return (items || []).filter((item) => String(get(item) || "").toLowerCase().includes(q));
}
export function parseColor(value) { return { type: "rgb", r: 0, g: 0, b: 0, raw: String(value) }; }
export function rgbColor(r, g, b) { return { type: "rgb", r, g, b }; }
export function oklchColor(l, c, h) { return { type: "oklch", l, c, h }; }
export function oklabColor(l, a, b) { return { type: "oklch", l, c: a, h: b }; }
export function okhslColor(h, s, l) { return { type: "okhsl", h, s, l }; }
export function indexedColor(i) { return { type: "indexed", index: i }; }
export function mixColors(a, b) { return a || b || parseColor("#000000"); }
export function colorToHex(color) { return typeof color === "string" ? color : "#000000"; }
export function colorToRgb(color) { return { r: 0, g: 0, b: 0 }; }
export function colorToOklch(color) { return { l: 0, c: 0, h: 0 }; }
export function colorToOkhsl(color) { return { h: 0, s: 0, l: 0 }; }
export function oklabToOkhslLightness(l) { return l; }
export function foregroundAnsi(color, text) { return String(text === undefined ? "" : text); }
export function backgroundAnsi(color, text) { return String(text === undefined ? "" : text); }
export function styleText(text, style) { return String(text === undefined ? "" : text); }
export function styleTextWithAnsi(text, style) { return String(text === undefined ? "" : text); }
export const TUI_KEYBINDINGS = {};
export class TuiAltScreen extends Container { constructor(...args) { super(); this.args = args; } start() {} stop() {} dispose() {} render() { return []; } }
export class TuiMainScreen extends Container { constructor(...args) { super(); this.args = args; } start() {} stop() {} dispose() {} render() { return []; } }
export const getKeybindings = () => ({ getKeys: () => [], getResolvedBindings: () => ({}), matches: () => false });
export function setKeybindings() {}
export class KeybindingsManager {
  constructor(config) { this.config = config || {}; }
  getKeys() { return []; }
  getResolvedBindings() { return {}; }
  matches() { return false; }
  static create() { return new KeybindingsManager(); }
}
export function getSelectPageIndex() { return 0; }
let capabilities = { images: false, trueColor: false, hyperlinks: false, kittyProtocol: false, sixel: false, iterm2: false, kitty: false, width: 80, height: 24 };
export function getCapabilities() { return Object.assign({}, capabilities); }
export function setCapabilities(caps) { capabilities = Object.assign({}, capabilities, caps || {}); }
export function setCapabilityOverrides(caps) { capabilities = Object.assign({}, capabilities, caps || {}); }
export function resetCapabilitiesCache() {}
export function detectCapabilities() { return getCapabilities(); }
export function setImageTranscoder() {}
export function getCellDimensions() { return { width: 10, height: 20 }; }
export function setCellDimensions() {}
export function detectCapabilitiesPlaceholder() {}
export function renderImage() { return { lines: ["[image]"] }; }
export function imageFallback(mime, data) { return "[image]"; }
export function hyperlink(url, text) { return String(text === undefined ? String(url) : text); }
export function encodeKitty(text) { return String(text === undefined ? "" : text); }
export function encodeITerm2(text) { return String(text === undefined ? "" : text); }
export function allocateImageId() { return 1; }
export function calculateImageRows() { return 1; }
export function deleteAllKittyImages() {}
export function deleteKittyImage() {}
export function getTerminalColorMode() { return "256"; }
export function getGifDimensions() { return undefined; }
export function getImageDimensions() { return undefined; }
export function getJpegDimensions() { return undefined; }
export function getPngDimensions() { return undefined; }
export function getWebpDimensions() { return undefined; }
export function parseTerminalColorSchemeReport() { return undefined; }
export function getNativeClipboard() { return undefined; }
export function renderLatex(text) { return String(text === undefined ? "" : text); }
export function formatProgramResume() { return ""; }
export function formatProgramResumeClear() { return ""; }
export function takeProgramResumeToken() { return undefined; }
export function formatProgramStatus() { return ""; }
export function isAppleTerminalSession() { return false; }
export function getDefaultTextStyle() { return {}; }
export const DEFAULT_TEXT_STYLE = {};
export const visibleWidthFn = visibleWidth;
export const defaultExport = {};
export default { Text, Box, Spacer, Container, HStack, VStack, TruncatedText, Input, Editor, CustomEditor, SelectList, SettingsList, Markdown, Loader, CancellableLoader, Image, MouseRegion, ScrollView, TUI, Key, matchesKey, parseKey, decodePrintableKey, isKeyRelease, visibleWidth, truncateToWidth, wrapTextWithAnsi, getCapabilities };
)PIJS";

const char* kPiCodingAgent = R"PIJS(import { Text, Box, Container, Editor, CustomEditor } from "@earendil-works/pi-tui";
import { Agent } from "@earendil-works/pi-agent-core";
import { createAssistantMessageEventStream, streamSimple as aiStreamSimple, completeSimple as aiCompleteSimple, getCurrentSystemMessage as aiGetCurrentSystemMessage } from "@earendil-works/pi-ai";
import { randomUUID as nodeRandomUUID } from "node:crypto";
import * as nodeFs from "node:fs";
import * as nodePath from "node:path";
import * as nodeUrl from "node:url";
import * as nodeChildProcess from "node:child_process";
export const VERSION = "0.1.0-pi-cpp";
export function defineTool(tool) { return tool; }
export function wrapToolDefinition(definition, ctxFactory) {
  if (!definition || typeof definition !== "object") throw new TypeError("wrapToolDefinition expects a tool definition");
  return {
    name: definition.name,
    label: definition.label === undefined ? definition.name : definition.label,
    description: definition.description === undefined ? "" : definition.description,
    parameters: definition.parameters || { type: "object", properties: {} },
    execute: async (toolCallId, params, signal, onUpdate) => {
      const ctx = typeof ctxFactory === "function" ? ctxFactory(toolCallId, signal) : undefined;
      return await definition.execute(toolCallId, params, signal, onUpdate, ctx);
    },
  };
}
export function wrapToolDefinitions(definitions, ctxFactory) {
  return (definitions || []).map((d) => wrapToolDefinition(d, ctxFactory));
}
export function getAgentDir() { return piHost.call("ext.sync", "host.getAgentDir", {}) || ""; }
export const CURRENT_SESSION_VERSION = 3;
export const VIRTUAL_MODEL_STATE_ENTRY = "pi.virtual-model-state";
function nextMigrationId(byId) {
  for (let i = 0; i < 100; i++) {
    let id;
    try { id = nodeRandomUUID().slice(0, 8); } catch (_) { id = ""; }
    if (!id) id = Math.floor(Math.random() * 0x100000000).toString(16).padStart(8, "0");
    if (!byId.has(id)) return id;
  }
  try { return nodeRandomUUID(); } catch (_) { return makeSessionId(); }
}
function migrateV1ToV2(entries) {
  const ids = new Set();
  let prevId = null;
  for (const entry of entries) {
    if (!entry || typeof entry !== "object") continue;
    if (entry.type === "session") { entry.version = 2; continue; }
    entry.id = nextMigrationId(ids);
    entry.parentId = prevId;
    prevId = entry.id;
    ids.add(entry.id);
    if (entry.type === "compaction" && typeof entry.firstKeptEntryIndex === "number") {
      const target = entries[entry.firstKeptEntryIndex];
      if (target && target.type !== "session") entry.firstKeptEntryId = target.id;
      delete entry.firstKeptEntryIndex;
    }
  }
}
function migrateV2ToV3(entries) {
  for (const entry of entries) {
    if (!entry || typeof entry !== "object") continue;
    if (entry.type === "session") { entry.version = 3; continue; }
    if (entry.type === "message" && entry.message && entry.message.role === "hookMessage") entry.message.role = "custom";
  }
}
export function migrateSessionEntries(entries) {
  if (!Array.isArray(entries)) return;
  const header = entries.find((e) => e && e.type === "session");
  const version = header && typeof header.version === "number" ? header.version : 1;
  if (version >= CURRENT_SESSION_VERSION) return;
  if (version < 2) migrateV1ToV2(entries);
  if (version < 3) migrateV2ToV3(entries);
}
export function getLatestCompactionEntry(entries) {
  const list = Array.isArray(entries) ? entries : [];
  for (let i = list.length - 1; i >= 0; i--) {
    if (list[i] && list[i].type === "compaction") return list[i];
  }
  return null;
}
export function buildContextEntries(entries, leafId, byId) {
  return projectionContextEntries(entries, leafId, byId);
}
export function createSyntheticSourceInfo(path, options) {
  const opts = options || {};
  return Object.assign({
    path,
    source: opts.source,
    scope: opts.scope === undefined ? "temporary" : opts.scope,
    origin: opts.origin === undefined ? "top-level" : opts.origin,
    baseDir: opts.baseDir,
  }, opts.changelogPath ? { changelogPath: opts.changelogPath } : {});
}
export function readStoredCredential(providerId, authPath = nodePath.join(getAgentDir(), "auth.json")) {
  try {
    const raw = String(nodeFs.readFileSync(String(authPath), "utf-8")).replace(/^\uFEFF/, "");
    const data = JSON.parse(raw);
    return data ? data[String(providerId)] : undefined;
  } catch (_) {
    return undefined;
  }
}
function trustCanonicalPath(path) {
  try {
    const resolved = nodePath.resolve(String(path));
    return nodeFs.existsSync(resolved) ? nodeFs.realpathSync(resolved) : resolved;
  } catch (_) {
    return nodePath.resolve(String(path));
  }
}
export function hasTrustRequiringProjectResources(cwd) {
  const env = typeof process !== "undefined" && process.env ? process.env : {};
  const home = trustCanonicalPath(env.HOME || env.USERPROFILE || "");
  const userAgentsSkills = home ? nodePath.join(home, ".agents", "skills") : "";
  let current = trustCanonicalPath(cwd || ".");
  const names = ["settings.json", "mcp.json", "packages.json", "packages", "extensions", "skills", "prompts", "themes", "SYSTEM.md", "APPEND_SYSTEM.md"];
  for (const dir of [CONFIG_DIR_NAME, ".pi-cpp"]) {
    for (const name of names) {
      try { if (nodeFs.existsSync(nodePath.join(current, dir, name))) return true; } catch (_) {}
    }
  }
  const pathsEqual = (a, b) => process.platform === "win32" ? String(a).toLowerCase() === String(b).toLowerCase() : String(a) === String(b);
  while (true) {
    const agentsSkills = nodePath.join(current, ".agents", "skills");
    try {
      if (nodeFs.existsSync(agentsSkills) && (!userAgentsSkills || !pathsEqual(trustCanonicalPath(agentsSkills), userAgentsSkills))) return true;
    } catch (_) {}
    const parent = nodePath.dirname(current);
    if (!parent || parent === current) return false;
    current = parent;
  }
}
export function createLocalBashOperations(options) {
  return {
    exec: async (command, cwd, execOptions) => {
      const opts = execOptions && typeof execOptions === "object" ? execOptions : {};
      const onData = opts.onData;
      const signal = opts.signal;
      const timeout = opts.timeout;
      const env = opts.env;
      if (signal && signal.aborted) throw new Error("aborted");
      const shellConfig = getShellConfig(options && options.shellPath ? options.shellPath : undefined);
      const childEnv = Object.assign({}, (typeof process !== "undefined" && process.env) ? process.env : {}, env || {});
      const child = nodeChildProcess.spawn(shellConfig.shell, [...shellConfig.args, String(command)], {
        cwd: cwd || undefined, env: childEnv, stdio: ["ignore", "pipe", "pipe"], windowsHide: true,
      });
      let timeoutHandle = null;
      let timedOut = false;
      let onAbort = null;
      try {
        if (typeof onData === "function") {
          const handler = (chunk) => { try { onData(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk)); } catch (_) {} };
          if (child.stdout && typeof child.stdout.on === "function") child.stdout.on("data", handler);
          if (child.stderr && typeof child.stderr.on === "function") child.stderr.on("data", handler);
        }
        if (timeout !== undefined && timeout !== null) {
          const seconds = Number(timeout);
          if (!Number.isFinite(seconds) || seconds <= 0) throw new Error("Invalid timeout: must be a finite number of seconds");
          timeoutHandle = setTimeout(() => { timedOut = true; try { child.kill("SIGTERM"); } catch (_) {} }, Math.min(2147483647, seconds * 1000));
        }
        onAbort = () => { try { child.kill("SIGTERM"); } catch (_) {} };
        if (signal) {
          if (signal.aborted) onAbort();
          else if (typeof signal.addEventListener === "function") signal.addEventListener("abort", onAbort, { once: true });
        }
        const finished = await new Promise((resolve, reject) => {
          let settled = false;
          const done = (fn, value) => { if (settled) return; settled = true; fn(value); };
          if (!child || typeof child.on !== "function") { done(reject, new Error("spawn failed")); return; }
          child.on("error", (err) => done(reject, err));
          child.on("close", (code, sig) => done(resolve, { code, signal: sig }));
        });
        if (signal && signal.aborted) throw new Error("aborted");
        if (timedOut) throw new Error("timeout:" + String(timeout));
        let exitCode = finished.code;
        if (exitCode === null || exitCode === undefined) exitCode = finished.signal ? 128 : 1;
        return { exitCode };
      } finally {
        if (timeoutHandle) clearTimeout(timeoutHandle);
        if (signal && onAbort && typeof signal.removeEventListener === "function") { try { signal.removeEventListener("abort", onAbort); } catch (_) {} }
      }
    },
  };
}
export function buildSessionContext(entries, leafId, byId) {
  const list = Array.isArray(entries) ? entries : [];
  let chain = list;
  if (leafId && byId && typeof byId.get === "function") {
    const built = [];
    const seen = new Set();
    let current = byId.get(leafId);
    while (current && !seen.has(current)) {
      seen.add(current);
      built.unshift(current);
      current = current.parentId ? byId.get(current.parentId) : null;
    }
    if (built.length) chain = built;
  }
  const messages = [];
  let model = null;
  let thinkingLevel = "off";
  for (const entry of chain) {
    if (!entry || typeof entry !== "object") continue;
    if (entry.type === "message" && entry.message) {
      messages.push(entry.message);
    } else if (entry.type === "custom_message" && entry.content !== undefined) {
      messages.push({ role: "user", content: entry.content, customType: entry.customType, display: !!entry.display, timestamp: entry.timestamp || Date.now() });
    } else if (entry.type === "model_change") {
      model = { provider: entry.provider, id: entry.modelId };
    } else if (entry.type === "thinking_level_change") {
      thinkingLevel = entry.thinkingLevel || thinkingLevel;
    }
  }
  return { messages, thinkingLevel, model };
}
export function withFileMutationQueue(pathOrFn, maybeFn) {
  const fn = typeof pathOrFn === "function" ? pathOrFn : maybeFn;
  return fn ? fn() : Promise.resolve();
}
export function formatReadLineRange(offset, limit) {
  if (offset === undefined && limit === undefined) return "";
  if (offset !== undefined && limit !== undefined) return `:${offset}-${offset + limit - 1}`;
  if (offset !== undefined) return `:${offset}`;
  return `:1-${limit}`;
}
function unsupportedTool(name) {
  return { name, label: name, description: name + " (built-in tool definitions are not available in extensions yet)", parameters: { type: "object", properties: {} }, async execute() { throw new Error("pi-cpp extension built-in tool " + name + " is not implemented"); } };
}
function hostToolList() {
  try { return piHost.call("ext.sync", "tools.listAll", {}) || []; } catch (_) { return []; }
}
function hostToolMeta(name) {
  const tools = hostToolList();
  for (const tool of tools) if (tool && tool.name === String(name)) return tool;
  return null;
}
function hostToolDefinition(name) {
  const toolName = String(name);
  const meta = hostToolMeta(toolName);
  return {
    name: toolName,
    label: (meta && meta.label) || toolName,
    description: (meta && meta.description) || "",
    parameters: (meta && meta.parameters) || { type: "object", properties: {} },
    async execute(toolCallId, params, signal, onUpdate) {
      const payload = {
        name: toolName, args: params === undefined ? {} : params,
        toolCallId: toolCallId === undefined ? "" : String(toolCallId),
      };
      const result = await (typeof piHost.callAsync === "function"
        ? piHost.callAsync("ext.sync", "tools.execute", payload)
        : Promise.resolve(piHost.call("ext.sync", "tools.execute", payload))) || {};
      const content = Array.isArray(result.content) ? result.content : [];
      const out = {
        content,
        details: result.details === undefined ? {} : result.details,
        isError: result.isError === true,
      };
      if (result.structuredContent !== undefined) out.structuredContent = result.structuredContent;
      if (result.usage !== undefined) out.usage = result.usage;
      return out;
    },
  };
}
export function createReadToolDefinition(cwd, options) { return hostToolDefinition("read"); }
export function createBashToolDefinition(cwd, options) { return hostToolDefinition("bash"); }
export function createEditToolDefinition(cwd, options) { return hostToolDefinition("edit"); }
export function createWriteToolDefinition(cwd, options) { return hostToolDefinition("write"); }
export function createFindToolDefinition(cwd, options) { return hostToolDefinition("find"); }
export function createGrepToolDefinition(cwd, options) { return hostToolDefinition("grep"); }
export function createLsToolDefinition(cwd, options) { return hostToolDefinition("ls"); }
export function createPowerShellToolDefinition(cwd, options) { return hostToolDefinition("powershell"); }
export function createReadTool(cwd, options) { return createReadToolDefinition(cwd, options); }
export function createBashTool(cwd, options) { return createBashToolDefinition(cwd, options); }
export function createEditTool(cwd, options) { return createEditToolDefinition(cwd, options); }
export function createWriteTool(cwd, options) { return createWriteToolDefinition(cwd, options); }
export function createFindTool(cwd, options) { return createFindToolDefinition(cwd, options); }
export function createGrepTool(cwd, options) { return createGrepToolDefinition(cwd, options); }
export function createLsTool(cwd, options) { return createLsToolDefinition(cwd, options); }
export function createPowerShellTool(cwd, options) { return createPowerShellToolDefinition(cwd, options); }
export function createCodingTools(cwd, options) { return [createReadTool(cwd, options), createBashTool(cwd, options), createEditTool(cwd, options), createWriteTool(cwd, options)]; }
export function createReadOnlyTools(cwd, options) { return [createReadTool(cwd, options), createFindTool(cwd, options), createGrepTool(cwd, options), createLsTool(cwd, options)]; }
export const CONFIG_DIR_NAME = ".pi";
export function getBinDir() { return getAgentDir() + "/bin"; }
export function getDocsPath() { return ""; }
export function getExamplesPath() { return ""; }
export function getPackageDir() { return ""; }
export function getReadmePath() { return ""; }
export function getMarkdownTheme() { return {}; }
export function getSettingsListTheme() { return {}; }
export const SHELL_COMMAND_ENV_VAR = "PI_SHELL";
export const POWERSHELL_ARGS = ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command"];
export function getShellConfig(customShellPath) {
  const shellPath = customShellPath || process.env.PI_SHELL || "/bin/bash";
  return { shell: String(shellPath), args: ["-c"] };
}
export function getPowerShellConfig() {
  if (process.platform !== "win32") throw new Error("The powershell tool is only available on Windows.");
  return { shell: "powershell.exe", args: POWERSHELL_ARGS.slice() };
}
export function cacheShellConfig(resolve) { return resolve; }
export const DEFAULT_MAX_BYTES = 50 * 1024;
export const DEFAULT_MAX_LINES = 2000;
export function formatSize(bytes) {
  const n = Number(bytes) || 0;
  if (n < 1024) return n + "B";
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + "KB";
  return (n / (1024 * 1024)).toFixed(1) + "MB";
}
function projectionEntryToMessages(entry) {
  if (!entry) return [];
  if (entry.type === "message") {
    const message = entry.message;
    if (!message) return [];
    if (message.role === "system" && message.content == null) return [Object.assign({}, message, { content: "" })];
    if ((message.role === "user" || message.role === "assistant" || message.role === "toolResult") && message.content == null) return [Object.assign({}, message, { content: [] })];
    return [message];
  }
  if (entry.type === "custom_message") {
    return [{ role: "custom", customType: entry.customType, content: entry.content == null ? [] : entry.content, display: entry.display, details: entry.details, timestamp: entry.timestamp ? new Date(entry.timestamp).getTime() : Date.now() }];
  }
  if (entry.type === "branch_summary" && entry.summary) {
    return [{ role: "branchSummary", summary: entry.summary, fromId: entry.fromId, timestamp: entry.timestamp ? new Date(entry.timestamp).getTime() : Date.now() }];
  }
  if (entry.type === "compaction") {
    const summary = { role: "compactionSummary", summary: entry.summary, tokensBefore: entry.tokensBefore, timestamp: entry.timestamp ? new Date(entry.timestamp).getTime() : Date.now() };
    return entry.systemMessage ? [entry.systemMessage, summary] : [summary];
  }
  return [];
}
function projectionSessionPath(entries, leafId, byId) {
  const list = Array.isArray(entries) ? entries : [];
  if (leafId === null) return [];
  const by = byId || new Map(list.filter((e) => e && e.id !== undefined).map((e) => [e.id, e]));
  let leaf = leafId ? by.get(leafId) : undefined;
  if (!leaf) leaf = list[list.length - 1];
  if (!leaf) return [];
  const path = []; const seen = new Set(); let cur = leaf;
  while (cur && !seen.has(cur.id)) {
    seen.add(cur.id); path.push(cur);
    cur = cur.parentId ? by.get(cur.parentId) : undefined;
  }
  path.reverse();
  return path;
}
function projectionContextEntries(entries, leafId, byId) {
  const path = projectionSessionPath(entries, leafId, byId);
  let compaction = null;
  for (const entry of path) if (entry && entry.type === "compaction") compaction = entry;
  if (!compaction) return path;
  const compactionIdx = path.findIndex((entry) => entry.id === compaction.id);
  if (compactionIdx < 0) return path;
  const out = [compaction];
  let foundFirstKept = false;
  for (let i = 0; i < compactionIdx; i++) {
    const entry = path[i];
    if (entry.id === compaction.firstKeptEntryId) foundFirstKept = true;
    if (foundFirstKept && !(entry.type === "message" && entry.message && entry.message.role === "system")) out.push(entry);
  }
  for (let i = compactionIdx + 1; i < path.length; i++) out.push(path[i]);
  return out;
}
function projectionProjectEntry(entry, edit) {
  const messages = projectionEntryToMessages(entry);
  if (!edit) return messages;
  const replacement = edit.replacement;
  if (replacement === null) return [];
  return messages.map((message) => {
    if (message.role !== "user" && message.role !== "assistant" && message.role !== "toolResult" && message.role !== "custom") return message;
    const content = (message.role === "assistant" || message.role === "toolResult") && typeof replacement.content === "string" ? [{ type: "text", text: replacement.content }] : replacement.content;
    return Object.assign({}, message, { content });
  });
}
export function buildSessionProjection(entries, leafId, byId) {
  const list = Array.isArray(entries) ? entries : [];
  const path = projectionSessionPath(list, leafId, byId);
  let thinkingLevel = "off";
  let model = null;
  for (const entry of path) {
    if (!entry) continue;
    if (entry.type === "thinking_level_change") thinkingLevel = entry.thinkingLevel;
    else if (entry.type === "model_change") model = { provider: entry.provider, modelId: entry.modelId };
    else if (entry.type === "message" && entry.message && entry.message.role === "assistant") model = { provider: entry.message.provider, modelId: entry.message.model };
  }
  const contextEntries = projectionContextEntries(list, leafId, byId);
  const edits = new Map();
  for (const entry of contextEntries) if (entry.type === "context_edit") edits.set(entry.targetId, entry);
  const projected = contextEntries.map((sourceEntry, index) => ({
    sourceEntry,
    messages: sourceEntry.type === "compaction" && index > 0 ? [] : projectionProjectEntry(sourceEntry, edits.get(sourceEntry.id)),
  }));
  return { entries: projected, messages: projected.flatMap((entry) => entry.messages), thinkingLevel, model };
}
export function estimateTokens(message) {
  if (!message) return 0;
  const estimateContentChars = (content) => {
    if (typeof content === "string") return content.length;
    if (!Array.isArray(content)) return 0;
    let chars = 0;
    for (const block of content) {
      if (!block) continue;
      if (block.type === "text" && block.text) chars += block.text.length;
      else if (block.type === "image") chars += 4800;
    }
    return chars;
  };
  let chars = 0;
  switch (message.role) {
    case "system": {
      chars = estimateContentChars(message.content);
      for (const section of Object.values(message.sections || {})) if (section) chars += String(section).length;
      if (message.toolsAdded) chars += JSON.stringify(message.toolsAdded).length;
      return Math.ceil(chars / 4);
    }
    case "user": return Math.ceil(estimateContentChars(message.content) / 4);
    case "assistant": {
      for (const block of message.content || []) {
        if (!block) continue;
        if (block.type === "text") chars += String(block.text || "").length;
        else if (block.type === "thinking") chars += String(block.thinking || block.text || "").length;
        else if (block.type === "toolCall") chars += String(block.name || "").length + JSON.stringify(block.arguments || {}).length;
      }
      return Math.ceil(chars / 4);
    }
    case "custom":
    case "toolResult": return Math.ceil(estimateContentChars(message.content) / 4);
    case "bashExecution": {
      if (message.excludeFromContext) return 0;
      return Math.ceil((String(message.command || "").length + String(message.output || "").length) / 4);
    }
    case "branchSummary":
    case "compactionSummary": return Math.ceil(String(message.summary || "").length / 4);
  }
  return 0;
}
export const DEFAULT_COMPACTION_SETTINGS = { enabled: true, reserveTokens: 16384, keepRecentTokens: 20000 };
export function calculateContextTokens(usage) {
  if (!usage) return 0;
  return usage.totalTokens || ((usage.input || 0) + (usage.output || 0) + (usage.cacheRead || 0) + (usage.cacheWrite || 0));
}
function getAssistantUsage(message) {
  if (message && message.role === "assistant" && message.usage &&
      message.stopReason !== "aborted" && message.stopReason !== "error" &&
      calculateContextTokens(message.usage) > 0) return message.usage;
  return undefined;
}
export function getLastAssistantUsage(entries) {
  for (let i = (entries || []).length - 1; i >= 0; i--) {
    const entry = entries[i];
    if (entry && entry.type === "message") {
      const usage = getAssistantUsage(entry.message);
      if (usage) return usage;
    }
  }
  return undefined;
}
export function estimateContextTokens(messages) {
  const list = Array.isArray(messages) ? messages : [];
  let usageInfo = null;
  for (let i = list.length - 1; i >= 0; i--) {
    const usage = getAssistantUsage(list[i]);
    if (usage) { usageInfo = { usage, index: i }; break; }
  }
  if (!usageInfo) {
    let estimated = 0;
    for (const message of list) estimated += estimateTokens(message);
    return { tokens: estimated, usageTokens: 0, trailingTokens: estimated, lastUsageIndex: null };
  }
  const usageTokens = calculateContextTokens(usageInfo.usage);
  let trailingTokens = 0;
  for (let i = usageInfo.index + 1; i < list.length; i++) trailingTokens += estimateTokens(list[i]);
  return { tokens: usageTokens + trailingTokens, usageTokens, trailingTokens, lastUsageIndex: usageInfo.index };
}
export function estimateProjectedContextTokens(projection, branchEntries) {
  const estimate = estimateContextTokens((projection && projection.messages) || []);
  if (estimate.lastUsageIndex !== null) {
    let projectedMessageIndex = 0;
    let usageEntryId;
    for (const entry of (projection && projection.entries) || []) {
      const nextMessageIndex = projectedMessageIndex + (entry.messages || []).length;
      if (estimate.lastUsageIndex < nextMessageIndex) { usageEntryId = entry.sourceEntry && entry.sourceEntry.id; break; }
      projectedMessageIndex = nextMessageIndex;
    }
    const usageEntryIndex = usageEntryId ? (branchEntries || []).findIndex((entry) => entry.id === usageEntryId) : -1;
    let latestInvalidatingEntryIndex = -1;
    for (let i = (branchEntries || []).length - 1; i >= 0; i--) {
      const entry = branchEntries[i];
      if (entry && (entry.type === "context_edit" || entry.type === "compaction")) { latestInvalidatingEntryIndex = i; break; }
    }
    if (usageEntryIndex > latestInvalidatingEntryIndex) return estimate;
  }
  const currentSystem = (projection && projection.messages || []).find((m) => m && m.role === "system");
  let tokens = currentSystem ? estimateTokens(currentSystem) : 0;
  for (const message of (projection && projection.messages) || []) {
    if (message.role !== "system") tokens += estimateTokens(message);
  }
  return { tokens, usageTokens: 0, trailingTokens: tokens, lastUsageIndex: null };
}
export function shouldCompact(contextTokens, contextWindow, settings) {
  if (!settings || !settings.enabled) return false;
  return contextTokens > contextWindow - (Number(settings.reserveTokens) || 0);
}
function compactionIsCutPoint(message) {
  if (!message) return false;
  return ["user", "assistant", "bashExecution", "custom", "branchSummary", "compactionSummary"].includes(message.role);
}
function compactionIsTurnStart(message) {
  if (!message) return false;
  return ["user", "bashExecution", "custom", "branchSummary", "compactionSummary"].includes(message.role);
}
export function findTurnStartIndex(entries, entryIndex, startIndex) {
  for (let i = entryIndex; i >= startIndex; i--) {
    const entry = entries[i];
    if (!entry || entry.type === "compaction") continue;
    if (sessionEntryToContextMessages(entry).some(compactionIsTurnStart)) return i;
  }
  return -1;
}
export function findCutPoint(entries, startIndex, endIndex, keepRecentTokens) {
  const list = entries || [];
  const cutPoints = [];
  for (let i = startIndex; i < endIndex; i++) {
    const entry = list[i];
    if (!entry || entry.type === "compaction") continue;
    if (sessionEntryToContextMessages(entry).some(compactionIsCutPoint)) cutPoints.push(i);
  }
  if (cutPoints.length === 0) return { firstKeptEntryIndex: startIndex, turnStartIndex: -1, isSplitTurn: false };
  let accumulatedTokens = 0;
  let cutIndex = cutPoints[0];
  for (let i = endIndex - 1; i >= startIndex; i--) {
    const entry = list[i];
    const tokens = sessionEntryToContextMessages(entry || {}).reduce((sum, m) => sum + estimateTokens(m), 0);
    if (tokens === 0) continue;
    accumulatedTokens += tokens;
    if (accumulatedTokens >= keepRecentTokens) {
      cutIndex = cutPoints.find((candidate) => candidate >= i);
      if (cutIndex === undefined) cutIndex = cutPoints[cutPoints.length - 1];
      break;
    }
  }
  while (cutIndex > startIndex) {
    const prevEntry = list[cutIndex - 1];
    if (!prevEntry || prevEntry.type === "compaction" || sessionEntryToContextMessages(prevEntry).length > 0) break;
    cutIndex--;
  }
  const cutEntry = list[cutIndex];
  const startsTurn = !!cutEntry && cutEntry.type !== "compaction" && sessionEntryToContextMessages(cutEntry).some(compactionIsTurnStart);
  const turnStartIndex = startsTurn ? -1 : findTurnStartIndex(list, cutIndex, startIndex);
  return { firstKeptEntryIndex: cutIndex, turnStartIndex, isSplitTurn: !startsTurn && turnStartIndex !== -1 };
}
export function createFileOps() { return { read: new Set(), written: new Set(), edited: new Set() }; }
function addCompactionFileOp(toolName, args, fileOps) {
  if (!args || typeof args.path !== "string") return;
  if (toolName === "read") fileOps.read.add(args.path);
  else if (toolName === "write") fileOps.written.add(args.path);
  else if (toolName === "edit") fileOps.edited.add(args.path);
}
export function extractFileOpsFromMessage(message, fileOps) {
  if (!message) return;
  if (message.role === "toolResult") {
    for (const call of (message.nestedCalls && message.nestedCalls.calls) || []) addCompactionFileOp(call.name, call.arguments, fileOps);
    return;
  }
  if (message.role !== "assistant" || !Array.isArray(message.content)) return;
  for (const block of message.content) {
    if (block && block.type === "toolCall") addCompactionFileOp(block.name, block.arguments, fileOps);
  }
}
export function computeFileLists(fileOps) {
  const modified = new Set([...(fileOps.edited || []), ...(fileOps.written || [])]);
  const readOnly = [...(fileOps.read || [])].filter((f) => !modified.has(f)).sort();
  const modifiedFiles = [...modified].sort();
  return { readFiles: readOnly, modifiedFiles };
}
export function formatFileOperations(readFiles, modifiedFiles) {
  const sections = [];
  if (readFiles.length > 0) sections.push(`<read-files>\n${readFiles.join("\n")}\n</read-files>`);
  if (modifiedFiles.length > 0) sections.push(`<modified-files>\n${modifiedFiles.join("\n")}\n</modified-files>`);
  if (sections.length === 0) return "";
  return `\n\n${sections.join("\n\n")}`;
}
function compactionContentText(content, separator = "\n") {
  if (typeof content === "string") return content;
  if (!Array.isArray(content)) return "";
  return content.filter((block) => block && block.type === "text" && typeof block.text === "string").map((block) => block.text).join(separator);
}
export const SUMMARIZATION_SYSTEM_PROMPT = `You are a context summarization assistant. Your task is to read a conversation between a user and an AI assistant, then produce a structured summary following the exact format specified.

Do NOT continue the conversation. Do NOT respond to any questions in the conversation. ONLY output the structured summary.`;
export function serializeConversation(messages) {
  const parts = [];
  for (const msg of messages || []) {
    if (!msg) continue;
    if (msg.role === "user") {
      const text = compactionContentText(msg.content, "");
      if (text) parts.push(`[User]: ${text}`);
    } else if (msg.role === "assistant") {
      const toolCalls = [];
      for (const block of msg.content || []) {
        if (block && block.type === "toolCall") {
          const args = block.arguments || {};
          const argsStr = Object.entries(args).map(([k, v]) => `${k}=${JSON.stringify(v)}`).join(", ");
          toolCalls.push(`${block.name}(${argsStr})`);
        }
      }
      if ((msg.content || []).some((block) => block && block.type === "text")) parts.push(`[Assistant]: ${compactionContentText(msg.content)}`);
      if (toolCalls.length > 0) parts.push(`[Assistant tool calls]: ${toolCalls.join("; ")}`);
    } else if (msg.role === "toolResult") {
      const text = compactionContentText(msg.content, "");
      if (text) parts.push(`[Tool result]: ${text.length > 2000 ? text.slice(0, 2000) + `\n\n[... ${text.length - 2000} more characters truncated]` : text}`);
    }
  }
  return parts.join("\n\n");
}
const SUMMARIZATION_PROMPT = `The messages above are a conversation to summarize. Create a structured context checkpoint summary that another LLM will use to continue the work.

Use this EXACT format:

## Goal
[What is the user trying to accomplish? Can be multiple items if the session covers different tasks.]

## Constraints & Preferences
- [Any constraints, preferences, or requirements mentioned by user]
- [Or "(none)" if none were mentioned]

## Progress
### Done
- [x] [Completed tasks/changes]

### In Progress
- [ ] [Current work]

### Blocked
- [Issues preventing progress, if any]

## Key Decisions
- **[Decision]**: [Brief rationale]

## Next Steps
1. [Ordered list of what should happen next]

## Critical Context
- [Any data, examples, or references needed to continue]
- [Or "(none)" if not applicable]

Keep each section concise. Preserve exact file paths, function names, and error messages.`;
const UPDATE_SUMMARIZATION_PROMPT = `The messages above are NEW conversation messages to incorporate into the existing summary provided in <previous-summary> tags.

Use this EXACT format:

## Goal
[Preserve existing goals, add new ones if the task expanded]

## Constraints & Preferences
- [Preserve existing, add new ones discovered]

## Progress
### Done
- [x] [Include previously done items AND newly completed items]

### In Progress
- [ ] [Current work - update based on progress]

### Blocked
- [Current blockers - remove if resolved]

## Key Decisions
- **[Decision]**: [Brief rationale] (preserve all previous, add new)

## Next Steps
1. [Update based on current state]

## Critical Context
- [Preserve important context, add new if needed]

Keep each section concise. Preserve exact file paths, function names, and error messages.`;
const TURN_PREFIX_SUMMARIZATION_PROMPT = `The messages above are earlier context from an ongoing conversation. Later messages are stored separately and do not need to be reconstructed.

Create a concise checkpoint of the user's request and the progress shown above. This checkpoint will be placed before the later messages so the conversation can continue with the necessary context.

## Original Request
[What did the user ask for?]

## Progress So Far
- [Key decisions and work completed in these messages]

## Context Needed to Continue
- [Information from these messages needed to understand the later work]

Only summarize information explicitly present above. Do not infer or recreate later messages.`;
const BRANCH_SUMMARY_PREAMBLE = "The user explored a different conversation branch before returning here.\nSummary of that exploration:\n\n";
const BRANCH_SUMMARY_PROMPT = `Create a structured summary of this conversation branch for context when returning later.

Use this EXACT format:

## Goal
[What was the user trying to accomplish in this branch?]

## Constraints & Preferences
- [Any constraints, preferences, or requirements mentioned]

## Progress
### Done
- [x] [Completed tasks/changes]

### In Progress
- [ ] [Work that was started but not finished]

### Blocked
- [Issues preventing progress, if any]

## Key Decisions
- **[Decision]**: [Brief rationale]

## Next Steps
1. [What should happen next to continue this work]

Keep each section concise. Preserve exact file paths, function names, and error messages.`;
function summarizationOptions(model, apiKey, headers, env, signal, thinkingLevel, sessionId) {
  const options = { signal, apiKey, headers, env, sessionId };
  if (model && model.reasoning && thinkingLevel && thinkingLevel !== "off") options.reasoning = thinkingLevel;
  return options;
}
function buildSummarizationContext(promptText) {
  return { systemPrompt: SUMMARIZATION_SYSTEM_PROMPT, messages: [{ role: "user", content: [{ type: "text", text: promptText }], timestamp: Date.now() }] };
}
export function getSummarizationFailure(response, label) {
  if (!response) return `${label} failed: Unknown error`;
  if (response.stopReason === "error") return `${label} failed: ${response.errorMessage || "Unknown error"}`;
  if (response.stopReason === "length") return `${label} failed: generation hit the token cap and the summary is incomplete`;
  return undefined;
}
export async function completeSummarization(model, context, options, streamFn, retry, callbacks) {
  const requestOptions = Object.assign({}, options || {}, { cacheRetention: "none", sessionId: (options && options.sessionId) || makeSessionId() });
  if (typeof streamFn === "function") return await streamFn(model, context, requestOptions).result();
  return await aiCompleteSimple(model, context, requestOptions);
}
export async function generateSummaryWithUsage(currentMessages, model, reserveTokens, apiKey, headers, signal, customInstructions, previousSummary, thinkingLevel, streamFn, env, retry, callbacks, sessionId) {
  let basePrompt = previousSummary ? UPDATE_SUMMARIZATION_PROMPT : SUMMARIZATION_PROMPT;
  if (customInstructions) basePrompt = `${basePrompt}\n\nAdditional focus: ${customInstructions}`;
  const conversationText = serializeConversation(convertToLlm(currentMessages || []));
  let promptText = `<conversation>\n${conversationText}\n</conversation>\n\n`;
  if (previousSummary) promptText += `<previous-summary>\n${previousSummary}\n</previous-summary>\n\n`;
  promptText += basePrompt;
  const response = await completeSummarization(model, buildSummarizationContext(promptText), summarizationOptions(model, apiKey, headers, env, signal, thinkingLevel, sessionId), streamFn, retry, callbacks);
  const failure = getSummarizationFailure(response, "Summarization");
  if (failure) throw new Error(failure);
  if ((response.content || []).some((block) => block && block.type === "toolCall")) throw new Error("Summarization attempted to call a tool");
  return { text: compactionContentText(response.content), usage: response.usage };
}
export async function generateSummary(currentMessages, model, reserveTokens, apiKey, headers, signal, customInstructions, previousSummary, thinkingLevel, streamFn, env, retry, callbacks, sessionId) {
  return (await generateSummaryWithUsage(currentMessages, model, reserveTokens, apiKey, headers, signal, customInstructions, previousSummary, thinkingLevel, streamFn, env, retry, callbacks, sessionId)).text;
}
async function generateTurnPrefixSummary(messages, model, apiKey, headers, env, signal, thinkingLevel, streamFn, retry, callbacks, sessionId, customInstructions) {
  const conversationText = serializeConversation(convertToLlm(messages || []));
  let promptText = `# Conversation\n${conversationText}\n\n# Instructions\n${TURN_PREFIX_SUMMARIZATION_PROMPT}`;
  if (customInstructions) promptText = `${promptText}\n\nAdditional focus: ${customInstructions}`;
  const response = await completeSummarization(model, buildSummarizationContext(promptText), summarizationOptions(model, apiKey, headers, env, signal, thinkingLevel, sessionId), streamFn, retry, callbacks);
  const failure = getSummarizationFailure(response, "Turn prefix summarization");
  if (failure) throw new Error(failure);
  if ((response.content || []).some((block) => block && block.type === "toolCall")) throw new Error("Turn prefix summarization attempted to call a tool");
  return { text: compactionContentText(response.content), usage: response.usage };
}
function compactionProjectedTurnStart(entry) {
  if (!entry || entry.sourceEntry.type === "compaction") return false;
  return (entry.messages || []).some(compactionIsTurnStart);
}
function compactionFindProjectedCutPoint(entries, startIndex, endIndex, keepRecentTokens) {
  const cutPoints = [];
  for (let i = startIndex; i < endIndex; i++) {
    const entry = entries[i];
    if (entry.sourceEntry.type !== "compaction" && (entry.messages || []).some(compactionIsCutPoint)) cutPoints.push(i);
  }
  if (cutPoints.length === 0) return { firstKeptEntryIndex: startIndex, turnStartIndex: -1, isSplitTurn: false };
  let accumulatedTokens = 0;
  let cutIndex = cutPoints[0];
  for (let i = endIndex - 1; i >= startIndex; i--) {
    const tokens = (entries[i].messages || []).reduce((sum, message) => sum + estimateTokens(message), 0);
    if (tokens === 0) continue;
    accumulatedTokens += tokens;
    if (accumulatedTokens >= keepRecentTokens) {
      const found = cutPoints.find((candidate) => candidate >= i);
      cutIndex = found === undefined ? cutPoints[cutPoints.length - 1] : found;
      break;
    }
  }
  while (cutIndex > startIndex) {
    const previous = entries[cutIndex - 1];
    if (previous.sourceEntry.type === "compaction" || (previous.messages || []).length > 0) break;
    cutIndex--;
  }
  const startsTurn = compactionProjectedTurnStart(entries[cutIndex]);
  let turnStartIndex = -1;
  if (!startsTurn) {
    for (let i = cutIndex; i >= startIndex; i--) {
      if (compactionProjectedTurnStart(entries[i])) { turnStartIndex = i; break; }
    }
  }
  return { firstKeptEntryIndex: cutIndex, turnStartIndex, isSplitTurn: !startsTurn && turnStartIndex !== -1 };
}
export function prepareCompaction(pathEntries, settings) {
  const entries = Array.isArray(pathEntries) ? pathEntries : [];
  if (entries.length > 0 && entries[entries.length - 1].type === "compaction") return undefined;
  const projection = buildSessionProjection(entries);
  const projectedEntries = projection.entries || [];
  const sourceEntries = projectedEntries.map((entry) => entry.sourceEntry);
  let prevCompactionIndex = -1;
  for (let i = 0; i < projectedEntries.length; i++) {
    if (projectedEntries[i].sourceEntry.type === "compaction" && (projectedEntries[i].messages || []).length > 0) { prevCompactionIndex = i; break; }
  }
  let previousSummary;
  let boundaryStart = 0;
  if (prevCompactionIndex >= 0) {
    previousSummary = projectedEntries[prevCompactionIndex].sourceEntry.summary;
    boundaryStart = prevCompactionIndex + 1;
  }
  const boundaryEnd = projectedEntries.length;
  const tokensBefore = estimateProjectedContextTokens(projection, entries).tokens;
  const cutPoint = compactionFindProjectedCutPoint(projectedEntries, boundaryStart, boundaryEnd, settings.keepRecentTokens);
  const firstKept = projectedEntries[cutPoint.firstKeptEntryIndex];
  if (!firstKept || !firstKept.sourceEntry || !firstKept.sourceEntry.id) return undefined;
  const firstKeptEntryId = firstKept.sourceEntry.id;
  const historyEnd = cutPoint.isSplitTurn ? cutPoint.turnStartIndex : cutPoint.firstKeptEntryIndex;
  const messagesFromRange = (from, to) => projectedEntries.slice(from, to)
    .filter((entry) => entry.sourceEntry.type !== "compaction")
    .flatMap((entry) => entry.messages || [])
    .filter((message) => message.role !== "system");
  const messagesToSummarize = messagesFromRange(boundaryStart, historyEnd);
  const turnPrefixMessages = cutPoint.isSplitTurn ? messagesFromRange(cutPoint.turnStartIndex, cutPoint.firstKeptEntryIndex) : [];
  if (messagesToSummarize.length === 0 && turnPrefixMessages.length === 0) return undefined;
  const fileOps = createFileOps();
  if (prevCompactionIndex >= 0) {
    const prev = projectedEntries[prevCompactionIndex].sourceEntry;
    if (!prev.fromHook && prev.details) {
      for (const f of prev.details.readFiles || []) fileOps.read.add(f);
      for (const f of prev.details.modifiedFiles || []) fileOps.edited.add(f);
    }
  }
  for (const msg of messagesToSummarize) extractFileOpsFromMessage(msg, fileOps);
  for (const msg of turnPrefixMessages) extractFileOpsFromMessage(msg, fileOps);
  return { firstKeptEntryId, messagesToSummarize, turnPrefixMessages, isSplitTurn: cutPoint.isSplitTurn, tokensBefore, previousSummary, fileOps, settings };
}
export async function compact(preparation, model, apiKey, headers, customInstructions, signal, thinkingLevel, streamFn, env, retry, callbacks, sessionId) {
  const { firstKeptEntryId, messagesToSummarize, turnPrefixMessages, isSplitTurn, tokensBefore, previousSummary, fileOps } = preparation;
  let summary;
  let summaryUsage;
  if (isSplitTurn && turnPrefixMessages.length > 0) {
    let historyText = previousSummary || "No prior history.";
    let historyUsage;
    if (messagesToSummarize.length > 0) {
      const historyResult = await generateSummaryWithUsage(messagesToSummarize, model, undefined, apiKey, headers, signal, customInstructions, previousSummary, thinkingLevel, streamFn, env, retry, callbacks, sessionId);
      historyText = historyResult.text;
      historyUsage = historyResult.usage;
    }
    const turnPrefixResult = await generateTurnPrefixSummary(turnPrefixMessages, model, apiKey, headers, env, signal, thinkingLevel, streamFn, retry, callbacks, sessionId, customInstructions);
    summary = `${historyText}\n\n---\n\n**Turn Context (split turn):**\n\n${turnPrefixResult.text}`;
    summaryUsage = historyUsage && turnPrefixResult.usage ? { input: (historyUsage.input || 0) + (turnPrefixResult.usage.input || 0), output: (historyUsage.output || 0) + (turnPrefixResult.usage.output || 0), cacheRead: (historyUsage.cacheRead || 0) + (turnPrefixResult.usage.cacheRead || 0), cacheWrite: (historyUsage.cacheWrite || 0) + (turnPrefixResult.usage.cacheWrite || 0), totalTokens: (historyUsage.totalTokens || 0) + (turnPrefixResult.usage.totalTokens || 0) } : turnPrefixResult.usage;
  } else {
    const result = await generateSummaryWithUsage(messagesToSummarize, model, undefined, apiKey, headers, signal, customInstructions, previousSummary, thinkingLevel, streamFn, env, retry, callbacks, sessionId);
    summary = result.text;
    summaryUsage = result.usage;
  }
  const { readFiles, modifiedFiles } = computeFileLists(fileOps);
  summary += formatFileOperations(readFiles, modifiedFiles);
  if (!firstKeptEntryId) throw new Error("First kept entry has no UUID - session may need migration");
  return { summary, firstKeptEntryId, tokensBefore, usage: summaryUsage, details: { readFiles, modifiedFiles } };
}
export function collectEntriesForBranchSummary(session, oldLeafId, newLeafId) {
  if (!oldLeafId) return { entries: [], commonAncestorId: null };
  const oldPath = new Set(session.getBranch(oldLeafId).map((entry) => entry.id));
  const newLeafPath = newLeafId === null ? [] : session.getBranch(newLeafId);
  let commonAncestorId = null;
  for (let i = newLeafPath.length - 1; i >= 0; i--) {
    if (oldPath.has(newLeafPath[i].id)) { commonAncestorId = newLeafPath[i].id; break; }
  }
  const entries = [];
  let current = oldLeafId;
  while (current && current !== commonAncestorId) {
    const entry = session.findEntry ? session.findEntry(current) : session.getEntry(current);
    if (!entry) break;
    entries.push(entry);
    current = entry.parentId;
  }
  entries.reverse();
  return { entries, commonAncestorId };
}
export function prepareBranchEntries(entries, tokenBudget = 0) {
  const messages = [];
  const fileOps = createFileOps();
  let totalTokens = 0;
  const list = Array.isArray(entries) ? entries : [];
  for (const entry of list) {
    if (entry && entry.type === "branch_summary" && !entry.fromHook && entry.details) {
      for (const f of entry.details.readFiles || []) fileOps.read.add(f);
      for (const f of entry.details.modifiedFiles || []) fileOps.edited.add(f);
    }
  }
  const edits = new Map();
  for (const entry of list) if (entry && entry.type === "context_edit") edits.set(entry.targetId, entry);
  function entryMessage(entry) {
    if (!entry) return undefined;
    if (entry.type === "message") {
      if (!entry.message || entry.message.role === "toolResult") return undefined;
      const edit = edits.get(entry.id);
      if (edit) return applyContextEditMessage(entry.message, edit);
      return entry.message;
    }
    if (entry.type === "custom_message") {
      const msg = { role: "custom", customType: entry.customType, content: entry.content, display: entry.display, details: entry.details, timestamp: entry.timestamp };
      const edit = edits.get(entry.id);
      return edit ? applyContextEditMessage(msg, edit) : msg;
    }
    if (entry.type === "branch_summary") return { role: "branchSummary", summary: entry.summary, fromId: entry.fromId, timestamp: entry.timestamp };
    if (entry.type === "compaction") return { role: "compactionSummary", summary: entry.summary, tokensBefore: entry.tokensBefore, timestamp: entry.timestamp };
    return undefined;
  }
  for (let i = list.length - 1; i >= 0; i--) {
    const entry = list[i];
    const message = entryMessage(entry);
    if (!message) continue;
    extractFileOpsFromMessage(message, fileOps);
    const tokens = estimateTokens(message);
    if (tokenBudget > 0 && totalTokens + tokens > tokenBudget) {
      if ((entry.type === "compaction" || entry.type === "branch_summary") && totalTokens < tokenBudget * 0.9) {
        messages.unshift(message); totalTokens += tokens;
      }
      break;
    }
    messages.unshift(message);
    totalTokens += tokens;
  }
  return { messages, fileOps, totalTokens };
}
function applyContextEditMessage(message, edit) {
  if (!edit || !edit.replacement) return message;
  if (edit.replacement === null) return message;
  const replacement = edit.replacement;
  const content = typeof replacement.content === "string" ? [{ type: "text", text: replacement.content }] : replacement.content;
  return Object.assign({}, message, { content });
}
export async function generateBranchSummary(entries, options) {
  const opts = options || {};
  const { model, apiKey, headers, env, signal, thinkingLevel, customInstructions, replaceInstructions, reserveTokens = 16384, streamFn } = opts;
  const contextWindow = (model && model.contextWindow) || 128000;
  const { messages, fileOps } = prepareBranchEntries(entries, contextWindow - reserveTokens);
  if (messages.length === 0) return { summary: "No content to summarize" };
  const conversationText = serializeConversation(convertToLlm(messages));
  let instructions;
  if (replaceInstructions && customInstructions) instructions = customInstructions;
  else if (customInstructions) instructions = `${BRANCH_SUMMARY_PROMPT}\n\nAdditional focus: ${customInstructions}`;
  else instructions = BRANCH_SUMMARY_PROMPT;
  const promptText = `<conversation>\n${conversationText}\n</conversation>\n\n${instructions}`;
  const context = { systemPrompt: SUMMARIZATION_SYSTEM_PROMPT, messages: [{ role: "user", content: [{ type: "text", text: promptText }], timestamp: Date.now() }] };
  const requestOptions = { apiKey, headers, env, signal };
  if (model && model.reasoning && thinkingLevel && thinkingLevel !== "off") requestOptions.reasoning = thinkingLevel;
  const response = await completeSummarization(model, context, requestOptions, streamFn, opts.retry, opts.callbacks);
  if (response.stopReason === "aborted") return { aborted: true };
  const failure = getSummarizationFailure(response, "Branch summarization");
  if (failure) return { error: failure };
  if ((response.content || []).some((block) => block && block.type === "toolCall")) return { error: "Branch summarization attempted to call a tool" };
  const { readFiles, modifiedFiles } = computeFileLists(fileOps);
  let summary = BRANCH_SUMMARY_PREAMBLE + compactionContentText(response.content) + formatFileOperations(readFiles, modifiedFiles);
  return { summary: summary || "No summary generated", usage: response.usage, readFiles, modifiedFiles };
}
export class Theme {
  constructor(fgColors, bgColors, mode) { this.fgColors = fgColors || {}; this.bgColors = bgColors || {}; this.mode = mode || "truecolor"; }
  getColorMode() { return this.mode; }
  _sgr(spec, text, bg) {
    if (spec === undefined || spec === null || spec === "") return String(text);
    let color = spec;
    if (typeof color === "string" && /^#[0-9a-fA-F]{6}$/.test(color)) {
      const r = parseInt(color.slice(1, 3), 16), g = parseInt(color.slice(3, 5), 16), b = parseInt(color.slice(5, 7), 16);
      return `\x1b[${bg ? 48 : 38};2;${r};${g};${b}m${text}\x1b[${bg ? 49 : 39}m`;
    }
    return String(text);
  }
  fg(color, text) { return this._sgr(this.fgColors[color], text, false); }
  bg(color, text) { return this._sgr(this.bgColors[color], text, true); }
  bold(text) { return `\x1b[1m${text}\x1b[22m`; }
  dim(text) { return `\x1b[2m${text}\x1b[22m`; }
  italic(text) { return `\x1b[3m${text}\x1b[23m`; }
  underline(text) { return `\x1b[4m${text}\x1b[24m`; }
  inverse(text) { return `\x1b[7m${text}\x1b[27m`; }
  strikethrough(text) { return `\x1b[9m${text}\x1b[29m`; }
}
function parseFrontmatterValue(raw) {
  let value = String(raw === undefined ? "" : raw).trim();
  if (value.length >= 2 && ((value[0] === '"' && value[value.length - 1] === '"') || (value[0] === "'" && value[value.length - 1] === "'"))) {
    return value.slice(1, -1);
  }
  if (value === "true") return true;
  if (value === "false") return false;
  if (value === "null" || value === "~") return null;
  if (/^-?\d+$/.test(value)) return Number(value);
  if (/^-?\d+\.\d+$/.test(value)) return Number(value);
  if (value.startsWith("[") && value.endsWith("]")) {
    const inner = value.slice(1, -1).trim();
    if (!inner) return [];
    return inner.split(",").map((part) => parseFrontmatterValue(part));
  }
  return value;
}
export function parseFrontmatter(text) {
  const raw = String(text === undefined ? "" : text).replace(/^\uFEFF/, "").replace(/\r\n/g, "\n").replace(/\r/g, "\n");
  if (!raw.startsWith("---")) return { frontmatter: {}, body: raw };
  const endIndex = raw.indexOf("\n---", 3);
  if (endIndex === -1) return { frontmatter: {}, body: raw };
  const yaml = raw.slice(4, endIndex);
  const body = raw.slice(endIndex + 4).trim();
  const fm = {};
  let currentKey = null;
  for (const line of yaml.split("\n")) {
    if (!line.trim() || line.trim().startsWith("#")) continue;
    if (/^\s+/.test(line) && currentKey) {
      const item = line.trim();
      if (item.startsWith("- ")) {
        if (!Array.isArray(fm[currentKey])) fm[currentKey] = [];
        fm[currentKey].push(parseFrontmatterValue(item.slice(2)));
      }
      continue;
    }
    const idx = line.indexOf(":");
    if (idx <= 0) continue;
    const key = line.slice(0, idx).trim();
    const valueText = line.slice(idx + 1).trim();
    currentKey = key;
    fm[key] = valueText === "" ? {} : parseFrontmatterValue(valueText);
  }
  return { frontmatter: fm, body };
}
export function stripFrontmatter(content) { return parseFrontmatter(content).body; }
export function truncateHead(content, options) {
  const text = String(content === undefined ? "" : content);
  const maxLines = options && options.maxLines ? Number(options.maxLines) : DEFAULT_MAX_LINES;
  const lines = text.split("\n");
  const sliced = lines.slice(0, maxLines);
  return { content: sliced.join("\n"), truncated: lines.length > maxLines, lines: sliced.length, totalLines: lines.length };
}
export function truncateTail(content, options) {
  const text = String(content === undefined ? "" : content);
  const maxLines = options && options.maxLines ? Number(options.maxLines) : DEFAULT_MAX_LINES;
  const lines = text.split("\n");
  const sliced = lines.slice(Math.max(0, lines.length - maxLines));
  return { content: sliced.join("\n"), truncated: lines.length > maxLines, lines: sliced.length, totalLines: lines.length };
}
export function truncateLine(line, maxWidth) { return String(line === undefined ? "" : line).slice(0, Math.max(0, Number(maxWidth) || 0)); }
const COMPACTION_SUMMARY_PREFIX = "The conversation history before this point was compacted into the following summary:\n\n<summary>\n";
const COMPACTION_SUMMARY_SUFFIX = "\n</summary>";
const BRANCH_SUMMARY_PREFIX = "The following is a summary of a branch that this conversation came back from:\n\n<summary>\n";
const BRANCH_SUMMARY_SUFFIX = "</summary>";
function projectionBashExecutionToText(m) {
  let text = `Ran \`${m.command}\`\n`;
  if (m.output) text += `\`\`\`\n${m.output}\n\`\`\``; else text += "(no output)";
  if (m.cancelled) text += "\n\n(command cancelled)";
  else if (m.exitCode !== null && m.exitCode !== undefined && m.exitCode !== 0) text += `\n\nCommand exited with code ${m.exitCode}`;
  if (m.truncated) text += `\n\n[${m.fullOutputPath ? "Output truncated. Full output: " + m.fullOutputPath : m.fullOutputError ? "Output truncated. Could not save the full output: " + m.fullOutputError : "Output truncated"}]`;
  return text;
}
export function convertToLlm(messages) {
  if (!Array.isArray(messages)) return [];
  const out = [];
  for (const m of messages) {
    if (!m) continue;
    if (m.role === "bashExecution") {
      if (m.excludeFromContext) continue;
      out.push({ role: "user", content: [{ type: "text", text: projectionBashExecutionToText(m) }], timestamp: m.timestamp });
    } else if (m.role === "custom") {
      const content = typeof m.content === "string" ? [{ type: "text", text: m.content }] : (m.content || []);
      out.push({ role: "user", content, timestamp: m.timestamp });
    } else if (m.role === "branchSummary") {
      out.push({ role: "user", content: [{ type: "text", text: BRANCH_SUMMARY_PREFIX + m.summary + BRANCH_SUMMARY_SUFFIX }], timestamp: m.timestamp });
    } else if (m.role === "compactionSummary") {
      out.push({ role: "user", content: [{ type: "text", text: COMPACTION_SUMMARY_PREFIX + m.summary + COMPACTION_SUMMARY_SUFFIX }], timestamp: m.timestamp });
    } else if (m.role === "system" || m.role === "user" || m.role === "assistant" || m.role === "toolResult") {
      out.push(m);
    }
  }
  return out;
}
export function createEventBus() { const listeners = new Map(); return { on(type, fn) { if (!listeners.has(type)) listeners.set(type, new Set()); listeners.get(type).add(fn); return () => listeners.get(type)?.delete(fn); }, emit(type, data) { for (const fn of listeners.get(type) || []) fn(data); }, clear() { listeners.clear(); } }; }
export function isToolCallEventType(type, event) { return !!event && event.type === "tool_call" && event.toolName === type; }
export function isBashToolResult(x) { return !!x && x.toolName === "bash"; }
export function isReadToolResult(x) { return !!x && x.toolName === "read"; }
export function isEditToolResult(x) { return !!x && x.toolName === "edit"; }
export function isWriteToolResult(x) { return !!x && x.toolName === "write"; }
export function isFindToolResult(x) { return !!x && x.toolName === "find"; }
export function isGrepToolResult(x) { return !!x && x.toolName === "grep"; }
export function isLsToolResult(x) { return !!x && x.toolName === "ls"; }
export function isPowerShellToolResult(x) { return !!x && x.toolName === "powershell"; }
export class BorderedLoader extends Container {
  constructor(ui, theme, label) { super(); this.ui = ui; this.theme = theme; this.label = String(label === undefined ? "Loading..." : label); this.signal = new AbortController().signal; }
  render() { return [this.label]; }
  dispose() {}
}
export class DynamicBorder { constructor(color) { this.color = color; } render(width) { return ["─".repeat(Math.max(1, Number(width) || 80))]; } }
export class KeybindingsManager { constructor(config) { this.config = config || {}; } getKeys() { return []; } getResolvedBindings() { return {}; } matches() { return false; } static create() { return new KeybindingsManager(); } }
export class SettingsManager {
  constructor(cwd, agentDir, options) {
    this.cwd = cwd || process.cwd();
    this.agentDir = agentDir || "";
    this.options = options || {};
    this._settings = {};
    this._global = {};
    this._project = {};
    this._errors = [];
  }
  static create(cwd, agentDir, options) { return new SettingsManager(cwd, agentDir, options); }
  static inMemory(settings, options) {
    const mgr = new SettingsManager(undefined, undefined, options);
    mgr._settings = Object.assign({}, settings || {});
    return mgr;
  }
  setProjectSkillPaths(paths) { this._project = Object.assign({}, this._project, { skills: Array.isArray(paths) ? paths.slice() : [] }); }
  getGlobalSettings() { return Object.assign({ extensions: [] }, this._global); }
  getProjectSettings() { return this._project; }
  getSettings() { return this._settings; }
  getDefaultProjectTrust() { return this._settings.defaultProjectTrust; }
  isProjectTrusted() { return this.options.projectTrusted !== false; }
  setProjectTrusted(value) { this.options = Object.assign({}, this.options, { projectTrusted: !!value }); }
  getDefaultProvider() { return this._settings.defaultProvider; }
  getDefaultModel() { return this._settings.defaultModel; }
  getDefaultThinkingLevel() { return this._settings.defaultThinkingLevel; }
  getDefaultTools() { return this._settings.defaultTools; }
  getModelThinkingLevel(provider, id) {
    const map = this._settings.modelThinkingLevels || {};
    return map[String(provider) + "/" + String(id)] || map[String(provider) + ":" + String(id)];
  }
  getAllModelThinkingLevels() { return this._settings.modelThinkingLevels || {}; }
  getEnabledModels() { return Array.isArray(this._settings.enabledModels) ? this._settings.enabledModels.slice() : []; }
  getSessionDir() { return this._settings.sessionDir || this.options.sessionDir || ""; }
  _packagesFile(scope) {
    const base = scope === "project" ? nodePath.join(this.cwd || process.cwd(), CONFIG_DIR_NAME || ".pi") : this.agentDir;
    return base ? nodePath.join(base, "settings.json") : "";
  }
  _readSettingsFile(scope) {
    const file = this._packagesFile(scope);
    try {
      if (!file || !nodeFs.existsSync(file)) return {};
      const parsed = JSON.parse(String(nodeFs.readFileSync(file, "utf-8")).replace(/^\uFEFF/, ""));
      return parsed && typeof parsed === "object" && !Array.isArray(parsed) ? parsed : {};
    } catch (_) { return {}; }
  }
  _writeSettingsFile(scope, patch) {
    const file = this._packagesFile(scope);
    if (!file) return false;
    const data = Object.assign({}, this._readSettingsFile(scope), patch || {});
    const dir = nodePath.dirname(file);
    if (dir && !nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
    nodeFs.writeFileSync(file, JSON.stringify(data, null, 2) + "\n", "utf-8");
    return true;
  }
  getPackages() { return Array.isArray(this._settings.packages) ? this._settings.packages.slice() : []; }
  setPackages(packages) {
    const value = Array.isArray(packages) ? packages.slice() : [];
    this._settings = Object.assign({}, this._settings, { packages: value });
    this._global = Object.assign({}, this._global, { packages: value });
    this._writeSettingsFile("user", { packages: value });
  }
  setProjectPackages(packages) {
    if (!this.isProjectTrusted()) throw new Error("Project is not trusted; refusing to write project packages");
    const value = Array.isArray(packages) ? packages.slice() : [];
    this._project = Object.assign({}, this._project, { packages: value });
    this._writeSettingsFile("project", { packages: value });
  }
  getExtensions() { return this._global.extensions || []; }
  getSkills() { return this._global.skills || []; }
  getPrompts() { return this._global.prompts || []; }
  getThemes() { return this._global.themes || []; }
  applyOverrides(settings) { this._settings = Object.assign({}, this._settings, settings || {}); }
  async reload() { return this; }
  get(key) { return key === undefined ? this._settings : this._settings[String(key)]; }
  set(key, value) {
    if (key && typeof key === "object") { this._settings = Object.assign({}, this._settings, key); return; }
    this._settings[String(key)] = value;
  }
  setExtensionPaths(paths) { this._global = Object.assign({}, this._global, { extensions: Array.isArray(paths) ? paths.slice() : [] }); }
  addError(message) { this._errors.push(String(message)); }
  drainErrors() { return this._errors.splice(0); }
  async flush() { return undefined; }
}
export function copyToClipboard() { return Promise.resolve(false); }
export function keyText(keybinding) { return ""; }
export function keyHint(keybinding, description) { const k = keyText(keybinding); return (k ? k + " " : "") + String(description || ""); }
export function rawKeyHint(key, description) { return String(key || "") + " " + String(description || ""); }
export function getLanguageFromPath(pathname) { const ext = String(pathname || "").split(".").pop(); return ext && ext !== pathname ? ext.toLowerCase() : ""; }
export function highlightCode(code, language, theme) { return String(code === undefined ? "" : code); }
export class ProjectTrustStore {
  constructor(agentDir) {
    this.agentDir = agentDir || "";
    this.trustPath = this.agentDir ? nodePath.join(nodePath.resolve(this.agentDir), "trust.json") : "";
  }
  _normalize(cwd) {
    let resolved = nodePath.resolve(String(cwd || ""));
    try { resolved = nodeFs.realpathSync(resolved); } catch (_) {}
    return resolved;
  }
  _read() {
    if (!this.trustPath || !nodeFs.existsSync(this.trustPath)) return {};
    let parsed;
    try { parsed = JSON.parse(String(nodeFs.readFileSync(this.trustPath, "utf-8")).replace(/^\uFEFF/, "")); }
    catch (error) { throw new Error("Failed to read trust store " + this.trustPath + ": " + (error && error.message ? error.message : String(error))); }
    if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) throw new Error("Invalid trust store " + this.trustPath + ": expected an object");
    const data = {};
    for (const [key, value] of Object.entries(parsed)) {
      if (value !== true && value !== false && value !== null) throw new Error("Invalid trust store " + this.trustPath + ": value for " + JSON.stringify(key) + " must be true, false, or null");
      data[key] = value;
    }
    return data;
  }
  _write(data) {
    if (!this.trustPath) return;
    const sorted = {};
    for (const key of Object.keys(data).sort()) {
      const value = data[key];
      if (value === true || value === false || value === null) sorted[key] = value;
    }
    const dir = nodePath.dirname(this.trustPath);
    if (dir && !nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
    nodeFs.writeFileSync(this.trustPath, JSON.stringify(sorted, null, 2) + "\n", "utf-8");
  }
  get(cwd) { const entry = this.getEntry(cwd); return entry ? entry.decision : null; }
  getEntry(cwd) {
    if (!this.trustPath) return null;
    const data = this._read();
    let currentDir = this._normalize(cwd);
    for (let i = 0; i < 256; i++) {
      for (const key of Object.keys(data)) {
        if (this._normalize(key) !== currentDir) continue;
        const value = data[key];
        if (value === true || value === false) return { path: key, decision: value };
      }
      const parentDir = nodePath.dirname(currentDir);
      if (parentDir === currentDir) return null;
      currentDir = parentDir;
    }
    return null;
  }
  set(cwd, decision) { this.setMany([{ path: cwd, decision }]); }
  setMany(decisions) {
    if (!this.trustPath) return;
    const data = this._read();
    for (const update of decisions || []) {
      const key = this._normalize(update.path);
      for (const existing of Object.keys(data)) {
        if (this._normalize(existing) === key) delete data[existing];
      }
      if (update.decision !== null && update.decision !== undefined) data[key] = !!update.decision;
    }
    this._write(data);
  }
  delete(cwd) { this.set(cwd, null); }
  save() {}
}
function hostSnapshot() {
  try { return piHost.call("ext.sync", "host.snapshot", {}) || {}; } catch (_) { return {}; }
}
function normalizeModel(model) {
  const m = model && typeof model === "object" ? model : {};
  return Object.assign({}, m, {
    id: m.id !== undefined ? String(m.id) : "",
    name: m.name !== undefined ? String(m.name) : (m.id !== undefined ? String(m.id) : "unknown"),
    provider: m.provider !== undefined ? String(m.provider) : "unknown",
    type: m.type !== undefined ? String(m.type) : "chat",
    api: m.api !== undefined ? String(m.api) : "openai-completions",
    baseUrl: m.baseUrl !== undefined ? String(m.baseUrl) : "",
    reasoning: !!m.reasoning,
    input: Array.isArray(m.input) ? m.input.slice() : ["text"],
    contextWindow: Number.isFinite(Number(m.contextWindow)) ? Number(m.contextWindow) : 128000,
    maxTokens: Number.isFinite(Number(m.maxTokens)) ? Number(m.maxTokens) : 16384,
    cost: m.cost && typeof m.cost === "object" ? m.cost : { input: 0, output: 0, cacheRead: 0, cacheWrite: 0 },
  });
}
function hostModelCatalog() {
  const snap = hostSnapshot();
  const list = Array.isArray(snap.models) ? snap.models : [];
  return list.filter((m) => m && m.id).map(normalizeModel);
}
function hostAllModelCatalog() {
  const snap = hostSnapshot();
  const list = Array.isArray(snap.allModels) ? snap.allModels : (Array.isArray(snap.models) ? snap.models : []);
  return list.filter((m) => m && m.id).map(normalizeModel);
}
function callHostModelAsync(op, params) {
  return Promise.resolve().then(() => {
    if (typeof piHost === "undefined") return {};
    if (typeof piHost.callAsync === "function") return piHost.callAsync("ext.sync", op, params || {});
    if (typeof piHost.call === "function") return piHost.call("ext.sync", op, params || {});
    return {};
  });
}
function hostDefaultModel() {
  const snap = hostSnapshot();
  if (snap.model && snap.model.id) return normalizeModel(snap.model);
  const models = hostModelCatalog();
  return models.length > 0 ? models[0] : undefined;
}
function hostMessageStream(model, context, options) {
  return aiStreamSimple(model, context, options);
}
export class ModelRuntime {
  constructor(options) { this.options = options || {}; this.providers = {}; this._models = null; this._allModels = null; }
  static async create(options) { return new ModelRuntime(options || {}); }
  refresh() { this._models = null; this._allModels = null; return Promise.resolve({}); }
  _refresh() { if (!this._models) this._models = hostModelCatalog(); return this._models; }
  _refreshAll() {
    if (!this._allModels) {
      const models = hostAllModelCatalog();
      const custom = this._customProviderModels();
      const seen = new Set(models.map((m) => String(m.provider) + "/" + String(m.id) + "/" + String(m.type)));
      for (const model of custom) {
        const key = String(model.provider) + "/" + String(model.id) + "/" + String(model.type);
        if (!seen.has(key)) { seen.add(key); models.push(model); }
      }
      this._allModels = models;
    }
    return this._allModels;
  }
  getProviders() {
    const set = new Set(this._refresh().map((m) => m.provider));
    for (const id of Object.keys(this.providers)) set.add(id);
    return [...set];
  }
  getProvider(name) {
    const id = String(name || "");
    const custom = this.providers[id];
    const models = this.getModels(id);
    const base = {
      id, name: (custom && custom.name) || id,
      api: (custom && custom.api) || (models[0] && models[0].api) || "",
      baseUrl: (custom && custom.baseUrl) || (models[0] && models[0].baseUrl) || "",
      models,
      getModel: (modelId) => this.getModel(id, modelId),
      getModels: () => this.getModels(id),
      getDefaultModelId: () => (models[0] ? models[0].id : undefined),
      stream: (model, context, options) => this.stream(model, context, options),
      streamSimple: (model, context, options) => this.streamSimple(model, context, options),
      complete: (model, context, options) => this.complete(model, context, options),
      completeSimple: (model, context, options) => this.completeSimple(model, context, options),
    };
    return custom ? Object.assign({}, custom, base) : base;
  }
  _customProviderModels() {
    const out = [];
    for (const [providerId, raw] of Object.entries(this.providers)) {
      if (!raw || typeof raw !== "object") continue;
      let list = [];
      if (Array.isArray(raw.models)) list = raw.models;
      else if (raw.models && typeof raw.models === "object") list = Object.values(raw.models);
      else if (raw.modelDefinitions && typeof raw.modelDefinitions === "object") list = Object.values(raw.modelDefinitions);
      for (const entry of list) {
        if (!entry) continue;
        const id = typeof entry === "string" ? entry : (entry.id || entry.modelId);
        if (!id) continue;
        const base = typeof entry === "object" ? entry : {};
        out.push(normalizeModel(Object.assign({
          provider: providerId,
          api: raw.api,
          baseUrl: raw.baseUrl,
        }, base, { id, provider: providerId })));
      }
    }
    return out;
  }
  getModels(provider) {
    const models = this._refresh().slice();
    const seen = new Set(models.map((m) => String(m.provider) + "/" + String(m.id)));
    for (const model of this._customProviderModels()) {
      if (String(model.type || "chat") !== "chat") continue;
      const key = String(model.provider) + "/" + String(model.id);
      if (!seen.has(key)) { seen.add(key); models.push(model); }
    }
    if (provider === undefined || provider === null) return models;
    return models.filter((m) => m.provider === String(provider));
  }
  getModel(provider, id) {
    for (const model of this.getModels(provider)) {
      if (model.id === String(id)) return model;
    }
    return undefined;
  }
  getAvailable(provider) { return this.getModels(provider); }
  getAvailableSnapshot() { return this.getModels(); }
  hasConfiguredAuth(provider) {
    const id = typeof provider === "string" ? provider : (provider && provider.provider);
    const cfg = this.providers[String(id || "")];
    if (cfg && (cfg.apiKey || cfg.headers || cfg.authHeader || cfg.oauth)) return true;
    return this.getModels(id).length > 0;
  }
  getError() { return this._error; }
  getModelsOfType(type, provider) {
    const wanted = type === undefined || type === null || type === "" ? "chat" : String(type);
    let models = this._refreshAll().filter((m) => String(m.type) === wanted);
    if (wanted === "chat") {
      const known = new Map(this.getModels().map((m) => [String(m.provider) + "/" + String(m.id), m]));
      models = models.map((m) => known.get(String(m.provider) + "/" + String(m.id)) || m);
    }
    if (provider === undefined || provider === null) return models;
    return models.filter((m) => m.provider === String(provider));
  }
  async getAvailableOfType(type, provider) { return this.getModelsOfType(type, provider); }
  getModelOfType(type, provider, id) {
    for (const model of this.getModelsOfType(type, provider)) {
      if (model.id === String(id)) return model;
    }
    return undefined;
  }
  getProviderAuthStatus(provider) {
    const id = String(provider || "");
    const configured = this.hasConfiguredAuth(id);
    return { provider: id, configured, source: configured ? "host" : undefined };
  }
  getAuth(input, overrides) {
    const id = typeof input === "string" ? input : (input && input.provider);
    const cfg = this.providers[String(id || "")];
    if (cfg && (cfg.apiKey || cfg.headers || cfg.baseUrl || cfg.env)) {
      return Promise.resolve({
        auth: { apiKey: cfg.apiKey, headers: cfg.headers, baseUrl: cfg.baseUrl },
        env: cfg.env,
        source: "provider-config",
      });
    }
    return Promise.resolve(undefined);
  }
  isUsingOAuth(provider) {
    const cfg = this.providers[String(provider || "")];
    return !!(cfg && cfg.oauth);
  }
  checkAuth() { return true; }
  async login() { return true; }
  async logout() { return true; }
  registerProvider(nameOrProvider, config) {
    if (nameOrProvider && typeof nameOrProvider === "object") {
      const id = String(nameOrProvider.id || nameOrProvider.name || "");
      if (!id) throw new Error("Provider id is required");
      this.providers[id] = nameOrProvider;
      return;
    }
    const id = String(nameOrProvider || "");
    if (!id) throw new Error("Provider name is required");
    if (!config) throw new Error("Provider config is required when registering by name");
    this.providers[id] = config;
  }
  registerNativeProvider(provider) { return this.registerProvider(provider); }
  unregisterProvider(name) { delete this.providers[String(name || "")]; }
  registerVirtualModel(definition) {
    const provider = String(definition && definition.provider || "");
    const id = String(definition && definition.id || "");
    if (!provider || !id) throw new Error("Virtual model requires provider and id");
    if (!this._virtualModels) this._virtualModels = new Map();
    this._virtualModels.set(provider + "/" + id, definition);
  }
  unregisterVirtualModel(provider, id) {
    if (this._virtualModels) this._virtualModels.delete(String(provider) + "/" + String(id));
  }
  getRegisteredProviderConfig(name) { return this.providers[String(name || "")]; }
  getRegisteredNativeProvider() { return undefined; }
  getRegisteredProviderIds() { return Object.keys(this.providers); }
  async classify(model, context, options) {
    if (!model || typeof model !== "object" || typeof model.provider !== "string" || typeof model.id !== "string") {
      throw new Error("models.classify() expects a classifier model as its first argument");
    }
    const opts = options && typeof options === "object" ? options : {};
    const command = Object.assign({}, opts, {
      provider: model.provider,
      model: model.id,
      context: context && typeof context === "object" ? context : {},
    });
    try {
      const out = await callHostModelAsync("models.classify", command);
      if (out && typeof out === "object" && out.error) {
        return { api: String(model.api || ""), provider: model.provider, model: model.id, answers: {}, stopReason: "error", errorMessage: String(out.error), timestamp: Date.now() };
      }
      return out;
    } catch (error) {
      return { api: String(model.api || ""), provider: model.provider, model: model.id, answers: {}, stopReason: "error", errorMessage: error && error.message ? error.message : String(error), timestamp: Date.now() };
    }
  }
  async generateImages(model, context, options) {
    if (!model || typeof model !== "object" || typeof model.provider !== "string" || typeof model.id !== "string") {
      throw new Error("models.generateImages() expects an image model as its first argument");
    }
    const opts = options && typeof options === "object" ? options : {};
    const command = Object.assign({}, opts, { provider: model.provider, model: model.id });
    if (context && typeof context === "object") {
      if (Array.isArray(context.input)) command.input = context.input;
      else if (context.prompt !== undefined) command.prompt = context.prompt;
    }
    try {
      const out = await callHostModelAsync("models.generateImages", command);
      if (out && typeof out === "object" && out.error) {
        return { api: String(model.api || ""), provider: model.provider, model: model.id, output: [], stopReason: "error", errorMessage: String(out.error), timestamp: Date.now() };
      }
      return out;
    } catch (error) {
      return { api: String(model.api || ""), provider: model.provider, model: model.id, output: [], stopReason: "error", errorMessage: error && error.message ? error.message : String(error), timestamp: Date.now() };
    }
  }
  stream(model, context, options) { return hostMessageStream(model, context, options); }
  streamSimple(model, context, options) { return hostMessageStream(model, context, options); }
  complete(model, context, options) {
    const stream = this.stream(model, context, options);
    return stream.result();
  }
  completeSimple(model, context, options) {
    const stream = this.streamSimple(model, context, options);
    return stream.result();
  }
  dispose() { return Promise.resolve(); }
  settleCredentialWrites() { return Promise.resolve(); }
}
export function clearApiKeyCache() {}
export class CredentialSynchronizationError extends Error {
  constructor(message, operations) { super(message || "Credential synchronization failed"); this.name = "CredentialSynchronizationError"; this.operations = operations || []; }
}
export class ModelRegistry {
  constructor(runtime) {
    this.runtime = runtime && typeof runtime.getModels === "function" ? runtime : new ModelRuntime(runtime && typeof runtime === "object" ? runtime : {});
  }
  refresh(options) { return this.runtime.refresh(options); }
  getError() { return typeof this.runtime.getError === "function" ? this.runtime.getError() : undefined; }
  getAll() { return this.runtime.getModels(); }
  getAvailable() {
    if (typeof this.runtime.getAvailableSnapshot === "function") return this.runtime.getAvailableSnapshot();
    return this.runtime.getModels();
  }
  find(provider, modelId) { return this.runtime.getModel(provider, modelId); }
  findOfType(type, provider, modelId) { return this.runtime.getModelOfType(type, provider, modelId); }
  hasConfiguredAuth(model) {
    const provider = typeof model === "string" ? model : (model && model.provider);
    return typeof this.runtime.hasConfiguredAuth === "function" ? this.runtime.hasConfiguredAuth(provider) : true;
  }
  async getApiKeyAndHeaders(model) {
    const provider = model && model.provider;
    try {
      if (typeof this.runtime.getAuth === "function") {
        const resolution = await this.runtime.getAuth(model);
        if (resolution && resolution.auth) {
          return { ok: true, apiKey: resolution.auth.apiKey, headers: resolution.auth.headers, baseUrl: resolution.auth.baseUrl, env: resolution.env };
        }
      }
      return { ok: true, headers: {} };
    } catch (error) {
      const cause = error && error.cause;
      const message = cause && cause.message ? cause.message : (error && error.message ? error.message : String(error));
      return { ok: false, error: message === "authHeader requires a resolved API key" ? `No API key found for "${provider}"` : message };
    }
  }
  getProviderAuthStatus(provider) {
    if (typeof this.runtime.getProviderAuthStatus === "function") return this.runtime.getProviderAuthStatus(provider);
    return { provider, configured: true, source: "host" };
  }
  getProvider(provider) { return this.runtime.getProvider(provider); }
  stream(model, context, options) { return this.runtime.stream(model, context, options); }
  streamSimple(model, context, options) { return this.runtime.streamSimple(model, context, options); }
  complete(model, context, options) { return this.runtime.complete(model, context, options); }
  completeSimple(model, context, options) { return this.runtime.completeSimple(model, context, options); }
  getModelsOfType(type, provider) { return this.runtime.getModelsOfType(type, provider); }
  getAvailableOfType(type, provider, options) { return this.runtime.getAvailableOfType(type, provider, options); }
  getModelOfType(type, provider, modelId) { return this.runtime.getModelOfType(type, provider, modelId); }
  classify(model, context, options) { return this.runtime.classify(model, context, options); }
  generateImages(model, context, options) { return this.runtime.generateImages(model, context, options); }
  getProviderDisplayName(provider) {
    const providerObj = this.runtime.getProvider(provider);
    return providerObj && providerObj.name ? providerObj.name : provider;
  }
  getProviderAuth(provider) { return this.runtime.getAuth(provider); }
  async getApiKeyForProvider(provider) {
    try {
      const resolution = await this.runtime.getAuth(provider);
      return resolution && resolution.auth ? resolution.auth.apiKey : undefined;
    } catch (_) { return undefined; }
  }
  isUsingOAuth(model) {
    const provider = typeof model === "string" ? model : (model && model.provider);
    return typeof this.runtime.isUsingOAuth === "function" ? this.runtime.isUsingOAuth(provider) : false;
  }
  registerProvider(providerOrName, config) {
    if (typeof providerOrName === "string") {
      if (!config) throw new Error("Provider config is required when registering by name");
      if (typeof this.runtime.registerProvider === "function") this.runtime.registerProvider(providerOrName, config);
      return;
    }
    if (typeof this.runtime.registerNativeProvider === "function") this.runtime.registerNativeProvider(providerOrName);
    else this.runtime.registerProvider(providerOrName);
  }
  unregisterProvider(name) {
    if (typeof this.runtime.unregisterProvider === "function") this.runtime.unregisterProvider(name);
    else this.runtime.unregisterProvider(name);
  }
  registerVirtualModel(definition) {
    if (typeof this.runtime.registerVirtualModel === "function") this.runtime.registerVirtualModel(definition);
  }
  unregisterVirtualModel(provider, id) {
    if (typeof this.runtime.unregisterVirtualModel === "function") this.runtime.unregisterVirtualModel(provider, id);
  }
  async getAuth(input) {
    if (typeof this.runtime.getAuth === "function") return this.runtime.getAuth(input);
    return undefined;
  }
  getCompatibilityRequestConfig() { return { headers: {} }; }
}
const THINKING_LEVEL_VALUES = ["off", "minimal", "low", "medium", "high", "xhigh"];
function splitThinkingSuffixValue(text) {
  const colon = String(text).lastIndexOf(":");
  if (colon <= 0) return undefined;
  const suffix = String(text).slice(colon + 1);
  if (!THINKING_LEVEL_VALUES.includes(suffix)) return undefined;
  return { base: String(text).slice(0, colon), thinkingLevel: suffix };
}
function splitProviderPrefixValue(text, models) {
  const lower = String(text).toLowerCase();
  let best;
  for (const model of models || []) {
    const provider = String(model.provider || "");
    const prefix = provider.trim().toLowerCase();
    if (!prefix) continue;
    if (best && best.provider.length >= provider.length) continue;
    const slash = lower.indexOf("/", prefix.length);
    if (slash === -1 || lower.slice(0, slash).trim() !== prefix) continue;
    const modelText = String(text).slice(slash + 1).trim();
    if (modelText) best = { provider, modelText };
  }
  return best;
}
function globToRegExp(glob, nocase) {
  let out = "^";
  const text = String(glob);
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (c === "*") { if (text[i + 1] === "*") { out += ".*"; i++; } else out += ".*"; }
    else if (c === "?") out += ".";
    else if (c === "[") {
      const end = text.indexOf("]", i + 1);
      if (end > i) { out += "[" + text.slice(i + 1, end) + "]"; i = end; }
      else out += "\[";
    } else out += c.replace(/[.+^${}()|\\]/g, "\\$&");
  }
  out += "$";
  return new RegExp(out, nocase ? "i" : "");
}
function resolveModelRefLite(text, models, opts) {
  const options = opts || {};
  const raw = String(text || "").trim();
  if (!raw) return { status: "not-found" };
  let working = raw;
  let thinkingLevel;
  if (options.thinkingSuffix !== "none") {
    const suffix = splitThinkingSuffixValue(working);
    if (suffix) { working = suffix.base; thinkingLevel = suffix.thinkingLevel; }
  }
  const constraint = options.provider ? String(options.provider).toLowerCase() : undefined;
  let pool = constraint ? models.filter((m) => String(m.provider).toLowerCase() === constraint) : models;
  const split = splitProviderPrefixValue(working, pool);
  if (split) {
    pool = pool.filter((m) => String(m.provider).toLowerCase() === split.provider.toLowerCase());
    working = split.modelText;
  } else if (working.includes("/")) {
    const slash = working.indexOf("/");
    const provPrefix = working.slice(0, slash);
    const matchingProvider = pool.find((m) => String(m.provider).toLowerCase() === provPrefix.toLowerCase());
    if (matchingProvider) { pool = pool.filter((m) => m.provider === matchingProvider.provider); working = working.slice(slash + 1); }
  }
  const usable = typeof options.usable === "function" ? options.usable : () => true;
  const exact = pool.filter((m) => String(m.id) === working);
  const caseExact = exact.length ? exact : pool.filter((m) => String(m.id).toLowerCase() === working.toLowerCase());
  if (caseExact.length === 1) return { status: "resolved", model: caseExact[0], thinkingLevel };
  if (caseExact.length > 1) {
    const usableMatches = caseExact.filter((m) => usable(m.provider));
    if (usableMatches.length === 1) return { status: "resolved", model: usableMatches[0], thinkingLevel };
    return { status: "ambiguous", candidates: caseExact, usableCount: usableMatches.length, thinkingLevel };
  }
  if (options.fuzzy) {
    const needle = working.toLowerCase();
    const fuzzy = pool.filter((m) => (String(m.id) + " " + String(m.name || "")).toLowerCase().includes(needle));
    if (fuzzy.length === 1) return { status: "resolved", model: fuzzy[0], thinkingLevel };
    if (fuzzy.length > 1) {
      const usableMatches = fuzzy.filter((m) => usable(m.provider));
      if (usableMatches.length === 1) return { status: "resolved", model: usableMatches[0], thinkingLevel };
      return { status: "ambiguous", candidates: fuzzy, usableCount: usableMatches.length, thinkingLevel };
    }
  }
  const providerAnchor = constraint
    ? pool[0]
    : (split ? pool.find((m) => m.provider === split.provider) : models.find((m) => m.provider === (splitProviderPrefixValue(raw, models) || {}).provider));
  const targetProvider = providerAnchor ? providerAnchor.provider : (options.provider || (split ? split.provider : undefined));
  const suffix = options.thinkingSuffix === "none" ? undefined : splitThinkingSuffixValue(split ? split.modelText : raw);
  return {
    status: "not-found",
    target: targetProvider ? {
      provider: targetProvider,
      providerModels: [providerAnchor || { provider: targetProvider }, ...models.filter((m) => m.provider === targetProvider && m !== providerAnchor)],
      modelText: split ? split.modelText : raw,
      modelId: suffix ? suffix.base : (split ? split.modelText : raw),
      thinkingLevel: suffix ? suffix.thinkingLevel : undefined,
    } : undefined,
  };
}
export function resolveModelReference(request, models, usable) {
  const req = request || {};
  return resolveModelRefLite(req.text, models || [], { provider: req.provider, thinkingSuffix: req.thinkingSuffix, fuzzy: req.fuzzy !== false, usable });
}
export function resolveModelScopeFromModels(patterns, models) {
  const scopedModels = [];
  const diagnostics = [];
  const list = Array.isArray(patterns) ? patterns : [];
  const allModels = Array.isArray(models) ? models : [];
  const add = (model, thinkingLevel) => {
    if (!scopedModels.some((scoped) => scoped.model.provider === model.provider && scoped.model.id === model.id)) scopedModels.push({ model, thinkingLevel });
  };
  for (const rawPattern of list) {
    const pattern = String(rawPattern);
    if (pattern.includes("*") || pattern.includes("?") || pattern.includes("[")) {
      const suffix = splitThinkingSuffixValue(pattern);
      const globPattern = suffix ? suffix.base : pattern;
      const thinkingLevel = suffix ? suffix.thinkingLevel : undefined;
      const reFull = globToRegExp(globPattern, true);
      const matches = allModels.filter((m) => reFull.test(String(m.provider) + "/" + String(m.id)) || reFull.test(String(m.id)));
      if (matches.length === 0) diagnostics.push({ type: "warning", code: "no-match", message: `No models match pattern "${pattern}"`, pattern });
      for (const model of matches) add(model, thinkingLevel);
      continue;
    }
    const result = resolveModelRefLite(pattern, allModels, { thinkingSuffix: "lenient", fuzzy: true });
    if (result.status === "not-found") {
      diagnostics.push({ type: "warning", code: "no-match", message: `No models match pattern "${pattern}"`, pattern });
      continue;
    }
    if (result.status === "ambiguous") {
      const providers = [...new Set(result.candidates.map((m) => m.provider))].sort();
      diagnostics.push({ type: "warning", code: "ambiguous", message: `Pattern "${pattern}" matches several providers: ${providers.join(", ")}. Use provider/id to choose one.`, pattern });
      for (const model of result.candidates) add(model, result.thinkingLevel);
    } else {
      add(result.model, result.thinkingLevel);
    }
  }
  return { scopedModels, diagnostics };
}
export async function resolveModelScopeWithDiagnostics(patterns, modelRuntime, options) {
  let models = [];
  if (modelRuntime && typeof modelRuntime.getAvailable === "function") {
    try { models = await modelRuntime.getAvailable(undefined, options); } catch (_) { models = []; }
  }
  if (!Array.isArray(models) || models.length === 0) {
    if (modelRuntime && typeof modelRuntime.getModels === "function") models = modelRuntime.getModels();
    else if (modelRuntime && typeof modelRuntime.getAll === "function") models = modelRuntime.getAll();
  }
  return resolveModelScopeFromModels(patterns, models || []);
}
export function resolveCliModel(options) {
  const opts = options || {};
  const { cliProvider, cliModel, cliThinking, inlineApiKey, modelRuntime } = opts;
  if (!cliModel) return { model: undefined, warning: undefined, error: undefined };
  const models = modelRuntime && typeof modelRuntime.getModels === "function" ? [...modelRuntime.getModels()] : [];
  if (models.length === 0) return { model: undefined, warning: undefined, error: "No models available. Check your installation or add models to models.json." };
  let provider;
  if (cliProvider) {
    const match = models.find((m) => String(m.provider).toLowerCase() === String(cliProvider).toLowerCase());
    if (!match) return { model: undefined, warning: undefined, error: `Unknown provider "${cliProvider}". Use --list-models to see available providers/models.` };
    provider = match.provider;
  }
  const usable = inlineApiKey ? () => false : (providerId) => {
    if (modelRuntime && typeof modelRuntime.hasConfiguredAuth === "function") {
      try { return !!modelRuntime.hasConfiguredAuth(providerId); } catch (_) { return true; }
    }
    return true;
  };
  const result = resolveModelRefLite(cliModel, models, { provider, thinkingSuffix: "strict", fuzzy: true, usable });
  if (result.status === "resolved") {
    const model = result.model;
    const suffixThinking = result.thinkingLevel && result.thinkingLevel !== "off" && !cliThinking ? Object.assign({}, model, { reasoning: true }) : model;
    return { model: suffixThinking, thinkingLevel: result.thinkingLevel, warning: undefined, error: undefined };
  }
  if (result.status === "ambiguous") {
    const matches = result.candidates.map((m) => `${m.provider}/${m.id}`).sort().join(", ");
    const authHint = inlineApiKey ? "--api-key does not choose a provider." : (result.usableCount === 0 ? "No matching provider is authenticated." : "More than one matching provider is authenticated.");
    return { model: undefined, warning: undefined, error: `Model "${cliModel}" is ambiguous across providers: ${matches}. ${authHint} Use --provider or provider/model.` };
  }
  const target = result.target;
  if (!target) return { model: undefined, warning: undefined, error: `Model "${cliModel}" not found. Use --list-models to see available models.` };
  const modelId = cliThinking ? target.modelText : target.modelId;
  const fallbackThinking = cliThinking ? undefined : target.thinkingLevel;
  const anchor = models.find((m) => m.provider === target.provider) || {};
  let fallbackModel = normalizeModel(Object.assign({}, anchor, { provider: target.provider, id: modelId }));
  const requestedThinking = cliThinking ?? fallbackThinking;
  if (requestedThinking && requestedThinking !== "off") fallbackModel = Object.assign({}, fallbackModel, { reasoning: true });
  return {
    model: fallbackModel,
    thinkingLevel: fallbackThinking,
    warning: `Model "${modelId}" not found for provider "${target.provider}". Using custom model id.`,
    error: undefined,
  };
}
export function findExactModelReferenceMatch(modelReference, models) {
  const result = resolveModelRefLite(modelReference, models || [], { thinkingSuffix: "none", fuzzy: false });
  return result.status === "resolved" ? result.model : undefined;
}
export class ModelSelectorComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class BashExecutionComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class BranchSummaryMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class CompactionSummaryMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class SkillInvocationMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export const TOOL_SEARCH_TOOL_NAME = "tool_search";
export function createToolSearchExtension() {
  return (pi) => {
    pi.registerTool({
      name: TOOL_SEARCH_TOOL_NAME,
      label: TOOL_SEARCH_TOOL_NAME,
      description: "# Tool discovery\n\nSearches over deferred tool metadata and exposes matching tools for the next model call.",
      promptSnippet: "Search for tools that are not loaded yet and load the matches",
      parameters: {
        type: "object",
        properties: {
          query: { type: "string", description: "Search query for deferred tools." },
          limit: { type: "number", description: "Maximum number of tools to return. Defaults to 8." },
        },
        required: ["query"],
      },
      exposure: "model-only",
      defaultActive: false,
      async execute(_toolCallId, params) {
        const input = params || {};
        const query = String(input.query === undefined ? "" : input.query);
        if (!query.trim()) throw new Error("query must not be empty");
        const max = input.limit === undefined ? 8 : input.limit;
        if (!Number.isInteger(max) || max <= 0) throw new Error("limit must be a positive integer");
        const all = typeof pi.getAllTools === "function" ? pi.getAllTools() : [];
        const active = typeof pi.getActiveTools === "function" ? pi.getActiveTools() : [];
        const activeSet = new Set(active);
        const searchable = all.filter((tool) => tool && (tool.exposure === "codemode" || tool.exposure === "deferred") && !activeSet.has(tool.name));
        const terms = query.toLowerCase().split(/\s+/).filter(Boolean);
        const scored = [];
        for (const tool of searchable) {
          const haystack = (String(tool.name || "") + " " + String(tool.description || "")).toLowerCase();
          let score = 0;
          for (const term of terms) {
            if (String(tool.name || "").toLowerCase().includes(term)) score += 4;
            if (haystack.includes(term)) score += 1;
          }
          if (score > 0) scored.push({ tool, score });
        }
        scored.sort((a, b) => b.score - a.score || String(a.tool.name).localeCompare(String(b.tool.name)));
        const matches = scored.slice(0, max).map((item) => item.tool);
        if (matches.length > 0 && typeof pi.setActiveTools === "function") {
          pi.setActiveTools([...active, ...matches.map((tool) => tool.name)]);
        }
        const text = matches.length === 0
          ? "No matching tools found."
          : `Loaded ${matches.length} tool${matches.length === 1 ? "" : "s"}. They are available from your next call:\n${matches.map((tool) => `- ${tool.name}: ${String(tool.description || "").trim().split(/\r?\n/)[0]}`).join("\n")}`;
        return { content: [{ type: "text", text }], details: { loaded: matches.map((tool) => tool.name) } };
      },
    });
  };
}
function __piCodemodeShapeResult(payload, inlineBudget, title) {
  const value = payload && payload.hasValue ? payload.value : undefined;
  const logs = payload && Array.isArray(payload.logs) ? payload.logs : [];
  const toolCalls = payload && Array.isArray(payload.toolCalls) ? payload.toolCalls : [];
  let content;
  if (!payload || !payload.hasValue || value === undefined) content = logs.length ? [{ type: "text", text: logs.join("\n") }] : [{ type: "text", text: "" }];
  else if (typeof value === "string") content = [{ type: "text", text: value }];
  else if (value && typeof value === "object" && (value.type === "text" || value.type === "image")) content = [value];
  else if (Array.isArray(value) && value.length > 0 && value.every((item) => item && (item.type === "text" || item.type === "image"))) content = value;
  else content = [{ type: "text", text: (() => { try { return JSON.stringify(value, null, 2); } catch (_) { return String(value); } })() }];
  if (logs.length && payload && payload.hasValue && value !== undefined) content = [...content, { type: "text", text: logs.join("\n") }];
  let total = content.reduce((sum, item) => sum + (item && item.type === "text" ? String(item.text || "").length : 0), 0);
  let truncated = false;
  if (total > inlineBudget) {
    let budget = inlineBudget;
    content = content.map((item) => {
      if (!item || item.type !== "text") return item;
      const textValue = String(item.text || "");
      if (textValue.length <= budget) { budget -= textValue.length; return item; }
      const kept = textValue.slice(0, Math.max(0, budget));
      budget = 0;
      return { type: "text", text: kept + "\n[codemode output truncated]" };
    });
    truncated = true;
  }
  return { content, details: { toolCalls, logs, truncated, title } };
}
async function __piRunHostedCodemode(pi, input, onUpdate, inlineBudget, opts) {
  const allTools = (typeof pi.getAllTools === "function" ? pi.getAllTools() : []) || [];
  const callable = allTools.filter((tool) => tool && tool.name !== "codemode" && tool.exposure !== "hidden");
  const snapshot = typeof hostSnapshot === "function" ? hostSnapshot() : {};
  const flags = typeof pi.getFlags === "function" ? pi.getFlags() : [];
  const flagValues = {};
  for (const flag of (Array.isArray(flags) ? flags : [])) {
    if (flag && flag.name && flag.defaultValue !== undefined) flagValues[String(flag.name)] = flag.defaultValue;
  }
  const activeTools = typeof pi.getActiveTools === "function" ? pi.getActiveTools() : [];
  if (typeof onUpdate === "function") {
    try { onUpdate({ content: [{ type: "text", text: "Running codemode script..." }], details: { running: true } }); } catch (_) {}
  }
  const started = piHost.call("ext.sync", "codemode.start", {
    code: String(input.code === undefined ? "" : input.code),
    title: input.title,
    tools: callable,
    models: snapshot && snapshot.allModels ? snapshot.allModels : (snapshot && snapshot.models ? snapshot.models : []),
    activeTools: Array.isArray(activeTools) ? activeTools : [],
    flags: Array.isArray(flags) ? flags : [],
    flagValues,
    settings: typeof pi.getSettings === "function" ? pi.getSettings() : {},
    mcpServers: typeof pi.getMcpServers === "function" ? pi.getMcpServers() : [],
    commands: typeof pi.getCommands === "function" ? pi.getCommands() : [],
    cwd: typeof pi.getCwd === "function" ? pi.getCwd() : (snapshot && snapshot.cwd ? snapshot.cwd : ""),
    timeoutMs: opts && typeof opts.timeoutMs === "number" ? opts.timeoutMs : 30000,
    memoryLimitMb: opts && typeof opts.memoryLimitMb === "number" ? opts.memoryLimitMb : 256,
  }) || {};
  const jobId = started.jobId;
  if (!jobId) throw new Error("codemode: failed to start isolated worker");
  let state;
  try {
    for (;;) {
      await new Promise((resolve) => setTimeout(resolve, 10));
      state = piHost.call("ext.sync", "codemode.poll", { jobId });
      if (!state || state.done) break;
    }
  } finally {
    try { piHost.call("ext.sync", "codemode.dispose", { jobId }); } catch (_) {}
  }
  if (!state || !state.ok) throw new Error((state && state.error) || "codemode: script failed");
  return __piCodemodeShapeResult(state.result || {}, inlineBudget, input.title);
}
export function createCodemodeExtension(options) {
  const opts = options || {};
  const inlineBudget = typeof opts.inlineBudget === "number" && opts.inlineBudget > 0 ? opts.inlineBudget : 64 * 1024;
  return (pi) => {
    const storeData = new Map();
    if (pi && typeof pi === "object") {
      pi.__piCodemodeRunner = async (input, callOptions) => {
        try {
          const request = input && typeof input === "object" ? input : {};
          const code = String(request.code === undefined ? "" : request.code);
          if (!code.trim()) throw new Error("codemode: code must not be empty");
          if (typeof piHost === "undefined" || typeof piHost.call !== "function") {
            throw new Error("codemode: tool execution context is unavailable");
          }
          const result = await __piRunHostedCodemode(pi, request, undefined, inlineBudget, Object.assign({}, opts, callOptions || {}));
          return { content: result.content || [], details: result.details || {}, isError: false };
        } catch (error) {
          const message = String(error && error.message ? error.message : error);
          return { content: [{ type: "text", text: message }], details: { error: message }, isError: true };
        }
      };
    }
    pi.registerTool({
      name: "codemode",
      label: "codemode",
      description: "Execute JavaScript in the extension realm. Scripts can call other tools with await tools.<name>(args), return text(...)/image(...), use console, store/load, api, searchTools, describeTool, describeNamespace and exit().",
      promptSnippet: "Run JavaScript that composes tool calls",
      parameters: {
        type: "object",
        properties: {
          code: { type: "string", description: "JavaScript source. Top-level await and return are supported." },
          title: { type: "string", description: "Optional short title for the execution." },
        },
        required: ["code"],
      },
      exposure: "model-only",
      defaultActive: false,
      async execute(_toolCallId, params, _signal, onUpdate, ctx) {
        const input = params || {};
        const code = String(input.code === undefined ? "" : input.code);
        if (!code.trim()) throw new Error("codemode: code must not be empty");
        if (!ctx || typeof ctx.executeTool !== "function") throw new Error("codemode: tool execution context is unavailable");
        if (ctx.__piCodemodeHosted && typeof piHost !== "undefined" && typeof piHost.call === "function") {
          return await __piRunHostedCodemode(pi, input, onUpdate, inlineBudget, opts);
        }
        const allTools = (typeof pi.getAllTools === "function" ? pi.getAllTools() : []) || [];
        const callable = allTools.filter((tool) => tool && tool.name !== "codemode" && tool.exposure !== "hidden");
        const toolByName = new Map();
        for (const tool of callable) toolByName.set(String(tool.name), tool);
        const toolCalls = [];
        const logs = [];
        const snapshot = typeof hostSnapshot === "function" ? hostSnapshot() : {};
        const models = snapshot && snapshot.models ? snapshot.models : [];
        const extractText = (result) => {
          if (!result || !Array.isArray(result.content)) return "";
          return result.content.map((item) => item && item.type === "text" ? String(item.text || "") : "").filter(Boolean).join("\n");
        };
        const unwrapResult = (result) => {
          if (!result || typeof result !== "object") return result;
          if (result.isError) throw new Error(extractText(result) || "tool execution failed");
          const content = Array.isArray(result.content) ? result.content : [];
          if (content.length === 0) return result.details;
          if (content.every((item) => item && item.type === "text")) return content.map((item) => String(item.text || "")).join("\n");
          if (content.length === 1) return content[0];
          return content;
        };
        const resolveToolPath = (parts) => {
          const names = [
            parts.join("."), parts.join("__"), parts.join("_"), parts.join("-"),
            parts.join("/"), parts[parts.length - 1],
          ];
          for (const candidate of names) if (candidate && toolByName.has(candidate)) return candidate;
          const last = String(parts[parts.length - 1] || "");
          for (const name of toolByName.keys()) {
            if (name === last || name.endsWith("." + last) || name.endsWith("__" + last) || name.endsWith("_" + last)) return name;
          }
          return names[0] || last;
        };
        const executeTool = async (name, args) => {
          toolCalls.push({ name, args: args === undefined ? {} : args });
          const raw = await ctx.executeTool(name, args === undefined || args === null ? {} : args);
          return unwrapResult(raw);
        };
        const makeToolProxy = (pathParts) => {
          const call = async (args) => await executeTool(resolveToolPath(pathParts), args);
          return new Proxy(call, {
            get(target, prop) {
              if (prop in target) return target[prop];
              if (typeof prop !== "string" || prop === "then" || prop === "toJSON") return undefined;
              return makeToolProxy([...pathParts, prop]);
            },
          });
        };
        const toolsProxy = new Proxy({}, {
          get(_target, prop) {
            if (typeof prop !== "string" || prop === "then" || prop === "toJSON") return undefined;
            return makeToolProxy([prop]);
          },
        });
        const text = (value) => ({ type: "text", text: typeof value === "string" ? value : (value === undefined ? "" : JSON.stringify(value)) });
        const image = (data, mimeType) => {
          if (data && typeof data === "object" && !Array.isArray(data)) return Object.assign({ type: "image" }, data);
          return { type: "image", data: String(data === undefined ? "" : data), mimeType: mimeType || "image/png" };
        };
        const exit = (code) => {
          const value = code === undefined ? 1 : code;
          const error = new Error("codemode exited with code " + value);
          error.codemodeExit = true;
          error.exitCode = value;
          throw error;
        };
        const consoleProxy = {
          log: (...args) => { logs.push(args.map((arg) => typeof arg === "string" ? arg : (() => { try { return JSON.stringify(arg); } catch (_) { return String(arg); } })()).join(" ")); },
          info: (...args) => consoleProxy.log(...args),
          warn: (...args) => consoleProxy.log(...args),
          error: (...args) => consoleProxy.log(...args),
        };
        const store = function(key, value) {
          if (arguments.length >= 2) { storeData.set(key, value); return value; }
          return storeData.get(key);
        };
        const load = (key) => storeData.get(key);
        const searchTools = (query) => {
          const terms = String(query || "").toLowerCase().split(/\s+/).filter(Boolean);
          const scored = [];
          for (const tool of callable) {
            const haystack = (String(tool.name || "") + " " + String(tool.description || "")).toLowerCase();
            let score = 0;
            for (const term of terms) {
              if (String(tool.name || "").toLowerCase().includes(term)) score += 4;
              if (haystack.includes(term)) score += 1;
            }
            if (terms.length === 0 || score > 0) scored.push({ tool, score });
          }
          scored.sort((a, b) => b.score - a.score || String(a.tool.name).localeCompare(String(b.tool.name)));
          return scored.map((item) => item.tool);
        };
        const describeTool = (name) => toolByName.get(String(name));
        const describeNamespace = (namespace) => {
          const prefix = String(namespace || "");
          return callable.filter((tool) => String(tool.namespace || "") === prefix || String(tool.name || "").startsWith(prefix + ".") || String(tool.name || "").startsWith(prefix + "__") || String(tool.name || "").startsWith(prefix + "_"));
        };
        const AsyncFunction = Object.getPrototypeOf(async function() {}).constructor;
        const paramNames = ["tools", "text", "image", "exit", "console", "store", "load", "api", "searchTools", "describeTool", "describeNamespace", "models"];
        const body = "\"use strict\";\nconst __codemode = async () => {\n" + code + "\n};\nreturn await __codemode();";
        let fn;
        try { fn = new AsyncFunction(...paramNames, body); }
        catch (error) { throw new Error("codemode: failed to compile script: " + (error && error.message ? error.message : String(error))); }
        if (typeof onUpdate === "function") {
          try { onUpdate({ content: [{ type: "text", text: "Running codemode script..." }], details: { running: true } }); } catch (_) {}
        }
        let result;
        try {
          result = await fn(toolsProxy, text, image, exit, consoleProxy, store, load, pi, searchTools, describeTool, describeNamespace, models);
        } catch (error) {
          if (error && error.codemodeExit) throw new Error(error.message);
          throw error;
        }
        let content;
        if (result === undefined) content = logs.length ? [{ type: "text", text: logs.join("\n") }] : [{ type: "text", text: "" }];
        else if (typeof result === "string") content = [{ type: "text", text: result }];
        else if (result && typeof result === "object" && (result.type === "text" || result.type === "image")) content = [result];
        else if (Array.isArray(result) && result.length > 0 && result.every((item) => item && (item.type === "text" || item.type === "image"))) content = result;
        else content = [{ type: "text", text: (() => { try { return JSON.stringify(result, null, 2); } catch (_) { return String(result); } })() }];
        if (logs.length && result !== undefined) content = [...content, { type: "text", text: logs.join("\n") }];
        let total = content.reduce((sum, item) => sum + (item && item.type === "text" ? String(item.text || "").length : 0), 0);
        let truncated = false;
        if (total > inlineBudget) {
          let budget = inlineBudget;
          content = content.map((item) => {
            if (!item || item.type !== "text") return item;
            const value = String(item.text || "");
            if (value.length <= budget) { budget -= value.length; return item; }
            const kept = value.slice(0, Math.max(0, budget));
            budget = 0;
            return { type: "text", text: kept + "\n[codemode output truncated]" };
          });
          truncated = true;
        }
        return { content, details: { toolCalls, logs, truncated, title: input.title } };
      },
    });
    if (typeof pi.on === "function") {
      pi.on("before_agent_start", () => undefined);
    }
  };
}
function readMcpJsonFile(path, scope, serverMap, errors) {
  if (!nodeFs.existsSync(path)) return undefined;
  let parsed;
  try { parsed = JSON.parse(String(nodeFs.readFileSync(path, "utf-8")).replace(/^\uFEFF/, "")); }
  catch (error) { errors.push(`${path}: ${error && error.message ? error.message : String(error)}`); return undefined; }
  if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) { errors.push(`${path}: expected an object`); return undefined; }
  const servers = parsed.mcpServers;
  if (servers !== undefined && (typeof servers !== "object" || servers === null || Array.isArray(servers))) {
    errors.push(`${path}: expected an object with an "mcpServers" object`);
    return parsed;
  }
  for (const [name, rawConfig] of Object.entries(servers || {})) {
    if (!rawConfig || typeof rawConfig !== "object" || Array.isArray(rawConfig)) { errors.push(`${path}: invalid config for server "${name}"`); continue; }
    const existing = serverMap.get(name);
    if (scope === "project" && existing) {
      const keys = Object.keys(rawConfig);
      const isOverride = !rawConfig.command && !rawConfig.url && !rawConfig.type;
      if (isOverride) {
        const extra = keys.filter((key) => !["enabled", "exposure", "toolExposure"].includes(key));
        if (extra.length > 0) { errors.push(`${path}: server "${name}": an override can only set enabled, exposure, toolExposure`); continue; }
        serverMap.set(name, { name, config: Object.assign({}, existing.config, rawConfig), source: existing.source, scope: existing.scope, override: path });
        continue;
      }
    }
    serverMap.set(name, { name, config: rawConfig, source: path, scope });
  }
  return parsed;
}
export function loadMcpConfig(options) {
  const opts = options || {};
  const agentDir = opts.agentDir || getAgentDir() || "";
  const cwd = opts.cwd || process.cwd();
  const serverMap = new Map();
  const errors = [];
  let autoEnableCodemode;
  const globalParsed = agentDir ? readMcpJsonFile(nodePath.join(agentDir, "mcp.json"), "global", serverMap, errors) : undefined;
  if (globalParsed && typeof globalParsed.autoEnableCodemode === "boolean") autoEnableCodemode = globalParsed.autoEnableCodemode;
  let projectConfig;
  const trusted = opts.projectTrusted !== false;
  if (trusted) {
    projectConfig = nodePath.join(cwd, CONFIG_DIR_NAME, "mcp.json");
    const projectParsed = readMcpJsonFile(projectConfig, "project", serverMap, errors);
    if (projectParsed && typeof projectParsed.autoEnableCodemode === "boolean") autoEnableCodemode = projectParsed.autoEnableCodemode;
  }
  const out = { servers: [...serverMap.values()], errors };
  if (autoEnableCodemode !== undefined) out.autoEnableCodemode = autoEnableCodemode;
  if (projectConfig) out.projectConfig = projectConfig;
  return out;
}
function writeMcpServerPatch(entry, patch) {
  const file = entry && (entry.override || entry.source);
  if (!file) return false;
  let data = {};
  try {
    if (nodeFs.existsSync(file)) {
      const parsed = JSON.parse(String(nodeFs.readFileSync(file, "utf-8")).replace(/^\uFEFF/, ""));
      if (parsed && typeof parsed === "object" && !Array.isArray(parsed)) data = parsed;
    }
  } catch (_) { return false; }
  if (!data.mcpServers || typeof data.mcpServers !== "object" || Array.isArray(data.mcpServers)) data.mcpServers = {};
  const current = data.mcpServers[entry.name] && typeof data.mcpServers[entry.name] === "object" ? data.mcpServers[entry.name] : {};
  data.mcpServers[entry.name] = Object.assign({}, current, patch || {});
  const dir = nodePath.dirname(file);
  try {
    if (dir && !nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
    nodeFs.writeFileSync(file, JSON.stringify(data, null, 2) + "\n", "utf-8");
    return true;
  } catch (_) { return false; }
}
function mcpHostCall(pi, op, args) {
  try { return piHost.call("ext.sync", op, args || {}); }
  catch (error) { return { isError: true, content: [{ type: "text", text: String(error && error.message || error) }] }; }
}
export function createMcpExtension(options) {
  const opts = options || {};
  return (pi) => {
    let loaded;
    if (typeof opts.loadConfig === "function") {
      try { loaded = opts.loadConfig({ cwd: pi.getCwd ? pi.getCwd() : process.cwd() }); } catch (error) { loaded = { servers: [], errors: [String(error && error.message || error)] }; }
    }
    if (!loaded) {
      const snap = hostSnapshot();
      loaded = loadMcpConfig({
        agentDir: pi.getAgentDir ? pi.getAgentDir() : getAgentDir(),
        cwd: pi.getCwd ? pi.getCwd() : process.cwd(),
        projectTrusted: snap.projectTrusted !== false,
      });
    }
    for (const error of loaded.errors || []) {
      try { piHost.call("ext.sync", "log.error", { message: "mcp config: " + String(error) }); } catch (_) {}
    }
    const entries = loaded.servers || [];
    const findEntry = (name) => entries.find((entry) => entry && entry.name === name);
    const applyEntry = (entry) => {
      if (!entry || !entry.name || !entry.config) return;
      if (typeof pi.unregisterMcpServer === "function") { try { pi.unregisterMcpServer(entry.name); } catch (_) {} }
      const enabled = entry.config.enabled !== false;
      const exposure = entry.config.exposure || "codemode";
      if (enabled && exposure !== "hidden" && typeof pi.registerMcpServer === "function") {
        try { pi.registerMcpServer(entry.name, entry.config); } catch (_) {}
      }
    };
    for (const entry of entries) applyEntry(entry);
    const managerStatus = () => {
      const state = mcpHostCall(pi, "mcp.manager", {});
      if (state && Array.isArray(state.servers)) return state;
      return { servers: [] };
    };
    const statusFor = (name) => {
      const state = managerStatus();
      return (state.servers || []).find((item) => item && (item.name === name || item.server === name));
    };
    const formatStatus = () => {
      const state = managerStatus();
      const lines = [];
      for (const error of loaded.errors || []) lines.push("Config error: " + String(error));
      for (const entry of entries) {
        const st = statusFor(entry.name);
        const status = st ? (st.state || (st.connected ? "connected" : "disconnected")) : (entry.config.enabled === false ? "disabled" : "configured");
        const tools = st && st.toolCount !== undefined ? ` tools=${st.toolCount}` : "";
        const exposure = entry.config.exposure || "codemode";
        lines.push(`- ${entry.name} [${entry.scope || "config"}] ${status} exposure=${exposure}${tools}` + (st && st.error ? ` error=${st.error}` : ""));
      }
      return lines.length ? lines.join("\n") : "No MCP servers configured.";
    };
    const persistEntry = (entry, patch) => {
      const merged = Object.assign({}, entry.config || {}, patch || {});
      if (writeMcpServerPatch(entry, patch || {})) entry.config = merged;
      else entry.config = merged;
      applyEntry(entry);
      return formatStatus();
    };
    const resolveServer = async (name, ctx) => {
      if (name) {
        const entry = findEntry(name);
        if (!entry) throw new Error("Unknown MCP server: " + name);
        return entry;
      }
      if (entries.length === 1) return entries[0];
      if (ctx && ctx.ui && ctx.ui.select && entries.length > 1) {
        const labels = entries.map((entry) => entry.name);
        const picked = await ctx.ui.select("Select MCP server", labels);
        const idx = labels.indexOf(picked);
        if (idx >= 0) return entries[idx];
      }
      throw new Error("Please specify an MCP server name");
    };
    const openManager = async (ctx) => {
      while (true) {
        const state = managerStatus();
        const labels = entries.map((entry) => {
          const st = (state.servers || []).find((item) => item && item.name === entry.name);
          const status = st ? (st.state || (st.connected ? "connected" : "disconnected")) : (entry.config.enabled === false ? "disabled" : "configured");
          return `${entry.name} [${status}] exposure=${entry.config.exposure || "codemode"}`;
        });
        const choice = await ctx.ui.select("MCP servers", [...labels, "Done"]);
        if (!choice || choice === "Done") return;
        const idx = labels.indexOf(choice);
        if (idx < 0) continue;
        const entry = entries[idx];
        const action = await ctx.ui.select(entry.name, ["Status", "Tools", "Reconnect", "Toggle enabled", "Exposure", "Done"]);
        if (!action || action === "Done") continue;
        if (action === "Status") {
          const st = statusFor(entry.name) || {};
          await ctx.ui.notify(`${entry.name}: ${JSON.stringify(st)}`, "info");
        } else if (action === "Tools") {
          const st = statusFor(entry.name) || {};
          const names = (st.tools || []).map((tool) => typeof tool === "string" ? tool : (tool && tool.name ? tool.name : String(tool)));
          await ctx.ui.notify(names.length ? names.join("\n") : "No tools", "info");
        } else if (action === "Reconnect") {
          mcpHostCall(pi, "mcp.reconnect", { name: entry.name });
          await ctx.ui.notify("Reconnect requested for " + entry.name, "info");
        } else if (action === "Toggle enabled") {
          const nextEnabled = entry.config.enabled === false;
          persistEntry(entry, { enabled: nextEnabled });
          await ctx.ui.notify(`${entry.name} ${nextEnabled ? "enabled" : "disabled"}`, "info");
        } else if (action === "Exposure") {
          const choices = ["direct", "deferred", "codemode", "hidden"];
          const picked = await ctx.ui.select("Exposure for " + entry.name, choices);
          if (picked) persistEntry(entry, { exposure: picked });
        }
      }
    };
    if (typeof pi.registerTool === "function") {
      pi.registerTool({
        name: "list_mcp_resources",
        label: "List MCP Resources",
        description: "List resources exposed by connected MCP servers. Optionally filter by server and pass a pagination cursor.",
        exposure: "direct",
        parameters: { type: "object", properties: { server: { type: "string", description: "Optional MCP server name" }, cursor: { type: "string", description: "Pagination cursor" } } },
        async execute(toolCallId, params) {
          return mcpHostCall(pi, "mcp.resources.list", Object.assign({}, params || {}, { templates: false }));
        },
      });
      pi.registerTool({
        name: "list_mcp_resource_templates",
        label: "List MCP Resource Templates",
        description: "List resource templates exposed by connected MCP servers. Optionally filter by server and pass a pagination cursor.",
        exposure: "direct",
        parameters: { type: "object", properties: { server: { type: "string", description: "Optional MCP server name" }, cursor: { type: "string", description: "Pagination cursor" } } },
        async execute(toolCallId, params) {
          return mcpHostCall(pi, "mcp.resources.list", Object.assign({}, params || {}, { templates: true }));
        },
      });
      pi.registerTool({
        name: "read_mcp_resource",
        label: "Read MCP Resource",
        description: "Read a resource from an MCP server by server name and URI.",
        exposure: "direct",
        parameters: { type: "object", properties: { server: { type: "string", description: "MCP server name" }, uri: { type: "string", description: "Resource URI" } }, required: ["server", "uri"] },
        async execute(toolCallId, params) {
          return mcpHostCall(pi, "mcp.resources.read", params || {});
        },
      });
    }
    if (typeof pi.registerCommand === "function") {
      pi.registerCommand("mcp", {
        description: "Manage MCP servers (status, tools, reconnect, enable/disable, exposure)",
        async handler(args, ctx) {
          const tokens = String(args || "").trim().split(/\s+/).filter(Boolean);
          const sub = tokens[0] || "";
          if (!sub) {
            if (ctx && ctx.mode === "tui" && ctx.ui && ctx.ui.select) return openManager(ctx);
            return formatStatus();
          }
          if (sub === "status" || sub === "list") return formatStatus();
          if (sub === "reconnect") {
            const name = tokens[1] || (entries.length === 1 ? entries[0].name : "");
            if (name && !findEntry(name)) throw new Error("Unknown MCP server: " + name);
            mcpHostCall(pi, "mcp.reconnect", { name });
            return "MCP reconnect requested" + (name ? " for " + name : "");
          }
          if (sub === "enable" || sub === "disable") {
            const entry = await resolveServer(tokens[1], ctx);
            return persistEntry(entry, { enabled: sub === "enable" });
          }
          if (sub === "exposure") {
            const entry = await resolveServer(tokens[1], ctx);
            const value = tokens[2];
            if (!["direct", "deferred", "codemode", "hidden"].includes(value)) throw new Error("Usage: /mcp exposure <server> direct|deferred|codemode|hidden");
            return persistEntry(entry, { exposure: value });
          }
          if (sub === "tools") {
            const entry = await resolveServer(tokens[1], ctx);
            const st = statusFor(entry.name) || {};
            const names = (st.tools || []).map((tool) => typeof tool === "string" ? tool : (tool && tool.name ? tool.name : String(tool)));
            return names.length ? names.join("\n") : "No tools";
          }
          if (sub === "login" || sub === "logout") {
            return "Use `pi-cpp mcp " + sub + " [server]` in a terminal for OAuth sign-in/out.";
          }
          throw new Error("Usage: /mcp [status|tools|reconnect|enable|disable|exposure] [server]");
        },
      });
    }
  };
}
export function parseSkillBlock(text) {
  const match = /^<skill name="([^"]+)" location="([^"]+)">\n([\s\S]*?)\n<\/skill>(?:\n\n([\s\S]+))?$/.exec(String(text === undefined ? "" : text));
  if (!match) return null;
  return { name: match[1], location: match[2], content: match[3], userMessage: match[4] ? match[4].trim() : undefined };
}
export function sessionEntryToContextMessages(entry) { return projectionEntryToMessages(entry); }
export function truncateToVisualLines(content, maxLines, maxWidth) {
  const text = String(content === undefined ? "" : content);
  const lines = text.split("\n");
  const limit = Number(maxLines) || DEFAULT_MAX_LINES;
  const sliced = lines.slice(0, limit);
  return { content: sliced.join("\n"), truncated: lines.length > limit, lines: sliced.length, totalLines: lines.length };
}
function skillsEscapeXml(text) {
  return String(text === undefined ? "" : text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;").replace(/'/g, "&apos;");
}
function skillsValidateName(name) {
  const errors = [];
  if (name.length > 64) errors.push(`name exceeds 64 characters (${name.length})`);
  if (!/^[a-z0-9-]+$/.test(name)) errors.push("name contains invalid characters (must be lowercase a-z, 0-9, hyphens only)");
  if (name.startsWith("-") || name.endsWith("-")) errors.push("name must not start or end with a hyphen");
  if (name.includes("--")) errors.push("name must not contain consecutive hyphens");
  return errors;
}
function skillsValidateDescription(description) {
  const errors = [];
  if (typeof description !== "string" || description.trim() === "") errors.push("description is required");
  else if (description.length > 1024) errors.push(`description exceeds 1024 characters (${description.length})`);
  return errors;
}
function createSkillSourceInfo(filePath, baseDir, source) {
  if (source === "user") return { source: "local", scope: "user", path: filePath, baseDir };
  if (source === "project") return { source: "local", scope: "project", path: filePath, baseDir };
  if (source === "path") return { source: "local", path: filePath, baseDir };
  return { source: String(source || "local"), path: filePath, baseDir };
}
function loadSkillFile(filePath, source) {
  const diagnostics = [];
  const isDeclaredSkill = nodePath.basename(filePath) === "SKILL.md";
  let rawContent;
  try { rawContent = nodeFs.readFileSync(filePath, "utf-8"); }
  catch (error) { diagnostics.push({ type: "warning", message: error && error.message ? error.message : "failed to read skill file", path: filePath }); return { skill: null, diagnostics }; }
  let frontmatter;
  try { frontmatter = parseFrontmatter(rawContent).frontmatter || {}; }
  catch (error) {
    if (isDeclaredSkill) diagnostics.push({ type: "warning", message: error && error.message ? error.message : "failed to parse skill file", path: filePath });
    return { skill: null, diagnostics };
  }
  const description = frontmatter.description;
  const hasDescription = typeof description === "string" && description.trim() !== "";
  if (!isDeclaredSkill && !hasDescription) return { skill: null, diagnostics };
  const skillDir = nodePath.dirname(filePath);
  const parentDirName = nodePath.basename(skillDir);
  const descErrors = skillsValidateDescription(description);
  for (const error of descErrors) diagnostics.push({ type: "warning", message: error, path: filePath });
  const frontmatterName = typeof frontmatter.name === "string" ? frontmatter.name : undefined;
  const name = frontmatterName || parentDirName;
  const nameErrors = skillsValidateName(name);
  for (const error of nameErrors) diagnostics.push({ type: "warning", message: error, path: filePath });
  if (!hasDescription) return { skill: null, diagnostics };
  return {
    skill: {
      name, description, filePath, baseDir: skillDir,
      sourceInfo: createSkillSourceInfo(filePath, skillDir, source),
      disableModelInvocation: frontmatter["disable-model-invocation"] === true,
    },
    diagnostics,
  };
}
function loadSkillsFromDirInternal(dir, source, includeRootFiles) {
  const skills = [];
  const diagnostics = [];
  if (!nodeFs.existsSync(dir)) return { skills, diagnostics };
  let entries;
  try { entries = nodeFs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return { skills, diagnostics }; }
  for (const entry of entries) {
    if (entry.name !== "SKILL.md") continue;
    const fullPath = nodePath.join(dir, entry.name);
    let isFile = entry.isFile();
    if (entry.isSymbolicLink()) { try { isFile = nodeFs.statSync(fullPath).isFile(); } catch (_) { continue; } }
    if (!isFile) continue;
    const result = loadSkillFile(fullPath, source);
    if (result.skill) skills.push(result.skill);
    diagnostics.push(...result.diagnostics);
    return { skills, diagnostics };
  }
  for (const entry of entries) {
    if (entry.name.startsWith(".")) continue;
    if (entry.name === "node_modules") continue;
    const fullPath = nodePath.join(dir, entry.name);
    let isDirectory = entry.isDirectory();
    let isFile = entry.isFile();
    if (entry.isSymbolicLink()) { try { const stats = nodeFs.statSync(fullPath); isDirectory = stats.isDirectory(); isFile = stats.isFile(); } catch (_) { continue; } }
    if (isDirectory) {
      const sub = loadSkillsFromDirInternal(fullPath, source, false);
      skills.push(...sub.skills); diagnostics.push(...sub.diagnostics);
      continue;
    }
    if (!isFile || !includeRootFiles || !entry.name.endsWith(".md")) continue;
    const result = loadSkillFile(fullPath, source);
    if (result.skill) skills.push(result.skill);
    diagnostics.push(...result.diagnostics);
  }
  return { skills, diagnostics };
}
export function loadSkillsFromDir(options) {
  const opts = options || {};
  if (!opts.dir) return { skills: [], diagnostics: [] };
  return loadSkillsFromDirInternal(String(opts.dir), opts.source || "path", true);
}
export function loadSkills(options) {
  const opts = options || {};
  const resolvedCwd = nodePath.resolve(opts.cwd || process.cwd());
  const resolvedAgentDir = nodePath.resolve(opts.agentDir || getAgentDir() || resolvedCwd);
  const skillMap = new Map();
  const realPathSet = new Set();
  const allDiagnostics = [];
  const collisionDiagnostics = [];
  function addSkills(result) {
    allDiagnostics.push(...(result.diagnostics || []));
    for (const skill of result.skills || []) {
      let realPath = skill.filePath;
      try { realPath = nodeFs.realpathSync(skill.filePath); } catch (_) {}
      if (realPathSet.has(realPath)) continue;
      const existing = skillMap.get(skill.name);
      if (existing) {
        collisionDiagnostics.push({ type: "collision", message: `name "${skill.name}" collision`, path: skill.filePath, collision: { resourceType: "skill", name: skill.name, winnerPath: existing.filePath, loserPath: skill.filePath } });
      } else {
        skillMap.set(skill.name, skill);
        realPathSet.add(realPath);
      }
    }
  }
  const includeDefaults = opts.includeDefaults !== false;
  if (includeDefaults) {
    addSkills(loadSkillsFromDirInternal(nodePath.join(resolvedAgentDir, "skills"), "user", true));
    addSkills(loadSkillsFromDirInternal(nodePath.resolve(resolvedCwd, CONFIG_DIR_NAME, "skills"), "project", true));
    addSkills(loadSkillsFromDirInternal(nodePath.resolve(resolvedCwd, ".pi-cpp", "skills"), "project", true));
    let cursor = resolvedCwd;
    for (let i = 0; i < 64; i++) {
      const agentsSkills = nodePath.join(cursor, ".agents", "skills");
      if (nodeFs.existsSync(agentsSkills)) addSkills(loadSkillsFromDirInternal(agentsSkills, "project", true));
      const parent = nodePath.dirname(cursor);
      if (!parent || parent === cursor) break;
      cursor = parent;
    }
  }
  const userSkillsDir = nodePath.join(resolvedAgentDir, "skills");
  const projectSkillsDir = nodePath.resolve(resolvedCwd, CONFIG_DIR_NAME, "skills");
  function sourceFor(resolvedPath) {
    if (!includeDefaults) {
      if (resolvedPath.startsWith(userSkillsDir)) return "user";
      if (resolvedPath.startsWith(projectSkillsDir)) return "project";
    }
    return "path";
  }
  for (const rawPath of Array.isArray(opts.skillPaths) ? opts.skillPaths : []) {
    const resolvedPath = nodePath.resolve(resolvedCwd, String(rawPath).trim());
    if (!nodeFs.existsSync(resolvedPath)) {
      allDiagnostics.push({ type: "warning", message: "skill path does not exist", path: resolvedPath });
      continue;
    }
    try {
      const stats = nodeFs.statSync(resolvedPath);
      const source = sourceFor(resolvedPath);
      if (stats.isDirectory()) addSkills(loadSkillsFromDirInternal(resolvedPath, source, true));
      else if (stats.isFile() && resolvedPath.endsWith(".md")) {
        const result = loadSkillFile(resolvedPath, source);
        if (result.skill) addSkills({ skills: [result.skill], diagnostics: result.diagnostics });
        else allDiagnostics.push(...result.diagnostics);
      } else {
        allDiagnostics.push({ type: "warning", message: "skill path is not a markdown file", path: resolvedPath });
      }
    } catch (error) {
      allDiagnostics.push({ type: "warning", message: error && error.message ? error.message : "failed to read skill path", path: resolvedPath });
    }
  }
  return { skills: [...skillMap.values()], diagnostics: [...allDiagnostics, ...collisionDiagnostics] };
}
export function formatSkillsForPrompt(skills, fileReadTool = "read") {
  const visible = (Array.isArray(skills) ? skills : []).filter((skill) => skill && !skill.disableModelInvocation);
  if (visible.length === 0) return "";
  const lines = [
    "",
    "",
    "The following skills provide specialized instructions for specific tasks.",
    fileReadTool === "read" ? "Use the read tool to load a skill's file when the task matches its description."
      : fileReadTool === "bash" ? "Use bash to load a skill's file when the task matches its description."
      : "Load a skill's file when the task matches its description.",
    "Resolve relative paths against the skill's directory (parent of SKILL.md). Use absolute paths in tool calls.",
    "",
    "<available_skills>",
  ];
  for (const skill of visible) {
    lines.push("  <skill>");
    lines.push(`    <name>${skillsEscapeXml(skill.name)}</name>`);
    lines.push(`    <description>${skillsEscapeXml(skill.description)}</description>`);
    lines.push(`    <location>${skillsEscapeXml(skill.filePath)}</location>`);
    lines.push("  </skill>");
  }
  lines.push("</available_skills>");
  return lines.join("\n");
}
class McpServerRegistry {
  constructor() { this._servers = new Map(); this._listener = undefined; }
  setChangeListener(listener) { this._listener = typeof listener === "function" ? listener : undefined; }
  _notify() { if (this._listener) { try { this._listener(); } catch (_) {} } }
  list() { return [...this._servers.values()]; }
  get(name) { return this._servers.get(String(name)); }
  has(name) { return this._servers.has(String(name)); }
  register(server) {
    const entry = server || {};
    const name = String(entry.name || "");
    if (!name) throw new Error("MCP server name is required");
    const existing = this._servers.get(name);
    if (existing && existing.extensionPath !== entry.extensionPath) throw new Error(`MCP server "${name}" is already registered by extension "${existing.extensionPath}"`);
    this._servers.set(name, entry);
    this._notify();
  }
  unregister(name, extensionPath) {
    const existing = this._servers.get(String(name));
    if (!existing) return;
    if (extensionPath !== undefined && existing.extensionPath !== extensionPath) throw new Error(`MCP server "${name}" is owned by extension "${existing.extensionPath}"`);
    this._servers.delete(String(name));
    this._notify();
  }
}
export function createExtensionRuntime() {
  const notInitialized = () => { throw new Error("Extension runtime not initialized. Action methods cannot be called during extension loading."); };
  const state = {};
  const eventBusUnsubscribers = new Set();
  const runtime = {
    sendMessage: notInitialized,
    sendUserMessage: notInitialized,
    appendEntry: notInitialized,
    appendUsage: notInitialized,
    setSessionName: notInitialized,
    getSessionName: notInitialized,
    setLabel: notInitialized,
    getActiveTools: notInitialized,
    getAllTools: notInitialized,
    getSettings: notInitialized,
    setActiveTools: notInitialized,
    refreshTools: () => {},
    getCommands: notInitialized,
    setModel: () => Promise.reject(new Error("Extension runtime not initialized")),
    getThinkingLevel: notInitialized,
    setThinkingLevel: notInitialized,
    flagValues: new Map(),
    pendingProviderRegistrations: [],
    pendingNativeProviderRegistrations: [],
    mcpServers: new McpServerRegistry(),
    pendingNamespaces: new Map(),
    pendingVirtualModelRegistrations: [],
    createContext: notInitialized,
    assertActive: () => {
      if (state.staleMessage) throw new Error(state.staleMessage);
    },
    invalidate: (message) => {
      if (state.staleMessage) return;
      state.staleMessage = message || "This extension ctx is stale after session replacement or reload. Do not use a captured pi or command ctx after ctx.newSession(), ctx.fork(), ctx.switchSession(), or ctx.reload(). For newSession, fork, and switchSession, move post-replacement work into withSession and use the ctx passed to withSession. For reload, do not use the old ctx after await ctx.reload().";
      for (const unsubscribe of eventBusUnsubscribers) { try { unsubscribe(); } catch (_) {} }
      eventBusUnsubscribers.clear();
    },
    trackEventBusSubscription: (unsubscribe) => {
      let active = true;
      const tracked = () => {
        if (!active) return;
        active = false;
        eventBusUnsubscribers.delete(tracked);
        try { unsubscribe(); } catch (_) {}
      };
      eventBusUnsubscribers.add(tracked);
      return tracked;
    },
    reportError: () => {},
    registerProvider: (name, config, extensionPath) => {
      runtime.pendingProviderRegistrations.push({ name, config, extensionPath: extensionPath || "<unknown>" });
    },
    registerNativeProvider: (provider, extensionPath) => {
      runtime.pendingNativeProviderRegistrations.push({ provider, extensionPath: extensionPath || "<unknown>" });
    },
    unregisterProvider: (name) => {
      runtime.pendingProviderRegistrations = runtime.pendingProviderRegistrations.filter((r) => r.name !== name);
      runtime.pendingNativeProviderRegistrations = runtime.pendingNativeProviderRegistrations.filter((r) => r.provider && r.provider.id !== name);
    },
    registerVirtualModel: (definition, extensionPath) => {
      runtime.pendingVirtualModelRegistrations.push({ definition, extensionPath: extensionPath || "<unknown>" });
    },
    unregisterVirtualModel: (provider, id) => {
      runtime.pendingVirtualModelRegistrations = runtime.pendingVirtualModelRegistrations.filter(({ definition }) => !(definition && definition.provider === provider && definition.id === id));
    },
  };
  return runtime;
}
const DEFAULT_MARKDOWN_MESSAGE_TYPES = ["user", "assistant", "assistant-thinking"];
function createExtensionObject(extensionPath, resolvedPath) {
  return {
    path: extensionPath,
    resolvedPath,
    sourceInfo: { source: "local", path: extensionPath, baseDir: nodePath.dirname(resolvedPath) },
    handlers: new Map(),
    tools: new Map(),
    messageRenderers: new Map(),
    toolRenderers: [],
    entryRenderers: new Map(),
    commands: new Map(),
    flags: new Map(),
    shortcuts: new Map(),
  };
}
function createExtensionAPILocal(extension, runtime, cwd, eventBus) {
  const pendingFlagValues = new Map();
  const pendingRuntimeChanges = [];
  const loadingUnsubscribers = [];
  let state = "loading";
  const assertActive = () => {
    if (state === "failed") throw new Error(`Extension "${extension.path}" failed to load and its API is no longer active.`);
    runtime.assertActive();
  };
  const applyRuntimeChange = (change) => {
    if (state === "loading") pendingRuntimeChanges.push(change);
    else change();
  };
  const clearPending = () => {
    pendingFlagValues.clear();
    pendingRuntimeChanges.length = 0;
    loadingUnsubscribers.length = 0;
  };
  const api = {
    on(event, handler) {
      assertActive();
      const list = extension.handlers.get(String(event)) || [];
      const wrapped = (...args) => handler(...args);
      list.push(wrapped);
      extension.handlers.set(String(event), list);
      return () => {
        const handlers = extension.handlers.get(String(event));
        if (!handlers) return;
        const idx = handlers.indexOf(wrapped);
        if (idx >= 0) handlers.splice(idx, 1);
        if (handlers.length === 0) extension.handlers.delete(String(event));
      };
    },
    registerTool(tool) {
      assertActive();
      if (!tool || typeof tool.parameters !== "object" || tool.parameters === null || Array.isArray(tool.parameters)) {
        throw new Error(`Tool "${tool && tool.name}" registered by extension "${extension.path}" must define an object parameter schema.`);
      }
      extension.tools.set(String(tool.name), { definition: tool, sourceInfo: extension.sourceInfo });
      runtime.refreshTools();
    },
    registerCommand(name, options) {
      assertActive();
      if (typeof name !== "string" || name.length === 0) throw new Error(`Command registered by extension "${extension.path}" must have a non-empty string name. Use pi.registerCommand("name", { description, handler }).`);
      if (!options || typeof options.handler !== "function") throw new Error(`Command "/${name}" registered by extension "${extension.path}" must define handler().`);
      extension.commands.set(name, Object.assign({ name, sourceInfo: extension.sourceInfo }, options));
    },
    registerShortcut(shortcut, options) {
      assertActive();
      extension.shortcuts.set(shortcut, Object.assign({ shortcut, extensionPath: extension.path }, options || {}));
    },
    registerFlag(name, options) {
      assertActive();
      const opts = options || {};
      if (opts.default !== undefined && typeof opts.default !== opts.type) throw new Error(`Invalid default for flag "${name}": expected ${opts.type}, got ${typeof opts.default}.`);
      extension.flags.set(name, Object.assign({ name, extensionPath: extension.path }, opts));
      if (opts.default !== undefined && !runtime.flagValues.has(name)) {
        if (state === "loading") { if (!pendingFlagValues.has(name)) pendingFlagValues.set(name, opts.default); }
        else runtime.flagValues.set(name, opts.default);
      }
    },
    registerMessageRenderer(customType, renderer) { assertActive(); extension.messageRenderers.set(customType, renderer); },
    registerMarkdownTransformer(transformer, options) {
      assertActive();
      extension.markdownTransformer = { transformer, messageTypes: new Set((options && options.messageTypes) || DEFAULT_MARKDOWN_MESSAGE_TYPES) };
    },
    registerEntryRenderer(customType, renderer) { assertActive(); extension.entryRenderers.set(customType, renderer); },
    registerToolRenderer(resolver) { assertActive(); extension.toolRenderers.push(resolver); },
    getFlag(name) {
      assertActive();
      if (!extension.flags.has(name)) return undefined;
      if (runtime.flagValues.has(name)) return runtime.flagValues.get(name);
      return pendingFlagValues.get(name);
    },
    sendMessage(message, options) { assertActive(); return runtime.sendMessage(message, options); },
    sendUserMessage(content, options) { assertActive(); return runtime.sendUserMessage(content, options); },
    appendEntry(customType, data) { assertActive(); return runtime.appendEntry(customType, data); },
    appendUsage(record) { assertActive(); return runtime.appendUsage(record); },
    setSessionName(name) { assertActive(); return runtime.setSessionName(name); },
    getSessionName() { assertActive(); return runtime.getSessionName(); },
    setLabel(entryId, label) { assertActive(); return runtime.setLabel(entryId, label); },
    async exec(command, args, options) {
      assertActive();
      const opts = options || {};
      const result = nodeChildProcess.spawnSync(command, Array.isArray(args) ? args : [], {
        cwd: opts.cwd || cwd, env: opts.env, timeout: opts.timeout, encoding: "utf8",
      });
      return {
        code: result.status === null || result.status === undefined ? 1 : result.status,
        stdout: typeof result.stdout === "string" ? result.stdout : "",
        stderr: typeof result.stderr === "string" ? result.stderr : (result.error ? String(result.error.message || result.error) : ""),
        killed: false,
      };
    },
    getActiveTools() { assertActive(); return runtime.getActiveTools(); },
    getAllTools() { assertActive(); return runtime.getAllTools(); },
    registerPendingNamespace(namespace, ready) {
      assertActive();
      const entry = { namespace, ready: Promise.resolve(ready).then(() => undefined, () => undefined) };
      runtime.pendingNamespaces.set(namespace.name, entry);
      const end = () => { if (runtime.pendingNamespaces.get(namespace.name) === entry) runtime.pendingNamespaces.delete(namespace.name); };
      entry.ready.then(end, end);
    },
    getPendingNamespaces() { assertActive(); return [...runtime.pendingNamespaces.values()]; },
    getSettings() { assertActive(); return runtime.getSettings(); },
    setActiveTools(names) { assertActive(); return runtime.setActiveTools(names); },
    getCommands() { assertActive(); return runtime.getCommands(); },
    setModel(model) { assertActive(); return runtime.setModel(model); },
    getThinkingLevel() { assertActive(); return runtime.getThinkingLevel(); },
    setThinkingLevel(level) { assertActive(); return runtime.setThinkingLevel(level); },
    registerProvider(providerOrName, config) {
      assertActive();
      if (typeof providerOrName === "string") {
        if (!config) throw new Error("Provider config is required when registering by name");
        applyRuntimeChange(() => runtime.registerProvider(providerOrName, config, extension.path));
      } else {
        applyRuntimeChange(() => runtime.registerNativeProvider(providerOrName, extension.path));
      }
    },
    unregisterProvider(name) { assertActive(); applyRuntimeChange(() => runtime.unregisterProvider(name, extension.path)); },
    registerMcpServer(name, config) {
      assertActive();
      if (!name || typeof name !== "string") throw new Error(`Invalid MCP server registered by extension "${extension.path}": name is required`);
      if (!config || typeof config !== "object" || Array.isArray(config) || (!config.command && !config.url)) throw new Error(`Invalid MCP server registered by extension "${extension.path}": expected command or url`);
      const owner = runtime.mcpServers.get(name);
      if (owner && owner.extensionPath !== extension.path) throw new Error(`MCP server "${name}" is already registered by extension "${owner.extensionPath}"`);
      const server = { name, config: structuredClone(config), extensionPath: extension.path };
      applyRuntimeChange(() => runtime.mcpServers.register(server));
    },
    unregisterMcpServer(name) { assertActive(); applyRuntimeChange(() => runtime.mcpServers.unregister(name, extension.path)); },
    getMcpServers() { assertActive(); return runtime.mcpServers.list(); },
    registerVirtualModel(model) {
      assertActive();
      const def = Object.assign({}, model, { route: (request) => model.route(request, runtime.createContext()) });
      applyRuntimeChange(() => runtime.registerVirtualModel(def, extension.path));
    },
    unregisterVirtualModel(provider, id) { assertActive(); applyRuntimeChange(() => runtime.unregisterVirtualModel(provider, id)); },
    events: {
      emit(channel, data) { assertActive(); eventBus.emit(channel, data); },
      on(channel, handler) {
        assertActive();
        const reporting = async (data) => {
          try { await handler(data); }
          catch (error) {
            runtime.reportError({ extensionPath: extension.path, event: "events:" + String(channel), error: error && error.message ? error.message : String(error), stack: error && error.stack });
          }
        };
        const unsubscribe = runtime.trackEventBusSubscription(eventBus.on(channel, reporting));
        if (state === "loading") loadingUnsubscribers.push(unsubscribe);
        return unsubscribe;
      },
    },
  };
  return {
    api,
    commit() {
      if (state !== "loading") return;
      runtime.assertActive();
      for (const [name, value] of pendingFlagValues) { if (!runtime.flagValues.has(name)) runtime.flagValues.set(name, value); }
      for (const apply of pendingRuntimeChanges) apply();
      state = "active";
      clearPending();
    },
    discard() {
      if (state !== "loading") return;
      state = "failed";
      for (const unsubscribe of loadingUnsubscribers) { try { unsubscribe(); } catch (_) {} }
      clearPending();
    },
  };
}
async function initializeExtensionLocal(factory, extensionPath, resolvedPath, cwd, eventBus, runtime) {
  const extension = createExtensionObject(extensionPath, resolvedPath);
  const load = createExtensionAPILocal(extension, runtime, cwd, eventBus);
  try {
    await factory(load.api);
    load.commit();
  } catch (error) {
    load.discard();
    throw error;
  }
  return extension;
}
export async function loadExtensionFromFactory(factory, cwd, eventBus, runtime, extensionPath = "<inline>") {
  return initializeExtensionLocal(factory, extensionPath, extensionPath, nodePath.resolve(cwd || process.cwd()), eventBus || createEventBus(), runtime || createExtensionRuntime());
}
let piExtLoadSeq = 0;
async function importExtensionModuleLocal(extensionPath) {
  const absolute = nodePath.resolve(extensionPath);
  const versions = typeof process !== "undefined" && process.versions ? process.versions : {};
  const isQuickJSHost = !!(versions["pi-cpp"] || (versions.node && String(versions.node).includes("pi-cpp")));
  const specifier = isQuickJSHost ? absolute : nodeUrl.pathToFileURL(absolute).href + "?pi_ext=" + (++piExtLoadSeq);
  const mod = await import(specifier);
  if (mod && mod.default !== undefined) return mod.default;
  if (mod && typeof mod.factory === "function") return mod.factory;
  return undefined;
}
async function loadExtensionsInternal(paths, cwd, eventBus, runtime) {
  const extensions = [];
  const errors = [];
  const warnings = [];
  const resolvedEventBus = eventBus || createEventBus();
  const resolvedRuntime = runtime || createExtensionRuntime();
  for (const extPath of paths || []) {
    const resolvedPath = nodePath.resolve(cwd || process.cwd(), String(extPath));
    try {
      const factory = await importExtensionModuleLocal(resolvedPath);
      if (typeof factory !== "function") {
        errors.push({ path: extPath, error: `Extension does not export a valid factory function: ${extPath}` });
        continue;
      }
      const extension = await initializeExtensionLocal(factory, String(extPath), resolvedPath, nodePath.resolve(cwd || process.cwd()), resolvedEventBus, resolvedRuntime);
      extensions.push(extension);
    } catch (error) {
      const message = error && error.message ? error.message : String(error);
      errors.push({ path: extPath, error: `Failed to load extension: ${message}` });
    }
  }
  return { extensions, errors, warnings, runtime: resolvedRuntime };
}
export async function loadExtensions(paths, cwd, eventBus, runtime) {
  return loadExtensionsInternal(paths, cwd, eventBus, runtime);
}
export async function loadExtensionsCached(paths, cwd, eventBus, runtime) {
  return loadExtensionsInternal(paths, cwd, eventBus, runtime);
}
function resolveExtensionEntriesLocal(dir) {
  const packageJsonPath = nodePath.join(dir, "package.json");
  if (nodeFs.existsSync(packageJsonPath)) {
    try {
      const pkg = JSON.parse(String(nodeFs.readFileSync(packageJsonPath, "utf-8")).replace(/^\uFEFF/, ""));
      const manifest = pkg && typeof pkg === "object" ? pkg.pi : undefined;
      if (manifest && Array.isArray(manifest.extensions) && manifest.extensions.length > 0) {
        const entries = [];
        for (const extPath of manifest.extensions) {
          const resolvedExtPath = nodePath.resolve(dir, String(extPath));
          if (nodeFs.existsSync(resolvedExtPath)) entries.push(resolvedExtPath);
        }
        if (entries.length > 0) return entries;
      }
    } catch (_) {}
  }
  const indexTs = nodePath.join(dir, "index.ts");
  const indexJs = nodePath.join(dir, "index.js");
  if (nodeFs.existsSync(indexTs)) return [indexTs];
  if (nodeFs.existsSync(indexJs)) return [indexJs];
  return null;
}
function discoverExtensionsInDirLocal(dir) {
  if (!dir || !nodeFs.existsSync(dir)) return [];
  const discovered = [];
  let entries;
  try { entries = nodeFs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return []; }
  for (const entry of entries) {
    const entryPath = nodePath.join(dir, entry.name);
    let isFile = entry.isFile();
    let isDirectory = entry.isDirectory();
    let isSymbolicLink = entry.isSymbolicLink();
    if (isSymbolicLink) { try { const st = nodeFs.statSync(entryPath); isFile = st.isFile(); isDirectory = st.isDirectory(); } catch (_) { continue; } }
    if ((isFile || isSymbolicLink) && (entry.name.endsWith(".ts") || entry.name.endsWith(".js"))) {
      discovered.push(entryPath);
      continue;
    }
    if (isDirectory || isSymbolicLink) {
      const subEntries = resolveExtensionEntriesLocal(entryPath);
      if (subEntries) discovered.push(...subEntries);
    }
  }
  return discovered;
}
export async function discoverAndLoadExtensions(configuredPaths, cwd, agentDir = getAgentDir(), eventBus) {
  const resolvedCwd = nodePath.resolve(cwd || process.cwd());
  const resolvedAgentDir = nodePath.resolve(agentDir || getAgentDir() || resolvedCwd);
  const allPaths = [];
  const seen = new Set();
  const addPaths = (paths) => {
    for (const p of paths) {
      const key = nodePath.resolve(p);
      if (!seen.has(key)) { seen.add(key); allPaths.push(key); }
    }
  };
  addPaths(discoverExtensionsInDirLocal(nodePath.join(resolvedCwd, CONFIG_DIR_NAME, "extensions")));
  addPaths(discoverExtensionsInDirLocal(nodePath.join(resolvedCwd, ".pi-cpp", "extensions")));
  addPaths(discoverExtensionsInDirLocal(nodePath.join(resolvedAgentDir, "extensions")));
  for (const p of Array.isArray(configuredPaths) ? configuredPaths : []) {
    const resolved = nodePath.resolve(resolvedCwd, String(p));
    try {
      if (nodeFs.existsSync(resolved) && nodeFs.statSync(resolved).isDirectory()) {
        const entries = resolveExtensionEntriesLocal(resolved);
        if (entries) { addPaths(entries); continue; }
        addPaths(discoverExtensionsInDirLocal(resolved));
        continue;
      }
    } catch (_) {}
    addPaths([resolved]);
  }
  return loadExtensionsInternal(allPaths, resolvedCwd, eventBus);
}
export function wrapRegisteredTool(registeredTool, runner) {
  const definition = registeredTool && registeredTool.definition ? registeredTool.definition : registeredTool;
  if (!definition || typeof definition !== "object") throw new TypeError("wrapRegisteredTool expects a registered tool");
  return wrapToolDefinition(definition, (toolCallId, signal) => runner.createToolContext(toolCallId, signal));
}
export function wrapRegisteredTools(registeredTools, runner) {
  return (registeredTools || []).map((tool) => wrapRegisteredTool(tool, runner));
}
const noOpUIContext = {
  notify() {}, setStatus() {}, setWidget() {}, setFooter() {}, setHeader() {},
  setWorkingMessage() {}, setWorkingVisible() {}, setWorkingIndicator() {},
  setHiddenThinkingLabel() {}, onTerminalInput() { return () => {}; },
  custom() { return Promise.resolve(undefined); }, setEditorText() {}, getEditorText() { return ""; },
  pasteToEditor() {}, addAutocompleteProvider() {}, setAutocompleteProvider() {},
  requestRender() {}, theme: undefined,
};
function snapshotEventHandlersLocal(extensions, eventType) {
  const out = [];
  for (const ext of extensions) {
    const handlers = ext.handlers && ext.handlers.get ? ext.handlers.get(eventType) : undefined;
    if (handlers && handlers.length > 0) out.push({ ext, handlers: handlers.slice() });
  }
  return out;
}
export class ExtensionRunner {
  constructor(extensions, runtime, cwd, sessionManager, modelRegistry) {
    this.extensions = Array.isArray(extensions) ? extensions : [];
    this.runtime = runtime || createExtensionRuntime();
    this.cwd = cwd || process.cwd();
    this.sessionManager = sessionManager;
    this.modelRegistry = modelRegistry;
    this.uiContext = noOpUIContext;
    this.mode = "print";
    this.errorListeners = new Set();
    this.getModelFn = () => (this.sessionManager && this.sessionManager.model) || undefined;
    this.getScopedModelsFn = () => [];
    this.isIdleFn = () => true;
    this.isProjectTrustedFn = () => true;
    this.getSignalFn = () => undefined;
    this.waitForIdleFn = async () => {};
    this.abortFn = () => {};
    this.hasPendingMessagesFn = () => false;
    this.getContextUsageFn = () => undefined;
    this.compactFn = () => {};
    this.getSystemPromptFn = () => "";
    this.getSystemPromptOptionsFn = () => ({ cwd: this.cwd });
    this.executeToolFn = undefined;
    this.getCallableToolsFn = () => [];
    this.newSessionHandler = async () => ({ cancelled: false });
    this.forkHandler = async () => ({ cancelled: false });
    this.navigateTreeHandler = async () => ({ cancelled: false });
    this.switchSessionHandler = async () => ({ cancelled: false });
    this.reloadHandler = async () => {};
    this.shutdownHandler = () => {};
    this.shortcutDiagnostics = [];
    this.commandDiagnostics = [];
    this.staleMessage = undefined;
    this.reportedMcpServers = new Set();
    this.runtime.reportError = (error) => { if (!this.staleMessage) this.emitError(error); };
  }
  bindCore(actions, contextActions, providerActions) {
    const act = actions || {};
    for (const key of ["sendMessage","sendUserMessage","appendEntry","appendUsage","setSessionName","getSessionName","setLabel","getActiveTools","getAllTools","getSettings","setActiveTools","refreshTools","getCommands","setModel","getThinkingLevel","setThinkingLevel"]) {
      if (typeof act[key] === "function") this.runtime[key] = act[key];
    }
    this.runtime.createContext = () => this.createContext();
    const ctx = contextActions || {};
    if (typeof ctx.getModel === "function") this.getModelFn = ctx.getModel;
    if (typeof ctx.getScopedModels === "function") this.getScopedModelsFn = ctx.getScopedModels;
    if (typeof ctx.isIdle === "function") this.isIdleFn = ctx.isIdle;
    if (typeof ctx.isProjectTrusted === "function") this.isProjectTrustedFn = ctx.isProjectTrusted;
    if (typeof ctx.getSignal === "function") this.getSignalFn = ctx.getSignal;
    if (typeof ctx.abort === "function") this.abortFn = ctx.abort;
    if (typeof ctx.hasPendingMessages === "function") this.hasPendingMessagesFn = ctx.hasPendingMessages;
    if (typeof ctx.shutdown === "function") this.shutdownHandler = ctx.shutdown;
    if (typeof ctx.getContextUsage === "function") this.getContextUsageFn = ctx.getContextUsage;
    if (typeof ctx.compact === "function") this.compactFn = ctx.compact;
    if (typeof ctx.getSystemPrompt === "function") this.getSystemPromptFn = ctx.getSystemPrompt;
    if (typeof ctx.getSystemPromptOptions === "function") this.getSystemPromptOptionsFn = ctx.getSystemPromptOptions;
    this.executeToolFn = typeof ctx.executeTool === "function" ? ctx.executeTool : undefined;
    if (typeof ctx.getCallableTools === "function") this.getCallableToolsFn = ctx.getCallableTools;
    if (this.runtime.mcpServers && typeof this.runtime.mcpServers.setChangeListener === "function") {
      this.runtime.mcpServers.setChangeListener(() => {
        this.emit({ type: "mcp_servers_change", servers: this.runtime.mcpServers.list() }).catch(() => {});
        this.reportUnhandledMcpServers();
      });
    }
    const flushProviders = (name, config, extensionPath) => {
      try {
        if (providerActions && typeof providerActions.registerProvider === "function") providerActions.registerProvider(name, config);
        else if (this.modelRegistry && typeof this.modelRegistry.registerProvider === "function") this.modelRegistry.registerProvider(name, config);
      } catch (error) {
        this.emitError({ extensionPath: extensionPath || "<unknown>", event: "register_provider", error: error && error.message ? error.message : String(error) });
      }
    };
    for (const reg of this.runtime.pendingProviderRegistrations || []) flushProviders(reg.name, reg.config, reg.extensionPath);
    this.runtime.pendingProviderRegistrations = [];
    for (const reg of this.runtime.pendingNativeProviderRegistrations || []) {
      try {
        if (providerActions && typeof providerActions.registerNativeProvider === "function") providerActions.registerNativeProvider(reg.provider);
        else if (this.modelRegistry && typeof this.modelRegistry.registerProvider === "function") this.modelRegistry.registerProvider(reg.provider);
      } catch (error) {
        this.emitError({ extensionPath: reg.extensionPath || "<unknown>", event: "register_provider", error: error && error.message ? error.message : String(error) });
      }
    }
    this.runtime.pendingNativeProviderRegistrations = [];
    const registerVirtual = (definition, extensionPath) => {
      try {
        if (providerActions && typeof providerActions.registerVirtualModel === "function") providerActions.registerVirtualModel(definition);
        else if (this.modelRegistry && typeof this.modelRegistry.registerVirtualModel === "function") this.modelRegistry.registerVirtualModel(definition);
      } catch (error) {
        this.emitError({ extensionPath: extensionPath || "<unknown>", event: "register_virtual_model", error: error && error.message ? error.message : String(error) });
      }
    };
    for (const reg of this.runtime.pendingVirtualModelRegistrations || []) registerVirtual(reg.definition, reg.extensionPath);
    this.runtime.pendingVirtualModelRegistrations = [];
    this.runtime.registerProvider = (name, config, extensionPath) => {
      if (providerActions && typeof providerActions.registerProvider === "function") providerActions.registerProvider(name, config);
      else if (this.modelRegistry && typeof this.modelRegistry.registerProvider === "function") this.modelRegistry.registerProvider(name, config);
      else this.runtime.pendingProviderRegistrations.push({ name, config, extensionPath: extensionPath || "<unknown>" });
    };
    this.runtime.registerNativeProvider = (provider, extensionPath) => {
      if (providerActions && typeof providerActions.registerNativeProvider === "function") providerActions.registerNativeProvider(provider);
      else if (this.modelRegistry && typeof this.modelRegistry.registerProvider === "function") this.modelRegistry.registerProvider(provider);
      else this.runtime.pendingNativeProviderRegistrations.push({ provider, extensionPath: extensionPath || "<unknown>" });
    };
    this.runtime.unregisterProvider = (name) => {
      if (providerActions && typeof providerActions.unregisterProvider === "function") providerActions.unregisterProvider(name);
      else if (this.modelRegistry && typeof this.modelRegistry.unregisterProvider === "function") this.modelRegistry.unregisterProvider(name);
    };
    this.runtime.registerVirtualModel = (definition, extensionPath) => registerVirtual(definition, extensionPath);
    this.runtime.unregisterVirtualModel = (provider, id) => {
      if (providerActions && typeof providerActions.unregisterVirtualModel === "function") providerActions.unregisterVirtualModel(provider, id);
      else if (this.modelRegistry && typeof this.modelRegistry.unregisterVirtualModel === "function") this.modelRegistry.unregisterVirtualModel(provider, id);
    };
  }
  bindCommandContext(actions) {
    if (!actions) return;
    if (typeof actions.waitForIdle === "function") this.waitForIdleFn = actions.waitForIdle;
    if (typeof actions.newSession === "function") this.newSessionHandler = actions.newSession;
    if (typeof actions.fork === "function") this.forkHandler = actions.fork;
    if (typeof actions.navigateTree === "function") this.navigateTreeHandler = actions.navigateTree;
    if (typeof actions.switchSession === "function") this.switchSessionHandler = actions.switchSession;
    if (typeof actions.reload === "function") this.reloadHandler = actions.reload;
  }
  setUIContext(uiContext, mode = "print") { this.uiContext = uiContext || noOpUIContext; this.mode = mode || "print"; }
  getUIContext() { return this.uiContext; }
  hasUI() { return this.uiContext !== noOpUIContext; }
  getExtensionPaths() { return this.extensions.map((e) => e.path); }
  getAllRegisteredTools() {
    const byName = new Map();
    for (const ext of this.extensions) for (const tool of ext.tools.values()) {
      if (tool && tool.definition && !byName.has(tool.definition.name)) byName.set(tool.definition.name, tool);
    }
    return [...byName.values()];
  }
  getToolDefinition(toolName) {
    for (const ext of this.extensions) { const tool = ext.tools.get(toolName); if (tool) return tool.definition; }
    return undefined;
  }
  getFlags() {
    const all = new Map();
    for (const ext of this.extensions) for (const [name, flag] of ext.flags) { if (!all.has(name)) all.set(name, flag); }
    return all;
  }
  setFlagValue(name, value) { this.runtime.flagValues.set(name, value); }
  getFlagValues() { return new Map(this.runtime.flagValues); }
  getShortcuts(resolvedKeybindings) {
    this.shortcutDiagnostics = [];
    const out = new Map();
    for (const ext of this.extensions) {
      for (const [key, shortcut] of ext.shortcuts) {
        const normalized = String(key).toLowerCase();
        const existing = out.get(normalized);
        if (existing) this.shortcutDiagnostics.push({ type: "warning", message: `Extension shortcut conflict: '${key}' registered by both ${existing.extensionPath} and ${shortcut.extensionPath}. Using ${shortcut.extensionPath}.`, path: shortcut.extensionPath });
        out.set(normalized, shortcut);
      }
    }
    return out;
  }
  getShortcutDiagnostics() { return this.shortcutDiagnostics; }
  invalidate(message) {
    const text = message || "This extension ctx is stale after session replacement or reload. Do not use a captured pi or command ctx after ctx.newSession(), ctx.fork(), ctx.switchSession(), or ctx.reload(). For newSession, fork, and switchSession, move post-replacement work into withSession and use the ctx passed to withSession. For reload, do not use the old ctx after await ctx.reload().";
    if (!this.staleMessage) { this.staleMessage = text; this.runtime.invalidate(text); }
  }
  assertActive() { if (this.staleMessage) throw new Error(this.staleMessage); }
  onError(listener) { this.errorListeners.add(listener); return () => this.errorListeners.delete(listener); }
  emitError(error) { for (const listener of this.errorListeners) { try { listener(error); } catch (_) {} } }
  reportUnhandledMcpServers() {
    if (this.hasHandlers("mcp_servers_change")) return;
    for (const server of (this.runtime.mcpServers ? this.runtime.mcpServers.list() : [])) {
      if (this.reportedMcpServers.has(server.name)) continue;
      this.reportedMcpServers.add(server.name);
      this.emitError({ extensionPath: server.extensionPath, event: "register_mcp_server", error: `MCP server "${server.name}" is registered, but no loaded extension connects MCP servers; another extension may have replaced the built-in MCP support` });
    }
  }
  hasHandlers(eventType) { return this.extensions.some((ext) => (ext.handlers.get(eventType) || []).length > 0); }
  getMessageRenderer(customType) {
    for (const ext of this.extensions) { const renderer = ext.messageRenderers.get(customType); if (renderer) return renderer; }
    return undefined;
  }
  getMarkdownTransformers() {
    const out = [];
    for (const ext of this.extensions) {
      if (!ext.markdownTransformer) continue;
      const { transformer, messageTypes } = ext.markdownTransformer;
      out.push((markdown, context) => (messageTypes.has(context.messageType) ? transformer(markdown, context) : markdown));
    }
    return out;
  }
  resolveToolRenderers(toolName, base) {
    const resolvers = this.extensions.flatMap((ext) => ext.toolRenderers || []);
    const resolve = (index) => index < resolvers.length ? resolvers[index](toolName, () => resolve(index + 1)) : (typeof base === "function" ? base() : undefined);
    return resolve(0);
  }
  getEntryRenderer(customType) {
    for (const ext of this.extensions) { const renderer = ext.entryRenderers && ext.entryRenderers.get(customType); if (renderer) return renderer; }
    return undefined;
  }
  getModelRegistry() { return this.modelRegistry; }
  _resolveRegisteredCommands() {
    const commands = [];
    const counts = new Map();
    for (const ext of this.extensions) for (const command of ext.commands.values()) {
      commands.push(command);
      counts.set(command.name, (counts.get(command.name) || 0) + 1);
    }
    const seen = new Map();
    const taken = new Set();
    return commands.map((command) => {
      const occurrence = (seen.get(command.name) || 0) + 1;
      seen.set(command.name, occurrence);
      let invocationName = (counts.get(command.name) || 0) > 1 ? `${command.name}:${occurrence}` : command.name;
      if (taken.has(invocationName)) {
        let suffix = occurrence;
        do { suffix++; invocationName = `${command.name}:${suffix}`; } while (taken.has(invocationName));
      }
      taken.add(invocationName);
      return Object.assign({}, command, { invocationName });
    });
  }
  getRegisteredCommands() { this.commandDiagnostics = []; return this._resolveRegisteredCommands(); }
  getCommandDiagnostics() { return this.commandDiagnostics; }
  getCommand(name) { return this._resolveRegisteredCommands().find((c) => c.invocationName === name); }
  shutdown() { this.shutdownHandler(); }
  getActiveTools() { this.assertActive(); return this.runtime.getActiveTools(); }
  createContext() {
    const runner = this;
    return {
      get ui() { runner.assertActive(); return runner.uiContext; },
      get mode() { runner.assertActive(); return runner.mode; },
      get hasUI() { runner.assertActive(); return runner.hasUI(); },
      get cwd() { runner.assertActive(); return runner.cwd; },
      get sessionManager() { runner.assertActive(); return runner.sessionManager; },
      get modelRegistry() { runner.assertActive(); return runner.modelRegistry; },
      get model() { runner.assertActive(); return runner.getModelFn(); },
      get scopedModels() { runner.assertActive(); return runner.getScopedModelsFn(); },
      get thinkingLevel() { runner.assertActive(); return runner.runtime.getThinkingLevel(); },
      isIdle: () => { runner.assertActive(); return runner.isIdleFn(); },
      isProjectTrusted: () => { runner.assertActive(); return runner.isProjectTrustedFn(); },
      get signal() { runner.assertActive(); return runner.getSignalFn(); },
      abort: () => { runner.assertActive(); runner.abortFn(); },
      hasPendingMessages: () => { runner.assertActive(); return runner.hasPendingMessagesFn(); },
      shutdown: () => { runner.assertActive(); runner.shutdownHandler(); },
      getContextUsage: () => { runner.assertActive(); return runner.getContextUsageFn(); },
      compact: (options) => { runner.assertActive(); runner.compactFn(options); },
      getSystemPrompt: () => { runner.assertActive(); return runner.getSystemPromptFn(); },
    };
  }
  createToolContext(toolCallId, signal) {
    const runner = this;
    const ctx = this.createContext();
    Object.defineProperties(ctx, {
      tools: { enumerable: true, get() { runner.assertActive(); return runner.getCallableToolsFn(); } },
      executeTool: {
        enumerable: true,
        value: async (name, args, options) => {
          runner.assertActive();
          const opts = options || {};
          if (!runner.executeToolFn) {
            return {
              toolCall: { type: "toolCall", id: `${toolCallId}/0`, name, arguments: {} },
              result: { content: [{ type: "text", text: "Nested tool calls are not available in this context" }], details: {} },
              isError: true,
            };
          }
          return runner.executeToolFn(toolCallId, name, args, Object.assign({}, opts, { signal: opts.signal || signal }));
        },
      },
    });
    return ctx;
  }
  createCommandContext() {
    const runner = this;
    const ctx = Object.defineProperties({}, Object.getOwnPropertyDescriptors(this.createContext()));
    ctx.getSystemPromptOptions = () => { runner.assertActive(); return runner.getSystemPromptOptionsFn(); };
    ctx.waitForIdle = () => { runner.assertActive(); return runner.waitForIdleFn(); };
    ctx.newSession = (options) => { runner.assertActive(); return runner.newSessionHandler(options); };
    ctx.fork = (entryId, options) => { runner.assertActive(); return runner.forkHandler(entryId, options); };
    ctx.navigateTree = (targetId, options) => { runner.assertActive(); return runner.navigateTreeHandler(targetId, options); };
    ctx.switchSession = (sessionPath, options) => { runner.assertActive(); return runner.switchSessionHandler(sessionPath, options); };
    ctx.reload = () => { runner.assertActive(); return runner.reloadHandler(); };
    return ctx;
  }
  async emitBoundary(baseEvent, buildContext) {
    const ctx = this.createContext();
    let entries = [];
    let shouldContinue = false;
    let context = await buildContext(entries);
    let valid = true;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, baseEvent.type)) {
      for (const handler of handlers) {
        const event = Object.assign({}, baseEvent, { entries, continue: shouldContinue, context });
        try {
          const result = await handler(event, ctx);
          if (result && result.entries !== undefined) entries = result.entries;
          if (result && result.continue !== undefined) shouldContinue = result.continue;
        } catch (error) {
          this.emitError({ extensionPath: ext.path, event: baseEvent.type, error: error && error.message ? error.message : String(error), stack: error && error.stack });
        }
        try { context = await buildContext(entries); valid = true; }
        catch (error) { valid = false; this.emitError({ extensionPath: ext.path, event: baseEvent.type, error: "Invalid boundary entries: " + (error && error.message ? error.message : String(error)), stack: error && error.stack }); }
      }
    }
    return valid ? { entries, continue: shouldContinue, context, valid: true } : { entries: [], continue: false, context, valid: false };
  }
  async emit(event) {
    const ctx = this.createContext();
    let result;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, event && event.type)) {
      for (const handler of handlers) {
        try {
          const handlerResult = await handler(event, ctx);
          if (event && (event.type === "session_before_switch" || event.type === "session_before_fork" || event.type === "session_before_compact" || event.type === "session_before_tree") && handlerResult) {
            result = handlerResult;
            if (result.cancel) return result;
          }
        } catch (error) {
          this.emitError({ extensionPath: ext.path, event: event && event.type, error: error && error.message ? error.message : String(error), stack: error && error.stack });
        }
      }
    }
    return result;
  }
  async emitCacheWarmingDecision(event) {
    const ctx = this.createContext();
    let action = event && event.action;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, event && event.type)) {
      for (const handler of handlers) {
        try { const result = await handler(event, ctx); if (result && result.action !== undefined) action = result.action; }
        catch (error) { this.emitError({ extensionPath: ext.path, event: event && event.type, error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return action;
  }
  async emitMessageEnd(event) {
    const ctx = this.createContext();
    let currentMessage = event && event.message;
    let modified = false;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "message_end")) {
      for (const handler of handlers) {
        try {
          const result = await handler(Object.assign({}, event, { message: currentMessage }), ctx);
          if (!result || !result.message) continue;
          if (currentMessage && result.message.role !== currentMessage.role) {
            this.emitError({ extensionPath: ext.path, event: "message_end", error: "message_end handlers must return a message with the same role" });
            continue;
          }
          currentMessage = result.message; modified = true;
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "message_end", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return modified ? currentMessage : undefined;
  }
  async emitToolResult(event) {
    const ctx = this.createContext();
    const currentEvent = Object.assign({}, event);
    let modified = false;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "tool_result")) {
      for (const handler of handlers) {
        try {
          const result = await handler(currentEvent, ctx);
          if (!result) continue;
          if (result.content !== undefined) { currentEvent.content = result.content; if (result.structuredContent === undefined) delete currentEvent.structuredContent; modified = true; }
          if (result.details !== undefined) { currentEvent.details = result.details; modified = true; }
          if (result.structuredContent !== undefined) { currentEvent.structuredContent = result.structuredContent; modified = true; }
          if (result.isError !== undefined) { currentEvent.isError = result.isError; modified = true; }
          if (result.usage !== undefined) { currentEvent.usage = result.usage; modified = true; }
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "tool_result", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    if (!modified) return undefined;
    return { content: currentEvent.content, details: currentEvent.details, structuredContent: currentEvent.structuredContent, isError: currentEvent.isError, usage: currentEvent.usage };
  }
  async emitToolCall(event) {
    const ctx = this.createContext();
    let result;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "tool_call")) {
      for (const handler of handlers) {
        try {
          const handlerResult = await handler(event, ctx);
          if (handlerResult) { result = handlerResult; if (result.block) return result; }
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "tool_call", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return result;
  }
  async emitUserBash(event) {
    const ctx = this.createContext();
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "user_bash")) {
      for (const handler of handlers) {
        try {
          const result = await handler(event, ctx);
          if (result === undefined) continue;
          let valid = false;
          if (result && typeof result === "object") {
            const hasOperations = result.operations !== undefined;
            const hasResult = result.result !== undefined;
            if (hasOperations !== hasResult) {
              if (hasOperations) {
                valid = !!result.operations && typeof result.operations === "object" && typeof result.operations.exec === "function";
              } else {
                const r = result.result;
                valid = !!r && typeof r === "object" &&
                  typeof r.output === "string" && "exitCode" in r &&
                  (r.exitCode === undefined || typeof r.exitCode === "number") &&
                  typeof r.cancelled === "boolean" && typeof r.truncated === "boolean" &&
                  (r.fullOutputPath === undefined || typeof r.fullOutputPath === "string") &&
                  (r.fullOutputError === undefined || typeof r.fullOutputError === "string");
              }
            }
          }
          if (!valid) {
            throw new Error("Invalid user_bash handler result: return undefined for local execution or exactly one valid { operations } or { result } object");
          }
          return result;
        } catch (error) {
          this.emitError({ extensionPath: ext.path, event: "user_bash", error: error && error.message ? error.message : String(error), stack: error && error.stack });
          throw error;
        }
      }
    }
    return undefined;
  }
  async emitContext(messages) {
    const ctx = this.createContext();
    let current = Array.isArray(messages) ? structuredClone(messages) : [];
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "context")) {
      for (const handler of handlers) {
        try {
          const visible = current.filter((m) => m && m.role !== "system");
          const snapshot = visible.slice();
          const event = { type: "context", messages: visible };
          const result = await handler(event, ctx);
          let returned = result && result.messages !== undefined ? result.messages : undefined;
          if (returned === undefined) {
            const same = visible.length === snapshot.length && visible.every((m, i) => m === snapshot[i]);
            if (!same) returned = visible;
          }
          if (!returned) continue;
          const systems = current.filter((m) => m && m.role === "system");
          current = systems.concat(returned);
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "context", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "context_with_system")) {
      for (const handler of handlers) {
        try {
          const event = { type: "context_with_system", messages: current };
          const result = await handler(event, ctx);
          if (result && result.messages !== undefined) current = result.messages;
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "context_with_system", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return current;
  }
  async emitBeforeProviderRequest(payload) {
    const ctx = this.createContext();
    let current = payload;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "before_provider_request")) {
      for (const handler of handlers) {
        try {
          const event = { type: "before_provider_request", payload: current };
          const result = await handler(event, ctx);
          if (result !== undefined) current = result;
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "before_provider_request", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return current;
  }
  async emitBeforeProviderHeaders(headers) {
    const ctx = this.createContext();
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "before_provider_headers")) {
      for (const handler of handlers) {
        try { await handler({ type: "before_provider_headers", headers }, ctx); }
        catch (error) { this.emitError({ extensionPath: ext.path, event: "before_provider_headers", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return headers;
  }
  async emitBeforeAgentStart(trigger, systemPromptOptions) {
    const ctx = this.createContext();
    const currentOptions = Object.assign({}, systemPromptOptions || {});
    const messages = [];
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "before_agent_start")) {
      for (const handler of handlers) {
        try {
          const event = Object.assign({}, trigger || {}, {
            type: "before_agent_start",
            get systemPrompt() { return typeof ctx.getSystemPrompt === "function" ? ctx.getSystemPrompt() : ""; },
            systemPromptOptions: currentOptions,
          });
          const result = await handler(event, ctx);
          if (result) {
            if (result.message) messages.push(result.message);
            if (result.systemPrompt !== undefined) currentOptions.forceSystemPrompt = result.systemPrompt;
          }
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "before_agent_start", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return { messages, systemPromptOptions: currentOptions };
  }
  async emitResourcesDiscover(cwd, reason) {
    const ctx = this.createContext();
    const skillPaths = [], promptPaths = [], themePaths = [];
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "resources_discover")) {
      for (const handler of handlers) {
        try {
          const result = await handler({ type: "resources_discover", cwd, reason }, ctx);
          if (result && Array.isArray(result.skillPaths)) skillPaths.push(...result.skillPaths.map((p) => ({ path: p, extensionPath: ext.path })));
          if (result && Array.isArray(result.promptPaths)) promptPaths.push(...result.promptPaths.map((p) => ({ path: p, extensionPath: ext.path })));
          if (result && Array.isArray(result.themePaths)) themePaths.push(...result.themePaths.map((p) => ({ path: p, extensionPath: ext.path })));
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "resources_discover", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return { skillPaths, promptPaths, themePaths };
  }
  async emitInput(text, images, source, streamingBehavior) {
    const ctx = this.createContext();
    let currentText = text, currentImages = images;
    const originalText = text, originalImages = images;
    for (const { ext, handlers } of snapshotEventHandlersLocal(this.extensions, "input")) {
      for (const handler of handlers) {
        try {
          const result = await handler({ type: "input", text: currentText, images: currentImages, source, streamingBehavior }, ctx);
          if (result && result.action === "handled") return result;
          if (result && result.action === "transform") { currentText = result.text; currentImages = result.images !== undefined ? result.images : currentImages; }
        } catch (error) { this.emitError({ extensionPath: ext.path, event: "input", error: error && error.message ? error.message : String(error), stack: error && error.stack }); }
      }
    }
    return currentText !== originalText || currentImages !== originalImages
      ? { action: "transform", text: currentText, images: currentImages }
      : { action: "continue" };
  }
}
export class SessionImportFileNotFoundError extends Error {
  constructor(filePath) { super(`File not found: ${filePath}`); this.name = "SessionImportFileNotFoundError"; this.filePath = String(filePath); }
}
function extractUserMessageTextValue(content) {
  if (typeof content === "string") return content;
  if (!Array.isArray(content)) return "";
  return content.filter((part) => part && part.type === "text" && typeof part.text === "string").map((part) => part.text).join("");
}
function assertSessionCwdExists(sessionManager, cwd) {
  const target = sessionManager && typeof sessionManager.getCwd === "function" ? sessionManager.getCwd() : cwd;
  if (!target || !nodeFs.existsSync(target)) {
    const err = new Error(`Session cwd does not exist: ${target}`);
    err.code = "ENOENT";
    throw err;
  }
}
export class AgentSessionRuntime {
  constructor(_session, _services, createRuntime, _diagnostics = [], _modelFallbackMessage) {
    this._session = _session;
    this._services = _services;
    this.createRuntime = createRuntime;
    this._diagnostics = Array.isArray(_diagnostics) ? _diagnostics.slice() : [];
    this._modelFallbackMessage = _modelFallbackMessage;
    this.reportedDiagnosticKeys = new Set();
    this.retiredCredentialWrites = new Set();
    this.rebindSession = undefined;
    this.beforeSessionInvalidate = undefined;
    if (this._session) this._session._sessionRuntime = this;
  }
  get services() { return this._services; }
  get session() { return this._session; }
  get cwd() { return this._services.cwd; }
  get diagnostics() { return this._diagnostics; }
  get modelFallbackMessage() { return this._modelFallbackMessage; }
  takeUnreportedDiagnostics() {
    const out = [];
    for (const diagnostic of this._diagnostics) {
      const key = `${diagnostic.type}\\0${diagnostic.message}`;
      if (this.reportedDiagnosticKeys.has(key)) continue;
      this.reportedDiagnosticKeys.add(key);
      out.push(diagnostic);
    }
    return out;
  }
  setRebindSession(rebindSession) { this.rebindSession = typeof rebindSession === "function" ? rebindSession : undefined; }
  setBeforeSessionInvalidate(beforeSessionInvalidate) { this.beforeSessionInvalidate = typeof beforeSessionInvalidate === "function" ? beforeSessionInvalidate : undefined; }
  async _emitBeforeSwitch(reason, targetSessionFile) {
    const runner = this.session && this.session.extensionRunner;
    if (!runner || typeof runner.hasHandlers !== "function" || !runner.hasHandlers("session_before_switch")) return { cancelled: false };
    const result = await runner.emit({ type: "session_before_switch", reason, targetSessionFile });
    return { cancelled: !!(result && result.cancel === true) };
  }
  async _emitBeforeFork(entryId, options) {
    const runner = this.session && this.session.extensionRunner;
    if (!runner || typeof runner.hasHandlers !== "function" || !runner.hasHandlers("session_before_fork")) return { cancelled: false };
    const result = await runner.emit(Object.assign({ type: "session_before_fork", entryId }, options || {}));
    return { cancelled: !!(result && result.cancel === true) };
  }
  async _teardownCurrent(reason, targetSessionFile) {
    try { await this.session.abort(); } catch (_) {}
    const runner = this.session && this.session.extensionRunner;
    if (runner && typeof runner.hasHandlers === "function" && runner.hasHandlers("session_shutdown")) {
      try { await runner.emit({ type: "session_shutdown", reason, targetSessionFile }); } catch (_) {}
    }
    if (this.beforeSessionInvalidate) { try { this.beforeSessionInvalidate(); } catch (_) {} }
    if (this.session && typeof this.session.dispose === "function") this.session.dispose();
  }
  _apply(result) {
    const previousModelRuntime = this._services && this._services.modelRuntime;
    this._session = result.session;
    this._services = result.services;
    this._diagnostics = Array.isArray(result.diagnostics) ? result.diagnostics.slice() : [];
    this._modelFallbackMessage = result.modelFallbackMessage;
    if (this._session) this._session._sessionRuntime = this;
    if (this._services && this._services.modelRuntime && this._services.modelRuntime !== previousModelRuntime) {
      let settling;
      try { settling = previousModelRuntime && typeof previousModelRuntime.dispose === "function" ? previousModelRuntime.dispose() : Promise.resolve(); }
      catch (_) { settling = Promise.resolve(); }
      this.retiredCredentialWrites.add(settling);
      Promise.resolve(settling).finally(() => this.retiredCredentialWrites.delete(settling));
    }
  }
  async _finishSessionReplacement(withSession) {
    if (this.rebindSession) await this.rebindSession(this.session);
    if (withSession) await withSession(this.session.createReplacedSessionContext());
  }
  async switchSession(sessionPath, options) {
    const opts = options || {};
    const before = await this._emitBeforeSwitch("resume", sessionPath);
    if (before.cancelled) return before;
    const previousSessionFile = this.session.sessionFile;
    const sessionDir = this.session.sessionManager && typeof this.session.sessionManager.getCustomSessionDir === "function" ? this.session.sessionManager.getCustomSessionDir() : undefined;
    const sessionManager = SessionManager.open(sessionPath, sessionDir, opts.cwdOverride);
    assertSessionCwdExists(sessionManager, this.cwd);
    await this._teardownCurrent("resume", sessionManager.getSessionFile && sessionManager.getSessionFile());
    this._apply(await this.createRuntime({
      cwd: sessionManager.getCwd(),
      agentDir: this.services.agentDir,
      sessionManager,
      sessionStartEvent: { type: "session_start", reason: "resume", previousSessionFile },
    }));
    await this._finishSessionReplacement(opts.withSession);
    return { cancelled: false };
  }
  async newSession(options) {
    const opts = options || {};
    const before = await this._emitBeforeSwitch("new");
    if (before.cancelled) return before;
    const previousSessionFile = this.session.sessionFile;
    const sessionDir = this.session.sessionManager && typeof this.session.sessionManager.getCustomSessionDir === "function" ? this.session.sessionManager.getCustomSessionDir() : undefined;
    let sessionManager;
    if (this.session.sessionManager && typeof this.session.sessionManager.isPersisted === "function" && this.session.sessionManager.isPersisted()) {
      sessionManager = SessionManager.create(this.cwd, sessionDir || undefined);
    } else {
      sessionManager = SessionManager.inMemory(this.cwd);
    }
    if (opts.parentSession && typeof sessionManager.newSession === "function") sessionManager.newSession({ parentSession: opts.parentSession });
    await this._teardownCurrent("new", sessionManager.getSessionFile && sessionManager.getSessionFile());
    this._apply(await this.createRuntime({
      cwd: this.cwd, agentDir: this.services.agentDir, sessionManager,
      sessionStartEvent: { type: "session_start", reason: "new", previousSessionFile },
    }));
    if (opts.setup) {
      try { await opts.setup(this.session.sessionManager); } catch (_) {}
      if (typeof this.session.refreshContext === "function") this.session.refreshContext();
    }
    await this._finishSessionReplacement(opts.withSession);
    return { cancelled: false };
  }
  async fork(entryId, options) {
    const opts = options || {};
    const position = opts.position || "before";
    const before = await this._emitBeforeFork(entryId, { position });
    if (before.cancelled) return { cancelled: true };
    const currentSm = this.session.sessionManager;
    const selectedEntry = currentSm && typeof currentSm.getEntry === "function" ? currentSm.getEntry(entryId) : undefined;
    if (!selectedEntry) throw new Error("Invalid entry ID for forking");
    let targetLeafId;
    let selectedText;
    if (position === "at") targetLeafId = selectedEntry.id;
    else {
      if (selectedEntry.type !== "message" || !selectedEntry.message || selectedEntry.message.role !== "user") throw new Error("Invalid entry ID for forking");
      targetLeafId = selectedEntry.parentId;
      selectedText = extractUserMessageTextValue(selectedEntry.message.content);
    }
    const previousSessionFile = this.session.sessionFile;
    let sessionManager;
    const persisted = currentSm && typeof currentSm.isPersisted === "function" && currentSm.isPersisted();
    if (persisted) {
      const currentFile = this.session.sessionFile;
      if (!currentFile) throw new Error("Persisted session is missing a session file");
      const sessionDir = currentSm.getCustomSessionDir ? currentSm.getCustomSessionDir() : undefined;
      if (!targetLeafId) {
        sessionManager = SessionManager.create(this.cwd, sessionDir || undefined);
        sessionManager.newSession({ parentSession: currentFile });
      } else {
        sessionManager = SessionManager.open(currentFile, sessionDir || undefined, this.cwd);
        sessionManager.createBranchedSession(targetLeafId);
      }
    } else {
      const branchEntries = targetLeafId ? currentSm.getBranch(targetLeafId).map((e) => Object.assign({}, e)) : [];
      sessionManager = SessionManager.inMemory(this.cwd, {}, branchEntries);
      if (!targetLeafId) sessionManager.newSession({ parentSession: previousSessionFile });
    }
    await this._teardownCurrent("fork", sessionManager.getSessionFile && sessionManager.getSessionFile());
    this._apply(await this.createRuntime({
      cwd: sessionManager.getCwd(), agentDir: this.services.agentDir, sessionManager,
      sessionStartEvent: { type: "session_start", reason: "fork", previousSessionFile },
    }));
    await this._finishSessionReplacement(opts.withSession);
    return { cancelled: false, selectedText };
  }
  async importFromJsonl(inputPath, cwdOverride) {
    const resolvedPath = nodePath.resolve(String(inputPath));
    if (!nodeFs.existsSync(resolvedPath)) throw new SessionImportFileNotFoundError(resolvedPath);
    const sessionDir = this.session.sessionManager && typeof this.session.sessionManager.getSessionDir === "function" ? this.session.sessionManager.getSessionDir() : nodePath.dirname(resolvedPath);
    if (sessionDir && !nodeFs.existsSync(sessionDir)) nodeFs.mkdirSync(sessionDir, { recursive: true });
    let destinationPath = nodePath.join(sessionDir || nodePath.dirname(resolvedPath), nodePath.basename(resolvedPath));
    const alreadyStored = nodePath.resolve(destinationPath) === resolvedPath;
    if (!alreadyStored) {
      let suffix = 1;
      const parsed = nodePath.parse(destinationPath);
      while (nodeFs.existsSync(destinationPath)) destinationPath = nodePath.join(parsed.dir, `${parsed.name}-${suffix++}${parsed.ext}`);
    }
    const before = await this._emitBeforeSwitch("resume", destinationPath);
    if (before.cancelled) return before;
    const previousSessionFile = this.session.sessionFile;
    if (!alreadyStored) nodeFs.copyFileSync(resolvedPath, destinationPath);
    const sessionManager = SessionManager.open(destinationPath, sessionDir, cwdOverride);
    await this._teardownCurrent("resume", sessionManager.getSessionFile && sessionManager.getSessionFile());
    this._apply(await this.createRuntime({
      cwd: sessionManager.getCwd(), agentDir: this.services.agentDir, sessionManager,
      sessionStartEvent: { type: "session_start", reason: "resume", previousSessionFile },
    }));
    await this._finishSessionReplacement();
    return { cancelled: false };
  }
  async reloadSession() {
    if (typeof this.session.reload === "function") return this.session.reload();
  }
  async navigateTree() { return { cancelled: false }; }
  async dispose() {
    try { await this.session.abort(); } catch (_) {}
    const runner = this.session && this.session.extensionRunner;
    if (runner && typeof runner.emit === "function") { try { await runner.emit({ type: "session_shutdown", reason: "quit" }); } catch (_) {} }
    if (this.beforeSessionInvalidate) { try { this.beforeSessionInvalidate(); } catch (_) {} }
    if (this.session && typeof this.session.dispose === "function") this.session.dispose();
    const waits = [];
    if (this.services && this.services.modelRuntime && typeof this.services.modelRuntime.settleCredentialWrites === "function") {
      try { waits.push(this.services.modelRuntime.settleCredentialWrites()); } catch (_) {}
    }
    for (const promise of this.retiredCredentialWrites) waits.push(Promise.resolve(promise).catch(() => {}));
    await Promise.all(waits);
  }
}
export async function createAgentSessionRuntime(createRuntime, options) {
  const opts = options || {};
  assertSessionCwdExists(opts.sessionManager, opts.cwd);
  const result = await createRuntime(opts);
  return new AgentSessionRuntime(result.session, result.services, createRuntime, result.diagnostics, result.modelFallbackMessage);
}
export async function createAgentSessionServices(options) {
  const opts = options || {};
  const cwd = nodePath.resolve(opts.cwd || process.cwd());
  const agentDir = opts.agentDir ? nodePath.resolve(opts.agentDir) : (getAgentDir() || "");
  const modelRuntime = opts.modelRuntime || await ModelRuntime.create({
    authPath: nodePath.join(agentDir, "auth.json"),
    modelsPath: nodePath.join(agentDir, "models.json"),
    signal: opts.modelRuntimeSignal,
  });
  const settingsManager = opts.settingsManager || SettingsManager.create(cwd, agentDir);
  const resourceLoader = new DefaultResourceLoader(Object.assign({}, opts.resourceLoaderOptions || {}, { cwd, agentDir, settingsManager }));
  await resourceLoader.reload(opts.resourceLoaderReloadOptions);
  const diagnostics = [];
  const extensionsResult = resourceLoader.getExtensions();
  const runtime = extensionsResult && extensionsResult.runtime ? extensionsResult.runtime : createExtensionRuntime();
  for (const reg of runtime.pendingProviderRegistrations || []) {
    try { modelRuntime.registerProvider(reg.name, reg.config); }
    catch (error) { diagnostics.push({ type: "error", message: `Extension "${reg.extensionPath}" error: ${error && error.message ? error.message : String(error)}` }); }
  }
  runtime.pendingProviderRegistrations = [];
  for (const reg of runtime.pendingNativeProviderRegistrations || []) {
    try { modelRuntime.registerNativeProvider(reg.provider); }
    catch (error) { diagnostics.push({ type: "error", message: `Extension "${reg.extensionPath}" error: ${error && error.message ? error.message : String(error)}` }); }
  }
  runtime.pendingNativeProviderRegistrations = [];
  for (const reg of runtime.pendingVirtualModelRegistrations || []) {
    try { modelRuntime.registerVirtualModel(reg.definition); }
    catch (error) { diagnostics.push({ type: "error", message: `Extension "${reg.extensionPath}" error: ${error && error.message ? error.message : String(error)}` }); }
  }
  runtime.pendingVirtualModelRegistrations = [];
  if (typeof modelRuntime.refresh === "function") { try { await modelRuntime.refresh({ allowNetwork: false }); } catch (_) {} }
  const modelsJsonError = typeof modelRuntime.getError === "function" ? modelRuntime.getError() : undefined;
  if (modelsJsonError) diagnostics.push({ type: "warning", message: `models.json error: ${modelsJsonError}` });
  if (opts.extensionFlagValues && typeof opts.extensionFlagValues.forEach === "function") {
    const registered = new Map();
    for (const ext of (extensionsResult.extensions || [])) {
      if (ext && ext.flags && typeof ext.flags.forEach === "function") ext.flags.forEach((flag) => registered.set(flag.name || "", { type: flag.type }));
    }
    const unknown = [];
    opts.extensionFlagValues.forEach((value, name) => {
      const flag = registered.get(name);
      if (!flag) { unknown.push(name); return; }
      if (flag.type === "boolean") { runtime.flagValues.set(name, true); return; }
      if (typeof value === "string") { runtime.flagValues.set(name, value); return; }
      diagnostics.push({ type: "error", message: `Extension flag "--${name}" requires a value` });
    });
    if (unknown.length > 0) diagnostics.push({ type: "error", message: `Unknown option${unknown.length === 1 ? "" : "s"}: ${unknown.map((n) => "--" + n).join(", ")}` });
  }
  return { cwd, agentDir, modelRuntime, settingsManager, resourceLoader, diagnostics };
}
export async function createAgentSessionFromServices(options) {
  const opts = options || {};
  const services = opts.services || {};
  return createAgentSession(Object.assign({}, opts, {
    cwd: services.cwd, agentDir: services.agentDir, modelRuntime: services.modelRuntime,
    settingsManager: services.settingsManager, resourceLoader: services.resourceLoader,
  }));
}
function computeLineDiffParts(oldText, newText) {
  const oldLines = String(oldText === undefined ? "" : oldText).split("\n");
  const newLines = String(newText === undefined ? "" : newText).split("\n");
  // Drop the trailing empty element produced by a final newline for diffing, then re-add via hunk formatting.
  const oldTrailing = oldLines.length > 0 && oldLines[oldLines.length - 1] === "";
  const newTrailing = newLines.length > 0 && newLines[newLines.length - 1] === "";
  const a = oldTrailing ? oldLines.slice(0, -1) : oldLines;
  const b = newTrailing ? newLines.slice(0, -1) : newLines;
  let prefix = 0;
  while (prefix < a.length && prefix < b.length && a[prefix] === b[prefix]) prefix++;
  let suffix = 0;
  while (suffix < a.length - prefix && suffix < b.length - prefix && a[a.length - 1 - suffix] === b[b.length - 1 - suffix]) suffix++;
  const midA = a.slice(prefix, a.length - suffix);
  const midB = b.slice(prefix, b.length - suffix);
  const parts = [];
  if (prefix > 0) parts.push({ type: "equal", lines: a.slice(0, prefix) });
  if (midA.length * midB.length <= 1000000) {
    const n = midA.length, m = midB.length;
    const dp = Array.from({ length: n + 1 }, () => new Uint32Array(m + 1));
    for (let i = n - 1; i >= 0; i--) {
      for (let j = m - 1; j >= 0; j--) {
        dp[i][j] = midA[i] === midB[j] ? dp[i + 1][j + 1] + 1 : Math.max(dp[i + 1][j], dp[i][j + 1]);
      }
    }
    let i = 0, j = 0;
    const push = (type, line) => {
      const last = parts[parts.length - 1];
      if (last && last.type === type) last.lines.push(line);
      else parts.push({ type, lines: [line] });
    };
    while (i < n && j < m) {
      if (midA[i] === midB[j]) { push("equal", midA[i]); i++; j++; }
      else if (dp[i + 1][j] >= dp[i][j + 1]) { push("remove", midA[i]); i++; }
      else { push("add", midB[j]); j++; }
    }
    while (i < n) { push("remove", midA[i]); i++; }
    while (j < m) { push("add", midB[j]); j++; }
  } else {
    if (midA.length) parts.push({ type: "remove", lines: midA });
    if (midB.length) parts.push({ type: "add", lines: midB });
  }
  if (suffix > 0) parts.push({ type: "equal", lines: a.slice(a.length - suffix) });
  return { parts, oldTrailing, newTrailing };
}
export function generateUnifiedPatch(path, oldContent, newContent, contextLines = 4) {
  const filePath = String(path === undefined ? "" : path);
  const oldText = String(oldContent === undefined ? "" : oldContent);
  const newText = String(newContent === undefined ? "" : newContent);
  const context = Math.max(0, Number.isFinite(Number(contextLines)) ? Number(contextLines) : 4);
  if (oldText === newText) return "";
  const { parts, oldTrailing, newTrailing } = computeLineDiffParts(oldText, newText);
  const oldCount = oldTrailing ? oldText.split("\n").length - 1 : oldText.split("\n").length;
  const newCount = newTrailing ? newText.split("\n").length - 1 : newText.split("\n").length;
  let out = `--- ${filePath}\n+++ ${filePath}\n`;
  // Group changed parts with surrounding context into hunks.
  let oldLine = 1, newLine = 1;
  const hunks = [];
  let current = undefined;
  const ensureHunk = (oldStart, newStart) => {
    if (!current || current.trailing >= 2 * context + 1) {
      current = { oldStart, newStart, oldCount: 0, newCount: 0, lines: [], trailing: 0 };
      hunks.push(current);
    }
    return current;
  };
  for (let idx = 0; idx < parts.length; idx++) {
    const part = parts[idx];
    if (part.type === "equal") {
      const isLeading = idx === 0 || (idx > 0 && parts[idx - 1].type !== "equal" && false);
      const prevChange = idx > 0 && parts[idx - 1].type !== "equal";
      const nextChange = idx < parts.length - 1 && parts[idx + 1].type !== "equal";
      if (prevChange && nextChange && part.lines.length > context * 2) {
        // Show tail of preceding hunk, gap, head of next hunk.
        if (current) {
          for (const line of part.lines.slice(0, context)) { current.lines.push(" " + line); current.oldCount++; current.newCount++; oldLine++; newLine++; current.trailing++; }
        }
        oldLine += part.lines.length - context * 2;
        newLine += part.lines.length - context * 2;
        current = { oldStart: oldLine, newStart: newLine, oldCount: 0, newCount: 0, lines: [], trailing: 0, leading: true };
        hunks.push(current);
        for (const line of part.lines.slice(part.lines.length - context)) { current.lines.push(" " + line); current.oldCount++; current.newCount++; oldLine++; newLine++; }
      } else if (current && (prevChange || current.trailing < 2 * context)) {
        for (const line of part.lines) {
          current.lines.push(" " + line); current.oldCount++; current.newCount++; oldLine++; newLine++; current.trailing++;
          if (!nextChange && current.trailing > 2 * context) break;
        }
        if (current.lines.length > 0 && !nextChange) {
          // keep only last context lines after a change when no next change
          const excess = current.trailing - context;
          if (excess > 0) {
            let removed = 0;
            while (removed < excess) {
              const last = current.lines[current.lines.length - 1];
              if (!last.startsWith(" ")) break;
              current.lines.pop(); current.oldCount--; current.newCount--; oldLine--; newLine--; current.trailing--; removed++;
            }
          }
        }
      } else {
        if (!prevChange && nextChange) {
          const startIndex = Math.max(0, part.lines.length - context);
          const h = ensureHunk(oldLine + startIndex, newLine + startIndex);
          oldLine += startIndex; newLine += startIndex;
          for (const line of part.lines.slice(startIndex)) { h.lines.push(" " + line); h.oldCount++; h.newCount++; oldLine++; newLine++; }
        } else {
          oldLine += part.lines.length; newLine += part.lines.length;
        }
      }
    } else {
      const h = ensureHunk(oldLine, newLine);
      for (const line of part.lines) {
        if (part.type === "remove") { h.lines.push("-" + line); h.oldCount++; oldLine++; }
        else { h.lines.push("+" + line); h.newCount++; newLine++; }
      }
      h.trailing = 0;
    }
  }
  for (const hunk of hunks) {
    if (hunk.lines.length === 0) continue;
    const startOld = hunk.oldCount === 0 ? hunk.oldStart - 1 : hunk.oldStart;
    const startNew = hunk.newCount === 0 ? hunk.newStart - 1 : hunk.newStart;
    out += `@@ -${Math.max(0, startOld)},${hunk.oldCount} +${Math.max(0, startNew)},${hunk.newCount} @@\n`;
    out += hunk.lines.join("\n") + "\n";
  }
  return out;
}
export function generateDiffString(oldContent, newContent, contextLines = 4) {
  const oldText = String(oldContent === undefined ? "" : oldContent);
  const newText = String(newContent === undefined ? "" : newContent);
  const context = Math.max(0, Number.isFinite(Number(contextLines)) ? Number(contextLines) : 4);
  const { parts } = computeLineDiffParts(oldText, newText);
  const maxLines = Math.max(oldText.split("\n").length, newText.split("\n").length);
  const width = String(maxLines).length;
  const output = [];
  let oldLine = 1, newLine = 1, firstChangedLine;
  for (let idx = 0; idx < parts.length; idx++) {
    const part = parts[idx];
    if (part.type === "equal") {
      const prevChange = idx > 0 && parts[idx - 1].type !== "equal";
      const nextChange = idx < parts.length - 1 && parts[idx + 1].type !== "equal";
      let linesToShow = part.lines;
      let showGap = false;
      if (!prevChange && !nextChange) {
        oldLine += part.lines.length; newLine += part.lines.length; continue;
      }
      if (prevChange && nextChange && part.lines.length > context * 2) {
        linesToShow = part.lines.slice(0, context); showGap = true;
        var trailing = part.lines.slice(part.lines.length - context);
        var skipped = part.lines.length - context * 2;
      } else if (prevChange && !nextChange) {
        linesToShow = part.lines.slice(0, context);
      } else if (!prevChange && nextChange) {
        const startIndex = Math.max(0, part.lines.length - context);
        oldLine += startIndex;
        newLine += startIndex;
        linesToShow = part.lines.slice(startIndex);
      }
      for (const line of linesToShow) {
        output.push(` ${String(oldLine).padStart(width, " ")} ${line}`);
        oldLine++; newLine++;
      }
      if (showGap) {
        output.push(` ${"".padStart(width, " ")} ...`);
        oldLine += skipped; newLine += skipped;
        for (const line of trailing) {
          output.push(` ${String(oldLine).padStart(width, " ")} ${line}`);
          oldLine++; newLine++;
        }
      }
    } else {
      if (firstChangedLine === undefined) firstChangedLine = newLine;
      for (const line of part.lines) {
        if (part.type === "add") { output.push(`+${String(newLine).padStart(width, " ")} ${line}`); newLine++; }
        else { output.push(`-${String(oldLine).padStart(width, " ")} ${line}`); oldLine++; }
      }
    }
  }
  return { diff: output.join("\n"), firstChangedLine };
}
export function detectSupportedImageMimeType(buffer) {
  const bytes = buffer || new Uint8Array(0);
  const startsWith = (offset, arr) => bytes.length >= offset + arr.length && arr.every((b, i) => bytes[offset + i] === b);
  const startsAscii = (offset, text) => {
    if (bytes.length < offset + text.length) return false;
    for (let i = 0; i < text.length; i++) if (bytes[offset + i] !== text.charCodeAt(i)) return false;
    return true;
  };
  const readU32BE = (offset) => ((bytes[offset] || 0) * 0x1000000) + (((bytes[offset + 1] || 0) << 16) | ((bytes[offset + 2] || 0) << 8) | (bytes[offset + 3] || 0));
  const readU16LE = (offset) => (bytes[offset] || 0) + ((bytes[offset + 1] || 0) << 8);
  const readU32LE = (offset) => (bytes[offset] || 0) + ((bytes[offset + 1] || 0) << 8) + ((bytes[offset + 2] || 0) << 16) + (((bytes[offset + 3] || 0) * 0x1000000));
  if (startsWith(0, [0xff, 0xd8, 0xff])) return bytes[3] === 0xf7 ? null : "image/jpeg";
  const pngSig = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
  if (startsWith(0, pngSig)) {
    if (!(bytes.length >= 16 && readU32BE(8) === 13 && startsAscii(12, "IHDR"))) return null;
    let offset = 8;
    while (offset + 8 <= bytes.length) {
      const chunkLength = readU32BE(offset);
      if (startsAscii(offset + 4, "acTL")) return null;
      if (startsAscii(offset + 4, "IDAT")) return "image/png";
      const nextOffset = offset + 8 + chunkLength + 4;
      if (nextOffset <= offset || nextOffset > bytes.length) break;
      offset = nextOffset;
    }
    return "image/png";
  }
  if (startsAscii(0, "GIF87a") || startsAscii(0, "GIF89a")) return "image/gif";
  if (startsAscii(0, "RIFF") && startsAscii(8, "WEBP")) return "image/webp";
  if (startsAscii(0, "BM") && bytes.length >= 26) {
    const declaredFileSize = readU32LE(2);
    const pixelDataOffset = readU32LE(10);
    const dibHeaderSize = readU32LE(14);
    let valid = true;
    if (declaredFileSize !== 0 && declaredFileSize < 26) valid = false;
    if (pixelDataOffset < 14 + dibHeaderSize) valid = false;
    if (declaredFileSize !== 0 && pixelDataOffset >= declaredFileSize) valid = false;
    let colorPlanes, bitsPerPixel;
    if (dibHeaderSize === 12) { colorPlanes = readU16LE(22); bitsPerPixel = readU16LE(24); }
    else if (dibHeaderSize >= 40 && dibHeaderSize <= 124) {
      if (bytes.length < 30) valid = false;
      else { colorPlanes = readU16LE(26); bitsPerPixel = readU16LE(28); }
    } else valid = false;
    if (valid && colorPlanes === 1 && [1, 4, 8, 16, 24, 32].includes(bitsPerPixel)) return "image/bmp";
  }
  return null;
}
export async function detectSupportedImageMimeTypeFromFile(filePath) {
  const fd = nodeFs.openSync(String(filePath), "r");
  try {
    const buffer = Buffer.alloc(4100);
    const bytesRead = nodeFs.readSync(fd, buffer, 0, 4100, 0);
    return detectSupportedImageMimeType(buffer.subarray(0, bytesRead));
  } finally {
    try { nodeFs.closeSync(fd); } catch (_) {}
  }
}
export function isOfflineModeEnabled() {
  const value = typeof process !== "undefined" && process.env ? process.env.PI_OFFLINE : "";
  if (!value) return false;
  const lower = String(value).toLowerCase();
  return value === "1" || lower === "true" || lower === "yes";
}
function isExactNpmVersion(version) {
  return /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$/.test(String(version || ""));
}
export class DefaultPackageManager {
  constructor(options) {
    this.options = options || {};
    this.cwd = nodePath.resolve(this.options.cwd || (typeof process !== "undefined" && process.cwd ? process.cwd() : "."));
    this.agentDir = this.options.agentDir ? nodePath.resolve(String(this.options.agentDir)) : (getAgentDir() || "");
    this.settingsManager = this.options.settingsManager;
    this.progressCallback = undefined;
    this._resolved = { extensions: [], skills: [], prompts: [], themes: [], installFailures: [] };
  }
  setProgressCallback(callback) { this.progressCallback = typeof callback === "function" ? callback : undefined; }
  _emit(event) { try { if (this.progressCallback) this.progressCallback(event); } catch (_) {} }
  _projectDir() { return nodePath.join(this.cwd, CONFIG_DIR_NAME || ".pi"); }
  _baseDir(scope) {
    if (scope === "project") return this._projectDir();
    if (scope === "temporary") return this.cwd;
    return this.agentDir;
  }
  _withProgress(action, source, message, fn) {
    this._emit({ type: "start", action, source, message });
    return Promise.resolve().then(fn).then(
      (result) => { this._emit({ type: "complete", action, source }); return result; },
      (error) => {
        this._emit({ type: "error", action, source, message: error && error.message ? error.message : String(error) });
        throw error;
      }
    );
  }
  _hashName(text) {
    let h = 2166136261;
    const s = String(text || "");
    for (let i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 16777619) >>> 0; }
    return h.toString(16).padStart(8, "0");
  }
  _temporaryRoot() {
    const root = nodePath.join(this.agentDir || this.cwd, "tmp", "extensions");
    try {
      nodeFs.mkdirSync(root, { recursive: true });
      try { nodeFs.chmodSync(root, 0o700); } catch (_) {}
    } catch (_) {}
    return root;
  }
  _temporaryDir(prefix, suffix, ref) {
    const root = this._temporaryRoot();
    const safePrefix = String(prefix || "pkg").replace(/[^A-Za-z0-9._-]+/g, "_");
    const hash = this._hashName(String(prefix || "") + "-" + String(suffix || "") + (ref ? "@" + String(ref) : ""));
    const parts = [safePrefix, hash];
    if (suffix) {
      for (const seg of String(suffix).split(/[\\/]+/).filter(Boolean)) {
        parts.push(seg.replace(/[^A-Za-z0-9._-]+/g, "_"));
      }
    }
    const resolvedRoot = nodePath.resolve(root);
    const result = nodePath.resolve(resolvedRoot, ...parts);
    if (result !== resolvedRoot && !result.startsWith(resolvedRoot + nodePath.sep)) return nodePath.join(resolvedRoot, safePrefix, hash);
    return result;
  }
  _npmInstallRoot(scope, temporary) {
    if (temporary || scope === "temporary") return this._temporaryDir("npm");
    return nodePath.join(this._baseDir(scope), "npm");
  }
  _gitInstallRoot(scope) {
    if (scope === "temporary") return undefined;
    return nodePath.join(this._baseDir(scope), "git");
  }
  _isTrusted() {
    if (this.options.projectTrusted === false) return false;
    if (this.settingsManager && typeof this.settingsManager.isProjectTrusted === "function") {
      try { return this.settingsManager.isProjectTrusted() !== false; } catch (_) {}
    }
    return true;
  }
  _readJson(file) {
    try {
      if (!file || !nodeFs.existsSync(file)) return {};
      const parsed = JSON.parse(String(nodeFs.readFileSync(file, "utf-8")).replace(/^\uFEFF/, ""));
      return parsed && typeof parsed === "object" && !Array.isArray(parsed) ? parsed : {};
    } catch (_) { return {}; }
  }
  _writeJson(file, data) {
    const dir = nodePath.dirname(file);
    if (dir && !nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
    nodeFs.writeFileSync(file, JSON.stringify(data, null, 2) + "\n", "utf-8");
  }
  _settingsFile(scope) {
    if (scope === "project") return nodePath.join(this._projectDir(), "settings.json");
    if (scope === "temporary") return "";
    if (this.agentDir) return nodePath.join(this.agentDir, "settings.json");
    return "";
  }
  _configuredEntries(scope) {
    const entries = [];
    const files = scope === "project"
      ? [nodePath.join(this._projectDir(), "settings.json"), nodePath.join(this.cwd, ".pi-cpp", "settings.json")]
      : [this._settingsFile(scope)];
    const add = (packages) => {
      if (!Array.isArray(packages)) return;
      for (const item of packages) {
        if (typeof item === "string") entries.push({ source: item, scope, filtered: false, raw: item });
        else if (item && typeof item === "object" && typeof item.source === "string")
          entries.push({ source: item.source, scope, filtered: true, raw: item, filter: item });
      }
    };
    for (const file of files) add(this._readJson(file).packages);
    return entries;
  }
  _parseSource(input, scope) {
    const raw = String(input || "").trim();
    const base = this._baseDir(scope);
    if (raw.startsWith("npm:")) {
      const spec = raw.slice(4).trim();
      let name = spec, version;
      const firstSlash = spec.indexOf("/");
      const at = spec.lastIndexOf("@");
      if (at > 0 && (firstSlash < 0 || at > firstSlash)) { name = spec.slice(0, at); version = spec.slice(at + 1); }
      return { kind: "npm", original: raw, name, spec, version, pinned: !!version && isExactNpmVersion(version), identity: "npm:" + name, scope };
    }
    const isGitUrl = /^(https?|ssh|git):\/\//i.test(raw) || /^[^@\s]+@[^:\s]+:\S+/.test(raw);
    if (raw.startsWith("git:") || raw.startsWith("git+") || isGitUrl) {
      let value = raw.replace(/^git\+/, "").replace(/^git:/, "");
      let ref;
      if (value.includes("#")) { const idx = value.lastIndexOf("#"); ref = value.slice(idx + 1); value = value.slice(0, idx); }
      let host = "", repoPath = "", m;
      if ((m = /^(?:https?|ssh|git):\/\/(?:[^@/]+@)?([^/]+)\/(.+)$/i.exec(value))) { host = m[1]; repoPath = m[2]; }
      else if ((m = /^([^@\s]+)@([^:\s]+):(.+)$/.exec(value))) { host = m[2]; repoPath = m[3]; }
      else if ((m = /^([^/]+)\/(.+)$/.exec(value))) { host = m[1]; repoPath = m[2]; }
      if (host && repoPath) {
        repoPath = repoPath.replace(/\.git$/, "").replace(/^\/+|\/+$/g, "");
        const atRef = repoPath.lastIndexOf("@");
        if (!ref && atRef > 0) { ref = repoPath.slice(atRef + 1); repoPath = repoPath.slice(0, atRef); }
        const hostKey = host.replace(/^[^@]+@/, "");
        let repo;
        if (/^[^@\s]+@[^:\s]+:/i.test(value)) repo = value;
        else if (/^(https?|ssh|git):\/\//i.test(value)) repo = value;
        else repo = "https://" + hostKey + "/" + repoPath;
        return { kind: "git", original: raw, host: hostKey, path: repoPath, repo, ref, pinned: !!ref, identity: "git:" + hostKey + "/" + repoPath, scope };
      }
    }
    const resolved = nodePath.isAbsolute(raw) ? raw : nodePath.resolve(base, raw);
    let normalized = resolved;
    try { normalized = nodeFs.realpathSync(resolved); } catch (_) {}
    return { kind: "local", original: raw, path: resolved, identity: "local:" + normalized, scope, pinned: false };
  }
  _normalizeSourceForSettings(source, scope) {
    const raw = String(source || "").trim();
    if (raw.startsWith("npm:") || raw.startsWith("git:") || raw.startsWith("git+") || /^(https?|ssh|git):\/\//i.test(raw) || /^[^@\s]+@[^:\s]+:\S+/.test(raw)) return raw;
    const base = this._baseDir(scope);
    const resolved = nodePath.isAbsolute(raw) ? raw : nodePath.resolve(base, raw);
    let rel = nodePath.relative(base, resolved);
    if (!rel) rel = ".";
    return rel;
  }
  _identityOfSource(source, scope) {
    const parsed = this._parseSource(source, scope);
    return parsed.identity;
  }
  _getInstalledPathFor(parsed) {
    if (parsed.kind === "npm") return nodePath.join(this._npmInstallRoot(parsed.scope, parsed.scope === "temporary"), "node_modules", ...parsed.name.split("/"));
    if (parsed.kind === "git") {
      if (parsed.scope === "temporary") return this._temporaryDir("git-" + parsed.host, parsed.path, parsed.ref);
      return nodePath.join(this._baseDir(parsed.scope), "git", parsed.host, ...parsed.path.split("/"));
    }
    return parsed.path;
  }
  getInstalledPath(source, scope) {
    const parsed = this._parseSource(source, scope || "user");
    const target = this._getInstalledPathFor(parsed);
    try { return nodeFs.existsSync(target) ? target : undefined; } catch (_) { return undefined; }
  }
  listConfiguredPackages() {
    const result = [];
    const scopes = ["user"];
    if (this._isTrusted()) scopes.push("project");
    for (const scope of scopes) {
      for (const entry of this._configuredEntries(scope)) {
        const parsed = this._parseSource(entry.source, scope);
        const target = this._getInstalledPathFor(parsed);
        let installed = false;
        try { installed = nodeFs.existsSync(target); } catch (_) {}
        const item = { source: entry.source, scope, filtered: !!entry.filtered };
        if (installed) item.installedPath = target;
        result.push(item);
      }
    }
    return result;
  }
  _walkFiles(dir, out) {
    let entries = [];
    try { entries = nodeFs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return; }
    for (const ent of entries) {
      const name = String(ent.name || "");
      if (name === ".git" || name === "node_modules") continue;
      const full = nodePath.join(dir, name);
      let isDir = !!ent.isDirectory();
      if (ent.isSymbolicLink && ent.isSymbolicLink()) { try { isDir = nodeFs.statSync(full).isDirectory(); } catch (_) { continue; } }
      if (isDir) this._walkFiles(full, out);
      else { try { if (nodeFs.statSync(full).isFile()) out.push(full); } catch (_) {} }
    }
  }
  _globMatch(pattern, rel) {
    const p = String(pattern || "").replace(/^\/+/, "").replace(/^\.\//, "");
    const r = String(rel || "").replace(/^\/+/, "").replace(/^\.\//, "");
    if (p === r) return true;
    if (p.endsWith("/") && r.startsWith(p)) return true;
    if (!p.includes("*") && !p.includes("?")) return r === p || r.startsWith(p.replace(/\/+$/, "") + "/");
    const esc = p.replace(/[.+^${}()|[\]\\]/g, "\\$&").replace(/\*\*/g, "\u0001").replace(/\*/g, "[^/]*").replace(/\?/g, "[^/]").replace(/\u0001/g, ".*");
    try { return new RegExp("^" + esc + "$").test(r); } catch (_) { return false; }
  }
  _matchesRootPattern(root, pattern, file) {
    const rel = nodePath.relative(root, file).split(nodePath.sep).join("/");
    let raw = String(pattern || "").trim();
    if (!raw) return false;
    raw = raw.replace(/^\/+/, "").replace(/^\.\//, "");
    return this._globMatch(raw, rel);
  }
  _expandPattern(root, pattern) {
    const raw = String(pattern || "").trim();
    if (!raw) return [];
    if (raw.includes("*") || raw.includes("?")) {
      const files = []; this._walkFiles(root, files);
      return files.filter((f) => this._matchesRootPattern(root, raw, f));
    }
    const target = nodePath.resolve(root, raw);
    try {
      if (!nodeFs.existsSync(target)) return [];
      const st = nodeFs.statSync(target);
      if (st.isFile()) return [target];
      if (st.isDirectory()) {
        const files = []; this._walkFiles(target, files); return files;
      }
    } catch (_) {}
    return [];
  }
  _collectTypeFromPath(target, type) {
    let st;
    try { st = nodeFs.statSync(target); } catch (_) { return []; }
    if (st.isFile()) return [target];
    if (!st.isDirectory()) return [];
    const files = []; this._walkFiles(target, files);
    if (type === "extensions") {
      return files.filter((f) => /\.(?:[cm]?[jt]sx?)$/i.test(f) && !/\.d\.ts$/i.test(f));
    }
    if (type === "skills") return files.filter((f) => nodePath.basename(f).toLowerCase() === "skill.md");
    if (type === "prompts") return files.filter((f) => /\.md$/i.test(f));
    if (type === "themes") return files.filter((f) => /\.json$/i.test(f));
    return files;
  }
  _collectDefaultType(root, pkg, type, hasManifestFields, manifest) {
    const out = [];
    if (hasManifestFields) {
      const list = manifest && Array.isArray(manifest[type]) ? manifest[type] : [];
      for (const item of list) {
        if (typeof item !== "string" || /^[!+-]/.test(item.trim())) continue;
        for (const f of this._expandPattern(root, item)) for (const x of this._collectTypeFromPath(f, type)) out.push(x);
      }
      return Array.from(new Set(out));
    }
    const dirName = type === "prompts" ? "prompts" : type;
    const dir = nodePath.join(root, dirName);
    if (!nodeFs.existsSync(dir)) return [];
    return Array.from(new Set(this._collectTypeFromPath(dir, type)));
  }
  _collectTypeWithFilter(root, type, patterns) {
    const files = []; this._walkFiles(root, files);
    const candidates = files.filter((f) => {
      if (type === "extensions") return /\.(?:[cm]?[jt]sx?)$/i.test(f) && !/\.d\.ts$/i.test(f);
      if (type === "skills") return nodePath.basename(f).toLowerCase() === "skill.md";
      if (type === "prompts") return /\.md$/i.test(f);
      if (type === "themes") return /\.json$/i.test(f);
      return false;
    });
    const hasPositive = patterns.some((p) => typeof p === "string" && !/^[!-]/.test(p.trim()));
    const enabled = new Map();
    for (const f of candidates) enabled.set(f, !hasPositive);
    for (const raw of patterns) {
      if (typeof raw !== "string") continue;
      let pattern = raw.trim();
      if (!pattern) continue;
      let mode = "enable";
      if (pattern.startsWith("!") || pattern.startsWith("-")) { mode = "disable"; pattern = pattern.slice(1).trim(); }
      else if (pattern.startsWith("+")) { mode = "enable"; pattern = pattern.slice(1).trim(); }
      const isGlob = pattern.includes("*") || pattern.includes("?");
      for (const f of candidates) {
        const matches = isGlob ? this._matchesRootPattern(root, pattern, f)
          : (f === nodePath.resolve(root, pattern) || this._globMatch(pattern, nodePath.relative(root, f).split(nodePath.sep).join("/")));
        if (matches) enabled.set(f, mode === "enable");
      }
    }
    return Array.from(enabled.entries()).filter(([, on]) => on).map(([f]) => f);
  }
  _collectPackageResources(entry, addResource, rootOverride) {
    const parsed = this._parseSource(entry.source, entry.scope);
    const root = rootOverride || this._getInstalledPathFor(parsed);
    let exists = false;
    try { exists = nodeFs.existsSync(root) && nodeFs.statSync(root).isDirectory(); } catch (_) {}
    if (!exists) return false;
    const pkg = this._readJson(nodePath.join(root, "package.json"));
    const manifest = pkg && typeof pkg.pi === "object" && pkg.pi && !Array.isArray(pkg.pi) ? pkg.pi : undefined;
    const types = ["extensions", "skills", "prompts", "themes"];
    const hasManifestFields = !!(manifest && types.some((t) => Object.prototype.hasOwnProperty.call(manifest, t)));
    const filter = entry.filter && typeof entry.filter === "object" ? entry.filter : undefined;
    for (const type of types) {
      let files = [];
      if (filter && Array.isArray(filter[type])) files = this._collectTypeWithFilter(root, type, filter[type]);
      else if (filter && filter.autoload === false) files = [];
      else files = this._collectDefaultType(root, pkg, type, hasManifestFields, manifest);
      for (const file of Array.from(new Set(files))) {
        addResource(type, file, {
          source: entry.source, scope: entry.scope, origin: "package", baseDir: root,
          packageRoot: root, enabled: true,
        });
      }
    }
    return true;
  }
  _findAutoloadDeltaBase(entry, entries) {
    if (entry.scope !== "project" || !entry.filter || entry.filter.autoload !== false) return undefined;
    const identity = this._identityOfSource(entry.source, entry.scope);
    return entries.find((item) => item.scope === "user" && this._identityOfSource(item.source, item.scope) === identity);
  }
  _getInstalledNpmVersion(installedPath) {
    try {
      const pj = this._readJson(nodePath.join(installedPath, "package.json"));
      return typeof pj.version === "string" && pj.version ? pj.version : undefined;
    } catch (_) { return undefined; }
  }
  _compareVersions(left, right) {
    const parse = (value) => {
      const raw = String(value || "").trim().replace(/^v/, "");
      const plus = raw.indexOf("+");
      const clean = plus >= 0 ? raw.slice(0, plus) : raw;
      const dash = clean.indexOf("-");
      const core = (dash >= 0 ? clean.slice(0, dash) : clean).split(".").map((p) => parseInt(p, 10) || 0);
      const pre = dash >= 0 ? clean.slice(dash + 1) : "";
      return { core: [core[0] || 0, core[1] || 0, core[2] || 0], pre };
    };
    const a = parse(left), b = parse(right);
    for (let i = 0; i < 3; i++) { if (a.core[i] !== b.core[i]) return a.core[i] > b.core[i] ? 1 : -1; }
    if (a.pre === b.pre) return 0;
    if (!a.pre) return 1;
    if (!b.pre) return -1;
    return a.pre > b.pre ? 1 : -1;
  }
  _npmInstalledMatches(parsed, installedPath) {
    const current = this._getInstalledNpmVersion(installedPath);
    if (!current) return false;
    if (!parsed.version) return true;
    if (parsed.pinned) return current === parsed.version;
    const range = String(parsed.version);
    if (!range || range === "*" || range === "latest") return true;
    const cur = this._compareVersions(current, "0.0.0");
    let base = range;
    let mode = "";
    if (base.startsWith("^")) { mode = "^"; base = base.slice(1); }
    else if (base.startsWith("~")) { mode = "~"; base = base.slice(1); }
    else if (base.startsWith(">=")) { mode = ">="; base = base.slice(2); }
    const valid = /^\d+(\.\d+)?(\.\d+)?/.test(base);
    if (!valid) return true;
    if (mode === ">=") return this._compareVersions(current, base) >= 0;
    if (mode === "^") {
      const b = base.split(".").map((p) => parseInt(p, 10) || 0);
      if (b[0] > 0) return this._compareVersions(current, base) >= 0 && this._compareVersions(current, (b[0] + 1) + ".0.0") < 0;
      if (b[1] > 0) return this._compareVersions(current, base) >= 0 && this._compareVersions(current, "0." + (b[1] + 1) + ".0") < 0;
      return this._compareVersions(current, base) >= 0 && this._compareVersions(current, "0.0." + ((b[2] || 0) + 1)) < 0;
    }
    if (mode === "~") {
      const b = base.split(".").map((p) => parseInt(p, 10) || 0);
      return this._compareVersions(current, base) >= 0 && this._compareVersions(current, (b[0] || 0) + "." + ((b[1] || 0) + 1) + ".0") < 0;
    }
    return cur >= 0 && true;
  }
  _getLatestNpmVersion(parsed) {
    if (isOfflineModeEnabled()) return undefined;
    try {
      const result = this._run("npm", ["view", parsed.spec || parsed.name, "version", "--json"], { timeout: 20000 });
      let latest = String(result.stdout || "").trim();
      try { latest = String(JSON.parse(latest)); } catch (_) { latest = latest.replace(/^["']|["']$/g, ""); }
      if (!latest || latest === "undefined" || latest === "null") return undefined;
      return latest;
    } catch (_) { return undefined; }
  }
  _npmHasAvailableUpdate(parsed, installedPath) {
    if (isOfflineModeEnabled()) return false;
    const current = this._getInstalledNpmVersion(installedPath);
    if (!current) return false;
    const latest = this._getLatestNpmVersion(parsed);
    return !!latest && this._compareVersions(latest, current) > 0;
  }
  _hasMissingGitDependencies(targetDir) {
    const pj = this._readJson(nodePath.join(targetDir, "package.json"));
    const deps = pj && pj.dependencies && typeof pj.dependencies === "object" && !Array.isArray(pj.dependencies) ? pj.dependencies : undefined;
    if (!deps) return false;
    const nodeModules = nodePath.resolve(targetDir, "node_modules");
    return Object.keys(deps).some((name) => {
      const depPath = nodePath.resolve(nodeModules, name);
      if (!depPath.startsWith(nodeModules + nodePath.sep)) return false;
      return !nodeFs.existsSync(depPath);
    });
  }
  _getGitUpdateMarkerPath(targetDir) {
    return nodePath.join(nodePath.dirname(targetDir), "." + nodePath.basename(targetDir) + ".pi-update-incomplete");
  }
  _repairMissingGitDependencies(targetDir) {
    if (!this._hasMissingGitDependencies(targetDir)) return;
    this._installDepsSync(targetDir);
  }
  _cleanAndInstallGitDependencies(targetDir, markerPath) {
    let cleaned = true;
    try { this._run("git", ["clean", "-fdx"], { cwd: targetDir, env: this._envWithGit() }); }
    catch (error) {
      cleaned = false;
      this._emit({ type: "progress", action: "update", source: targetDir, message: "Could not remove all untracked files in " + targetDir + " (" + (error && error.message ? error.message : String(error)) + ")" });
    }
    if (nodeFs.existsSync(nodePath.join(targetDir, "package.json"))) this._installDepsSync(targetDir);
    if (cleaned) { try { nodeFs.rmSync(markerPath, { force: true }); } catch (_) {} }
  }
  _gitHead(targetDir) {
    try { return String(this._run("git", ["rev-parse", "HEAD"], { cwd: targetDir, env: this._envWithGit() }).stdout || "").trim(); }
    catch (_) { return ""; }
  }
  _installGitFresh(parsed, scope) {
    const target = this._getInstalledPathFor(parsed);
    try { if (nodeFs.existsSync(target)) nodeFs.rmSync(target, { recursive: true, force: true }); } catch (_) {}
    const gitRoot = this._gitInstallRoot(scope);
    if (gitRoot) { try { nodeFs.mkdirSync(gitRoot, { recursive: true }); const ignore = nodePath.join(gitRoot, ".gitignore"); if (!nodeFs.existsSync(ignore)) nodeFs.writeFileSync(ignore, "*\n!.gitignore\n", "utf-8"); } catch (_) {} }
    nodeFs.mkdirSync(nodePath.dirname(target), { recursive: true });
    const env = this._envWithGit();
    try {
      this._run("git", ["clone", parsed.repo, target], { env });
      if (parsed.ref) this._run("git", ["checkout", parsed.ref], { cwd: target, env });
      if (nodeFs.existsSync(nodePath.join(target, "package.json"))) this._installDepsSync(target);
    } catch (error) {
      try { nodeFs.rmSync(target, { recursive: true, force: true }); } catch (_) {}
      throw error;
    }
  }
  _updateGitTarget(parsed, scope) {
    const target = this._getInstalledPathFor(parsed);
    if (!nodeFs.existsSync(target)) { this._installGitFresh(parsed, scope); return; }
    const env = this._envWithGit();
    const marker = this._getGitUpdateMarkerPath(target);
    const before = this._gitHead(target);
    if (parsed.ref) {
      this._run("git", ["fetch", "origin", parsed.ref], { cwd: target, env });
      const targetHead = String(this._run("git", ["rev-parse", "FETCH_HEAD"], { cwd: target, env }).stdout || "").trim();
      if (before !== targetHead) {
        try { nodeFs.writeFileSync(marker, "", "utf-8"); } catch (_) {}
        this._run("git", ["reset", "--hard", "FETCH_HEAD"], { cwd: target, env });
      }
    } else {
      this._run("git", ["fetch", "--prune", "origin"], { cwd: target, env });
      let upstream = "";
      try { upstream = String(this._run("git", ["rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{upstream}"], { cwd: target, env }).stdout || "").trim(); } catch (_) { upstream = ""; }
      if (!upstream) {
        for (const cand of ["origin/HEAD", "origin/main", "origin/master"]) {
          try { this._run("git", ["rev-parse", "--verify", cand], { cwd: target, env }); upstream = cand; break; } catch (_) {}
        }
      }
      if (!upstream) throw new Error("Unable to determine git upstream for " + target);
      const targetHead = String(this._run("git", ["rev-parse", upstream + "^{commit}"], { cwd: target, env }).stdout || "").trim();
      if (before !== targetHead) {
        try { nodeFs.writeFileSync(marker, "", "utf-8"); } catch (_) {}
        this._run("git", ["reset", "--hard", upstream], { cwd: target, env });
      }
    }
    if (nodeFs.existsSync(marker)) this._cleanAndInstallGitDependencies(target, marker);
    else this._repairMissingGitDependencies(target);
  }
  async _refreshTemporaryGitSource(parsed, sourceStr, installedPath) {
    if (isOfflineModeEnabled()) return;
    try {
      if (parsed.ref && /^[0-9a-f]{7,64}$/i.test(parsed.ref)) {
        const head = this._gitHead(installedPath);
        if (head.toLowerCase().startsWith(parsed.ref.toLowerCase())) return;
      }
      await this._withProgress("pull", sourceStr, "Refreshing " + sourceStr + "...", () => Promise.resolve(this._updateGitTarget(parsed, "temporary")));
    } catch (_) {}
  }
  _installNpmSpecs(specs, scope, temporary) {
    const root = this._npmInstallRoot(scope, temporary);
    this._ensureNpmProject(root);
    const cmd = this._npmInstallArgs(root, specs, "install");
    this._run(cmd.command, cmd.args, { env: this._envWithGit() });
  }
  async _refreshTemporaryNpmSource(parsed, sourceStr, installedPath) {
    if (isOfflineModeEnabled()) return;
    try {
      if (parsed.pinned) return;
      if (!this._npmHasAvailableUpdate(parsed, installedPath)) return;
      const spec = parsed.version ? parsed.spec : parsed.name + "@latest";
      await this._withProgress("install", sourceStr, "Refreshing " + sourceStr + "...", () => Promise.resolve(this._installNpmSpecs([spec], parsed.scope, true)));
    } catch (_) {}
  }
  async _resolveEntries(entries, options) {
    const opts = options || {};
    const out = { extensions: [], skills: [], prompts: [], themes: [], installFailures: [] };
    const seen = new Set();
    for (const entry of entries) {
      const key = this._identityOfSource(entry.source, entry.scope);
      if (seen.has(key)) continue;
      seen.add(key);
      const delta = this._findAutoloadDeltaBase(entry, entries);
      const resourceEntry = delta || entry;
      const resolvedSource = resourceEntry.source;
      const resolvedScope = resourceEntry.scope;
      const parsed = this._parseSource(resolvedSource, resolvedScope);
      const addResource = (type, file, metadata) => {
        if (!out[type]) return;
        out[type].push({ path: file, enabled: metadata.enabled !== false, metadata: Object.assign({}, metadata, { source: resourceEntry.source, scope: resourceEntry.scope }) });
      };
      if (parsed.kind === "local") {
        let exists = false;
        try { exists = nodeFs.existsSync(parsed.path); } catch (_) {}
        if (!exists) {
          const failure = { source: entry.source, scope: entry.scope, message: "Package is not installed: " + entry.source };
          if (isOfflineModeEnabled()) { out.installFailures.push(failure); continue; }
          if (typeof opts.onMissing === "function") {
            const action = await opts.onMissing(entry.source);
            if (action === "skip") { out.installFailures.push(failure); continue; }
            if (action === "error") throw new Error("Package is not installed: " + entry.source);
            if (action === "install") {
              try { await this.install(entry.source, { local: entry.scope === "project" }); }
              catch (error) { failure.message = error && error.message ? error.message : String(error); out.installFailures.push(failure); continue; }
            } else throw new Error("Invalid onMissing action: " + String(action));
          } else { out.installFailures.push(failure); continue; }
        }
        try {
          const st = nodeFs.statSync(parsed.path);
          if (st.isFile()) {
            out.extensions.push({ path: parsed.path, enabled: true, metadata: { source: entry.source, scope: entry.scope, origin: "package", baseDir: nodePath.dirname(parsed.path), packageRoot: nodePath.dirname(parsed.path), enabled: true } });
          } else if (st.isDirectory()) {
            this._collectPackageResources(resourceEntry, addResource, parsed.path);
          }
        } catch (_) {}
        continue;
      }
      let installedPath = this._getInstalledPathFor(parsed);
      let exists = false;
      try { exists = nodeFs.existsSync(installedPath); } catch (_) {}
      let needsInstall = !exists;
      if (parsed.kind === "npm" && exists && !this._npmInstalledMatches(parsed, installedPath)) needsInstall = true;
      const installMissing = async () => {
        if (isOfflineModeEnabled()) return false;
        if (typeof opts.onMissing === "function") {
          const action = await opts.onMissing(resolvedSource);
          if (action === "skip") return false;
          if (action === "error") throw new Error("Missing source: " + resolvedSource);
          if (action !== "install") throw new Error("Invalid onMissing action: " + String(action));
        }
        try {
          await this._withProgress("install", resolvedSource, "Installing " + resolvedSource + "...", () => Promise.resolve(this._installSync(resolvedSource, { temporary: resolvedScope === "temporary", local: resolvedScope === "project" })));
          return true;
        } catch (error) {
          out.installFailures.push({ source: resolvedSource, scope: resolvedScope, message: error && error.message ? error.message : String(error) });
          return false;
        }
      };
      if (parsed.kind === "npm") {
        if (needsInstall) {
          const ok = await installMissing();
          if (!ok) continue;
          installedPath = this._getInstalledPathFor(parsed);
        } else if (resolvedScope === "temporary") {
          await this._refreshTemporaryNpmSource(parsed, resolvedSource, installedPath);
          installedPath = this._getInstalledPathFor(parsed);
        }
        if (!nodeFs.existsSync(installedPath)) continue;
      } else if (parsed.kind === "git") {
        if (!exists) {
          const ok = await installMissing();
          if (!ok) continue;
        } else if (resolvedScope === "temporary" && !isOfflineModeEnabled()) {
          await this._refreshTemporaryGitSource(parsed, resolvedSource, installedPath);
        }
        if (!nodeFs.existsSync(installedPath)) continue;
      }
      this._collectPackageResources(resourceEntry, addResource, installedPath);
    }
    return out;
  }
  async resolve(onMissing) {
    const entries = [];
    if (this._isTrusted()) entries.push(...this._configuredEntries("project"));
    entries.push(...this._configuredEntries("user"));
    const resolved = await this._resolveEntries(entries, { onMissing });
    this._resolved = resolved;
    return this._resolved;
  }
  async checkForAvailableUpdates() {
    if (isOfflineModeEnabled()) return [];
    const entries = [];
    if (this._isTrusted()) entries.push(...this._configuredEntries("project"));
    entries.push(...this._configuredEntries("user"));
    const seen = new Set();
    const updates = [];
    for (const entry of entries) {
      const key = this._identityOfSource(entry.source, entry.scope);
      if (seen.has(key)) continue;
      seen.add(key);
      if (this._findAutoloadDeltaBase(entry, entries)) continue;
      const parsed = this._parseSource(entry.source, entry.scope);
      if (parsed.kind === "local" || parsed.pinned) continue;
      const installedPath = this._getInstalledPathFor(parsed);
      let exists = false;
      try { exists = nodeFs.existsSync(installedPath); } catch (_) {}
      if (!exists) continue;
      try {
        if (parsed.kind === "npm" && parsed.name) {
          if (!this._npmHasAvailableUpdate(parsed, installedPath)) continue;
          updates.push({ source: entry.source, displayName: parsed.name, type: "npm", scope: entry.scope });
        } else if (parsed.kind === "git" && parsed.repo) {
          const local = this._gitHead(installedPath);
          if (!local) continue;
          const ref = parsed.ref || "HEAD";
          const remoteOut = String(this._run("git", ["ls-remote", parsed.repo, ref], { timeout: 20000 }).stdout || "").trim();
          const remote = remoteOut.split(/\s+/)[0] || "";
          if (remote && remote !== local)
            updates.push({ source: entry.source, displayName: parsed.path || entry.source, type: "git", scope: entry.scope });
        }
      } catch (_) {}
    }
    return updates;
  }
  async reload() { return this.resolve(); }
  async resolveExtensionSources(sources, options) {
    const opts = options || {};
    const scope = opts.temporary ? "temporary" : opts.local ? "project" : "user";
    const list = Array.isArray(sources) ? sources.filter((s) => typeof s === "string") : [];
    const entries = [];
    for (const source of list) {
      if (source.startsWith("builtin:")) continue;
      entries.push({ source, scope, filtered: false, raw: source });
    }
    const resolved = await this._resolveEntries(entries);
    for (const source of list) {
      if (!source.startsWith("builtin:")) continue;
      resolved.extensions.push({ path: source, enabled: true, metadata: { source: "builtin", scope, origin: "top-level" } });
    }
    return resolved;
  }
  _assertProjectTrust(scope) {
    if (scope === "project" && !this._isTrusted()) throw new Error("Project is not trusted; refusing to access project package storage");
  }
  _run(command, args, options) {
    const opts = Object.assign({ encoding: "utf-8", timeout: 120000 }, options || {});
    const result = nodeChildProcess.spawnSync(command, Array.isArray(args) ? args : [], opts);
    const stdout = result && result.stdout ? String(result.stdout) : "";
    const stderr = result && result.stderr ? String(result.stderr) : "";
    if (result && result.error) throw result.error;
    if (!result || result.status !== 0) {
      const detail = (stderr || stdout).trim();
      throw new Error(detail || (String(command) + " exited with status " + (result && result.status !== undefined ? result.status : "unknown")));
    }
    return { stdout, stderr };
  }
  _npmCommand() {
    const settings = Object.assign({}, this.settingsManager && typeof this.settingsManager.getSettings === "function" ? this.settingsManager.getSettings() : {}, this._readJson(this._settingsFile("user")));
    const raw = Array.isArray(settings.npmCommand) ? settings.npmCommand.map(String) : [];
    if (!raw.length) return { command: "npm", args: [] };
    return { command: raw[0], args: raw.slice(1) };
  }
  _ensureNpmProject(root) {
    nodeFs.mkdirSync(root, { recursive: true });
    const gi = nodePath.join(root, ".gitignore");
    if (!nodeFs.existsSync(gi)) nodeFs.writeFileSync(gi, "*\n!.gitignore\n", "utf-8");
    const pj = nodePath.join(root, "package.json");
    if (!nodeFs.existsSync(pj)) nodeFs.writeFileSync(pj, JSON.stringify({ name: "pi-extensions", private: true }, null, 2) + "\n", "utf-8");
  }
  _npmInstallArgs(root, specs, mode) {
    const npm = this._npmCommand();
    const base = String(npm.command || "npm").split(/[\\/]/).pop().toLowerCase();
    const command = npm.command || "npm";
    const args = (npm.args || []).slice();
    if (base === "pnpm") {
      if (mode === "uninstall") args.push("uninstall", ...specs, "--prefix", root);
      else args.push("install", ...specs, "--prefix", root, "--config.auto-install-peers=false", "--config.strict-peer-dependencies=false", "--config.strict-dep-builds=false", "--ignore-scripts");
    } else if (base === "bun") {
      if (mode === "uninstall") args.push("uninstall", ...specs, "--cwd", root);
      else args.push("install", ...specs, "--cwd", root, "--omit=peer", "--ignore-scripts");
    } else {
      if (mode === "uninstall") args.push("uninstall", ...specs, "--prefix", root, "--legacy-peer-deps", "--no-audit", "--no-fund");
      else args.push("install", ...specs, "--prefix", root, "--legacy-peer-deps", "--no-audit", "--no-fund", "--ignore-scripts");
    }
    return { command, args };
  }
  _envWithGit() {
    const env = Object.assign({}, typeof process !== "undefined" && process.env ? process.env : {});
    env.GIT_TERMINAL_PROMPT = "0";
    if (!env.GIT_SSH_COMMAND) env.GIT_SSH_COMMAND = "ssh -o BatchMode=yes";
    return env;
  }
  _installDepsSync(target) {
    const pj = nodePath.join(target, "package.json");
    if (!nodeFs.existsSync(pj)) return;
    const npm = this._npmCommand();
    const base = String(npm.command || "npm").split(/[\\/]/).pop().toLowerCase();
    const args = (npm.args || []).slice();
    if (base === "pnpm") args.push("install", "--prefix", target, "--prod", "--config.auto-install-peers=false", "--config.strict-peer-dependencies=false", "--config.strict-dep-builds=false", "--ignore-scripts");
    else if (base === "bun") args.push("install", "--cwd", target, "--omit=dev", "--omit=peer", "--ignore-scripts");
    else args.push("install", "--omit=dev", "--legacy-peer-deps", "--no-audit", "--no-fund", "--ignore-scripts");
    this._run(npm.command || "npm", args, { cwd: target, env: this._envWithGit() });
  }
  _installSync(source, options) {
    const opts = options || {};
    const temporary = opts.temporary === true;
    const scope = temporary || opts.scope === "temporary" ? "temporary" : opts.local ? "project" : "user";
    if (scope === "project") this._assertProjectTrust(scope);
    const parsed = this._parseSource(source, scope);
    if (parsed.kind === "local") {
      if (!nodeFs.existsSync(parsed.path)) throw new Error("Path does not exist: " + parsed.path);
      return;
    }
    const action = parsed.kind === "npm" ? "install" : "clone";
    this._emit({ type: "start", action, source });
    if (parsed.kind === "npm") {
      this._installNpmSpecs([parsed.spec], scope, temporary);
      this._emit({ type: "complete", action: "install", source });
      return;
    }
    if (nodeFs.existsSync(this._getInstalledPathFor(parsed))) {
      this._updateGitTarget(parsed, scope);
    } else {
      this._installGitFresh(parsed, scope);
    }
    this._emit({ type: "complete", action: "clone", source });
  }
  async install(source, options) {
    try { this._installSync(source, options); }
    catch (error) {
      let action = "install";
      try { const parsed = this._parseSource(source, (options || {}).local ? "project" : "user"); if (parsed.kind === "git") action = "clone"; } catch (_) {}
      this._emit({ type: "error", action, source, message: error && error.message ? error.message : String(error) });
      throw error;
    }
  }
  async installAndPersist(source, options) {
    const opts = options || {};
    await this.install(source, opts);
    this.addSourceToSettings(source, opts);
  }
  async remove(source, options) {
    const opts = options || {};
    const scope = opts.local ? "project" : "user";
    this._assertProjectTrust(scope);
    const parsed = this._parseSource(source, scope);
    if (parsed.kind === "local") return;
    const target = this._getInstalledPathFor(parsed);
    let exists = false;
    try { exists = nodeFs.existsSync(target); } catch (_) {}
    if (!exists) return;
    if (parsed.kind === "npm") {
      const root = nodePath.join(this._baseDir(scope), "npm");
      const cmd = this._npmInstallArgs(root, [parsed.name], "uninstall");
      this._run(cmd.command, cmd.args, { env: this._envWithGit() });
    } else {
      nodeFs.rmSync(target, { recursive: true, force: true });
    }
  }
  async removeAndPersist(source, options) {
    const opts = options || {};
    await this.remove(source, opts);
    return this.removeSourceFromSettings(source, opts);
  }
  _buildNoMatchingPackageMessage(source, entries) {
    const trimmed = String(source || "").trim();
    for (const entry of entries) {
      const parsed = this._parseSource(entry.source, entry.scope);
      if (parsed.kind === "npm" && (trimmed === parsed.name || trimmed === parsed.spec)) {
        return "No matching package found for " + source + ". Did you mean " + entry.source + "?";
      }
      if (parsed.kind === "git") {
        const shorthand = parsed.host + "/" + parsed.path;
        if (trimmed === shorthand || (parsed.ref && trimmed === shorthand + "@" + parsed.ref)) {
          return "No matching package found for " + source + ". Did you mean " + entry.source + "?";
        }
      }
    }
    return "No matching package found for " + source;
  }
  async _updateNpmBatch(entries, scope) {
    if (!entries.length) return;
    const sourceLabel = entries.length === 1 ? entries[0].source : scope + " npm packages";
    const message = entries.length === 1 ? "Updating " + entries[0].source + "..." : "Updating " + scope + " npm packages...";
    const specs = entries.map((entry) => entry.parsed.version ? entry.parsed.spec : entry.parsed.name + "@latest");
    await this._withProgress("update", sourceLabel, message, async () => {
      if (isOfflineModeEnabled()) return;
      this._installNpmSpecs(specs, scope, false);
    });
    for (const entry of entries) {
      if (!entry.installedVersion || !entry.targetVersion) continue;
      const installedPath = this._getInstalledPathFor(entry.parsed);
      const after = this._getInstalledNpmVersion(installedPath);
      if (after === entry.installedVersion) {
        this._emit({
          type: "progress", action: "update", source: entry.source,
          message: entry.source + " is still " + after + " (registry reports " + entry.targetVersion + "); npm registry metadata may be stale, try again in a few minutes",
        });
      }
    }
  }
  async _updateConfiguredSources(sources) {
    if (isOfflineModeEnabled() || !sources.length) return;
    const npmCandidates = [];
    const gitCandidates = [];
    for (const entry of sources) {
      const parsed = this._parseSource(entry.source, entry.scope);
      if (parsed.kind === "npm") {
        if (!parsed.pinned) npmCandidates.push(Object.assign({}, entry, { parsed }));
      } else if (parsed.kind === "git") {
        gitCandidates.push(Object.assign({}, entry, { parsed }));
      }
    }
    const npmUpdates = [];
    for (const entry of npmCandidates) {
      const installedPath = this._getInstalledPathFor(entry.parsed);
      const installedVersion = this._getInstalledNpmVersion(installedPath);
      let shouldUpdate = true;
      let targetVersion;
      if (installedVersion) {
        targetVersion = this._getLatestNpmVersion(entry.parsed);
        if (targetVersion) shouldUpdate = this._compareVersions(targetVersion, installedVersion) > 0;
      }
      if (shouldUpdate) npmUpdates.push(Object.assign({}, entry, { installedVersion, targetVersion }));
    }
    const userNpm = npmUpdates.filter((entry) => entry.scope === "user");
    const projectNpm = npmUpdates.filter((entry) => entry.scope === "project");
    const tasks = [];
    if (userNpm.length) tasks.push(this._updateNpmBatch(userNpm, "user"));
    if (projectNpm.length) tasks.push(this._updateNpmBatch(projectNpm, "project"));
    await Promise.all(tasks);
    const updated = [];
    for (const entry of npmUpdates) {
      const installedPath = this._getInstalledPathFor(entry.parsed);
      const to = this._getInstalledNpmVersion(installedPath);
      if (to !== entry.installedVersion) updated.push({ source: entry.source, type: "npm", scope: entry.scope, from: entry.installedVersion, to });
    }
    for (const entry of gitCandidates) {
      const target = this._getInstalledPathFor(entry.parsed);
      const from = this._gitHead(target);
      await this._withProgress("update", entry.source, "Updating " + entry.source + "...", () => Promise.resolve(this._updateGitTarget(entry.parsed, entry.scope)));
      const to = this._gitHead(target);
      if (from !== to) updated.push({ source: entry.source, type: "git", scope: entry.scope, from, to });
    }
    for (const pkg of updated) {
      const fmt = (value) => value === undefined ? "(none)" : pkg.type === "git" ? String(value).slice(0, 7) : String(value);
      const scopeText = pkg.scope === "project" ? " (project)" : "";
      this._emit({ type: "result", action: "update", source: pkg.source, message: pkg.source + scopeText + " " + fmt(pkg.from) + " -> " + fmt(pkg.to) });
    }
  }
  async update(source) {
    const entries = [];
    if (this._isTrusted()) entries.push(...this._configuredEntries("project"));
    entries.push(...this._configuredEntries("user"));
    let matched = false;
    const updateSources = [];
    const targetIdentity = source ? this._identityOfSource(source, "user") : undefined;
    for (const entry of entries) {
      const key = this._identityOfSource(entry.source, entry.scope);
      const isMatch = !source || key === targetIdentity || entry.source === source;
      if (source && isMatch) matched = true;
      if (source && !isMatch) continue;
      if (entry.scope === "project" && this._findAutoloadDeltaBase(entry, entries)) continue;
      updateSources.push(entry);
    }
    if (source && !matched) throw new Error(this._buildNoMatchingPackageMessage(source, entries));
    await this._updateConfiguredSources(updateSources);
  }
  addSourceToSettings(source, options) {
    const opts = options || {};
    const scope = opts.local ? "project" : "user";
    this._assertProjectTrust(scope);
    const file = this._settingsFile(scope);
    if (!file) return false;
    const data = this._readJson(file);
    const packages = Array.isArray(data.packages) ? data.packages.slice() : [];
    const normalized = this._normalizeSourceForSettings(source, scope);
    const identity = this._identityOfSource(source, scope);
    let changed = false;
    let foundIndex = -1;
    for (let i = 0; i < packages.length; i++) {
      const item = packages[i];
      const itemSource = typeof item === "string" ? item : (item && typeof item === "object" && typeof item.source === "string" ? item.source : undefined);
      if (itemSource === undefined) continue;
      const itemIdentity = this._identityOfSource(itemSource, scope);
      if (itemIdentity !== identity) continue;
      foundIndex = i;
      if (itemSource !== normalized) {
        if (typeof item === "string") packages[i] = normalized;
        else packages[i] = Object.assign({}, item, { source: normalized });
        changed = true;
      }
      break;
    }
    if (foundIndex < 0) { packages.push(normalized); changed = true; }
    if (changed) { data.packages = packages; this._writeJson(file, data); }
    return changed;
  }
  removeSourceFromSettings(source, options) {
    const opts = options || {};
    const scope = opts.local ? "project" : "user";
    this._assertProjectTrust(scope);
    const file = this._settingsFile(scope);
    if (!file) return false;
    const data = this._readJson(file);
    if (!Array.isArray(data.packages)) return false;
    const identity = this._identityOfSource(source, scope);
    const filtered = data.packages.filter((item) => {
      const itemSource = typeof item === "string" ? item : (item && typeof item === "object" && typeof item.source === "string" ? item.source : undefined);
      if (itemSource === undefined) return false;
      return this._identityOfSource(itemSource, scope) !== identity;
    });
    if (filtered.length === data.packages.length) return false;
    data.packages = filtered;
    this._writeJson(file, data);
    return true;
  }
}
export function parseSessionEntries(content) {
  const entries = [];
  const lines = String(content === undefined ? "" : content).trim().split("\n");
  for (const line of lines) {
    if (!line.trim()) continue;
    try { entries.push(JSON.parse(line)); } catch (_) {}
  }
  return entries;
}
export function parseArgs(args) {
  const list = Array.isArray(args) ? args : [];
  const messages = [], fileArgs = [], resumeFlags = [], diagnostics = [], unknownFlags = new Map();
  const result = { messages, fileArgs, resumeFlags, diagnostics, unknownFlags };
  for (let i = 0; i < list.length; i++) {
    const arg = String(list[i]);
    if (arg === "--") {
      for (const rest of list.slice(i + 1)) { if (String(rest).startsWith("@")) fileArgs.push(String(rest).slice(1)); else messages.push(String(rest)); }
      break;
    }
    if (arg === "--model" || arg === "-m") { result.model = list[++i]; continue; }
    if (arg.startsWith("--model=")) { result.model = arg.slice(8); continue; }
    if (arg === "--provider") { result.provider = list[++i]; continue; }
    if (arg.startsWith("--provider=")) { result.provider = arg.slice(11); continue; }
    if (arg.startsWith("@") && arg.length > 1) { fileArgs.push(arg.slice(1)); continue; }
    if (arg.startsWith("-")) { unknownFlags.set(arg, true); continue; }
    messages.push(arg);
  }
  return result;
}
export function getSelectListTheme() { return {}; }
export class DefaultResourceLoader {
  constructor(options) {
    this.options = options || {};
    this.cwd = nodePath.resolve(this.options.cwd || process.cwd());
    this.agentDir = this.options.agentDir ? nodePath.resolve(this.options.agentDir) : (getAgentDir() || "");
    this.settingsManager = this.options.settingsManager || SettingsManager.create(this.cwd, this.agentDir);
    this.eventBus = this.options.eventBus || createEventBus();
    this.extensionsResult = { extensions: [], errors: [], warnings: [], runtime: createExtensionRuntime() };
    this.skills = [];
    this.skillDiagnostics = [];
    this.prompts = [];
    this.promptDiagnostics = [];
    this.themes = [];
    this.themeDiagnostics = [];
    this.agentsFiles = [];
    this.systemPrompt = this.options.systemPrompt;
    this.systemPromptSourcePath = undefined;
    this.appendSystemPrompt = Array.isArray(this.options.appendSystemPrompt) ? this.options.appendSystemPrompt.slice() : [];
    this.appendSystemPromptSourcePaths = [];
    this._loaded = false;
  }
  async reload(reloadOptions) {
    const opts = reloadOptions || {};
    this._loaded = true;
    if (this.settingsManager && typeof this.settingsManager.reload === "function") {
      try { await this.settingsManager.reload(); } catch (_) {}
    }
    let preTrustExtensionsResult;
    if (typeof opts.resolveProjectTrust === "function") {
      const pre = { extensions: [], errors: [], warnings: [], runtime: createExtensionRuntime() };
      preTrustExtensionsResult = pre;
      let trusted = false;
      try { trusted = !!(await opts.resolveProjectTrust({ extensionsResult: pre })); } catch (_) { trusted = false; }
      if (this.settingsManager && typeof this.settingsManager.setProjectTrusted === "function") this.settingsManager.setProjectTrusted(trusted);
    }
    const configuredPaths = [];
    if (this.settingsManager && typeof this.settingsManager.getExtensions === "function") {
      try { configuredPaths.push(...(this.settingsManager.getExtensions() || [])); } catch (_) {}
    }
    if (Array.isArray(this.options.additionalExtensionPaths)) configuredPaths.push(...this.options.additionalExtensionPaths);
    let base;
    if (this.options.noExtensions) {
      base = { extensions: [], errors: [], warnings: [], runtime: createExtensionRuntime() };
    } else {
      try {
        const trusted = !this.settingsManager || typeof this.settingsManager.isProjectTrusted !== "function" || this.settingsManager.isProjectTrusted();
        if (trusted) {
          base = await discoverAndLoadExtensions(configuredPaths, this.cwd, this.agentDir, this.eventBus);
        } else {
          const paths = [];
          if (this.agentDir) paths.push(...discoverExtensionsInDirLocal(nodePath.join(this.agentDir, "extensions")));
          for (const p of configuredPaths) {
            const resolved = nodePath.resolve(this.cwd, String(p));
            try {
              if (nodeFs.existsSync(resolved) && nodeFs.statSync(resolved).isDirectory()) {
                const entries = resolveExtensionEntriesLocal(resolved);
                if (entries) { paths.push(...entries); continue; }
                paths.push(...discoverExtensionsInDirLocal(resolved));
                continue;
              }
            } catch (_) {}
            paths.push(resolved);
          }
          base = await loadExtensionsInternal(paths, this.cwd, this.eventBus);
        }
      } catch (error) {
        base = { extensions: [], errors: [{ path: "<extensions>", error: String(error && error.message || error) }], warnings: [], runtime: createExtensionRuntime() };
      }
    }
    if (typeof this.options.extensionsOverride === "function") {
      try {
        const overridden = await this.options.extensionsOverride(base);
        if (overridden && typeof overridden === "object") base = overridden;
      } catch (error) {
        base.errors = (base.errors || []).concat([{ path: "<extensionsOverride>", error: String(error && error.message || error) }]);
      }
    }
    this.extensionsResult = base;
    if (this.options.noSkills) {
      this.skills = []; this.skillDiagnostics = [];
    } else {
      const skillPaths = [];
      if (Array.isArray(this.options.additionalSkillPaths)) skillPaths.push(...this.options.additionalSkillPaths);
      if (this.settingsManager && typeof this.settingsManager.getSkills === "function") {
        try { skillPaths.push(...(this.settingsManager.getSkills() || [])); } catch (_) {}
      }
      let baseSkills = { skills: [], diagnostics: [] };
      try { baseSkills = loadSkills({ cwd: this.cwd, agentDir: this.agentDir, skillPaths }); } catch (_) {}
      if (typeof this.options.skillsOverride === "function") {
        try { const over = await this.options.skillsOverride(baseSkills); if (over && typeof over === "object") baseSkills = over; } catch (_) {}
      }
      this.skills = Array.isArray(baseSkills.skills) ? baseSkills.skills : [];
      this.skillDiagnostics = Array.isArray(baseSkills.diagnostics) ? baseSkills.diagnostics : [];
    }
    this.prompts = []; this.promptDiagnostics = [];
    if (!this.options.noPromptTemplates) {
      const promptPaths = [];
      if (Array.isArray(this.options.additionalPromptTemplatePaths)) promptPaths.push(...this.options.additionalPromptTemplatePaths);
      if (this.settingsManager && typeof this.settingsManager.getPrompts === "function") {
        try { promptPaths.push(...(this.settingsManager.getPrompts() || [])); } catch (_) {}
      }
      const scanPromptDir = (dir) => {
        if (!dir || !nodeFs.existsSync(dir)) return;
        let entries;
        try { entries = nodeFs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return; }
        for (const entry of entries) {
          if (!entry.name.endsWith(".md")) continue;
          const fullPath = nodePath.join(dir, entry.name);
          try {
            const parsed = parseFrontmatter(String(nodeFs.readFileSync(fullPath, "utf-8")));
            const fm = parsed.frontmatter || {};
            const content = String(parsed.body || "").trim();
            if (!content) continue;
            this.prompts.push({
              name: fm.name || entry.name.replace(/\.md$/i, ""),
              description: typeof fm.description === "string" ? fm.description : "",
              argumentHint: typeof fm["argument-hint"] === "string" ? fm["argument-hint"] : (typeof fm.argumentHint === "string" ? fm.argumentHint : undefined),
              content, filePath: fullPath,
            });
          } catch (_) {}
        }
      };
      if (this.agentDir) scanPromptDir(nodePath.join(this.agentDir, "prompts"));
      scanPromptDir(nodePath.resolve(this.cwd, CONFIG_DIR_NAME, "prompts"));
      scanPromptDir(nodePath.resolve(this.cwd, ".pi-cpp", "prompts"));
      for (const rawPath of promptPaths) {
        const resolved = nodePath.resolve(this.cwd, String(rawPath));
        try {
          if (nodeFs.existsSync(resolved)) {
            const stats = nodeFs.statSync(resolved);
            if (stats.isDirectory()) scanPromptDir(resolved);
            else if (resolved.endsWith(".md")) {
              const parsed = parseFrontmatter(String(nodeFs.readFileSync(resolved, "utf-8")));
              const fm = parsed.frontmatter || {};
              this.prompts.push({ name: fm.name || nodePath.basename(resolved, ".md"), description: typeof fm.description === "string" ? fm.description : "", argumentHint: fm["argument-hint"], content: String(parsed.body || "").trim(), filePath: resolved });
            }
          }
        } catch (_) {}
      }
      if (typeof this.options.promptsOverride === "function") {
        try { const over = await this.options.promptsOverride({ prompts: this.prompts.slice(), diagnostics: this.promptDiagnostics.slice() }); if (over) { this.prompts = over.prompts || []; this.promptDiagnostics = over.diagnostics || []; } } catch (_) {}
      }
    }
    this.themes = []; this.themeDiagnostics = [];
    if (!this.options.noThemes) {
      const themePaths = [];
      if (Array.isArray(this.options.additionalThemePaths)) themePaths.push(...this.options.additionalThemePaths);
      if (this.settingsManager && typeof this.settingsManager.getThemes === "function") {
        try { themePaths.push(...(this.settingsManager.getThemes() || [])); } catch (_) {}
      }
      const scanThemeDir = (dir) => {
        if (!dir || !nodeFs.existsSync(dir)) return;
        let entries;
        try { entries = nodeFs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return; }
        for (const entry of entries) {
          if (!entry.name.endsWith(".json")) continue;
          const fullPath = nodePath.join(dir, entry.name);
          try {
            const parsed = JSON.parse(String(nodeFs.readFileSync(fullPath, "utf-8")));
            this.themes.push(Object.assign({ name: parsed.name || entry.name.replace(/\.json$/i, ""), path: fullPath }, parsed));
          } catch (error) {
            this.themeDiagnostics.push({ type: "warning", message: String(error && error.message || error), path: fullPath });
          }
        }
      };
      if (this.agentDir) scanThemeDir(nodePath.join(this.agentDir, "themes"));
      scanThemeDir(nodePath.resolve(this.cwd, CONFIG_DIR_NAME, "themes"));
      for (const rawPath of themePaths) {
        const resolved = nodePath.resolve(this.cwd, String(rawPath));
        try { if (nodeFs.existsSync(resolved)) { if (nodeFs.statSync(resolved).isDirectory()) scanThemeDir(resolved); else { const parsed = JSON.parse(String(nodeFs.readFileSync(resolved, "utf-8"))); this.themes.push(Object.assign({ name: parsed.name || nodePath.basename(resolved, ".json"), path: resolved }, parsed)); } } } catch (_) {}
      }
      if (typeof this.options.themesOverride === "function") {
        try { const over = await this.options.themesOverride({ themes: this.themes.slice(), diagnostics: this.themeDiagnostics.slice() }); if (over) { this.themes = over.themes || []; this.themeDiagnostics = over.diagnostics || []; } } catch (_) {}
      }
    }
    this.agentsFiles = [];
    if (!this.options.noContextFiles) {
      const seen = new Set();
      const addAgents = (p) => {
        try {
          if (!p || seen.has(p) || !nodeFs.existsSync(p)) return;
          if (!nodeFs.statSync(p).isFile()) return;
          seen.add(p);
          this.agentsFiles.push({ path: p, content: String(nodeFs.readFileSync(p, "utf-8")) });
        } catch (_) {}
      };
      if (this.agentDir) addAgents(nodePath.join(this.agentDir, "AGENTS.md"));
      let cursor = this.cwd;
      for (let i = 0; i < 64; i++) {
        addAgents(nodePath.join(cursor, "AGENTS.md"));
        const parent = nodePath.dirname(cursor);
        if (!parent || parent === cursor) break;
        cursor = parent;
      }
      if (typeof this.options.agentsFilesOverride === "function") {
        try { const over = await this.options.agentsFilesOverride({ agentsFiles: this.agentsFiles.slice() }); if (over && Array.isArray(over.agentsFiles)) this.agentsFiles = over.agentsFiles; } catch (_) {}
      }
    }
    this.systemPrompt = this.options.systemPrompt;
    this.systemPromptSourcePath = undefined;
    if (this.systemPrompt === undefined) {
      const candidates = [];
      if (this.agentDir) candidates.push(nodePath.join(this.agentDir, "SYSTEM.md"));
      candidates.push(nodePath.resolve(this.cwd, CONFIG_DIR_NAME, "SYSTEM.md"));
      for (const candidate of candidates) {
        try { if (nodeFs.existsSync(candidate) && nodeFs.statSync(candidate).isFile()) { this.systemPrompt = String(nodeFs.readFileSync(candidate, "utf-8")); this.systemPromptSourcePath = candidate; break; } } catch (_) {}
      }
    }
    if (typeof this.options.systemPromptOverride === "function") {
      try { const base = this.systemPrompt; const over = await this.options.systemPromptOverride(base); if (over !== undefined) this.systemPrompt = over; } catch (_) {}
    }
    this.appendSystemPrompt = Array.isArray(this.options.appendSystemPrompt) ? this.options.appendSystemPrompt.slice() : [];
    this.appendSystemPromptSourcePaths = [];
    for (const candidate of [this.agentDir ? nodePath.join(this.agentDir, "APPEND_SYSTEM.md") : "", nodePath.resolve(this.cwd, CONFIG_DIR_NAME, "APPEND_SYSTEM.md")]) {
      try { if (candidate && nodeFs.existsSync(candidate) && nodeFs.statSync(candidate).isFile()) { this.appendSystemPrompt.push(String(nodeFs.readFileSync(candidate, "utf-8"))); this.appendSystemPromptSourcePaths.push({ path: candidate }); break; } } catch (_) {}
    }
    if (typeof this.options.appendSystemPromptOverride === "function") {
      try { const over = await this.options.appendSystemPromptOverride(this.appendSystemPrompt.slice()); if (Array.isArray(over)) this.appendSystemPrompt = over; } catch (_) {}
    }
    return this;
  }
  getExtensions() { return this.extensionsResult || { extensions: [], errors: [], runtime: createExtensionRuntime() }; }
  getSkills() { return { skills: this.skills.slice(), diagnostics: this.skillDiagnostics.slice() }; }
  getPrompts() { return { prompts: this.prompts.slice(), diagnostics: this.promptDiagnostics.slice() }; }
  getThemes() { return { themes: this.themes.slice(), diagnostics: this.themeDiagnostics.slice() }; }
  getAgentsFiles() { return { agentsFiles: this.agentsFiles.slice() }; }
  getSystemPrompt() { return this.systemPrompt; }
  getSystemPromptSource() { return this.systemPromptSourcePath ? { path: this.systemPromptSourcePath } : undefined; }
  getAppendSystemPrompt() { return this.appendSystemPrompt.slice(); }
  getAppendSystemPromptSources() { return this.appendSystemPromptSourcePaths.slice(); }
  getAgentDir() { return this.agentDir; }
  getCwd() { return this.cwd; }
  getSettingsManager() { return this.settingsManager; }
  getExtensionFactories() { return Array.isArray(this.options.extensionFactories) ? this.options.extensionFactories.slice() : []; }
  getEventBus() { return this.eventBus; }
  async extendResources(paths) {
    if (!paths) return;
    if (Array.isArray(paths.skillPaths) && paths.skillPaths.length) this.options = Object.assign({}, this.options, { additionalSkillPaths: (this.options.additionalSkillPaths || []).concat(paths.skillPaths) });
    if (Array.isArray(paths.promptPaths) && paths.promptPaths.length) this.options = Object.assign({}, this.options, { additionalPromptTemplatePaths: (this.options.additionalPromptTemplatePaths || []).concat(paths.promptPaths) });
    if (Array.isArray(paths.themePaths) && paths.themePaths.length) this.options = Object.assign({}, this.options, { additionalThemePaths: (this.options.additionalThemePaths || []).concat(paths.themePaths) });
  }
  async loadProjectTrustExtensions() {
    if (this.settingsManager && typeof this.settingsManager.setProjectTrusted === "function") this.settingsManager.setProjectTrusted(false);
    const saved = this.options.noExtensions;
    this.options = Object.assign({}, this.options, { noExtensions: false });
    await this.reload();
    return this.getExtensions();
  }
}
function sessionContentText(content, separator = "\n") {
  if (typeof content === "string") return content;
  if (!Array.isArray(content)) return "";
  return content.filter((b) => b && b.type === "text" && typeof b.text === "string").map((b) => b.text).join(separator);
}
function makeSessionId() {
  let out = "";
  const chars = "0123456789abcdef";
  for (let i = 0; i < 32; i++) out += chars[Math.floor(Math.random() * 16)];
  return out;
}
export async function createAgentSession(options) {
  const opts = options || {};
  const cwd = opts.cwd || (opts.sessionManager && opts.sessionManager.getCwd ? opts.sessionManager.getCwd() : process.cwd());
  const agentDir = opts.agentDir || getAgentDir();
  const sessionManager = opts.sessionManager || opts.session || SessionManager.inMemory(cwd);
  const settingsManager = opts.settingsManager || SettingsManager.create(cwd, agentDir, { projectTrusted: true });
  const modelRuntime = opts.modelRuntime || (opts.modelRegistry && opts.modelRegistry.runtime) || opts.modelRegistry || new ModelRuntime({});
  let resourceLoader = opts.resourceLoader || new DefaultResourceLoader({ cwd, agentDir, settingsManager });
  if (resourceLoader && typeof resourceLoader.reload === "function") {
    try { await resourceLoader.reload(); } catch (_) {}
  }
  let model = opts.model;
  let modelFallbackMessage;
  if (!model && modelRuntime && typeof modelRuntime.getModel === "function") {
    const sessionProjection = sessionManager && typeof sessionManager.buildSessionContext === "function" ? sessionManager.buildSessionContext() : {};
    const previous = sessionProjection && sessionProjection.model;
    if (previous && previous.provider) model = modelRuntime.getModel(previous.provider, previous.modelId || previous.id);
    if (!model && typeof modelRuntime.getModels === "function") {
      const list = modelRuntime.getModels();
      if (Array.isArray(list) && list.length > 0) model = list[0];
    }
  }
  if (!model) {
    model = hostDefaultModel();
    if (!model) modelFallbackMessage = "No models available. Set a model in settings.json or models.json.";
  }
  const session = new AgentSession(Object.assign({}, opts, {
    cwd, agentDir, sessionManager, settingsManager, modelRuntime, resourceLoader, model,
  }));
  return {
    session,
    model: model || session.model,
    thinkingLevel: session.thinkingLevel,
    extensionsResult: (() => {
      const res = typeof resourceLoader.getExtensions === "function" ? resourceLoader.getExtensions() : undefined;
      if (res && Array.isArray(res.extensions)) return res;
      return { extensions: Array.isArray(res) ? res : [], errors: [], warnings: [], runtime: res && res.runtime ? res.runtime : createExtensionRuntime() };
    })(),
    ...(modelFallbackMessage ? { modelFallbackMessage } : {}),
  };
}
export class UserMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class AssistantMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class CustomMessageComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export class ToolExecutionComponent extends Container { constructor(...args) { super(); this.args = args; } update() {} }
export async function convertToPng(base64Data, mimeType) {
  if (mimeType === "image/png") return { data: base64Data, mimeType };
  const result = piHost.call("ext.sync", "sdk.convertToPng", { data: String(base64Data === undefined ? "" : base64Data), mimeType: String(mimeType || "") });
  return result || null;
}
export async function resizeImage(inputBytes, mimeType, options) {
  let data = "";
  if (typeof inputBytes === "string") data = inputBytes;
  else if (inputBytes && typeof inputBytes === "object") {
    try { data = Buffer.from(inputBytes).toString("base64"); } catch (_) { data = ""; }
  }
  const result = piHost.call("ext.sync", "sdk.resizeImage", { data, mimeType: String(mimeType || ""), options: options || {} });
  return result || null;
}
export function formatDimensionNote(result) {
  if (!result || !result.wasResized) return undefined;
  const scale = result.originalWidth / result.width;
  return `[Image: original ${result.originalWidth}x${result.originalHeight}, displayed at ${result.width}x${result.height}. Multiply coordinates by ${scale.toFixed(2)} to map to original image.]`;
}
export class SessionManager {
  constructor(cwd, sessionFile, options, entries, persist) {
    const opts = options || {};
    this.cwd = cwd || process.cwd();
    this.sessionFile = sessionFile || "";
    this.sessionDir = opts.sessionDir || (this.sessionFile ? nodePath.dirname(this.sessionFile) : "");
    this._persist = persist !== false && !!this.sessionFile;
    this.header = {
      type: "session", version: 3,
      id: opts.id || makeSessionId(),
      timestamp: new Date().toISOString(),
      cwd: this.cwd,
    };
    if (opts.parentSession) this.header.parentSession = opts.parentSession;
    this._entries = [];
    this._byId = new Map();
    this.leafId = null;
    for (const entry of entries || []) this._loadEntry(entry);
    if (this._persist) this._writeFileAll();
  }
  _loadEntry(entry) {
    const copy = Object.assign({}, entry || {});
    if (!copy.type) copy.type = "custom";
    if (!copy.id) copy.id = "e" + this._entries.length + "_" + Math.random().toString(36).slice(2, 8);
    if (!copy.timestamp) copy.timestamp = new Date().toISOString();
    if (copy.parentId === undefined) copy.parentId = this.leafId;
    this._entries.push(copy);
    this._byId.set(copy.id, copy);
    this.leafId = copy.id;
    return copy;
  }
  _append(entry) {
    const record = this._loadEntry(entry);
    if (this._persist && this.sessionFile) {
      try {
        if (!nodeFs.existsSync(this.sessionFile)) this._writeFileAll();
        else nodeFs.appendFileSync(this.sessionFile, JSON.stringify(record) + "\n");
      } catch (_) {}
    }
    return record;
  }
  _writeFileAll() {
    if (!this._persist || !this.sessionFile) return;
    try {
      const dir = nodePath.dirname(this.sessionFile);
      if (dir && !nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
      let content = JSON.stringify(this.header) + "\n";
      for (const entry of this._entries) content += JSON.stringify(entry) + "\n";
      nodeFs.writeFileSync(this.sessionFile, content);
    } catch (_) {}
  }
  static create(cwd, sessionDir, options) {
    const opts = options || {};
    const dir = sessionDir || opts.sessionDir || "";
    const id = opts.id || makeSessionId();
    const file = dir ? nodePath.join(dir, id + ".jsonl") : "";
    return new SessionManager(cwd || process.cwd(), file, Object.assign({}, opts, { sessionDir: dir, id }), [], true);
  }
  static open(sessionFile, sessionDir, cwdOverride) {
    let header;
    const entries = [];
    try {
      const text = nodeFs.readFileSync(sessionFile, "utf8");
      for (const line of text.split(/\r?\n/)) {
        if (!line.trim()) continue;
        let value;
        try { value = JSON.parse(line); } catch (_) { continue; }
        if (!value || typeof value !== "object") continue;
        if (value.type === "session" && !header) header = value;
        else entries.push(value);
      }
    } catch (_) {}
    const cwd = (header && header.cwd) || cwdOverride || process.cwd();
    const dir = sessionDir || nodePath.dirname(sessionFile);
    const sm = new SessionManager(cwd, sessionFile, {
      sessionDir: dir, id: header && header.id, parentSession: header && header.parentSession,
    }, entries, false);
    if (header && header.timestamp) sm.header.timestamp = header.timestamp;
    sm._persist = true;
    return sm;
  }
  static continueFrom(cwd, sessionFile) { return SessionManager.open(sessionFile, undefined, cwd); }
  static inMemory(cwd, options, entries) {
    return new SessionManager(cwd || process.cwd(), "", options || {}, entries || [], false);
  }
  static forkFrom(file, cwd, sessionDir, options) {
    const opts = options || {};
    const source = SessionManager.open(file);
    const target = SessionManager.create(cwd || source.cwd, sessionDir, Object.assign({}, opts, {
      parentSession: opts.parentSession || file,
    }));
    const branch = source.getBranch();
    for (const entry of branch) target._loadEntry(Object.assign({}, entry));
    target.leafId = target._entries.length > 0 ? target._entries[target._entries.length - 1].id : null;
    target.flush();
    return target;
  }
  static list(dir) {
    const result = [];
    try {
      if (!dir || !nodeFs.existsSync(dir)) return result;
      for (const name of nodeFs.readdirSync(dir)) {
        if (!name.endsWith(".jsonl")) continue;
        const path = nodePath.join(dir, name);
        const sm = SessionManager.open(path, dir);
        result.push({ path, id: sm.header.id, cwd: sm.cwd, timestamp: sm.header.timestamp, header: sm.getHeader() });
      }
    } catch (_) {}
    return result;
  }
  static listAll(dir) { return SessionManager.list(dir); }
  getCustomSessionDir() { return this.sessionDir || ""; }
  isPersisted() { return !!(this._persist && this.sessionFile); }
  newSession(options) {
    const opts = options || {};
    this._entries = [];
    this._byId = new Map();
    this.leafId = null;
    this.header = {
      type: "session", version: 3, id: makeSessionId(),
      timestamp: new Date().toISOString(), cwd: this.cwd,
    };
    if (opts.parentSession) this.header.parentSession = opts.parentSession;
    if (this._persist && this.sessionDir) {
      this.sessionFile = nodePath.join(this.sessionDir, this.header.id + ".jsonl");
      this._writeFileAll();
    } else if (this._persist && this.sessionFile) {
      this._writeFileAll();
    }
    return this;
  }
  createBranchedSession(leafId) {
    const branch = this.getBranch(leafId);
    if (!branch.length && !leafId) {
      this.newSession({ parentSession: this.sessionFile || undefined });
      return this.sessionFile || "";
    }
    const branchIds = new Set(branch.map((e) => e.id));
    this._entries = this._entries.filter((e) => branchIds.has(e.id)).map((e) => Object.assign({}, e));
    this._byId = new Map(this._entries.map((e) => [e.id, e]));
    this.leafId = branch.length ? branch[branch.length - 1].id : null;
    if (this._persist && this.sessionDir) {
      const priorFile = this.sessionFile;
      this.header = Object.assign({}, this.header, {
        id: makeSessionId(), timestamp: new Date().toISOString(), parentSession: priorFile || undefined,
      });
      this.sessionFile = nodePath.join(this.sessionDir, this.header.id + ".jsonl");
      this._writeFileAll();
    }
    return this.sessionFile || "";
  }
  appendEntry(type, data) {
    if (type && typeof type === "object") return this._append(Object.assign({}, type));
    const entry = { type: String(type) };
    if (data !== undefined) entry.data = data;
    return this._append(entry);
  }
  appendMessage(message) { return this._append({ type: "message", message }); }
  appendCustom(customType, data) { return this._append({ type: "custom", customType: String(customType), data }); }
  appendCustomMessage(customType, content, display, details) {
    return this._append({ type: "custom_message", customType: String(customType), content, display: display !== false, details });
  }
  appendModelChange(provider, modelId) { return this._append({ type: "model_change", provider, modelId }); }
  appendThinkingLevelChange(thinkingLevel) { return this._append({ type: "thinking_level_change", thinkingLevel }); }
  appendCompaction(summary, firstKeptEntryId, tokensBefore, details, fromHook) {
    return this._append({ type: "compaction", summary, firstKeptEntryId, tokensBefore: Number(tokensBefore) || 0, details, fromHook });
  }
  appendBranchSummary(fromId, summary, details, fromHook) {
    return this._append({ type: "branch_summary", fromId, summary, details, fromHook });
  }
  appendLabel(targetId, label) { return this._append({ type: "label", targetId, label }); }
  appendUsage(kind, provider, model, usage, note) {
    const entry = {
      type: "usage",
      kind: String(kind === undefined || kind === null || kind === "" ? "extension" : kind),
      provider: String(provider === undefined || provider === null ? "" : provider),
      model: String(model === undefined || model === null ? "" : model),
      usage: usage && typeof usage === "object" ? usage : {},
    };
    if (note !== undefined && note !== null && String(note) !== "") entry.note = String(note);
    return this._append(entry);
  }
  appendSessionInfo(name) { return this._append({ type: "session_info", name }); }
  appendContextEdit(targetId, replacement) { return this._append({ type: "context_edit", targetId, replacement }); }
  getHeader() { return Object.assign({}, this.header); }
  getSessionId() { return this.header.id; }
  getSessionFile() { return this.sessionFile || undefined; }
  getSessionDir() { return this.sessionDir; }
  getCwd() { return this.cwd; }
  getEntries() { return this._entries.slice(); }
  getLeafId() { return this.leafId; }
  getLeafEntry() { return this.leafId ? this._byId.get(this.leafId) : undefined; }
  findEntry(id) { return this._byId.get(String(id)); }
  getEntry(id) { return this._byId.get(String(id)); }
  getParentId(id) { const entry = this._byId.get(String(id)); return entry ? entry.parentId : undefined; }
  getBranch(fromId) {
    let current = fromId !== undefined && fromId !== null ? String(fromId) : this.leafId;
    const out = [], seen = new Set();
    while (current && !seen.has(current)) {
      seen.add(current);
      const entry = this._byId.get(current);
      if (!entry) break;
      out.push(entry);
      if (entry.parentId === null || entry.parentId === undefined) break;
      current = entry.parentId;
    }
    out.reverse();
    return out;
  }
  getTree() {
    const nodes = new Map();
    for (const entry of this._entries) nodes.set(entry.id, { entry, children: [] });
    const roots = [];
    for (const entry of this._entries) {
      const node = nodes.get(entry.id);
      if (entry.parentId && nodes.has(entry.parentId)) nodes.get(entry.parentId).children.push(node);
      else roots.push(node);
    }
    return roots;
  }
  buildSessionProjection() { return buildSessionProjection(this._entries, this.leafId); }
  buildSessionContext() {
    const projection = this.buildSessionProjection();
    return {
      messages: projection.messages || [],
      thinkingLevel: projection.thinkingLevel || "off",
      model: projection.model || undefined,
      compaction: undefined,
    };
  }
  getSessionName() {
    const branch = this.getBranch();
    for (let i = branch.length - 1; i >= 0; i--) {
      const entry = branch[i];
      if (entry && entry.type === "session_info" && entry.name) return entry.name;
    }
    return undefined;
  }
  setSessionName(name) { return this.appendSessionInfo(name); }
  flush() { this._writeFileAll(); }
}
function buildSessionToolList(opts) {
  const customList = Array.isArray(opts.customTools) ? opts.customTools.filter((t) => t && t.name) : [];
  const customMap = new Map(customList.map((t) => [String(t.name), t]));
  const hostNames = hostToolList().map((t) => t && t.name).filter(Boolean);
  const defaults = ["read", "bash", "edit", "write"].filter((n) => hostNames.includes(n));
  const toolsOpt = Array.isArray(opts.tools) ? opts.tools.map(String) : undefined;
  let selected;
  if (toolsOpt && toolsOpt.length > 0 && toolsOpt.every((x) => x.startsWith("+") || x.startsWith("-"))) {
    selected = defaults.slice();
    for (const modifier of toolsOpt) {
      const name = modifier.slice(1);
      if (modifier.startsWith("+")) { if (!selected.includes(name)) selected.push(name); }
      else selected = selected.filter((x) => x !== name);
    }
  } else if (toolsOpt) {
    selected = toolsOpt.filter((x) => x.length > 0 && !x.startsWith("+") && !x.startsWith("-"));
  } else if (opts.noTools === "all" || opts.noTools === "builtin") {
    selected = [];
  } else {
    selected = defaults.slice();
  }
  const excluded = new Set(Array.isArray(opts.excludeTools) ? opts.excludeTools.map(String) : []);
  const selectedSet = new Set(selected.filter((n) => !excluded.has(n)));
  if (opts.noTools === "all") selectedSet.clear();
  const all = [], seen = new Set();
  for (const name of selected) {
    if (seen.has(name) || excluded.has(name)) continue;
    if (customMap.has(name)) { all.push(customMap.get(name)); seen.add(name); continue; }
    if (hostToolMeta(name)) { all.push(hostToolDefinition(name)); seen.add(name); }
  }
  for (const tool of customList) {
    const name = String(tool.name);
    if (seen.has(name) || excluded.has(name)) continue;
    if (opts.noTools === "all") continue;
    if (toolsOpt && !selectedSet.has(name)) continue;
    all.push(tool); seen.add(name);
  }
  return all;
}
export class AgentSession {
  constructor(options) {
    const opts = options || {};
    this.options = opts;
    this.sessionManager = opts.sessionManager || new SessionManager(opts.cwd);
    this.settingsManager = opts.settingsManager || SettingsManager.create(opts.cwd, opts.agentDir);
    this.resourceLoader = opts.resourceLoader || new DefaultResourceLoader({
      cwd: opts.cwd || this.sessionManager.getCwd(), agentDir: opts.agentDir, settingsManager: this.settingsManager,
    });
    this.modelRuntime = opts.modelRuntime || opts.modelRegistry || new ModelRuntime({});
    this._cwd = opts.cwd || (this.sessionManager.getCwd ? this.sessionManager.getCwd() : process.cwd());
    this._listeners = new Set();
    this._disposed = false;
    this._extensionFactories = [];
    this._extensionApis = [];
    this._extensionHandlers = {};
    this._extensionsApplied = false;
    this._commands = new Map();
    this._pendingNamespaces = [];
    this._extensionRunner = opts.extensionRunner || { extensions: [], errors: [], invalidate() {} };
    this._initialSystemPrompt = typeof this.resourceLoader.getSystemPrompt === "function" ? (this.resourceLoader.getSystemPrompt() || "") : "";
    const existing = this.sessionManager && typeof this.sessionManager.buildSessionContext === "function"
      ? this.sessionManager.buildSessionContext() : { messages: [] };
    const initialMessages = Array.isArray(existing.messages) ? existing.messages.slice() : [];
    let model = opts.model;
    if (!model) {
      const snap = hostSnapshot();
      if (snap.model && snap.model.id) model = normalizeModel(snap.model);
      else if (existing.model && existing.model.provider && this.modelRuntime && typeof this.modelRuntime.getModel === "function") {
        model = this.modelRuntime.getModel(existing.model.provider, existing.model.modelId || existing.model.id);
      }
      if (!model && this.modelRuntime && typeof this.modelRuntime.getModels === "function") {
        const list = this.modelRuntime.getModels();
        if (Array.isArray(list) && list.length > 0) model = list[0];
      }
      if (!model) model = hostDefaultModel();
    }
    this._tools = buildSessionToolList(opts);
    this._toolsByName = new Map(this._tools.map((t) => [String(t.name), t]));
    this._activeToolNames = this._tools.map((t) => String(t.name));
    this._thinkingLevel = opts.thinkingLevel || existing.thinkingLevel || "off";
    const self = this;
    this.agent = new Agent({
      initialState: {
        systemPrompt: this._initialSystemPrompt || undefined,
        model,
        thinkingLevel: this._thinkingLevel,
        tools: this._tools,
        messages: initialMessages,
      },
      streamFn: (m, context, o) => self._streamFn(m, context, o),
      convertToLlm: (messages) => convertToLlm(messages),
      transformContext: opts.transformContext,
      beforeToolCall: opts.beforeToolCall,
      afterToolCall: opts.afterToolCall,
    });
    this._agentUnsubscribe = this.agent.subscribe(async (event, signal) => { await this._handleAgentEvent(event, signal); });
    this._applyExtensionFactories();
  }
  static async create(options) { return new AgentSession(options || {}); }
  _toolMeta(def) {
    return {
      name: String(def.name), label: def.label === undefined ? String(def.name) : String(def.label),
      description: def.description === undefined ? "" : String(def.description),
      parameters: def.parameters || { type: "object", properties: {} },
      exposure: def.exposure || "direct",
      namespace: def.namespace, promptSnippet: def.promptSnippet,
      promptGuidelines: Array.isArray(def.promptGuidelines) ? def.promptGuidelines.slice() : undefined,
      outputSchema: def.outputSchema, reachesTools: def.reachesTools,
      defaultActive: def.defaultActive,
    };
  }
  _refreshAgentTools() {
    if (!this.agent || !this.agent._state) return;
    const active = new Set(this._activeToolNames);
    this.agent._state.tools = this._tools.filter((tool) => active.has(String(tool.name)));
  }
  _registerExtensionTool(defOrFactory) {
    let def = defOrFactory;
    if (typeof def === "function") def = def(this._extensionApis[this._extensionApis.length - 1]);
    if (!def || typeof def !== "object" || !def.name) throw new TypeError("registerTool expects a tool definition with a name");
    const name = String(def.name);
    const meta = this._toolMeta(def);
    const existingIndex = this._tools.findIndex((tool) => tool && String(tool.name) === name);
    if (existingIndex >= 0) { this._tools[existingIndex] = def; this._toolsByName.set(name, def); }
    else { this._tools.push(def); this._toolsByName.set(name, def); }
    if (def.defaultActive !== false && !this._activeToolNames.includes(name)) this._activeToolNames.push(name);
    this._refreshAgentTools();
    return meta;
  }
  _createExtensionApi() {
    const self = this;
    const api = {
      on(event, handler) {
        if (typeof handler !== "function") return () => {};
        const key = String(event);
        (self._extensionHandlers[key] ||= []).push(handler);
        return () => { const list = self._extensionHandlers[key]; if (!list) return; const idx = list.indexOf(handler); if (idx >= 0) list.splice(idx, 1); };
      },
      registerTool(def) { return self._registerExtensionTool(def); },
      registerCommand(name, options) {
        const opts = options || {};
        if (typeof opts.handler !== "function") throw new TypeError("registerCommand requires a handler");
        self._commands.set(String(name), { name: String(name), description: opts.description || "", argumentHint: opts.argumentHint || "", handler: opts.handler });
      },
      getCommands() { return [...self._commands.values()].map((cmd) => ({ name: cmd.name, description: cmd.description, argumentHint: cmd.argumentHint })); },
      registerFlag() {}, registerShortcut() {},
      registerMcpServer(name, config) { try { piHost.call("ext.sync", "mcp.register", { name: String(name), config: config === undefined ? null : config }); } catch (_) {} },
      unregisterMcpServer(name) { try { piHost.call("ext.sync", "mcp.unregister", { name: String(name) }); } catch (_) {} },
      registerProvider() {}, unregisterProvider() {}, registerVirtualModel() {}, unregisterVirtualModel() {},
      registerPendingNamespace(namespace) { self._pendingNamespaces.push(namespace); return () => { const idx = self._pendingNamespaces.indexOf(namespace); if (idx >= 0) self._pendingNamespaces.splice(idx, 1); }; },
      getPendingNamespaces() { return self._pendingNamespaces.slice(); },
      getAllTools() { return self._tools.map((tool) => self._toolMeta(tool)); },
      getActiveTools() { return self._activeToolNames.slice(); },
      setActiveTools(names) { self.setActiveToolsByName(Array.isArray(names) ? names : []); },
      getToolDefinition(name) { return self._toolsByName.get(String(name)); },
      getSettings() {
        if (self.settingsManager && typeof self.settingsManager.getSettings === "function") return self.settingsManager.getSettings() || {};
        return {};
      },
      appendEntry(type, data) {
        if (self.sessionManager && typeof self.sessionManager.appendCustom === "function") self.sessionManager.appendCustom(String(type), data);
      },
      appendUsage(record) {
        if (!self.sessionManager || typeof self.sessionManager.appendUsage !== "function") return;
        const rec = record && typeof record === "object" ? record : {};
        self.sessionManager.appendUsage(rec.kind || "extension", rec.provider || "", rec.model || "", rec.usage || {}, rec.note);
      },
      sendMessage(message, options) {
        const opts = options || {};
        const deliverAs = opts.deliverAs;
        const text = typeof message === "string" ? message : sessionContentText(message && message.content);
        if (deliverAs === "followUp" || deliverAs === "followup") return self.followUp(text);
        return self.steer(text);
      },
      sendUserMessage(text, options) { return api.sendMessage(String(text), options); },
      getCwd() { return self._cwd; },
      getAgentDir() { return self.options.agentDir || getAgentDir(); },
      getModel() { return self.model; },
      setModel(model) { return self.setModel(model); },
      getThinkingLevel() { return self.thinkingLevel; },
      setThinkingLevel(level) { return self.setThinkingLevel(level); },
      getSessionName() { return self.sessionName || ""; },
      setSessionName(name) { self.setSessionName(name); },
      events: {
        on() { return () => {}; }, off() {}, once() { return () => {}; }, emit() {},
      },
    };
    return api;
  }
  _applyExtensionFactories() {
    if (this._extensionsApplied) return;
    this._extensionsApplied = true;
    const factories = [];
    if (Array.isArray(this.options.extensionFactories)) factories.push(...this.options.extensionFactories);
    if (this.resourceLoader && typeof this.resourceLoader.getExtensionFactories === "function") {
      try {
        for (const factory of this.resourceLoader.getExtensionFactories() || []) {
          if (factory && !factories.includes(factory)) factories.push(factory);
        }
      } catch (_) {}
    }
    this._extensionFactories = factories;
    for (const factory of factories) {
      const api = this._createExtensionApi();
      this._extensionApis.push(api);
      try {
        let fn = factory;
        if (factory && typeof factory !== "function") fn = factory.default || factory.factory;
        if (typeof fn !== "function") continue;
        const result = fn(api);
        if (result && typeof result.then === "function") {
          result.catch((error) => { try { piHost.call("ext.sync", "log.error", { message: "extension factory error: " + String(error && error.message || error) }); } catch (_) {} });
        }
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "extension factory error: " + String(error && error.message || error) }); } catch (_) {}
      }
    }
  }
  async _emitExtensionHandlers(event) {
    const handlers = this._extensionHandlers[event && event.type] || [];
    let mergedResult;
    for (const handler of handlers.slice()) {
      try {
        const result = await handler(event, this._createExtensionApi());
        if (result && typeof result === "object") mergedResult = Object.assign(mergedResult || {}, result);
      } catch (error) {
        try { piHost.call("ext.sync", "log.error", { message: "extension handler error (" + event.type + "): " + String(error && error.message || error) }); } catch (_) {}
      }
    }
    return mergedResult;
  }
  _streamFn(model, context, options) {
    if (typeof this.options.streamFn === "function") return this.options.streamFn(model, context, options);
    if (this.modelRuntime && typeof this.modelRuntime.streamSimple === "function") return this.modelRuntime.streamSimple(model, context, options);
    return hostMessageStream(model, context, options);
  }
  async _handleAgentEvent(event, signal) {
    if (event && event.type === "message_end" && event.message && this.sessionManager && typeof this.sessionManager.appendMessage === "function") {
      try { this.sessionManager.appendMessage(event.message); } catch (_) {}
    }
    if (this._disposed) return;
    for (const listener of this._listeners) {
      try {
        const result = listener(event, signal);
        if (result && typeof result.then === "function") await result;
      } catch (_) {}
    }
  }
  _emit(event) {
    for (const listener of this._listeners) {
      try { const r = listener(event); if (r && typeof r.then === "function") r.catch(() => {}); } catch (_) {}
    }
  }
  get state() { return this.agent.state; }
  get messages() { return this.agent.state.messages; }
  get model() { return this.agent.state.model; }
  get thinkingLevel() { return this.agent.state.thinkingLevel; }
  get isStreaming() { return this.agent.state.isStreaming; }
  get isIdle() { return !this.agent.state.isStreaming; }
  get systemPrompt() { return this.agent.state.systemPrompt; }
  get sessionFile() { return this.sessionManager && this.sessionManager.getSessionFile ? this.sessionManager.getSessionFile() : undefined; }
  get sessionId() { return this.sessionManager && this.sessionManager.getSessionId ? this.sessionManager.getSessionId() : ""; }
  get sessionName() { return this.sessionManager && this.sessionManager.getSessionName ? this.sessionManager.getSessionName() : undefined; }
  get cwd() { return this._cwd; }
  get extensionRunner() { return this._extensionRunner; }
  get scopedModels() { return []; }
  get autoCompactionEnabled() { return false; }
  set autoCompactionEnabled(v) {}
  subscribe(listener) { this._listeners.add(listener); return () => this._listeners.delete(listener); }
  getSystemPrompt() { return this.systemPrompt; }
  getCwd() { return this._cwd; }
  setSessionName(name) { if (this.sessionManager && this.sessionManager.setSessionName) this.sessionManager.setSessionName(name); }
  getActiveToolNames() { return this._activeToolNames.slice(); }
  getCallableToolNames() { return this.getActiveToolNames(); }
  getAllTools() { return this._tools.map((t) => this._toolMeta(t)); }
  getToolDefinition(name) { return this._toolsByName.get(String(name)); }
  setActiveToolsByName(names) {
    const wanted = new Set(Array.isArray(names) ? names.map(String) : []);
    this._activeToolNames = this._tools.filter((t) => wanted.has(String(t.name))).map((t) => String(t.name));
    this._refreshAgentTools();
  }
  async prompt(text, options) {
    const opts = options || {};
    if (this.agent.state.isStreaming) {
      if (opts.streamingBehavior === "steer") await this.steer(text);
      else await this.followUp(text);
      return;
    }
    const event = { type: "before_agent_start", prompt: typeof text === "string" ? text : sessionContentText(text && text.content), systemPrompt: this.agent.state.systemPrompt, systemPromptOptions: { sections: {} } };
    const result = await this._emitExtensionHandlers(event);
    if (result && typeof result.systemPrompt === "string") this.agent._state.systemPrompt = result.systemPrompt;
    await this.agent.prompt(text);
  }
  _messageFromInput(message) {
    if (typeof message === "string") return { role: "user", content: [{ type: "text", text: message }], timestamp: Date.now() };
    return message;
  }
  async steer(message) {
    this.agent.steer(this._messageFromInput(message));
    this._emit({ type: "queue_update", steer: this.getSteeringMessages(), followUp: this.getFollowUpMessages() });
  }
  async followUp(message) {
    this.agent.followUp(this._messageFromInput(message));
    this._emit({ type: "queue_update", steer: this.getSteeringMessages(), followUp: this.getFollowUpMessages() });
  }
  clearQueue() {
    const steering = this.getSteeringMessages();
    const followUp = this.getFollowUpMessages();
    this.agent.clearAllQueues();
    this._emit({ type: "queue_update", steer: [], followUp: [] });
    return { steering, followUp };
  }
  get pendingMessageCount() { return this.agent.hasQueuedMessages() ? 1 : 0; }
  getSteeringMessages() { return this.agent.steeringQueue.messages.map((m) => typeof m === "string" ? m : sessionContentText(m.content)); }
  getFollowUpMessages() { return this.agent.followUpQueue.messages.map((m) => typeof m === "string" ? m : sessionContentText(m.content)); }
  async abort() { this.agent.abort(); }
  async waitForIdle() { await this.agent.waitForIdle(); }
  async setModel(model, options) {
    this.agent._state.model = model;
    if (this.sessionManager && typeof this.sessionManager.appendModelChange === "function") {
      try { this.sessionManager.appendModelChange(model && model.provider, model && model.id); } catch (_) {}
    }
    this._emit({ type: "model_changed", model, source: options && options.source || "set" });
  }
  async setModelByName(provider, modelId) {
    const model = this.modelRuntime && typeof this.modelRuntime.getModel === "function" ? this.modelRuntime.getModel(provider, modelId) : undefined;
    if (model) await this.setModel(model);
    return model;
  }
  setThinkingLevel(level, options) {
    this.agent._state.thinkingLevel = level;
    if (this.sessionManager && typeof this.sessionManager.appendThinkingLevelChange === "function") {
      try { this.sessionManager.appendThinkingLevelChange(level); } catch (_) {}
    }
    this._emit({ type: "thinking_level_changed", level, source: options && options.source || "set" });
  }
  getAvailableThinkingLevels() { return ["off", "minimal", "low", "medium", "high", "xhigh"]; }
  supportsThinking() { const m = this.model; return !!(m && m.reasoning); }
  getSessionStats() { return { messages: this.messages.length, sessionFile: this.sessionFile, sessionId: this.sessionId }; }
  getContextUsage() {
    if (typeof piHost === "object" && piHost && typeof piHost.call === "function") {
      try { const usage = piHost.call("ext.sync", "host.getContextUsage", {}); if (usage) return usage; } catch (_) {}
    }
    return undefined;
  }
  refreshContext() {
    if (!this.agent || !this.agent._state || !this.sessionManager || typeof this.sessionManager.buildSessionContext !== "function") return;
    const context = this.sessionManager.buildSessionContext();
    const messages = Array.isArray(context.messages) ? context.messages.filter((m) => m && m.role !== "system") : [];
    this.agent._state.messages = messages;
    if (context.thinkingLevel) this.agent._state.thinkingLevel = context.thinkingLevel;
    this._emit({ type: "context_update" });
  }
  createReplacedSessionContext() {
    const self = this;
    const api = this._createExtensionApi();
    const ctx = Object.assign(api, {
      cwd: this._cwd,
      sessionManager: this.sessionManager,
      modelRegistry: this.modelRuntime,
      get model() { return self.model; },
      get thinkingLevel() { return self.thinkingLevel; },
      get mode() { return "print"; },
      get hasUI() { return false; },
      getSignal() { return undefined; },
      get signal() { return undefined; },
      isIdle() { return self.isIdle; },
      isProjectTrusted() { return self.settingsManager && typeof self.settingsManager.isProjectTrusted === "function" ? self.settingsManager.isProjectTrusted() : true; },
      abort() { return self.abort(); },
      hasPendingMessages() { return self.pendingMessageCount > 0; },
      shutdown() { try { piHost.call("ext.sync", "host.shutdown", {}); } catch (_) {} },
      getContextUsage() { return self.getContextUsage(); },
      compact(options) { return self.compact(options && options.customInstructions); },
      getSystemPrompt() { return self.systemPrompt; },
      getSystemPromptOptions() { return { cwd: self._cwd }; },
      waitForIdle() { return self.waitForIdle(); },
      reload() { return self._sessionRuntime ? self._sessionRuntime.reloadSession() : self.reload(); },
      newSession(options) { return self._sessionRuntime ? self._sessionRuntime.newSession(options) : Promise.resolve({ cancelled: false }); },
      fork(entryId, options) { return self._sessionRuntime ? self._sessionRuntime.fork(entryId, options) : Promise.resolve({ cancelled: false }); },
      navigateTree() { return self._sessionRuntime && self._sessionRuntime.navigateTree ? self._sessionRuntime.navigateTree() : Promise.resolve({ cancelled: false }); },
      switchSession(sessionPath, options) { return self._sessionRuntime ? self._sessionRuntime.switchSession(sessionPath, options) : Promise.resolve({ cancelled: false }); },
    });
    return ctx;
  }
  async bindExtensions(bindings) {
    this._applyExtensionFactories();
    const event = { type: "session_start", reason: "startup", cwd: this._cwd, sessionManager: this.sessionManager };
    await this._emitExtensionHandlers(event);
    await this._handleAgentEvent(event, undefined);
  }
  async reload(options) {
    if (this.resourceLoader && typeof this.resourceLoader.reload === "function") {
      try { await this.resourceLoader.reload(); } catch (_) {}
    }
    const event = { type: "session_start", reason: "reload", cwd: this._cwd, sessionManager: this.sessionManager };
    await this._emitExtensionHandlers(event);
    this._emit({ type: "session_start", reason: "reload" });
  }
  async compact(customInstructions) {
    const rawSettings = this.settingsManager && typeof this.settingsManager.getSettings === "function" ? (this.settingsManager.getSettings().compaction || {}) : {};
    const settings = Object.assign({}, DEFAULT_COMPACTION_SETTINGS, rawSettings);
    const entries = this.sessionManager && typeof this.sessionManager.getEntries === "function" ? this.sessionManager.getEntries() : [];
    const preparation = prepareCompaction(entries, settings);
    if (!preparation) return undefined;
    this._emit({ type: "compaction_start", reason: "manual" });
    let result;
    try {
      result = await compact(preparation, this.model, undefined, undefined, customInstructions, undefined, this.thinkingLevel, (m, c, o) => this._streamFn(m, c, o));
    } catch (error) {
      this._emit({ type: "compaction_end", reason: "manual", result: undefined, aborted: false, willRetry: false, errorMessage: String(error && error.message || error) });
      throw error;
    }
    let appended;
    if (this.sessionManager && typeof this.sessionManager.appendCompaction === "function") {
      appended = this.sessionManager.appendCompaction(result.summary, result.firstKeptEntryId, result.tokensBefore, result.details, false);
    }
    if (this.agent && this.agent._state && this.sessionManager && typeof this.sessionManager.buildSessionContext === "function") {
      const context = this.sessionManager.buildSessionContext();
      this.agent._state.messages = (context.messages || []).filter((message) => message && message.role !== "system");
    }
    if (appended) this._emit({ type: "entry_appended", entry: appended });
    this._emit({ type: "compaction_end", reason: "manual", result, aborted: false, willRetry: false });
    return result;
  }
  abortCompaction() {}
  abortBranchSummary() {}
  dispose() {
    if (this._disposed) return;
    this._disposed = true;
    if (this._agentUnsubscribe) { try { this._agentUnsubscribe(); } catch (_) {} }
    if (this._extensionRunner && typeof this._extensionRunner.invalidate === "function") {
      try { this._extensionRunner.invalidate(); } catch (_) {}
    }
    this._listeners.clear();
  }
}
export { Text, Box, Editor, CustomEditor };
export default { VERSION, CURRENT_SESSION_VERSION, VIRTUAL_MODEL_STATE_ENTRY, migrateSessionEntries, getLatestCompactionEntry, buildContextEntries, createSyntheticSourceInfo, readStoredCredential, hasTrustRequiringProjectResources, createLocalBashOperations, Theme, buildSessionProjection, estimateTokens, shouldCompact, convertToLlm, defineTool, getAgentDir, getPackageDir, withFileMutationQueue, formatReadLineRange, formatDimensionNote, convertToPng, resizeImage, parseFrontmatter, stripFrontmatter, parseSessionEntries, parseArgs, DefaultResourceLoader, DefaultPackageManager, ProjectTrustStore, ModelRuntime, ModelRegistry, clearApiKeyCache, CredentialSynchronizationError, resolveModelReference, resolveModelScopeFromModels, resolveModelScopeWithDiagnostics, resolveCliModel, findExactModelReferenceMatch, ModelSelectorComponent, loadSkills, loadSkillsFromDir, formatSkillsForPrompt, parseSkillBlock, sessionEntryToContextMessages, truncateToVisualLines, createAgentSession, createAgentSessionServices, createAgentSessionFromServices, createAgentSessionRuntime, AgentSessionRuntime, SessionImportFileNotFoundError, createExtensionRuntime, ExtensionRunner, discoverAndLoadExtensions, loadExtensions, loadExtensionsCached, loadExtensionFromFactory, wrapRegisteredTool, wrapRegisteredTools, generateDiffString, generateUnifiedPatch, detectSupportedImageMimeType, detectSupportedImageMimeTypeFromFile, createMcpExtension, loadMcpConfig, createCodemodeExtension, createToolSearchExtension, getSelectListTheme, UserMessageComponent, AssistantMessageComponent, CustomMessageComponent, ToolExecutionComponent, BashExecutionComponent, BranchSummaryMessageComponent, CompactionSummaryMessageComponent, SkillInvocationMessageComponent, CONFIG_DIR_NAME, SHELL_COMMAND_ENV_VAR, POWERSHELL_ARGS, getShellConfig, getPowerShellConfig, cacheShellConfig, DEFAULT_COMPACTION_SETTINGS, calculateContextTokens, getLastAssistantUsage, estimateContextTokens, estimateProjectedContextTokens, findTurnStartIndex, findCutPoint, prepareCompaction, compact, generateSummary, generateSummaryWithUsage, generateBranchSummary, collectEntriesForBranchSummary, prepareBranchEntries, serializeConversation, SUMMARIZATION_SYSTEM_PROMPT, createFileOps, extractFileOpsFromMessage, computeFileLists, formatFileOperations };
)PIJS";

const char* kPiDurable = R"PIJS(
import * as nodeFs from "node:fs";
import * as nodePath from "node:path";
function unsupported(what) {
  const err = new Error(what + " is not supported by pi-cpp's @earendil-works/pi-durable shim");
  err.code = "ERR_PI_UNSUPPORTED";
  return err;
}
class DurableError extends Error {
  constructor(message) { super(message); this.name = new.target.name; }
}
export class ReadAfterWrite extends DurableError {}
export class StorageRequestError extends DurableError {}
export class SessionFailed extends DurableError {}
export class ReadOnlySession extends DurableError {}
export class ConversationBusy extends DurableError {}
export class ConversationIdle extends DurableError {}
const makeEntry = (kind) => class Entry {
  static kind = kind;
  static is(entry) { return !!entry && entry.kind === kind; }
};
export function defineEntry(kind) { return makeEntry(String(kind)); }
export const UserEntry = makeEntry("pi.user");
export const AssistantEntry = makeEntry("pi.assistant");
export const SystemEntry = makeEntry("pi.system");
export const ToolResultEntry = makeEntry("pi.tool-result");
export const ResetEntry = makeEntry("pi.reset");
export const CompactionEntry = makeEntry("pi.compaction");
export const ROOT_CONVERSATION_ID = 1;
function makeDoc(config) {
  const out = Object.assign({}, config || {});
  out.definition = out;
  out.kind = out.kind || "doc";
  out.name = out.name || out.kind;
  return out;
}
export function defineDoc(config) { return makeDoc(config); }
export function defineDocFamily(config) { return makeDoc(config); }
export function defineTask(config) {
  const def = Object.assign({}, config || {});
  if (!def.name || typeof def.name !== "string" || def.name.length === 0) throw new TypeError("Task name is required");
  def.version = def.version === undefined ? 1 : def.version;
  if (!Number.isInteger(def.version) || def.version < 1) throw new TypeError("Task " + def.name + " version must be a positive integer");
  def.phases = def.phases && typeof def.phases === "object" ? def.phases : {};
  def.definition = def;
  const task = { definition: def, name: def.name, version: def.version, phases: def.phases };
  if (def.initial !== undefined) task.initial = def.initial;
  if (def.abort !== undefined) task.abort = def.abort;
  if (def.migrate !== undefined) task.migrate = def.migrate;
  if (def.hooks !== undefined) task.hooks = def.hooks;
  return task;
}
export function defineSignal(definition) {
  const def = typeof definition === "string" ? { name: definition, version: 1 } : Object.assign({}, definition || {});
  if (!def.name || typeof def.name !== "string" || def.name.includes("/")) {
    throw new TypeError("Signal name " + JSON.stringify(def.name) + " must be non-empty, without /");
  }
  const version = def.version === undefined ? 1 : def.version;
  if (!Number.isInteger(version) || version < 1) throw new TypeError("Signal " + def.name + " version must be a positive integer");
  const token = { ...def, name: def.name, version, key(key) { if (key === undefined || key === null || String(key) === "") throw new TypeError("Signal " + def.name + " key must be non-empty"); return { signal: def.name, key: String(key) }; } };
  return token;
}
export const SubmissionSettled = defineSignal({ name: "pi.submission-settled", version: 1 });
function durableUnwrapDefinition(value) {
  if (value && typeof value === "object" && value.definition && value.definition !== value) return value.definition;
  return value;
}
function durableTaskDefinitionName(value) {
  const def = durableUnwrapDefinition(value);
  return def && def.name !== undefined ? String(def.name) : undefined;
}
export function defineExtension(config) { return Object.assign({}, config || {}); }
export function defineTool(config) { return Object.assign({}, config || {}); }
export function hook(task, handlers) { return { task, handlers }; }
export function hookTask(task, handlers) { return { task, handlers }; }
export function section(name, render, options) { return { name, render, options }; }
export function wrapSection(name, sectionDef) { return { name, section: sectionDef }; }
export function wrapTool(name, toolDef) { return { name, tool: toolDef }; }
export const CompactionTask = defineTask({ name: "compaction" });
export const GenerationTask = defineTask({ name: "generation" });
export const ToolTask = defineTask({ name: "tool" });
export const InboxDoc = makeDoc({ kind: "inbox", initial: () => ({ items: [] }) });
export const LiveDoc = makeDoc({ kind: "live", initial: () => ({ run: null }) });
export const AgentDoc = makeDoc({ kind: "agent" });
export const ProviderDoc = makeDoc({ kind: "provider" });
export const NestedCallDoc = makeDoc({ kind: "nested-call" });
export const DEFAULT_HARNESS_IDENTITY = {};
export const DEFAULT_COMPACTION_POLICY = {};
export const DEFAULT_PROGRESS_POLICY = {};
export const DEFAULT_RESTART_LIMIT = 5;
export const DEFAULT_RETRY_POLICY = {};
export const DURABLE_TELEMETRY_SCHEMA = {};
function durableClone(value) {
  if (value === undefined) return undefined;
  try { return typeof structuredClone === "function" ? structuredClone(value) : JSON.parse(JSON.stringify(value)); }
  catch (_) { return value; }
}
function durableStorageAdapter(storage, conversationId) {
  if (storage && typeof storage.load === "function" && typeof storage.save === "function") {
    return { load: async () => await storage.load(conversationId), save: async (value) => await storage.save(conversationId, value) };
  }
  if (storage && typeof storage.read === "function" && typeof storage.write === "function") {
    const key = "durable:" + String(conversationId);
    return { load: async () => await storage.read(key), save: async (value) => await storage.write(key, value) };
  }
  if (storage && typeof storage.get === "function" && typeof storage.set === "function") {
    const key = "durable:" + String(conversationId);
    return { load: async () => await storage.get(key), save: async (value) => await storage.set(key, value) };
  }
  let base = storage;
  if (base && typeof base === "object") base = base.path || base.dir || base.file || base.directory;
  if (!base || typeof base !== "string") {
    base = globalThis.process && globalThis.process.env && globalThis.process.env.PI_DURABLE_DIR
      ? globalThis.process.env.PI_DURABLE_DIR
      : nodePath.join(process.cwd(), ".pi-durable");
  }
  let file = String(base);
  if (!file.endsWith(".json")) file = nodePath.join(file, "durable-" + encodeURIComponent(String(conversationId)) + ".json");
  return {
    file,
    async load() {
      if (!nodeFs.existsSync(file)) return undefined;
      const text = String(nodeFs.readFileSync(file, "utf-8")).replace(/^\uFEFF/, "");
      return text.trim() ? JSON.parse(text) : undefined;
    },
    async save(value) {
      const dir = nodePath.dirname(file);
      if (!nodeFs.existsSync(dir)) nodeFs.mkdirSync(dir, { recursive: true });
      const payload = JSON.stringify(value, null, 2) + "\n";
      const tmp = file + ".tmp-" + (globalThis.process ? process.pid : 0) + "-" + Date.now();
      nodeFs.writeFileSync(tmp, payload, "utf-8");
      try { nodeFs.renameSync(tmp, file); }
      catch (_) {
        nodeFs.writeFileSync(file, payload, "utf-8");
        try { if (nodeFs.unlinkSync) nodeFs.unlinkSync(tmp); } catch (__) {}
      }
    },
  };
}
export function createFileStorage(path) {
  return { path: path || undefined, read: async (key) => durableStorageAdapter(path || undefined, String(key).replace(/^durable:/, "")).load(), write: async (key, value) => durableStorageAdapter(path || undefined, String(key).replace(/^durable:/, "")).save(value) };
}
export async function configure(tx, conversationId, change) {
  const storage = tx && typeof tx === "object" && tx.storage ? tx.storage : tx;
  const adapter = durableStorageAdapter(storage, conversationId === undefined ? ROOT_CONVERSATION_ID : conversationId);
  const loaded = await adapter.load();
  const current = loaded && typeof loaded === "object" ? loaded : { conversationId: conversationId === undefined ? ROOT_CONVERSATION_ID : conversationId, docs: {}, entries: [] };
  let next;
  if (typeof change === "function") {
    const draft = durableClone(current);
    const result = await change(draft);
    next = result === undefined ? draft : result;
  } else if (change && typeof change === "object") {
    next = Object.assign({}, durableClone(current), change);
  } else {
    next = durableClone(current);
  }
  if (!next || typeof next !== "object") throw new TypeError("pi-durable configure: change must produce an object");
  if (next.conversationId === undefined) next.conversationId = conversationId === undefined ? ROOT_CONVERSATION_ID : conversationId;
  next.updatedAt = new Date().toISOString();
  await adapter.save(next);
  return next;
}
export class Harness {
  static async open(storage, options, context) {
    const harness = new Harness(storage, options, context);
    await harness.load();
    return harness;
  }
  constructor(storage, options, context) {
    const opts = options || {};
    const ctx = context || {};
    this.storage = storage;
    this.options = opts;
    this.context = ctx;
    this.conversationId = opts.conversationId !== undefined ? opts.conversationId : (ctx.conversationId !== undefined ? ctx.conversationId : ROOT_CONVERSATION_ID);
    this.registry = opts.registry || ctx.registry || createRegistry();
    this.adapter = durableStorageAdapter(storage, this.conversationId);
    this.state = { conversationId: this.conversationId, docs: {}, entries: [], meta: {}, tasks: {}, submissions: {}, conversations: {} };
    this.dirty = false;
    this.loaded = false;
    this._closed = false;
    this._lock = Promise.resolve();
    this._taskRuns = new Map();
    this._taskWaiters = new Map();
    this._idleWaiters = [];
    this._graphObservers = new Set();
    this._timers = new Set();
    this._controllers = new Map();
    this._aborting = new Set();
    this._sleepTimers = new Map();
    this._reports = [];
  }
  report(error, info = {}) {
    const entry = {
      ...(info && typeof info === "object" ? info : {}),
      message: error && error.message !== undefined ? String(error.message) : String(error),
      timestamp: this._now(),
    };
    this._reports.push(entry);
    if (this._reports.length > 100) this._reports.shift();
    const callback = (this.options && typeof this.options.onReport === "function" && this.options.onReport) ||
      (typeof this.context.onReport === "function" && this.context.onReport) ||
      (typeof this.onReport === "function" && this.onReport);
    if (callback) { try { callback(error, entry); } catch (_) {} }
    for (const cb of Array.from(this._graphObservers)) { try { cb(this._taskGraph()); } catch (_) {} }
  }
  async load() {
    const raw = await this.adapter.load();
    const state = raw && typeof raw === "object" ? durableClone(raw) : {};
    this.state = {
      conversationId: state.conversationId !== undefined ? state.conversationId : this.conversationId,
      docs: state.docs && typeof state.docs === "object" ? state.docs : {},
      entries: Array.isArray(state.entries) ? state.entries : [],
      meta: state.meta && typeof state.meta === "object" ? state.meta : {},
      tasks: state.tasks && typeof state.tasks === "object" ? state.tasks : {},
      submissions: state.submissions && typeof state.submissions === "object" ? state.submissions : {},
      conversations: state.conversations && typeof state.conversations === "object" ? state.conversations : {},
    };
    let maxTask = 0;
    for (const id of Object.keys(this.state.tasks)) { const n = Number(id); if (Number.isFinite(n) && n > maxTask) maxTask = n; }
    let maxSub = 0;
    for (const id of Object.keys(this.state.submissions)) { const n = Number(id); if (Number.isFinite(n) && n > maxSub) maxSub = n; }
    if (!Number.isFinite(Number(this.state.meta.nextTaskId))) this.state.meta.nextTaskId = maxTask + 1;
    if (!Number.isFinite(Number(this.state.meta.nextSubmissionId))) this.state.meta.nextSubmissionId = maxSub + 1;
    if (this.registry && typeof this.registry.entries === "function") {
      for (const [name, rawDef] of this.registry.entries()) {
        const def = durableUnwrapDefinition(rawDef);
        if (!def || def.phases || def.name === "doc") continue;
        if (Object.prototype.hasOwnProperty.call(this.state.docs, name)) continue;
        let initial;
        if (def && typeof def.initial === "function") initial = def.initial();
        else if (def && def.initial !== undefined) initial = durableClone(def.initial);
        if (initial !== undefined) this.state.docs[name] = initial;
      }
    }
    this.loaded = true;
    return this;
  }
  snapshot() { return durableClone(this.state); }
  getDoc(name) { return this.state.docs[name]; }
  async setDoc(name, value) {
    this.state.docs[name] = value;
    await this.save();
    return value;
  }
  async updateDoc(name, updater) {
    const next = await updater(this.getDoc(name));
    return await this.setDoc(name, next);
  }
  appendEntry(entry) {
    this.state.entries.push(entry);
    this.dirty = true;
    return entry;
  }
  _now() { return typeof this.options.now === "function" ? Number(this.options.now()) : Date.now(); }
  _withLock(fn) {
    const next = this._lock.then(fn);
    this._lock = next.catch(() => {});
    return next;
  }
  _setTimer(fn, delayMs) {
    let handle = null;
    const timer = setTimeout(() => { this._timers.delete(cancel); try { fn(); } catch (_) {} }, Math.max(0, Number(delayMs) || 0));
    if (timer && typeof timer.unref === "function") timer.unref();
    const cancel = () => { this._timers.delete(cancel); clearTimeout(timer); };
    this._timers.add(cancel);
    return cancel;
  }
  _taskDefinition(task) {
    if (!task) return undefined;
    let raw;
    if (this.registry && typeof this.registry.get === "function") raw = this.registry.get(task.kind);
    else if (this.registry && typeof this.registry === "object") raw = this.registry[task.kind];
    return durableUnwrapDefinition(raw);
  }
  _registrySnapshot() {
    const entries = [];
    if (this.registry && typeof this.registry.entries === "function") for (const [name, raw] of this.registry.entries()) entries.push([name, durableUnwrapDefinition(raw)]);
    return {
      get(name) { const found = entries.find(([n]) => n === name); return found ? found[1] : undefined; },
      has(name) { return entries.some(([n]) => n === name); },
      list() { return entries.map(([, d]) => d); },
      definitions() { return entries.map(([, d]) => d); },
    };
  }
  _isTerminal(task) { return !!task && task.state && task.state.status === "terminal"; }
  _restartLimit(def) {
    const raw = this.options && this.options.settings && this.options.settings.restartLimit !== undefined
      ? this.options.settings.restartLimit
      : (this.options && this.options.restartLimit !== undefined ? this.options.restartLimit : DEFAULT_RESTART_LIMIT);
    let limit = Number(raw);
    if (!Number.isFinite(limit)) limit = DEFAULT_RESTART_LIMIT;
    limit = Math.floor(limit);
    return limit < 1 ? 1 : limit;
  }
  _isIdle() {
    for (const task of Object.values(this.state.tasks)) {
      if (task.background) continue;
      const status = task.state && task.state.status;
      if (status !== "terminal") return false;
    }
    return true;
  }
  _notifyIdle() {
    if (!this._isIdle()) return;
    const waiters = this._idleWaiters.slice();
    this._idleWaiters.length = 0;
    for (const resolve of waiters) { try { resolve(); } catch (_) {} }
  }
  _taskGraph() {
    const tasks = Object.values(this.state.tasks).map((task) => ({ id: task.id, kind: task.kind, conversationId: task.conversationId, owner: task.owner, background: !!task.background, status: task.state.status, outcome: task.state.outcome, abortRequested: !!task.abortRequested, state: durableClone(task.state) }));
    return { nodes: tasks, tasks, edges: tasks.filter((t) => t.owner !== undefined).map((t) => ({ from: t.id, to: t.owner, kind: "owns" })) };
  }
  _emitGraph() {
    if (this._graphObservers.size === 0) return;
    const graph = this._taskGraph();
    for (const observer of Array.from(this._graphObservers)) { try { if (typeof observer === "function") observer(durableClone(graph)); else if (observer && typeof observer.next === "function") observer.next(durableClone(graph)); } catch (_) {} }
  }
  async save() {
    this.state.updatedAt = new Date().toISOString();
    await this.adapter.save(durableClone(this.state));
    this.dirty = false;
    this._emitGraph();
    this._notifyIdle();
    return this.state;
  }
  _resolveTaskWaiters(key, task) {
    const waiters = this._taskWaiters.get(key);
    if (!waiters) return;
    this._taskWaiters.delete(key);
    for (const resolve of waiters) { try { resolve(durableClone(task)); } catch (_) {} }
  }
  async _settleLocked(key, task) {
    if (!task.state || task.state.status !== "terminal") return;
    if (task.endedAt === undefined) task.endedAt = this._now();
  }
  async _finalizeTask(key) {
    let resolved = null;
    const dependents = new Set();
    await this._withLock(async () => {
      let changed = true;
      while (changed) {
        changed = false;
        for (const [taskKey, task] of Object.entries(this.state.tasks)) {
          if (!task || !task.state) continue;
          if (task.state.status === "completing") {
            const liveChildren = Object.values(this.state.tasks).some((t) => t && t !== task && t.owner !== undefined && String(t.owner) === taskKey && t.state && t.state.status !== "terminal");
            if (liveChildren) continue;
            task.state = { status: "terminal", outcome: task.state.outcome };
            changed = true;
          }
          if (task.state.status === "terminal") {
            if (task.endedAt === undefined) task.endedAt = this._now();
            this._resolveTaskWaiters(taskKey, task);
            if (String(taskKey) === String(key)) resolved = durableClone(task);
            for (const other of Object.values(this.state.tasks)) {
              if (other && other.state && other.state.status === "waiting") dependents.add(String(other.id));
            }
          }
        }
      }
      await this.save();
    });
    for (const id of dependents) this._scheduleTask(id);
    return resolved;
  }
  _applyNextState(task, next, def) {
    if (!next || typeof next !== "object" || typeof next.status !== "string") throw new TypeError("Invalid next task state");
    const allowed = ["pending", "running", "waiting", "sleeping", "completing", "terminal"];
    if (!allowed.includes(next.status)) throw new TypeError("Invalid task state status: " + next.status);
    if (next.status === "running" || next.status === "pending") {
      if (!next.checkpoint || typeof next.checkpoint !== "object" || typeof next.checkpoint.phase !== "string") throw new TypeError("Task checkpoint requires a phase");
      if (def && def.phases && next.checkpoint.phase !== "" && !Object.prototype.hasOwnProperty.call(def.phases, next.checkpoint.phase)) throw new TypeError("Unknown task phase: " + next.checkpoint.phase);
    }
    if (next.status === "waiting") {
      if (!Array.isArray(next.on)) throw new TypeError("Waiting task requires on[]");
      const policy = next.policy || "allSettled";
      if (!["failFast", "allSettled", "any"].includes(policy)) throw new TypeError("Unknown join policy: " + policy);
      next = Object.assign({}, next, { policy });
    }
    if (next.status === "sleeping") {
      if (!next.checkpoint || typeof next.checkpoint !== "object") throw new TypeError("Sleeping task requires checkpoint");
      if (next.until === undefined && (!Array.isArray(next.signals) || next.signals.length === 0)) throw new TypeError("Sleeping task requires until or signals");
    }
    if (next.status === "completing" || next.status === "terminal") {
      const outcomes = ["completed", "failed", "aborted", "orphaned", "faulted"];
      if (!next.outcome || !outcomes.includes(next.outcome.status)) throw new TypeError("Invalid task outcome");
    }
    task.state = durableClone(next);
  }
  _makeTx() {
    const self = this;
    return {
      getDoc(name) { return self.state.docs[name]; },
      setDoc(name, value) { self.state.docs[name] = durableClone(value); return value; },
      updateDoc(name, updater) { const current = self.state.docs[name]; const next = updater(current); if (next !== undefined) self.state.docs[name] = durableClone(next); return self.state.docs[name]; },
      deleteDoc(name) { delete self.state.docs[name]; },
      snapshot() { return durableClone(self.state.docs); },
    };
  }
  _signalInfo(token, key) {
    const name = typeof token === "string" ? token : (token && token.name ? String(token.name) : "");
    let keyName;
    if (token && typeof token === "object" && typeof token.key === "function") {
      const made = token.key(key);
      keyName = made && typeof made === "object" ? String(made.key) : String(made);
    } else keyName = String(key);
    return { name, key: keyName, memo: "pi.signal." + name + "/" + keyName };
  }
  _makeRuntime(key, task, def, controller, isActive, abortMode) {
    const self = this;
    const taskId = task.id;
    const conversationId = task.conversationId;
    const runtime = {
      taskId, conversationId, signal: controller.signal,
      registry: this._registrySnapshot(),
      settings: this.options.settings || {},
      models: this.options.models || {},
      now: () => self._now(),
      async agent() { return typeof self.options.agent === "function" ? await self.options.agent() : self.options.agent; },
      async env() { return typeof self.options.env === "function" ? await self.options.env() : self.options.env; },
      report(error, from) { self.report(error, Object.assign({ kind: "task_error", task: { id: taskId, kind: task.kind } }, from && from.kind ? from : {})); },
      hooks: {
        async each(name, invoke) {
          const hooks = def && def.hooks ? def.hooks[name] : undefined;
          const list = Array.isArray(hooks) ? hooks : (typeof hooks === "function" ? [hooks] : []);
          for (const handler of list) await invoke(handler);
        },
      },
      setTimer(callback, delayMs) { return self._setTimer(callback, delayMs); },
      async commit(change, context, options) { return await self._runtimeCommit(key, controller, isActive, def, change, context, abortMode); },
      async memo(name, candidate, context) {
        const twoArgRead = arguments.length === 2 && (candidate === undefined || candidate === null || (typeof candidate === "object" && (candidate.signal !== undefined || candidate.conversationId !== undefined)));
        return await self._withLock(async () => {
          const currentTask = self.state.tasks[key];
          if (!currentTask) throw new Error("Task not found");
          currentTask.memos = currentTask.memos && typeof currentTask.memos === "object" ? currentTask.memos : {};
          if (twoArgRead) return currentTask.memos[name] === undefined ? undefined : durableClone(currentTask.memos[name]);
          if (Object.prototype.hasOwnProperty.call(currentTask.memos, name)) return durableClone(currentTask.memos[name]);
          currentTask.memos[name] = durableClone(candidate);
          await self.save();
          return durableClone(candidate);
        });
      },
      async readSignal(token, signalKey, context) {
        return await self._withLock(async () => {
          const currentTask = self.state.tasks[key];
          if (!currentTask || !currentTask.memos) return undefined;
          const info = self._signalInfo(token, signalKey);
          const memo = currentTask.memos[info.memo];
          if (memo === undefined) return undefined;
          if (memo && memo.expired) return { kind: "expired" };
          let value = memo && typeof memo === "object" && Object.prototype.hasOwnProperty.call(memo, "value") ? memo.value : memo;
          const storedVersion = memo && typeof memo === "object" && memo.version !== undefined ? memo.version : 1;
          const tokenVersion = token && token.version !== undefined ? token.version : storedVersion;
          if (storedVersion !== tokenVersion) {
            if (storedVersion > tokenVersion) throw new Error("Signal " + info.name + " value has version " + storedVersion + ", newer than " + tokenVersion);
            if (!token || typeof token.migrate !== "function") throw new Error("Signal " + info.name + " has no migration from version " + storedVersion);
            value = await token.migrate(value, storedVersion);
          }
          return { kind: "value", value: durableClone(value) };
        });
      },
      async getTask(id) { return await self.getTask(id); },
      async waitForTask(id) { return await self.waitForTask(id); },
      async abortOwned(id) {
        const target = self.state.tasks[String(id)];
        if (!target) throw new Error("Unknown task: " + id);
        if (String(target.owner) !== String(taskId)) throw new Error("Task " + id + " is not owned by " + taskId);
        await self.abortTask(id, {});
        return await self.waitForTask(id);
      },
      async ownedTasks() { return Object.values(self.state.tasks).filter((t) => t.owner !== undefined && String(t.owner) === String(taskId) && !self._isTerminal(t)).map(durableClone); },
      async outcomes(ids) {
        const out = [];
        for (const id of ids) {
          const t = self.state.tasks[String(id)];
          if (!t || !self._isTerminal(t)) throw new Error("Task " + id + " is not terminal");
          out.push(durableClone(t.state.outcome));
        }
        return out;
      },
      async conversation(id) { return self._conversationHandle(id); },
      async entry(id) { const found = self.state.entries.find((e) => String(e.id) === String(id)); return found ? durableClone(found) : undefined; },
      async entries(query = {}, limit = 100, cursor) {
        const list = self.state.entries.filter((e) => query.conversationId === undefined || String(e.conversationId) === String(query.conversationId));
        const start = cursor && cursor.offset !== undefined ? Number(cursor.offset) : 0;
        const items = list.slice(start, start + limit);
        return { items: durableClone(items), next: start + limit < list.length ? { offset: start + limit } : undefined };
      },
      async context(id, context, options) { return { entries: durableClone(self.state.entries), messages: [] }; },
      async sleepUntil(until, checkpoint, context) {
        const cp = checkpoint !== undefined ? checkpoint : task.state.checkpoint;
        return await self._runtimeCommit(key, controller, isActive, def, () => ({ status: "sleeping", until, checkpoint: cp }), context);
      },
    };
    return runtime;
  }
  async _runtimeCommit(key, controller, isActive, def, change, context, abortMode = false) {
    return await this._withLock(async () => {
      if (this._closed) throw new Error("Harness is closed");
      if (!isActive() || controller.signal.aborted) throw new Error("Task invocation ended");
      const task = this.state.tasks[key];
      if (!task) throw new Error("Task not found");
      if (task.state.status === "terminal" || task.state.status === "completing") throw new Error("Task is terminal");
      if (task.abortRequested && !abortMode) throw new Error("Task is abort-marked");
      const previousState = durableClone(this.state);
      const tx = this._makeTx();
      try {
        const result = await change(tx, durableClone(task));
        if (result && typeof result === "object") {
          if (typeof result.status === "string") this._applyNextState(task, result, def);
          else if (typeof result.phase === "string") this._applyNextState(task, { status: "running", checkpoint: result }, def);
        }
        await this.save();
      } catch (error) {
        this.state = previousState;
        throw error;
      }
    });
  }
  _waitReady(task) {
    const on = Array.isArray(task.state.on) ? task.state.on : [];
    const policy = task.state.policy || "allSettled";
    const records = on.map((id) => this.state.tasks[String(id)]);
    const terminal = (t) => !!t && this._isTerminal(t);
    const ended = records.filter((t) => terminal(t)).map((t) => t.id);
    if (policy === "any") return ended.length > 0 ? { ready: true, ended } : { ready: false };
    if (policy === "failFast") {
      const failed = records.filter((t) => terminal(t) && t.state.outcome && t.state.outcome.status !== "completed");
      if (failed.length > 0) {
        const abortIds = [];
        for (const t of records) if (t && !terminal(t)) { t.abortRequested = true; abortIds.push(String(t.id)); }
        return { ready: true, ended, abortIds };
      }
    }
    return records.length > 0 && records.every(terminal) ? { ready: true, ended } : { ready: false };
  }
  _sleepReady(task) {
    const signals = Array.isArray(task.state.signals) ? task.state.signals : [];
    const memos = task.memos && typeof task.memos === "object" ? task.memos : {};
    const tokenInfo = (token) => {
      if (token && typeof token === "object" && token.signal !== undefined) return { name: String(token.signal), key: String(token.key), version: token.version !== undefined ? token.version : 1, memo: token.memo };
      if (typeof token === "string") { const parts = token.split("/"); return { name: parts[0], key: parts.slice(1).join("/"), version: 1, memo: token }; }
      return null;
    };
    for (const token of signals) {
      const rawInfo = tokenInfo(token);
      if (!rawInfo) continue;
      const name = rawInfo.name;
      const key = rawInfo.key;
      const memoName = "pi.signal." + name + "/" + key;
      const memo = memos[memoName];
      if (memo && !memo.expired && !memo.consumed) {
        memo.consumed = true;
        return { ready: true, wake: { reason: "signal", signal: name, key } };
      }
      if (memo && memo.expired) return { ready: true, wake: { reason: "expired" } };
    }
    if (task.state.until !== undefined && this._now() >= Number(task.state.until)) {
      for (const token of signals) {
        const rawInfo = tokenInfo(token);
        if (!rawInfo) continue;
        const memoName = "pi.signal." + rawInfo.name + "/" + rawInfo.key;
        if (!Object.prototype.hasOwnProperty.call(memos, memoName)) memos[memoName] = { version: rawInfo.version, expired: true };
      }
      task.memos = memos;
      return { ready: true, wake: { reason: signals.length > 0 ? "expired" : "time" } };
    }
    return { ready: false };
  }
  async _runTask(id) {
    const key = String(id);
    while (!this._closed) {
      let action;
      await this._withLock(async () => {
        const task = this.state.tasks[key];
        if (!task || this._isTerminal(task) || task.state.status === "completing") { action = { kind: "stop" }; return; }
        if (task.abortRequested) {
          if (this._aborting.has(key)) { action = { kind: "stop" }; return; }
          const abortDef = this._taskDefinition(task);
          if (!abortDef) {
            if (task.abortReason === "restart") { action = { kind: "stop" }; return; }
            task.state = { status: "terminal", outcome: { status: "orphaned", reason: "missing_task" } };
            task.endedAt = task.endedAt === undefined ? this._now() : task.endedAt;
            await this.save();
            action = { kind: "finalize" };
            return;
          }
          this._aborting.add(key);
          task.startedAt = task.startedAt === undefined ? this._now() : task.startedAt;
          await this.save();
          action = { kind: "abort", task, def: abortDef };
          return;
        }
        if (task.state.status === "waiting") {
          const state = this._waitReady(task);
          if (!state.ready) { action = { kind: "stop" }; return; }
          const checkpoint = task.state.checkpoint;
          task.state = { status: "pending", checkpoint, wake: { reason: "tasks", ended: state.ended } };
          await this.save();
          action = { kind: "continue", abortIds: state.abortIds || [] };
          return;
        }
        if (task.state.status === "sleeping") {
          const state = this._sleepReady(task);
          if (!state.ready) {
            const until = task.state.until;
            if (until !== undefined && !this._sleepTimers.has(key)) {
              const cancel = this._setTimer(() => { this._sleepTimers.delete(key); this._scheduleTask(key); }, Math.max(0, Number(until) - this._now()));
              this._sleepTimers.set(key, cancel);
            }
            action = { kind: "stop" }; return;
          }
          if (this._sleepTimers.has(key)) { try { this._sleepTimers.get(key)(); } catch (_) {} this._sleepTimers.delete(key); }
          const checkpoint = task.state.checkpoint;
          task.state = { status: "pending", checkpoint, wake: state.wake };
          await this.save();
          action = { kind: "continue" }; return;
        }
        if (task.state.status === "pending") {
          task.state = { status: "running", checkpoint: task.state.checkpoint, ...(task.state.wake ? { wake: task.state.wake } : {}) };
        }
        task.startedAt = task.startedAt === undefined ? this._now() : task.startedAt;
        await this.save();
        action = { kind: "run", task, def: this._taskDefinition(task) };
      });
      if (!action || action.kind === "stop") return;
      if (action.kind === "finalize") { await this._finalizeTask(key); continue; }
      if (action.kind === "continue") {
        for (const abortId of action.abortIds || []) {
          const ctrl = this._controllers.get(String(abortId));
          if (ctrl) { try { ctrl.abort(); } catch (_) {} }
          this._scheduleTask(abortId);
        }
        continue;
      }
      if (action.kind === "abort") { await this._runAbort(key, action.task, action.def); continue; }
      const task = action.task;
      const def = action.def;
      if (!def || typeof def !== "object") {
        await this._withLock(async () => { const t = this.state.tasks[key]; if (!t) return; t.state = { status: "terminal", outcome: { status: "orphaned", reason: "missing_task" } }; t.endedAt = this._now(); await this.save(); });
        await this._finalizeTask(key); return;
      }
      if (task.version !== undefined && def.version !== undefined && task.version < def.version && typeof def.migrate === "function") {
        try {
          const migrated = def.migrate(task.input, task.state.checkpoint, task.version);
          if (migrated && typeof migrated === "object") {
            if (migrated.input !== undefined) task.input = durableClone(migrated.input);
            if (migrated.checkpoint !== undefined) task.state.checkpoint = durableClone(migrated.checkpoint);
            task.version = def.version;
          }
        } catch (error) {
          await this._withLock(async () => { const t = this.state.tasks[key]; if (!t) return; t.state = { status: "terminal", outcome: { status: "orphaned", reason: "migration_failed" } }; t.endedAt = this._now(); await this.save(); });
          await this._finalizeTask(key); return;
        }
      }
      const checkpoint = task.state.checkpoint || {};
      const phase = checkpoint.phase;
      const handler = def.phases && typeof def.phases === "object" ? def.phases[phase] : undefined;
      if (typeof handler !== "function") {
        await this._withLock(async () => { const t = this.state.tasks[key]; if (!t) return; t.state = { status: "terminal", outcome: { status: "faulted", error: { message: "Unknown task phase: " + String(phase) } } }; t.endedAt = this._now(); await this.save(); });
        await this._finalizeTask(key); return;
      }
      const beforeCheckpoint = JSON.stringify(task.state.checkpoint);
      const controller = new AbortController();
      this._controllers.set(key, controller);
      let active = true;
      const runtime = this._makeRuntime(key, task, def, controller, () => active, false);
      let thrown;
      try {
        const returned = await handler(task, runtime, { signal: controller.signal });
        if (returned && typeof returned === "object") {
          await this._withLock(async () => {
            const t = this.state.tasks[key];
            if (!t || this._isTerminal(t)) return;
            if (typeof returned.status === "string") this._applyNextState(t, returned, def);
            else if (typeof returned.phase === "string") this._applyNextState(t, { status: "running", checkpoint: returned }, def);
            await this.save();
          });
        }
      } catch (error) { thrown = error; }
      finally { active = false; this._controllers.delete(key); }
      if (thrown !== undefined) {
        let retry = false;
        let faulted = null;
        await this._withLock(async () => {
          const t = this.state.tasks[key];
          if (!t) return;
          if (t.abortRequested) return;
          t.restarts = (t.restarts || 0) + 1;
          const limit = def.maxRestarts !== undefined ? def.maxRestarts : (this.options.maxRestarts !== undefined ? this.options.maxRestarts : 0);
          if (t.restarts <= limit) { retry = true; }
          else { faulted = { status: "faulted", error: { message: String(thrown && thrown.message || thrown) } }; }
          if (faulted) { t.state = { status: "terminal", outcome: faulted }; t.endedAt = this._now(); }
          await this.save();
        });
        if (faulted) { await this._finalizeTask(key); return; }
        if (retry) continue;
        continue;
      }
      const state = await this._withLock(async () => {
        const t = this.state.tasks[key];
        if (!t) return "stop";
        if (t.abortRequested) return "continue";
        if (t.state.status === "running") {
          if (JSON.stringify(t.state.checkpoint) === beforeCheckpoint) {
            t.state = { status: "terminal", outcome: { status: "faulted", error: { message: "Task phase returned without durable progress" } } };
            t.endedAt = this._now();
            await this.save();
            return "terminal";
          }
          await this.save();
          return "continue";
        }
        await this.save();
        return t.state.status;
      });
      if (state === "terminal") { await this._finalizeTask(key); return; }
      if (state === "completing") { await this._finalizeTask(key); return; }
      if (state === "stop") return;
    }
  }
  async _runAbort(key, task, def) {
    if (!def || typeof def !== "object") {
      await this._withLock(async () => {
        const t = this.state.tasks[key];
        if (!t) return;
        if (t.state.status !== "terminal") t.state = { status: "terminal", outcome: { status: "orphaned", reason: "missing_task" } };
        t.endedAt = t.endedAt === undefined ? this._now() : t.endedAt;
        await this.save();
      });
      await this._finalizeTask(key);
      return;
    }
    const controller = new AbortController();
    this._controllers.set(key, controller);
    let active = true;
    let abortFailed = null;
    const runtime = this._makeRuntime(key, task, def, controller, () => active, true);
    try {
      if (def && typeof def.abort === "function") await def.abort(task, runtime, { signal: controller.signal });
    } catch (error) { abortFailed = error; this.report(error, { kind: "task_error", task: { id: task.id, kind: task.kind } }); }
    finally { active = false; this._controllers.delete(key); }
    this._aborting.delete(key);
    await this._withLock(async () => {
      const t = this.state.tasks[key];
      if (!t) return;
      if (t.state.status !== "terminal" && t.state.status !== "completing") {
        if (abortFailed) {
          t.restarts = (t.restarts || 0) + 1;
          const limit = this._restartLimit(def);
          if (t.restarts >= limit) {
            t.state = { status: "terminal", outcome: { status: "faulted", error: { message: "Abort handler of task " + t.id + " (" + t.kind + ") was cut off " + t.restarts + " times", details: { reason: "restart_limit" } } } };
          } else {
            t.state = { status: "terminal", outcome: { status: "aborted", ...(t.abortReason ? { reason: t.abortReason } : {}) } };
          }
        } else {
          t.state = { status: "terminal", outcome: { status: "aborted", ...(t.abortReason ? { reason: t.abortReason } : {}) } };
        }
      }
      t.endedAt = t.endedAt === undefined ? this._now() : t.endedAt;
      await this.save();
    });
    await this._finalizeTask(key);
  }
  _scheduleTask(id, delayMs = 0) {
    const key = String(id);
    if (this._closed || this._taskRuns.has(key)) return;
    const starter = delayMs > 0 ? new Promise((resolve) => { this._setTimer(resolve, delayMs); }) : Promise.resolve();
    const run = starter.then(() => this._runTask(key)).catch((error) => { this.report(error, { kind: "task_error", task: { id, kind: this.state.tasks[key] && this.state.tasks[key].kind } }); }).finally(() => { this._taskRuns.delete(key); this._notifyIdle(); });
    this._taskRuns.set(key, run);
  }
  async createTask(kind, input, options = {}) {
    const name = String(kind);
    let raw;
    if (this.registry && typeof this.registry.get === "function") raw = this.registry.get(name);
    else if (this.registry && typeof this.registry === "object") raw = this.registry[name];
    const def = durableUnwrapDefinition(raw);
    if (!def || typeof def !== "object") throw new Error("Unknown task kind: " + name);
    let checkpoint;
    if (typeof def.initial === "function") checkpoint = await def.initial(input);
    else checkpoint = { phase: Object.keys(def.phases || {})[0] || "run" };
    if (!checkpoint || typeof checkpoint !== "object") checkpoint = {};
    if (checkpoint.phase === undefined) checkpoint.phase = (options && options.phase) || Object.keys(def.phases || {})[0] || "run";
    let record;
    await this._withLock(async () => {
      const id = options.id !== undefined ? options.id : this.state.meta.nextTaskId++;
      const key = String(id);
      if (this.state.tasks[key]) throw new Error("Task already exists: " + key);
      const owner = options.ownership && options.ownership.kind === "task" ? options.ownership.taskId : options.owner;
      record = {
        id, conversationId: options.conversationId !== undefined ? options.conversationId : this.conversationId,
        kind: name, version: def.version === undefined ? 1 : def.version, input: durableClone(input),
        ...(owner !== undefined ? { owner } : {}),
        background: !!options.background, abortRequested: false,
        ...(options.abandonOnRestart ? { abandonOnRestart: true } : {}),
        createdAt: this._now(), state: { status: "pending", checkpoint: durableClone(checkpoint) }, memos: {},
      };
      this.state.tasks[key] = record;
      await this.save();
    });
    this._scheduleTask(record.id);
    return durableClone(record);
  }
  async startTask(kind, input, options) { return await this.createTask(kind, input, options); }
  async submitTask(kind, input, options) { return await this.createTask(kind, input, options); }
  async runTask(kind, input, options) { const task = await this.createTask(kind, input, options); return await this.waitForTask(task.id); }
  async getTask(id) { const task = this.state.tasks[String(id)]; return task ? durableClone(task) : undefined; }
  async inspect() { return { tasks: durableClone(this.state.tasks), submissions: durableClone(this.state.submissions), graph: this._taskGraph() }; }
  async submission(id) { const s = this.state.submissions[String(id)]; return s ? durableClone(s) : undefined; }
  async createSubmission(record) {
    let out;
    await this._withLock(async () => {
      const id = record && record.id !== undefined ? record.id : this.state.meta.nextSubmissionId++;
      out = Object.assign({}, durableClone(record || {}), { id });
      this.state.submissions[String(id)] = out;
      await this.save();
    });
    return durableClone(out);
  }
  async abortSubmission(id) {
    await this._withLock(async () => {
      const s = this.state.submissions[String(id)];
      if (!s || s.status === "done" || s.status === "unanswered") return;
      s.status = "unanswered"; s.reason = "aborted";
      await this.save();
    });
  }
  async signal(taskId, token, key, value, context) {
    let result;
    await this._withLock(async () => {
      const task = this.state.tasks[String(taskId)];
      if (!task) { result = "not_found"; return; }
      if (this._isTerminal(task) || task.abortRequested || (task.state && task.state.status === "completing")) { result = "closed"; return; }
      const info = this._signalInfo(token, key);
      if (!info.name || !info.key || String(info.key).includes("/")) { result = "invalid"; return; }
      if (value === undefined) { result = "invalid"; return; }
      try { JSON.stringify(value); } catch (_) { result = "invalid"; return; }
      task.memos = task.memos && typeof task.memos === "object" ? task.memos : {};
      const version = token && typeof token === "object" && token.version !== undefined ? token.version : 1;
      if (task.state && task.state.status === "sleeping" && task.state.until !== undefined && this._now() >= Number(task.state.until)) {
        const listed = Array.isArray(task.state.signals) ? task.state.signals : [];
        const listedNames = listed.map((item) => {
          if (item && typeof item === "object" && item.signal !== undefined) return "pi.signal." + String(item.signal) + "/" + String(item.key);
          if (typeof item === "string") return "pi.signal." + item;
          return "";
        });
        if (listedNames.includes(info.memo) && task.memos[info.memo] === undefined) {
          task.memos[info.memo] = { version, expired: true };
          await this.save();
          result = "closed";
          return;
        }
      }
      const memo = task.memos[info.memo];
      if (memo !== undefined) { if (memo && memo.expired) { result = "closed"; return; } result = "duplicate"; return; }
      task.memos[info.memo] = { version, value: durableClone(value) };
      await this.save();
      result = "delivered";
    });
    if (result === "delivered") this._scheduleTask(taskId);
    return result;
  }
  async abortTask(id) {
    let result;
    const affected = new Set();
    await this._withLock(async () => {
      const rootKey = String(id);
      const root = this.state.tasks[rootKey];
      if (!root || this._isTerminal(root)) { result = "terminal"; return; }
      result = "marked";
      const queue = [rootKey];
      while (queue.length > 0) {
        const curKey = queue.shift();
        if (affected.has(curKey)) continue;
        const task = this.state.tasks[curKey];
        if (!task || this._isTerminal(task)) continue;
        affected.add(curKey);
        if (!task.abortRequested) task.abortRequested = true;
        for (const child of Object.values(this.state.tasks)) {
          if (child && child.owner !== undefined && String(child.owner) === curKey && !this._isTerminal(child) && !affected.has(String(child.id))) queue.push(String(child.id));
        }
      }
      await this.save();
    });
    for (const key of affected) {
      const active = this._controllers.get(key);
      if (active) { try { active.abort(); } catch (_) {} }
      this._scheduleTask(key);
    }
    return result;
  }
  async waitForTask(id) {
    const key = String(id);
    const task = this.state.tasks[key];
    if (!task) throw new Error("Unknown task: " + id);
    if (task.state.status === "terminal") return durableClone(task);
    return await new Promise((resolve) => {
      const waiters = this._taskWaiters.get(key) || [];
      waiters.push(resolve);
      this._taskWaiters.set(key, waiters);
    });
  }
  async waitForIdle() {
    if (this._isIdle()) return;
    await new Promise((resolve) => { this._idleWaiters.push(resolve); });
  }
  async resume() {
    const ids = [];
    const faulted = [];
    await this._withLock(async () => {
      for (const [key, task] of Object.entries(this.state.tasks)) {
        if (!task || !task.state) continue;
        if (task.state.status === "terminal" || task.state.status === "completing") continue;
        const def = this._taskDefinition(task);
        const limit = this._restartLimit(def);
        if (task.state.status === "running") {
          task.restarts = (task.restarts || 0) + 1;
          if (task.restarts >= limit) {
            const errorMessage = task.abandonOnRestart
              ? "Abort handler of task " + task.id + " (" + task.kind + ") was cut off " + task.restarts + " times"
              : "Task " + task.id + " (" + task.kind + ") was cut off " + task.restarts + " times without progress";
            task.state = { status: "terminal", outcome: { status: "faulted", error: { message: errorMessage, details: { reason: "restart_limit" } } } };
            task.endedAt = task.endedAt === undefined ? this._now() : task.endedAt;
            await this.save();
            faulted.push({ key, task });
            continue;
          }
          if (task.abandonOnRestart) { task.abortRequested = true; task.abortReason = "restart"; }
          else { task.state = { status: "pending", checkpoint: task.state.checkpoint }; }
        } else if (task.abortRequested && task.abortReason === "restart") {
          task.restarts = (task.restarts || 0) + 1;
          if (task.restarts >= limit) {
            task.state = { status: "terminal", outcome: { status: "faulted", error: { message: "Abort handler of task " + task.id + " (" + task.kind + ") was cut off " + task.restarts + " times", details: { reason: "restart_limit" } } } };
            task.endedAt = task.endedAt === undefined ? this._now() : task.endedAt;
            await this.save();
            faulted.push({ key, task });
            continue;
          }
        }
        ids.push(task.id);
      }
      await this.save();
    });
    for (const item of faulted) {
      this.report(new Error(item.task.state.outcome.error.message), { kind: "task_faulted", task: { id: item.task.id, kind: item.task.kind }, reason: "restart_limit" });
      await this._finalizeTask(item.key);
    }
    for (const id of ids) this._scheduleTask(id);
  }
  _entriesPage(query, limit, cursor) {
    const conversationId = query && query.conversationId !== undefined ? query.conversationId : this.conversationId;
    let list = this.state.entries.filter((e) => e.conversationId === undefined || String(e.conversationId) === String(conversationId));
    if (query && query.minEntryId !== undefined) list = list.filter((e) => String(e.id) >= String(query.minEntryId));
    if (query && query.maxEntryId !== undefined) list = list.filter((e) => String(e.id) <= String(query.maxEntryId));
    const order = (query && query.order) || "ascending";
    list = list.slice().sort((a, b) => String(a.id).localeCompare(String(b.id)) * (order === "descending" ? -1 : 1));
    const start = cursor && cursor.offset !== undefined ? Number(cursor.offset) : 0;
    const items = list.slice(start, start + (limit || 100));
    return { items: durableClone(items), next: start + (limit || 100) < list.length ? { offset: start + (limit || 100) } : undefined };
  }
  _conversationHandle(id) {
    const self = this;
    return {
      id,
      async appendEntry(entry) {
        const next = Object.assign({ conversationId: id }, entry || {});
        if (next.id === undefined) next.id = "e" + (self.state.entries.length + 1);
        self.state.entries.push(next);
        await self.save();
        return durableClone(next);
      },
      async entries(query = {}, limit = 100, cursor) { return self._entriesPage(Object.assign({ conversationId: id }, query), limit, cursor); },
      async createTask(kind, input, options = {}) { return await self.createTask(kind, input, Object.assign({ conversationId: id }, options)); },
      async submitTask(kind, input, options = {}) { return await self.createTask(kind, input, Object.assign({ conversationId: id }, options)); },
      async signal(taskId, token, key, value, context) { return await self.signal(taskId, token, key, value, context); },
      async waitForIdle() { return await self.waitForIdle(); },
    };
  }
  async root(context, options) {
    const id = this.conversationId;
    if (!this.state.conversations[String(id)]) { this.state.conversations[String(id)] = { id, createdAt: this._now() }; await this.save(); }
    return this._conversationHandle(id);
  }
  async conversation(id) {
    if (!this.state.conversations[String(id)] && String(id) !== String(this.conversationId)) return undefined;
    return this._conversationHandle(id);
  }
  async createConversation(options = {}) {
    let id;
    await this._withLock(async () => {
      id = this.state.meta.nextConversationId || (Object.keys(this.state.conversations).length + 2);
      this.state.meta.nextConversationId = Number(id) + 1;
      this.state.conversations[String(id)] = { id, ...(options.parent ? { parent: durableClone(options.parent) } : {}), ...(options.owner ? { owner: durableClone(options.owner) } : {}), createdAt: this._now() };
      await this.save();
    });
    return this._conversationHandle(id);
  }
  watchTaskGraph() {
    const self = this;
    const observer = () => {};
    return Promise.resolve({ snapshot: () => self._taskGraph(), subscribe(cb) { self._graphObservers.add(cb); return () => self._graphObservers.delete(cb); }, close() { self._graphObservers.delete(observer); } });
  }
  async observeTaskGraph(observer) {
    this._graphObservers.add(observer);
    return { initial: this._taskGraph(), close: () => { this._graphObservers.delete(observer); } };
  }
  async close() {
    this._closed = true;
    for (const cancel of Array.from(this._timers)) { try { cancel(); } catch (_) {} }
    this._timers.clear();
    this._sleepTimers.clear();
    for (const controller of Array.from(this._controllers.values())) { try { controller.abort(); } catch (_) {} }
    if (this.dirty) await this.save();
    this.loaded = false;
  }
}
export function createRegistry(definitions) {
  const registry = new Map();
  const listeners = new Set();
  const definitionName = (value) => {
    const def = durableUnwrapDefinition(value);
    if (!def) return undefined;
    return def.name !== undefined ? String(def.name) : (def.kind !== undefined ? String(def.kind) : undefined);
  };
  const emit = () => { for (const listener of Array.from(listeners)) { try { listener(registry.snapshot()); } catch (_) {} } };
  registry.install = function install(value) {
    if (!value) throw new TypeError("Registry install requires a definition");
    const items = Array.isArray(value) ? value : [value];
    for (const item of items) {
      const def = durableUnwrapDefinition(item);
      const name = definitionName(def);
      if (!name) throw new TypeError("Registry definition requires a name");
      if (this.has(name) && this.get(name) !== def) throw new Error("Definition already installed: " + name);
      this.set(name, def);
    }
    emit();
    return this;
  };
  registry.uninstall = function uninstall(nameOrDef) {
    const name = nameOrDef && typeof nameOrDef === "object" ? definitionName(nameOrDef) : String(nameOrDef);
    const removed = this.delete(name);
    if (removed) emit();
    return removed;
  };
  registry.register = function register(def) { return this.install(def); };
  registry.snapshot = function snapshot() {
    const out = {};
    for (const [name, def] of this.entries()) out[name] = def;
    return out;
  };
  registry.subscribe = function subscribe(listener) {
    listeners.add(listener);
    return () => listeners.delete(listener);
  };
  const list = definitions instanceof Map ? [...definitions.values()]
    : Array.isArray(definitions) ? definitions
    : definitions && typeof definitions === "object" ? Object.values(definitions) : [];
  for (const raw of list) {
    if (!raw) continue;
    const def = durableUnwrapDefinition(raw);
    const name = definitionName(def);
    if (name) registry.set(name, def);
  }
  return registry;
}
export function registryReader(value, context) {
  const registry = value;
  const ctx = context || {};
  const storage = ctx.storage || ctx.tx || (ctx.adapter ? null : undefined);
  const adapter = ctx.adapter || (storage ? durableStorageAdapter(storage, ctx.conversationId === undefined ? ROOT_CONVERSATION_ID : ctx.conversationId) : null);
  const getDefinition = (name) => {
    if (registry && typeof registry.get === "function") return registry.get(name);
    if (registry && typeof registry === "object") return registry[name];
    return undefined;
  };
  const listDefinitions = () => {
    if (registry instanceof Map) return [...registry.entries()];
    if (registry && typeof registry.entries === "function") return [...registry.entries()];
    if (registry && typeof registry === "object") return Object.entries(registry);
    return [];
  };
  return {
    get: getDefinition,
    has(name) { return getDefinition(name) !== undefined; },
    list() { return listDefinitions().map(([, def]) => def); },
    async read(name) {
      const def = getDefinition(name);
      if (adapter) {
        const state = await adapter.load();
        if (state && state.docs && Object.prototype.hasOwnProperty.call(state.docs, name)) return state.docs[name];
      }
      if (def && typeof def.initial === "function") return def.initial();
      return def && def.initial !== undefined ? durableClone(def.initial) : undefined;
    },
    async snapshot() {
      const out = {};
      for (const [name] of listDefinitions()) out[name] = await this.read(name);
      return out;
    },
  };
}
export class ConversationTranscript {
  constructor(load, options) {
    const opts = options || {};
    this.options = opts;
    this.pageSize = opts.pageSize || 50;
    this.conversationId = opts.conversationId === undefined ? ROOT_CONVERSATION_ID : opts.conversationId;
    this._loader = typeof load === "function" ? load : null;
    this._adapter = load && (typeof load === "object" || typeof load === "string") ? durableStorageAdapter(load, this.conversationId) : null;
    this.entries = [];
    this.nextCursor = null;
  }
  async load(options) {
    const opts = Object.assign({ pageSize: this.pageSize }, options || {});
    let result;
    if (this._loader) result = await this._loader(opts);
    else if (this._adapter) {
      const state = await this._adapter.load();
      result = state && Array.isArray(state.entries) ? state.entries : [];
    } else result = [];
    if (Array.isArray(result)) {
      this.entries = result.slice();
      this.nextCursor = null;
    } else if (result && Array.isArray(result.entries)) {
      this.entries = result.entries.slice();
      this.nextCursor = result.nextCursor === undefined ? null : result.nextCursor;
    } else {
      this.entries = [];
      this.nextCursor = null;
    }
    return this.entries;
  }
  async loadPage(options) {
    const opts = Object.assign({ cursor: this.nextCursor || null, pageSize: this.pageSize }, options || {});
    if (this._loader) {
      const result = await this._loader(opts);
      if (Array.isArray(result)) return { entries: result, nextCursor: null };
      return result || { entries: [], nextCursor: null };
    }
    const all = await this.load(opts);
    const start = opts.cursor ? Number(opts.cursor) || 0 : 0;
    const size = opts.pageSize || this.pageSize;
    const entries = all.slice(start, start + size);
    const next = start + size < all.length ? String(start + size) : null;
    this.nextCursor = next;
    return { entries, nextCursor: next };
  }
  async append(entry) {
    this.entries.push(entry);
    if (this._adapter) {
      const raw = await this._adapter.load();
      const state = raw && typeof raw === "object" ? raw : { conversationId: this.conversationId, entries: [] };
      if (!Array.isArray(state.entries)) state.entries = [];
      state.entries.push(entry);
      state.updatedAt = new Date().toISOString();
      await this._adapter.save(state);
    }
    if (typeof this.options.onAppend === "function") await this.options.onAppend(entry);
    return entry;
  }
}
export function nativeTimer(callback, delayMs, options) {
  const handle = setTimeout(callback, delayMs);
  if (options && options.unref && typeof handle.unref === "function") handle.unref();
  return handle;
}
export function hostTimers(setTimer) {
  const set = typeof setTimer === "function" ? setTimer : nativeTimer;
  return {
    setTimeout(callback, delayMs, options) { return set(callback, delayMs, options); },
    clearTimeout(handle) { clearTimeout(handle); },
  };
}
export function deliverSignal(record, token, key, value, now) {
  const base = record && typeof record === "object" ? record : {};
  const existing = Array.isArray(base.signals) ? base.signals.slice() : (Array.isArray(base.memos) ? base.memos.slice() : []);
  const tokenName = typeof token === "string" ? token : (token && token.name ? String(token.name) : "");
  const keyName = key && typeof key === "object" && key.key !== undefined ? String(key.key) : String(key);
  const at = now === undefined ? Date.now() : now;
  if (!existing.some((item) => item && item.token === tokenName && item.key === keyName)) {
    existing.push({ token: tokenName, key: keyName, value, at });
  }
  const next = Object.assign({}, base, { signals: existing });
  if (base.memos !== undefined) next.memos = existing;
  next.updatedAt = at;
  return next;
}
export function readSignal(recordOrMemos, token, key) {
  const list = Array.isArray(recordOrMemos) ? recordOrMemos
    : (recordOrMemos && Array.isArray(recordOrMemos.signals) ? recordOrMemos.signals
      : (recordOrMemos && Array.isArray(recordOrMemos.memos) ? recordOrMemos.memos : []));
  const tokenName = typeof token === "string" ? token : (token && token.name ? String(token.name) : "");
  const keyName = key && typeof key === "object" && key.key !== undefined ? String(key.key) : String(key);
  for (let i = list.length - 1; i >= 0; i--) {
    const item = list[i];
    if (item && item.token === tokenName && item.key === keyName) return item.value;
  }
  return undefined;
}
export function isSettled(record) { return !!record && (record.status === "fulfilled" || record.status === "rejected" || record.status === "settled"); }
export const DEFAULT_MAX_LINES = 2000;
export const DEFAULT_MAX_BYTES = 50 * 1024;
export function formatSize(bytes) { return String(bytes) + "B"; }
export function formatLimit(bytes) { return String(bytes) + "B"; }
export default { UserEntry, AssistantEntry, SystemEntry, ToolResultEntry, ResetEntry, CompactionEntry, defineEntry, ROOT_CONVERSATION_ID, defineDoc, defineDocFamily, defineTask, defineSignal, SubmissionSettled, defineExtension, defineTool, hook, hookTask, section, wrapSection, wrapTool, CompactionTask, GenerationTask, ToolTask, InboxDoc, LiveDoc, AgentDoc, ProviderDoc, NestedCallDoc, Harness, configure, createFileStorage, createRegistry, registryReader, ConversationTranscript, ReadAfterWrite, StorageRequestError, SessionFailed, ReadOnlySession, ConversationBusy, ConversationIdle, deliverSignal, readSignal };
)PIJS";
const char* kPiDurableInternal = R"PIJS(
export class StorageRequestError extends Error {
  constructor(message) { super(message); this.name = "StorageRequestError"; }
}
function coreClone(value) {
  if (value === undefined) return undefined;
  if (value === null || typeof value !== "object") return value;
  try { return typeof structuredClone === "function" ? structuredClone(value) : JSON.parse(JSON.stringify(value)); }
  catch (_) { return JSON.parse(JSON.stringify(value)); }
}
function coreIdKey(id) {
  if (id === undefined || id === null) throw new StorageRequestError("Record id is required");
  return String(id);
}
function coreCompareIds(a, b) {
  const na = Number(a), nb = Number(b);
  if (Number.isFinite(na) && Number.isFinite(nb)) return na - nb;
  const sa = String(a), sb = String(b);
  return sa < sb ? -1 : sa > sb ? 1 : 0;
}
function coreCheckContext(context) {
  if (context && context.signal && context.signal.aborted) {
    throw new StorageRequestError("Storage operation aborted");
  }
}
function coreEnsureRecord(write) {
  if (!write || typeof write !== "object") throw new StorageRequestError("Storage write must be an object");
  if (write.value !== undefined) {
    if (!write.value || typeof write.value !== "object") throw new StorageRequestError("Record value must be an object");
    return write.value;
  }
  if (write.record && typeof write.record === "object") return write.record;
  throw new StorageRequestError("Storage write is missing a record");
}
function coreApplyOps(value, ops) {
  let out = coreClone(value);
  if (!Array.isArray(ops)) throw new StorageRequestError("Document delta ops must be an array");
  for (const op of ops) {
    if (!op || typeof op !== "object") throw new StorageRequestError("Invalid document delta operation");
    if (op.op === "replace" || op.op === "add") {
      if (op.path === undefined || op.path === "" || op.path === "/") { out = coreClone(op.value); continue; }
      const parts = String(op.path).replace(/^\//, "").split("/");
      let cur = out;
      for (let i = 0; i < parts.length - 1; i++) {
        const key = parts[i];
        if (cur[key] === undefined) cur[key] = {};
        cur = cur[key];
      }
      const last = parts[parts.length - 1];
      if (op.op === "add" && Array.isArray(cur)) cur.splice(Number(last), 0, coreClone(op.value));
      else cur[last] = coreClone(op.value);
      continue;
    }
    if (op.op === "remove") {
      const parts = String(op.path || "").replace(/^\//, "").split("/");
      let cur = out;
      for (let i = 0; i < parts.length - 1; i++) cur = cur && cur[parts[i]];
      if (cur && typeof cur === "object") {
        const last = parts[parts.length - 1];
        if (Array.isArray(cur)) cur.splice(Number(last), 1);
        else delete cur[last];
      }
      continue;
    }
    if (op.path !== undefined && op.value !== undefined) {
      const parts = String(op.path).replace(/^\//, "").split("/");
      let cur = out;
      for (let i = 0; i < parts.length - 1; i++) { if (!cur[parts[i]]) cur[parts[i]] = {}; cur = cur[parts[i]]; }
      cur[parts[parts.length - 1]] = coreClone(op.value);
      continue;
    }
    throw new StorageRequestError("Unsupported document delta operation");
  }
  return out;
}
function coreScopeEqual(a, b) {
  return JSON.stringify(a || null) === JSON.stringify(b || null);
}
function coreAddressMatch(record, address) {
  if (!record || !address) return false;
  if (record.kind !== address.kind) return false;
  if (!coreScopeEqual(record.scope, address.scope)) return false;
  return String(record.key === undefined ? "" : record.key) === String(address.key === undefined ? "" : address.key);
}
function coreAliveAt(record, at, seq) {
  if (record.createdAt !== undefined && seq !== undefined && Number(record.createdAt) > seq) return false;
  if (record.retiredAt !== undefined && (at === "current" || Number(record.retiredAt) <= seq)) return false;
  return true;
}
function corePageFrom(items, limit, order, idField) {
  const cap = Number.isFinite(limit) && limit >= 0 ? limit : items.length;
  const sliced = items.slice(0, cap);
  if (items.length <= cap) return { items: sliced };
  const last = sliced[sliced.length - 1];
  return { items: sliced, next: { order, after: last ? last[idField] : undefined } };
}
export function createDurableStorageCore(adapter, options = {}) {
  const emptyState = () => ({ version: 1, nextId: 2, nextSeq: 1, conversations: {}, entries: {}, entrySeq: {}, tasks: {}, submissions: {}, documents: {}, nextDocId: 2, kv: {}, meta: {} });
  let state = null;
  let loaded = false;
  let closed = false;
  let queue = Promise.resolve();
  const load = async () => {
    if (closed) throw new StorageRequestError("Storage is closed");
    if (loaded) return;
    const raw = await adapter.load();
    state = raw && typeof raw === "object" ? Object.assign(emptyState(), coreClone(raw)) : emptyState();
    for (const key of Object.keys(state)) if (state[key] === undefined || state[key] === null) state[key] = emptyState()[key];
    if (!state.kv || typeof state.kv !== "object") state.kv = {};
    if (!state.meta || typeof state.meta !== "object") state.meta = {};
    loaded = true;
  };
  const persist = async () => {
    await adapter.save(coreClone(state));
  };
  const run = (fn) => {
    const p = queue.then(async () => {
      await load();
      return await fn();
    });
    queue = p.catch(() => {});
    return p;
  };
  const visibleChain = (conversationId) => {
    const ids = [];
    let cur = state.conversations[coreIdKey(conversationId)];
    let guard = 0;
    while (cur && guard++ < 1024) {
      ids.push(cur.id);
      if (!cur.parent || cur.parent.conversationId === undefined) break;
      cur = state.conversations[coreIdKey(cur.parent.conversationId)];
    }
    return ids;
  };
  const ancestorsCutoff = (conversationId) => {
    const chain = [];
    let cur = state.conversations[coreIdKey(conversationId)];
    let guard = 0;
    while (cur && guard++ < 1024) {
      chain.push({ id: cur.id, parent: cur.parent || null });
      if (!cur.parent) break;
      cur = state.conversations[coreIdKey(cur.parent.conversationId)];
    }
    return chain;
  };
  const visibleEntry = (conversationId, entryId) => {
    const entry = state.entries[coreIdKey(entryId)];
    if (!entry) return undefined;
    let curConv = state.conversations[coreIdKey(conversationId)];
    let entryConvId = entry.conversationId;
    let cutoff = Infinity;
    let guard = 0;
    while (curConv && guard++ < 1024) {
      if (coreIdKey(curConv.id) === coreIdKey(entryConvId)) {
        const entryNum = Number(entry.id);
        if (Number.isFinite(entryNum)) {
          if (entryNum <= cutoff) return entry;
        } else if (curConv.id === entryConvId) return entry;
      }
      if (!curConv.parent) break;
      cutoff = Number(curConv.parent.at);
      curConv = state.conversations[coreIdKey(curConv.parent.conversationId)];
    }
    return undefined;
  };
  const visibleEntries = (conversationId) => {
    const chain = ancestorsCutoff(conversationId);
    const out = [];
    for (const entry of Object.values(state.entries)) {
      const ec = coreIdKey(entry.conversationId);
      for (let i = 0; i < chain.length; i++) {
        const link = chain[i];
        if (coreIdKey(link.id) !== ec) continue;
        if (i === 0) { out.push(entry); break; }
        const cutoff = Number(chain[i - 1].parent && chain[i - 1].parent.at);
        if (Number.isFinite(cutoff) && Number(entry.id) <= cutoff) { out.push(entry); break; }
        break;
      }
    }
    return out;
  };
  const materializeDoc = (doc, at) => {
    const seq = at === "current" || at === undefined ? Infinity : Number(at);
    if (at !== "current" && at !== undefined && !Number.isFinite(seq)) throw new StorageRequestError("Invalid document point");
    let base = null, baseIndex = -1;
    const revisions = doc.revisions || [];
    for (let i = 0; i < revisions.length; i++) {
      const rev = revisions[i];
      if (Number(rev.seq) <= seq && rev.kind === "base") { base = rev; baseIndex = i; }
      else if (Number(rev.seq) > seq) break;
    }
    if (!base) return undefined;
    let value = coreClone(base.value);
    let version = base.version;
    let deltas = 0;
    for (let i = baseIndex + 1; i < revisions.length; i++) {
      const rev = revisions[i];
      if (Number(rev.seq) > seq) break;
      if (rev.kind === "base") { value = coreClone(rev.value); version = rev.version; deltas = 0; }
      else { value = coreApplyOps(value, rev.ops || []); version = rev.version; deltas++; }
    }
    return { version, value, deltasSinceBase: deltas };
  };
  const recordState = () => coreClone(state);
  const api = {
    get state() { return state; },
    async read(key) {
      return await run(async () => {
        coreCheckContext({});
        const value = state.kv[coreIdKey(key)];
        return value === undefined ? undefined : coreClone(value);
      });
    },
    async write(key, value) {
      return await run(async () => {
        coreCheckContext({});
        const k = coreIdKey(key);
        if (value === undefined) delete state.kv[k];
        else state.kv[k] = coreClone(value);
        await persist();
        return value;
      });
    },
    snapshot() { return recordState(); },
    async mintId() {
      return await run(async () => {
        coreCheckContext({});
        const id = Number(state.nextId) || 2;
        state.nextId = id + 1;
        await persist();
        return id;
      });
    },
    async commit(batches, receive, context) {
      return await run(async () => {
        coreCheckContext(context);
        let stored = 0;
        for (let bi = 0; bi < batches.length; bi++) {
          coreCheckContext(context);
          const batch = Array.isArray(batches[bi]) ? batches[bi] : [];
          if (batch.length === 0) throw new StorageRequestError("A storage commit batch must contain at least one write");
          const candidate = coreClone(state);
          const seq = Number(candidate.nextSeq) || 1;
          candidate.nextSeq = seq + 1;
          try {
            for (const write of batch) {
              if (!write || typeof write !== "object") throw new StorageRequestError("Invalid storage write");
              const type = write.type;
              if (type === "conversation") {
                const rec = coreClone(coreEnsureRecord(write));
                const key = coreIdKey(rec.id);
                if (candidate.conversations[key]) throw new StorageRequestError("Conversation already exists: " + key);
                candidate.conversations[key] = rec;
              } else if (type === "entry") {
                const rec = coreClone(coreEnsureRecord(write));
                const key = coreIdKey(rec.id);
                if (candidate.entries[key]) throw new StorageRequestError("Entry already exists: " + key);
                if (!candidate.conversations[coreIdKey(rec.conversationId)]) throw new StorageRequestError("Unknown conversation: " + rec.conversationId);
                candidate.entries[key] = rec;
                candidate.entrySeq[key] = seq;
              } else if (type === "task") {
                const rec = coreClone(coreEnsureRecord(write));
                candidate.tasks[coreIdKey(rec.id)] = rec;
              } else if (type === "submission") {
                const rec = coreClone(coreEnsureRecord(write));
                candidate.submissions[coreIdKey(rec.id)] = rec;
              } else if (type === "document.create") {
                const rec = coreClone(write.record || {});
                if (rec.id === undefined) rec.id = candidate.nextDocId++;
                const key = coreIdKey(rec.id);
                if (candidate.documents[key]) throw new StorageRequestError("Document already exists: " + key);
                const active = Object.values(candidate.documents).find((d) => coreAddressMatch(d.record, { kind: rec.kind, key: rec.key, scope: rec.scope }) && d.record.retiredAt === undefined);
                if (active) throw new StorageRequestError("Document address already exists");
                rec.createdAt = seq;
                const content = write.content || { kind: "base", version: 1, value: {} };
                if (!content || content.kind !== "base") throw new StorageRequestError("Document.create requires base content");
                candidate.documents[key] = { record: rec, revisions: [{ kind: "base", version: content.version, value: coreClone(content.value), seq }] };
              } else if (type === "document.change") {
                const key = coreIdKey(write.id);
                const doc = candidate.documents[key];
                if (!doc) throw new StorageRequestError("Unknown document: " + key);
                if (doc.record.retiredAt !== undefined) throw new StorageRequestError("Document is retired: " + key);
                const content = write.content;
                if (!content || typeof content !== "object") throw new StorageRequestError("Document.change requires content");
                const rev = content.kind === "base"
                  ? { kind: "base", version: content.version, value: coreClone(content.value), seq }
                  : { kind: "delta", version: content.version, ops: coreClone(content.ops || []), seq };
                doc.revisions.push(rev);
              } else if (type === "document.copy") {
                const rec = coreClone(write.record || {});
                if (rec.id === undefined) rec.id = candidate.nextDocId++;
                const key = coreIdKey(rec.id);
                if (candidate.documents[key]) throw new StorageRequestError("Document already exists: " + key);
                const srcKey = coreIdKey(write.source && write.source.id);
                const src = candidate.documents[srcKey];
                if (!src) throw new StorageRequestError("Unknown document copy source: " + srcKey);
                const mat = materializeDoc(src, write.source.at);
                if (!mat) throw new StorageRequestError("Document copy source has no value at point");
                rec.createdAt = seq;
                candidate.documents[key] = { record: rec, revisions: [{ kind: "base", version: mat.version, value: mat.value, seq }] };
              } else if (type === "document.retire") {
                const key = coreIdKey(write.id);
                const doc = candidate.documents[key];
                if (!doc) throw new StorageRequestError("Unknown document: " + key);
                if (doc.record.retiredAt === undefined) doc.record.retiredAt = seq;
              } else {
                throw new StorageRequestError("Unknown storage write type: " + String(type));
              }
            }
          } catch (error) {
            return { kind: "refused", stored, refused: { message: String(error && error.message || error), code: error && error.code } };
          }
          const previous = state;
          state = candidate;
          try { await persist(); }
          catch (error) { state = previous; throw error; }
          if (typeof receive === "function") receive(bi, seq);
          stored++;
        }
        return { kind: "stored", stored };
      });
    },
    async conversation(id, context) {
      return await run(async () => { coreCheckContext(context); const rec = state.conversations[coreIdKey(id)]; return rec ? coreClone(rec) : undefined; });
    },
    async scanConversations(query = {}, limit = 100, cursor, context) {
      return await run(async () => {
        coreCheckContext(context);
        const order = (query && query.order) || (cursor && cursor.order) || "ascending";
        if (cursor && cursor.order && query && query.order && cursor.order !== query.order) throw new StorageRequestError("Cursor order mismatch");
        let list = Object.values(state.conversations).filter((rec) => {
          if (query.ownerConversationId !== undefined && (!rec.owner || coreIdKey(rec.owner.conversationId) !== coreIdKey(query.ownerConversationId))) return false;
          if (query.ownerTaskId !== undefined && (!rec.owner || coreIdKey(rec.owner.taskId) !== coreIdKey(query.ownerTaskId))) return false;
          if (cursor && cursor.after !== undefined) {
            const cmp = coreCompareIds(rec.id, cursor.after);
            if (order === "ascending" ? cmp <= 0 : cmp >= 0) return false;
          }
          return true;
        });
        list.sort((a, b) => coreCompareIds(a.id, b.id) * (order === "ascending" ? 1 : -1));
        return corePageFrom(list.map(coreClone), limit, order, "id");
      });
    },
    async entry(id, second, third) {
      return await run(async () => {
        if (arguments.length >= 3 || (second !== undefined && second !== null && typeof second !== "object")) {
          const convId = id, entryId = second, context = third;
          coreCheckContext(context);
          const ent = visibleEntry(convId, entryId);
          if (!ent) return undefined;
          return { entry: coreClone(ent), commitSeq: state.entrySeq[coreIdKey(ent.id)] || 0 };
        } else {
          coreCheckContext(second);
          const ent = state.entries[coreIdKey(id)];
          if (!ent) return undefined;
          return { entry: coreClone(ent), commitSeq: state.entrySeq[coreIdKey(ent.id)] || 0 };
        }
      });
    },
    async findLatestHeadMarker(conversationId, atOrBeforeEntryId, context) {
      return await run(async () => {
        coreCheckContext(context);
        let list = visibleEntries(conversationId).filter((e) => e.head !== undefined);
        if (atOrBeforeEntryId !== undefined) list = list.filter((e) => coreCompareIds(e.id, atOrBeforeEntryId) <= 0);
        list.sort((a, b) => coreCompareIds(b.id, a.id));
        const found = list[0];
        if (!found) return undefined;
        const out = coreClone(found);
        out.head = found.head;
        return out;
      });
    },
    async scanEntries(query = {}, limit = 100, cursor, context) {
      return await run(async () => {
        coreCheckContext(context);
        const convId = query.conversationId;
        if (convId === undefined) throw new StorageRequestError("EntryQuery requires conversationId");
        const order = (query && query.order) || (cursor && cursor.order) || "descending";
        if (cursor && cursor.order && query.order && cursor.order !== query.order) throw new StorageRequestError("Cursor order mismatch");
        let list = visibleEntries(convId).filter((e) => {
          if (query.minEntryId !== undefined && coreCompareIds(e.id, query.minEntryId) < 0) return false;
          if (query.maxEntryId !== undefined && coreCompareIds(e.id, query.maxEntryId) > 0) return false;
          if (cursor && cursor.after !== undefined) {
            const cmp = coreCompareIds(e.id, cursor.after);
            if (order === "ascending" ? cmp <= 0 : cmp >= 0) return false;
          }
          return true;
        });
        list.sort((a, b) => coreCompareIds(a.id, b.id) * (order === "ascending" ? 1 : -1));
        return corePageFrom(list.map(coreClone), limit, order, "id");
      });
    },
    async task(id, context) {
      return await run(async () => { coreCheckContext(context); const rec = state.tasks[coreIdKey(id)]; return rec ? coreClone(rec) : undefined; });
    },
    async scanTasks(query = {}, limit = 100, cursor, context) {
      return await run(async () => {
        coreCheckContext(context);
        const order = query.order || (cursor && cursor.order) || "ascending";
        if (cursor && cursor.order && query.order && cursor.order !== query.order) throw new StorageRequestError("Cursor order mismatch");
        let list = Object.values(state.tasks).filter((t) => {
          if (query.conversationId !== undefined && coreIdKey(t.conversationId) !== coreIdKey(query.conversationId)) return false;
          if (query.kind !== undefined && t.kind !== query.kind) return false;
          if (query.status !== undefined && (!t.state || t.state.status !== query.status)) return false;
          if (query.abortRequested !== undefined && !!t.abortRequested !== !!query.abortRequested) return false;
          if (query.background !== undefined && !!t.background !== !!query.background) return false;
          if (cursor && cursor.after !== undefined) {
            const cmp = coreCompareIds(t.id, cursor.after);
            if (order === "ascending" ? cmp <= 0 : cmp >= 0) return false;
          }
          return true;
        });
        list.sort((a, b) => coreCompareIds(a.id, b.id) * (order === "ascending" ? 1 : -1));
        return corePageFrom(list.map(coreClone), limit, order, "id");
      });
    },
    async submission(id, context) {
      return await run(async () => { coreCheckContext(context); const rec = state.submissions[coreIdKey(id)]; return rec ? coreClone(rec) : undefined; });
    },
    async scanSubmissions(query = {}, limit = 100, cursor, context) {
      return await run(async () => {
        coreCheckContext(context);
        const order = query.order || (cursor && cursor.order) || "ascending";
        if (cursor && cursor.order && query.order && cursor.order !== query.order) throw new StorageRequestError("Cursor order mismatch");
        let list = Object.values(state.submissions).filter((s) => {
          if (query.conversationId !== undefined && coreIdKey(s.conversationId) !== coreIdKey(query.conversationId)) return false;
          if (query.status !== undefined && s.status !== query.status) return false;
          if (cursor && cursor.after !== undefined) {
            const cmp = coreCompareIds(s.id, cursor.after);
            if (order === "ascending" ? cmp <= 0 : cmp >= 0) return false;
          }
          return true;
        });
        list.sort((a, b) => coreCompareIds(a.id, b.id) * (order === "ascending" ? 1 : -1));
        return corePageFrom(list.map(coreClone), limit, order, "id");
      });
    },
    async submissionByRequest(conversationId, requestId, context) {
      return await run(async () => {
        coreCheckContext(context);
        const found = Object.values(state.submissions).find((s) => coreIdKey(s.conversationId) === coreIdKey(conversationId) && s.requestId === requestId);
        return found ? coreClone(found) : undefined;
      });
    },
    async findDocument(address, at = "current", context) {
      return await run(async () => {
        coreCheckContext(context);
        const seq = at === "current" ? undefined : Number(at);
        let best;
        for (const doc of Object.values(state.documents)) {
          if (!coreAddressMatch(doc.record, address)) continue;
          if (!coreAliveAt(doc.record, at, seq)) continue;
          if (!best || coreCompareIds(doc.record.createdAt, best.record.createdAt) > 0 || coreCompareIds(doc.record.id, best.record.id) > 0) best = doc;
        }
        return best ? coreClone(best.record) : undefined;
      });
    },
    async document(id, at = "current", context) {
      return await run(async () => {
        coreCheckContext(context);
        const doc = state.documents[coreIdKey(id)];
        if (!doc) return undefined;
        const seq = at === "current" ? undefined : Number(at);
        if (!coreAliveAt(doc.record, at, seq)) return undefined;
        const mat = materializeDoc(doc, at);
        if (!mat) return undefined;
        return { record: coreClone(doc.record), version: mat.version, value: mat.value, deltasSinceBase: mat.deltasSinceBase };
      });
    },
    async scanDocuments(query = {}, limit = 100, cursor, context) {
      return await run(async () => {
        coreCheckContext(context);
        const at = query.at === undefined ? "current" : query.at;
        const seq = at === "current" ? undefined : Number(at);
        const order = query.order || (cursor && cursor.order) || "ascending";
        let list = Object.values(state.documents).filter((doc) => {
          if (!coreScopeEqual(doc.record.scope, query.scope)) return false;
          if (query.kind !== undefined && doc.record.kind !== query.kind) return false;
          if (!coreAliveAt(doc.record, at, seq)) return false;
          if (cursor && cursor.after !== undefined) {
            const cmp = coreCompareIds(doc.record.id, cursor.after);
            if (order === "ascending" ? cmp <= 0 : cmp >= 0) return false;
          }
          return true;
        });
        list.sort((a, b) => coreCompareIds(a.record.id, b.record.id) * (order === "ascending" ? 1 : -1));
        return corePageFrom(list.map((d) => coreClone(d.record)), limit, order, "id");
      });
    },
    publishing(publish) { if (typeof publish === "function") publish(); },
    async close(context) {
      coreCheckContext(context);
      closed = true;
    }
  };
  return api;
}
export function bindDurableStorage(target, adapter, options = {}) {
  const core = createDurableStorageCore(adapter, options);
  const methods = ["mintId", "commit", "conversation", "scanConversations", "entry", "findLatestHeadMarker", "scanEntries", "task", "scanTasks", "submission", "scanSubmissions", "submissionByRequest", "findDocument", "document", "scanDocuments", "publishing", "read", "write"];
  for (const name of methods) {
    if (typeof core[name] === "function" && typeof target[name] !== "function") {
      Object.defineProperty(target, name, { value: core[name].bind(core), writable: true, configurable: true, enumerable: false });
    }
  }
  const originalClose = typeof target.close === "function" ? target.close.bind(target) : null;
  Object.defineProperty(target, "close", {
    value: async function(context) {
      try { await core.close(context); } finally { if (originalClose) await originalClose(); }
    },
    writable: true, configurable: true, enumerable: false
  });
  target._durableCore = core;
  return target;
}
export default { createDurableStorageCore, bindDurableStorage, StorageRequestError };
)PIJS";
const char* kNodeSqlite = R"PIJS(
function callSqliteHost(op, params) {
  if (!globalThis.piHost || typeof piHost.call !== "function") {
    throw new Error("pi-cpp: sqlite host bridge is unavailable");
  }
  return piHost.call("ext.sync", op, params || {});
}
function normalizeSqliteValue(value) {
  if (value === undefined) return null;
  if (typeof value === "bigint") return Number(value);
  if (value instanceof Uint8Array) return Array.from(value);
  if (value instanceof ArrayBuffer) return Array.from(new Uint8Array(value));
  if (ArrayBuffer.isView(value)) return Array.from(new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
  return value;
}
function normalizeSqliteParams(args) {
  if (args.length === 0) return [];
  if (args.length === 1) {
    const first = args[0];
    if (Array.isArray(first)) return first.map(normalizeSqliteValue);
    if (first instanceof Uint8Array || first instanceof ArrayBuffer || ArrayBuffer.isView(first)) return [normalizeSqliteValue(first)];
    if (first && typeof first === "object" && !(first instanceof Date)) {
      const out = {};
      for (const key of Object.keys(first)) out[key] = normalizeSqliteValue(first[key]);
      return out;
    }
    return [normalizeSqliteValue(first)];
  }
  return args.map(normalizeSqliteValue);
}
function sqliteRowToObject(columns, row) {
  const out = {};
  for (let i = 0; i < columns.length; i++) {
    let value = row[i];
    if (Array.isArray(value)) value = Uint8Array.from(value);
    out[columns[i]] = value;
  }
  return out;
}
export class StatementSync {
  constructor(db, sql) { this.db = db; this.sql = sql; }
  _requireOpen() {
    if (!this.db || !this.db._handle) throw new Error("database is not open");
  }
  run(...args) {
    this._requireOpen();
    return callSqliteHost("sqlite.run", { handle: this.db._handle, sql: this.sql, params: normalizeSqliteParams(args) });
  }
  get(...args) {
    this._requireOpen();
    const result = callSqliteHost("sqlite.query", { handle: this.db._handle, sql: this.sql, params: normalizeSqliteParams(args) });
    if (!result || !result.rows || result.rows.length === 0) return undefined;
    return sqliteRowToObject(result.columns || [], result.rows[0]);
  }
  all(...args) {
    this._requireOpen();
    const result = callSqliteHost("sqlite.query", { handle: this.db._handle, sql: this.sql, params: normalizeSqliteParams(args) });
    if (!result || !result.rows) return [];
    return result.rows.map((row) => sqliteRowToObject(result.columns || [], row));
  }
  iterate(...args) {
    return this.all(...args)[Symbol.iterator]();
  }
}
export class DatabaseSync {
  constructor(path, options) {
    if (typeof path !== "string") throw new TypeError("database path must be a string");
    const opts = options && typeof options === "object" ? options : {};
    this._path = path;
    this._options = opts;
    this._handle = 0;
    const opened = callSqliteHost("sqlite.open", { path, readOnly: !!opts.readOnly });
    this._handle = Number(opened && opened.handle) || 0;
    if (this._handle && opts.enableForeignKeyConstraints === false) {
      callSqliteHost("sqlite.exec", { handle: this._handle, sql: "PRAGMA foreign_keys = OFF;" });
    }
  }
  get isOpen() { return this._handle !== 0; }
  _requireOpen() {
    if (!this._handle) throw new Error("database is not open");
  }
  exec(sql) {
    this._requireOpen();
    callSqliteHost("sqlite.exec", { handle: this._handle, sql: String(sql) });
  }
  prepare(sql) {
    this._requireOpen();
    return new StatementSync(this, String(sql));
  }
  close() {
    if (!this._handle) return;
    const handle = this._handle;
    this._handle = 0;
    callSqliteHost("sqlite.close", { handle });
  }
}
export default { DatabaseSync, StatementSync };
)PIJS";

const char* kPiDurableSqlite = R"PIJS(
import { bindDurableStorage } from "@earendil-works/pi-durable/internal/core";
export const CURRENT_SQLITE_SCHEMA_VERSION = 3;
const IDENT_RE = /^[A-Za-z_][A-Za-z0-9_]*$/;
function validateSqlitePrefix(prefix) {
  if (prefix === undefined || prefix === null || prefix === "") return "";
  if (typeof prefix !== "string" || !IDENT_RE.test(prefix) || /^sqlite_/i.test(prefix)) {
    throw new Error("Invalid SQLite prefix: " + String(prefix));
  }
  return prefix;
}
function sqliteTable(prefix, name) {
  return prefix ? prefix + "_" + name : name;
}
function quoteSqliteIdent(name) {
  return '"' + String(name).replace(/"/g, '""') + '"';
}
function requireSqliteDatabase(db) {
  if (!db || typeof db.exec !== "function" || typeof db.prepare !== "function") {
    throw new TypeError("SqliteStorage.open requires a SQLite database object");
  }
}
function sqliteNow() { return new Date().toISOString(); }
function sqliteMigrationStatements(t) {
  return [
    "CREATE TABLE IF NOT EXISTS " + quoteSqliteIdent(t("durable_schema")) + " (version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_at TEXT NOT NULL)",
  ];
}
export const SQLITE_MIGRATIONS = [
  {
    version: 1,
    name: "durable_core",
    tables: [
      "durable_metadata(key TEXT PRIMARY KEY, value TEXT NOT NULL, updated_at TEXT NOT NULL)",
      "durable_ids(kind TEXT PRIMARY KEY, next_id INTEGER NOT NULL)",
      "durable_conversations(conversation_id TEXT PRIMARY KEY, next_entry_id INTEGER NOT NULL DEFAULT 0, value TEXT NOT NULL DEFAULT '{}', updated_at TEXT NOT NULL)",
      "durable_entries(conversation_id TEXT NOT NULL, entry_id TEXT NOT NULL, offset INTEGER NOT NULL, value TEXT NOT NULL, PRIMARY KEY (conversation_id, entry_id))",
      "durable_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL, updated_at TEXT NOT NULL)",
    ],
  },
  {
    version: 2,
    name: "durable_tasks",
    tables: [
      "durable_tasks(task_id TEXT PRIMARY KEY, conversation_id TEXT, status TEXT NOT NULL, value TEXT, updated_at TEXT NOT NULL)",
      "durable_submissions(submission_id TEXT PRIMARY KEY, task_id TEXT, value TEXT, created_at TEXT NOT NULL)",
      "durable_record_ids(scope TEXT NOT NULL, record_id TEXT NOT NULL, created_at TEXT NOT NULL, PRIMARY KEY (scope, record_id))",
    ],
  },
  {
    version: 3,
    name: "durable_documents",
    tables: [
      "durable_documents(conversation_id TEXT NOT NULL, doc_id TEXT NOT NULL, value TEXT NOT NULL, revision INTEGER NOT NULL DEFAULT 0, updated_at TEXT NOT NULL, PRIMARY KEY (conversation_id, doc_id))",
      "durable_document_revisions(conversation_id TEXT NOT NULL, doc_id TEXT NOT NULL, revision INTEGER NOT NULL, value TEXT NOT NULL, created_at TEXT NOT NULL, PRIMARY KEY (conversation_id, doc_id, revision))",
    ],
  },
];
export async function applySqliteMigrations(db, options = {}) {
  requireSqliteDatabase(db);
  const prefix = validateSqlitePrefix(options && options.prefix);
  const t = (name) => sqliteTable(prefix, name);
  const schemaTable = quoteSqliteIdent(t("durable_schema"));
  db.exec("CREATE TABLE IF NOT EXISTS " + schemaTable + " (version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_at TEXT NOT NULL)");
  const applied = db.prepare("SELECT version FROM " + schemaTable + " ORDER BY version").all();
  let current = 0;
  for (const row of applied) current = Math.max(current, Number(row.version) || 0);
  for (const migration of SQLITE_MIGRATIONS) {
    if (migration.version <= current) continue;
    db.exec("BEGIN IMMEDIATE");
    try {
      for (const table of migration.tables) {
        db.exec("CREATE TABLE IF NOT EXISTS " + quoteSqliteIdent(t(table.slice(0, table.indexOf("(")))) + table.slice(table.indexOf("(")));
      }
      db.prepare("INSERT INTO " + schemaTable + "(version, name, applied_at) VALUES (?, ?, ?)").run(migration.version, migration.name, sqliteNow());
      db.exec("COMMIT");
    } catch (error) {
      try { db.exec("ROLLBACK"); } catch (_) {}
      throw error;
    }
  }
  return Math.max(current, CURRENT_SQLITE_SCHEMA_VERSION);
}
const SQLITE_CORE_META_PREFIX = "__core_meta__:";
const SQLITE_CORE_KV_PREFIX = "__core_kv__:";
const SQLITE_CORE_DOC_CONVERSATION = "__core__";
function sqliteCoreLoad(db, prefix) {
  const t = (name) => quoteSqliteIdent(sqliteTable(prefix, name));
  const legacy = db.prepare("SELECT value FROM " + t("durable_metadata") + " WHERE key = ?").get("__durable_core__");
  const conversations = db.prepare("SELECT value FROM " + t("durable_conversations")).all();
  const entries = db.prepare("SELECT offset, value FROM " + t("durable_entries")).all();
  const tasks = db.prepare("SELECT value FROM " + t("durable_tasks")).all();
  const submissions = db.prepare("SELECT value FROM " + t("durable_submissions")).all();
  const documents = db.prepare("SELECT value FROM " + t("durable_documents") + " WHERE conversation_id = ?").all(SQLITE_CORE_DOC_CONVERSATION);
  const hasRows = conversations.length || entries.length || tasks.length || submissions.length || documents.length;
  if (!hasRows && legacy && legacy.value) {
    try { return JSON.parse(legacy.value); } catch (_) {}
  }
  const state = { version: 1, nextId: 2, nextSeq: 1, conversations: {}, entries: {}, entrySeq: {}, tasks: {}, submissions: {}, documents: {}, nextDocId: 2, kv: {}, meta: {} };
  for (const row of db.prepare("SELECT kind, next_id FROM " + t("durable_ids")).all()) {
    if (row.kind === "next_id") state.nextId = Number(row.next_id) || 2;
    else if (row.kind === "next_seq") state.nextSeq = Number(row.next_id) || 1;
    else if (row.kind === "next_doc_id") state.nextDocId = Number(row.next_id) || 2;
  }
  for (const row of db.prepare("SELECT key, value FROM " + t("durable_metadata") + " WHERE key LIKE '__core_meta__:%'").all()) {
    try { state.meta[row.key.slice(SQLITE_CORE_META_PREFIX.length)] = JSON.parse(row.value); } catch (_) {}
  }
  for (const row of db.prepare("SELECT key, value FROM " + t("durable_kv") + " WHERE key LIKE '__core_kv__:%'").all()) {
    try { state.kv[row.key.slice(SQLITE_CORE_KV_PREFIX.length)] = JSON.parse(row.value); } catch (_) {}
  }
  for (const row of conversations) { try { const rec = JSON.parse(row.value); state.conversations[String(rec.id)] = rec; } catch (_) {} }
  for (const row of entries) { try { const rec = JSON.parse(row.value); state.entries[String(rec.id)] = rec; state.entrySeq[String(rec.id)] = Number(row.offset) || 0; } catch (_) {} }
  for (const row of tasks) { try { const rec = JSON.parse(row.value); state.tasks[String(rec.id)] = rec; } catch (_) {} }
  for (const row of submissions) { try { const rec = JSON.parse(row.value); state.submissions[String(rec.id)] = rec; } catch (_) {} }
  for (const row of documents) {
    try {
      const parsed = JSON.parse(row.value);
      const doc = parsed && parsed.record ? parsed : { record: parsed, revisions: [] };
      if (doc.record && doc.record.id !== undefined) state.documents[String(doc.record.id)] = doc;
    } catch (_) {}
  }
  return state;
}
function sqliteCoreSave(db, prefix, state) {
  const t = (name) => quoteSqliteIdent(sqliteTable(prefix, name));
  const now = sqliteNow();
  db.exec("BEGIN IMMEDIATE");
  try {
    for (const table of ["durable_conversations", "durable_entries", "durable_tasks", "durable_submissions", "durable_record_ids", "durable_ids"]) {
      db.exec("DELETE FROM " + t(table));
    }
    db.exec("DELETE FROM " + t("durable_documents") + " WHERE conversation_id = '" + SQLITE_CORE_DOC_CONVERSATION + "'");
    db.exec("DELETE FROM " + t("durable_document_revisions") + " WHERE conversation_id = '" + SQLITE_CORE_DOC_CONVERSATION + "'");
    db.exec("DELETE FROM " + t("durable_metadata") + " WHERE key LIKE '__core_meta__:%'");
    db.exec("DELETE FROM " + t("durable_kv") + " WHERE key LIKE '__core_kv__:%'");
    const putId = db.prepare("INSERT INTO " + t("durable_ids") + "(kind, next_id) VALUES (?, ?)");
    putId.run("next_id", Number(state.nextId) || 2);
    putId.run("next_seq", Number(state.nextSeq) || 1);
    putId.run("next_doc_id", Number(state.nextDocId) || 2);
    const putMeta = db.prepare("INSERT INTO " + t("durable_metadata") + "(key, value, updated_at) VALUES (?, ?, ?)");
    for (const [key, value] of Object.entries(state.meta || {})) putMeta.run(SQLITE_CORE_META_PREFIX + key, JSON.stringify(value), now);
    const putKv = db.prepare("INSERT INTO " + t("durable_kv") + "(key, value, updated_at) VALUES (?, ?, ?)");
    for (const [key, value] of Object.entries(state.kv || {})) putKv.run(SQLITE_CORE_KV_PREFIX + key, JSON.stringify(value), now);
    const putConv = db.prepare("INSERT INTO " + t("durable_conversations") + "(conversation_id, next_entry_id, value, updated_at) VALUES (?, ?, ?, ?)");
    for (const rec of Object.values(state.conversations || {})) putConv.run(String(rec.id), 0, JSON.stringify(rec), now);
    const putEntry = db.prepare("INSERT INTO " + t("durable_entries") + "(conversation_id, entry_id, offset, value) VALUES (?, ?, ?, ?)");
    for (const rec of Object.values(state.entries || {})) {
      putEntry.run(String(rec.conversationId), String(rec.id), Number((state.entrySeq || {})[String(rec.id)]) || 0, JSON.stringify(rec));
    }
    const putTask = db.prepare("INSERT INTO " + t("durable_tasks") + "(task_id, conversation_id, status, value, updated_at) VALUES (?, ?, ?, ?, ?)");
    for (const rec of Object.values(state.tasks || {})) {
      putTask.run(String(rec.id), rec.conversationId === undefined ? null : String(rec.conversationId), rec.state && rec.state.status ? String(rec.state.status) : "", JSON.stringify(rec), now);
    }
    const putSub = db.prepare("INSERT INTO " + t("durable_submissions") + "(submission_id, task_id, value, created_at) VALUES (?, ?, ?, ?)");
    for (const rec of Object.values(state.submissions || {})) {
      putSub.run(String(rec.id), rec.taskId === undefined ? null : String(rec.taskId), JSON.stringify(rec), rec.createdAt !== undefined ? String(rec.createdAt) : now);
    }
    const putDoc = db.prepare("INSERT INTO " + t("durable_documents") + "(conversation_id, doc_id, value, revision, updated_at) VALUES (?, ?, ?, ?, ?)");
    const putRev = db.prepare("INSERT INTO " + t("durable_document_revisions") + "(conversation_id, doc_id, revision, value, created_at) VALUES (?, ?, ?, ?, ?)");
    const putRec = db.prepare("INSERT OR REPLACE INTO " + t("durable_record_ids") + "(scope, record_id, created_at) VALUES (?, ?, ?)");
    for (const doc of Object.values(state.documents || {})) {
      const rec = doc.record || {};
      const docId = String(rec.id !== undefined ? rec.id : doc.id);
      const convId = SQLITE_CORE_DOC_CONVERSATION;
      const revs = Array.isArray(doc.revisions) ? doc.revisions : [];
      const lastSeq = revs.length ? Number(revs[revs.length - 1].seq) || revs.length : 0;
      putDoc.run(convId, docId, JSON.stringify(doc), lastSeq, now);
      for (let i = 0; i < revs.length; i++) {
        putRev.run(convId, docId, Number(revs[i].seq) || i + 1, JSON.stringify(revs[i]), now);
      }
      putRec.run("document", docId, now);
    }
    for (const rec of Object.values(state.conversations || {})) putRec.run("conversation", String(rec.id), now);
    for (const rec of Object.values(state.entries || {})) putRec.run("entry", String(rec.id), now);
    for (const rec of Object.values(state.tasks || {})) putRec.run("task", String(rec.id), now);
    for (const rec of Object.values(state.submissions || {})) putRec.run("submission", String(rec.id), now);
    db.exec("COMMIT");
  } catch (error) {
    try { db.exec("ROLLBACK"); } catch (_) {}
    throw error;
  }
}
export class SqliteStorage {
  constructor(db, prefix, options = {}) {
    this.db = db;
    this.prefix = prefix;
    this.ownsDb = !!options.closeDb;
    this.closed = false;
    this.kvTable = quoteSqliteIdent(sqliteTable(prefix, "durable_kv"));
    this.metadataTable = quoteSqliteIdent(sqliteTable(prefix, "durable_metadata"));
    const self = this;
    bindDurableStorage(this, {
      load: async () => { self._requireOpen(); return sqliteCoreLoad(self.db, prefix); },
      save: async (state) => { self._requireOpen(); sqliteCoreSave(self.db, prefix, state); },
    });
  }
  static async open(db, options = {}) {
    requireSqliteDatabase(db);
    const prefix = validateSqlitePrefix(options && options.prefix);
    await applySqliteMigrations(db, { prefix });
    return new SqliteStorage(db, prefix, options);
  }
  _requireOpen() {
    if (this.closed) throw new Error("SqliteStorage is closed");
  }
  async read(key) {
    this._requireOpen();
    const row = this.db.prepare("SELECT value FROM " + this.kvTable + " WHERE key = ?").get(String(key));
    if (!row) return undefined;
    return JSON.parse(row.value);
  }
  async write(key, value) {
    this._requireOpen();
    const encoded = JSON.stringify(value === undefined ? null : value);
    this.db.prepare("INSERT INTO " + this.kvTable + "(key, value, updated_at) VALUES (?, ?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at").run(String(key), encoded, sqliteNow());
    return value;
  }
  async delete(key) {
    this._requireOpen();
    this.db.prepare("DELETE FROM " + this.kvTable + " WHERE key = ?").run(String(key));
  }
  async load(conversationId) {
    return this.read("durable:" + String(conversationId));
  }
  async save(conversationId, value) {
    await this.write("durable:" + String(conversationId), value);
  }
  async getMetadata(key) {
    this._requireOpen();
    const row = this.db.prepare("SELECT value FROM " + this.metadataTable + " WHERE key = ?").get(String(key));
    return row ? JSON.parse(row.value) : undefined;
  }
  async setMetadata(key, value) {
    this._requireOpen();
    const encoded = JSON.stringify(value === undefined ? null : value);
    this.db.prepare("INSERT INTO " + this.metadataTable + "(key, value, updated_at) VALUES (?, ?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at").run(String(key), encoded, sqliteNow());
    return value;
  }
  async getDocument(conversationId, docId) {
    this._requireOpen();
    const table = quoteSqliteIdent(sqliteTable(this.prefix, "durable_documents"));
    const row = this.db.prepare("SELECT value FROM " + table + " WHERE conversation_id = ? AND doc_id = ?").get(String(conversationId), String(docId));
    return row ? JSON.parse(row.value) : undefined;
  }
  async putDocument(conversationId, docId, value) {
    this._requireOpen();
    const documents = quoteSqliteIdent(sqliteTable(this.prefix, "durable_documents"));
    const revisions = quoteSqliteIdent(sqliteTable(this.prefix, "durable_document_revisions"));
    const encoded = JSON.stringify(value === undefined ? null : value);
    const now = sqliteNow();
    this.db.exec("BEGIN IMMEDIATE");
    try {
      const previous = this.db.prepare("SELECT revision FROM " + documents + " WHERE conversation_id = ? AND doc_id = ?").get(String(conversationId), String(docId));
      const revision = previous ? (Number(previous.revision) || 0) + 1 : 1;
      this.db.prepare("INSERT INTO " + documents + "(conversation_id, doc_id, value, revision, updated_at) VALUES (?, ?, ?, ?, ?) ON CONFLICT(conversation_id, doc_id) DO UPDATE SET value = excluded.value, revision = excluded.revision, updated_at = excluded.updated_at").run(String(conversationId), String(docId), encoded, revision, now);
      this.db.prepare("INSERT INTO " + revisions + "(conversation_id, doc_id, revision, value, created_at) VALUES (?, ?, ?, ?, ?)").run(String(conversationId), String(docId), revision, encoded, now);
      this.db.exec("COMMIT");
      return revision;
    } catch (error) {
      try { this.db.exec("ROLLBACK"); } catch (_) {}
      throw error;
    }
  }
  async close() {
    if (this.closed) return;
    this.closed = true;
    if (this.ownsDb && this.db && typeof this.db.close === "function") this.db.close();
  }
}
export default { CURRENT_SQLITE_SCHEMA_VERSION, SQLITE_MIGRATIONS, applySqliteMigrations, SqliteStorage };
)PIJS";

const char* kPiDurableSqliteNode = R"PIJS(
import { DatabaseSync } from "node:sqlite";
import { SqliteStorage } from "@earendil-works/pi-durable/storage/sqlite";
export function openNodeSqliteDatabase(path, options = {}) {
  const opts = options && typeof options === "object" ? options : {};
  const db = new DatabaseSync(path, { readOnly: !!opts.readOnly, enableForeignKeyConstraints: opts.enableForeignKeyConstraints !== false });
  return db;
}
export function openNodeSqliteStorage(path, options = {}) {
  const opts = options && typeof options === "object" ? options : {};
  let db;
  try {
    db = openNodeSqliteDatabase(path, opts);
  } catch (error) {
    return Promise.reject(error);
  }
  return SqliteStorage.open(db, { ...opts, closeDb: true }).catch((error) => {
    try { db.close(); } catch (_) {}
    throw error;
  });
}
export { DatabaseSync, SqliteStorage };
export default { openNodeSqliteStorage, openNodeSqliteDatabase, DatabaseSync, SqliteStorage };
)PIJS";

const char* kPiDurableMemory = R"PIJS(
import { bindDurableStorage } from "@earendil-works/pi-durable/internal/core";
function cloneMemoryValue(value) {
  return value === undefined ? undefined : JSON.parse(JSON.stringify(value));
}
export class MemoryStorage {
  constructor(initial = {}) {
    this.kv = new Map();
    if (initial && typeof initial === "object") {
      for (const [key, value] of Object.entries(initial)) this.kv.set(String(key), cloneMemoryValue(value));
    }
    this.metadata = new Map();
    this.documents = new Map();
    this.closed = false;
    const self = this;
    bindDurableStorage(this, {
      load: async () => await self.getMetadata("__durable_core__"),
      save: async (state) => { await self.setMetadata("__durable_core__", state); },
    });
  }
  _requireOpen() {
    if (this.closed) throw new Error("MemoryStorage is closed");
  }
  async read(key) {
    this._requireOpen();
    return cloneMemoryValue(this.kv.get(String(key)));
  }
  async write(key, value) {
    this._requireOpen();
    this.kv.set(String(key), cloneMemoryValue(value === undefined ? null : value));
    return value;
  }
  async delete(key) {
    this._requireOpen();
    this.kv.delete(String(key));
  }
  async load(conversationId) {
    return this.read("durable:" + String(conversationId));
  }
  async save(conversationId, value) {
    await this.write("durable:" + String(conversationId), value);
  }
  async getMetadata(key) {
    this._requireOpen();
    return cloneMemoryValue(this.metadata.get(String(key)));
  }
  async setMetadata(key, value) {
    this._requireOpen();
    this.metadata.set(String(key), cloneMemoryValue(value === undefined ? null : value));
    return value;
  }
  async getDocument(conversationId, docId) {
    this._requireOpen();
    const entry = this.documents.get(String(conversationId) + "\u0000" + String(docId));
    return entry ? cloneMemoryValue(entry.value) : undefined;
  }
  async putDocument(conversationId, docId, value) {
    this._requireOpen();
    const key = String(conversationId) + "\u0000" + String(docId);
    const previous = this.documents.get(key);
    const revision = (previous ? Number(previous.revision) || 0 : 0) + 1;
    this.documents.set(key, { revision, value: cloneMemoryValue(value === undefined ? null : value) });
    return revision;
  }
  async close() {
    this.closed = true;
  }
}
export function createMemoryStorage(initial) {
  return new MemoryStorage(initial);
}
export default { MemoryStorage, createMemoryStorage };
)PIJS";

const char* kPiDurableJsonl = R"PIJS(
import fs from "node:fs";
import { bindDurableStorage } from "@earendil-works/pi-durable/internal/core";
import path from "node:path";
function cloneJsonlValue(value) {
  return value === undefined ? undefined : JSON.parse(JSON.stringify(value));
}
export class JsonlCorruptionError extends Error {
  constructor(message, cause) {
    super(message, cause === undefined ? undefined : { cause });
    this.name = "JsonlCorruptionError";
  }
}
export class JsonlStorageReadOnlyError extends Error {
  constructor() {
    super("JSONL storage is open read-only");
    this.name = "JsonlStorageReadOnlyError";
  }
}
export class JsonlStoragePoisonedError extends Error {
  constructor(cause) {
    super("JSONL storage is poisoned and must be reopened", { cause });
    this.name = "JsonlStoragePoisonedError";
  }
}
export class JsonlStorage {
  constructor(directory, options = {}) {
    this.directory = String(directory);
    this.file = path.join(this.directory, "main.jsonl");
    this.options = options && typeof options === "object" ? options : {};
    this.readOnly = !!this.options.readOnly;
    this.fsync = !!this.options.fsync;
    this.kv = new Map();
    this.metadata = new Map();
    this.documents = new Map();
    this.closed = false;
    this.poisoned = false;
    this._load();
    const self = this;
    bindDurableStorage(this, {
      load: async () => await self.getMetadata("__durable_core__"),
      save: async (state) => { await self.setMetadata("__durable_core__", state); },
    });
  }
  static async open(directory, contextOrOptions = {}, maybeOptions = {}) {
    const options = maybeOptions && typeof maybeOptions === "object" && Object.keys(maybeOptions).length > 0
      ? maybeOptions : contextOrOptions;
    return new JsonlStorage(directory, options);
  }
  _load() {
    try {
      if (!this.readOnly) fs.mkdirSync(this.directory, { recursive: true });
      if (!fs.existsSync(this.file)) return;
      const text = fs.readFileSync(this.file, "utf8");
      for (const line of text.split("\n")) {
        if (!line.trim()) continue;
        let record;
        try { record = JSON.parse(line); } catch (error) {
          throw new JsonlCorruptionError("Invalid JSONL record: " + String(error && error.message || error), error);
        }
        this._apply(record);
      }
    } catch (error) {
      if (error instanceof JsonlCorruptionError) throw error;
      throw new JsonlCorruptionError("Failed to read JSONL storage: " + String(error && error.message || error), error);
    }
  }
  _apply(record) {
    if (!record || typeof record !== "object" || typeof record.op !== "string") {
      throw new JsonlCorruptionError("Invalid JSONL storage record");
    }
    if (record.op === "write") this.kv.set(String(record.key), record.value);
    else if (record.op === "delete") this.kv.delete(String(record.key));
    else if (record.op === "meta") this.metadata.set(String(record.key), record.value);
    else if (record.op === "doc") this.documents.set(String(record.key), { revision: Number(record.revision) || 0, value: record.value });
    else throw new JsonlCorruptionError("Unknown JSONL record operation: " + record.op);
  }
  _requireOpen() {
    if (this.closed) throw new Error("JsonlStorage is closed");
  }
  _requireWritable() {
    this._requireOpen();
    if (this.poisoned) throw new JsonlStoragePoisonedError(new Error("storage is poisoned"));
    if (this.readOnly) throw new JsonlStorageReadOnlyError();
  }
  _append(record) {
    this._requireWritable();
    try {
      fs.appendFileSync(this.file, JSON.stringify(record) + "\n", { encoding: "utf8" });
      this._apply(record);
    } catch (error) {
      this.poisoned = true;
      throw error;
    }
  }
  async read(key) {
    this._requireOpen();
    return cloneJsonlValue(this.kv.get(String(key)));
  }
  async write(key, value) {
    this._requireWritable();
    const stored = value === undefined ? null : value;
    this._append({ op: "write", key: String(key), value: stored });
    return value;
  }
  async delete(key) {
    this._requireWritable();
    this._append({ op: "delete", key: String(key) });
  }
  async load(conversationId) {
    return this.read("durable:" + String(conversationId));
  }
  async save(conversationId, value) {
    return this.write("durable:" + String(conversationId), value);
  }
  async getMetadata(key) {
    this._requireOpen();
    return cloneJsonlValue(this.metadata.get(String(key)));
  }
  async setMetadata(key, value) {
    this._requireWritable();
    const stored = value === undefined ? null : value;
    this._append({ op: "meta", key: String(key), value: stored });
    return value;
  }
  async getDocument(conversationId, docId) {
    this._requireOpen();
    const entry = this.documents.get(String(conversationId) + "\u0000" + String(docId));
    return entry ? cloneJsonlValue(entry.value) : undefined;
  }
  async putDocument(conversationId, docId, value) {
    this._requireWritable();
    const key = String(conversationId) + "\u0000" + String(docId);
    const previous = this.documents.get(key);
    const revision = (previous ? Number(previous.revision) || 0 : 0) + 1;
    const stored = value === undefined ? null : value;
    this._append({ op: "doc", key, revision, value: stored });
    return revision;
  }
  async close() {
    this.closed = true;
  }
}
export default { JsonlCorruptionError, JsonlStorage, JsonlStoragePoisonedError, JsonlStorageReadOnlyError };
)PIJS";

const char* kPiDurableJsonlNode = R"PIJS(
import { JsonlStorage, JsonlCorruptionError, JsonlStoragePoisonedError, JsonlStorageReadOnlyError } from "@earendil-works/pi-durable/storage/jsonl";
export async function openNodeJsonlStorage(directory, contextOrOptions = {}, maybeOptions = {}) {
  const looksLikeContext = contextOrOptions && typeof contextOrOptions === "object" &&
    (typeof contextOrOptions.readFile === "function" || typeof contextOrOptions.open === "function" || typeof contextOrOptions.fs === "object");
  const options = looksLikeContext ? maybeOptions : contextOrOptions;
  return JsonlStorage.open(directory, options || {});
}
export { JsonlStorage, JsonlCorruptionError, JsonlStoragePoisonedError, JsonlStorageReadOnlyError };
export default { openNodeJsonlStorage, JsonlStorage, JsonlCorruptionError, JsonlStoragePoisonedError, JsonlStorageReadOnlyError };
)PIJS";

const char* kPiDurableIndexedDb = R"PIJS(
import { bindDurableStorage } from "@earendil-works/pi-durable/internal/core";
export const DURABLE_INDEXEDDB_VERSION = 1;
export const DURABLE_INDEXEDDB_STORES = ["meta", "record_ids", "conversations", "entries", "tasks", "submissions", "documents", "document_revisions"];
export const DURABLE_INDEXEDDB_INDEXES = [
  "conversations_by_owner_conversation", "conversations_by_owner_task",
  "entries_by_conversation", "entry_heads_by_conversation",
  "tasks_by_status", "tasks_by_conversation", "tasks_by_kind", "tasks_by_abort_requested", "tasks_by_background",
  "submissions_by_request", "submissions_by_conversation", "submissions_by_status",
  "documents_by_address", "documents_by_scope", "documents_by_scope_kind", "document_revisions_by_kind"
];
function indexDbClone(value) {
  return value === undefined ? undefined : (typeof structuredClone === "function" ? structuredClone(value) : JSON.parse(JSON.stringify(value)));
}
function indexDbFallback() {
  if (!globalThis.__piDurableIndexedDbStores) globalThis.__piDurableIndexedDbStores = new Map();
  return globalThis.__piDurableIndexedDbStores;
}
function idbRequest(req) {
  return new Promise((resolve, reject) => {
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error || new Error("IndexedDB request failed"));
  });
}
function idbTransactionDone(tx) {
  return new Promise((resolve, reject) => {
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error || new Error("IndexedDB transaction failed"));
    tx.onabort = () => reject(tx.error || new Error("IndexedDB transaction aborted"));
  });
}
function indexDbSplitState(state) {
  const bucket = { meta: [], record_ids: [], conversations: [], entries: [], tasks: [], submissions: [], documents: [], document_revisions: [] };
  const header = { version: state.version || 1, nextId: state.nextId || 2, nextSeq: state.nextSeq || 1, nextDocId: state.nextDocId || 2, meta: indexDbClone(state.meta || {}), kv: indexDbClone(state.kv || {}) };
  bucket.meta.push({ key: "state", value: header });
  for (const rec of Object.values(state.conversations || {})) {
    bucket.conversations.push(indexDbClone(rec));
    bucket.record_ids.push({ id: "conversation:" + String(rec.id), kind: "conversation", recordId: rec.id });
  }
  for (const rec of Object.values(state.entries || {})) {
    const row = indexDbClone(rec);
    row.__seq = Number((state.entrySeq || {})[String(rec.id)]) || 0;
    bucket.entries.push(row);
    bucket.record_ids.push({ id: "entry:" + String(rec.id), kind: "entry", recordId: rec.id });
  }
  for (const rec of Object.values(state.tasks || {})) {
    bucket.tasks.push(indexDbClone(rec));
    bucket.record_ids.push({ id: "task:" + String(rec.id), kind: "task", recordId: rec.id });
  }
  for (const rec of Object.values(state.submissions || {})) {
    bucket.submissions.push(indexDbClone(rec));
    bucket.record_ids.push({ id: "submission:" + String(rec.id), kind: "submission", recordId: rec.id });
  }
  for (const doc of Object.values(state.documents || {})) {
    const rec = doc.record || {};
    const docId = rec.id !== undefined ? rec.id : doc.id;
    const row = indexDbClone(rec);
    row.id = docId;
    bucket.documents.push(row);
    for (const rev of (Array.isArray(doc.revisions) ? doc.revisions : [])) {
      bucket.document_revisions.push({
        id: String(docId) + ":" + String(rev.seq), docId: docId, seq: rev.seq,
        kind: rev.kind, version: rev.version, ops: indexDbClone(rev.ops), value: indexDbClone(rev.value),
      });
    }
    bucket.record_ids.push({ id: "document:" + String(docId), kind: "document", recordId: docId });
  }
  return bucket;
}
function indexDbJoinState(bucket) {
  if (!bucket) return undefined;
  if (!Array.isArray(bucket.meta) && !Array.isArray(bucket.conversations) && bucket.version !== undefined) return indexDbClone(bucket);
  const rowsOf = (name) => Array.isArray(bucket[name]) ? bucket[name] : [];
  const center = rowsOf("meta").find((row) => row && row.key === "state");
  const header = center && center.value && typeof center.value === "object" ? center.value : {};
  const state = {
    version: header.version || 1, nextId: header.nextId || 2, nextSeq: header.nextSeq || 1, nextDocId: header.nextDocId || 2,
    conversations: {}, entries: {}, entrySeq: {}, tasks: {}, submissions: {}, documents: {},
    kv: indexDbClone(header.kv || {}), meta: indexDbClone(header.meta || {}),
  };
  for (const row of rowsOf("conversations")) state.conversations[String(row.id)] = indexDbClone(row);
  for (const row of rowsOf("entries")) {
    const rec = indexDbClone(row);
    const seq = Number(rec.__seq) || 0;
    delete rec.__seq;
    state.entries[String(rec.id)] = rec;
    state.entrySeq[String(rec.id)] = seq;
  }
  for (const row of rowsOf("tasks")) state.tasks[String(row.id)] = indexDbClone(row);
  for (const row of rowsOf("submissions")) state.submissions[String(row.id)] = indexDbClone(row);
  const revisions = new Map();
  for (const row of rowsOf("document_revisions")) {
    const key = String(row.docId);
    if (!revisions.has(key)) revisions.set(key, []);
    revisions.get(key).push({ kind: row.kind, version: row.version, ops: indexDbClone(row.ops), value: indexDbClone(row.value), seq: row.seq });
  }
  for (const rows of revisions.values()) rows.sort((a, b) => (Number(a.seq) || 0) - (Number(b.seq) || 0));
  for (const row of rowsOf("documents")) {
    const record = indexDbClone(row);
    const docId = String(record.id);
    state.documents[docId] = { record: record, revisions: revisions.get(docId) || [] };
  }
  return state;
}
export class IndexedDbStorage {
  constructor(name, options = {}) {
    this.name = String(name);
    this.options = options && typeof options === "object" ? options : {};
    this.closed = false;
    this._db = null;
    this._memory = !this.options.forceMemory && (this.options.indexedDB || (typeof globalThis !== "undefined" && globalThis.indexedDB)) ? null : true;
    const self = this;
    bindDurableStorage(this, {
      load: async () => await self._loadCoreState(),
      save: async (state) => await self._saveCoreState(state),
    });
  }
  static async open(name, options = {}) {
    const storage = new IndexedDbStorage(name, options);
    if (!storage._memory) await storage._openDb();
    return storage;
  }
  static async delete(name, options = {}) {
    const key = String(name);
    const map = indexDbFallback();
    map.delete(key);
    const factory = options && options.indexedDB ? options.indexedDB : (typeof globalThis !== "undefined" ? globalThis.indexedDB : undefined);
    if (factory && typeof factory.deleteDatabase === "function") {
      if (typeof factory.databases === "function" && options && options.forceMemory) return;
      await new Promise((resolve) => {
        try {
          const req = factory.deleteDatabase(key);
          req.onsuccess = () => resolve();
          req.onerror = () => resolve();
          req.onblocked = () => resolve();
        } catch (_) { resolve(); }
      });
    }
  }
  async _openDb() {
    if (this._db) return;
    const factory = this.options.indexedDB || globalThis.indexedDB;
    const req = factory.open(this.name, DURABLE_INDEXEDDB_VERSION);
    req.onupgradeneeded = () => {
      const db = req.result;
      const indexDefs = {
        conversations: [["conversations_by_owner_conversation", ["owner.conversationId"]], ["conversations_by_owner_task", ["owner.taskId"]]],
        entries: [["entries_by_conversation", ["conversationId"]], ["entry_heads_by_conversation", ["conversationId", "head"]]],
        tasks: [["tasks_by_status", ["state.status"]], ["tasks_by_conversation", ["conversationId"]], ["tasks_by_kind", ["kind"]], ["tasks_by_abort_requested", ["abortRequested"]], ["tasks_by_background", ["background"]]],
        submissions: [["submissions_by_request", ["conversationId", "requestId"]], ["submissions_by_conversation", ["conversationId"]], ["submissions_by_status", ["status"]]],
        documents: [["documents_by_address", ["kind", "key"]], ["documents_by_scope", ["scope"]], ["documents_by_scope_kind", ["kind"]]],
        document_revisions: [["document_revisions_by_kind", ["kind"]]],
      };
      for (const store of DURABLE_INDEXEDDB_STORES) {
        let os;
        if (!db.objectStoreNames.contains(store)) os = db.createObjectStore(store, { keyPath: store === "meta" ? "key" : "id" });
        else os = req.transaction ? req.transaction.objectStore(store) : null;
        if (!os) continue;
        for (const [name, keyPath] of (indexDefs[store] || [])) {
          try { if (!os.indexNames || !os.indexNames.contains(name)) os.createIndex(name, keyPath, { unique: false }); } catch (_) {}
        }
      }
    };
    this._db = await idbRequest(req);
  }
  async _loadCoreState() {
    if (this.closed) throw new Error("IndexedDbStorage is closed");
    if (this._memory) return indexDbJoinState(indexDbFallback().get(this.name));
    await this._openDb();
    const tx = this._db.transaction(DURABLE_INDEXEDDB_STORES, "readonly");
    const bucket = {};
    await Promise.all(DURABLE_INDEXEDDB_STORES.map(async (store) => {
      bucket[store] = await idbRequest(tx.objectStore(store).getAll());
    }));
    return indexDbJoinState(bucket);
  }
  async _saveCoreState(state) {
    if (this.closed) throw new Error("IndexedDbStorage is closed");
    const bucket = indexDbSplitState(state);
    if (this._memory) { indexDbFallback().set(this.name, bucket); return; }
    await this._openDb();
    const tx = this._db.transaction(DURABLE_INDEXEDDB_STORES, "readwrite");
    try {
      for (const store of DURABLE_INDEXEDDB_STORES) tx.objectStore(store).clear();
      for (const store of DURABLE_INDEXEDDB_STORES) {
        const os = tx.objectStore(store);
        for (const row of bucket[store]) os.put(row);
      }
    } catch (error) {
      try { tx.abort(); } catch (_) {}
      throw error;
    }
    await idbTransactionDone(tx);
  }
  async close(context) {
    if (this.closed) return;
    if (this._durableCore) await this._durableCore.close(context);
    this.closed = true;
    if (this._db && typeof this._db.close === "function") { try { this._db.close(); } catch (_) {} this._db = null; }
  }
}
export default { IndexedDbStorage, DURABLE_INDEXEDDB_VERSION, DURABLE_INDEXEDDB_STORES, DURABLE_INDEXEDDB_INDEXES };
)PIJS";

const char* kPiDurableStore = R"PIJS(
import { bindDurableStorage } from "@earendil-works/pi-durable/internal/core";
function storeFallback() {
  if (!globalThis.__piDurableStoreFallback) globalThis.__piDurableStoreFallback = new Map();
  return globalThis.__piDurableStoreFallback;
}
function storeClone(value) {
  return value === undefined ? undefined : (typeof structuredClone === "function" ? structuredClone(value) : JSON.parse(JSON.stringify(value)));
}
export class StoreStorage {
  constructor(store, owner, options = {}) {
    if (typeof owner !== "string" || owner.length === 0 || owner.includes("\u0000")) throw new TypeError("StoreStorage owner must be a non-empty string");
    this.store = store;
    this.owner = owner;
    this.options = options && typeof options === "object" ? options : {};
    this.closed = false;
    this._key = "pi-durable-store:" + owner + ":state";
    const self = this;
    bindDurableStorage(this, {
      load: async () => {
        if (self.store && typeof self.store.get === "function") return await self.store.get(self._key);
        if (self.store && typeof self.store.read === "function") return await self.store.read(self._key);
        return storeClone(storeFallback().get(self.owner));
      },
      save: async (state) => {
        const cloned = storeClone(state);
        if (self.store && typeof self.store.put === "function") { await self.store.put(self._key, cloned); return; }
        if (self.store && typeof self.store.set === "function") { await self.store.set(self._key, cloned); return; }
        if (self.store && typeof self.store.write === "function") { await self.store.write(self._key, cloned); return; }
        storeFallback().set(self.owner, cloned);
      },
    });
  }
  static async open(store, owner, context) {
    if (store && typeof store.ready === "function") await store.ready;
    return new StoreStorage(store, owner);
  }
  async close(context) {
    if (this.closed) return;
    if (this._durableCore) await this._durableCore.close(context);
    this.closed = true;
  }
}
export default { StoreStorage };
)PIJS";

const char* kPiOAuth = "export {};\n";
const char* kEmptyModule = "export {};\n";

const char* kNodePath = R"PIJS(import { minimatch } from "node:internal/minimatch";
import * as win32Path from "node:internal/path_win32";
function normalizeParts(parts) {
  const prefix = parts[0] && parts[0].startsWith("/") ? "/" : "";
  const out = [];
  for (const part of parts) {
    if (!part) continue;
    for (const seg of String(part).split("/")) {
      if (!seg || seg === ".") continue;
      if (seg === "..") { if (out.length > 0 && out[out.length - 1] !== "..") out.pop(); else if (!prefix) out.push(".."); }
      else out.push(seg);
    }
  }
  return prefix + out.join("/");
}
export const sep = "/";
export const delimiter = ":";
export function normalize(p) {
  const s = String(p === undefined ? "" : p);
  if (!s) return ".";
  const result = normalizeParts([s]);
  if (!result) return ".";
  if (s.length > 1 && s.endsWith("/") && !result.endsWith("/")) return result + "/";
  return result;
}
export function isAbsolute(p) { return String(p).startsWith("/"); }
export function join(...parts) { return normalizeParts(parts.map(String)); }
export function resolve(...parts) {
  let acc = "";
  for (let i = parts.length - 1; i >= 0; i--) {
    const part = String(parts[i]);
    if (!part) continue;
    acc = acc ? part + "/" + acc : part;
    if (part.startsWith("/")) break;
  }
  if (!acc.startsWith("/")) acc = (globalThis.process && globalThis.process.cwd ? globalThis.process.cwd() : "/") + "/" + acc;
  return normalizeParts([acc]);
}
export function dirname(p) {
  const s = normalize(p);
  if (s === "/" || s === ".") return s === "/" ? "/" : ".";
  const idx = s.lastIndexOf("/");
  if (idx < 0) return ".";
  if (idx === 0) return "/";
  return s.slice(0, idx);
}
export function basename(p, ext) {
  const s = String(p);
  const trimmed = s.length > 1 && s.endsWith("/") ? s.slice(0, -1) : s;
  const idx = trimmed.lastIndexOf("/");
  let base = idx >= 0 ? trimmed.slice(idx + 1) : trimmed;
  if (ext && base.endsWith(ext)) base = base.slice(0, base.length - ext.length);
  return base;
}
export function extname(p) {
  const base = basename(p);
  const idx = base.lastIndexOf(".");
  return idx <= 0 ? "" : base.slice(idx);
}
export function relative(from, to) {
  const a = normalize(from).split("/").filter(Boolean);
  const b = normalize(to).split("/").filter(Boolean);
  let i = 0;
  while (i < a.length && i < b.length && a[i] === b[i]) i++;
  const up = a.length - i;
  return [...Array(up).fill(".."), ...b.slice(i)].join("/") || "";
}
export function parse(p) {
  const dir = dirname(p);
  const base = basename(p);
  const ext = extname(p);
  return { root: String(p).startsWith("/") ? "/" : "", dir, base, ext, name: ext ? base.slice(0, -ext.length) : base };
}
export function format(parsed) { return join(parsed.dir || "", parsed.base || ((parsed.name || "") + (parsed.ext || ""))); }
function matchesGlobFor(path, pattern, platform) {
  return minimatch(String(path), String(pattern), { platform, windowsPathsNoEscape: platform === "win32" });
}
export function matchesGlob(path, pattern) {
  const platform = globalThis.process && globalThis.process.platform ? globalThis.process.platform : "posix";
  return matchesGlobFor(path, pattern, platform);
}
export function toNamespacedPath(path) { return String(path); }
export const posix = { sep, delimiter, normalize, isAbsolute, join, resolve, dirname, basename, extname, relative, parse, format, matchesGlob: (path, pattern) => matchesGlobFor(path, pattern, "posix"), toNamespacedPath };
export const win32 = win32Path;
export default { sep, delimiter, normalize, isAbsolute, join, resolve, dirname, basename, extname, relative, parse, format, matchesGlob, toNamespacedPath, posix, win32 };
)PIJS";

const char* kInternalPathWin32 = R"PIJS(import { minimatch } from "node:internal/minimatch";
const DOT = 46;
const SLASH = 47;
function wValidateString(value, name) {
  if (typeof value !== "string") {
    const error = new TypeError(`The "${name}" argument must be of type string. Received ${value === null ? "null" : typeof value}`);
    error.code = "ERR_INVALID_ARG_TYPE";
    throw error;
  }
}

function wNormalizeString(path, allowAboveRoot, separator, isSeparator) {
  let res = "";
  let lastSegmentLength = 0;
  let lastSlash = -1;
  let dots = 0;
  let code = 0;
  for (let i = 0; i <= path.length; ++i) {
    if (i < path.length) code = path.charCodeAt(i);
    else if (isSeparator(code)) break;
    else code = SLASH;
    if (isSeparator(code)) {
      if (lastSlash === i - 1 || dots === 1) {
        // Empty segment or ".": nothing to add.
      } else if (dots === 2) {
        if (res.length < 2 || lastSegmentLength !== 2 || res.charCodeAt(res.length - 1) !== DOT || res.charCodeAt(res.length - 2) !== DOT) {
          if (res.length > 2) {
            const lastSlashIndex = res.lastIndexOf(separator);
            if (lastSlashIndex === -1) {
              res = "";
              lastSegmentLength = 0;
            } else {
              res = res.slice(0, lastSlashIndex);
              lastSegmentLength = res.length - 1 - res.lastIndexOf(separator);
            }
            lastSlash = i;
            dots = 0;
            continue;
          } else if (res.length !== 0) {
            res = "";
            lastSegmentLength = 0;
            lastSlash = i;
            dots = 0;
            continue;
          }
        }
        if (allowAboveRoot) {
          res += res.length > 0 ? `${separator}..` : "..";
          lastSegmentLength = 2;
        }
      } else {
        if (res.length > 0) res += `${separator}${path.slice(lastSlash + 1, i)}`;
        else res = path.slice(lastSlash + 1, i);
        lastSegmentLength = i - lastSlash - 1;
      }
      lastSlash = i;
      dots = 0;
    } else if (code === DOT && dots !== -1) {
      ++dots;
    } else {
      dots = -1;
    }
  }
  return res;
}

function wFormatExt(ext) {
  return ext ? `${ext[0] === "." ? "" : "."}${ext}` : "";
}

function wFormat(sep, pathObject) {
  if (pathObject === null || typeof pathObject !== "object") {
    throw new TypeError(`The "pathObject" argument must be of type object. Received ${pathObject === null ? "null" : typeof pathObject}`);
  }
  const dir = pathObject.dir || pathObject.root;
  const base = pathObject.base || `${pathObject.name || ""}${formatExt(pathObject.ext)}`;
  if (!dir) return base;
  return dir === pathObject.root ? `${dir}${base}` : `${dir}${sep}${base}`;
}

function wScanSegment(path, start, isSeparator) {
  let startDot = -1;
  let startPart = start;
  let end = -1;
  let matchedSlash = true;
  let preDotState = 0;
  for (let i = path.length - 1; i >= start; --i) {
    const code = path.charCodeAt(i);
    if (isSeparator(code)) {
      if (!matchedSlash) {
        startPart = i + 1;
        break;
      }
      continue;
    }
    if (end === -1) {
      matchedSlash = false;
      end = i + 1;
    }
    if (code === DOT) {
      if (startDot === -1) startDot = i;
      else if (preDotState !== 1) preDotState = 1;
    } else if (startDot !== -1) {
      preDotState = -1;
    }
  }
  const noExt = startDot === -1 || preDotState === 0 || (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1);
  return { startPart, end, startDot: noExt ? -1 : startDot };
}

function wBasenameWith(path, suffix, start, isSeparator) {
  let end = -1;
  let matchedSlash = true;
  let begin = start;
  if (suffix !== undefined && suffix.length > 0 && suffix.length <= path.length - start) {
    if (suffix === path) return "";
    let extIdx = suffix.length - 1;
    let firstNonSlashEnd = -1;
    for (let i = path.length - 1; i >= start; --i) {
      const code = path.charCodeAt(i);
      if (isSeparator(code)) {
        if (!matchedSlash) {
          begin = i + 1;
          break;
        }
      } else {
        if (firstNonSlashEnd === -1) {
          matchedSlash = false;
          firstNonSlashEnd = i + 1;
        }
        if (extIdx >= 0) {
          if (code === suffix.charCodeAt(extIdx)) {
            if (--extIdx === -1) end = i;
          } else {
            extIdx = -1;
            end = firstNonSlashEnd;
          }
        }
      }
    }
    if (begin === end) end = firstNonSlashEnd;
    else if (end === -1) end = path.length;
    return path.slice(begin, end);
  }
  for (let i = path.length - 1; i >= start; --i) {
    if (isSeparator(path.charCodeAt(i))) {
      if (!matchedSlash) {
        begin = i + 1;
        break;
      }
    } else if (end === -1) {
      matchedSlash = false;
      end = i + 1;
    }
  }
  return end === -1 ? "" : path.slice(begin, end);
}

function createWin32() {
  const normalizeString = wNormalizeString, format = wFormat, scanSegment = wScanSegment, basenameWith = wBasenameWith, validateString = wValidateString;
  const SLASH = 47;
  const BACKSLASH = 92;
  const COLON = 58;
  const QUESTION = 63;
  const DOT = 46;
  const isSep = (code) => code === SLASH || code === BACKSLASH;
  const isDeviceRoot = (code) => (code >= 65 && code <= 90) || (code >= 97 && code <= 122);
  const hasDrive = (path) => path.length >= 2 && isDeviceRoot(path.charCodeAt(0)) && path.charCodeAt(1) === COLON;

  // UNC root `\\server\share`: returns { end, device, complete } or null.
  function uncRoot(path) {
    const len = path.length;
    let j = 2;
    let last = j;
    while (j < len && !isSep(path.charCodeAt(j))) j++;
    if (j >= len || j === last) return null;
    const firstPart = path.slice(last, j);
    last = j;
    while (j < len && isSep(path.charCodeAt(j))) j++;
    if (j >= len || j === last) return null;
    last = j;
    while (j < len && !isSep(path.charCodeAt(j))) j++;
    if (j !== len && j === last) return null;
    return { end: j, device: `\\\\${firstPart}\\${path.slice(last, j)}`, complete: j === len };
  }

  // Root of a path: device ("C:" or UNC), where the root ends, and whether it is absolute.
  function root(path) {
    const len = path.length;
    const code = path.charCodeAt(0);
    if (len === 1) return { device: "", rootEnd: isSep(code) ? 1 : 0, isAbsolute: isSep(code) };
    if (isSep(code)) {
      if (isSep(path.charCodeAt(1))) {
        const unc = uncRoot(path);
        if (unc) return { device: unc.device, rootEnd: unc.end, isAbsolute: true, unc };
        return { device: "", rootEnd: 0, isAbsolute: true };
      }
      return { device: "", rootEnd: 1, isAbsolute: true };
    }
    if (hasDrive(path)) {
      const absolute = len > 2 && isSep(path.charCodeAt(2));
      return { device: path.slice(0, 2), rootEnd: absolute ? 3 : 2, isAbsolute: absolute };
    }
    return { device: "", rootEnd: 0, isAbsolute: false };
  }

  const win32 = {
    sep: "\\",
    delimiter: ";",
    resolve(...args) {
      let resolvedDevice = "";
      let resolvedTail = "";
      let resolvedAbsolute = false;
      for (let i = args.length - 1; i >= -1; i--) {
        let path;
        if (i >= 0) {
          path = args[i];
          validateString(path, `paths[${i}]`);
          if (path.length === 0) continue;
        } else if (resolvedDevice.length === 0) {
          path = (globalThis.process && globalThis.process.cwd ? globalThis.process.cwd() : "/");
        } else {
          path = (globalThis.process && process.env[`=${resolvedDevice}`]) || (globalThis.process && globalThis.process.cwd ? globalThis.process.cwd() : "/");
          if (path.slice(0, 2).toLowerCase() !== resolvedDevice.toLowerCase() && path.charCodeAt(2) === BACKSLASH) {
            path = `${resolvedDevice}\\`;
          }
        }
        const { device, rootEnd, isAbsolute } = root(path);
        if (device.length > 0) {
          if (resolvedDevice.length > 0) {
            if (device.toLowerCase() !== resolvedDevice.toLowerCase()) continue;
          } else {
            resolvedDevice = device;
          }
        }
        if (resolvedAbsolute) {
          if (resolvedDevice.length > 0) break;
        } else {
          resolvedTail = `${path.slice(rootEnd)}\\${resolvedTail}`;
          resolvedAbsolute = isAbsolute;
          if (isAbsolute && resolvedDevice.length > 0) break;
        }
      }
      resolvedTail = normalizeString(resolvedTail, !resolvedAbsolute, "\\", isSep);
      return resolvedAbsolute ? `${resolvedDevice}\\${resolvedTail}` : `${resolvedDevice}${resolvedTail}` || ".";
    },
    normalize(path) {
      validateString(path, "path");
      const len = path.length;
      if (len === 0) return ".";
      if (len === 1) return path.charCodeAt(0) === SLASH ? "\\" : path;
      const parsed = root(path);
      if (parsed.unc && parsed.unc.complete) return `${parsed.device}\\`;
      let tail = parsed.rootEnd < len ? normalizeString(path.slice(parsed.rootEnd), !parsed.isAbsolute, "\\", isSep) : "";
      if (tail.length === 0 && !parsed.isAbsolute) tail = ".";
      if (tail.length > 0 && isSep(path.charCodeAt(len - 1))) tail += "\\";
      if (!parsed.device) return parsed.isAbsolute ? `\\${tail}` : tail;
      return parsed.isAbsolute ? `${parsed.device}\\${tail}` : `${parsed.device}${tail}`;
    },
    isAbsolute(path) {
      validateString(path, "path");
      const len = path.length;
      if (len === 0) return false;
      const code = path.charCodeAt(0);
      return isSep(code) || (len > 2 && hasDrive(path) && isSep(path.charCodeAt(2)));
    },
    join(...args) {
      let joined;
      let firstPart;
      for (const arg of args) {
        validateString(arg, "path");
        if (arg.length > 0) {
          if (joined === undefined) joined = firstPart = arg;
          else joined += `\\${arg}`;
        }
      }
      if (joined === undefined) return ".";
      let needsReplace = true;
      let slashCount = 0;
      if (isSep(firstPart.charCodeAt(0))) {
        ++slashCount;
        const firstLen = firstPart.length;
        if (firstLen > 1 && isSep(firstPart.charCodeAt(1))) {
          ++slashCount;
          if (firstLen > 2) {
            if (isSep(firstPart.charCodeAt(2))) ++slashCount;
            else needsReplace = false;
          }
        }
      }
      if (needsReplace) {
        while (slashCount < joined.length && isSep(joined.charCodeAt(slashCount))) slashCount++;
        if (slashCount >= 2) joined = `\\${joined.slice(slashCount)}`;
      }
      return win32.normalize(joined);
    },
    relative(from, to) {
      validateString(from, "from");
      validateString(to, "to");
      if (from === to) return "";
      const fromOrig = win32.resolve(from);
      const toOrig = win32.resolve(to);
      if (fromOrig === toOrig) return "";
      from = fromOrig.toLowerCase();
      to = toOrig.toLowerCase();
      if (from === to) return "";
      let fromStart = 0;
      while (fromStart < from.length && from.charCodeAt(fromStart) === BACKSLASH) fromStart++;
      let fromEnd = from.length;
      while (fromEnd - 1 > fromStart && from.charCodeAt(fromEnd - 1) === BACKSLASH) fromEnd--;
      const fromLen = fromEnd - fromStart;
      let toStart = 0;
      while (toStart < to.length && to.charCodeAt(toStart) === BACKSLASH) toStart++;
      let toEnd = to.length;
      while (toEnd - 1 > toStart && to.charCodeAt(toEnd - 1) === BACKSLASH) toEnd--;
      const toLen = toEnd - toStart;
      const length = fromLen < toLen ? fromLen : toLen;
      let lastCommonSep = -1;
      let i = 0;
      for (; i < length; i++) {
        const fromCode = from.charCodeAt(fromStart + i);
        if (fromCode !== to.charCodeAt(toStart + i)) break;
        else if (fromCode === BACKSLASH) lastCommonSep = i;
      }
      if (i !== length) {
        if (lastCommonSep === -1) return toOrig;
      } else {
        if (toLen > length) {
          if (to.charCodeAt(toStart + i) === BACKSLASH) return toOrig.slice(toStart + i + 1);
          if (i === 2) return toOrig.slice(toStart + i);
        }
        if (fromLen > length) {
          if (from.charCodeAt(fromStart + i) === BACKSLASH) lastCommonSep = i;
          else if (i === 2) lastCommonSep = 3;
        }
        if (lastCommonSep === -1) lastCommonSep = 0;
      }
      let out = "";
      for (i = fromStart + lastCommonSep + 1; i <= fromEnd; ++i) {
        if (i === fromEnd || from.charCodeAt(i) === BACKSLASH) out += out.length === 0 ? ".." : "\\..";
      }
      toStart += lastCommonSep;
      if (out.length > 0) return `${out}${toOrig.slice(toStart, toEnd)}`;
      if (toOrig.charCodeAt(toStart) === BACKSLASH) ++toStart;
      return toOrig.slice(toStart, toEnd);
    },
    toNamespacedPath(path) {
      if (typeof path !== "string" || path.length === 0) return path;
      const resolvedPath = win32.resolve(path);
      if (resolvedPath.length <= 2) return path;
      if (resolvedPath.charCodeAt(0) === BACKSLASH) {
        if (resolvedPath.charCodeAt(1) === BACKSLASH) {
          const code = resolvedPath.charCodeAt(2);
          if (code !== QUESTION && code !== DOT) return `\\\\?\\UNC\\${resolvedPath.slice(2)}`;
        }
      } else if (hasDrive(resolvedPath) && resolvedPath.charCodeAt(2) === BACKSLASH) {
        return `\\\\?\\${resolvedPath}`;
      }
      return path;
    },
    dirname(path) {
      validateString(path, "path");
      const len = path.length;
      if (len === 0) return ".";
      if (len === 1) return isSep(path.charCodeAt(0)) ? path : ".";
      let rootEnd = -1;
      let offset = 0;
      const parsed = root(path);
      if (parsed.unc) {
        if (parsed.unc.complete) return path;
        rootEnd = offset = parsed.unc.end + 1;
      } else if (isSep(path.charCodeAt(0))) {
        rootEnd = offset = 1;
      } else if (parsed.device) {
        rootEnd = offset = parsed.rootEnd;
      }
      let end = -1;
      let matchedSlash = true;
      for (let i = len - 1; i >= offset; --i) {
        if (isSep(path.charCodeAt(i))) {
          if (!matchedSlash) {
            end = i;
            break;
          }
        } else {
          matchedSlash = false;
        }
      }
      if (end === -1) {
        if (rootEnd === -1) return ".";
        end = rootEnd;
      }
      return path.slice(0, end);
    },
    basename(path, suffix) {
      validateString(path, "path");
      if (suffix !== undefined) validateString(suffix, "ext");
      return basenameWith(path, suffix, hasDrive(path) ? 2 : 0, isSep);
    },
    extname(path) {
      validateString(path, "path");
      const { end, startDot } = scanSegment(path, hasDrive(path) ? 2 : 0, isSep);
      return startDot === -1 || end === -1 ? "" : path.slice(startDot, end);
    },
    format(pathObject) {
      return format("\\", pathObject);
    },
    parse(path) {
      validateString(path, "path");
      const ret = { root: "", dir: "", base: "", ext: "", name: "" };
      const len = path.length;
      if (len === 0) return ret;
      let rootEnd = 0;
      if (len === 1) {
        if (isSep(path.charCodeAt(0))) ret.root = ret.dir = path;
        else ret.base = ret.name = path;
        return ret;
      }
      const parsed = root(path);
      if (parsed.unc) {
        rootEnd = parsed.unc.complete ? parsed.unc.end : parsed.unc.end + 1;
      } else if (isSep(path.charCodeAt(0))) {
        rootEnd = 1;
      } else if (parsed.device) {
        if (len <= 2 || (len === 3 && parsed.isAbsolute)) {
          ret.root = ret.dir = path;
          return ret;
        }
        rootEnd = parsed.rootEnd;
      }
      if (rootEnd > 0) ret.root = path.slice(0, rootEnd);
      const { startPart, end, startDot } = scanSegment(path, rootEnd, isSep);
      if (end !== -1) {
        if (startDot === -1) {
          ret.base = ret.name = path.slice(startPart, end);
        } else {
          ret.name = path.slice(startPart, startDot);
          ret.base = path.slice(startPart, end);
          ret.ext = path.slice(startDot, end);
        }
      }
      ret.dir = startPart > 0 && startPart !== rootEnd ? path.slice(0, startPart - 1) : ret.root;
      return ret;
    },
    matchesGlob(path, pattern) {
      return minimatch(String(path), String(pattern), { platform: "win32", windowsPathsNoEscape: true });
    },
  };
  return win32;
}
const win32 = createWin32();
export const sep = win32.sep;
export const delimiter = win32.delimiter;
export const resolve = win32.resolve;
export const normalize = win32.normalize;
export const isAbsolute = win32.isAbsolute;
export const join = win32.join;
export const relative = win32.relative;
export const toNamespacedPath = win32.toNamespacedPath;
export const dirname = win32.dirname;
export const basename = win32.basename;
export const extname = win32.extname;
export const format = win32.format;
export const parse = win32.parse;
export const matchesGlob = win32.matchesGlob;
export default win32;
)PIJS";

const char* kNodeEvents = R"PIJS(import { EventEmitter } from "node:buffer_internal";
export { EventEmitter };
export default EventEmitter;
)PIJS";

const char* kNodeEventsCore = R"PIJS(export class EventEmitter {
  constructor() { this._listeners = {}; }
  on(name, fn) { (this._listeners[name] ||= []).push(fn); return this; }
  addListener(name, fn) { return this.on(name, fn); }
  once(name, fn) { const wrap = (...args) => { this.off(name, wrap); fn(...args); }; return this.on(name, wrap); }
  off(name, fn) { const list = this._listeners[name]; if (list) this._listeners[name] = list.filter((f) => f !== fn); return this; }
  removeListener(name, fn) { return this.off(name, fn); }
  removeAllListeners(name) { if (name === undefined) this._listeners = {}; else delete this._listeners[name]; return this; }
  emit(name, ...args) { const list = this._listeners[name]; if (!list || !list.length) return false; for (const fn of list.slice()) fn(...args); return true; }
  listenerCount(name) { return (this._listeners[name] || []).length; }
  listeners(name) { return (this._listeners[name] || []).slice(); }
  eventNames() { return Object.keys(this._listeners); }
}
export function once(emitter, name) {
  return new Promise((resolve) => emitter.once(name, (...args) => resolve(args)));
}
export default EventEmitter;
)PIJS";

// fix kNodeEvents to not import nonexistent module
const char* kNodeEventsFinal = R"PIJS(const EventEmitter = globalThis.EventEmitter;
export { EventEmitter };
export function once(emitter, name) { return EventEmitter.once(emitter, name); }
export function on(emitter, name) { return EventEmitter.on(emitter, name); }
export function setMaxListeners(n, ...targets) { for (const t of targets) if (t && typeof t.setMaxListeners === "function") t.setMaxListeners(n); return targets[0]; }
export function getMaxListeners(target) { return target && typeof target.getMaxListeners === "function" ? target.getMaxListeners() : EventEmitter.defaultMaxListeners; }
export function addAbortListener(signal, listener) { if (!signal) return { [Symbol.dispose]() {} }; signal.addEventListener("abort", listener, { once: true }); return { [Symbol.dispose]() { signal.removeEventListener("abort", listener); } }; }
export function listenerCount(emitter, name) { return emitter && typeof emitter.listenerCount === "function" ? emitter.listenerCount(name) : 0; }
export function getEventListeners(emitter, name) { return emitter && typeof emitter.listeners === "function" ? emitter.listeners(name) : []; }
export default EventEmitter;
)PIJS";

const char* kNodeBuffer = R"PIJS(export const Buffer = globalThis.Buffer;
export const SlowBuffer = Buffer;
export const constants = { MAX_LENGTH: 2147483647, MAX_STRING_LENGTH: 536870888, MAX_BYTES: 2147483647 };
export const kMaxLength = 2147483647;
export const kStringMaxLength = 536870888;
function asBytes(input) {
  if (typeof input === "string") return Buffer.from(input, "utf8");
  if (Buffer.isBuffer(input)) return input;
  if (input instanceof Uint8Array) return Buffer.from(input);
  if (input instanceof ArrayBuffer) return Buffer.from(new Uint8Array(input));
  return Buffer.from(String(input === undefined ? "" : input), "utf8");
}
export function isUtf8(input) {
  const b = asBytes(input);
  let i = 0;
  while (i < b.length) {
    const c = b[i];
    if (c <= 0x7f) { i++; continue; }
    let n = 0;
    if (c >= 0xc2 && c <= 0xdf) n = 1;
    else if (c >= 0xe0 && c <= 0xef) n = 2;
    else if (c >= 0xf0 && c <= 0xf4) n = 3;
    else return false;
    if (i + n >= b.length) return false;
    for (let k = 1; k <= n; k++) {
      if ((b[i + k] & 0xc0) !== 0x80) return false;
    }
    if (n === 2) {
      const cp = ((c & 0x0f) << 12) | ((b[i + 1] & 0x3f) << 6) | (b[i + 2] & 0x3f);
      if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    } else if (n === 3) {
      const cp = ((c & 0x07) << 18) | ((b[i + 1] & 0x3f) << 12) | ((b[i + 2] & 0x3f) << 6) | (b[i + 3] & 0x3f);
      if (cp < 0x10000 || cp > 0x10ffff) return false;
    }
    i += n + 1;
  }
  return true;
}
export function isAscii(input) {
  const b = asBytes(input);
  for (let i = 0; i < b.length; i++) if (b[i] > 0x7f) return false;
  return true;
}
export function transcode(source, fromEnc, toEnc) {
  const b = asBytes(source);
  const text = b.toString(String(fromEnc || "utf8").toLowerCase());
  return Buffer.from(text, String(toEnc || "utf8").toLowerCase());
}
export const Blob = globalThis.Blob;
export const File = globalThis.File || class File { constructor(parts, name, options) { this.name = name || ""; this.parts = parts || []; this.type = options && options.type || ""; } };
export const atob = globalThis.atob;
export const btoa = globalThis.btoa;
export function resolveObjectURL() { return undefined; }
export default { Buffer, SlowBuffer, constants, kMaxLength, kStringMaxLength, isUtf8, isAscii, transcode, Blob, File, atob, btoa, resolveObjectURL };
)PIJS";

const char* kNodeProcess = R"PIJS(export const process = globalThis.process;
export const cwd = (...args) => process.cwd(...args);
export const chdir = (...args) => process.chdir(...args);
export const nextTick = (...args) => process.nextTick(...args);
export const hrtime = (...args) => process.hrtime(...args);
export const uptime = (...args) => process.uptime(...args);
export const memoryUsage = (...args) => process.memoryUsage(...args);
export const cpuUsage = (...args) => process.cpuUsage(...args);
export const exit = (...args) => process.exit(...args);
export const emitWarning = (...args) => process.emitWarning(...args);
export const env = process.env;
export const argv = process.argv;
export const argv0 = process.argv0;
export const execArgv = process.execArgv;
export const platform = process.platform;
export const arch = process.arch;
export const version = process.version;
export const versions = process.versions;
export const pid = process.pid;
export const ppid = process.ppid;
export const stdout = process.stdout;
export const stderr = process.stderr;
export const stdin = process.stdin;
export const on = (...args) => process.on(...args);
export const once = (...args) => process.once(...args);
export const off = (...args) => process.off(...args);
export const emit = (...args) => process.emit(...args);
export default process;
)PIJS";

const char* kNodeOs = R"PIJS(function info() { return piHost.call("ext.sync", "node.os.info", {}) || {}; }
export function homedir() { return info().homedir || ""; }
export function tmpdir() { return info().tmpdir || "/tmp"; }
export function platform() { return info().platform || (globalThis.process ? globalThis.process.platform : "linux"); }
export function type() { return info().type || "Linux"; }
export function release() { return info().release || ""; }
export function arch() { return info().arch || (globalThis.process ? globalThis.process.arch : "x64"); }
export function cpus() { return info().cpus || []; }
export function totalmem() { return info().totalmem || 0; }
export function freemem() { return info().freemem || 0; }
export function hostname() { return info().hostname || ""; }
export function userInfo() { return info().userInfo || { username: "", homedir: homedir() }; }
export function uptime() {
  const value = info().uptime;
  if (typeof value === "number") return value;
  return globalThis.process && typeof globalThis.process.uptime === "function" ? globalThis.process.uptime() : 0;
}
export function loadavg() { return [0, 0, 0]; }
export function networkInterfaces() { return {}; }
export function machine() { return (globalThis.process && globalThis.process.arch) || "x64"; }
export function availableParallelism() { const list = cpus(); return Array.isArray(list) && list.length ? list.length : 1; }
export const EOL = "\n";
export const constants = { signals: {} };
export default { homedir, tmpdir, platform, type, release, arch, cpus, totalmem, freemem, hostname, userInfo, uptime, loadavg, networkInterfaces, machine, availableParallelism, EOL, constants };
)PIJS";

const char* kNodeFs = R"PIJS(import { Buffer } from "node:buffer";
import { EventEmitter } from "node:events";
import * as path from "node:path";
import { minimatch } from "node:internal/minimatch";
export const constants = { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, COPYFILE_EXCL: 1, COPYFILE_FICLONE: 2, O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_TRUNC: 512, O_APPEND: 1024, O_NONBLOCK: 2048, O_NOFOLLOW: 131072, S_IFMT: 61440, S_IFREG: 32768, S_IFDIR: 16384, S_IFLNK: 40960 };
function encodingOf(options) {
  if (typeof options === "string") return options;
  if (options && typeof options === "object" && options.encoding) return options.encoding;
  return null;
}
function statFrom(info) {
  if (!info) return null;
  const toDate = (ms) => new Date(Number(ms) || 0);
  const mtimeMs = Number(info.mtimeMs) || 0;
  const birthtimeMs = Number(info.birthtimeMs) || 0;
  const atimeMs = Number(info.atimeMs) || mtimeMs;
  const ctimeMs = Number(info.ctimeMs) || mtimeMs;
  return {
    dev: Number(info.dev) || 0, ino: Number(info.ino) || 0,
    mode: Number(info.mode) || 0, nlink: Number(info.nlink) || 1,
    uid: Number(info.uid) || 0, gid: Number(info.gid) || 0,
    rdev: Number(info.rdev) || 0, size: Number(info.size) || 0,
    blksize: Number(info.blksize) || 4096, blocks: Number(info.blocks) || 0,
    atimeMs, mtimeMs, ctimeMs, birthtimeMs,
    atime: toDate(atimeMs), mtime: toDate(mtimeMs), ctime: toDate(ctimeMs), birthtime: toDate(birthtimeMs),
    isFile: () => !!info.isFile,
    isDirectory: () => !!info.isDirectory,
    isSymbolicLink: () => !!info.isSymbolicLink,
    isFIFO: () => !!info.isFIFO,
    isSocket: () => !!info.isSocket,
    isCharacterDevice: () => !!info.isCharacterDevice,
    isBlockDevice: () => !!info.isBlockDevice,
  };
}
let nextFd = 100;
const fdTable = new Map();
export function openSync(path, flags, mode) {
  const fd = nextFd++;
  fdTable.set(fd, { path: String(path), flags: flags === undefined ? "r" : flags, position: 0 });
  return fd;
}
export function closeSync(fd) { fdTable.delete(Number(fd)); }
export function fsyncSync(fd) { return undefined; }
export function fdatasyncSync(fd) { return undefined; }
export function dupSync(fd) { const rec = fdTable.get(Number(fd)); const nfd = nextFd++; if (rec) fdTable.set(nfd, rec); return nfd; }
export function fstatSync(fd, options) {
  const rec = fdTable.get(Number(fd));
  if (!rec) { const err = new Error("EBADF: bad file descriptor"); err.code = "EBADF"; throw err; }
  return statSync(rec.path, options);
}
export function readSync(fd, buffer, offset, length, position) {
  const rec = fdTable.get(Number(fd));
  if (!rec) { const err = new Error("EBADF: bad file descriptor"); err.code = "EBADF"; throw err; }
  if (!(buffer && typeof buffer === "object" && typeof buffer.length === "number")) {
    const opts = buffer && typeof buffer === "object" ? buffer : {};
    return readSync(fd, opts.buffer, opts.offset, opts.length, opts.position);
  }
  const off = Number(offset) || 0;
  const pos = position !== undefined && position !== null ? Number(position) : rec.position;
  const len = length === undefined || length === null ? Math.max(0, buffer.length - off) : Number(length);
  const want = Math.max(0, Math.min(len, buffer.length - off));
  const encoded = piHost.call("ext.sync", "node.fs.readSync", { path: rec.path, position: pos, length: want }) || "";
  const bytes = Buffer.from(encoded, "base64");
  const count = Math.max(0, Math.min(want, bytes.length));
  for (let i = 0; i < count; i++) buffer[off + i] = bytes[i];
  if (position === undefined || position === null) rec.position = pos + count;
  return count;
}
export function writeSync(fd, data, offset, length, position) {
  const rec = fdTable.get(Number(fd));
  if (!rec) { const err = new Error("EBADF: bad file descriptor"); err.code = "EBADF"; throw err; }
  let chunk;
  if (typeof data === "string") chunk = Buffer.from(data, typeof offset === "string" ? offset : "utf8");
  else if (data instanceof Uint8Array) {
    const off = typeof offset === "number" ? offset : 0;
    const len = typeof length === "number" ? length : (data.length - off);
    chunk = Buffer.from(data.slice(off, off + len));
  } else chunk = Buffer.from(String(data === undefined ? "" : data));
  let existing = Buffer.alloc(0);
  try { const cur = readFileSync(rec.path); existing = Buffer.isBuffer(cur) ? cur : Buffer.from(cur); } catch (_) {}
  const pos = typeof position === "number" ? position : (String(rec.flags).includes("a") ? existing.length : rec.position);
  const end = pos + chunk.length;
  const merged = Buffer.alloc(Math.max(existing.length, end));
  existing.copy(merged, 0);
  chunk.copy(merged, pos);
  writeFileSync(rec.path, merged);
  rec.position = end;
  return chunk.length;
}
export function ftruncateSync(fd, len) {
  const rec = fdTable.get(Number(fd));
  if (!rec) { const err = new Error("EBADF: bad file descriptor"); err.code = "EBADF"; throw err; }
  truncateSync(rec.path, len === undefined ? 0 : len);
}
export function opendirSync(path) {
  const entries = readdirSync(path, { withFileTypes: true });
  let index = 0;
  const dir = {
    path: String(path),
    readSync() { return index < entries.length ? entries[index++] : null; },
    read(cb) { const entry = dir.readSync(); if (cb) { queueMicrotask(() => cb(null, entry)); return; } return Promise.resolve(entry); },
    closeSync() { index = entries.length; },
    close(cb) { dir.closeSync(); if (cb) { queueMicrotask(() => cb(null)); return; } return Promise.resolve(); },
    [Symbol.iterator]() { return { next: () => { const value = dir.readSync(); return value ? { value, done: false } : { value: undefined, done: true }; } }; },
  };
  return dir;
}
export function readFileSync(path, options) {
  const enc = encodingOf(options);
  const result = piHost.call("ext.sync", "node.fs.readFileSync", { path: String(path), encoding: enc });
  if (enc) return result;
  return Buffer.from(result || "", "base64");
}
export function writeFileSync(path, data, options) {
  let payload, binary = false;
  if (Buffer.isBuffer(data)) { payload = Buffer.from(data).toString("base64"); binary = true; }
  else if (data instanceof Uint8Array) { payload = Buffer.from(data).toString("base64"); binary = true; }
  else payload = String(data === undefined ? "" : data);
  piHost.call("ext.sync", "node.fs.writeFileSync", { path: String(path), data: payload, binary, encoding: encodingOf(options) });
}
export function appendFileSync(path, data, options) {
  let payload, binary = false;
  if (Buffer.isBuffer(data)) { payload = Buffer.from(data).toString("base64"); binary = true; }
  else if (data instanceof Uint8Array) { payload = Buffer.from(data).toString("base64"); binary = true; }
  else payload = String(data === undefined ? "" : data);
  piHost.call("ext.sync", "node.fs.appendFileSync", { path: String(path), data: payload, binary, encoding: encodingOf(options) });
}
export function existsSync(path) { return !!piHost.call("ext.sync", "node.fs.exists", { path: String(path) }); }
export function readdirSync(path, options) {
  const withTypes = !!(options && typeof options === "object" && options.withFileTypes);
  const items = piHost.call("ext.sync", "node.fs.readdirSync", { path: String(path) }) || [];
  if (!withTypes) return items.map((item) => item.name);
  return items.map((item) => ({ name: item.name, isFile: () => item.isFile, isDirectory: () => item.isDirectory, isSymbolicLink: () => !!item.isSymbolicLink }));
}
export function mkdirSync(path, options) {
  piHost.call("ext.sync", "node.fs.mkdirSync", { path: String(path), recursive: !!(options && options.recursive) });
}
export function rmSync(path, options) {
  piHost.call("ext.sync", "node.fs.rmSync", { path: String(path), recursive: !!(options && options.recursive), force: !!(options && options.force) });
}
export function unlinkSync(path) { piHost.call("ext.sync", "node.fs.unlinkSync", { path: String(path) }); }
export function rmdirSync(path, options) { piHost.call("ext.sync", "node.fs.rmSync", { path: String(path), recursive: !!(options && options.recursive), force: false }); }
export function statSync(path, options) { return statFrom(piHost.call("ext.sync", "node.fs.statSync", { path: String(path) })); }
export function lstatSync(path, options) { return statFrom(piHost.call("ext.sync", "node.fs.statSync", { path: String(path) })); }
export function realpathSync(path) { return piHost.call("ext.sync", "node.fs.realpathSync", { path: String(path) }); }
export function copyFileSync(src, dest) { piHost.call("ext.sync", "node.fs.copyFileSync", { src: String(src), dest: String(dest) }); }
export function renameSync(src, dest) { piHost.call("ext.sync", "node.fs.renameSync", { src: String(src), dest: String(dest) }); }
export function mkdtempSync(prefix) { return piHost.call("ext.sync", "node.fs.mkdtempSync", { prefix: String(prefix) }); }
export function chmodSync(path, mode) { piHost.call("ext.sync", "node.fs.chmodSync", { path: String(path), mode: Number(mode) }); }
export function truncateSync(path, len) { piHost.call("ext.sync", "node.fs.truncateSync", { path: String(path), len: Number(len) || 0 }); }
export function symlinkSync(target, path, type) { piHost.call("ext.sync", "node.fs.symlinkSync", { target: String(target), path: String(path), type: type ? String(type) : "" }); }
export function linkSync(existingPath, newPath) { piHost.call("ext.sync", "node.fs.linkSync", { existingPath: String(existingPath), newPath: String(newPath) }); }
export function readlinkSync(path, options) {
  const target = piHost.call("ext.sync", "node.fs.readlinkSync", { path: String(path) });
  const enc = encodingOf(options);
  return enc === "buffer" ? Buffer.from(target || "") : (target || "");
}
export function utimesSync(path, atime, mtime) {
  piHost.call("ext.sync", "node.fs.utimesSync", { path: String(path), atime: Number(atime) || 0, mtime: Number(mtime) || 0 });
}
export function accessSync(path, mode) { if (!existsSync(path)) { const err = new Error("ENOENT: no such file or directory, access '" + path + "'"); err.code = "ENOENT"; throw err; } }
function fdRecord(fd) {
  const rec = fdTable.get(Number(fd));
  if (!rec) { const err = new Error("EBADF: bad file descriptor"); err.code = "EBADF"; throw err; }
  return rec;
}
export function fchmodSync(fd, mode) { chmodSync(fdRecord(fd).path, mode); }
export function fchownSync(fd, uid, gid) { return undefined; }
export function fchown(fd, uid, gid, cb) { if (cb) queueMicrotask(() => cb(null)); }
export function chownSync(path, uid, gid) { return undefined; }
export function lchownSync(path, uid, gid) { return undefined; }
export function lchmodSync(path, mode) { try { chmodSync(path, mode); } catch (_) {} }
export function lutimesSync(path, atime, mtime) { try { utimesSync(path, atime, mtime); } catch (_) {} }
export function futimesSync(fd, atime, mtime) { try { utimesSync(fdRecord(fd).path, atime, mtime); } catch (_) {} }
export function readFile(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, readFileSync(path, options)); } catch (err) { callback(err); } });
}
export function writeFile(path, data, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { writeFileSync(path, data, options); callback(null); } catch (err) { callback(err); } });
}
export function appendFile(path, data, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { appendFileSync(path, data, options); callback(null); } catch (err) { callback(err); } });
}
export function realpath(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, realpathSync(path)); } catch (err) { callback(err); } });
}
export function readdir(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, readdirSync(path, options)); } catch (err) { callback(err); } });
}
export function mkdir(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { mkdirSync(path, options); callback(null); } catch (err) { callback(err); } });
}
export function rm(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { rmSync(path, options); callback(null); } catch (err) { callback(err); } });
}
export function unlink(path, callback) { queueMicrotask(() => { try { unlinkSync(path); callback(null); } catch (err) { callback(err); } }); }
export function rmdir(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { rmdirSync(path, options); callback(null); } catch (err) { callback(err); } });
}
export function stat(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, statSync(path, options)); } catch (err) { callback(err); } });
}
export function lstat(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, lstatSync(path, options)); } catch (err) { callback(err); } });
}
export function rename(src, dest, callback) { queueMicrotask(() => { try { renameSync(src, dest); callback(null); } catch (err) { callback(err); } }); }
export function copyFile(src, dest, mode, callback) {
  if (typeof mode === "function") callback = mode;
  queueMicrotask(() => { try { copyFileSync(src, dest); callback(null); } catch (err) { callback(err); } });
}
export function chmod(path, mode, callback) { queueMicrotask(() => { try { chmodSync(path, mode); callback(null); } catch (err) { callback(err); } }); }
export function truncate(path, len, callback) {
  if (typeof len === "function") { callback = len; len = 0; }
  queueMicrotask(() => { try { truncateSync(path, len); callback(null); } catch (err) { callback(err); } });
}
export function mkdtemp(prefix, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, mkdtempSync(prefix)); } catch (err) { callback(err); } });
}
export function open(path, flags, mode, callback) {
  if (typeof mode === "function") { callback = mode; mode = undefined; }
  if (typeof flags === "function") { callback = flags; flags = "r"; }
  queueMicrotask(() => { try { callback(null, openSync(path, flags, mode)); } catch (err) { callback(err); } });
}
export function close(fd, callback) { queueMicrotask(() => { try { closeSync(fd); callback(null); } catch (err) { callback(err); } }); }
export function exists(path, callback) { queueMicrotask(() => callback(existsSync(path))); }
export function access(path, mode, callback) {
  if (typeof mode === "function") callback = mode;
  queueMicrotask(() => { try { accessSync(path, mode); callback(null); } catch (err) { callback(err); } });
}
export function chown(path, uid, gid, callback) { queueMicrotask(() => { try { chownSync(path, uid, gid); callback(null); } catch (err) { callback(err); } }); }
export function lchown(path, uid, gid, callback) { queueMicrotask(() => { try { lchownSync(path, uid, gid); callback(null); } catch (err) { callback(err); } }); }
export function utimes(path, atime, mtime, callback) { queueMicrotask(() => { try { utimesSync(path, atime, mtime); callback(null); } catch (err) { callback(err); } }); }
export function symlink(target, path, type, callback) {
  if (typeof type === "function") callback = type;
  queueMicrotask(() => { try { symlinkSync(target, path, type); callback(null); } catch (err) { callback(err); } });
}
export function link(existingPath, newPath, callback) { queueMicrotask(() => { try { linkSync(existingPath, newPath); callback(null); } catch (err) { callback(err); } }); }
export function readlink(path, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => { try { callback(null, readlinkSync(path, options)); } catch (err) { callback(err); } });
}
function makeFileHandle(path, flags, mode) {
  const flagStr = String(flags === undefined ? "r" : flags);
  const exclusive = flagStr.includes("x");
  if (exclusive && existsSync(path)) {
    const err = new Error("EEXIST: file already exists, open '" + String(path) + "'");
    err.code = "EEXIST"; err.errno = -17; err.syscall = "open"; err.path = String(path);
    throw err;
  }
  if (flagStr.startsWith("w") || flagStr.startsWith("wx")) writeFileSync(path, "", { mode: mode === undefined ? 384 : mode });
  else if (flagStr.startsWith("a") && !existsSync(path)) writeFileSync(path, "", { mode: mode === undefined ? 384 : mode });
  let closed = false;
  return {
    path: String(path), flags: flagStr, mode,
    async writeFile(data, options) {
      if (closed) { const e = new Error("EBADF: file handle is closed"); e.code = "EBADF"; throw e; }
      if (flagStr.startsWith("a")) appendFileSync(path, data, options); else writeFileSync(path, data, options);
    },
    async appendFile(data, options) { appendFileSync(path, data, options); },
    async readFile(options) { return readFileSync(path, options); },
    async truncate(len) { truncateSync(path, len); },
    async stat() { return statSync(path); },
    async sync() { return undefined; },
    async close() { closed = true; },
  };
}
export const promises = {
  open: async (path, flags, mode) => makeFileHandle(path, flags, mode),
  readFile: async (path, options) => readFileSync(path, options),
  writeFile: async (path, data, options) => writeFileSync(path, data, options),
  appendFile: async (path, data, options) => appendFileSync(path, data, options),
  readdir: async (path, options) => readdirSync(path, options),
  mkdir: async (path, options) => mkdirSync(path, options),
  rm: async (path, options) => rmSync(path, options),
  unlink: async (path) => unlinkSync(path),
  stat: async (path) => statSync(path),
  lstat: async (path) => statSync(path),
  realpath: async (path) => realpathSync(path),
  access: async (path) => accessSync(path),
  copyFile: async (src, dest) => copyFileSync(src, dest),
  rename: async (src, dest) => renameSync(src, dest),
  mkdtemp: async (prefix) => mkdtempSync(prefix),
  truncate: async (path, len) => truncateSync(path, len),
  chmod: async (path, mode) => chmodSync(path, mode),
  symlink: async (target, path, type) => symlinkSync(target, path, type),
  link: async (existingPath, newPath) => linkSync(existingPath, newPath),
  readlink: async (path) => readlinkSync(path),
  utimes: async (path, atime, mtime) => utimesSync(path, atime, mtime),
  opendir: async (path) => opendirSync(path),
};
function globPlatform() {
  return globalThis.process && globalThis.process.platform ? globalThis.process.platform : "posix";
}
function globOptions(options) {
  if (typeof options === "string") return { cwd: options };
  return options && typeof options === "object" ? options : {};
}
function globWalk(root, rel, matcher, results, withFileTypes) {
  let entries;
  try { entries = readdirSync(rel ? path.join(root, rel) : root, { withFileTypes: true }); } catch (_) { return; }
  for (const entry of entries) {
    const childRel = rel ? rel + "/" + entry.name : entry.name;
    if (matcher(childRel)) {
      if (withFileTypes) {
        results.push({
          name: childRel, parentPath: root,
          isFile: () => entry.isFile(), isDirectory: () => entry.isDirectory(),
          isSymbolicLink: () => !!(entry.isSymbolicLink && entry.isSymbolicLink()),
        });
      } else results.push(childRel);
    }
    if (entry.isDirectory()) globWalk(root, childRel, matcher, results, withFileTypes);
  }
}
export function globSync(pattern, options) {
  const opts = globOptions(options);
  const root = path.resolve(opts.cwd ? String(opts.cwd) : (globalThis.process && process.cwd ? process.cwd() : "."));
  const results = [];
  const platform = globPlatform();
  const matcher = (candidate) => minimatch(candidate, String(pattern), { dot: !!opts.dot, platform, windowsPathsNoEscape: platform === "win32" });
  globWalk(root, "", matcher, results, !!opts.withFileTypes);
  results.sort((a, b) => {
    const an = typeof a === "string" ? a : a.name;
    const bn = typeof b === "string" ? b : b.name;
    return an < bn ? -1 : an > bn ? 1 : 0;
  });
  return results;
}
export function glob(pattern, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => {
    try { callback(null, globSync(pattern, options)); } catch (err) { callback(err); }
  });
}
export function cpSync(src, dest, options) {
  const opts = options && typeof options === "object" ? options : {};
  if (typeof opts.filter === "function" && !opts.filter(String(src), String(dest))) return;
  const st = lstatSync(src);
  if (st && st.isSymbolicLink()) {
    if (opts.dereference) {
      copyFileSync(src, dest);
    } else {
      const target = readlinkSync(src);
      try { symlinkSync(target, dest); }
      catch (err) {
        if (!opts.force) throw err;
        try { unlinkSync(dest); } catch (_) {}
        symlinkSync(target, dest);
      }
    }
    return;
  }
  if (st && st.isDirectory()) {
    mkdirSync(dest, { recursive: true });
    for (const name of readdirSync(src)) cpSync(path.join(src, name), path.join(dest, name), opts);
    return;
  }
  const already = existsSync(dest);
  if (already && !opts.force) {
    if (opts.errorOnExist) {
      const err = new Error("EEXIST: file already exists, cp '" + src + "' -> '" + dest + "'");
      err.code = "EEXIST";
      throw err;
    }
    return;
  }
  mkdirSync(path.dirname(dest), { recursive: true });
  copyFileSync(src, dest);
}
export function cp(src, dest, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => {
    try { cpSync(src, dest, options); callback(null); } catch (err) { callback(err); }
  });
}
const fileWatchers = new Map();
export function watchFile(filename, options, listener) {
  if (typeof options === "function") { listener = options; options = {}; }
  const file = String(filename);
  const interval = Math.max(1, Number(options && options.interval) || 5007);
  let entry = fileWatchers.get(file);
  if (!entry) {
    let last = null;
    try { last = statSync(file); } catch (_) {}
    entry = { listeners: new Set(), last, timer: null };
    const tick = () => {
      let curr = null;
      try { curr = statSync(file); } catch (_) {}
      const prev = entry.last;
      const changed = (!prev && curr) || (prev && (!curr || curr.mtimeMs !== prev.mtimeMs || curr.size !== prev.size));
      if (changed) {
        entry.last = curr;
        for (const fn of [...entry.listeners]) { try { fn(curr, prev); } catch (_) {} }
      }
    };
    entry.timer = setInterval(tick, interval);
    fileWatchers.set(file, entry);
  }
  entry.listeners.add(listener);
}
export function unwatchFile(filename, listener) {
  const file = String(filename);
  const entry = fileWatchers.get(file);
  if (!entry) return;
  if (listener) entry.listeners.delete(listener); else entry.listeners.clear();
  if (entry.listeners.size === 0) { clearInterval(entry.timer); fileWatchers.delete(file); }
}
export function watch(filename, options, listener) {
  if (typeof options === "function") { listener = options; options = {}; }
  const opts = options && typeof options === "object" ? options : {};
  const emitter = new EventEmitter();
  const target = String(filename);
  const isDir = (() => { try { return statSync(target).isDirectory(); } catch (_) { return false; } })();
  let last = null;
  try { last = statSync(target); } catch (_) {}
  let snapshot = "";
  if (isDir) {
    try { snapshot = readdirSync(target).join("\n"); } catch (_) {}
  }
  const timer = setInterval(() => {
    try {
      const cur = statSync(target);
      if (isDir) {
        const next = readdirSync(target).join("\n");
        if (next !== snapshot) { snapshot = next; emitter.emit("change", "change", path.basename(target)); }
      } else if (!last || cur.mtimeMs !== last.mtimeMs || cur.size !== last.size) {
        last = cur;
        emitter.emit("change", "change", path.basename(target));
      }
    } catch (err) { emitter.emit("error", err); }
  }, Math.max(1, Number(opts.interval) || 250));
  if (listener) emitter.on("change", listener);
  emitter.close = () => clearInterval(timer);
  emitter.unref = () => emitter;
  emitter.ref = () => emitter;
  return emitter;
}
export async function openAsBlob(pathname, options) {
  const data = readFileSync(pathname);
  return new Blob([data], options && options.type ? { type: String(options.type) } : undefined);
}
realpathSync.native = realpathSync;
if (typeof realpath === "function") realpath.native = realpath;
export function createReadStream(path, options) {
  const opts = typeof options === "string" ? { encoding: options } : (options || {});
  let text = "";
  try {
    const data = readFileSync(path, opts.encoding ? { encoding: opts.encoding } : undefined);
    text = typeof data === "string" ? data : Buffer.from(data).toString("utf8");
  } catch (error) {
    return { on(event, fn) { if (event === "error") queueMicrotask(() => fn(error)); return this; }, destroy() {}, close() {}, setEncoding() { return this; }, [Symbol.asyncIterator]() { return { next: async () => { throw error; } }; } };
  }
  return {
    on(event, fn) {
      if (event === "data") { if (text) queueMicrotask(() => fn(text)); }
      else if (event === "end") queueMicrotask(() => fn());
      return this;
    },
    once(event, fn) { return this.on(event, fn); },
    setEncoding() { return this; },
    destroy() {}, close() {}, pause() { return this; }, resume() { return this; },
    pipe(dest) { if (dest && typeof dest.end === "function") dest.end(text); return dest; },
    [Symbol.asyncIterator]() { let done = false; return { next: async () => { if (done) return { done: true, value: undefined }; done = true; return { done: false, value: text }; } }; },
  };
}
export function createWriteStream(path, options) {
  const opts = typeof options === "string" ? { encoding: options } : (options || {});
  const flags = opts.flags ? String(opts.flags) : "w";
  if (!flags.includes("a")) {
    try { writeFileSync(path, ""); } catch (_) {}
  }
  const listeners = {};
  const emit = (name, ...args) => { for (const fn of (listeners[name] || []).slice()) { try { fn(...args); } catch (_) {} } };
  const stream = {
    path: String(path),
    writable: true,
    destroyed: false,
    write(data, encoding, callback) {
      if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
      try {
        const chunk = Buffer.isBuffer(data) || data instanceof Uint8Array ? Buffer.from(data) : String(data);
        if (typeof chunk === "string") appendFileSync(path, chunk, { encoding: typeof encoding === "string" ? encoding : (opts.encoding || "utf8") });
        else appendFileSync(path, chunk);
        if (callback) queueMicrotask(() => callback(null));
        return true;
      } catch (err) {
        emit("error", err);
        if (callback) queueMicrotask(() => callback(err));
        return false;
      }
    },
    end(data, encoding, callback) {
      if (typeof data === "function") { callback = data; data = undefined; }
      if (data !== undefined && data !== null) stream.write(data, typeof encoding === "string" ? encoding : undefined);
      stream.writable = false;
      queueMicrotask(() => { emit("finish"); emit("close"); if (typeof callback === "function") callback(); else if (typeof encoding === "function") encoding(); });
      return stream;
    },
    on(event, fn) { (listeners[event] ||= []).push(fn); return stream; },
    once(event, fn) { const wrapped = (...args) => { stream.off(event, wrapped); fn(...args); }; return stream.on(event, wrapped); },
    off(event, fn) { if (listeners[event]) listeners[event] = listeners[event].filter((f) => f !== fn); return stream; },
    removeListener(event, fn) { return stream.off(event, fn); },
    destroy(err) { if (err) emit("error", err); stream.destroyed = true; emit("close"); return stream; },
    close(cb) { queueMicrotask(() => { if (cb) cb(); emit("close"); }); return stream; },
    pause() { return stream; },
    resume() { return stream; },
  };
  return stream;
}
export default { constants, readFileSync, writeFileSync, appendFileSync, existsSync, readdirSync, opendirSync, openSync, closeSync, fsyncSync, fdatasyncSync, dupSync, fstatSync, readSync, writeSync, ftruncateSync, mkdirSync, rmSync, unlinkSync, rmdirSync, statSync, lstatSync, realpathSync, copyFileSync, renameSync, mkdtempSync, chmodSync, fchmodSync, chownSync, lchownSync, fchownSync, lchmodSync, futimesSync, lutimesSync, truncateSync, symlinkSync, readlinkSync, utimesSync, accessSync, createReadStream, createWriteStream, readFile, writeFile, appendFile, realpath, readdir, mkdir, rm, unlink, rmdir, stat, lstat, rename, copyFile, chmod, truncate, mkdtemp, open, close, exists, access, chown, lchown, utimes, symlink, readlink, linkSync, link, globSync, glob, cpSync, cp, watch, watchFile, unwatchFile, openAsBlob, promises };
)PIJS";

const char* kNodeFsPromises = R"PIJS(import * as fs from "node:fs";
export const readFile = async (path, options) => fs.readFileSync(path, options);
export const writeFile = async (path, data, options) => fs.writeFileSync(path, data, options);
export const appendFile = async (path, data, options) => fs.appendFileSync(path, data, options);
export const readdir = async (path, options) => fs.readdirSync(path, options);
export const opendir = async (path) => fs.opendirSync(path);
export const mkdir = async (path, options) => fs.mkdirSync(path, options);
export const rm = async (path, options) => fs.rmSync(path, options);
export const unlink = async (path) => fs.unlinkSync(path);
export const rmdir = async (path, options) => fs.rmdirSync(path, options);
export const stat = async (path) => fs.statSync(path);
export const lstat = async (path) => fs.lstatSync(path);
export const realpath = async (path) => fs.realpathSync(path);
export const access = async (path) => fs.accessSync(path);
export const copyFile = async (src, dest) => fs.copyFileSync(src, dest);
export const rename = async (src, dest) => fs.renameSync(src, dest);
export const mkdtemp = async (prefix) => fs.mkdtempSync(prefix);
export const truncate = async (path, len) => fs.truncateSync(path, len);
export const chmod = async (path, mode) => fs.chmodSync(path, mode);
export const symlink = async (target, path, type) => fs.symlinkSync(target, path, type);
export const link = async (existingPath, newPath) => fs.linkSync(existingPath, newPath);
export const readlink = async (path) => fs.readlinkSync(path);
export const utimes = async (path, atime, mtime) => fs.utimesSync(path, atime, mtime);
export const open = async (path, flags, mode) => fs.promises.open(path, flags, mode);
export const close = async (fd) => fs.closeSync(fd);
export const fchmod = async (fd, mode) => fs.fchmodSync(fd, mode);
export const chown = async (path, uid, gid) => fs.chownSync(path, uid, gid);
export const lchown = async (path, uid, gid) => fs.lchownSync(path, uid, gid);
export const fchown = async (fd, uid, gid) => fs.fchownSync(fd, uid, gid);
export const lutimes = async (path, atime, mtime) => fs.lutimesSync(path, atime, mtime);
export const futimes = async (fd, atime, mtime) => fs.futimesSync(fd, atime, mtime);
export const cp = async (src, dest, options) => fs.cpSync(src, dest, options);
export async function* glob(pattern, options) { for (const item of fs.globSync(pattern, options)) yield item; }
export const constants = fs.constants;
export default { readFile, writeFile, appendFile, readdir, opendir, mkdir, rm, unlink, rmdir, stat, lstat, realpath, access, copyFile, rename, mkdtemp, truncate, chmod, fchmod, chown, lchown, fchown, symlink, readlink, link, utimes, lutimes, futimes, open, close, cp, glob, constants };
)PIJS";

const char* kNodeUtil = R"PIJS(import { EventEmitter } from "node:events";
export function promisify(original) {
  if (typeof original !== "function") throw new TypeError("The original argument must be of type function");
  if (original[Symbol.for("nodejs.util.promisify.custom")]) return original[Symbol.for("nodejs.util.promisify.custom")];
  return function (...args) {
    return new Promise((resolve, reject) => {
      args.push((err, ...values) => {
        if (err) reject(err);
        else resolve(values.length <= 1 ? values[0] : values);
      });
      try { original.apply(this, args); } catch (err) { reject(err); }
    });
  };
}
promisify.custom = Symbol.for("nodejs.util.promisify.custom");
export function callbackify(original) {
  return function (...args) {
    const callback = typeof args[args.length - 1] === "function" ? args.pop() : null;
    const result = original.apply(this, args);
    if (!callback) return;
    Promise.resolve(result).then((value) => queueMicrotask(() => callback(null, value)), (err) => queueMicrotask(() => callback(err)));
  };
}
export function inspect(value, options) {
  try {
    const opts = typeof options === "object" && options ? options : {};
    let text = JSON.stringify(value, (k, v) => typeof v === "bigint" ? v.toString() + "n" : (typeof v === "function" ? "[Function]" : v), 0);
    if (text === undefined) text = String(value);
    return text;
  } catch (_) { return String(value); }
}
export function format(fmt, ...args) {
  if (typeof fmt !== "string") return [fmt, ...args].map((v) => inspect(v)).join(" ");
  let i = 0;
  let out = fmt.replace(/%[sdifjoO%]/g, (m) => {
    if (m === "%%") return "%";
    if (i >= args.length) return m;
    const v = args[i++];
    if (m === "%s") return String(v);
    if (m === "%d") return String(Number(v));
    if (m === "%i") return String(parseInt(v, 10));
    if (m === "%f") return String(parseFloat(v));
    if (m === "%j") { try { return JSON.stringify(v); } catch (_) { return "[Circular]"; } }
    return inspect(v);
  });
  for (; i < args.length; i++) out += " " + (typeof args[i] === "string" ? args[i] : inspect(args[i]));
  return out;
}
export function deprecate(fn, msg) {
  let warned = false;
  return function (...args) {
    if (!warned) { warned = true; try { process.emitWarning(String(msg), "DeprecationWarning"); } catch (_) {} }
    return fn.apply(this, args);
  };
}
export function inherits(ctor, superCtor) {
  ctor.super_ = superCtor;
  Object.setPrototypeOf(ctor.prototype, superCtor.prototype);
}
export function isDeepStrictEqual(a, b) { return JSON.stringify(a) === JSON.stringify(b); }
export function stripVTControlCharacters(str) { return String(str).replace(/\x1b\[[0-9;?]*[ -/]*[@-~]/g, ""); }
function codeError(Type, code, message) { const err = new Type(message); err.code = code; return err; }
function invalidArgType(name, expected, actual) {
  return codeError(TypeError, "ERR_INVALID_ARG_TYPE", `The "${name}" argument must be of type ${expected}. Received ${actual === null ? "null" : typeof actual}`);
}
function invalidArgValue(name, value, reason) {
  return codeError(TypeError, "ERR_INVALID_ARG_VALUE", `The argument '${name}' ${reason}. Received ${JSON.stringify(value)}`);
}
const validate = {
  array(value, name) { if (!Array.isArray(value)) throw invalidArgType(name, "Array", value); },
  boolean(value, name) { if (typeof value !== "boolean") throw invalidArgType(name, "boolean", value); },
  string(value, name) { if (typeof value !== "string") throw invalidArgType(name, "string", value); },
  object(value, name) { if (value === null || typeof value !== "object") throw invalidArgType(name, "object", value); },
};
export function debuglog(section, callback) {
  const env = (globalThis.process && globalThis.process.env) || {};
  const debug = str => str.toLowerCase();
  const enabled = String(env.NODE_DEBUG || "").split(",").some((part) => {
    const p = part.trim().toLowerCase();
    return p === "*" || p === String(section).toLowerCase();
  });
  const fn = enabled ? (...args) => {
    const msg = args.map((v) => typeof v === "string" ? v : String(v)).join(" ");
    if (typeof callback === "function") callback(msg);
    else { try { console.error(String(section).toUpperCase() + " " + msg); } catch (_) {} }
  } : function () {};
  fn.enabled = enabled;
  return fn;
}

const own = (object, key) => (Object.prototype.hasOwnProperty.call(object, key) ? object[key] : undefined);
const optionGet = (options, name, key) => (Object.prototype.hasOwnProperty.call(options, name) ? own(options[name], key) : undefined);

function unknownOption(option, allowPositionals) {
  const hint = allowPositionals ? `. To specify a positional argument starting with a '-', place it at the end of the command after '--', as in '-- ${JSON.stringify(option)}` : "";
  return codeError(TypeError, "ERR_PARSE_ARGS_UNKNOWN_OPTION", `Unknown option '${option}'${hint}`);
}
const invalidValue = (message) => codeError(TypeError, "ERR_PARSE_ARGS_INVALID_OPTION_VALUE", message);

function mainArgs() {
  const execArgv = (globalThis.process && globalThis.process.execArgv) || [];
  const argv = (globalThis.process && globalThis.process.argv) || [];
  if (execArgv.includes("-e") || execArgv.includes("--eval") || execArgv.includes("-p") || execArgv.includes("--print")) return argv.slice(1);
  return argv.slice(2);
}

function longForShort(short, options) {
  for (const name of Object.keys(options)) if (own(options[name], "short") === short) return name;
  return short;
}

const isLoneShort = (arg) => arg.length === 2 && arg[0] === "-" && arg[1] !== "-";
const isLoneLong = (arg) => arg.length > 2 && arg.startsWith("--") && !arg.includes("=", 3);
const isLongAndValue = (arg) => arg.length > 2 && arg.startsWith("--") && arg.includes("=", 3);
const isOptionLikeValue = (value) => value != null && value.length > 1 && value[0] === "-";
const isShortStart = (arg) => arg.length > 2 && arg[0] === "-" && arg[1] !== "-";
const isShortGroup = (arg, options) => isShortStart(arg) && optionGet(options, longForShort(arg[1], options), "type") !== "string";
const isShortAndValue = (arg, options) => isShortStart(arg) && optionGet(options, longForShort(arg[1], options), "type") === "string";

function argsToTokens(args, options) {
  const tokens = [];
  let index = -1;
  let groupCount = 0;
  const remaining = args.slice();
  while (remaining.length > 0) {
    const arg = remaining.shift();
    const next = remaining[0];
    if (groupCount > 0) groupCount--;
    else index++;
    if (arg === "--") {
      tokens.push({ kind: "option-terminator", index });
      for (const value of remaining) tokens.push({ kind: "positional", index: ++index, value });
      break;
    }
    if (isLoneShort(arg)) {
      const name = longForShort(arg[1], options);
      let value;
      let inlineValue;
      if (optionGet(options, name, "type") === "string" && next != null) {
        value = remaining.shift();
        inlineValue = false;
      }
      tokens.push({ kind: "option", name, rawName: arg, index, value, inlineValue });
      if (value !== undefined) ++index;
      continue;
    }
    if (isShortGroup(arg, options)) {
      const expanded = [];
      for (let i = 1; i < arg.length; i++) {
        const name = longForShort(arg[i], options);
        if (optionGet(options, name, "type") !== "string" || i === arg.length - 1) expanded.push(`-${arg[i]}`);
        else {
          expanded.push(`-${arg.slice(i)}`);
          break;
        }
      }
      remaining.unshift(...expanded);
      groupCount = expanded.length;
      continue;
    }
    if (isShortAndValue(arg, options)) {
      const name = longForShort(arg[1], options);
      tokens.push({ kind: "option", name, rawName: `-${arg[1]}`, index, value: arg.slice(2), inlineValue: true });
      continue;
    }
    if (isLoneLong(arg)) {
      const name = arg.slice(2);
      let value;
      let inlineValue;
      if (optionGet(options, name, "type") === "string" && next != null) {
        value = remaining.shift();
        inlineValue = false;
      }
      tokens.push({ kind: "option", name, rawName: arg, index, value, inlineValue });
      if (value !== undefined) ++index;
      continue;
    }
    if (isLongAndValue(arg)) {
      const equals = arg.indexOf("=");
      const name = arg.slice(2, equals);
      tokens.push({ kind: "option", name, rawName: `--${name}`, index, value: arg.slice(equals + 1), inlineValue: true });
      continue;
    }
    tokens.push({ kind: "positional", index, value: arg });
  }
  return tokens;
}

function checkUsage(config, token) {
  let name = token.name;
  if (!Object.prototype.hasOwnProperty.call(config.options, name)) {
    const negated = config.allowNegative && name.startsWith("no-") && optionGet(config.options, name.slice(3), "type") === "boolean";
    if (!negated) throw unknownOption(token.rawName, config.allowPositionals);
    name = name.slice(3);
  }
  const short = optionGet(config.options, name, "short");
  const shortAndLong = `${short ? `-${short}, ` : ""}--${name}`;
  const type = optionGet(config.options, name, "type");
  if (type === "string" && typeof token.value !== "string") throw invalidValue(`Option '${shortAndLong} <value>' argument missing`);
  if (type === "boolean" && token.value != null) throw invalidValue(`Option '${shortAndLong}' does not take an argument`);
}

function checkOptionLikeValue(token) {
  if (token.inlineValue || !isOptionLikeValue(token.value)) return;
  const example = token.rawName.startsWith("--") ? `'${token.rawName}=-XYZ'` : `'--${token.name}=-XYZ' or '${token.rawName}-XYZ'`;
  throw invalidValue(`Option '${token.rawName}' argument is ambiguous.\nDid you forget to specify the option argument for '${token.rawName}'?\nTo specify an option argument starting with a dash use ${example}.`);
}

function store(name, value, options, values, allowNegative) {
  if (name === "__proto__") return;
  if (allowNegative && name.startsWith("no-") && value === undefined) {
    name = name.slice(3);
    value = false;
  }
  const newValue = value ?? true;
  if (optionGet(options, name, "multiple")) {
    if (values[name] === undefined) values[name] = [newValue];
    else values[name].push(newValue);
  } else values[name] = newValue;
}

function validateDefault(value, name, type, multiple) {
  const check = type === "string" ? validate.string : validate.boolean;
  if (!multiple) return check(value, name);
  validate.array(value, name);
  value.forEach((item, index) => check(item, `${name}[${index}]`));
}

export function parseArgs(config = {}) {
  const args = own(config, "args") ?? mainArgs();
  const strict = own(config, "strict") ?? true;
  const allowPositionals = own(config, "allowPositionals") ?? !strict;
  const returnTokens = own(config, "tokens") ?? false;
  const allowNegative = own(config, "allowNegative") ?? false;
  const options = own(config, "options") ?? { __proto__: null };
  validate.array(args, "args");
  validate.boolean(strict, "strict");
  validate.boolean(allowPositionals, "allowPositionals");
  validate.boolean(returnTokens, "tokens");
  validate.boolean(allowNegative, "allowNegative");
  validate.object(options, "options");
  for (const [name, option] of Object.entries(options)) {
    validate.object(option, `options.${name}`);
    const type = own(option, "type");
    if (type !== "string" && type !== "boolean") {
      throw invalidArgType(`options.${name}.type`, "('string|boolean')", type);
    }
    if (Object.prototype.hasOwnProperty.call(option, "short")) {
      validate.string(option.short, `options.${name}.short`);
      if (option.short.length !== 1) throw invalidArgValue(`options.${name}.short`, option.short, "must be a single character");
    }
    const multiple = own(option, "multiple");
    if (Object.prototype.hasOwnProperty.call(option, "multiple")) validate.boolean(multiple, `options.${name}.multiple`);
    const fallback = own(option, "default");
    if (fallback !== undefined) validateDefault(fallback, `options.${name}.default`, type, multiple);
  }
  const tokens = argsToTokens(args, options);
  const result = { values: { __proto__: null }, positionals: [] };
  if (returnTokens) result.tokens = tokens;
  const parseConfig = { options, allowPositionals, allowNegative };
  for (const token of tokens) {
    if (token.kind === "option") {
      if (strict) {
        checkUsage(parseConfig, token);
        checkOptionLikeValue(token);
      }
      store(token.name, token.value, options, result.values, allowNegative);
    } else if (token.kind === "positional") {
      if (!allowPositionals) {
        throw codeError(TypeError, "ERR_PARSE_ARGS_UNEXPECTED_POSITIONAL", `Unexpected argument '${token.value}'. This command does not take positional arguments`);
      }
      result.positionals.push(token.value);
    }
  }
  for (const [name, option] of Object.entries(options)) {
    const fallback = own(option, "default");
    if (fallback !== undefined && result.values[name] === undefined && name !== "__proto__") result.values[name] = fallback;
  }
  return result;
}



const NOT_HTTP_TOKEN_CODE_POINT = /[^!#$%&'*+\-.^_`|~A-Za-z0-9]/;
const NOT_HTTP_QUOTED_STRING_CODE_POINT = /[^\t\u0020-~\u0080-\u00FF]/;
const END_BEGINNING_WHITESPACE = /[^\r\n\t ]|$/;
const START_ENDING_WHITESPACE = /[\r\n\t ]*$/;
const EQUALS_SEMICOLON_OR_END = /[;=]|$/;
const QUOTED_VALUE_PATTERN = /^(?:([\\]$)|[\\][\s\S]|[^"])*(?:(")|$)/u;

function invalidSyntax(production, str, index) {
  const at = index === -1 ? "" : ` at ${index}`;
  return Object.assign(new TypeError(`The MIME syntax for a ${production} in "${str}" is invalid${at}`), { code: "ERR_INVALID_MIME_SYNTAX" });
}

function toASCIILower(str) {
  return str.replace(/[A-Z]/g, (c) => String.fromCharCode(c.charCodeAt(0) + 32));
}

function checkToken(production, value) {
  const index = value.search(NOT_HTTP_TOKEN_CODE_POINT);
  if (value.length === 0 || index !== -1) throw invalidSyntax(production, value, index);
  return toASCIILower(value);
}

function parseTypeAndSubtype(str) {
  let position = str.search(END_BEGINNING_WHITESPACE);
  const typeEnd = str.indexOf("/", position);
  const trimmedType = typeEnd === -1 ? str.slice(position) : str.slice(position, typeEnd);
  const invalidTypeIndex = trimmedType.search(NOT_HTTP_TOKEN_CODE_POINT);
  if (trimmedType === "" || invalidTypeIndex !== -1 || typeEnd === -1) throw invalidSyntax("type", str, invalidTypeIndex);
  position = typeEnd + 1;
  const subtypeEnd = str.indexOf(";", position);
  const rawSubtype = subtypeEnd === -1 ? str.slice(position) : str.slice(position, subtypeEnd);
  position += rawSubtype.length + (subtypeEnd === -1 ? 0 : 1);
  const trimmedSubtype = rawSubtype.slice(0, rawSubtype.search(START_ENDING_WHITESPACE));
  const invalidSubtypeIndex = trimmedSubtype.search(NOT_HTTP_TOKEN_CODE_POINT);
  if (trimmedSubtype === "" || invalidSubtypeIndex !== -1) throw invalidSyntax("subtype", str, invalidSubtypeIndex);
  return [toASCIILower(trimmedType), toASCIILower(trimmedSubtype), position];
}

function removeBackslashes(str) {
  let out = "";
  let i;
  for (i = 0; i < str.length - 1; i++) {
    if (str[i] === "\\") out += str[++i];
    else out += str[i];
  }
  if (i === str.length - 1) out += str[i];
  return out;
}

function encodeValue(value) {
  if (value.length === 0) return '""';
  if (value.search(NOT_HTTP_TOKEN_CODE_POINT) === -1) return value;
  return `"${value.replace(/["\\]/g, (c) => `\\${c}`)}"`;
}

function parseParams(str, data) {
  let position = 0;
  const end = str.search(START_ENDING_WHITESPACE);
  while (position < end) {
    position += str.slice(position).search(END_BEGINNING_WHITESPACE);
    const afterName = str.slice(position).search(EQUALS_SEMICOLON_OR_END) + position;
    const name = toASCIILower(str.slice(position, afterName));
    position = afterName;
    if (position < end) {
      const char = str.charAt(position);
      position += 1;
      if (char === ";") continue;
    }
    if (position >= end) break;
    let value;
    if (str.charAt(position) === '"') {
      position += 1;
      const match = QUOTED_VALUE_PATTERN.exec(str.slice(position));
      position += match[0].length;
      const inside = match[1] || match[2] ? match[0].slice(0, -1) : match[0];
      value = removeBackslashes(inside) + (match[1] ? "\\" : "");
    } else {
      const valueEnd = str.indexOf(";", position);
      const raw = valueEnd === -1 ? str.slice(position) : str.slice(position, valueEnd);
      position += raw.length;
      value = raw.slice(0, raw.search(START_ENDING_WHITESPACE));
      if (value === "") continue;
    }
    if (name !== "" && name.search(NOT_HTTP_TOKEN_CODE_POINT) === -1 && value.search(NOT_HTTP_QUOTED_STRING_CODE_POINT) === -1 && !data.has(name)) {
      data.set(name, value);
    }
    position++;
  }
}

let pendingParams = null;

class MIMEParams {
  #data = new Map();
  #source = null;

  constructor() {
    this.#source = pendingParams;
    pendingParams = null;
  }

  #parse() {
    if (this.#source === null) return this.#data;
    parseParams(this.#source, this.#data);
    this.#source = null;
    return this.#data;
  }

  delete(name) {
    this.#parse().delete(name);
  }

  get(name) {
    const data = this.#parse();
    return data.has(name) ? data.get(name) : null;
  }

  has(name) {
    return this.#parse().has(name);
  }

  set(name, value) {
    const data = this.#parse();
    name = `${name}`;
    value = `${value}`;
    const nameIndex = name.search(NOT_HTTP_TOKEN_CODE_POINT);
    if (name.length === 0 || nameIndex !== -1) throw invalidSyntax("parameter name", name, nameIndex);
    const valueIndex = value.search(NOT_HTTP_QUOTED_STRING_CODE_POINT);
    if (valueIndex !== -1) throw invalidSyntax("parameter value", value, valueIndex);
    data.set(name, value);
  }

  *entries() {
    yield* this.#parse().entries();
  }

  *keys() {
    yield* this.#parse().keys();
  }

  *values() {
    yield* this.#parse().values();
  }

  toString() {
    return Array.from(this.#parse(), ([key, value]) => `${key}=${encodeValue(value)}`).join(";");
  }

  toJSON() {
    return this.toString();
  }

  [Symbol.iterator]() {
    return this.entries();
  }
}

class MIMEType {
  #type;
  #subtype;
  #params;

  constructor(input) {
    const str = `${input}`;
    const [type, subtype, position] = parseTypeAndSubtype(str);
    this.#type = type;
    this.#subtype = subtype;
    pendingParams = str.slice(position);
    this.#params = new MIMEParams();
  }

  get type() {
    return this.#type;
  }

  set type(value) {
    this.#type = checkToken("type", `${value}`);
  }

  get subtype() {
    return this.#subtype;
  }

  set subtype(value) {
    this.#subtype = checkToken("subtype", `${value}`);
  }

  get essence() {
    return `${this.#type}/${this.#subtype}`;
  }

  get params() {
    return this.#params;
  }

  toString() {
    const params = this.#params.toString();
    return `${this.#type}/${this.#subtype}${params ? `;${params}` : ""}`;
  }

  toJSON() {
    return this.toString();
  }
}



const STYLE_CODES = {
  reset: [0, 0], bold: [1, 22], dim: [2, 22], faint: [2, 22], italic: [3, 23],
  underline: [4, 24], doubleunderline: [21, 24], doubleUnderline: [21, 24],
  blink: [5, 25], inverse: [7, 27], swapColors: [7, 27], swapcolors: [7, 27],
  hidden: [8, 28], conceal: [8, 28], strikethrough: [9, 29], crossedout: [9, 29],
  crossedOut: [9, 29], strikeThrough: [9, 29],
  black: [30, 39], red: [31, 39], green: [32, 39], yellow: [33, 39],
  blue: [34, 39], magenta: [35, 39], cyan: [36, 39], white: [37, 39],
  gray: [90, 39], grey: [90, 39], blackBright: [90, 39],
  redBright: [91, 39], greenBright: [92, 39], yellowBright: [93, 39],
  blueBright: [94, 39], magentaBright: [95, 39], cyanBright: [96, 39], whiteBright: [97, 39],
  bgBlack: [40, 49], bgRed: [41, 49], bgGreen: [42, 49], bgYellow: [43, 49],
  bgBlue: [44, 49], bgMagenta: [45, 49], bgCyan: [46, 49], bgWhite: [47, 49],
  bgGray: [100, 49], bgGrey: [100, 49], bgBlackBright: [100, 49],
  bgRedBright: [101, 49], bgGreenBright: [102, 49], bgYellowBright: [103, 49],
  bgBlueBright: [104, 49], bgMagentaBright: [105, 49], bgCyanBright: [106, 49], bgWhiteBright: [107, 49],
  framed: [51, 54], overlined: [53, 55],
};
export function styleText(format, text, options) {
  const opts = options && typeof options === "object" ? options : {};
  const validateStream = opts.validateStream === undefined ? true : !!opts.validateStream;
  const env = (globalThis.process && globalThis.process.env) || {};
  if (validateStream) {
    const stream = opts.stream || (globalThis.process && globalThis.process.stderr);
    if (!stream || !stream.isTTY || env.NO_COLOR || env.TERM === "dumb") return String(text);
  }
  const formats = Array.isArray(format) ? format : [format];
  let open = "", close = "";
  for (const item of formats) {
    if (typeof item !== "string" || !Object.prototype.hasOwnProperty.call(STYLE_CODES, item)) {
      const err = new TypeError(`The argument 'format' must be one of: ${Object.keys(STYLE_CODES).map((k) => `'${k}'`).join(", ")}. Received '${item}'`);
      err.code = "ERR_INVALID_ARG_VALUE";
      throw err;
    }
    const [o, c] = STYLE_CODES[item];
    open += `\x1b[${o}m`;
    close = `\x1b[${c}m` + close;
  }
  return open + String(text) + close;
}
export const types = {
  isAnyArrayBuffer: (v) => v instanceof ArrayBuffer || (typeof SharedArrayBuffer !== "undefined" && v instanceof SharedArrayBuffer),
  isArrayBuffer: (v) => v instanceof ArrayBuffer,
  isArrayBufferView: (v) => ArrayBuffer.isView(v),
  isBigInt: (v) => typeof v === "bigint",
  isBoolean: (v) => typeof v === "boolean",
  isDate: (v) => v instanceof Date,
  isRegExp: (v) => v instanceof RegExp,
  isMap: (v) => v instanceof Map,
  isSet: (v) => v instanceof Set,
  isPromise: (v) => v instanceof Promise || (!!v && typeof v.then === "function"),
  isNativeError: (v) => v instanceof Error,
  isNumber: (v) => typeof v === "number",
  isString: (v) => typeof v === "string",
  isSymbol: (v) => typeof v === "symbol",
  isUint8Array: (v) => v instanceof Uint8Array,
  isTypedArray: (v) => ArrayBuffer.isView(v) && !(v instanceof DataView),
  isDataView: (v) => v instanceof DataView,
  isNullOrUndefined: (v) => v === null || v === undefined,
  isObject: (v) => typeof v === "object" && v !== null,
};
export const TextEncoder = globalThis.TextEncoder;
export const TextDecoder = globalThis.TextDecoder;
export { MIMEType, MIMEParams };
export default { promisify, callbackify, inspect, format, deprecate, debuglog, inherits, isDeepStrictEqual, stripVTControlCharacters, parseArgs, styleText, MIMEType, MIMEParams, types, TextEncoder, TextDecoder };
)PIJS";

const char* kNodeUrl = R"PIJS(import { toASCII, toUnicode } from "node:punycode";
export const URL = globalThis.URL;
export const URLSearchParams = globalThis.URLSearchParams;
export function pathToFileURL(path) { const s = String(path); return new URL("file://" + (s.startsWith("/") ? s : "/" + s)); }
export function fileURLToPath(url) {
  const s = url instanceof URL ? url.href : String(url);
  if (!s.startsWith("file://")) throw new TypeError("The URL must be of scheme file");
  return decodeURIComponent(s.slice(7));
}
export function format(url) { return url instanceof URL ? url.href : String(url); }
export function parse(url) { const u = new URL(url); return { protocol: u.protocol, host: u.host, hostname: u.hostname, port: u.port, pathname: u.pathname, search: u.search, hash: u.hash }; }
export function urlToHttpOptions(url) {
  const u = url instanceof URL ? url : new URL(url);
  return { protocol: u.protocol, hostname: u.hostname, hash: u.hash, search: u.search, pathname: u.pathname, path: u.pathname + u.search, href: u.href, port: u.port || undefined, auth: u.username ? (u.username + (u.password ? ":" + u.password : "")) : undefined };
}
export function domainToASCII(domain) {
  const input = String(domain === undefined ? "" : domain);
  if (!input || /[\s\/:@?#]/.test(input)) return "";
  try { return toASCII(input); } catch (_) { return ""; }
}
export function domainToUnicode(domain) {
  const input = String(domain === undefined ? "" : domain);
  if (!input || /[\s\/:@?#]/.test(input)) return "";
  try { return toUnicode(input); } catch (_) { return ""; }
}
export default { URL, URLSearchParams, pathToFileURL, fileURLToPath, format, parse, urlToHttpOptions, domainToASCII, domainToUnicode };
)PIJS";

const char* kNodeChildProcess = R"PIJS(import { EventEmitter } from "node:events";
import { Readable } from "node:stream";
import { Buffer } from "node:buffer";
function quoteArg(arg) { const s = String(arg); return /^[A-Za-z0-9_./:@%+=,-]+$/.test(s) ? s : "'" + s.replace(/'/g, "'\\''") + "'"; }
function encodingOf(options, fallback) {
  if (options && typeof options === "object" && options.encoding !== undefined) return options.encoding;
  if (typeof options === "string") return options;
  return fallback;
}
function outputOf(text, encoding) {
  if (encoding === "buffer" || encoding === null) return Buffer.from(text || "", "utf8");
  return text || "";
}
function envJson(options) {
  if (!options || typeof options !== "object" || !options.env || typeof options.env !== "object") return undefined;
  const out = {};
  for (const key of Object.keys(options.env)) {
    const value = options.env[key];
    if (value !== undefined && value !== null) out[key] = String(value);
  }
  return out;
}
function runHost(file, args, options) {
  const opts = options && typeof options === "object" ? options : {};
  const shell = !!opts.shell;
  const params = {
    command: shell ? [file, ...(args || [])].map(quoteArg).join(" ") : "",
    file: shell ? "" : String(file),
    args: shell ? undefined : (args || []).map(String),
    cwd: opts.cwd ? String(opts.cwd) : undefined,
    timeout: opts.timeout ? Number(opts.timeout) : 0,
    input: opts.input !== undefined ? String(opts.input) : "",
  };
  const env = envJson(opts);
  if (env) params.env = env;
  return piHost.call("ext.sync", "node.child_process.execSync", params);
}
function checkMaxBuffer(result, options) {
  const opts = options && typeof options === "object" ? options : {};
  const max = opts.maxBuffer === undefined ? 1024 * 1024 : Number(opts.maxBuffer);
  if (!(max > 0)) return;
  const outBytes = Buffer.byteLength(result.stdout || "", "utf8");
  const errBytes = Buffer.byteLength(result.stderr || "", "utf8");
  if (outBytes + errBytes > max) {
    const err = new Error("spawnSync " + (opts.file || "") + " ENOBUFS");
    err.code = "ENOBUFS";
    err.status = result.status;
    err.stdout = result.stdout;
    err.stderr = result.stderr;
    throw err;
  }
}
function commandError(command, result, encoding) {
  const err = new Error("Command failed: " + command + "\n" + (result.stderr || ""));
  err.status = result.status;
  err.code = result.status;
  err.stdout = outputOf(result.stdout, encoding);
  err.stderr = outputOf(result.stderr, encoding);
  return err;
}
export function execSync(command, options) {
  const result = runHost(command, [], Object.assign({}, options, { shell: true }));
  const encoding = encodingOf(options, "utf8");
  checkMaxBuffer(result, options);
  if (result.status !== 0) throw commandError(String(command), result, encoding);
  return outputOf(result.stdout, encoding);
}
export function spawnSync(command, args, options) {
  if (args && !Array.isArray(args)) { options = args; args = []; }
  const opts = options && typeof options === "object" ? options : {};
  const encoding = encodingOf(opts, "buffer");
  try {
    const result = runHost(command, Array.isArray(args) ? args : [], opts);
    checkMaxBuffer(result, opts);
    const out = outputOf(result.stdout, encoding);
    const err = outputOf(result.stderr, encoding);
    return { pid: 0, output: [null, out, err], status: result.status, stdout: out, stderr: err, error: undefined, signal: null };
  } catch (e) {
    return { pid: 0, output: [null, null, null], status: null, stdout: null, stderr: null, error: e, signal: null };
  }
}
export function execFileSync(command, args, options) {
  if (args && !Array.isArray(args)) { options = args; args = []; }
  const opts = options && typeof options === "object" ? options : {};
  const encoding = encodingOf(opts, "buffer");
  const result = runHost(command, Array.isArray(args) ? args : [], opts);
  checkMaxBuffer(result, opts);
  if (result.status !== 0) throw commandError(String(command), result, encoding);
  return outputOf(result.stdout, encoding);
}
export class ChildProcess extends EventEmitter {
  constructor() { super(); }
}
function makeChild(initial) {
  const child = new ChildProcess();
  child.pid = 0;
  child.stdout = new Readable();
  child.stderr = new Readable();
  child.stdin = initial && initial.stdin ? initial.stdin : { write() { return true; }, end() {}, on() { return this; } };
  child.kill = () => true;
  child.connected = false;
  return child;
}
function emitResult(child, result, encoding, callback) {
  const out = outputOf(result.stdout || "", encoding);
  const err = outputOf(result.stderr || "", encoding);
  const outBuf = typeof out === "string" ? Buffer.from(out, "utf8") : out;
  const errBuf = typeof err === "string" ? Buffer.from(err, "utf8") : err;
  if (outBuf && outBuf.length > 0) { child.stdout.push(outBuf); child.stdout.emit("data", outBuf); }
  child.stdout.push(null);
  child.stdout.emit("end");
  if (errBuf && errBuf.length > 0) { child.stderr.push(errBuf); child.stderr.emit("data", errBuf); }
  child.stderr.push(null);
  child.stderr.emit("end");
  const code = result.status === undefined ? null : result.status;
  child.emit("exit", code, result.signal || null);
  child.emit("close", code, result.signal || null);
  if (typeof callback === "function") {
    if (code === 0) callback(null, out, err);
    else {
      const error = new Error("Command failed: " + (child.spawnfile || "") + "\n" + (result.stderr || ""));
      error.code = code; error.status = code; error.stdout = out; error.stderr = err;
      callback(error, out, err);
    }
  }
}
export function execFile(file, args, options, callback) {
  if (typeof args === "function") { callback = args; args = []; options = undefined; }
  else if (typeof options === "function") { callback = options; options = undefined; }
  const opts = options && typeof options === "object" ? options : {};
  const child = makeChild();
  child.spawnfile = String(file);
  queueMicrotask(() => {
    try {
      const result = spawnSync(file, Array.isArray(args) ? args : [], Object.assign({}, opts, { encoding: "buffer" }));
      if (result.error) {
        child.emit("error", result.error);
        if (callback) callback(result.error, undefined, undefined);
        return;
      }
      emitResult(child, result, encodingOf(opts, "utf8"), callback);
    } catch (e) {
      child.emit("error", e);
      if (callback) callback(e, undefined, undefined);
    }
  });
  return child;
}
export function exec(command, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  const opts = options && typeof options === "object" ? options : {};
  const child = makeChild();
  child.spawnfile = String(command);
  queueMicrotask(() => {
    try {
      const result = spawnSync(String(command), [], Object.assign({}, opts, { shell: true, encoding: "buffer" }));
      if (result.error) {
        child.emit("error", result.error);
        if (callback) callback(result.error, undefined, undefined);
        return;
      }
      emitResult(child, result, encodingOf(opts, "utf8"), callback);
    } catch (e) {
      child.emit("error", e);
      if (callback) callback(e, undefined, undefined);
    }
  });
  return child;
}
export function spawn(command, args, options) {
  if (args && !Array.isArray(args)) { options = args; args = []; }
  const opts = options && typeof options === "object" ? options : {};
  const child = new EventEmitter();
  child.spawnfile = String(command);
  child.spawnargs = Array.isArray(args) ? args.map(String) : [];
  child.pid = undefined;
  child.exitCode = null;
  child.signalCode = null;
  child.killed = false;
  child.connected = false;
  child.stdout = new Readable();
  child.stderr = new Readable();
  const stdin = new EventEmitter();
  child._stdinQueue = [];
  child._stdinEnded = false;
  stdin.writable = true;
  stdin.writableEnded = false;
  stdin.write = function(chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (child._stdinEnded) return false;
    const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(String(chunk === undefined ? "" : chunk), encoding || "utf8");
    child._stdinQueue.push(buf);
    flushStdin();
    if (typeof callback === "function") queueMicrotask(() => callback(null));
    return true;
  };
  stdin.end = function(chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) stdin.write(chunk, encoding);
    if (child._stdinEnded) { if (callback) queueMicrotask(() => callback(null)); return stdin; }
    child._stdinEnded = true;
    stdin.writableEnded = true;
    if (child._id) { try { piHost.call("ext.sync", "node.child_process.closeStdin", { id: child._id }); } catch (_) {} }
    if (callback) queueMicrotask(() => callback(null));
    queueMicrotask(() => stdin.emit("finish"));
    return stdin;
  };
  stdin.destroy = function(err) { if (child._id) { try { piHost.call("ext.sync", "node.child_process.closeStdin", { id: child._id }); } catch (_) {} } if (err) stdin.emit("error", err); return stdin; };
  stdin.cork = function() {}; stdin.uncork = function() {}; stdin.setDefaultEncoding = function() { return stdin; };
  child.stdin = stdin;
  function flushStdin() {
    if (!child._id || child._stdinFlushing) return;
    child._stdinFlushing = true;
    try {
      while (child._stdinQueue.length > 0) {
        const buf = child._stdinQueue[0];
        const result = piHost.call("ext.sync", "node.child_process.write", { id: child._id, dataBase64: buf.toString("base64") });
        if (!result || result.closed) { child._stdinQueue.length = 0; break; }
        const written = Number(result.written) || 0;
        if (written <= 0) break;
        if (written >= buf.length) child._stdinQueue.shift();
        else child._stdinQueue[0] = buf.subarray(written);
      }
    } catch (_) {
      child._stdinQueue.length = 0;
    } finally { child._stdinFlushing = false; }
  }
  function decodeChunk(text) {
    if (!text) return null;
    const bytes = Buffer.from(String(text), "base64");
    return bytes.length > 0 ? bytes : null;
  }
  let timer = null;
  let exitEmitted = false;
  let closeEmitted = false;
  let streamEndedOut = false;
  let streamEndedErr = false;
  function finishClose(code, signal) {
    if (closeEmitted) return;
    closeEmitted = true;
    if (timer) { clearInterval(timer); timer = null; }
    if (!streamEndedOut) { streamEndedOut = true; child.stdout.push(null); }
    if (!streamEndedErr) { streamEndedErr = true; child.stderr.push(null); }
    queueMicrotask(() => child.emit("close", code === undefined ? null : code, signal === undefined ? null : signal));
    if (child._id) { const id = child._id; child._id = null; try { piHost.call("ext.sync", "node.child_process.dispose", { id }); } catch (_) {} }
  }
  function poll() {
    if (!child._id || closeEmitted) return;
    try {
      const result = piHost.call("ext.sync", "node.child_process.poll", { id: child._id });
      if (!result) return;
      if (result.missing) {
        if (!exitEmitted) { exitEmitted = true; child.exitCode = null; child.signalCode = null; queueMicrotask(() => child.emit("exit", null, null)); }
        finishClose(null, null);
        return;
      }
      const outChunk = decodeChunk(result.stdoutBase64);
      if (outChunk) child.stdout.push(outChunk);
      const errChunk = decodeChunk(result.stderrBase64);
      if (errChunk) child.stderr.push(errChunk);
      if (!streamEndedOut && !result.stdoutOpen) { streamEndedOut = true; child.stdout.push(null); }
      if (!streamEndedErr && !result.stderrOpen) { streamEndedErr = true; child.stderr.push(null); }
      if (result.exited && !exitEmitted) {
        exitEmitted = true;
        const code = result.code === undefined ? null : result.code;
        const signal = result.signal === undefined ? null : result.signal;
        child.exitCode = code;
        child.signalCode = signal;
        queueMicrotask(() => child.emit("exit", code, signal));
      }
      if (exitEmitted && !result.stdoutOpen && !result.stderrOpen) {
        finishClose(result.code === undefined ? null : result.code, result.signal === undefined ? null : result.signal);
      }
      flushStdin();
    } catch (e) {
      if (!exitEmitted) { exitEmitted = true; queueMicrotask(() => child.emit("error", e)); }
      finishClose(null, null);
    }
  }
  child.kill = function(signal) {
    if (!child._id) return false;
    child.killed = true;
    try {
      const res = piHost.call("ext.sync", "node.child_process.kill", { id: child._id, signal: signal === undefined ? "SIGTERM" : String(signal) });
      return !!(res && res.ok);
    } catch (_) { return false; }
  };
  child.ref = function() { return child; };
  child.unref = function() { return child; };
  try {
    const params = {
      file: typeof command === "string" ? command : String(command),
      command: typeof command === "string" ? command : String(command),
      args: child.spawnargs,
      cwd: opts.cwd ? String(opts.cwd) : undefined,
      shell: !!opts.shell,
      detached: false,
    };
    const env = envJson(opts);
    if (env) params.env = env;
    const started = piHost.call("ext.sync", "node.child_process.spawn", params);
    if (!started || !started.id) throw new Error("spawn failed");
    child._id = started.id;
    child.pid = started.pid;
    timer = setInterval(poll, 4);
    if (opts.stdio && Array.isArray(opts.stdio)) {
      // Streams remain pipes on our side; inherit entries are approximated by still piping.
    }
    queueMicrotask(() => { if (!closeEmitted) { child.emit("spawn"); poll(); } });
  } catch (e) {
    const err = e instanceof Error ? e : new Error(String(e));
    queueMicrotask(() => {
      child.emit("error", err);
      finishClose(-2, null);
    });
  }
  return child;
}
export function fork() {
  const err = new Error("child_process.fork is not supported in pi-cpp extensions");
  err.code = "ERR_PI_UNSUPPORTED";
  throw err;
}
export default { execSync, spawnSync, execFileSync, execFile, exec, spawn, fork, ChildProcess };
)PIJS";

const char* kNodeCrypto = R"PIJS(import { Buffer } from "node:buffer";
function toBuffer(data, encoding) {
  if (Buffer.isBuffer(data)) return data;
  if (data instanceof Uint8Array) return Buffer.from(data);
  return Buffer.from(String(data === undefined ? "" : data), encoding);
}
export function randomBytes(size, callback) {
  const arr = piHost.call("ext.sync", "node.crypto.randomBytes", { size: Number(size) || 0 });
  const buf = Buffer.from(Array.isArray(arr) ? arr : []);
  if (typeof callback === "function") { queueMicrotask(() => callback(null, buf)); return; }
  return buf;
}
export function randomFillSync(buf, offset = 0, size) {
  if (!(buf instanceof Uint8Array)) throw new TypeError("buf must be a TypedArray");
  offset = Number(offset) || 0;
  size = size === undefined ? buf.length - offset : Number(size);
  const bytes = randomBytes(size);
  for (let i = 0; i < size && offset + i < buf.length; i++) buf[offset + i] = bytes[i];
  return buf;
}
export function randomUUID() {
  const bytes = randomBytes(16);
  bytes[6] = (bytes[6] & 0x0f) | 0x40;
  bytes[8] = (bytes[8] & 0x3f) | 0x80;
  const hex = bytes.toString("hex");
  return hex.slice(0, 8) + "-" + hex.slice(8, 12) + "-" + hex.slice(12, 16) + "-" + hex.slice(16, 20) + "-" + hex.slice(20);
}
export function createHash(algorithm) {
  const algo = String(algorithm).toLowerCase();
  const chunks = [];
  return {
    update(data, encoding) { chunks.push(toBuffer(data, encoding)); return this; },
    digest(encoding) {
      const dataBase64 = Buffer.concat(chunks).toString("base64");
      const enc = encoding === undefined || encoding === "buffer" ? "hex" : String(encoding).toLowerCase();
      const out = piHost.call("ext.sync", "node.crypto.hash", { algorithm: algo, dataBase64, encoding: enc });
      if (encoding === undefined || encoding === "buffer") return Buffer.from(out || "", "hex");
      return out;
    },
    copy() { return createHash(algo); },
  };
}
export function createHmac(algorithm, key) {
  const algo = String(algorithm).toLowerCase();
  const keyBytes = toBuffer(key);
  const chunks = [];
  return {
    update(data, encoding) { chunks.push(toBuffer(data, encoding)); return this; },
    digest(encoding) {
      const dataBase64 = Buffer.concat(chunks).toString("base64");
      const enc = encoding === undefined || encoding === "buffer" ? "hex" : String(encoding).toLowerCase();
      const out = piHost.call("ext.sync", "node.crypto.hmac", {
        algorithm: algo, keyBase64: keyBytes.toString("base64"), dataBase64, encoding: enc,
      });
      if (encoding === undefined || encoding === "buffer") return Buffer.from(out || "", "hex");
      return out;
    },
  };
}
export function pbkdf2Sync(password, salt, iterations, keylen, digest) {
  const out = piHost.call("ext.sync", "node.crypto.pbkdf2", {
    passwordBase64: toBuffer(password).toString("base64"),
    saltBase64: toBuffer(salt).toString("base64"),
    iterations: Number(iterations) || 1,
    keylen: Number(keylen) || 32,
    digest: String(digest || "sha256"),
    encoding: "hex",
  });
  return Buffer.from(out || "", "hex");
}
export function pbkdf2(password, salt, iterations, keylen, digest, callback) {
  if (typeof digest === "function") { callback = digest; digest = "sha256"; }
  try { const out = pbkdf2Sync(password, salt, iterations, keylen, digest); queueMicrotask(() => callback(null, out)); }
  catch (err) { queueMicrotask(() => callback(err)); }
}
export function timingSafeEqual(a, b) {
  if (a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
  return diff === 0;
}
function normalizeDigest(algorithm) {
  let alg = String(algorithm || "sha256").toLowerCase().replace(/_/g, "-");
  for (const prefix of ["rsa-", "ecdsa-", "dsa-"]) {
    if (alg.startsWith(prefix)) { alg = alg.slice(prefix.length); break; }
  }
  return alg;
}
export class Sign {
  constructor(algorithm) {
    this.algorithm = normalizeDigest(algorithm);
    this.chunks = [];
  }
  update(data, encoding) {
    this.chunks.push(toBuffer(data, encoding));
    return this;
  }
  end() { return this; }
  sign(privateKey, outputEncoding) {
    const key = toBuffer(privateKey);
    const payload = Buffer.concat(this.chunks);
    const result = piHost.call("ext.sync", "node.crypto.sign", {
      algorithm: this.algorithm,
      keyBase64: key.toString("base64"),
      dataBase64: payload.toString("base64"),
    });
    const signature = Buffer.from(result && result.dataBase64 ? result.dataBase64 : "", "base64");
    if (outputEncoding) return signature.toString(outputEncoding);
    return signature;
  }
}
export class Verify {
  constructor(algorithm) {
    this.algorithm = normalizeDigest(algorithm);
    this.chunks = [];
  }
  update(data, encoding) {
    this.chunks.push(toBuffer(data, encoding));
    return this;
  }
  end() { return this; }
  verify(publicKey, signature, signatureEncoding) {
    const key = toBuffer(publicKey);
    const payload = Buffer.concat(this.chunks);
    const sig = toBuffer(signature, signatureEncoding);
    return piHost.call("ext.sync", "node.crypto.verify", {
      algorithm: this.algorithm,
      keyBase64: key.toString("base64"),
      dataBase64: payload.toString("base64"),
      signatureBase64: sig.toString("base64"),
    }) === true;
  }
}
export function createSign(algorithm) { return new Sign(algorithm); }
export function createVerify(algorithm) { return new Verify(algorithm); }
export function sign(algorithm, data, key, callback) {
  try {
    const signer = createSign(algorithm);
    signer.update(data);
    const result = signer.sign(key);
    if (typeof callback === "function") { queueMicrotask(() => callback(null, result)); return; }
    return result;
  } catch (error) {
    if (typeof callback === "function") { queueMicrotask(() => callback(error)); return; }
    throw error;
  }
}
export function verify(algorithm, data, key, signature, callback) {
  try {
    const verifier = createVerify(algorithm);
    verifier.update(data);
    const result = verifier.verify(key, signature);
    if (typeof callback === "function") { queueMicrotask(() => callback(null, result)); return; }
    return result;
  } catch (error) {
    if (typeof callback === "function") { queueMicrotask(() => callback(error)); return; }
    throw error;
  }
}
class CipherBase {
  constructor(decrypt, algorithm, key, iv) {
    this.decrypt = decrypt;
    this.algorithm = String(algorithm).toLowerCase();
    this.key = toBuffer(key);
    this.iv = iv === undefined || iv === null ? Buffer.alloc(0) : toBuffer(iv);
    this.chunks = [];
    this.aad = [];
    this.authTag = null;
    this.autoPadding = true;
  }
  update(data, inputEncoding, outputEncoding) {
    this.chunks.push(toBuffer(data, inputEncoding));
    if (typeof outputEncoding === "string") return "";
    return Buffer.alloc(0);
  }
  final(outputEncoding) {
    const params = {
      decrypt: this.decrypt,
      algorithm: this.algorithm,
      keyBase64: this.key.toString("base64"),
      ivBase64: this.iv.toString("base64"),
      dataBase64: Buffer.concat(this.chunks).toString("base64"),
      aadBase64: Buffer.concat(this.aad).toString("base64"),
      autoPadding: this.autoPadding,
    };
    if (this.authTag) params.authTagBase64 = this.authTag.toString("base64");
    const result = piHost.call("ext.sync", "node.crypto.cipher", params) || {};
    if (!this.decrypt && result.authTagBase64) {
      this.authTag = Buffer.from(result.authTagBase64, "base64");
    }
    const output = Buffer.from(result.dataBase64 || "", "base64");
    if (typeof outputEncoding === "string") return output.toString(outputEncoding);
    return output;
  }
  setAuthTag(tag) { this.authTag = toBuffer(tag); return this; }
  setAAD(data) { this.aad.push(toBuffer(data)); return this; }
  setAutoPadding(value = true) { this.autoPadding = value !== false; return this; }
  getAuthTag() {
    if (!this.authTag) throw new Error("Auth tag has not been generated yet");
    return this.authTag;
  }
  setIv(iv) { this.iv = toBuffer(iv); return this; }
}
export function createDecipheriv(algorithm, key, iv) { return new CipherBase(true, algorithm, key, iv); }
export function createCipheriv(algorithm, key, iv) { return new CipherBase(false, algorithm, key, iv); }
export function createPrivateKey(key) { return key; }
export function createPublicKey(key) { return key; }
export function createSecretKey(key) { return key; }
export function getHashes() { return ["md5", "sha1", "sha256", "sha384", "sha512", "ripemd160"]; }
export function getCiphers() { return ["aes-128-cbc", "aes-256-cbc", "aes-128-gcm", "aes-256-gcm"]; }
function toArrayBuffer(buffer) {
  const b = Buffer.isBuffer(buffer) ? buffer : Buffer.from(buffer);
  const copy = new Uint8Array(b.length);
  for (let i = 0; i < b.length; i++) copy[i] = b[i];
  return copy.buffer;
}
function toBytes(data) {
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return Buffer.from(data);
}
function digestKeyName(digest) {
  return String(digest || "sha256").toLowerCase().replace(/-/g, "");
}
function hashLength(digest) {
  const name = digestKeyName(digest);
  const map = { sha1: 20, sha224: 28, sha256: 32, sha384: 48, sha512: 64, md5: 16, ripemd160: 20 };
  if (!map[name]) throw new Error("Unsupported hash algorithm: " + digest);
  return map[name];
}
function hmacRaw(digest, key, data) {
  const h = createHmac(digest, key);
  h.update(data);
  return h.digest();
}
export function hkdfSync(digest, ikm, salt, info, keylen) {
  const len = Number(keylen);
  if (!Number.isInteger(len) || len < 0) throw new TypeError("keylen must be a non-negative integer");
  const hlen = hashLength(digest);
  if (len > 255 * hlen) throw new RangeError("keylen exceeds 255 * hash length");
  const saltBuf = salt === undefined || salt === null || toBuffer(salt).length === 0 ? Buffer.alloc(hlen) : toBuffer(salt);
  const prk = hmacRaw(digest, saltBuf, toBuffer(ikm));
  const infoBuf = info === undefined || info === null ? Buffer.alloc(0) : toBuffer(info);
  const parts = [];
  let prev = Buffer.alloc(0);
  let counter = 1;
  let total = 0;
  while (total < len) {
    prev = hmacRaw(digest, prk, Buffer.concat([prev, infoBuf, Buffer.from([counter++])]));
    parts.push(prev);
    total += prev.length;
  }
  const all = Buffer.concat(parts);
  const out = Buffer.alloc(len);
  for (let i = 0; i < len; i++) out[i] = all[i];
  return toArrayBuffer(out);
}
export function hkdf(digest, ikm, salt, info, keylen, callback) {
  try { const out = hkdfSync(digest, ikm, salt, info, keylen); queueMicrotask(() => callback(null, out)); }
  catch (err) { queueMicrotask(() => callback(err)); }
}
function webCryptoError(name, message) {
  const err = new Error(message || name);
  err.name = name;
  return err;
}
function webAlgName(alg) { return String(typeof alg === "string" ? alg : (alg && alg.name) || "").toUpperCase(); }
function webHashName(hash) { return digestKeyName(typeof hash === "string" ? hash : (hash && hash.name) || "SHA-256"); }
function webHashDisplay(hash) { return "SHA-" + webHashName(hash).replace(/^sha/, "").toUpperCase(); }
class CryptoKey {
  constructor(type, algorithm, extractable, usages, keyData) {
    this.type = type;
    this.algorithm = algorithm;
    this.extractable = !!extractable;
    this.usages = Array.from(usages || []);
    this._key = Buffer.from(keyData);
  }
}
function webKeyBytes(key) { if (!(key instanceof CryptoKey) || !key._key) throw new TypeError("Expected a CryptoKey"); return Buffer.from(key._key); }
const subtle = {
  async digest(algorithm, data) {
    const hash = webHashName(algorithm);
    try {
      const h = createHash(hash);
      h.update(Buffer.from(toBytes(data)));
      return toArrayBuffer(h.digest());
    } catch (err) { throw webCryptoError("NotSupportedError", "Unsupported digest algorithm: " + webHashName(algorithm)); }
  },
  async importKey(format, keyData, algorithm, extractable, usages) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const name = webAlgName(alg);
    let raw;
    if (format === "raw") raw = Buffer.from(toBytes(keyData));
    else if (format === "jwk" && keyData && keyData.kty === "oct") raw = Buffer.from(String(keyData.k || ""), "base64url");
    else throw webCryptoError("NotSupportedError", "Unsupported key format: " + format);
    if (name === "HMAC") return new CryptoKey("secret", { name: "HMAC", hash: { name: webHashDisplay(alg.hash || "SHA-256") } }, extractable, usages, raw);
    if (name.startsWith("AES-")) return new CryptoKey("secret", { name, length: raw.length * 8 }, extractable, usages, raw);
    if (name === "PBKDF2" || name === "HKDF") return new CryptoKey("secret", { name }, extractable, usages, raw);
    throw webCryptoError("NotSupportedError", "Unsupported importKey algorithm: " + name);
  },
  async exportKey(format, key) {
    const raw = webKeyBytes(key);
    if (format === "raw") return toArrayBuffer(raw);
    if (format === "jwk" && key.type === "secret") return { kty: "oct", k: raw.toString("base64url"), alg: key.algorithm && key.algorithm.name, ext: !!key.extractable, key_ops: Array.from(key.usages || []) };
    throw webCryptoError("NotSupportedError", "Unsupported exportKey format: " + format);
  },
  async generateKey(algorithm, extractable, usages) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const name = webAlgName(alg);
    if (name === "HMAC") {
      const hash = webHashName(alg.hash || "SHA-256");
      const bytes = alg.length ? Math.ceil(Number(alg.length) / 8) : (hash === "sha512" || hash === "sha384" ? 128 : 64);
      return new CryptoKey("secret", { name: "HMAC", hash: { name: webHashDisplay(alg.hash || "SHA-256") } }, extractable, usages, randomBytes(bytes));
    }
    if (name === "AES-GCM" || name === "AES-CBC") {
      const bits = Number(alg.length || 256);
      if (![128, 192, 256].includes(bits)) throw webCryptoError("DataError", "Invalid AES key length");
      return new CryptoKey("secret", { name, length: bits }, extractable, usages, randomBytes(bits / 8));
    }
    throw webCryptoError("NotSupportedError", "Unsupported generateKey algorithm: " + name);
  },
  async sign(algorithm, key, data) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    if (webAlgName(alg) !== "HMAC") throw webCryptoError("NotSupportedError", "Only HMAC sign is supported");
    const hash = webHashName((key && key.algorithm && key.algorithm.hash) || alg.hash || "SHA-256");
    const h = createHmac(hash, webKeyBytes(key));
    h.update(Buffer.from(toBytes(data)));
    return toArrayBuffer(h.digest());
  },
  async verify(algorithm, key, signature, data) {
    const expected = await subtle.sign(algorithm, key, data);
    const a = new Uint8Array(expected);
    const b = toBytes(signature);
    if (a.length !== b.length) return false;
    let diff = 0;
    for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
    return diff === 0;
  },
  async encrypt(algorithm, key, data) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const name = webAlgName(alg);
    const rawKey = webKeyBytes(key);
    if (name !== "AES-GCM" && name !== "AES-CBC") throw webCryptoError("NotSupportedError", "Unsupported encrypt algorithm: " + name);
    const iv = alg.iv ? Buffer.from(toBytes(alg.iv)) : Buffer.alloc(0);
    if (name === "AES-GCM" && iv.length === 0) throw webCryptoError("OperationError", "AES-GCM requires iv");
    const algo = "aes-" + (rawKey.length * 8) + "-" + (name === "AES-GCM" ? "gcm" : "cbc");
    const cipher = createCipheriv(algo, rawKey, iv);
    if (name === "AES-GCM" && alg.additionalData) cipher.setAAD(Buffer.from(toBytes(alg.additionalData)));
    cipher.update(Buffer.from(toBytes(data)));
    const out = cipher.final();
    if (name === "AES-GCM") {
      const tag = cipher.getAuthTag();
      return toArrayBuffer(Buffer.concat([Buffer.from(out), tag]));
    }
    return toArrayBuffer(out);
  },
  async decrypt(algorithm, key, data) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const name = webAlgName(alg);
    const rawKey = webKeyBytes(key);
    if (name !== "AES-GCM" && name !== "AES-CBC") throw webCryptoError("NotSupportedError", "Unsupported decrypt algorithm: " + name);
    const iv = alg.iv ? Buffer.from(toBytes(alg.iv)) : Buffer.alloc(0);
    const input = Buffer.from(toBytes(data));
    const algo = "aes-" + (rawKey.length * 8) + "-" + (name === "AES-GCM" ? "gcm" : "cbc");
    const decipher = createDecipheriv(algo, rawKey, iv);
    if (name === "AES-GCM") {
      const tagLen = Number(alg.tagLength || 128) / 8;
      if (input.length < tagLen) throw webCryptoError("OperationError", "Invalid AES-GCM ciphertext");
      const body = input.slice(0, input.length - tagLen);
      const tag = input.slice(input.length - tagLen);
      decipher.setAuthTag(tag);
      if (alg.additionalData) decipher.setAAD(Buffer.from(toBytes(alg.additionalData)));
      decipher.update(body);
      return toArrayBuffer(decipher.final());
    }
    decipher.update(input);
    return toArrayBuffer(decipher.final());
  },
  async deriveBits(algorithm, baseKey, length) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const name = webAlgName(alg);
    const bytes = Math.ceil(Number(length) / 8);
    if (name === "PBKDF2") {
      const out = pbkdf2Sync(webKeyBytes(baseKey), Buffer.from(toBytes(alg.salt)), Number(alg.iterations), bytes, webHashName(alg.hash || "SHA-256"));
      return toArrayBuffer(out);
    }
    if (name === "HKDF") {
      const out = hkdfSync(webHashName(alg.hash || "SHA-256"), webKeyBytes(baseKey), alg.salt ? Buffer.from(toBytes(alg.salt)) : Buffer.alloc(0), alg.info ? Buffer.from(toBytes(alg.info)) : Buffer.alloc(0), bytes);
      return out;
    }
    throw webCryptoError("NotSupportedError", "Unsupported deriveBits algorithm: " + name);
  },
  async deriveKey(algorithm, baseKey, derivedKeyType, extractable, usages) {
    const alg = typeof algorithm === "string" ? { name: algorithm } : (algorithm || {});
    const bits = alg.length ? Number(alg.length) : 256;
    const raw = await subtle.deriveBits(algorithm, baseKey, bits);
    return subtle.importKey("raw", raw, derivedKeyType, extractable, usages);
  },
};
export const webcrypto = {
  subtle,
  getRandomValues(typedArray) {
    if (!ArrayBuffer.isView(typedArray) || typedArray instanceof DataView) throw new TypeError("Expected an integer TypedArray");
    if (typedArray.byteLength > 65536) throw new Error("QuotaExceededError");
    const bytes = randomBytes(typedArray.byteLength);
    const view = new Uint8Array(typedArray.buffer, typedArray.byteOffset, typedArray.byteLength);
    for (let i = 0; i < view.length; i++) view[i] = bytes[i];
    return typedArray;
  },
  randomUUID() { return randomUUID(); },
};
if (!globalThis.crypto) globalThis.crypto = webcrypto;
export function randomInt(min, max, callback) {
  if (typeof max === "function") { callback = max; max = min; min = 0; }
  if (max === undefined) { max = min; min = 0; }
  const lo = Number(min) || 0, hi = Number(max) || 0;
  const range = Math.max(1, hi - lo);
  const bytes = randomBytes(4);
  const value = lo + (((bytes[0] << 24) | (bytes[1] << 16) | (bytes[2] << 8) | bytes[3]) >>> 0) % range;
  if (typeof callback === "function") { queueMicrotask(() => callback(null, value)); return; }
  return value;
}
export function randomFill(buf, offset, size, callback) {
  if (typeof offset === "function") { callback = offset; offset = 0; size = buf.length; }
  else if (typeof size === "function") { callback = size; size = buf.length - offset; }
  try {
    randomFillSync(buf, offset, size);
    if (typeof callback === "function") { queueMicrotask(() => callback(null, buf)); return; }
    return buf;
  } catch (error) {
    if (typeof callback === "function") { queueMicrotask(() => callback(error)); return; }
    throw error;
  }
}
export class KeyObject { constructor(type, data) { this.type = type || "secret"; this._data = data; } export() { return this._data; } }
export class X509Certificate {
  constructor(pem) {
    this.raw = toBuffer(pem);
    this.subject = "";
    this.issuer = "";
    this.subjectAltName = "";
    this.serialNumber = "";
    this.fingerprint = "";
    this.fingerprint256 = "";
    this.keyUsage = [];
    this.validFrom = "";
    this.validTo = "";
    this.ca = false;
  }
  checkHost() { return undefined; }
  checkEmail() { return undefined; }
  checkIP() { return undefined; }
  checkIssued() { return false; }
  checkPrivateKey() { return false; }
  verify() { return false; }
  toLegacyObject() { return this; }
  toString() { return String(this.raw); }
}
export function generateKeyPairSync() {
  throw new Error("crypto.generateKeyPairSync is not supported in pi-cpp QuickJS extensions");
}
export function generateKeyPair(type, options, callback) {
  const fn = typeof options === "function" ? options : callback;
  const err = new Error("crypto.generateKeyPair is not supported in pi-cpp QuickJS extensions");
  if (typeof fn === "function") queueMicrotask(() => fn(err));
  else throw err;
}
export function createECDH() { throw new Error("crypto.createECDH is not supported in pi-cpp QuickJS extensions"); }
export function createDiffieHellman() { throw new Error("crypto.createDiffieHellman is not supported in pi-cpp QuickJS extensions"); }
export function diffieHellman() { throw new Error("crypto.diffieHellman is not supported in pi-cpp QuickJS extensions"); }

export function scryptSync() { throw new Error("crypto.scryptSync is not supported in pi-cpp QuickJS extensions"); }
export function scrypt(password, salt, keylen, options, callback) {
  const fn = typeof options === "function" ? options : callback;
  const err = new Error("crypto.scrypt is not supported in pi-cpp QuickJS extensions");
  if (typeof fn === "function") queueMicrotask(() => fn(err));
  else throw err;
}
export function getCurves() { return ["prime256v1", "secp384r1", "secp521r1"]; }
export function getFips() { return 0; }
export function setEngine() {}
export function timingSafeEqual2() { return false; }
export const constants = { RSA_PKCS1_PADDING: 1, RSA_NO_PADDING: 3, RSA_PKCS1_OAEP_PADDING: 4 };
export { CryptoKey };
export default { randomBytes, randomFillSync, randomFill, randomUUID, randomInt, createHash, createHmac, pbkdf2Sync, pbkdf2,
  hkdfSync, hkdf, timingSafeEqual, webcrypto, CryptoKey, Sign, Verify, createSign, createVerify, sign, verify,
  createDecipheriv, createCipheriv, createPrivateKey, createPublicKey, createSecretKey,
  KeyObject, X509Certificate, generateKeyPairSync, generateKeyPair,
  getHashes, getCiphers, getCurves, getFips, setEngine, constants };
)PIJS";

const char* kNodeTimers = R"PIJS(export const setTimeout = (...args) => globalThis.setTimeout(...args);
export const clearTimeout = (...args) => globalThis.clearTimeout(...args);
export const setInterval = (...args) => globalThis.setInterval(...args);
export const clearInterval = (...args) => globalThis.clearInterval(...args);
export const setImmediate = (...args) => globalThis.setImmediate(...args);
export const clearImmediate = (...args) => globalThis.clearImmediate(...args);
export default { setTimeout, clearTimeout, setInterval, clearInterval, setImmediate, clearImmediate };
)PIJS";

const char* kNodeAssert = R"PIJS(function makeError(message) {
  const err = new Error(message || "Assertion failed");
  err.name = "AssertionError";
  err.code = "ERR_ASSERTION";
  return err;
}
function fail(message) { throw makeError(message); }
function deepEqualValues(a, b, strict) {
  if (strict ? Object.is(a, b) : a == b) return true;
  if (a === null || b === null || typeof a !== "object" || typeof b !== "object") return false;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  if (a instanceof Date && b instanceof Date) return a.getTime() === b.getTime();
  if (a instanceof RegExp && b instanceof RegExp) return String(a) === String(b);
  const ak = Object.keys(a), bk = Object.keys(b);
  if (ak.length !== bk.length) return false;
  for (const k of ak) {
    if (!Object.prototype.hasOwnProperty.call(b, k)) return false;
    if (!deepEqualValues(a[k], b[k], strict)) return false;
  }
  return true;
}
function matchesError(err, expected) {
  if (expected === undefined) return true;
  if (typeof expected === "function") return err instanceof expected;
  if (expected instanceof RegExp) return expected.test(String(err && err.message ? err.message : err));
  if (expected && typeof expected === "object") {
    return Object.keys(expected).every((k) => err && err[k] === expected[k]);
  }
  return true;
}
function assert(value, message) {
  if (!value) fail(message || "The expression evaluated to a falsy value: assert(" + String(value) + ")");
}
assert.ok = assert;
assert.fail = (message) => fail(typeof message === "string" ? message : "Assertion failed");
assert.equal = (a, b, message) => { if (a != b) fail(message || ("Expected values to be loosely equal: " + a + " == " + b)); };
assert.notEqual = (a, b, message) => { if (a == b) fail(message || ("Expected values to be loosely unequal: " + a + " != " + b)); };
assert.strictEqual = (a, b, message) => { if (!Object.is(a, b)) fail(message || ("Expected values to be strictly equal: " + a + " !== " + b)); };
assert.notStrictEqual = (a, b, message) => { if (Object.is(a, b)) fail(message || ("Expected values to be strictly unequal: " + a + " !== " + b)); };
assert.deepEqual = (a, b, message) => { if (!deepEqualValues(a, b, false)) fail(message || "Expected values to be loosely deep-equal"); };
assert.notDeepEqual = (a, b, message) => { if (deepEqualValues(a, b, false)) fail(message || "Expected values not to be deep-equal"); };
assert.deepStrictEqual = (a, b, message) => { if (!deepEqualValues(a, b, true)) fail(message || "Expected values to be strictly deep-equal"); };
assert.notDeepStrictEqual = (a, b, message) => { if (deepEqualValues(a, b, true)) fail(message || "Expected values not to be strictly deep-equal"); };
assert.match = (string, regexp, message) => { if (!regexp.test(String(string))) fail(message || ("The input did not match " + regexp)); };
assert.doesNotMatch = (string, regexp, message) => { if (regexp.test(String(string))) fail(message || ("The input was expected not to match " + regexp)); };
assert.throws = (fn, expected, message) => {
  if (typeof expected === "string") { message = expected; expected = undefined; }
  let threw = false, caught;
  try { fn(); } catch (e) { threw = true; caught = e; }
  if (!threw) fail(message || "Missing expected exception.");
  if (!matchesError(caught, expected)) fail(message || ("The error is expected to match " + String(expected)));
};
assert.doesNotThrow = (fn, message) => { try { fn(); } catch (e) { fail(message || ("Got unwanted exception: " + (e && e.message ? e.message : e))); } };
assert.rejects = async (fn, expected, message) => {
  if (typeof expected === "string") { message = expected; expected = undefined; }
  let rejected = false, caught;
  try { await (typeof fn === "function" ? fn() : fn); } catch (e) { rejected = true; caught = e; }
  if (!rejected) fail(message || "Missing expected rejection.");
  if (!matchesError(caught, expected)) fail(message || ("The rejection is expected to match " + String(expected)));
};
assert.doesNotReject = async (fn, message) => { try { await (typeof fn === "function" ? fn() : fn); } catch (e) { fail(message || ("Got unwanted rejection: " + (e && e.message ? e.message : e))); } };
assert.ifError = (err) => { if (err !== null && err !== undefined) throw err; };
assert.strict = Object.assign(function (...args) { return assert(...args); }, assert, {
  equal: assert.strictEqual,
  notEqual: assert.notStrictEqual,
  deepEqual: assert.deepStrictEqual,
  notDeepEqual: assert.notDeepStrictEqual,
  throws: assert.throws,
  rejects: assert.rejects,
});
export default assert;
export { assert };
export const strict = assert.strict;
export const equal = assert.equal;
export const notEqual = assert.notEqual;
export const strictEqual = assert.strictEqual;
export const notStrictEqual = assert.notStrictEqual;
export const deepEqual = assert.deepEqual;
export const deepStrictEqual = assert.deepStrictEqual;
export const notDeepEqual = assert.notDeepEqual;
export const notDeepStrictEqual = assert.notDeepStrictEqual;
export const throws = assert.throws;
export const doesNotThrow = assert.doesNotThrow;
export const rejects = assert.rejects;
export const doesNotReject = assert.doesNotReject;
export const match = assert.match;
export const doesNotMatch = assert.doesNotMatch;
export const ifError = assert.ifError;
export const ok = assert.ok;
export { fail };
)PIJS";

const char* kNodeConsole = R"PIJS(import { format } from "node:util";
function streamWrite(stream, text) {
  if (stream && typeof stream.write === "function") { stream.write(text + "\n"); return; }
  try { if (globalThis.console && typeof globalThis.console.log === "function") globalThis.console.log(text); } catch (_) {}
}
export class Console {
  constructor(stdout, stderr) {
    let opts = {};
    if (stdout && typeof stdout === "object" && typeof stdout.write !== "function") {
      opts = stdout; stdout = opts.stdout; stderr = opts.stderr;
    }
    this._stdout = stdout; this._stderr = stderr;
    this._timers = new Map(); this._counts = new Map(); this._groups = 0;
    this._ignoreErrors = !!opts.ignoreErrors;
  }
  _write(stderr, args, fallback) {
    const text = format(...args);
    const stream = stderr ? this._stderr : this._stdout;
    if (stream && typeof stream.write === "function") { stream.write(text + "\n"); return; }
    try {
      const fn = globalThis.console && globalThis.console[fallback || (stderr ? "error" : "log")];
      if (typeof fn === "function") fn(text);
    } catch (_) {}
  }
  log(...args) { this._write(false, args, "log"); }
  info(...args) { this._write(false, args, "info"); }
  debug(...args) { this._write(false, args, "debug"); }
  dir(obj, options) { this._write(false, [obj], "log"); }
  warn(...args) { this._write(true, args, "warn"); }
  error(...args) { this._write(true, args, "error"); }
  trace(...args) { this._write(true, args, "error"); }
  assert(value, ...args) { if (!value) { this._write(true, ["Assertion failed" + (args.length ? ": " + format(...args) : "")], "error"); } }
  time(label = "default") { this._timers.set(String(label), performanceNow()); }
  timeLog(label = "default", ...args) {
    const key = String(label); if (!this._timers.has(key)) return;
    const ms = performanceNow() - this._timers.get(key);
    this._write(false, [key + ": " + ms.toFixed(3) + "ms" + (args.length ? " " + format(...args) : "")], "log");
  }
  timeEnd(label = "default") {
    const key = String(label); if (!this._timers.has(key)) return;
    const ms = performanceNow() - this._timers.get(key); this._timers.delete(key);
    this._write(false, [key + ": " + ms.toFixed(3) + "ms"], "log");
  }
  count(label = "default") {
    const key = String(label); const n = (this._counts.get(key) || 0) + 1; this._counts.set(key, n);
    this._write(false, [key + ": " + n], "log");
  }
  countReset(label = "default") { this._counts.delete(String(label)); }
  group(...args) { if (args.length) this._write(false, args, "log"); this._groups++; }
  groupEnd() { if (this._groups > 0) this._groups--; }
  table(data, columns) { this._write(false, [data], "log"); }
}
function performanceNow() { return globalThis.performance && typeof globalThis.performance.now === "function" ? globalThis.performance.now() : Date.now(); }
export const log = (...args) => globalThis.console.log(...args);
export const info = (...args) => globalThis.console.info(...args);
export const debug = (...args) => globalThis.console.debug(...args);
export const warn = (...args) => globalThis.console.warn(...args);
export const error = (...args) => globalThis.console.error(...args);
export const dir = (...args) => globalThis.console.dir(...args);
export const trace = (...args) => globalThis.console.trace(...args);
export const assert = (...args) => globalThis.console.assert(...args);
export const time = (...args) => globalThis.console.time(...args);
export const timeLog = (...args) => globalThis.console.timeLog(...args);
export const timeEnd = (...args) => globalThis.console.timeEnd(...args);
export const count = (...args) => globalThis.console.count(...args);
export const countReset = (...args) => globalThis.console.countReset(...args);
export const group = (...args) => globalThis.console.group(...args);
export const groupEnd = (...args) => globalThis.console.groupEnd(...args);
export const table = (...args) => globalThis.console.table(...args);
export default { Console, log, info, debug, warn, error, dir, trace, assert, time, timeLog, timeEnd, count, countReset, group, groupEnd, table };
)PIJS";

const char* kNodeQuerystring = R"PIJS(export function escape(value) {
  return encodeURIComponent(String(value)).replace(/[!'()*]/g, (c) => "%" + c.charCodeAt(0).toString(16).toUpperCase());
}
export function unescape(value) {
  try { return decodeURIComponent(String(value).replace(/\+/g, " ")); } catch (_) { return String(value); }
}
export const encode = (obj, sep, eq) => stringify(obj, sep, eq);
export const decode = (str, sep, eq) => parse(str, sep, eq);
export function parse(str, sep = "&", eq = "=") {
  const out = {};
  const text = String(str === undefined ? "" : str);
  if (!text) return out;
  for (const pair of text.split(sep)) {
    if (!pair) continue;
    const idx = pair.indexOf(eq);
    const rawKey = idx >= 0 ? pair.slice(0, idx) : pair;
    const rawVal = idx >= 0 ? pair.slice(idx + eq.length) : "";
    const key = unescape(rawKey);
    const value = unescape(rawVal);
    if (Object.prototype.hasOwnProperty.call(out, key)) {
      if (Array.isArray(out[key])) out[key].push(value);
      else out[key] = [out[key], value];
    } else out[key] = value;
  }
  return out;
}
export function stringify(obj, sep = "&", eq = "=") {
  if (!obj || typeof obj !== "object") return "";
  const parts = [];
  for (const key of Object.keys(obj)) {
    const value = obj[key];
    const values = Array.isArray(value) ? value : [value];
    for (const item of values) {
      if (item === undefined || item === null) {
        if (Array.isArray(value)) continue;
        parts.push(escape(key) + eq);
      } else if (typeof item === "object") {
        parts.push(escape(key) + eq);
      } else {
        parts.push(escape(key) + eq + escape(item));
      }
    }
  }
  return parts.join(sep);
}
export default { parse, stringify, escape, unescape, encode, decode };
)PIJS";

const char* kNodeStringDecoder = R"PIJS(import { Buffer } from "node:buffer";
export class StringDecoder {
  constructor(encoding) {
    this.encoding = String(encoding || "utf8").toLowerCase();
    this._pending = new Uint8Array(0);
    this._b64 = new Uint8Array(0);
  }
  write(buffer) {
    const bytes = buffer instanceof Uint8Array ? buffer : Buffer.from(buffer);
    if (this.encoding === "base64" || this.encoding === "base64url") {
      const all = new Uint8Array(this._b64.length + bytes.length);
      all.set(this._b64, 0); all.set(bytes, this._b64.length);
      const usable = all.length - (all.length % 3);
      const out = Buffer.from(all.subarray(0, usable)).toString(this.encoding);
      this._b64 = all.slice(usable);
      return out;
    }
    if (this.encoding === "utf8" || this.encoding === "utf-8") {
      const all = new Uint8Array(this._pending.length + bytes.length);
      all.set(this._pending, 0); all.set(bytes, this._pending.length);
      let valid = all.length;
      for (let back = 1; back <= 3 && back <= all.length; back++) {
        const b = all[all.length - back];
        if ((b & 0xC0) === 0x80) continue;
        const need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
        if (need > back) valid = all.length - back;
        break;
      }
      this._pending = all.slice(valid);
      return Buffer.from(all.subarray(0, valid)).toString("utf8");
    }
    return Buffer.from(bytes).toString(this.encoding);
  }
  end(buffer) {
    let out = buffer !== undefined ? this.write(buffer) : "";
    if (this.encoding === "base64" || this.encoding === "base64url") {
      if (this._b64.length > 0) {
        out += Buffer.from(this._b64).toString(this.encoding);
        this._b64 = new Uint8Array(0);
      }
    } else if (this._pending.length > 0) {
      out += Buffer.from(this._pending).toString(this.encoding === "utf8" || this.encoding === "utf-8" ? "utf8" : this.encoding);
      this._pending = new Uint8Array(0);
    }
    return out;
  }
}
export default { StringDecoder };
)PIJS";

const char* kNodePerfHooks = R"PIJS(const start = Date.now();
const highResNow = () => {
  if (globalThis.performance && typeof globalThis.performance.now === "function") return globalThis.performance.now();
  return Date.now() - start;
};
export class PerformanceObserver {
  constructor(callback) { this._callback = callback; this._observed = []; this._types = []; }
  observe(options) { this._types = options && options.entryTypes ? options.entryTypes.slice() : [options && options.type].filter(Boolean); }
  disconnect() { this._observed = []; }
  takeRecords() { return this._observed.slice(); }
}
export class PerformanceObserverEntryList {
  constructor(entries) { this._entries = entries || []; }
  getEntries() { return this._entries.slice(); }
  getEntriesByName(name) { return this._entries.filter((e) => e.name === name); }
  getEntriesByType(type) { return this._entries.filter((e) => e.entryType === type); }
}
const entries = [];
export const performance = {
  timeOrigin: Date.now(),
  now() { return highResNow(); },
  mark(name, options) { const entry = { name: String(name), entryType: "mark", startTime: this.now(), duration: 0, detail: options && options.detail }; entries.push(entry); return entry; },
  measure(name, startOrOptions, endMark) {
    let startTime = 0, endTime = this.now();
    if (typeof startOrOptions === "string") startTime = findMark(startOrOptions) || 0;
    else if (startOrOptions && typeof startOrOptions === "object") {
      if (typeof startOrOptions.start === "number") startTime = startOrOptions.start;
      else if (typeof startOrOptions.start === "string") startTime = findMark(startOrOptions.start) || 0;
      if (typeof startOrOptions.end === "number") endTime = startOrOptions.end;
      else if (typeof startOrOptions.end === "string") endTime = findMark(startOrOptions.end) || this.now();
    }
    if (typeof endMark === "string") { const t = findMark(endMark); if (t !== undefined) endTime = t; }
    const entry = { name: String(name), entryType: "measure", startTime, duration: endTime - startTime };
    entries.push(entry);
    return entry;
  },
  getEntries() { return entries.slice(); },
  getEntriesByName(name) { return entries.filter((e) => e.name === name); },
  getEntriesByType(type) { return entries.filter((e) => e.entryType === type); },
  clearMarks(name) { filterEntries("mark", name); },
  clearMeasures(name) { filterEntries("measure", name); },
  clearResourceTimings() {},
  setResourceTimingBufferSize() {},
  toJSON() { return { timeOrigin: this.timeOrigin }; },
};
function findMark(name) { for (let i = entries.length - 1; i >= 0; i--) if (entries[i].entryType === "mark" && entries[i].name === name) return entries[i].startTime; return undefined; }
function filterEntries(type, name) { for (let i = entries.length - 1; i >= 0; i--) if (entries[i].entryType === type && (name === undefined || entries[i].name === name)) entries.splice(i, 1); }
const kEmptyMin = Number.MAX_SAFE_INTEGER;
function bucket(value) {
  if (value < 1000) return value;
  const scale = 10 ** (Math.floor(Math.log10(value)) - 2);
  return Math.round(value / scale) * scale;
}
export class Histogram {
  constructor() {
    this._counts = new Map(); this._count = 0; this._min = kEmptyMin; this._max = 0;
    this._sum = 0; this._squares = 0; this._exceeds = 0; this._last = undefined;
  }
  get count() { return this._count; }
  get countBigInt() { return BigInt(this._count); }
  get min() { return this._count === 0 ? 0 : this._min; }
  get minBigInt() { return BigInt(this.min); }
  get max() { return this._max; }
  get maxBigInt() { return BigInt(this._max); }
  get mean() { return this._count === 0 ? NaN : this._sum / this._count; }
  get stddev() {
    if (this._count === 0) return NaN;
    const mean = this._sum / this._count;
    return Math.sqrt(Math.max(0, this._squares / this._count - mean * mean));
  }
  get exceeds() { return this._exceeds; }
  get exceedsBigInt() { return BigInt(this._exceeds); }
  percentile(percentile) {
    if (typeof percentile !== "number" || !Number.isFinite(percentile)) throw new TypeError("percentile must be a number");
    if (!(percentile > 0 && percentile <= 100)) throw new RangeError("percentile must be > 0 && <= 100");
    if (this._count === 0) return 0;
    const target = Math.max(1, Math.ceil((percentile / 100) * this._count));
    if (target >= this._count) return this._max;
    let seen = 0;
    for (const value of [...this._counts.keys()].sort((a, b) => a - b)) {
      seen += this._counts.get(value);
      if (seen >= target) return Math.min(Math.max(value, this._min), this._max);
    }
    return this._max;
  }
  percentileBigInt(percentile) { return BigInt(this.percentile(percentile)); }
  get percentiles() {
    const result = new Map();
    if (this._count === 0) { result.set(100, 0); return result; }
    result.set(0, this._min);
    for (let step = 50; ; step /= 2) {
      const p = 100 - step; const value = this.percentile(p);
      result.set(p, value);
      if (value >= this._max || step < 1e-6) break;
    }
    return result.set(100, this._max);
  }
  get percentilesBigInt() { return new Map([...this.percentiles].map(([k, v]) => [k, BigInt(v)])); }
  reset() { this._counts.clear(); this._count = this._max = this._sum = this._squares = this._exceeds = 0; this._min = kEmptyMin; this._last = undefined; }
  toJSON() { return { count: this.count, min: this.min, max: this.max, mean: this.mean, exceeds: this.exceeds, stddev: this.stddev, percentiles: Object.fromEntries(this.percentiles) }; }
  _record(value) {
    const key = bucket(value);
    this._counts.set(key, (this._counts.get(key) || 0) + 1);
    this._count++; this._sum += value; this._squares += value * value;
    if (value < this._min) this._min = value;
    if (value > this._max) this._max = value;
  }
  _entries() { return this._counts; }
}
export class RecordableHistogram extends Histogram {
  record(value) {
    if (typeof value === "bigint") value = Number(value);
    else if (typeof value !== "number") throw new TypeError("val must be a number or bigint");
    if (!Number.isInteger(value) || value < 1 || value > Number.MAX_SAFE_INTEGER) throw new RangeError("val must be >= 1 && <= MAX_SAFE_INTEGER");
    this._record(value);
  }
  recordDelta() {
    const now = BigInt(Math.round(highResNow() * 1e6));
    const delta = this._last === undefined ? undefined : Number(now - this._last);
    this._last = now;
    if (delta !== undefined) this._record(Math.max(1, delta));
  }
  add(other) {
    if (!(other instanceof RecordableHistogram)) throw new TypeError("other must be a RecordableHistogram");
    for (const [value, count] of other._entries()) for (let i = 0; i < count; i++) this._record(value);
  }
}
export class IntervalHistogram extends Histogram {
  constructor(resolution) { super(); this._resolution = resolution; this._timer = null; this._expected = 0; }
  enable() {
    if (this._timer) return false;
    this._expected = highResNow() + this._resolution;
    this._timer = setInterval(() => {
      const now = highResNow();
      this._record(Math.max(1, Math.round((now - this._expected + this._resolution) * 1e6)));
      this._expected = now + this._resolution;
    }, this._resolution);
    if (this._timer && typeof this._timer.unref === "function") this._timer.unref();
    return true;
  }
  disable() { if (!this._timer) return false; clearInterval(this._timer); this._timer = null; return true; }
  [Symbol.dispose]() { this.disable(); }
}
export function createHistogram(options = {}) {
  if (options === null || typeof options !== "object") throw new TypeError("options must be an object");
  const { figures = 3 } = options;
  if (!Number.isInteger(figures) || figures < 1 || figures > 5) throw new RangeError("options.figures must be between 1 and 5");
  return new RecordableHistogram();
}
export function monitorEventLoopDelay(options = {}) {
  if (options === null || typeof options !== "object") throw new TypeError("options must be an object");
  const resolution = options.resolution === undefined ? 10 : options.resolution;
  if (!Number.isInteger(resolution) || resolution < 1) throw new RangeError("options.resolution must be >= 1");
  return new IntervalHistogram(resolution);
}
export const constants = {
  NODE_PERFORMANCE_GC_MINOR: 1, NODE_PERFORMANCE_GC_MAJOR: 4, NODE_PERFORMANCE_GC_INCREMENTAL: 8,
  NODE_PERFORMANCE_GC_WEAKCB: 16, NODE_PERFORMANCE_GC_FLAGS_NO: 0, NODE_PERFORMANCE_GC_FLAGS_CONSTRUCT_RETAINED: 1,
  NODE_PERFORMANCE_GC_FLAGS_FORCED: 2, NODE_PERFORMANCE_GC_FLAGS_SYNCHRONOUS_PHANTOM_PROCESSING: 4,
  NODE_PERFORMANCE_GC_FLAGS_ALL_AVAILABLE_GARBAGE: 8, NODE_PERFORMANCE_GC_FLAGS_ALL_EXTERNAL_MEMORY: 16,
};
export default { performance, PerformanceObserver, PerformanceObserverEntryList, Histogram, RecordableHistogram, IntervalHistogram, createHistogram, monitorEventLoopDelay, constants };
)PIJS";

const char* kNodeZlib = R"PIJS(import { Buffer } from "node:buffer";
import { Transform } from "node:stream";
function transform(op, data) {
  const input = Buffer.isBuffer(data) ? data : Buffer.from(data);
  const result = piHost.call("ext.sync", "node.zlib.sync", { op, dataBase64: input.toString("base64") });
  if (!result || typeof result.dataBase64 !== "string") throw new Error("zlib " + op + " failed");
  return Buffer.from(result.dataBase64, "base64");
}
function resultOf(op, data, options) {
  const out = transform(op, data);
  if (options && typeof options === "object" && options.encoding && options.encoding !== "buffer") return out.toString(options.encoding);
  return out;
}
function callbackOp(op, data, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  queueMicrotask(() => {
    try { callback(null, resultOf(op, data, options)); } catch (err) { callback(err); }
  });
}
export function gzipSync(data, options) { return resultOf("gzip", data, options); }
export function gunzipSync(data, options) { return resultOf("gunzip", data, options); }
export function deflateSync(data, options) { return resultOf("deflate", data, options); }
export function inflateSync(data, options) { return resultOf("inflate", data, options); }
export function deflateRawSync(data, options) { return resultOf("deflateRaw", data, options); }
export function inflateRawSync(data, options) { return resultOf("inflateRaw", data, options); }
export function unzipSync(data, options) { return resultOf("unzip", data, options); }
export function gzip(data, options, callback) { return callbackOp("gzip", data, options, callback); }
export function gunzip(data, options, callback) { return callbackOp("gunzip", data, options, callback); }
export function deflate(data, options, callback) { return callbackOp("deflate", data, options, callback); }
export function inflate(data, options, callback) { return callbackOp("inflate", data, options, callback); }
export function deflateRaw(data, options, callback) { return callbackOp("deflateRaw", data, options, callback); }
export function inflateRaw(data, options, callback) { return callbackOp("inflateRaw", data, options, callback); }
export function unzip(data, options, callback) { return callbackOp("unzip", data, options, callback); }
function createStream(op, options) {
  const chunks = [];
  let written = 0;
  const stream = new Transform({
    transform(chunk, encoding, cb) {
      const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk, encoding);
      chunks.push(buf);
      written += buf.length;
      cb();
    },
    flush(cb) {
      try { cb(null, resultOf(op, Buffer.concat(chunks), options)); }
      catch (err) { cb(err); }
    },
  });
  Object.defineProperty(stream, "bytesWritten", { get() { return written; } });
  return stream;
}
export function createGzip(options) { return createStream("gzip", options); }
export function createGunzip(options) { return createStream("gunzip", options); }
export function createDeflate(options) { return createStream("deflate", options); }
export function createInflate(options) { return createStream("inflate", options); }
export function createDeflateRaw(options) { return createStream("deflateRaw", options); }
export function createInflateRaw(options) { return createStream("inflateRaw", options); }
export function createUnzip(options) { return createStream("unzip", options); }
let crcTable = null;
export function crc32(data, value) {
  const buf = Buffer.isBuffer(data) ? data : Buffer.from(data);
  if (!crcTable) {
    crcTable = new Uint32Array(256);
    for (let i = 0; i < 256; i++) {
      let c = i;
      for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
      crcTable[i] = c >>> 0;
    }
  }
  let crc = (Number(value) || 0) ^ 0xffffffff;
  for (let i = 0; i < buf.length; i++) crc = crcTable[(crc ^ buf[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}
export const constants = { Z_NO_FLUSH: 0, Z_PARTIAL_FLUSH: 1, Z_SYNC_FLUSH: 2, Z_FULL_FLUSH: 3, Z_FINISH: 4, Z_BLOCK: 5, Z_TREES: 6, Z_DEFAULT_COMPRESSION: -1, Z_BEST_SPEED: 1, Z_BEST_COMPRESSION: 9, Z_OK: 0, Z_STREAM_END: 1, Z_ERRNO: -1, Z_STREAM_ERROR: -2, Z_DATA_ERROR: -3, Z_BUF_ERROR: -5 };
export default { gzipSync, gunzipSync, deflateSync, inflateSync, deflateRawSync, inflateRawSync, unzipSync, gzip, gunzip, deflate, inflate, deflateRaw, inflateRaw, unzip, createGzip, createGunzip, createDeflate, createInflate, createDeflateRaw, createInflateRaw, createUnzip, crc32, constants };
)PIJS";

const char* kNodeStream = R"PIJS(import { EventEmitter } from "node:events";
import { Buffer } from "node:buffer";
import { ReadableStream as WebReadableStream, WritableStream as WebWritableStream } from "node:stream/web";
function toChunk(chunk, encoding) {
  if (chunk instanceof Uint8Array) return chunk;
  if (typeof chunk === "string") return Buffer.from(chunk, encoding);
  return Buffer.from(String(chunk));
}
export class Readable extends EventEmitter {
  constructor(options) {
    super();
    this.options = options || {};
    this.readable = true;
    this.readableEnded = false;
    this.destroyed = false;
    this._buffer = [];
    this._ended = false;
    this._paused = false;
    this._encoding = null;
  }
  setEncoding(encoding) { this._encoding = encoding || "utf8"; return this; }
  _convertChunk(chunk) {
    if (this._encoding && chunk instanceof Uint8Array) return Buffer.from(chunk).toString(this._encoding);
    return chunk;
  }
  push(chunk) {
    if (chunk === null) { this._ended = true; this._flush(); return false; }
    const buf = toChunk(chunk);
    this._buffer.push(this._convertChunk(buf));
    this._flush();
    return true;
  }
  _flush() {
    while (!this._paused && this._buffer.length > 0 && this.listenerCount("data") > 0) {
      const chunk = this._buffer.shift();
      this.emit("data", chunk);
    }
    if (this._ended && this._buffer.length === 0 && !this.readableEnded) {
      this.readableEnded = true;
      this.emit("end");
      this.emit("close");
    }
  }
  on(event, fn) {
    super.on(event, fn);
    if (event === "data" || event === "readable") queueMicrotask(() => this._flush());
    return this;
  }
  read() {
    const chunk = this._buffer.shift();
    if (chunk === undefined) { if (this._ended && !this.readableEnded) { this.readableEnded = true; this.emit("end"); } return null; }
    return chunk;
  }
  pause() { this._paused = true; return this; }
  resume() { this._paused = false; this._flush(); return this; }
  isPaused() { return this._paused; }
  pipe(destination, options) {
    this.on("data", (chunk) => destination.write(chunk));
    this.on("end", () => { if (!options || options.end !== false) destination.end(); });
    return destination;
  }
  unpipe() { return this; }
  destroy(error) { this.destroyed = true; this.readable = false; if (error) this.emit("error", error); else this.emit("close"); return this; }
  [Symbol.asyncIterator]() {
    const queue = [];
    const waiters = [];
    let ended = false;
    let error = null;
    const push = (value) => { if (waiters.length) waiters.shift()({ value, done: false }); else queue.push(value); };
    this.on("data", (chunk) => push(chunk));
    this.on("end", () => { ended = true; while (waiters.length) waiters.shift()({ value: undefined, done: true }); });
    this.on("error", (err) => { error = err; while (waiters.length) waiters.shift()(Promise.reject(err)); });
    return {
      next() {
        if (queue.length) return Promise.resolve({ value: queue.shift(), done: false });
        if (error) return Promise.reject(error);
        if (ended) return Promise.resolve({ value: undefined, done: true });
        return new Promise((resolve) => waiters.push(resolve));
      },
      return() { ended = true; return Promise.resolve({ value: undefined, done: true }); },
    };
  }
  static from(iterable, options) {
    const readable = new Readable(options);
    queueMicrotask(async () => {
      try {
        if (typeof iterable === "string" || iterable instanceof Uint8Array) {
          readable.push(iterable);
        } else if (iterable && typeof iterable[Symbol.asyncIterator] === "function") {
          for await (const item of iterable) readable.push(item);
        } else if (iterable && typeof iterable[Symbol.iterator] === "function") {
          for (const item of iterable) readable.push(item);
        } else if (iterable && typeof iterable.on === "function") {
          iterable.on("data", (chunk) => readable.push(chunk));
          iterable.on("end", () => readable.push(null));
          return;
        }
        readable.push(null);
      } catch (err) { readable.destroy(err); }
    });
    return readable;
  }
}
export class Writable extends EventEmitter {
  constructor(options) { super(); this.options = options || {}; this.writable = true; this.writableEnded = false; this.destroyed = false; this._pending = []; }
  write(chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    const buf = toChunk(chunk, encoding);
    const done = (err) => { if (callback) callback(err); };
    if (this._write && this.options && this.options.write) {
      try { this._write(buf, encoding || "utf8", done); } catch (e) { done(e); this.emit("error", e); }
    } else if (typeof this.options.write === "function") {
      try { this.options.write(buf, encoding || "utf8", done); } catch (e) { done(e); this.emit("error", e); }
    }
    this.emit("write", buf);
    if (!this._write && !(this.options && this.options.write)) done();
    return true;
  }
  end(chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, encoding);
    this.writableEnded = true;
    this.writable = false;
    this.emit("finish");
    this.emit("close");
    if (callback) queueMicrotask(callback);
    return this;
  }
  destroy(error) { this.destroyed = true; this.writable = false; if (error) this.emit("error", error); else this.emit("close"); return this; }
  on(event, fn) { super.on(event, fn); return this; }
}
export class Duplex extends Readable {
  constructor(options) {
    super(options);
    this.writable = true;
    this.writableEnded = false;
    if (options && typeof options.write === "function") this._write = options.write;
    if (options && typeof options.read === "function") this._read = options.read;
  }
  write(chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    const buf = toChunk(chunk, encoding);
    this.emit("write", buf);
    if (callback) queueMicrotask(() => callback(null));
    return true;
  }
  end(chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, encoding);
    this.writableEnded = true;
    this.writable = false;
    this.emit("finish");
    this.push(null);
    if (callback) queueMicrotask(callback);
    return this;
  }
}
export class Transform extends Duplex {
  constructor(options) {
    super(options);
    this._transformFn = options && typeof options.transform === "function" ? options.transform : null;
    this._flushFn = options && typeof options.flush === "function" ? options.flush : null;
  }
  _write(chunk, encoding, callback) {
    if (!this._transformFn) { this.push(chunk); callback(); return; }
    try {
      this._transformFn(chunk, encoding, (err, data) => { if (err) callback(err); else { if (data !== undefined && data !== null) this.push(data); callback(); } });
    } catch (err) { callback(err); }
  }
  write(chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    const buf = toChunk(chunk, encoding);
    if (this._transformFn) {
      try { this._transformFn(buf, encoding || "utf8", (err, data) => { if (err) this.emit("error", err); else if (data !== undefined && data !== null) this.push(data); if (callback) callback(err || null); }); }
      catch (err) { this.emit("error", err); if (callback) callback(err); }
    } else { this.push(buf); if (callback) queueMicrotask(() => callback(null)); }
    return true;
  }
  end(chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, encoding);
    const finish = (err) => {
      if (err) { this.emit("error", err); if (callback) callback(err); return; }
      this.writableEnded = true;
      this.writable = false;
      this.push(null);
      this.emit("finish");
      if (callback) queueMicrotask(() => callback(null));
    };
    if (this._flushFn) {
      try { this._flushFn((err, data) => { if (err) return finish(err); if (data !== undefined && data !== null) this.push(data); finish(null); }); }
      catch (err) { finish(err); }
    } else finish(null);
    return this;
  }
}
export class PassThrough extends Transform {
  constructor(options) { super(options); this._transformFn = (chunk, encoding, cb) => cb(null, chunk); }
}
export function finished(stream, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  return new Promise((resolve, reject) => {
    let done = false;
    const cleanup = () => { done = true; stream.removeListener("end", onEnd); stream.removeListener("finish", onEnd); stream.removeListener("error", onError); stream.removeListener("close", onEnd); };
    const onEnd = () => { if (done) return; cleanup(); if (callback) callback(null); resolve(); };
    const onError = (err) => { if (done) return; cleanup(); if (callback) callback(err); reject(err); };
    stream.on("end", onEnd); stream.on("finish", onEnd); stream.on("error", onError); stream.on("close", onEnd);
  });
}
export function pipeline(...args) {
  const callback = typeof args[args.length - 1] === "function" ? args.pop() : null;
  const streams = args.flat();
  for (let i = 0; i + 1 < streams.length; i++) streams[i].pipe(streams[i + 1]);
  const last = streams[streams.length - 1];
  const promise = new Promise((resolve, reject) => {
    const onError = (err) => { reject(err); if (callback) callback(err); };
    const onEnd = () => { resolve(); if (callback) callback(null); };
    if (last) { last.on("error", onError); last.on("finish", onEnd); last.on("end", onEnd); }
    else onEnd();
  });
  if (callback) { promise.catch(() => {}); return last; }
  return promise;
}
function abortError(signal) {
  const err = new Error("The operation was aborted");
  err.name = "AbortError";
  err.code = "ABORT_ERR";
  if (signal && signal.reason !== undefined) err.cause = signal.reason;
  return err;
}
export function addAbortSignal(signal, stream) {
  if (!signal) return stream;
  const onAbort = () => {
    const err = abortError(signal);
    if (typeof stream.destroy === "function") stream.destroy(err);
    else if (typeof stream.emit === "function") stream.emit("error", err);
  };
  if (signal.aborted) { queueMicrotask(onAbort); return stream; }
  signal.addEventListener("abort", onAbort, { once: true });
  if (typeof stream.on === "function") stream.on("close", () => { try { signal.removeEventListener("abort", onAbort); } catch (_) {} });
  return stream;
}
export const addAbortSignalNoValidate = addAbortSignal;
Readable.fromWeb = function (webStream, options) {
  const readable = new Readable(options);
  const reader = typeof webStream.getReader === "function" ? webStream.getReader() : null;
  if (!reader) {
    queueMicrotask(() => readable.destroy(new TypeError("Readable.fromWeb requires a readable web stream")));
    return readable;
  }
  queueMicrotask(async () => {
    try {
      for (;;) {
        const { value, done } = await reader.read();
        if (done) break;
        if (value !== undefined) readable.push(value);
      }
      readable.push(null);
    } catch (err) { readable.destroy(err); }
  });
  return readable;
};
Readable.prototype.toWeb = function () {
  const readable = this;
  return new WebReadableStream({
    async start(controller) {
      try {
        for await (const chunk of readable) controller.enqueue(chunk);
        controller.close();
      } catch (err) { controller.error(err); }
    },
  });
};
Writable.fromWeb = function (webStream, options) {
  const writer = typeof webStream.getWriter === "function" ? webStream.getWriter() : null;
  const writable = new Writable(options || {});
  writable.write = function (chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (!writer) { if (callback) callback(new TypeError("Writable.fromWeb requires a writable web stream")); return false; }
    const promise = writer.write(toChunk(chunk, encoding));
    if (callback) promise.then(() => callback(null), callback);
    return true;
  };
  writable.end = function (chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null && writer) writer.write(toChunk(chunk, encoding));
    const promise = writer ? writer.close() : Promise.resolve();
    promise.then(() => { writable.writableEnded = true; writable.writable = false; writable.emit("finish"); if (callback) callback(null); }, (err) => { writable.emit("error", err); if (callback) callback(err); });
    return writable;
  };
  return writable;
};
Writable.prototype.toWeb = function () {
  const writable = this;
  return new WebWritableStream({
    write(chunk) { return new Promise((resolve, reject) => writable.write(chunk, (err) => err ? reject(err) : resolve())); },
    close() { return new Promise((resolve, reject) => writable.end((err) => err ? reject(err) : resolve())); },
    abort(reason) { if (typeof writable.destroy === "function") writable.destroy(reason); },
  });
};
Duplex.fromWeb = function (webStream, options) {
  const readable = Readable.fromWeb(webStream.readable || webStream, options);
  const writable = Writable.fromWeb(webStream.writable || webStream, options);
  const duplex = new Duplex(options || {});
  readable.on("data", (chunk) => duplex.push(chunk));
  readable.on("end", () => duplex.push(null));
  readable.on("error", (err) => duplex.destroy(err));
  duplex.write = writable.write.bind(writable);
  duplex.end = function (chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) writerSafeWrite(writable, chunk, encoding);
    writable.end(callback);
    duplex.push(null);
    return duplex;
  };
  return duplex;
};
function writerSafeWrite(writable, chunk, encoding) { try { writable.write(chunk, encoding); } catch (_) {} }
Duplex.toWeb = function () {
  return { readable: Readable.prototype.toWeb.call(this), writable: Writable.prototype.toWeb.call(this) };
};
class PairSide extends Duplex {
  constructor(options) { super(options || {}); this._peer = null; this._peerEnded = false; }
  write(chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    const buf = toChunk(chunk, encoding);
    if (this._peer && !this._peer.destroyed) this._peer.push(buf);
    if (callback) queueMicrotask(() => callback(null));
    return true;
  }
  end(chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, encoding);
    if (this._peer && !this._peer.destroyed) this._peer.push(null);
    this.writableEnded = true; this.writable = false;
    this.emit("finish");
    if (callback) queueMicrotask(() => callback(null));
    return this;
  }
  destroy(error) {
    if (this._peer && !this._peer.destroyed && this._peer !== this) this._peer.destroy(error);
    return super.destroy(error);
  }
}
export function duplexPair(options) {
  const a = new PairSide(options);
  const b = new PairSide(options);
  a._peer = b; b._peer = a;
  return [a, b];
}
export function compose(...streams) {
  if (streams.length === 0) throw new TypeError("stream.compose requires at least one stream");
  if (streams.length === 1) return streams[0];
  const first = streams[0];
  const last = streams[streams.length - 1];
  const out = new Duplex();
  for (let i = 0; i + 1 < streams.length; i++) streams[i].pipe(streams[i + 1]);
  out.write = function (chunk, encoding, callback) {
    if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    const ok = first.write(toChunk(chunk, encoding));
    if (callback) queueMicrotask(() => callback(null));
    return ok;
  };
  out.end = function (chunk, encoding, callback) {
    if (typeof chunk === "function") { callback = chunk; chunk = undefined; encoding = undefined; }
    else if (typeof encoding === "function") { callback = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) first.write(toChunk(chunk, encoding));
    first.end(callback);
    return out;
  };
  last.on("data", (chunk) => out.push(chunk));
  last.on("end", () => out.push(null));
  last.on("error", (err) => out.destroy(err));
  return out;
}
export default { Readable, Writable, Duplex, Transform, PassThrough, finished, pipeline, addAbortSignal, addAbortSignalNoValidate, duplexPair, compose };
)PIJS";

const char* kNodeStreamConsumers = R"PIJS(import { Buffer } from "node:buffer";
async function collect(stream) {
  return await new Promise((resolve, reject) => {
    const chunks = [];
    let done = false;
    stream.on("data", (chunk) => chunks.push(Buffer.from(chunk)));
    stream.on("end", () => { if (!done) { done = true; resolve(Buffer.concat(chunks)); } });
    stream.on("close", () => { if (!done && stream.readableEnded) { done = true; resolve(Buffer.concat(chunks)); } });
    stream.on("error", (err) => { if (!done) { done = true; reject(err); } });
  });
}
export async function text(stream) { return (await collect(stream)).toString("utf8"); }
export async function buffer(stream) { return await collect(stream); }
export async function json(stream) { return JSON.parse(await text(stream)); }
export default { text, buffer, json };
)PIJS";

const char* kNodeStreamWeb = R"PIJS(export class ReadableStream {
  constructor(source) {
    this._queue = [];
    this._waiters = [];
    this._closed = false;
    this._errored = null;
    this._controller = {
      enqueue: (chunk) => this._enqueue(chunk),
      close: () => this._close(),
      error: (err) => this._error(err),
    };
    if (source && typeof source.start === "function") {
      try { source.start(this._controller); } catch (err) { this._error(err); }
    }
  }
  _enqueue(chunk) {
    if (this._waiters.length) this._waiters.shift()({ value: chunk, done: false });
    else this._queue.push(chunk);
  }
  _close() {
    this._closed = true;
    while (this._waiters.length) this._waiters.shift()({ value: undefined, done: true });
  }
  _error(err) {
    this._errored = err;
    while (this._waiters.length) this._waiters.shift()(Promise.reject(err));
  }
  getReader() {
    return {
      read: () => {
        if (this._queue.length) return Promise.resolve({ value: this._queue.shift(), done: false });
        if (this._errored) return Promise.reject(this._errored);
        if (this._closed) return Promise.resolve({ value: undefined, done: true });
        return new Promise((resolve) => this._waiters.push(resolve));
      },
      releaseLock: () => {},
      cancel: async () => { this._close(); },
    };
  }
  [Symbol.asyncIterator]() {
    const reader = this.getReader();
    return { next: () => reader.read(), return: async () => ({ value: undefined, done: true }) };
  }
  static from(iterable) {
    return new ReadableStream({
      async start(controller) {
        try {
          for await (const chunk of iterable) controller.enqueue(chunk);
          controller.close();
        } catch (err) { controller.error(err); }
      },
    });
  }
}
export class WritableStream {
  constructor(sink) {
    this._sink = sink || {};
    this._closed = false;
    this._controller = { error: (err) => { if (this._sink.abort) this._sink.abort(err); } };
  }
  getWriter() {
    return {
      write: async (chunk) => { if (this._sink.write) await this._sink.write(chunk, this._controller); },
      close: async () => { this._closed = true; if (this._sink.close) await this._sink.close(); },
      abort: async (reason) => { if (this._sink.abort) await this._sink.abort(reason); },
      releaseLock: () => {},
    };
  }
  async abort(reason) { if (this._sink.abort) await this._sink.abort(reason); }
  async close() { this._closed = true; if (this._sink.close) await this._sink.close(); }
}
export class TransformStream {
  constructor(transformer) {
    this._transformer = transformer || {};
    this.readable = new ReadableStream();
    this.writable = new WritableStream({
      write: async (chunk, controller) => {
        if (this._transformer.transform) {
          await this._transformer.transform(chunk, { enqueue: (c) => this.readable._enqueue(c), error: (e) => this.readable._error(e), terminate: () => {} });
        } else this.readable._enqueue(chunk);
      },
      close: async () => { if (this._transformer.flush) await this._transformer.flush({ enqueue: (c) => this.readable._enqueue(c) }); this.readable._close(); },
      abort: async (err) => { this.readable._error(err); },
    });
  }
}
if (!globalThis.ReadableStream) globalThis.ReadableStream = ReadableStream;
if (!globalThis.WritableStream) globalThis.WritableStream = WritableStream;
if (!globalThis.TransformStream) globalThis.TransformStream = TransformStream;
export default { ReadableStream, WritableStream, TransformStream };
)PIJS";

const char* kNodeTimersPromises = R"PIJS(export function setTimeout(delay, value, options) {
  return new Promise((resolve, reject) => {
    const id = globalThis.setTimeout(() => resolve(value), Number(delay) || 0);
    const signal = options && options.signal;
    if (signal) {
      if (signal.aborted) { globalThis.clearTimeout(id); reject(signal.reason || new Error("AbortError")); return; }
      signal.addEventListener("abort", () => { globalThis.clearTimeout(id); reject(signal.reason || new Error("AbortError")); }, { once: true });
    }
  });
}
export function setImmediate(value, options) { return setTimeout(0, value, options); }
export async function* setInterval(delay, value, options) {
  const signal = options && options.signal;
  for (;;) {
    if (signal && signal.aborted) throw (signal.reason || new Error("AbortError"));
    await setTimeout(delay, undefined, options);
    yield value;
  }
}
export function scheduler() {}
export default { setTimeout, setImmediate, setInterval };
)PIJS";

const char* kNodeConstants = R"PIJS(export const ENOENT = 2;
export const EACCES = 13;
export const EEXIST = 17;
export const EISDIR = 21;
export const ENOTDIR = 20;
export const EINVAL = 22;
export const EMFILE = 24;
export const ENOSPC = 28;
export const EPIPE = 32;
export const EBUSY = 16;
export const EPERM = 1;
export const EAGAIN = 11;
export const O_RDONLY = 0;
export const O_WRONLY = 1;
export const O_RDWR = 2;
export const O_CREAT = 64;
export const O_TRUNC = 512;
export const O_APPEND = 1024;
export const S_IFMT = 61440;
export const S_IFREG = 32768;
export const S_IFDIR = 16384;
export const S_IFLNK = 40960;
export default { ENOENT, EACCES, EEXIST, EISDIR, ENOTDIR, EINVAL, EMFILE, ENOSPC, EPIPE, EBUSY, EPERM, EAGAIN, O_RDONLY, O_WRONLY, O_RDWR, O_CREAT, O_TRUNC, O_APPEND };
)PIJS";

const char* kNodeTest = R"PIJS(import assert from "node:assert";
const testQueue = [];
const testEvents = [];
const globalHooks = { before: [], after: [], beforeEach: [], afterEach: [] };
function emit(type, data) { testEvents.push({ type, data: data || {} }); }
function makeTestContext(name, parent, options) {
  const fullName = parent ? parent + " > " + name : name;
  const ctx = {
    name: String(name), fullName, options: options || {},
    assert: Object.assign((value, message) => assert.ok(value, message), assert),
    diagnostic(message) { emit("test:diagnostic", { name: fullName, message: String(message) }); },
    plan(count) { ctx._planned = count; },
    skip(message) { ctx._skipped = true; ctx._skipMessage = message; },
    todo(message) { ctx._todo = true; ctx._todoMessage = message; },
    mock,
    test(childName, childOptions, childFn) { return test(parent ? fullName + " > " + childName : childName, childOptions, childFn); },
  };
  return ctx;
}
function test(name, options, fn) {
  if (typeof options === "function") { fn = options; options = {}; }
  const opts = options || {};
  const fullName = opts._parent ? opts._parent + " > " + String(name) : String(name);
  const run = (async () => {
    if (opts.skip) {
      emit("test:pass", { name: fullName, skip: true, nesting: 0 });
      return;
    }
    const ctx = makeTestContext(String(name), opts._parent, opts);
    try {
      for (const hook of globalHooks.beforeEach) await hook(ctx);
      for (const hook of (opts._beforeEach || [])) await hook(ctx);
      if (typeof fn === "function") await fn(ctx);
      for (const hook of (opts._afterEach || []).slice().reverse()) await hook(ctx);
      for (const hook of globalHooks.afterEach.slice().reverse()) await hook(ctx);
      emit("test:pass", { name: fullName, nesting: 0 });
    } catch (err) {
      for (const hook of globalHooks.afterEach.slice().reverse()) { try { await hook(ctx); } catch (_) {} }
      emit("test:fail", { name: fullName, nesting: 0, details: { error: err } });
    }
  })();
  testQueue.push(run);
  return run;
}
function describe(name, options, fn) {
  if (typeof options === "function") { fn = options; options = {}; }
  const suite = { name: String(name), tests: [], suites: [], before: [], after: [], beforeEach: [], afterEach: [] };
  const prev = currentSuite;
  currentSuite = suite;
  try { if (typeof fn === "function") fn(); } finally { currentSuite = prev; }
  for (const hook of suite.before) globalHooks.before.push(hook);
  for (const hook of suite.after) globalHooks.after.push(hook);
  for (const hook of suite.beforeEach) globalHooks.beforeEach.push(hook);
  for (const hook of suite.afterEach) globalHooks.afterEach.push(hook);
  return suite;
}
let currentSuite = null;
const it = test;
const suite = describe;
function before(fn) { if (currentSuite) currentSuite.before.push(fn); else globalHooks.before.push(fn); }
function after(fn) { if (currentSuite) currentSuite.after.push(fn); else globalHooks.after.push(fn); }
function beforeEach(fn) { if (currentSuite) currentSuite.beforeEach.push(fn); else globalHooks.beforeEach.push(fn); }
function afterEach(fn) { if (currentSuite) currentSuite.afterEach.push(fn); else globalHooks.afterEach.push(fn); }
function createMockFn(impl) {
  let implementation = impl;
  const calls = [];
  const fn = function (...args) {
    const entry = { arguments: args, this: this, error: undefined };
    calls.push(entry);
    try { const value = implementation ? implementation.apply(this, args) : undefined; entry.result = value; return value; }
    catch (err) { entry.error = err; throw err; }
  };
  fn.mock = {
    calls,
    callCount() { return calls.length; },
    resetCalls() { calls.length = 0; },
    restore() {},
    implementation: (next) => { implementation = next; return fn; },
    mocked: true,
  };
  return fn;
}
const restoreStack = [];
const timers = {
  enable() {}, disable() {}, tick() {}, runAll() {}, setTime() {},
};
const mock = {
  fn: createMockFn,
  method(object, methodName, implementation) {
    const original = object[methodName];
    const wrapped = createMockFn(implementation || (typeof original === "function" ? original : undefined));
    object[methodName] = wrapped;
    restoreStack.push(() => { object[methodName] = original; });
    return wrapped;
  },
  reset() { for (const fn of restoreStack.slice()) { try { fn(); } catch (_) {} } restoreStack.length = 0; },
  restoreAll() { for (const fn of restoreStack.splice(0)) { try { fn(); } catch (_) {} } },
  timers,
};
function run(options = {}) {
  const snapshot = Promise.all(testQueue.slice()).then(() => testEvents.slice());
  return {
    completed: snapshot.then(() => undefined),
    async *[Symbol.asyncIterator]() {
      const events = await snapshot;
      for (const event of events) yield event;
    },
  };
}
const defaultExport = test;
defaultExport.test = test;
defaultExport.it = it;
defaultExport.describe = describe;
defaultExport.suite = suite;
defaultExport.before = before;
defaultExport.after = after;
defaultExport.beforeEach = beforeEach;
defaultExport.afterEach = afterEach;
defaultExport.mock = mock;
defaultExport.run = run;
export { test, it, describe, suite, before, after, beforeEach, afterEach, mock, run };
export default defaultExport;
)PIJS";

const char* kNodeModule = R"PIJS(export const builtinModules = [
  "assert", "assert/strict", "async_hooks", "buffer", "child_process", "console", "constants", "crypto",
  "diagnostics_channel", "dns", "dns/promises", "domain", "events", "fs", "fs/promises", "http", "https",
  "inspector", "module", "net", "sqlite", "tls", "trace_events",
  "os", "path", "perf_hooks", "process", "punycode", "querystring", "readline", "readline/promises", "stream", "stream/consumers",
  "stream/promises", "stream/web", "string_decoder", "test", "timers", "timers/promises", "tty", "url", "util",
  "util/types", "v8", "vm", "worker_threads", "zlib",
];
export function isBuiltin(name) {
  const clean = String(name).replace(/^node:/, "");
  return builtinModules.includes(clean);
}
export function createRequire(filename) {
  let base = String(filename === undefined || filename === null ? "" : filename);
  if (base.startsWith("file://")) {
    try { base = decodeURIComponent(base.slice(7)); } catch (_) { base = base.slice(7); }
  }
  if (!base) base = String(process.cwd()) + "/";
  const loader = globalThis.__pi_js_module;
  const require = function require(specifier) {
    if (!loader || typeof loader.requireFrom !== "function") {
      throw new Error("createRequire is not available in this runtime");
    }
    return loader.requireFrom(String(specifier), base);
  };
  require.resolve = function resolve(specifier) {
    const name = String(specifier);
    if (name.startsWith("node:") || builtinModules.includes(name)) return name;
    if (loader && typeof loader.resolveFrom === "function") return loader.resolveFrom(name, base);
    return name;
  };
  require.cache = {};
  require.main = undefined;
  return require;
}
export default { builtinModules, isBuiltin, createRequire };
)PIJS";

const char* kNodeUtilTypes = R"PIJS(export const isAnyArrayBuffer = (v) => v instanceof ArrayBuffer || (typeof SharedArrayBuffer !== "undefined" && v instanceof SharedArrayBuffer);
export const isArrayBuffer = (v) => v instanceof ArrayBuffer;
export const isArrayBufferView = (v) => ArrayBuffer.isView(v);
export const isBigInt = (v) => typeof v === "bigint";
export const isBoolean = (v) => typeof v === "boolean";
export const isDate = (v) => v instanceof Date;
export const isRegExp = (v) => v instanceof RegExp;
export const isMap = (v) => v instanceof Map;
export const isSet = (v) => v instanceof Set;
export const isPromise = (v) => v instanceof Promise || (v && typeof v.then === "function");
export const isNativeError = (v) => v instanceof Error;
export const isNumber = (v) => typeof v === "number";
export const isString = (v) => typeof v === "string";
export const isSymbol = (v) => typeof v === "symbol";
export const isUint8Array = (v) => v instanceof Uint8Array;
export const isTypedArray = (v) => ArrayBuffer.isView(v) && !(v instanceof DataView);
export const isDataView = (v) => v instanceof DataView;
export const isNullOrUndefined = (v) => v === null || v === undefined;
export const isObject = (v) => typeof v === "object" && v !== null;
export default { isDate, isRegExp, isPromise, isMap, isSet, isNativeError, isUint8Array, isTypedArray, isArrayBuffer, isArrayBufferView };
)PIJS";

const char* kPiHostExtra = R"PIJS(export {};
)PIJS";

}  // namespace

const std::string& piExtBootstrapSource() {
  static const std::string source(kBootstrap);
  return source;
}

const char* kNodeReadline = R"PIJS(import { Buffer } from "node:buffer";
import { EventEmitter } from "node:events";
function writeOut(stream, data, callback) {
  if (!stream || typeof stream.write !== "function") { if (callback) queueMicrotask(() => callback(null)); return true; }
  if (callback) {
    try { stream.write(data, callback); return true; }
    catch (err) { queueMicrotask(() => callback(err)); return false; }
  }
  return stream.write(data);
}
export function cursorTo(stream, x, y, callback) {
  if (typeof y === "function") { callback = y; y = undefined; }
  const data = typeof y === "number" ? `\x1b[${y + 1};${Number(x) + 1}H` : `\x1b[${Number(x) + 1}G`;
  return writeOut(stream, data, callback);
}
export function moveCursor(stream, dx, dy, callback) {
  if (typeof dy === "function") { callback = dy; dy = undefined; }
  let data = "";
  if (dx) data += dx < 0 ? `\x1b[${-dx}D` : `\x1b[${dx}C`;
  if (dy) data += dy < 0 ? `\x1b[${-dy}A` : `\x1b[${dy}B`;
  return writeOut(stream, data, callback);
}
export function clearLine(stream, dir, callback) {
  const codes = { [-1]: "\x1b[1K", 1: "\x1b[0K", 0: "\x1b[2K" };
  return writeOut(stream, codes[dir] || codes[0], callback);
}
export function clearScreenDown(stream, callback) { return writeOut(stream, "\x1b[0J", callback); }
export function emitKeypressEvents(stream, iface) {
  if (!stream || typeof stream.on !== "function") return;
  const keyDecoder = (text) => {
    const keys = [];
    let i = 0;
    while (i < text.length) {
      const ch = text[i];
      const rest = text.slice(i);
      let seq = ch, key = { sequence: ch, name: undefined, ctrl: false, meta: false, shift: false };
      const arrows = { "\x1b[A": ["up", "\x1b[A"], "\x1b[B": ["down", "\x1b[B"], "\x1b[C": ["right", "\x1b[C"], "\x1b[D": ["left", "\x1b[D"], "\x1b[H": ["home", "\x1b[H"], "\x1b[F": ["end", "\x1b[F"], "\x1b[3~": ["delete", "\x1b[3~"], "\x1b[5~": ["pageup", "\x1b[5~"], "\x1b[6~": ["pagedown", "\x1b[6~"] };
      let matched = null;
      for (const code of Object.keys(arrows)) if (rest.startsWith(code)) { matched = code; break; }
      if (matched) {
        seq = matched; key.sequence = matched; key.name = arrows[matched][0];
        i += matched.length; keys.push([seq, key]); continue;
      }
      if (ch === "\r") key.name = "return";
      else if (ch === "\n") key.name = "enter";
      else if (ch === "\t") key.name = "tab";
      else if (ch === "\b" || ch === "\x7f") key.name = "backspace";
      else if (ch === "\x1b") key.name = "escape";
      else if (ch === " ") key.name = "space";
      else if (ch >= "\x01" && ch <= "\x1a") { key.name = String.fromCharCode(ch.charCodeAt(0) + 96); key.ctrl = true; }
      else if (/^[A-Za-z]$/.test(ch)) { key.name = ch.toLowerCase(); key.shift = /^[A-Z]$/.test(ch); }
      else if (ch >= "0" && ch <= "9") key.name = ch;
      i += 1;
      keys.push([seq, key]);
    }
    return keys;
  };
  const onData = (chunk) => {
    const text = typeof chunk === "string" ? chunk : Buffer.from(chunk).toString("utf8");
    for (const [seq, key] of keyDecoder(text)) stream.emit("keypress", seq, key);
  };
  stream.on("data", onData);
  if (iface && typeof iface.on === "function") {
    stream.on("keypress", (seq, key) => iface.emit("keypress", seq, key));
  }
  return stream;
}
export class Interface extends EventEmitter {
  constructor(input, output, completer, terminal) {
    super();
    let options;
    if (input && typeof input === "object" && output === undefined && completer === undefined && terminal === undefined &&
        (input.input !== undefined || input.output !== undefined || input.terminal !== undefined)) {
      options = input;
      input = options.input; output = options.output; completer = options.completer; terminal = options.terminal;
    }
    if (!options) {
      if (typeof input === "function") { completer = input; input = undefined; }
      else if (typeof output === "function") { completer = output; output = undefined; }
      options = { input, output, completer, terminal };
    }
    this.options = options; this.input = options.input; this.output = options.output;
    this.completer = options.completer; this.terminal = !!options.terminal;
    this._prompt = ""; this._closed = false; this._question = null; this._buffer = "";
    this._onInputData = (chunk) => this._handleInput(chunk);
    if (this.input && typeof this.input.on === "function") {
      this.input.on("data", this._onInputData);
      if (typeof this.input.resume === "function") this.input.resume();
    }
  }
  _handleInput(chunk) {
    const text = typeof chunk === "string" ? chunk : Buffer.from(chunk).toString("utf8");
    this.emit("data", text);
    this._buffer += text;
    for (;;) {
      const idx = this._buffer.indexOf("\n");
      if (idx < 0) break;
      let line = this._buffer.slice(0, idx);
      this._buffer = this._buffer.slice(idx + 1);
      if (line.endsWith("\r")) line = line.slice(0, -1);
      this._emitLine(line);
    }
  }
  _emitLine(line) {
    if (this._question) {
      const q = this._question;
      this._question = null;
      q.resolve(line);
      if (q.callback) q.callback(line);
    }
    this.emit("line", line);
  }
  question(query, options, callback) {
    if (typeof options === "function") { callback = options; options = undefined; }
    if (query !== undefined && query !== null) writeOut(this.output || process.stdout, String(query));
    return new Promise((resolve, reject) => {
      this._question = { resolve, callback };
      const signal = options && options.signal;
      if (signal) {
        if (signal.aborted) {
          this._question = null;
          const err = Object.assign(new Error("The operation was aborted"), { name: "AbortError", code: "ABORT_ERR" });
          if (callback) queueMicrotask(() => callback(undefined));
          reject(err);
          return;
        }
        signal.addEventListener("abort", () => {
          if (this._question) this._question = null;
          const err = Object.assign(new Error("The operation was aborted"), { name: "AbortError", code: "ABORT_ERR", cause: signal.reason });
          if (callback) queueMicrotask(() => callback(undefined));
          reject(err);
        }, { once: true });
      }
      if (typeof callback === "function") { /* promise still returned for convenience */ }
    });
  }
  async *[Symbol.asyncIterator]() {
    const input = this.input;
    if (input && typeof input[Symbol.asyncIterator] === "function") {
      for await (const chunk of input) {
        const text = typeof chunk === "string" ? chunk : Buffer.from(chunk).toString("utf8");
        for (const line of text.split(/\r?\n/)) if (line.length > 0) yield line;
      }
      return;
    }
    const text = typeof input === "string" ? input : "";
    for (const line of text.split(/\r?\n/)) if (line.length > 0) yield line;
  }
  close() {
    if (this._closed) return;
    this._closed = true;
    if (this.input && typeof this.input.off === "function") this.input.off("data", this._onInputData);
    else if (this.input && typeof this.input.removeListener === "function") this.input.removeListener("data", this._onInputData);
    if (this.input && typeof this.input.pause === "function") this.input.pause();
    this.emit("close");
  }
  pause() { if (this.input && typeof this.input.pause === "function") this.input.pause(); this.emit("pause"); return this; }
  resume() { if (this.input && typeof this.input.resume === "function") this.input.resume(); this.emit("resume"); return this; }
  setPrompt(prompt) { this._prompt = String(prompt); }
  getPrompt() { return this._prompt; }
  prompt(preserveCursor) { writeOut(this.output || process.stdout, this._prompt); }
  write(data) { if (this.input && typeof this.input.write === "function") return this.input.write(data); return true; }
  getCursorPos() { return { rows: 0, cols: 0 }; }
}
export function createInterface(input, output, completer, terminal) {
  return new Interface(input, output, completer, terminal);
}
export default { createInterface, Interface, cursorTo, moveCursor, clearLine, clearScreenDown, emitKeypressEvents };
)PIJS";

const char* kNodeReadlinePromises = R"PIJS(import { Interface as BaseInterface, createInterface as createBaseInterface } from "node:readline";
export class Interface extends BaseInterface {
  constructor(input, output, completer, terminal) {
    super(input, output, completer, terminal);
  }
  question(query, options = {}) {
    return new Promise((resolve, reject) => {
      const signal = options && options.signal;
      if (signal && signal.aborted) {
        const err = Object.assign(new Error("The operation was aborted"), { name: "AbortError", code: "ABORT_ERR", cause: signal.reason });
        reject(err);
        return;
      }
      if (signal) {
        signal.addEventListener("abort", () => {
          const err = Object.assign(new Error("The operation was aborted"), { name: "AbortError", code: "ABORT_ERR", cause: signal.reason });
          reject(err);
        }, { once: true });
      }
      super.question(query, options, resolve);
    });
  }
}
export class Readline {
  #stream;
  #pending = "";
  #autoCommit;
  constructor(stream, options = {}) {
    this.#stream = stream;
    this.#autoCommit = !!options.autoCommit;
  }
  #queue(data) {
    if (this.#autoCommit) this.#stream.write(data);
    else this.#pending += data;
    return this;
  }
  cursorTo(x, y) { return this.#queue(typeof y === "number" ? `\x1b[${y + 1};${x + 1}H` : `\x1b[${x + 1}G`); }
  moveCursor(dx, dy) {
    let data = "";
    if (dx) data += dx < 0 ? `\x1b[${-dx}D` : `\x1b[${dx}C`;
    if (dy) data += dy < 0 ? `\x1b[${-dy}A` : `\x1b[${dy}B`;
    return this.#queue(data);
  }
  clearLine(dir) {
    const codes = { "-1": "\x1b[1K", 1: "\x1b[0K", 0: "\x1b[2K" };
    return this.#queue(codes[dir] || codes[0]);
  }
  clearScreenDown() { return this.#queue("\x1b[0J"); }
  commit() {
    const data = this.#pending;
    this.#pending = "";
    return new Promise((resolve) => (data ? this.#stream.write(data, resolve) : resolve()));
  }
  rollback() { this.#pending = ""; return this; }
}
export function createInterface(input, output, completer, terminal) {
  return new Interface(input, output, completer, terminal);
}
export default { Interface, Readline, createInterface };
)PIJS";

const char* kNodeAsyncHooks = R"PIJS(import { EventEmitter } from "node:events";
const storageStacks = new WeakMap();
export class AsyncLocalStorage {
  constructor() { storageStacks.set(this, []); }
  getStore() { const stack = storageStacks.get(this); return stack && stack.length ? stack[stack.length - 1] : undefined; }
  run(store, fn, ...args) {
    const stack = storageStacks.get(this);
    stack.push(store);
    try { return fn(...args); }
    finally { stack.pop(); }
  }
  enterWith(store) { const stack = storageStacks.get(this); stack[stack.length - 1] = store; }
  disable() { storageStacks.set(this, []); }
  exit(fn, ...args) { const stack = storageStacks.get(this); stack.pop(); try { return fn(...args); } finally { stack.push(undefined); } }
  static bind(fn) { return fn; }
  static snapshot() { return (fn, ...args) => fn(...args); }
}
export class AsyncResource extends EventEmitter {
  constructor(type) { super(); this.type = String(type || "AsyncResource"); this.asyncId = 1; this.triggerAsyncId = 0; }
  runInAsyncScope(fn, thisArg, ...args) { return fn.apply(thisArg, args); }
  emitDestroy() { return this; }
  bind(fn, thisArg) { return (...args) => this.runInAsyncScope(fn, thisArg, ...args); }
  static bind(fn) { return fn; }
}
export function executionAsyncId() { return 1; }
export function triggerAsyncId() { return 0; }
export function executionAsyncResource() { return {}; }
export function createHook() { return { enable() { return this; }, disable() { return this; }, init() {}, before() {}, after() {}, destroy() {}, promiseResolve() {} }; }
export const asyncLocalStorage = new AsyncLocalStorage();
export default { AsyncLocalStorage, AsyncResource, executionAsyncId, triggerAsyncId, executionAsyncResource, createHook, asyncLocalStorage };
)PIJS";

const char* kNodeDiagnosticsChannel = R"PIJS(import { EventEmitter } from "node:events";
const channels = new Map();
export class Channel extends EventEmitter {
  constructor(name) { super(); this.name = String(name); this._subs = new Set(); }
  get hasSubscribers() { return this._subs.size > 0; }
  subscribe(fn) { this._subs.add(fn); this.on("message", fn); return this; }
  unsubscribe(fn) { if (fn === undefined) { this._subs.clear(); this.removeAllListeners("message"); return; } this._subs.delete(fn); this.removeListener("message", fn); }
  publish(message) {
    for (const fn of Array.from(this._subs)) { try { fn(message, this.name); } catch (e) { queueMicrotask(() => { throw e; }); } }
  }
  getSubscribers() { return Array.from(this._subs); }
}
export function channel(name) { const key = String(name); if (!channels.has(key)) channels.set(key, new Channel(key)); return channels.get(key); }
export function hasSubscribers(name) { const c = channels.get(String(name)); return !!(c && c.hasSubscribers); }
export function subscribe(name, fn) { return channel(name).subscribe(fn); }
export function unsubscribe(name, fn) { const c = channels.get(String(name)); if (c) c.unsubscribe(fn); }
export class TracingChannel {
  constructor(name) { this.name = name; this.start = channel("tracing:" + name + ":start"); this.end = channel("tracing:" + name + ":end"); this.asyncStart = channel("tracing:" + name + ":asyncStart"); this.asyncEnd = channel("tracing:" + name + ":asyncEnd"); this.error = channel("tracing:" + name + ":error"); this.hasSubscribers = false; }
  subscribe(h) { for (const k of ["start","end","asyncStart","asyncEnd","error"]) if (h && typeof h[k] === "function") this[k].subscribe(h[k]); return this; }
  unsubscribe(h) { for (const k of ["start","end","asyncStart","asyncEnd","error"]) if (h && typeof h[k] === "function") this[k].unsubscribe(h[k]); }
  traceSync(fn, ctx, thisArg, ...args) { return fn.apply(thisArg, args); }
  tracePromise(fn, ctx, thisArg, ...args) { return Promise.resolve(fn.apply(thisArg, args)); }
  traceCallback(fn, ctx, thisArg, ...args) { return fn.apply(thisArg, args); }
}
export function tracingChannel(name) { return new TracingChannel(String(name)); }
export default { channel, hasSubscribers, subscribe, unsubscribe, Channel, TracingChannel, tracingChannel };
)PIJS";

const char* kNodeTty = R"PIJS(export function isatty() { return false; }
export class ReadStream {}
export class WriteStream { write(data) { return true; } end() {} }
export default { isatty, ReadStream, WriteStream };
)PIJS";

const char* kNodeV8 = R"PIJS(export function serialize(value) { return new Uint8Array(Buffer.from(JSON.stringify(value === undefined ? null : value), "utf8")); }
export function deserialize(data) { const bytes = data instanceof Uint8Array ? data : new Uint8Array(data); return JSON.parse(Buffer.from(bytes).toString("utf8")); }
export function getHeapStatistics() { return { total_heap_size: 0, total_heap_size_executable: 0, total_physical_size: 0, total_available_size: 0, used_heap_size: 0, heap_size_limit: 0, malloced_memory: 0, peak_malloced_memory: 0, does_zap_garbage: 0, number_of_native_contexts: 1, number_of_detached_contexts: 0 }; }
export function getHeapSpaceStatistics() { return []; }
export function cachedDataVersionTag() { return 0; }
export function setFlagsFromString() {}
export function startupSnapshot() { return { serialize: () => new Uint8Array() }; }
export class DefaultSerializer { serialize(value) { return serialize(value); } }
export class DefaultDeserializer { deserialize(data) { return deserialize(data); } }
export class Serializer extends DefaultSerializer { releaseBuffer() { return new Uint8Array(); } }
export class Deserializer extends DefaultDeserializer {}
export default { serialize, deserialize, getHeapStatistics, getHeapSpaceStatistics, cachedDataVersionTag, setFlagsFromString, DefaultSerializer, DefaultDeserializer, Serializer, Deserializer };
)PIJS";

const char* kNodeVm = R"PIJS(export function createContext(sandbox, options) { return sandbox && typeof sandbox === "object" ? Object.assign({}, sandbox) : {}; }
export function isContext(value) { return !!value && typeof value === "object"; }
export function runInThisContext(code, options) { return (0, eval)(String(code)); }
export function runInNewContext(code, contextObject, options) {
  const sandbox = contextObject && typeof contextObject === "object" ? Object.assign({}, contextObject) : {};
  const names = Object.keys(sandbox);
  const values = names.map((k) => sandbox[k]);
  const fn = new Function(...names, "return (" + String(code) + ");");
  return fn(...values);
}
export function runInContext(code, contextifiedObject, options) { return runInNewContext(code, contextifiedObject, options); }
export function compileFunction(code, params, options) {
  const ps = Array.isArray(params) ? params.map(String) : [];
  const fn = new Function(...ps, "return (" + String(code) + ");");
  return function (...args) { return fn(...args); };
}
export class Script {
  constructor(code, options) { this.code = String(code); this.options = options || {}; }
  runInThisContext(options) { return runInThisContext(this.code, options); }
  runInNewContext(contextObject, options) { return runInNewContext(this.code, contextObject, options); }
  runInContext(contextObject, options) { return runInContext(this.code, contextObject, options); }
  createCachedData() { return new Uint8Array(); }
}
export default { createContext, isContext, runInThisContext, runInNewContext, runInContext, compileFunction, Script };
)PIJS";

const char* kNodeTls = R"PIJS(import { EventEmitter } from "node:events";
import * as net from "node:net";
export const DEFAULT_MIN_VERSION = "TLSv1.2";
export const DEFAULT_MAX_VERSION = "TLSv1.3";
export class TLSSocket extends net.Socket {
  constructor(options) { super(options || {}); this.encrypted = true; }
}
export class Server extends EventEmitter {
  constructor(options, listener) {
    super();
    if (typeof options === "function") { listener = options; options = {}; }
    this._options = options || {};
    if (typeof listener === "function") this.on("secureConnection", listener);
    const tls = this._options.key && this._options.cert ? { key: String(this._options.key), cert: String(this._options.cert) } : null;
    this._net = net.createServer({ __tls: tls }, (socket) => {
      const tlsSocket = new TLSSocket({ _id: socket._id, remoteAddress: socket.remoteAddress, remotePort: socket.remotePort });
      this.emit("secureConnection", tlsSocket);
    });
    this._net.on("error", (error) => this.emit("error", error));
    this._net.on("listening", () => this.emit("listening"));
  }
  listen(...args) { this._net.listen(...args); return this; }
  address() { return this._net.address(); }
  close(cb) { this._net.close(cb); return this; }
  ref() { this._net.ref(); return this; }
  unref() { this._net.unref(); return this; }
}
export function createServer(options, listener) { return new Server(options, listener); }
export function connect() {
  const err = new Error("tls.connect is not supported in pi-cpp QuickJS extensions; use fetch/https.request");
  err.code = "ERR_PI_UNSUPPORTED";
  throw err;
}
export function createSecureContext(options) { return Object.assign({}, options || {}); }
export default { TLSSocket, Server, createServer, connect, createSecureContext, DEFAULT_MIN_VERSION, DEFAULT_MAX_VERSION };
)PIJS";

const char* kNodeDomain = R"PIJS(import { EventEmitter } from "node:events";
export function create() {
  const domain = new EventEmitter();
  domain.members = [];
  domain.active = null;
  domain.run = (fn) => { try { return fn(); } catch (error) { domain.emit("error", error); } };
  domain.bind = (fn) => (...args) => domain.run(() => fn(...args));
  domain.enter = () => domain;
  domain.exit = () => domain;
  domain.add = (emitter) => { if (!domain.members.includes(emitter)) domain.members.push(emitter); return domain; };
  domain.remove = (emitter) => { domain.members = domain.members.filter((item) => item !== emitter); return domain; };
  domain.dispose = () => domain.exit();
  return domain;
}
export default { create };
)PIJS";

const char* kNodeTraceEvents = R"PIJS(export function createTracing(options) {
  const categories = options && Array.isArray(options.categories) ? options.categories.slice() : [];
  return { enabled: false, categories, enable() { this.enabled = true; }, disable() { this.enabled = false; } };
}
export function getEnabledCategories() { return ""; }
export default { createTracing, getEnabledCategories };
)PIJS";

const char* kNodeInspector = R"PIJS(import { EventEmitter } from "node:events";
export class Session extends EventEmitter {
  constructor() { super(); this.connected = false; }
  connect() { this.connected = true; }
  disconnect() { this.connected = false; }
  post(method, params, callback) {
    const fn = typeof params === "function" ? params : callback;
    if (typeof fn === "function") queueMicrotask(() => fn(new Error("inspector is not supported in pi-cpp QuickJS extensions")));
  }
  connectToMainThread() {}
}
export function open() {}
export function close() {}
export function url() { return "ws://127.0.0.1:0/pi-cpp-inspector"; }
export function waitForDebugger() {}
export default { Session, open, close, url, waitForDebugger };
)PIJS";

const char* kNodeDns = R"PIJS(import { EventEmitter } from "node:events";
function lookupSync(hostname, options) {
  const family = typeof options === "number" ? options : (options && options.family ? Number(options.family) : 0);
  const result = piHost.call("ext.sync", "node.dns.lookup", { hostname: String(hostname), family });
  if (!result || result.error) {
    const err = new Error(result && result.error ? String(result.error) : "getaddrinfo failed for " + hostname);
    err.code = "ENOTFOUND";
    err.hostname = String(hostname);
    throw err;
  }
  return result;
}
export function lookup(hostname, options, callback) {
  if (typeof options === "function") { callback = options; options = {}; }
  const opts = typeof options === "number" ? { family: options } : (options || {});
  queueMicrotask(() => {
    try {
      const res = lookupSync(hostname, opts);
      if (opts && opts.all) callback(null, [{ address: res.address, family: res.family }]);
      else callback(null, res.address, res.family);
    } catch (error) { callback(error); }
  });
}
export function lookupService(address, port, callback) {
  queueMicrotask(() => callback(null, String(address), Number(port)));
}
export const promises = {
  lookup: async (hostname, options) => {
    const opts = typeof options === "number" ? { family: options } : (options || {});
    const res = lookupSync(hostname, opts);
    return opts && opts.all ? [{ address: res.address, family: res.family }] : res;
  },
  lookupService: async (address, port) => ({ address: String(address), port: Number(port), family: 4 }),
  resolve: async (hostname) => [lookupSync(hostname, {}).address],
  resolve4: async (hostname) => [lookupSync(hostname, { family: 4 }).address],
  resolve6: async (hostname) => [lookupSync(hostname, { family: 6 }).address],
};
export function resolve(hostname, rrtype, callback) {
  if (typeof rrtype === "function") { callback = rrtype; rrtype = "A"; }
  lookup(hostname, {}, (err, address) => err ? callback(err) : callback(null, [address]));
}
export function resolve4(hostname, options, callback) {
  if (typeof options === "function") { callback = options; options = {}; }
  lookup(hostname, { family: 4 }, (err, address) => err ? callback(err) : callback(null, [address]));
}
export function resolve6(hostname, options, callback) {
  if (typeof options === "function") { callback = options; options = {}; }
  lookup(hostname, { family: 6 }, (err, address) => err ? callback(err) : callback(null, [address]));
}
export function setDefaultResultOrder() {}
export function setServers() {}
export function getServers() { return []; }
export class Resolver extends EventEmitter { resolve(host, rrtype, cb) { return resolve(host, rrtype, cb); } resolve4(host, cb) { return resolve4(host, cb); } }
export class ResolverPromises { lookup(host, options) { return promises.lookup(host, options); } }
export const ADDRCONFIG = 32;
export const V4MAPPED = 8;
export const ALL = 16;
export default { lookup, lookupService, resolve, resolve4, resolve6, promises, setDefaultResultOrder, setServers, getServers, Resolver, ResolverPromises, ADDRCONFIG, V4MAPPED, ALL };
)PIJS";

const char* kNodeDnsPromises = R"PIJS(import dns from "node:dns";
export const lookup = dns.promises.lookup;
export const lookupService = dns.promises.lookupService;
export const resolve = dns.promises.resolve;
export const resolve4 = dns.promises.resolve4;
export const resolve6 = dns.promises.resolve6;
export class Resolver { lookup(host, options) { return dns.promises.lookup(host, options); } resolve(host) { return dns.promises.resolve(host); } }
export function setDefaultResultOrder() {}
export function setServers() {}
export function getServers() { return []; }
export default { lookup, lookupService, resolve, resolve4, resolve6, Resolver, setDefaultResultOrder, setServers, getServers };
)PIJS";

const char* kNodeWorkerThreads = R"PIJS(import { EventEmitter } from "node:events";
import { fileURLToPath } from "node:url";
const ctx = globalThis.__pi_worker_context || null;
export const isMainThread = !ctx || ctx.isMainThread !== false;
export const threadId = ctx ? (Number(ctx.threadId) || 0) : 0;
export const workerData = ctx ? ctx.workerData : null;
function host(op, params) { return piHost.call("ext.sync", op, params || {}) || {}; }
export class MessagePort extends EventEmitter {
  constructor() {
    super();
    this._other = null;
    this._queue = [];
    this._started = false;
    this._closed = false;
  }
  _connect(other) { this._other = other; }
  postMessage(value) {
    if (this._closed || !this._other || this._other._closed) return;
    const target = this._other;
    queueMicrotask(() => {
      if (target._started || target.listenerCount("message") > 0) target.emit("message", value);
      else target._queue.push(value);
    });
  }
  start() { this._started = true; while (this._queue.length) { const v = this._queue.shift(); this.emit("message", v); } return this; }
  close() { this._closed = true; this.emit("close"); return this; }
  ref() { return this; }
  unref() { return this; }
}
export class MessageChannel {
  constructor() {
    this.port1 = new MessagePort();
    this.port2 = new MessagePort();
    this.port1._connect(this.port2);
    this.port2._connect(this.port1);
  }
}
export function receiveMessageOnPort(port) {
  if (port && port._queue && port._queue.length) return { message: port._queue.shift() };
  return undefined;
}
function resolveWorkerFilename(filename) {
  let value = filename;
  if (value && typeof value === "object" && typeof value.href === "string") value = fileURLToPath(value);
  else if (typeof value === "string" && value.startsWith("file://")) value = fileURLToPath(value);
  return String(value);
}
export class Worker extends EventEmitter {
  constructor(filename, options) {
    super();
    options = options || {};
    this._id = 0;
    this._timer = null;
    this._exited = false;
    this._exitCode = 0;
    this.threadId = 0;
    const res = host("node.worker.create", {
      filename: resolveWorkerFilename(filename),
      workerData: options.workerData === undefined ? null : options.workerData,
    });
    if (res.error || !res.id) {
      queueMicrotask(() => this.emit("error", new Error(res.error || "worker create failed")));
      return;
    }
    this._id = res.id;
    this.threadId = res.threadId;
    this._timer = setInterval(() => this._poll(), 5);
    queueMicrotask(() => this.emit("online"));
  }
  _poll() {
    if (!this._id) return;
    const res = host("node.worker.poll", { id: this._id });
    if (res.missing) { this._finish(0); return; }
    for (const msg of res.messages || []) this.emit("message", msg);
    if (res.error) this.emit("error", new Error(String(res.error)));
    if (res.exited && !this._exited) this._finish(Number(res.exitCode) || 0);
  }
  _finish(code) {
    if (this._exited) return;
    this._exited = true;
    this._exitCode = code;
    if (this._timer) { clearInterval(this._timer); this._timer = null; }
    this._id = 0;
    queueMicrotask(() => this.emit("exit", code));
  }
  postMessage(value) {
    if (!this._id) return;
    host("node.worker.postToWorker", { id: this._id, value: value === undefined ? null : value });
  }
  terminate() {
    if (!this._id) return Promise.resolve(0);
    host("node.worker.terminate", { id: this._id });
    if (this._timer) { clearInterval(this._timer); this._timer = null; }
    this._id = 0;
    const wasExited = this._exited;
    this._exited = true;
    this._exitCode = 1;
    if (!wasExited) queueMicrotask(() => this.emit("exit", 1));
    return Promise.resolve(1);
  }
  ref() { return this; }
  unref() { return this; }
}
let parentTimer = null;
export const parentPort = isMainThread ? null : (() => {
  const port = new MessagePort();
  port.postMessage = (value) => { host("node.worker.postToParent", { value: value === undefined ? null : value }); };
  port.start();
  parentTimer = setInterval(() => {
    const res = host("node.worker.pollParent", {});
    if (res.missing) return;
    if (res.has) port.emit("message", res.value);
  }, 5);
  return port;
})();
export function getEnvironmentData() { return undefined; }
export function setEnvironmentData() {}
export function markAsUntransferable() {}
export function moveMessagePortToContext() { throw new Error("moveMessagePortToContext is not supported"); }
export default { isMainThread, threadId, workerData, parentPort, Worker, MessageChannel, MessagePort, receiveMessageOnPort, getEnvironmentData, setEnvironmentData, markAsUntransferable };
)PIJS";

const char* kNodeNet = R"PIJS(import { EventEmitter } from "node:events";
import { Buffer } from "node:buffer";
function host(op, params) { return piHost.call("ext.sync", op, params || {}) || {}; }
export function isIPv4(input) { return /^(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$/.test(String(input)); }
export function isIPv6(input) { const s = String(input); return s.includes(":") && /^[0-9a-fA-F:.]+$/.test(s); }
export function isIP(input) { return isIPv4(input) ? 4 : (isIPv6(input) ? 6 : 0); }
function makeError(message, code) { const err = new Error(message); if (code) err.code = code; return err; }
export class BlockList {
  constructor() { this._rules = []; }
  addAddress(address, type = "ipv4") { this._rules.push({ kind: "address", address: String(address), type }); return this; }
  addRange(start, end, type = "ipv4") { this._rules.push({ kind: "range", start, end, type }); return this; }
  addSubnet(net, prefix, type = "ipv4") { this._rules.push({ kind: "subnet", net, prefix, type }); return this; }
  check(address, type = "ipv4") { return false; }
  get rules() { return this._rules.slice(); }
}
export class Socket extends EventEmitter {
  constructor(options) {
    super();
    options = options || {};
    this._id = options._id || 0;
    this._destroyed = false;
    this._timer = null;
    this._endEmitted = false;
    this._finishEmitted = false;
    this._closeEmitted = false;
    this._encoding = null;
    this.remoteAddress = options.remoteAddress;
    this.remotePort = options.remotePort;
    this.localAddress = options.localAddress;
    this.localPort = options.localPort;
    this.bytesRead = 0;
    this.bytesWritten = 0;
    this.connecting = false;
    if (this._id) this._start();
  }
  _start() {
    if (this._timer) return;
    this._timer = setInterval(() => this._poll(), 5);
  }
  _poll() {
    if (this._destroyed || !this._id) return;
    const res = host("node.net.poll", { id: this._id });
    if (res.dataBase64) {
      const data = Buffer.from(res.dataBase64, "base64");
      this.bytesRead += data.length;
      this.emit("data", this._encoding ? data.toString(this._encoding) : data);
    }
    if (res.error && res.error !== "") {
      this.emit("error", makeError(res.error));
    }
    if (res.eof && !this._endEmitted) {
      this._endEmitted = true;
      this.emit("end");
    }
    if (res.writeClosed && !this._finishEmitted) {
      this._finishEmitted = true;
      this.emit("finish");
    }
    if (res.closed) {
      if (this._timer) { clearInterval(this._timer); this._timer = null; }
      this._destroyed = true;
      this._id = 0;
      if (!this._closeEmitted) {
        this._closeEmitted = true;
        this.emit("close", false);
      }
    }
  }
  write(data, encoding, cb) {
    if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    if (this._destroyed) { if (cb) queueMicrotask(() => cb(makeError("socket is closed", "ERR_SOCKET_CLOSED"))); return false; }
    const buf = Buffer.isBuffer(data) ? data : (data instanceof Uint8Array ? Buffer.from(data) : Buffer.from(String(data), encoding || "utf8"));
    const res = host("node.net.write", { id: this._id, dataBase64: buf.toString("base64") });
    this.bytesWritten += buf.length;
    if (res.error) queueMicrotask(() => this.emit("error", makeError(res.error)));
    if (cb) queueMicrotask(cb);
    return true;
  }
  end(data, encoding, cb) {
    if (typeof data === "function") { cb = data; data = undefined; }
    else if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    if (cb) this.once("finish", cb);
    if (this._destroyed) return this;
    if (data !== undefined && data !== null) this.write(data, encoding);
    host("node.net.end", { id: this._id, dataBase64: "" });
    return this;
  }
  destroy(error) {
    if (error) queueMicrotask(() => this.emit("error", error));
    if (this._id) host("node.net.destroy", { id: this._id });
    this._id = 0;
    if (this._timer) { clearInterval(this._timer); this._timer = null; }
    if (!this._destroyed) {
      this._destroyed = true;
      if (!this._closeEmitted) {
        this._closeEmitted = true;
        queueMicrotask(() => this.emit("close", !!error));
      }
    }
    return this;
  }
  destroySoon() { return this.end(); }
  setEncoding(enc) { this._encoding = enc; return this; }
  setTimeout(ms, cb) { if (typeof cb === "function") this.once("timeout", cb); return this; }
  setNoDelay() { return this; }
  setKeepAlive() { return this; }
  pause() { return this; }
  resume() { return this; }
  ref() { return this; }
  unref() { return this; }
  pipe(dest) {
    this.on("data", (chunk) => dest.write(chunk));
    this.on("end", () => { if (dest && typeof dest.end === "function") dest.end(); });
    return dest;
  }
  address() { return this.remoteAddress ? { address: this.remoteAddress, family: isIPv6(this.remoteAddress) ? 6 : 4, port: this.remotePort } : {}; }
}
export class Server extends EventEmitter {
  constructor(options, listener) {
    super();
    if (typeof options === "function") { listener = options; options = {}; }
    this._options = options || {};
    this._listening = false;
    this._id = 0;
    this._timer = null;
    this._sockets = new Set();
    this.maxConnections = undefined;
    if (typeof listener === "function") this.on("connection", listener);
  }
  listen(...args) {
    let port = 0, hostName = "127.0.0.1", backlog = 128, cb = null;
    const a = args.slice();
    if (a.length && typeof a[a.length - 1] === "function") cb = a.pop();
    if (a[0] && typeof a[0] === "object") {
      const opt = a[0];
      port = Number(opt.port) || 0;
      hostName = opt.host || "127.0.0.1";
      backlog = Number(opt.backlog) || 128;
    } else {
      port = Number(a[0]) || 0;
      if (typeof a[1] === "string") hostName = a[1];
      else if (typeof a[1] === "number") backlog = a[1];
      if (a.length > 2 && typeof a[2] === "number") backlog = a[2];
    }
    const tls = this._tls || this._options.__tls || null;
    const res = host("node.net.listen", { port, host: hostName, backlog, tls });
    if (res.error) {
      queueMicrotask(() => this.emit("error", makeError(res.error, "EADDRINUSE")));
      return this;
    }
    this._id = res.id;
    this._listening = true;
    this._port = res.port;
    this._host = res.address || hostName;
    this._timer = setInterval(() => this._poll(), 5);
    queueMicrotask(() => {
      this.emit("listening");
      if (cb) cb();
    });
    return this;
  }
  _poll() {
    if (!this._listening) return;
    const res = host("node.net.accept", { id: this._id });
    if (res.error) {
      if (res.error !== "server is closed") this.emit("error", makeError(res.error));
      return;
    }
    for (const conn of res.connections || []) {
      const socket = new Socket({ _id: conn.id, remoteAddress: conn.remoteAddress, remotePort: conn.remotePort });
      this._sockets.add(socket);
      socket.once("close", () => this._sockets.delete(socket));
      this.emit("connection", socket);
    }
  }
  address() {
    if (!this._listening) return null;
    return { address: this._host, family: isIPv6(this._host) ? 6 : 4, port: this._port };
  }
  close(cb) {
    if (!this._listening) { if (cb) queueMicrotask(cb); return this; }
    this._listening = false;
    if (this._timer) { clearInterval(this._timer); this._timer = null; }
    if (this._id) host("node.net.closeServer", { id: this._id });
    this._id = 0;
    for (const socket of Array.from(this._sockets)) socket.destroy();
    if (cb) queueMicrotask(cb);
    queueMicrotask(() => this.emit("close"));
    return this;
  }
  get connections() { return this._sockets; }
  ref() { return this; }
  unref() { return this; }
}
export function createServer(options, listener) { return new Server(options, listener); }
export function connect(...args) {
  let options = {};
  if (args[0] && typeof args[0] === "object") {
    options = Object.assign({}, args[0]);
    if (typeof args[1] === "function") options.listener = args[1];
  } else {
    options.port = Number(args[0]) || 0;
    if (typeof args[1] === "string") options.host = args[1];
    else if (typeof args[1] === "function") options.listener = args[1];
  }
  const res = host("node.net.connect", { host: options.host || "127.0.0.1", port: Number(options.port) || 0, timeoutMs: Number(options.timeout) || 5000 });
  const socket = new Socket({ _id: res.id });
  socket.connecting = true;
  if (res.error) {
    queueMicrotask(() => socket.emit("error", makeError(res.error, "ECONNREFUSED")));
  } else {
    queueMicrotask(() => { socket.connecting = false; socket.emit("connect"); });
  }
  if (typeof options.listener === "function") {
    if (res.error) socket.once("error", options.listener);
    else socket.once("connect", options.listener);
  }
  return socket;
}
export const createConnection = connect;
export const Stream = Socket;
export default { Socket, Server, createServer, createConnection, connect, isIP, isIPv4, isIPv6, BlockList, Stream };
)PIJS";

const char* kNodeHttp = R"PIJS(import { EventEmitter } from "node:events";
import { URL } from "node:url";
import { Buffer } from "node:buffer";
import * as net from "node:net";
function normalizeOptions(input, options) {
  let opts = {};
  if (typeof input === "string" || input instanceof URL) {
    const u = input instanceof URL ? input : new URL(input);
    opts = { protocol: u.protocol, hostname: u.hostname, port: u.port, path: u.pathname + u.search, href: u.href };
    if (options !== null && typeof options === "object") Object.assign(opts, options);
  } else if (input && typeof input === "object") {
    opts = Object.assign({}, input);
  }
  if (!opts.href) {
    const protocol = opts.protocol || "http:";
    const host = opts.hostname || opts.host || "localhost";
    const port = opts.port ? ":" + opts.port : "";
    const path = opts.path || "/";
    opts.href = protocol + "//" + host + port + path;
  }
  return opts;
}
export class IncomingMessage extends EventEmitter {
  constructor(statusOrRequest, headers, body, rawHeaders) {
    super();
    if (statusOrRequest && typeof statusOrRequest === "object") {
      const req = statusOrRequest;
      this.method = req.method || "GET";
      this.url = req.url || "/";
      this.httpVersion = req.httpVersion || "1.1";
      this.headers = req.headers || {};
      this.rawHeaders = req.rawHeaders || [];
      this.socket = req.socket;
      this.complete = false;
      this.aborted = false;
      this._body = headers || Buffer.alloc(0);
    } else {
      this.statusCode = statusOrRequest || 200;
      this.statusMessage = "";
      this.headers = headers || {};
      this.rawHeaders = rawHeaders || [];
      this.httpVersion = "1.1";
      this.complete = false;
      this.aborted = false;
      this._body = body || Buffer.alloc(0);
    }
  }
  setTimeout() { return this; }
  resume() { return this; }
  pause() { return this; }
  destroy() { this.aborted = true; this.emit("close"); return this; }
  pipe(dest) { if (dest && typeof dest.write === "function") dest.write(this._body); if (dest && typeof dest.end === "function") dest.end(); return dest; }
  async *[Symbol.asyncIterator]() { if (this._body && this._body.length) yield this._body; }
  _emitBody() {
    const body = this._body;
    if (this.listeners("data").length) this.emit("data", body);
    this.complete = true;
    this.emit("end");
    this.emit("close");
  }
}
export class ServerResponse extends EventEmitter {
  constructor(req, socket) {
    super();
    this.req = req;
    this.socket = socket;
    this.statusCode = 200;
    this.statusMessage = undefined;
    this.headersSent = false;
    this.finished = false;
    this.writableEnded = false;
    this._headers = {};
    this._chunks = [];
  }
  setHeader(name, value) {
    if (this.headersSent) throw new Error("Cannot set headers after they are sent");
    this._headers[String(name).toLowerCase()] = { name: String(name), value };
    return this;
  }
  getHeader(name) { const h = this._headers[String(name).toLowerCase()]; return h ? h.value : undefined; }
  getHeaders() { const out = {}; for (const k of Object.keys(this._headers)) out[k] = this._headers[k].value; return out; }
  hasHeader(name) { return !!this._headers[String(name).toLowerCase()]; }
  removeHeader(name) { delete this._headers[String(name).toLowerCase()]; }
  writeHead(status, statusMessage, headers) {
    if (typeof statusMessage !== "string") { headers = statusMessage; statusMessage = undefined; }
    this.statusCode = Number(status) || 200;
    if (statusMessage) this.statusMessage = statusMessage;
    if (headers) for (const key of Object.keys(headers)) this.setHeader(key, headers[key]);
    return this;
  }
  write(chunk, encoding, cb) {
    if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    if (this.writableEnded) return false;
    const data = Buffer.isBuffer(chunk) ? chunk : (chunk instanceof Uint8Array ? Buffer.from(chunk) : Buffer.from(String(chunk), encoding || "utf8"));
    this._chunks.push(data);
    if (cb) queueMicrotask(cb);
    return true;
  }
  end(chunk, encoding, cb) {
    if (typeof chunk === "function") { cb = chunk; chunk = undefined; }
    else if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    if (chunk !== undefined && chunk !== null) this.write(chunk, encoding);
    if (this.writableEnded) return this;
    this.writableEnded = true;
    this.finished = true;
    const body = Buffer.concat(this._chunks);
    this._send(body);
    if (cb) queueMicrotask(cb);
    this.emit("finish");
    this.emit("close");
    return this;
  }
  _send(body) {
    if (this.headersSent) return;
    this.headersSent = true;
    const reason = this.statusMessage || STATUS_CODES[this.statusCode] || "";
    const headers = Object.assign({}, this._headers);
    if (!headers["date"]) headers["date"] = { name: "Date", value: new Date().toUTCString() };
    if (!headers["connection"]) headers["connection"] = { name: "Connection", value: "close" };
    if (!headers["content-length"]) headers["content-length"] = { name: "Content-Length", value: String(body.length) };
    let head = "HTTP/1.1 " + this.statusCode + " " + reason + "\r\n";
    for (const key of Object.keys(headers)) {
      const entry = headers[key];
      const value = entry.value;
      if (Array.isArray(value)) for (const item of value) head += entry.name + ": " + String(item) + "\r\n";
      else head += entry.name + ": " + String(value) + "\r\n";
    }
    head += "\r\n";
    const headBuf = Buffer.from(head, "utf8");
    const full = Buffer.concat([headBuf, body]);
    if (this.socket && typeof this.socket.end === "function") this.socket.end(full);
  }
  flushHeaders() { this.headersSent = true; }
}
export class Server extends EventEmitter {
  constructor(options, requestListener) {
    super();
    if (typeof options === "function") { requestListener = options; options = {}; }
    this._options = options || {};
    this._sockets = new Set();
    this._net = net.createServer({ __tls: this._options.__tls || this._options.tls || null }, (socket) => this._handleSocket(socket));
    this._net.on("error", (error) => this.emit("error", error));
    this._net.on("listening", () => this.emit("listening"));
    if (typeof requestListener === "function") this.on("request", requestListener);
  }
  listen(...args) { this._net.listen(...args); return this; }
  address() { return this._net.address(); }
  close(cb) {
    this._net.close(cb);
    for (const socket of Array.from(this._sockets)) socket.destroy();
    return this;
  }
  ref() { this._net.ref(); return this; }
  unref() { this._net.unref(); return this; }
  setTimeout() { return this; }
  get connections() { return this._sockets; }
  _handleSocket(socket) {
    this._sockets.add(socket);
    socket.once("close", () => this._sockets.delete(socket));
    let buffer = Buffer.alloc(0);
    let current = null;
    let processing = false;
    const processBuffer = () => {
      if (processing) return;
      processing = true;
      try {
        while (true) {
          if (!current) {
            const endIdx = buffer.indexOf("\r\n\r\n");
            if (endIdx < 0) break;
            const headText = buffer.subarray(0, endIdx).toString("utf8");
            buffer = buffer.subarray(endIdx + 4);
            const lines = headText.split("\r\n");
            const match = /^([A-Z]+) (\S+) HTTP\/(\S+)$/.exec(lines[0] || "");
            if (!match) {
              socket.end(Buffer.from("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", "utf8"));
              return;
            }
            const headers = {};
            const rawHeaders = [];
            let contentLength = 0;
            let chunked = false;
            for (const line of lines.slice(1)) {
              const colon = line.indexOf(":");
              if (colon <= 0) continue;
              const name = line.slice(0, colon).trim();
              const lower = name.toLowerCase();
              const value = line.slice(colon + 1).trim();
              rawHeaders.push(name, value);
              if (lower in headers) {
                headers[lower] = Array.isArray(headers[lower]) ? headers[lower].concat([value]) : [headers[lower], value];
              } else headers[lower] = value;
              if (lower === "content-length") contentLength = Number(value) || 0;
              if (lower === "transfer-encoding" && value.toLowerCase().includes("chunked")) chunked = true;
            }
            current = { method: match[1], url: match[2], httpVersion: match[3], headers, rawHeaders, contentLength, chunked };
          }
          if (current.chunked) {
            socket.end(Buffer.from("HTTP/1.1 501 Not Implemented\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", "utf8"));
            return;
          }
          if (buffer.length < current.contentLength) break;
          const body = Buffer.from(buffer.subarray(0, current.contentLength));
          buffer = buffer.subarray(current.contentLength);
          const req = new IncomingMessage({ method: current.method, url: current.url, httpVersion: current.httpVersion, headers: current.headers, rawHeaders: current.rawHeaders, socket }, body);
          const res = new ServerResponse(req, socket);
          const requestInfo = current;
          current = null;
          this.emit("request", req, res);
          queueMicrotask(() => {
            req._emitBody();
          });
          if (requestInfo) break;
        }
      } catch (error) {
        this.emit("clientError", error);
        try { socket.end(Buffer.from("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", "utf8")); } catch (_) {}
      } finally {
        processing = false;
      }
    };
    socket.on("data", (chunk) => {
      buffer = Buffer.concat([buffer, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk)]);
      processBuffer();
    });
    socket.on("error", (error) => this.emit("clientError", error));
    socket.on("end", () => {
      if (current && buffer.length < current.contentLength && current.contentLength === 0) {
        const req = new IncomingMessage({ method: current.method, url: current.url, httpVersion: current.httpVersion, headers: current.headers, rawHeaders: current.rawHeaders, socket }, Buffer.alloc(0));
        const res = new ServerResponse(req, socket);
        current = null;
        this.emit("request", req, res);
      }
    });
  }
}
export class ClientRequest extends EventEmitter {
  constructor(options, callback) {
    super();
    this._options = options || {};
    this._headers = {};
    this._chunks = [];
    this._aborted = false;
    this._ended = false;
    if (typeof callback === "function") this.once("response", callback);
  }
  setHeader(name, value) { this._headers[String(name).toLowerCase()] = value; return this; }
  getHeader(name) { return this._headers[String(name).toLowerCase()]; }
  removeHeader(name) { delete this._headers[String(name).toLowerCase()]; }
  setTimeout(ms, cb) { if (typeof cb === "function") this.once("timeout", cb); return this; }
  write(chunk, encoding, cb) {
    if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    this._chunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(String(chunk), encoding || "utf8"));
    if (typeof cb === "function") queueMicrotask(cb);
    return true;
  }
  end(chunk, encoding, cb) {
    if (typeof chunk === "function") { cb = chunk; chunk = undefined; } else if (typeof encoding === "function") { cb = encoding; encoding = undefined; }
    if (chunk !== undefined) this.write(chunk, encoding);
    if (typeof cb === "function") this.once("finish", cb);
    if (this._ended) return this;
    this._ended = true;
    const body = Buffer.concat(this._chunks);
    const headersArr = [];
    for (const key of Object.keys(this._headers)) {
      const value = this._headers[key];
      if (Array.isArray(value)) for (const v of value) headersArr.push({ name: key, value: String(v) });
      else if (value !== undefined) headersArr.push({ name: key, value: String(value) });
    }
    setTimeout(() => {
      if (this._aborted) return;
      try {
        const result = piHost.call("ext.sync", "node.fetch", {
          url: String(this._options.href || ""),
          method: String(this._options.method || "GET").toUpperCase(),
          headers: headersArr,
          bodyBase64: body.length ? body.toString("base64") : "",
          timeoutMs: Number(this._options.timeout) || 30000,
        }) || {};
        if (result.error) {
          const error = new Error(String(result.error));
          this.emit("error", error);
          return;
        }
        this.emit("finish");
        const headersOut = {};
        const rawHeaders = [];
        for (const h of result.headers || []) {
          headersOut[String(h.name).toLowerCase()] = String(h.value);
          rawHeaders.push(String(h.name), String(h.value));
        }
        const responseBody = result.bodyBase64 ? Buffer.from(String(result.bodyBase64), "base64") : Buffer.alloc(0);
        const response = new IncomingMessage(Number(result.status) || 0, headersOut, responseBody, rawHeaders);
        this.emit("response", response);
        setTimeout(() => response._emitBody(), 0);
      } catch (error) { this.emit("error", error); }
    }, 0);
    return this;
  }
  abort() { this._aborted = true; this.emit("abort"); this.emit("close"); }
  destroy(error) { this._aborted = true; if (error) this.emit("error", error); this.emit("close"); return this; }
  flushHeaders() {}
}
export function request(input, options, callback) {
  if (typeof options === "function") { callback = options; options = undefined; }
  return new ClientRequest(normalizeOptions(input, options), callback);
}
export function get(input, options, callback) {
  const req = request(input, options, callback);
  req.end();
  return req;
}
export class Agent extends EventEmitter { constructor(options) { super(); this.options = options || {}; } destroy() {} }
export function createServer(options, listener) {
  if (typeof options === "function") { listener = options; options = {}; }
  return new Server(options || {}, listener);
}
export const METHODS = ["GET","POST","PUT","DELETE","PATCH","HEAD","OPTIONS"];
export const STATUS_CODES = { 200: "OK", 201: "Created", 204: "No Content", 301: "Moved Permanently", 302: "Found", 400: "Bad Request", 401: "Unauthorized", 403: "Forbidden", 404: "Not Found", 500: "Internal Server Error", 501: "Not Implemented" };
export const globalAgent = new Agent();
export default { request, get, createServer, Agent, Server, ClientRequest, IncomingMessage, ServerResponse, METHODS, STATUS_CODES, globalAgent };
)PIJS";

const char* kNodeHttps = R"PIJS(import * as http from "node:http";
export const request = http.request;
export const get = http.get;
export const Agent = http.Agent;
export const globalAgent = http.globalAgent;
export const METHODS = http.METHODS;
export const STATUS_CODES = http.STATUS_CODES;
export const ClientRequest = http.ClientRequest;
export const IncomingMessage = http.IncomingMessage;
export const ServerResponse = http.ServerResponse;
export class Server extends http.Server {
  constructor(options, listener) {
    if (typeof options === "function") { listener = options; options = {}; }
    const opts = Object.assign({}, options || {});
    if (opts.key && opts.cert && !opts.__tls) opts.__tls = { cert: String(opts.cert), key: String(opts.key) };
    super(opts, listener);
  }
}
export function createServer(options, listener) {
  if (typeof options === "function") { listener = options; options = {}; }
  const opts = Object.assign({}, options || {});
  if (!opts.key || !opts.cert) {
    const err = new Error("https.createServer requires key and cert options");
    err.code = "ERR_INVALID_ARG_VALUE";
    throw err;
  }
  return new Server(opts, listener);
}
export default { request, get, createServer, Server, Agent, globalAgent, ClientRequest, IncomingMessage, ServerResponse, METHODS, STATUS_CODES };
)PIJS";

const char* kNodeInternalMinimatch = R"PIJS(import minimatchDefault from "node:internal/nodejs/minimatch/index.min.js";
const api = minimatchDefault && minimatchDefault.default ? minimatchDefault.default : minimatchDefault;
export const minimatch = api.minimatch;
export const Minimatch = api.Minimatch;
export const braceExpand = api.braceExpand;
export const escape = api.escape;
export const unescape = api.unescape;
export const match = api.match;
export const filter = api.filter;
export const GLOBSTAR = api.GLOBSTAR;
export const sep = api.sep;
export const defaults = api.defaults;
export default api;
)PIJS";

const char* kNodePunycode = R"PIJS(import punycode from "node:internal/nodejs/punycode/punycode.js";
export const version = punycode.version;
export const ucs2 = punycode.ucs2;
export const decode = punycode.decode;
export const encode = punycode.encode;
export const toASCII = punycode.toASCII;
export const toUnicode = punycode.toUnicode;
export default punycode;
)PIJS";

void registerPiExtVirtualModules(js::VirtualModules& modules) {
  // pi SDK virtual modules.
  modules.addSource("typebox", kTypeBox);
  modules.addSource("typebox/value", kTypeBoxValue);
  modules.addSource("typebox/compile", kTypeBoxCompile);
  modules.addSource("@earendil-works/pi-ai", kPiAi);
  modules.addSource("@earendil-works/pi-ai/compat", kPiAiCompat);

  modules.addSource("@earendil-works/pi-ai/models", kEmptyModule);
  modules.addSource("@earendil-works/pi-ai/oauth", kPiOAuth);
  modules.addSource("@earendil-works/pi-ai/providers/all", kPiAiProvidersAll);
  modules.addSource("@earendil-works/pi-ai/api/constrained-sampling", kPiAiConstrainedSampling);
  modules.addSource("@earendil-works/pi-ai/api/openai-prompt-cache", kPiAiOpenAIPromptCache);
  modules.addSource("@earendil-works/pi-ai/api/openai-responses-shared", kPiAiOpenAIResponsesShared);
  modules.addSource("@earendil-works/pi-ai/api/simple-options", kPiAiSimpleOptions);
  modules.addSource("@earendil-works/pi-agent-core", kPiAgentCore);
  modules.addSource("@earendil-works/pi-tui", kPiTui);
  modules.addSource("@earendil-works/pi-coding-agent", kPiCodingAgent);
  modules.addSource("@earendil-works/pi-durable", kPiDurable);
  modules.addSource("@earendil-works/pi-durable/internal/core", kPiDurableInternal);
  modules.addSource("@earendil-works/pi-durable/storage/sqlite", kPiDurableSqlite);
  modules.addSource("@earendil-works/pi-durable/storage/sqlite/node", kPiDurableSqliteNode);
  modules.addSource("@earendil-works/pi-durable/storage/memory", kPiDurableMemory);
  modules.addSource("@earendil-works/pi-durable/storage/jsonl", kPiDurableJsonl);
  modules.addSource("@earendil-works/pi-durable/storage/jsonl/node", kPiDurableJsonlNode);
  modules.addSource("@earendil-works/pi-durable/storage/indexeddb", kPiDurableIndexedDb);
  modules.addSource("@earendil-works/pi-durable/storage/store", kPiDurableStore);
  modules.addSource("pi:host", kEmptyModule);
  modules.addSource("pi:unsupported", kUnsupportedTableJs);

  modules.addAlias("@sinclair/typebox", "typebox");
  modules.addAlias("@sinclair/typebox/value", "typebox/value");
  modules.addAlias("@sinclair/typebox/compiler", "typebox/compile");
  modules.addAlias("@mariozechner/pi-ai", "@earendil-works/pi-ai");
  modules.addAlias("@mariozechner/pi-ai/compat", "@earendil-works/pi-ai/compat");
  modules.addAlias("@mariozechner/pi-ai/models", "@earendil-works/pi-ai/models");
  modules.addAlias("@mariozechner/pi-ai/oauth", "@earendil-works/pi-ai/oauth");
  modules.addAlias("@mariozechner/pi-ai/providers/all", "@earendil-works/pi-ai/providers/all");
  modules.addAlias("@mariozechner/pi-ai/api/constrained-sampling", "@earendil-works/pi-ai/api/constrained-sampling");
  modules.addAlias("@mariozechner/pi-ai/api/openai-prompt-cache", "@earendil-works/pi-ai/api/openai-prompt-cache");
  modules.addAlias("@mariozechner/pi-ai/api/openai-responses-shared", "@earendil-works/pi-ai/api/openai-responses-shared");
  modules.addAlias("@mariozechner/pi-ai/api/simple-options", "@earendil-works/pi-ai/api/simple-options");
  modules.addAlias("@mariozechner/pi-agent-core", "@earendil-works/pi-agent-core");
  modules.addAlias("@mariozechner/pi-tui", "@earendil-works/pi-tui");
  modules.addAlias("@mariozechner/pi-coding-agent", "@earendil-works/pi-coding-agent");
  modules.addAlias("@mariozechner/pi-durable", "@earendil-works/pi-durable");
  modules.addAlias("@mariozechner/pi-durable/storage/sqlite", "@earendil-works/pi-durable/storage/sqlite");
  modules.addAlias("@mariozechner/pi-durable/storage/sqlite/node", "@earendil-works/pi-durable/storage/sqlite/node");
  modules.addAlias("@mariozechner/pi-durable/storage/memory", "@earendil-works/pi-durable/storage/memory");
  modules.addAlias("@mariozechner/pi-durable/storage/jsonl", "@earendil-works/pi-durable/storage/jsonl");
  modules.addAlias("@mariozechner/pi-durable/storage/jsonl/node", "@earendil-works/pi-durable/storage/jsonl/node");
  modules.addAlias("@mariozechner/pi-durable/internal/core", "@earendil-works/pi-durable/internal/core");
  modules.addAlias("@mariozechner/pi-durable/storage/indexeddb", "@earendil-works/pi-durable/storage/indexeddb");
  modules.addAlias("@mariozechner/pi-durable/storage/store", "@earendil-works/pi-durable/storage/store");

  // Vendored original Node compatibility JS libraries (punycode + minimatch
  // and its runtime dependencies), registered as virtual CommonJS modules.
  for (size_t i = 0; i < kEmbeddedNodeJsFileCount; ++i) {
    modules.addCjsSource(kEmbeddedNodeJsFiles[i].key, kEmbeddedNodeJsFiles[i].source);
  }
  modules.addAlias("brace-expansion",
                   "node:internal/nodejs/brace-expansion/dist/commonjs/index.js");
  modules.addAlias("balanced-match",
                   "node:internal/nodejs/balanced-match/dist/commonjs/index.js");
  modules.addAlias("@isaacs/nonrecursive-glob-match",
                   "node:internal/nodejs/nonrecursive-glob-match/dist/commonjs/index.min.js");
  modules.addSource("node:internal/minimatch", kNodeInternalMinimatch);
  modules.addSource("node:internal/path_win32", kInternalPathWin32);

  // Node built-in subset (M2-A/M3-A minimal).
  modules.addSource("node:path", kNodePath);
  modules.addAlias("path", "node:path");
  modules.addSource("node:sqlite", kNodeSqlite);
  modules.addAlias("sqlite", "node:sqlite");
  modules.addSource("node:events", kNodeEventsFinal);
  modules.addAlias("events", "node:events");
  modules.addSource("node:buffer", kNodeBuffer);
  modules.addAlias("buffer", "node:buffer");
  modules.addSource("node:process", kNodeProcess);
  modules.addAlias("process", "node:process");
  modules.addSource("node:os", kNodeOs);
  modules.addAlias("os", "node:os");
  modules.addSource("node:fs", kNodeFs);
  modules.addAlias("fs", "node:fs");
  modules.addSource("node:fs/promises", kNodeFsPromises);
  modules.addAlias("fs/promises", "node:fs/promises");
  modules.addSource("node:util", kNodeUtil);
  modules.addAlias("util", "node:util");
  modules.addSource("node:url", kNodeUrl);
  modules.addAlias("url", "node:url");
  modules.addSource("node:punycode", kNodePunycode);
  modules.addAlias("punycode", "node:punycode");
  modules.addSource("node:child_process", kNodeChildProcess);
  modules.addAlias("child_process", "node:child_process");
  modules.addSource("node:crypto", kNodeCrypto);
  modules.addAlias("crypto", "node:crypto");
  modules.addSource("node:timers", kNodeTimers);
  modules.addAlias("timers", "node:timers");
  modules.addSource("node:assert", kNodeAssert);
  modules.addAlias("assert", "node:assert");
  modules.addSource("node:util/types", kNodeUtilTypes);
  modules.addAlias("util/types", "node:util/types");
  modules.addSource("node:stream", kNodeStream);
  modules.addAlias("stream", "node:stream");
  modules.addSource("node:stream/consumers", kNodeStreamConsumers);
  modules.addAlias("stream/consumers", "node:stream/consumers");
  modules.addSource("node:stream/web", kNodeStreamWeb);
  modules.addAlias("stream/web", "node:stream/web");
  modules.addAlias("node:stream/promises", "node:stream");
  modules.addAlias("stream/promises", "node:stream");
  modules.addSource("node:console", kNodeConsole);
  modules.addAlias("console", "node:console");
  modules.addSource("node:querystring", kNodeQuerystring);
  modules.addAlias("querystring", "node:querystring");
  modules.addSource("node:string_decoder", kNodeStringDecoder);
  modules.addAlias("string_decoder", "node:string_decoder");
  modules.addSource("node:perf_hooks", kNodePerfHooks);
  modules.addAlias("perf_hooks", "node:perf_hooks");
  modules.addSource("node:zlib", kNodeZlib);
  modules.addAlias("zlib", "node:zlib");
  modules.addSource("node:timers/promises", kNodeTimersPromises);
  modules.addAlias("timers/promises", "node:timers/promises");
  modules.addSource("node:constants", kNodeConstants);
  modules.addAlias("constants", "node:constants");
  modules.addSource("node:test", kNodeTest);
  modules.addAlias("test", "node:test");
  modules.addSource("node:module", kNodeModule);
  modules.addAlias("module", "node:module");
  modules.addSource("node:readline", kNodeReadline);
  modules.addAlias("readline", "node:readline");
  modules.addSource("node:readline/promises", kNodeReadlinePromises);
  modules.addAlias("readline/promises", "node:readline/promises");
  modules.addSource("node:async_hooks", kNodeAsyncHooks);
  modules.addAlias("async_hooks", "node:async_hooks");
  modules.addSource("node:diagnostics_channel", kNodeDiagnosticsChannel);
  modules.addAlias("diagnostics_channel", "node:diagnostics_channel");
  modules.addSource("node:tty", kNodeTty);
  modules.addAlias("tty", "node:tty");
  modules.addSource("node:v8", kNodeV8);
  modules.addAlias("v8", "node:v8");
  modules.addSource("node:vm", kNodeVm);
  modules.addAlias("vm", "node:vm");
  modules.addSource("node:worker_threads", kNodeWorkerThreads);
  modules.addAlias("worker_threads", "node:worker_threads");
  modules.addSource("node:net", kNodeNet);
  modules.addAlias("net", "node:net");
  modules.addSource("node:tls", kNodeTls);
  modules.addAlias("tls", "node:tls");
  modules.addSource("node:domain", kNodeDomain);
  modules.addAlias("domain", "node:domain");
  modules.addSource("node:trace_events", kNodeTraceEvents);
  modules.addAlias("trace_events", "node:trace_events");
  modules.addSource("node:inspector", kNodeInspector);
  modules.addAlias("inspector", "node:inspector");
  modules.addSource("node:dns", kNodeDns);
  modules.addAlias("dns", "node:dns");
  modules.addSource("node:dns/promises", kNodeDnsPromises);
  modules.addAlias("dns/promises", "node:dns/promises");
  modules.addSource("node:http", kNodeHttp);
  modules.addAlias("http", "node:http");
  modules.addSource("node:https", kNodeHttps);
  modules.addAlias("https", "node:https");
  modules.addAlias("node:assert/strict", "node:assert");
  modules.addAlias("assert/strict", "node:assert");
  // Built-in modules that are intentionally unsupported throw ERR_PI_UNSUPPORTED on import.
  static const char* const kUnsupportedBuiltins[] = {
      "cluster", "dgram", "http2", "repl", "wasi"};
  for (const char* name : kUnsupportedBuiltins) {
    std::string source = std::string("const err = new Error(\"") + name +
                         " is not supported in pi-cpp QuickJS extensions\");\n"
                         "err.code = \"ERR_PI_UNSUPPORTED\";\nthrow err;\n";
    modules.addSource(std::string("node:") + name, source);
    modules.addAlias(name, std::string("node:") + name);
  }
  (void)kNodeEvents;
  (void)kNodeEventsCore;
  (void)kPiHostExtra;
}

}  // namespace pi::runtime::detail
