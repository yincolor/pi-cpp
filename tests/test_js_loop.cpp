#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "js_loop.hpp"
#include "pi/ai/json.hpp"

using pi::ai::Json;
using pi::runtime::js::JsError;
using pi::runtime::js::JsLoop;
using pi::runtime::js::JsRuntime;
using pi::runtime::js::PromiseResolver;

int main() {
  bool ok = true;
  auto check = [&](bool cond, const char* label) {
    if (!cond) {
      std::cerr << "js_loop check failed: " << label << "\n";
      ok = false;
    }
  };

  try {
    JsLoop loop;

    // Basic synchronous call from a foreign thread.
    Json value = loop.callSync([](JsRuntime& rt) {
      return rt.toJson(rt.eval("20 + 22"));
    });
    check(value.isInt() && value.asInt() == 42, "callSync eval result");

    const bool on_loop = loop.callSync([&](JsRuntime&) {
      return std::this_thread::get_id() == loop.loopThreadId();
    });
    check(on_loop, "task runs on loop thread");

    // post + ordering with runSync.
    std::atomic<int> counter{0};
    loop.post([&](JsRuntime& rt) {
      rt.eval("1 + 1");
      counter.fetch_add(1);
    });
    loop.runSync([&](JsRuntime&) {
      check(counter.load() == 1, "posted task ran before runSync");
      check(loop.isLoopThread(), "runSync runs on loop thread");
    });

    // Exceptions from tasks propagate to callers.
    bool threw = false;
    try {
      loop.callSync([](JsRuntime&) { throw std::runtime_error("task boom"); });
    } catch (const std::runtime_error& e) {
      threw = std::string(e.what()) == "task boom";
    }
    check(threw, "task C++ exception propagates");

    threw = false;
    try {
      loop.callSync([](JsRuntime& rt) { rt.eval("throw new Error('js boom')"); });
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("js boom") != std::string::npos;
    }
    check(threw, "task JS exception propagates as JsError");

    // Timers fire on the loop thread and update JS state.
    loop.runSync([](JsRuntime& rt) {
      rt.eval("globalThis.timerHit = 0; setTimeout(() => { globalThis.timerHit = 7; }, 5);");
    });
    bool timer_ok = false;
    for (int i = 0; i < 100; ++i) {
      const int hit = loop.callSync([](JsRuntime& rt) {
        return static_cast<int>(rt.toJson(rt.eval("globalThis.timerHit")).asInt());
      });
      if (hit == 7) {
        timer_ok = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    check(timer_ok, "timer fired on loop");

    // Timers can be awaited through repeated setTimeout polling from JS.
    loop.runSync([](JsRuntime& rt) {
      rt.eval(
          "globalThis.ticks = 0;"
          "function tick() { globalThis.ticks++; if (globalThis.ticks < 3) setTimeout(tick, 1); }"
          "setTimeout(tick, 1);");
    });
    bool ticks_ok = false;
    for (int i = 0; i < 100; ++i) {
      const int ticks = loop.callSync([](JsRuntime& rt) {
        return static_cast<int>(rt.toJson(rt.eval("globalThis.ticks")).asInt());
      });
      if (ticks >= 3) {
        ticks_ok = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    check(ticks_ok, "nested timers ran");

    // Async promise resolve from the calling thread.
    {
      PromiseResolver resolver;
      loop.runSync([&](JsRuntime& rt) {
        auto promise = loop.newPromise(&resolver);
        auto global = rt.globalObject();
        JS_SetPropertyStr(rt.context(), global.raw(), "__p", promise.release());
        rt.eval("globalThis.out = 0; __p.then(v => { globalThis.out = v + 1; });");
      });
      check(resolver.valid(), "resolver valid");
      resolver.resolve(Json(41));
      Json out = loop.callSync([](JsRuntime& rt) {
        return rt.toJson(rt.eval("globalThis.out"));
      });
      check(out.isInt() && out.asInt() == 42, "async promise resolution");
    }

    // Async promise reject from the calling thread.
    {
      PromiseResolver resolver;
      loop.runSync([&](JsRuntime& rt) {
        auto promise = loop.newPromise(&resolver);
        auto global = rt.globalObject();
        JS_SetPropertyStr(rt.context(), global.raw(), "__p2", promise.release());
        rt.eval("globalThis.err = ''; __p2.catch(e => { globalThis.err = e.message; });");
      });
      resolver.reject("bad news");
      Json err = loop.callSync([](JsRuntime& rt) {
        return rt.toJson(rt.eval("globalThis.err"));
      });
      check(err.isString() && err.asString() == "bad news", "async promise rejection");
    }

    // Resolve a copied/moved resolver from another thread while main thread waits.
    {
      PromiseResolver resolver;
      loop.runSync([&](JsRuntime& rt) {
        auto promise = loop.newPromise(&resolver);
        auto global = rt.globalObject();
        JS_SetPropertyStr(rt.context(), global.raw(), "__p3", promise.release());
        rt.eval("globalThis.threadOut = 0; __p3.then(v => { globalThis.threadOut = v; });");
      });
      PromiseResolver moved = std::move(resolver);
      check(!resolver.valid() && moved.valid(), "resolver move semantics");
      std::thread setter([&] { moved.resolve(Json("from-thread")); });
      setter.join();
      Json out = loop.callSync([](JsRuntime& rt) {
        return rt.toJson(rt.eval("globalThis.threadOut"));
      });
      check(out.isString() && out.asString() == "from-thread", "cross-thread promise resolve");
    }

    // Calling a resolve handle twice is a no-op the second time.
    {
      PromiseResolver resolver;
      loop.runSync([&](JsRuntime& rt) {
        auto promise = loop.newPromise(&resolver);
        auto global = rt.globalObject();
        JS_SetPropertyStr(rt.context(), global.raw(), "__p4", promise.release());
        rt.eval("globalThis.doubleOut = 0; __p4.then(v => { globalThis.doubleOut = v; });");
      });
      resolver.resolve(Json(1));
      resolver.resolve(Json(2));
      Json out = loop.callSync([](JsRuntime& rt) {
        return rt.toJson(rt.eval("globalThis.doubleOut"));
      });
      check(out.asInt() == 1, "double resolve ignored");
    }

    // Uncaught timer exception reaches the error handler and loop remains usable.
    {
      std::mutex mu;
      std::condition_variable cv;
      std::string captured;
      loop.setErrorHandler([&](const std::string& message) {
        std::lock_guard<std::mutex> lock(mu);
        captured = message;
        cv.notify_all();
      });
      loop.runSync([](JsRuntime& rt) {
        rt.eval("setTimeout(() => { throw new Error('timer err'); }, 0);");
      });
      {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait_for(lock, std::chrono::seconds(2), [&] {
          return captured.find("timer err") != std::string::npos;
        });
        check(captured.find("timer err") != std::string::npos, "timer error handler");
      }
      loop.setErrorHandler(nullptr);
      Json still = loop.callSync([](JsRuntime& rt) { return rt.toJson(rt.eval("6 * 7")); });
      check(still.asInt() == 42, "loop usable after timer error");
    }

    // Thread-safe cooperative interruption of a busy JS loop.
    {
      std::promise<std::string> result_promise;
      auto result_future = result_promise.get_future();
      loop.post([&](JsRuntime& rt) {
        try {
          rt.eval("while (true) {}", "busy.js");
          result_promise.set_value("");
        } catch (const JsError& e) {
          result_promise.set_value(e.what());
        } catch (const std::exception& e) {
          result_promise.set_value(e.what());
        }
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      loop.requestInterrupt();
      check(result_future.wait_for(std::chrono::seconds(3)) == std::future_status::ready,
            "busy loop interrupted promptly");
      if (result_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        const std::string message = result_future.get();
        check(message.find("interrupt") != std::string::npos, "interrupt error message");
      }
      loop.clearInterrupt();
      Json recovered = loop.callSync([](JsRuntime& rt) { return rt.toJson(rt.eval("3 * 3")); });
      check(recovered.asInt() == 9, "loop usable after interrupt");
    }

    // Resolving after stop is a no-op and stop is idempotent.
    {
      PromiseResolver resolver;
      loop.runSync([&](JsRuntime& rt) {
        auto promise = loop.newPromise(&resolver);
        auto global = rt.globalObject();
        JS_SetPropertyStr(rt.context(), global.raw(), "__p5", promise.release());
      });
      loop.stop();
      loop.stop();
      check(loop.isStopped(), "loop stopped");
      resolver.resolve(Json(1));
      bool stopped_throw = false;
      try {
        loop.callSync([](JsRuntime& rt) { return rt.toJson(rt.eval("1")); });
      } catch (const std::exception&) {
        stopped_throw = true;
      }
      check(stopped_throw, "callSync after stop throws");
    }
  } catch (const std::exception& e) {
    std::cerr << "js_loop test unexpected exception: " << e.what() << "\n";
    return 1;
  }

  if (!ok) {
    std::cerr << "js_loop tests failed\n";
    return 1;
  }
  std::cout << "js_loop tests passed\n";
  return 0;
}
