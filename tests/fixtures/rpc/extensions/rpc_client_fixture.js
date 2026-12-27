import * as nodeFs from "node:fs";
import * as nodePath from "node:path";
import { RpcClient } from "@earendil-works/pi-coding-agent";
import { RpcClient as EntryRpcClient, RPC_ENTRY } from "@earendil-works/pi-coding-agent/rpc-entry";

export default function (pi) {
  pi.registerCommand("rpcconf-client", {
    description: "RpcClient conformance fixture",
    handler: async (_args, ctx) => {
      if (RpcClient !== EntryRpcClient || RPC_ENTRY !== true) throw new Error("rpc-entry export mismatch");
      const binary = process.env.PI_CPP_TEST_BIN;
      if (!binary) throw new Error("PI_CPP_TEST_BIN is not set");
      const agentDir = process.env.PI_CPP_TEST_AGENT_DIR;
      const workDir = process.cwd();
      const args = ["--agent-dir", agentDir, "--no-session", "--no-extensions", "--no-skills",
        "--no-prompt-templates", "--no-mcp", "--no-context-files"];
      const client = new RpcClient({ cliPath: binary, cwd: workDir, args });
      await client.start();
      const state = await client.getState();
      const models = await client.getAvailableModels();
      const commands = await client.getCommands();
      const entries = await client.getEntries();
      const tree = await client.getTree();
      const queue = await client.clearQueue();
      const events = await client.promptAndWait("Reply with the single token: pong", undefined, 8000);
      const messages = await client.getMessages();
      const last = await client.getLastAssistantText();
      await client.stop();

      const exitScript = nodePath.join(agentDir, "rpc-exit-fixture.mjs");
      nodeFs.writeFileSync(exitScript, "process.stdin.once('data', () => process.exit(43));\n");
      const exitClient = new RpcClient({ cliPath: exitScript });
      let exitError = "";
      try {
        await exitClient.start();
        await exitClient.getCommands();
      } catch (error) {
        exitError = String(error && error.message ? error.message : error);
      } finally {
        try { await exitClient.stop(); } catch (_) {}
      }

      const lineScript = nodePath.join(agentDir, "rpc-jsonl-fixture.mjs");
      nodeFs.writeFileSync(lineScript, [
        "let buffer = '';",
        "process.stdin.on('data', (chunk) => {",
        "  buffer += chunk.toString('utf8');",
        "  let idx;",
        "  while ((idx = buffer.indexOf('\\n')) !== -1) {",
        "    const line = buffer.slice(0, idx); buffer = buffer.slice(idx + 1);",
        "    const msg = JSON.parse(line);",
        "    if (msg.type === 'get_state') {",
        "      const sep = String.fromCharCode(0x2028);",
        "      process.stdout.write(JSON.stringify({ type: 'fixture_event', value: 'a' + sep + 'b' }) + '\\r\\n');",
        "      process.stdout.write(JSON.stringify({ id: msg.id, type: 'response', command: 'get_state', success: true, data: { ok: true } }) + '\\n');",
        "    }",
        "  }",
        "});",
        "process.stdin.on('end', () => process.exit(0));",
        ""].join("\n"));
      const lineClient = new RpcClient({ cliPath: lineScript });
      const seenEvents = [];
      lineClient.onEvent((event) => seenEvents.push(event));
      await lineClient.start();
      const lineState = await lineClient.getState();
      await lineClient.stop();
      const jsonlValue = seenEvents.length > 0 ? seenEvents[0].value : "";

      const summary = JSON.stringify({
        nestedStateModel: state && state.model && state.model.id,
        modelCount: models.length,
        commandIsArray: Array.isArray(commands),
        entriesKeys: Object.keys(entries).sort(),
        treeKeys: Object.keys(tree).sort(),
        queueKeys: Object.keys(queue).sort(),
        settled: events.some((e) => e && e.type === "agent_settled"),
        messageCount: messages.length,
        lastText: last,
        exitErrorMatched: /Agent process exited \(code=43 signal=null\)/.test(exitError),
        exitError,
        lineStateOk: !!(lineState && lineState.ok),
        jsonlValue,
        jsonlLength: jsonlValue.length,
      });
      return { prompt: "RCLIENT|" + summary };
    },
  });
}
