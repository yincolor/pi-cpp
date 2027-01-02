(function () {
  if (!globalThis.global) globalThis.global = globalThis;
  const state = globalThis.__pi_cpp_host_bootstrap = {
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

  const info = pluginHost.call("plugin.sync", "node.process.info", {}) || {};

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
    log(...args) { pluginHost.call("plugin.sync", "node.stdout.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    info(...args) { consoleObj.log(...args); },
    debug(...args) { consoleObj.log(...args); },
    warn(...args) { pluginHost.call("plugin.sync", "node.stderr.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    error(...args) { pluginHost.call("plugin.sync", "node.stderr.write", { text: formatArgs(args.shift(), args) + "\n" }); },
    dir(value) { consoleObj.log(value); },
    trace(...args) { pluginHost.call("plugin.sync", "node.stderr.write", { text: "Trace: " + formatArgs(args.shift(), args) + "\n" }); },
    assert(cond, ...args) { if (!cond) pluginHost.call("plugin.sync", "node.stderr.write", { text: "Assertion failed" + (args.length ? ": " + formatArgs(args.shift(), args) : "") + "\n" }); },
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
    const started = pluginHost.call("plugin.sync", "node.fetchStart", {
      url: request.url, method: request.method, headers, bodyBase64, timeoutMs,
    });
    if (!started || typeof started.streamId !== "number") {
      const result = pluginHost.call("plugin.sync", "node.fetch", {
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
      try { return pluginHost.call("plugin.sync", op, payload); } catch (_) { return undefined; }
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
    chdir: (dir) => { const next = pluginHost.call("plugin.sync", "node.process.chdir", String(dir)); if (next) currentCwd = next; },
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
    stdout: { write: (s) => { pluginHost.call("plugin.sync", "node.stdout.write", String(s)); return true; } },
    stderr: { write: (s) => { pluginHost.call("plugin.sync", "node.stderr.write", String(s)); return true; } },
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
        if (typeof pluginHost === "undefined") return {};
        // Sync host bridge op wrapped in a Promise; callAsync is reserved for
        // blocking I/O ops (plugin.exec / plugin.http.request).
        if (typeof pluginHost.call === "function") return pluginHost.call("plugin.sync", op, params || {});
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
    set() { throw new Error("Theme runtime is not supported in pi-cpp"); },
    defineProperty() { throw new Error("Theme runtime is not supported in pi-cpp"); },
    deleteProperty() { throw new Error("Theme runtime is not supported in pi-cpp"); },
  });
  const noopKeybindings = {
    getKeys: () => [],
    getResolvedBindings: () => ({}),
    matches: () => false,
    getKeybindings: () => ({}),
  };
  function terminalSize() {
    const snap = pluginHost.call("plugin.sync", "host.snapshot", {}) || {};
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
      get mode() { const snap = pluginHost.call("plugin.sync", "host.snapshot", {}) || {}; return snap.mode || "rpc"; },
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
      try { pluginHost.call("plugin.sync", "log.error", { message: "renderer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
        try { pluginHost.call("plugin.sync", "log.error", { message: "tool renderer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
      try { pluginHost.call("plugin.sync", "log.error", { message: "tool renderer call error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
        try { pluginHost.call("plugin.sync", "log.error", { message: "markdown transformer error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
        try { pluginHost.call("plugin.sync", "log.error", { message: "autocomplete provider error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
      try { pluginHost.call("plugin.sync", "log.error", { message: "autocomplete getSuggestions error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
      try { pluginHost.call("plugin.sync", "log.error", { message: "autocomplete applyCompletion error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
        try { pluginHost.call("plugin.sync", "log.error", { message: "terminal input handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
      pluginHost.call("plugin.sync", "ui.custom.present", {
        customId: record.id,
        lines,
        overlay: !!record.options.overlay,
        overlayOptions: overlayOptions === undefined ? null : overlayOptions,
        initial: !!initial,
      });
    } catch (error) {
      try { pluginHost.call("plugin.sync", "log.error", { message: "custom component render error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
    }
  }
  function closeCustom(record, result) {
    if (!record) return;
    record.closed = true;
    state.customs.delete(record.id);
    try { pluginHost.call("plugin.sync", "ui.custom.close", { customId: record.id, result: result === undefined ? null : result }); } catch (_) {}
    try { if (record.component && typeof record.component.dispose === "function") record.component.dispose(); } catch (_) {}
  }
  function makeOverlayHandle(id) {
    let hidden = false, focused = true;
    const op = (method, arg) => pluginHost.call("plugin.sync", "ui.overlay", { customId: id, method, arg: arg === undefined ? null : arg });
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
          try { pluginHost.call("plugin.sync", "ui.editorRender", { lines: renderEditorLines(80, {}) || [] }); } catch (_) {}
        }), noopTheme, noopKeybindings);
        const comp = state.editorComponent;
        if (comp && typeof comp === "object") {
          try {
            comp.onSubmit = (text) => { pluginHost.call("plugin.sync", "ui.editorEvent", { kind: "submit", value: String(text) }); };
            comp.onChange = (text) => { pluginHost.call("plugin.sync", "ui.editorEvent", { kind: "change", value: String(text ?? "") }); };
            comp.onEscape = () => { pluginHost.call("plugin.sync", "ui.editorEvent", { kind: "escape", value: null }); };
            comp.onCtrlD = () => { pluginHost.call("plugin.sync", "ui.editorEvent", { kind: "ctrlD", value: null }); };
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
      try { pluginHost.call("plugin.sync", "log.error", { message: "editor render error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return [];
    }
  }
  function callHostAsync(op, params) {
    const payload = params === undefined ? {} : params;
    // Sync host ops run on the plugin loop thread and are wrapped in a
    // Promise; pluginHost.callAsync is reserved for blocking I/O ops
    // (plugin.exec / plugin.http.request) executed on host worker threads.
    try {
      return Promise.resolve(pluginHost.call("plugin.sync", op, payload));
    } catch (error) {
      return Promise.reject(error);
    }
  }
  function makeCtx(extIndex) {
    const ext = state.extensions[extIndex] || { cwd: info.cwd, projectTrusted: true };
    const snap = pluginHost.call("plugin.sync", "host.snapshot", {}) || {};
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
    const callHost = (op, params) => pluginHost.call("plugin.sync", op, params === undefined ? {} : params);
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
      sendMessage: (message, options) => callHostAsync("host.sendMessage", {
        message: message === undefined ? null : message,
        options: options === undefined ? null : options,
      }),
      sendUserMessage: (text, options) => callHostAsync("host.sendUserMessage", {
        text: String(text),
        options: options === undefined ? null : options,
      }),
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
          cwd: typeof cwd === "string" ? cwd : undefined,
        });
      },
      ui: {
        theme: noopTheme,
        select: async (title, options, opts) => {
          if (opts && opts.signal && opts.signal.aborted) return undefined;
          const value = callHost("ui.select", {
            title: String(title),
            options: Array.isArray(options) ? options.map(String) : [],
            timeout: opts && opts.timeout,
          });
          return value === null || value === undefined ? undefined : value;
        },
        confirm: async (title, message, opts) => {
          if (opts && opts.signal && opts.signal.aborted) return false;
          return !!callHost("ui.confirm", {
            title: String(title),
            message: String(message),
            timeout: opts && opts.timeout,
          });
        },
        input: async (title, placeholder, opts) => {
          if (opts && opts.signal && opts.signal.aborted) return undefined;
          const value = callHost("ui.input", {
            title: String(title),
            placeholder: placeholder === undefined ? undefined : String(placeholder),
            timeout: opts && opts.timeout,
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
            notifyType: notifyType === undefined ? undefined : String(notifyType),
          });
        },
        setStatus: (statusKey, statusText) => {
          callHost("ui.setStatus", {
            statusKey: String(statusKey),
            statusText: statusText === undefined ? undefined : String(statusText),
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
              callHost("ui.setWidget", { widgetKey: String(widgetKey), widgetPlacement: opts && opts.placement });
            }
            return;
          }
          const payload = { widgetKey: String(widgetKey), widgetPlacement: opts && opts.placement };
          if (Array.isArray(lines)) payload.widgetLines = lines.map(String);
          else if (lines !== undefined && lines !== null) payload.widgetLines = [String(lines)];
          callHost("ui.setWidget", payload);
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
              try { opts.onHandle(makeOverlayHandle(id)); } catch (error) { try { pluginHost.call("plugin.sync", "log.error", { message: "custom onHandle error: " + String(error) }); } catch (_) {} }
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
        pasteToEditor: (text) => { callHost("ui.setEditorText", { text: String(text) }); },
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
        getEditorComponent: () => undefined,
        setToolsExpanded: (expanded) => { callHost("ui.setToolsExpanded", { expanded: !!expanded }); },
        getToolsExpanded: () => false,
        getAllThemes: () => [],
        getTheme: () => undefined,
        setTheme: () => { throw new Error("Theme runtime is not supported in pi-cpp"); },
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
          try { fn(data); } catch (e) { pluginHost.call("plugin.sync", "log.error", { message: "event bus handler error: " + String(e) }); }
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
        pluginHost.call("plugin.sync", "tool.register", {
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
        pluginHost.call("plugin.sync", "command.register", {
          extensionIndex: extIndex,
          handle,
          name: String(name),
          description: options.description === undefined ? "" : String(options.description),
          argumentHint: options.argumentHint === undefined ? "" : String(options.argumentHint),
        });
      },
      registerFlag(name, options) {
        ext.flags.push({ name: String(name), options });
        pluginHost.call("plugin.sync", "flag.register", {
          extensionIndex: extIndex,
          name: String(name),
          description: options && options.description ? String(options.description) : "",
          type: options && options.type ? String(options.type) : "boolean",
          defaultValue: options && options.default !== undefined ? options.default : undefined,
        });
      },
      registerShortcut(shortcut, options) {
        ext.shortcuts.push({ shortcut: String(shortcut), options });
        pluginHost.call("plugin.sync", "shortcut.register", {
          extensionIndex: extIndex,
          shortcut: String(shortcut),
          description: options && options.description ? String(options.description) : "",
        });
      },
      registerMessageRenderer(customType, renderer) {
        if (typeof customType !== "string" || typeof renderer !== "function") return;
        state.messageRenderers[customType] = renderer;
        pluginHost.call("plugin.sync", "renderer.register", { kind: "message", customType });
      },
      registerToolRenderer(resolver) {
        if (typeof resolver !== "function") return;
        state.toolRenderers.push(resolver);
        pluginHost.call("plugin.sync", "renderer.register", { kind: "tool" });
      },
      registerEntryRenderer(customType, renderer) {
        if (typeof customType !== "string" || typeof renderer !== "function") return;
        state.entryRenderers[customType] = renderer;
        pluginHost.call("plugin.sync", "renderer.register", { kind: "entry", customType });
      },
      registerMarkdownTransformer(transformer, options) {
        if (typeof transformer !== "function") return;
        const messageTypes = options && Array.isArray(options.messageTypes) ? options.messageTypes.map(String) : null;
        state.markdownTransformers.push({ fn: transformer, messageTypes });
        pluginHost.call("plugin.sync", "renderer.register", { kind: "markdown" });
      },
      registerToolResultExpander(expander) {
        if (typeof expander !== "function") return;
        state.toolResultExpanders.push(expander);
      },
      registerProvider(providerOrName, config) {
        if (typeof providerOrName === "string") {
          const pname = String(providerOrName);
          state.extProviders[pname] = { config: config === undefined ? {} : config, native: undefined };
          pluginHost.call("plugin.sync", "provider.register", { name: pname, config: config === undefined ? null : config });
        } else if (providerOrName && typeof providerOrName === "object") {
          const pname = String(providerOrName.name || providerOrName.id || "");
          if (pname) state.extProviders[pname] = { config: providerOrName, native: undefined };
          pluginHost.call("plugin.sync", "provider.register", { name: pname, config: providerOrName });
        }
      },
      unregisterProvider(name) {
        const pname = String(name);
        delete state.extProviders[pname];
        pluginHost.call("plugin.sync", "provider.unregister", { name: pname });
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
        pluginHost.call("plugin.sync", "model.registerVirtual", { provider, id, model: metadata });
      },
      unregisterVirtualModel(provider, id) {
        delete state.virtualModels[String(provider) + "/" + String(id)];
        pluginHost.call("plugin.sync", "model.unregisterVirtual", { provider: String(provider), id: String(id) });
      },
      registerMcpServer(name, config) {
        pluginHost.call("plugin.sync", "mcp.register", { name: String(name), config: config === undefined ? null : config });
      },
      unregisterMcpServer(name) {
        pluginHost.call("plugin.sync", "mcp.unregister", { name: String(name) });
      },
      registerOAuthProvider() {},
      registerModel() {},
      getCommands() { return pluginHost.call("plugin.sync", "commands.list", {}) || []; },
      events: makeEventBus(),
      getActiveTools() { return pluginHost.call("plugin.sync", "tools.listActive", {}) || []; },
      setActiveTools(names) { pluginHost.call("plugin.sync", "tools.setActive", { names: Array.isArray(names) ? names.map(String) : [] }); },
      setModel(model) {
        const result = pluginHost.call("plugin.sync", "model.set", { model: model === undefined ? null : model });
        return Promise.resolve(result === undefined || result === null ? true : !!result);
      },
      getThinkingLevel() {
        const snap = pluginHost.call("plugin.sync", "host.snapshot", {}) || {};
        return snap.thinkingLevel;
      },
      setThinkingLevel(level) {
        pluginHost.call("plugin.sync", "thinking.set", { level: String(level) });
      },
      sendMessage(message, options) {
        const payload = {
          message: message === undefined ? null : message,
          options: options === undefined ? null : options,
        };
        try {
          return Promise.resolve(pluginHost.call("plugin.sync", "host.sendMessage", payload));
        } catch (error) {
          return Promise.reject(error);
        }
      },
      sendUserMessage(text, options) {
        const payload = {
          text: String(text),
          options: options === undefined ? null : options,
        };
        try {
          return Promise.resolve(pluginHost.call("plugin.sync", "host.sendUserMessage", payload));
        } catch (error) {
          return Promise.reject(error);
        }
      },
      appendEntry(type, data) {
        pluginHost.call("plugin.sync", "session.appendEntry", { type: String(type), data: data === undefined ? null : data });
      },
      appendUsage(record) {
        const rec = record && typeof record === "object" ? record : {};
        pluginHost.call("plugin.sync", "session.appendUsage", {
          kind: rec.kind === undefined ? "extension" : String(rec.kind),
          provider: rec.provider === undefined ? "" : String(rec.provider),
          model: rec.model === undefined ? "" : String(rec.model),
          usage: rec.usage && typeof rec.usage === "object" ? rec.usage : {},
          note: rec.note === undefined || rec.note === null ? null : String(rec.note),
        });
      },
      setSessionName(name) { pluginHost.call("plugin.sync", "session.setName", { name: String(name) }); },
      getSessionName() { return pluginHost.call("plugin.sync", "session.getName", {}) || ""; },
      setLabel(entryId, label) { pluginHost.call("plugin.sync", "session.setLabel", {
        entryId: entryId === undefined || entryId === null ? "" : String(entryId),
        label: label === undefined || label === null ? null : String(label),
      }); },
      getModel() {
        const snap = pluginHost.call("plugin.sync", "host.snapshot", {}) || {};
        return snap.model;
      },
      getAllTools() { return pluginHost.call("plugin.sync", "tools.listAll", {}) || []; },
      getSettings() { return pluginHost.call("plugin.sync", "settings.get", {}) || {}; },
      getMcpServers() { return pluginHost.call("plugin.sync", "mcp.list", {}) || []; },
      getFlag(name) { const value = pluginHost.call("plugin.sync", "flag.get", { name: String(name) }); return value === null ? undefined : value; },
      getFlags() { return pluginHost.call("plugin.sync", "flag.list", {}) || []; },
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
          const result = pluginHost.call("plugin.sync", "node.child_process.execSync", params) || {};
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
        cwd: toolCtx.cwd,
      });
    };
    const onUpdate = (partial) => {
      try { pluginHost.call("plugin.sync", "tool.update", { toolCallId, partial }); } catch (_) {}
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
            pluginHost.call("plugin.sync", "log.error", {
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] tool_call handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] tool_result handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] input handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] before_provider_request handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] before_provider_headers handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
              try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] message_end handlers must return a message with the same role" }); } catch (_) {}
              continue;
            }
            currentMessage = result.message;
            modified = true;
          } catch (error) {
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] message_end handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] user_bash handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
            if (result && Array.isArray(result.themePaths) && result.themePaths.length > 0) throw new Error("Theme runtime is not supported in pi-cpp");
          } catch (error) {
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] resources_discover handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
        try { return pluginHost.call("plugin.sync", "session.boundaryContext", { entries }) || base.context || {}; }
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
            try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] " + eventName + " handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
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
          try { pluginHost.call("plugin.sync", "log.error", { message: "[" + ext.name + "] " + eventName + " handler error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
        }
      }
    }
    return last === undefined ? null : last;
  }

  globalThis.__pi_cpp_route_virtual_model = async function(request) {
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
        if (pluginHost.call("plugin.sync", "bash.isCancelled", { execId: id })) {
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
              pluginHost.call("plugin.sync", "bash.onData", { execId: id, data: text });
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

  globalThis.__pi_cpp_create_api = createApi;
  globalThis.__pi_cpp_run_user_bash_operations = runUserBashOperations;
  globalThis.__pi_cpp_call_tool = callTool;
  globalThis.__pi_cpp_call_command = callCommand;
  globalThis.__pi_cpp_call_shortcut = callShortcut;
  globalThis.__pi_cpp_dispatch_event = dispatchEvent;
  globalThis.__pi_cpp_dispatch_hook = dispatchHook;
  globalThis.__pi_cpp_render_custom = renderCustom;
  globalThis.__pi_cpp_render_tool = renderTool;
  globalThis.__pi_cpp_transform_markdown = transformMarkdown;
  globalThis.__pi_cpp_autocomplete_get = autocompleteGet;
  globalThis.__pi_cpp_autocomplete_apply = autocompleteApply;
  globalThis.__pi_cpp_autocomplete_triggers = autocompleteTriggers;
  globalThis.__pi_cpp_terminal_input = terminalInput;
  globalThis.__pi_cpp_custom_input = (id, data) => {
    const record = state.customs.get(Number(id));
    if (!record || !record.component) return false;
    try {
      if (typeof record.component.handleInput === "function") record.component.handleInput(String(data));
      presentCustom(record, false);
      return true;
    } catch (error) {
      try { pluginHost.call("plugin.sync", "log.error", { message: "custom component input error: " + (error && error.stack ? error.stack : String(error)) }); } catch (_) {}
      return false;
    }
  };
  globalThis.__pi_cpp_custom_cancel = (id) => {
    const record = state.customs.get(Number(id));
    if (!record) return false;
    record.closed = true;
    state.customs.delete(record.id);
    try { pluginHost.call("plugin.sync", "ui.custom.close", { customId: record.id, result: null }); } catch (_) {}
    record.resolve(undefined);
    return true;
  };
  globalThis.__pi_cpp_editor_input = (data) => {
    const comp = state.editorComponent;
    if (!comp || typeof comp.handleInput !== "function") return false;
    try { comp.handleInput(String(data)); return true; } catch (error) {
      try { pluginHost.call("plugin.sync", "log.error", { message: "editor input error: " + String(error) }); } catch (_) {}
      return false;
    }
  };
  globalThis.__pi_cpp_render_editor = renderEditorLines;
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
