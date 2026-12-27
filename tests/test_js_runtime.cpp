#include <iostream>
#include <string>
#include <vector>

#include "js_runtime.hpp"
#include "pi/ai/json.hpp"

using pi::ai::Json;
using pi::runtime::js::JsError;
using pi::runtime::js::JsRuntime;
using pi::runtime::js::JsValue;

int main() {
  bool ok = true;
  auto check = [&](bool condition, const char* label) {
    if (!condition) {
      std::cerr << "js runtime check failed: " << label << "\n";
      ok = false;
    }
  };

  try {
    JsRuntime rt;

    // Basic evaluation and JSON conversion.
    Json v = rt.toJson(rt.eval("1 + 2 * 3"));
    check(v.isInt() && v.asInt() == 7, "eval integer arithmetic");

    v = rt.toJson(rt.eval("'hello' + ' ' + 'world'"));
    check(v.isString() && v.asString() == "hello world", "eval string concatenation");

    v = rt.toJson(rt.eval("({a: 1, b: [true, null, 'x'], c: {d: 2.5}})"));
    check(v.isObject(), "eval object");
    check(v.at("a").asInt() == 1, "object int member");
    check(v.at("b").isArray() && v.at("b").asArray().size() == 3, "object array member");
    check(v.at("b").asArray()[0].asBool(), "array bool");
    check(v.at("b").asArray()[1].isNull(), "array null");
    check(v.at("b").asArray()[2].asString() == "x", "array string");
    check(v.at("c").at("d").asDouble() == 2.5, "nested double");

    // RAII value semantics: copy duplicates a ref, move transfers, release hands off.
    {
      JsValue original = rt.eval("({x: 1, y: [2, 3]})");
      JsValue copy = original;
      JsValue moved = std::move(copy);
      check(!copy.valid(), "moved-from JsValue is invalid");
      check(rt.toJson(moved).at("x").asInt() == 1, "moved JsValue still usable");
      Json copyJson = rt.toJson(original);
      check(copyJson.at("y").asArray().size() == 2, "copy shares original value");
      JSValue released = moved.release();
      check(!moved.valid(), "released JsValue is invalid");
      check(JS_IsObject(released), "released raw value valid");
      JS_FreeValue(rt.context(), released);
      JsValue borrowed = JsValue::borrow(rt.context(), original.raw());
      check(rt.toJson(borrowed).at("x").asInt() == 1, "borrowed JsValue usable");
    }
    {
      JsRuntime other;
      JsValue foreign = other.eval("42");
      bool rejected = false;
      try {
        rt.toJson(foreign);
      } catch (const JsError&) {
        rejected = true;
      }
      check(rejected, "cross-context conversion rejected");
    }
    {
      JsValue text = rt.eval("({toString() { return 'stringified'; }})");
      check(rt.toString(text) == "stringified", "toString conversion");
    }

    // Json -> JS -> Json roundtrip preserves structure and types.
    const Json input = Json::parse(
        R"({"text":"hi\u0000there","n":42,"big":9007199254740991,"f":1.5,"flag":true,"nil":null,"arr":[1,"two",{"k":"v"}]})");
    JsValue js = rt.fromJson(input);
    Json roundtrip = rt.toJson(js);
    check(roundtrip.dump() == input.dump(), "json roundtrip dump equal");

    const Json nested = Json::parse(R"({"a":{"b":[1,2,{"c":false}]},"empty":{},"list":[]})");
    check(rt.toJson(rt.fromJson(nested)).dump() == nested.dump(), "nested json roundtrip");

    // fromJson values are usable from JS.
    rt.eval("globalThis.received = null;");
    {
      JsValue global = rt.globalObject();
      JsValue converted = rt.fromJson(input);
      check(JS_SetPropertyStr(rt.context(), global.raw(), "received", converted.release()) >= 0,
            "set global received");
    }
    Json received = rt.toJson(rt.eval("globalThis.received"));
    check(received.dump() == input.dump(), "fromJson usable from JS");

    // Promise microtasks.
    rt.eval(
        "globalThis.promiseResult = 0;"
        "Promise.resolve(41).then(v => { globalThis.promiseResult = v + 1; });");
    check(rt.runPendingJobs(), "promise job ran");
    check(rt.toJson(rt.eval("globalThis.promiseResult")).asInt() == 42, "promise result");

    // Chained promises and error propagation in jobs.
    rt.eval(
        "globalThis.chain = 0;"
        "Promise.resolve(1).then(v => v + 1).then(v => { globalThis.chain = v * 10; });");
    rt.runPendingJobs();
    check(rt.toJson(rt.eval("globalThis.chain")).asInt() == 20, "promise chain result");

    // setTimeout with arguments + microtask scheduled from the timer callback.
    rt.eval(
        "globalThis.timerResult = '';"
        "globalThis.timerChained = false;"
        "setTimeout((a, b) => {"
        "  globalThis.timerResult = a + b;"
        "  Promise.resolve().then(() => { globalThis.timerChained = true; });"
        "}, 0, 'x', 'y');");
    std::size_t steps = rt.runUntilIdle();
    check(steps >= 1, "runUntilIdle ran timer");
    check(rt.toJson(rt.eval("globalThis.timerResult")).asString() == "xy", "timer args");
    check(rt.toJson(rt.eval("globalThis.timerChained")).asBool(), "timer microtask");

    // clearTimeout cancels a pending callback.
    rt.eval(
        "globalThis.canceled = false;"
        "const cancelId = setTimeout(() => { globalThis.canceled = true; }, 0);"
        "clearTimeout(cancelId);");
    rt.runUntilIdle();
    check(!rt.toJson(rt.eval("globalThis.canceled")).asBool(), "clearTimeout cancels timer");

    // Nested timers execute in order and terminate.
    rt.eval(
        "globalThis.order = [];"
        "setTimeout(() => {"
        "  globalThis.order.push('first');"
        "  setTimeout(() => globalThis.order.push('second'), 0);"
        "}, 0);");
    rt.runUntilIdle();
    Json order = rt.toJson(rt.eval("globalThis.order"));
    check(order.isArray() && order.asArray().size() == 2 &&
              order.asArray()[0].asString() == "first" &&
              order.asArray()[1].asString() == "second",
          "nested timer order");

    // Delayed timer is waited for by runUntilIdle (exercises the sleep path).
    rt.eval(
        "globalThis.delayed = false;"
        "setTimeout(() => { globalThis.delayed = true; }, 5);");
    rt.runUntilIdle();
    check(rt.toJson(rt.eval("globalThis.delayed")).asBool(), "delayed timer fired");

    // Error exception message/stack.
    bool threw = false;
    try {
      rt.eval("throw new Error('boom')", "boom.js");
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("boom") != std::string::npos, "error message");
      check(std::string(e.what()).find("boom") != std::string::npos, "error stack");
      check(e.stack().find("boom.js") != std::string::npos, "error stack filename");
    }
    check(threw, "throw propagates as JsError");

    // Syntax error propagates as JsError and runtime remains usable.
    threw = false;
    try {
      rt.eval("function (", "syntax.js");
    } catch (const JsError& e) {
      threw = true;
      check(!std::string(e.what()).empty(), "syntax error message");
    }
    check(threw, "syntax error propagates");
    check(rt.toJson(rt.eval("40 + 2")).asInt() == 42, "runtime usable after syntax error");

    // Undefined/function/symbol members follow JSON.stringify semantics.
    Json shaped = rt.toJson(
        rt.eval("({a: 1, b: undefined, c: function(){}, d: [undefined, function(){}, 2]})"));
    check(shaped.has("a") && shaped.at("a").asInt() == 1, "defined property kept");
    check(!shaped.has("b") && !shaped.has("c"), "undefined/function properties omitted");
    const auto& arr = shaped.at("d").asArray();
    check(arr.size() == 3 && arr[0].isNull() && arr[1].isNull() && arr[2].asInt() == 2,
          "undefined/function array entries become null");

    // BigInt is rejected.
    threw = false;
    try {
      rt.toJson(rt.eval("1n"));
    } catch (const JsError& e) {
      threw = true;
    }
    check(threw, "bigint rejected");

    // Deep/cyclic objects are rejected by depth guard.
    threw = false;
    try {
      rt.toJson(rt.eval("(() => { const a = {}; a.self = a; return a; })()"));
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("nesting") != std::string::npos, "cycle depth error");
    }
    check(threw, "cyclic object rejected");

    // Getter that throws propagates as JsError.
    threw = false;
    try {
      rt.toJson(rt.eval("({get bad() { throw new Error('getter boom'); }})"));
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("getter boom") != std::string::npos, "getter error message");
    }
    check(threw, "getter exception propagates");

    // Timer callback exception propagates and leaves runtime usable.
    threw = false;
    try {
      rt.eval("setTimeout(() => { throw new Error('timer boom'); }, 0);");
      rt.runUntilIdle();
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("timer boom") != std::string::npos, "timer error message");
    }
    check(threw, "timer callback exception propagates");
    check(rt.toJson(rt.eval("6 * 7")).asInt() == 42, "runtime usable after timer error");

    // Cooperative interruption.
    rt.requestInterrupt();
    threw = false;
    try {
      rt.eval("while (true) {}", "spin.js");
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("interrupt") != std::string::npos ||
                std::string(e.stack()).find("interrupt") != std::string::npos,
            "interrupt error message");
    }
    check(threw, "interrupt aborts busy loop");
    rt.clearInterrupt();
    check(rt.toJson(rt.eval("21 * 2")).asInt() == 42, "runtime usable after interrupt");

    // setTimeout rejects non-function callbacks.
    threw = false;
    try {
      rt.eval("setTimeout(123, 0)");
    } catch (const JsError& e) {
      threw = true;
      check(std::string(e.what()).find("function") != std::string::npos, "setTimeout type error");
    }
    check(threw, "setTimeout non-function rejected");

    // Memory limit can be configured (a tiny limit rejects allocations).
    {
      JsRuntime limited(1024 * 1024);
      check(limited.toJson(limited.eval("2 + 2")).asInt() == 4, "limited runtime works");
      limited.setMemoryLimit(256 * 1024);
      threw = false;
      try {
        limited.eval("const a = []; for (let i = 0; i < 200000; i++) a.push('x' + i);");
      } catch (const JsError& e) {
        threw = true;
      }
      check(threw, "memory limit triggers error");
    }

    // Destroying a runtime with pending timers must release values cleanly.
    {
      JsRuntime pending_timer;
      pending_timer.eval("setTimeout(() => {}, 10000);");
    }

    // Module evaluation (basic exports; M1 adds the host module loader).
    {
      JsRuntime mod_rt;
      mod_rt.evalModule("export const answer = 42;", "mod.js");
      mod_rt.runPendingJobs();
    }
  } catch (const std::exception& e) {
    std::cerr << "js runtime test unexpected exception: " << e.what() << "\n";
    return 1;
  }

  if (!ok) {
    std::cerr << "js runtime tests failed\n";
    return 1;
  }
  std::cout << "js runtime tests passed\n";
  return 0;
}
