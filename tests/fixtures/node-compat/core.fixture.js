// Adapted from pi-rust crates/pi-js/tests/node_core.rs CORE_SCRIPT
// (subset supported by the pi-cpp QuickJS Node built-in layer).
import assert from "node:assert";
import * as path from "node:path";
import util from "node:util";
import { EventEmitter } from "node:events";
import * as qs from "node:querystring";
import { isBuiltin, builtinModules } from "node:module";
const ERR_PI_UNSUPPORTED = "ERR_PI_UNSUPPORTED";
export default function (pi) {
  pi.registerCommand("fixture", {
    description: "node compat fixture",
    async handler() {
      const out = {};
      const check = (fn) => { try { fn(); return "pass"; } catch (e) { return [e.name, e.code]; } };
      out.assert = [
        check(() => assert.strictEqual(1, 2)),
        check(() => assert.deepStrictEqual({ a: [1] }, { a: [1] })),
        check(() => assert.deepEqual({ a: 1 }, { a: "1" })),
        check(() => assert.deepStrictEqual({ a: 1 }, { a: "1" })),
        check(() => assert.throws(() => { throw new TypeError("x"); }, TypeError)),
        check(() => assert.throws(() => { throw new Error("boom"); }, /boom/)),
        check(() => assert.throws(() => {})),
        check(() => assert.ok(0)),
        check(() => assert(true)),
        check(() => assert.match("abc", /b/)),
        check(() => assert.notStrictEqual(1, 1)),
        check(() => assert.equal(1, "1")),
        check(() => assert.strict.equal(1, "1")),
        check(() => assert.ifError(null)),
        check(() => assert.fail("nope")),
      ];
      out.rejects = await assert.rejects(Promise.reject(new Error("r")), /r/).then(() => "ok");
      out.path = [
        path.join("/a/b", "../c", "./d"),
        path.resolve("/x", "y", "..", "z"),
        path.relative("/a/b/c", "/a/d"),
        path.parse("/home/u/file.tar.gz"),
        path.format({ dir: "/d", name: "n", ext: ".e" }),
        path.normalize("a//b/../c/"),
        path.isAbsolute("./x"),
        path.extname("x.y.z"),
        path.basename("/p/q.js", ".js"),
        path.dirname("/p/q/r"),
        path.sep,
        path.delimiter,
      ];
      out.util = [
        util.format("%s %d %i %j %%", "s", 4.5, 4.5, { j: 1 }),
        util.format("a", "b", 3),
        util.types.isPromise(Promise.resolve()),
        util.types.isRegExp(/x/),
        util.isDeepStrictEqual({ a: 1 }, { a: 1 }),
        await util.promisify((v, cb) => cb(null, v + 1))(1),
      ];
      const emitter = new EventEmitter();
      const seen = [];
      emitter.on("e", (v) => seen.push(["on", v]));
      emitter.prependListener("e", (v) => seen.push(["prepend", v]));
      emitter.once("e", (v) => seen.push(["once", v]));
      emitter.emit("e", 1);
      emitter.emit("e", 2);
      out.events = [seen, emitter.listenerCount("e"), emitter.eventNames(),
        check(() => emitter.emit("error", new Error("unhandled"))), EventEmitter.defaultMaxListeners];
      out.consoleHas = ["log", "warn", "error", "info", "debug", "dir", "time", "timeEnd", "count", "group", "groupEnd", "assert", "trace"].every((k) => typeof console[k] === "function");
      out.process = [typeof process.pid, process.platform === (await import("node:os")).platform(),
        typeof process.hrtime.bigint(), process.argv.length > 0, typeof process.env.PATH,
        process.version.startsWith("v"), typeof process.memoryUsage().rss,
        process.exitCode === undefined || process.exitCode === null, typeof process.uptime()];
      out.module = [builtinModules.includes("fs"), isBuiltin("node:fs"), typeof (await import("node:module")).isBuiltin];
      out.misc = [qs.stringify({ a: 1, b: "x y" }), JSON.stringify(qs.parse("a=1&a=2&b=x+y")), ERR_PI_UNSUPPORTED];
      return JSON.stringify(out);
    },
  });
}
