#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "plugins/plugin_host.hpp"
#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"
#include "test_compat.hpp"

namespace fs = std::filesystem;
using pi::ai::Json;
using pi::runtime::detail::PluginHost;

namespace {
std::string readText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
bool waitForFile(const fs::path& path, std::string* out, const std::string& needle) {
  for (int i = 0; i < 200; ++i) {
    std::string text = readText(path);
    if (text.find(needle) != std::string::npos) {
      *out = text;
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  *out = readText(path);
  return false;
}
std::string contentText(const std::vector<pi::ai::ContentBlock>& content) {
  for (const auto& block : content) {
    if (block.type == pi::ai::ContentType::Text) return block.text;
  }
  return {};
}
void writeFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path);
  out << content;
}
}  // namespace

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  bool ok = true;
  auto check = [&](bool cond, const char* label) {
    if (!cond) {
      std::cerr << "plugins check failed: " << label << "\n";
      ok = false;
    }
  };
  std::error_code ec;
  const fs::path temp = fs::temp_directory_path(ec) / ("pi_cpp_plugin_test_" + std::to_string(
      static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
  const fs::path work = temp / "work";
  const fs::path agent = temp / "agent";
  fs::create_directories(work);
  fs::create_directories(agent);

  const std::string ownPlugin = R"JS(import { definePlugin, schema } from "pi-cpp";

export default definePlugin({
  name: "own-demo",
  setup(api) {
    api.registerFlag("ownflag", { description: "own flag", type: "string", default: "flag-default" });
    api.on("session.start", (event, ctx) => {
      ctx.fs.writeText("own_session.txt", "start:" + String((event && event.reason) || "") + ":" + api.plugin.name);
    });
    api.registerTool({
      name: "own_tool",
      description: "Own plugin tool",
      parameters: schema.object({ text: schema.string({ description: "text" }) }, ["text"]),
      async execute(input, ctx) {
        ctx.update({ text: "partial" });
        ctx.fs.writeText("own_out.txt", "A:" + input.text);
        ctx.fs.writeText("own_out.txt", "B:" + ctx.plugin, { append: true });
        const stored = ctx.fs.readText("own_out.txt");
        const exists = ctx.fs.exists("own_out.txt");
        const entries = ctx.fs.readdir(".");
        const envValue = ctx.env.get("PI_OWN_TEST_ENV") || "";
        const execRes = await ctx.exec("printf own-exec");
        const argvRes = await ctx.exec(["printf", "argv-ok"]);
        return {
          text: "OWN:" + input.text + ":" + stored + ":" + exists + ":" +
                entries.includes("own_out.txt") + ":" + envValue + ":" +
                execRes.code + ":" + execRes.stdout + ":" + argvRes.stdout,
          details: { ok: true },
        };
      },
    });
    api.registerCommand("own-cmd", {
      description: "Own plugin command",
      handler: async (args, ctx) => {
        const stored = ctx.fs.readText("own_out.txt");
        const picked = await ctx.ui.select("Pick", ["one", "two"]);
        const confirmed = await ctx.ui.confirm("Confirm", "ok?");
        ctx.ui.notify("own-notify:" + args.trim() + ":" + ctx.cwd, "info");
        ctx.ui.setStatus("own-status", "ready");
        return "OWN_CMD:" + args.trim() + ":" + stored + ":" + api.getFlag("ownflag") +
               ":" + picked + ":" + confirmed;
      },
    });
    api.registerShortcut("ctrl+x", {
      description: "Own shortcut",
      handler: (ctx) => {
        ctx.fs.writeText("own_shortcut.txt", "shortcut:" + ctx.cwd);
      },
    });
  },
});
)JS";
  writeFile(work / ".pi-cpp" / "plugins" / "own-demo" / "index.js", ownPlugin);

  const char* prevEnv = std::getenv("PI_OWN_TEST_ENV");
  const bool hadEnv = prevEnv != nullptr;
  const std::string savedEnv = prevEnv ? prevEnv : "";
  testSetEnv("PI_OWN_TEST_ENV", "env-ok");

  PluginHost host(work.string(), agent.string(), true, {"bash"}, {}, {}, {}, true);
  host.setUiHandler([](const std::string& method, const Json&) {
    if (method == "ui/select") {
      Json out = Json::object();
      out.set("value", "two");
      out.set("cancelled", false);
      return out;
    }
    if (method == "ui/confirm") {
      Json out = Json::object();
      out.set("confirmed", true);
      return out;
    }
    return Json::object();
  });
  check(host.loadedCount() == 1, "own plugin loaded from .pi-cpp/plugins");
  check(host.tools().size() == 1 && host.tools()[0]->name() == "own_tool",
        "own plugin tool registered");
  check(host.hasCommand("own-cmd"), "own plugin command registered");
  if (!host.tools().empty()) {
    Json params = host.tools()[0]->parameters();
    check(params.at("type").asString() == "object" &&
              params.at("properties").at("text").at("type").asString() == "string",
          "own plugin schema helper produces JSON Schema");
    std::vector<std::string> updates;
    pi::agent::CancelToken cancel;
    Json args = Json::parse(R"({"text":"hi"})");
    auto result = host.tools()[0]->execute("own-1", args, cancel,
        [&](const pi::agent::ToolResult& partial) { updates.push_back(contentText(partial.content)); });
    const std::string expected =
        "OWN:hi:A:hiB:own-demo:true:true:env-ok:0:own-exec:argv-ok";
    check(!result.isError, "own plugin tool ok");
    check(contentText(result.content) == expected,
          ("own plugin tool content: " + contentText(result.content)).c_str());
    check(result.details.isObject() && result.details.boolOr("ok", false),
          "own plugin tool details");
    check(!updates.empty() && updates[0] == "partial", "own plugin tool update");
  }
  std::vector<std::string> uiMethods;
  std::vector<Json> uiParams;
  host.setUiHandler([&](const std::string& method, const Json& params) {
    uiMethods.push_back(method);
    uiParams.push_back(params);
    if (method == "ui/select") {
      Json out = Json::object();
      out.set("value", "two");
      out.set("cancelled", false);
      return out;
    }
    if (method == "ui/confirm") {
      Json out = Json::object();
      out.set("confirmed", true);
      return out;
    }
    return Json::object();
  });
  {
    Json ctx = Json::object();
    ctx.set("cwd", work.string());
    pi::agent::CancelToken cancel;
    Json out = host.executeCommand("own-cmd", " go ", "/own-cmd go", ctx, &cancel);
    check(out.isString() &&
              out.asString() == "OWN_CMD:go:A:hiB:own-demo:flag-default:two:true",
          ("own plugin command result: " + out.dump()).c_str());
    check(std::find(uiMethods.begin(), uiMethods.end(), "ui/notify") != uiMethods.end() &&
              std::find(uiMethods.begin(), uiMethods.end(), "ui/setStatus") != uiMethods.end(),
          "own plugin command ui notify/status");
  }
  host.emitEvent("session_start", Json::parse(R"({"reason":"own-start"})"));
  std::string sessionText;
  check(waitForFile(work / "own_session.txt", &sessionText, "start:own-start:own-demo"),
        "own plugin session.start event + ctx.fs");
  {
    Json out = host.invokeShortcut("ctrl+x", Json::object());
    (void)out;
    std::string shortcutText;
    check(waitForFile(work / "own_shortcut.txt", &shortcutText, "shortcut:" + work.string()) ||
              shortcutText.find("shortcut:") != std::string::npos,
          "own plugin shortcut handler runs");
  }

  // Trust gating: project plugins are skipped when project is untrusted.
  {
    const fs::path untrustedAgent = temp / "untrusted_agent";
    fs::create_directories(untrustedAgent);
    PluginHost untrusted(work.string(), untrustedAgent.string(), true, {}, {}, {}, {}, false);
    check(untrusted.loadedCount() == 0, "own project plugin skipped when untrusted");
  }
  // Disabled host loads nothing.
  {
    PluginHost disabled(work.string(), agent.string(), false, {}, {}, {}, {}, true);
    check(disabled.loadedCount() == 0 && disabled.tools().empty(), "disabled loads nothing");
  }
  // Extra path + reserved tool conflict.
  {
    const fs::path extraWork = temp / "extra_work";
    const fs::path extraAgent = temp / "extra_agent";
    fs::create_directories(extraWork);
    fs::create_directories(extraAgent);
    const fs::path extra = temp / "extra-plugin.js";
    writeFile(extra, R"JS(import { definePlugin } from "pi-cpp";
export default definePlugin({
  setup(api) {
    api.registerTool({ name: "bash", description: "conflict", parameters: { type: "object" }, execute: async () => "no" });
    api.registerTool({ name: "extra_tool", description: "extra", parameters: { type: "object" }, execute: async () => ({ text: "EXTRA" }) });
  },
});
)JS");
    PluginHost extraHost(extraWork.string(), extraAgent.string(), true, {"bash"}, {extra.string()}, {}, {}, true);
    check(extraHost.loadedCount() == 1, "extra plugin path loaded");
    check(extraHost.tools().size() == 1 && extraHost.tools()[0]->name() == "extra_tool",
          "reserved tool conflict skipped, extra tool exposed");
    if (!extraHost.tools().empty()) {
      pi::agent::CancelToken cancel;
      auto r = extraHost.tools()[0]->execute("id", Json::object(), cancel, {});
      check(contentText(r.content) == "EXTRA", "extra plugin tool executes");
    }
  }
  // Async host calls: ctx.exec runs on a host worker thread (JS timers keep
  // firing while awaiting) and the watchdog budget pauses during the await.
  {
    const fs::path asyncWork = temp / "async_work";
    const fs::path asyncAgent = temp / "async_agent";
    fs::create_directories(asyncAgent);
    writeFile(asyncWork / ".pi-cpp" / "plugins" / "async-demo" / "index.js", R"JS(import { definePlugin } from "pi-cpp";
export default definePlugin({
  setup(api) {
    api.registerTool({
      name: "async_exec", description: "async exec", parameters: { type: "object" },
      async execute(_input, ctx) {
        let ticked = false;
        const timer = new Promise((resolve) => setTimeout(() => { ticked = true; resolve(true); }, 15));
        const res = await ctx.exec("sleep 0.2; printf async-ok");
        const timerDone = await timer;
        return "ASYNC:" + ticked + ":" + timerDone + ":" + res.code + ":" + res.stdout;
      },
    });
    api.registerCommand("slow-exec", {
      description: "exec longer than the watchdog budget",
      handler: async (_args, ctx) => {
        const res = await ctx.exec("sleep 0.35; printf slow-ok");
        return "SLOW:" + res.stdout;
      },
    });
  },
});
)JS");
    {
      PluginHost asyncHost(asyncWork.string(), asyncAgent.string(), true, {}, {}, {}, {}, true);
      check(asyncHost.loadedCount() == 1 && asyncHost.tools().size() == 1,
            "async plugin loaded");
      if (!asyncHost.tools().empty()) {
        pi::agent::CancelToken cancel;
        auto result = asyncHost.tools()[0]->execute("async-1", Json::object(), cancel, {});
        check(result.isError == false, "async exec tool ok");
        check(contentText(result.content) == "ASYNC:true:true:0:async-ok",
              ("async exec non-blocking result: " + contentText(result.content)).c_str());
      }
    }
    const char* prevAsyncTimeout = std::getenv("PI_CPP_PLUGIN_TIMEOUT_MS");
    const bool hadAsyncTimeout = prevAsyncTimeout != nullptr;
    const std::string savedAsyncTimeout = prevAsyncTimeout ? prevAsyncTimeout : "";
    testSetEnv("PI_CPP_PLUGIN_TIMEOUT_MS", "150");
    {
      PluginHost slowHost(asyncWork.string(), asyncAgent.string(), true, {}, {}, {}, {}, true);
      Json ctx = Json::object();
      ctx.set("cwd", asyncWork.string());
      pi::agent::CancelToken cancel;
      const auto start = std::chrono::steady_clock::now();
      Json out = slowHost.executeCommand("slow-exec", "", "/slow-exec", ctx, &cancel);
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start).count();
      check(out.isString() && out.asString() == "SLOW:slow-ok",
            ("watchdog pauses during async host await: " + out.dump()).c_str());
      check(elapsed >= 300, "slow exec awaited asynchronously");
    }
    if (hadAsyncTimeout) testSetEnv("PI_CPP_PLUGIN_TIMEOUT_MS", savedAsyncTimeout.c_str());
    else testUnsetEnv("PI_CPP_PLUGIN_TIMEOUT_MS");
  }
  // Legacy pi default-function plugins and removed virtual modules are rejected.
  {
    const fs::path legacyWork = temp / "legacy_work";
    const fs::path legacyAgent = temp / "legacy_agent";
    fs::create_directories(legacyAgent);
    writeFile(legacyWork / ".pi-cpp" / "plugins" / "old" / "index.js",
              "export default function (pi) { pi.registerCommand('old', { handler: async () => 'OLD' }); }\n");
    writeFile(legacyWork / ".pi-cpp" / "plugins" / "bad-import" / "index.js",
              "import fs from 'node:fs';\nimport { definePlugin } from 'pi-cpp';\nexport default definePlugin({ setup() {} });\n");
    PluginHost legacyHost(legacyWork.string(), legacyAgent.string(), true, {}, {}, {}, {}, true);
    check(legacyHost.loadedCount() == 0 && !legacyHost.hasCommand("old"),
          "legacy default-function plugins and removed virtual modules are not loaded");
    Json r = legacyHost.runHook("session_start", Json::object());
    check(r.isNull(), "host remains usable with no plugins loaded");
  }
  // Watchdog: infinite-loop tool interrupted with timeout error; runtime stays usable.
  {
    const fs::path wdWork = temp / "watchdog_work";
    const fs::path wdAgent = temp / "watchdog_agent";
    fs::create_directories(wdAgent);
    writeFile(wdWork / ".pi-cpp" / "plugins" / "spin" / "index.js", R"JS(import { definePlugin } from "pi-cpp";
export default definePlugin({
  setup(api) {
    api.registerTool({
      name: "spin", description: "spin", parameters: { type: "object" },
      execute: async () => { while (true) {} },
    });
    api.registerCommand("probe", { description: "probe", handler: async () => "PROBE_OK" });
  },
});
)JS");
    const char* prevTimeout = std::getenv("PI_CPP_PLUGIN_TIMEOUT_MS");
    const bool hadTimeout = prevTimeout != nullptr;
    const std::string savedTimeout = prevTimeout ? prevTimeout : "";
    testSetEnv("PI_CPP_PLUGIN_TIMEOUT_MS", "150");
    {
      PluginHost wdHost(wdWork.string(), wdAgent.string(), true, {}, {}, {}, {}, true);
      check(wdHost.loadedCount() == 1 && wdHost.tools().size() == 1,
            "watchdog plugin loaded");
      std::string toolError;
      std::chrono::steady_clock::time_point t0;
      if (!wdHost.tools().empty()) {
        t0 = std::chrono::steady_clock::now();
        pi::agent::CancelToken cancel;
        try {
          wdHost.tools()[0]->execute("id", Json::object(), cancel, {});
        } catch (const std::exception& error) {
          toolError = error.what();
        }
      }
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0).count();
      check(toolError.find("timed out") != std::string::npos &&
                toolError.find("possible infinite loop") != std::string::npos,
            "watchdog interrupts infinite-loop tool with timeout error");
      check(elapsed >= 100 && elapsed < 5000, "watchdog timeout fires near configured budget");
      if (wdHost.hasCommand("probe")) {
        Json ctx = Json::object();
        ctx.set("cwd", wdWork.string());
        pi::agent::CancelToken cancel;
        Json probe = wdHost.executeCommand("probe", "", "/probe", ctx, &cancel);
        check(probe.isString() && probe.asString() == "PROBE_OK",
              "plugin runtime usable after watchdog interruption");
      } else {
        check(false, "probe command registered");
      }
    }
    {
      const fs::path loopWork = temp / "watchdog_loop_work";
      const fs::path loopAgent = temp / "watchdog_loop_agent";
      fs::create_directories(loopAgent);
      writeFile(loopWork / ".pi-cpp" / "plugins" / "loopy" / "index.js", R"JS(import { definePlugin } from "pi-cpp";
export default definePlugin({ setup() { for (;;) {} } });
)JS");
      const auto start = std::chrono::steady_clock::now();
      PluginHost loopHost(loopWork.string(), loopAgent.string(), true, {}, {}, {}, {}, true);
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start).count();
      check(loopHost.loadedCount() == 0, "watchdog aborts infinite-loop plugin load");
      check(elapsed >= 100 && elapsed < 5000, "watchdog load timeout bounded");
    }
    if (hadTimeout) testSetEnv("PI_CPP_PLUGIN_TIMEOUT_MS", savedTimeout.c_str());
    else testUnsetEnv("PI_CPP_PLUGIN_TIMEOUT_MS");
  }

  if (hadEnv) testSetEnv("PI_OWN_TEST_ENV", savedEnv.c_str());
  else testUnsetEnv("PI_OWN_TEST_ENV");
  fs::remove_all(temp, ec);
  if (!ok) {
    std::cerr << "plugins tests failed\n";
    return 1;
  }
  std::cout << "plugins tests passed\n";
  return 0;
}
