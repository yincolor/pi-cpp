export default function (pi) {
  pi.registerCommand("rpcconf-ui", {
    description: "RPC extension UI conformance fixture",
    handler: async (_args, ctx) => {
      const aborted = { aborted: true };
      const preSelect = await ctx.ui.select("aborted select", ["a"], { signal: aborted });
      const preConfirm = await ctx.ui.confirm("aborted confirm", "msg", { signal: aborted });
      const preInput = await ctx.ui.input("aborted input", "ph", { signal: aborted });
      ctx.ui.notify("default notice");
      ctx.ui.notify("warning notice", "warning");
      ctx.ui.setStatus("fixture", "busy");
      ctx.ui.setStatus("fixture", undefined);
      ctx.ui.setWidget("fixture", ["line one", "line two"]);
      ctx.ui.setWidget("fixture", undefined);
      ctx.ui.setTitle("RPC fixture title");
      ctx.ui.setEditorText("seed text");
      ctx.ui.pasteToEditor("pasted text");
      const selected = await ctx.ui.select("Pick", ["one", "two"], { timeout: 100 });
      const confirmed = await ctx.ui.confirm("Confirm", "Proceed?", { timeout: 100 });
      const timedOut = await ctx.ui.input("Timeout input", "wait", { timeout: 30 });
      const edited = await ctx.ui.editor("Edit", "prefill");
      let themeRejected = false;
      try {
        ctx.ui.setTheme("dark");
      } catch (error) {
        themeRejected = String(error && error.message || error).includes("Theme runtime is not supported");
      }
      return {
        prompt: "UIFIX|" + String(preSelect) + "|" + String(preConfirm) + "|" +
          String(preInput) + "|" + String(selected) + "|" + String(confirmed) + "|" +
          String(timedOut) + "|" + String(edited) + "|" + String(themeRejected),
      };
    },
  });
}
