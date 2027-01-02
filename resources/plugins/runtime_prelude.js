// pi-cpp plugin runtime prelude: curated standard JS/Web helpers for QuickJS.
// Evaluated before host_bootstrap.js and before any plugin module. This file
// only provides standard, host-agnostic globals; Node/pi compatibility shims
// do not live here.
(function () {
  'use strict';

  function bytesToBase64(bytes) {
    const table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let out = "";
    for (let i = 0; i < bytes.length; i += 3) {
      const b0 = bytes[i];
      const b1 = i + 1 < bytes.length ? bytes[i + 1] : 0;
      const b2 = i + 2 < bytes.length ? bytes[i + 2] : 0;
      out += table[b0 >> 2] + table[((b0 & 3) << 4) | (b1 >> 4)];
      out += i + 1 < bytes.length ? table[((b1 & 15) << 2) | (b2 >> 6)] : "=";
      out += i + 2 < bytes.length ? table[b2 & 63] : "=";
    }
    return out;
  }
  function base64ToBytes(text) {
    const table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const clean = String(text || "").replace(/[^A-Za-z0-9+/=]/g, "");
    const out = [];
    let val = 0;
    let bits = -8;
    for (let i = 0; i < clean.length; i++) {
      const c = clean[i];
      if (c === "=") break;
      const idx = table.indexOf(c);
      if (idx < 0) continue;
      val = (val << 6) + idx;
      bits += 6;
      if (bits >= 0) {
        out.push((val >> bits) & 255);
        bits -= 8;
      }
    }
    return new Uint8Array(out);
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

  globalThis.TextEncoder = TextEncoder;
  globalThis.TextDecoder = TextDecoder;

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

  globalThis.btoa = (value) => bytesToBase64(encodeUtf8(String(value)));
  globalThis.atob = (value) => decodeUtf8(base64ToBytes(String(value)));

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
  function consoleWrite(level, args) {
    const text = formatArgs(args.shift(), args);
    if (typeof pluginHost !== "undefined" && pluginHost && typeof pluginHost.call === "function") {
      try {
        pluginHost.call("plugin.sync", "plugin.log", { message: level === "log" ? text : "[" + level + "] " + text });
        return;
      } catch (_) {}
    }
  }
  const consoleObj = {
    log(...args) { consoleWrite("log", args); },
    info(...args) { consoleWrite("info", args); },
    debug(...args) { consoleWrite("debug", args); },
    warn(...args) { consoleWrite("warn", args); },
    error(...args) { consoleWrite("error", args); },
    dir(value) { consoleWrite("log", [value]); },
    trace(...args) { consoleWrite("trace", args); },
    assert(cond, ...args) {
      if (!cond) consoleWrite("error", ["Assertion failed" + (args.length ? ": " + formatArgs(args.shift(), args) : "")]);
    },
    time(label = "default") { consoleState.times[label] = Date.now(); },
    timeEnd(label = "default") {
      const start = consoleState.times[label];
      delete consoleState.times[label];
      if (start !== undefined) consoleWrite("log", [label + ": " + (Date.now() - start) + "ms"]);
    },
    count(label = "default") {
      consoleState.counts[label] = (consoleState.counts[label] || 0) + 1;
      consoleWrite("log", [label + ": " + consoleState.counts[label]]);
    },
    countReset(label = "default") { delete consoleState.counts[label]; },
    group(...args) { if (args.length) consoleWrite("log", args); },
    groupEnd() {},
    table(value) { consoleWrite("log", [value]); },
  };
  globalThis.console = consoleObj;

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
