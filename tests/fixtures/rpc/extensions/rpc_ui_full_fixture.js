export default function (pi) {
  pi.registerCommand("rpcconf-ui-full", {
    description: "RPC extension UI cancellation and notification conformance fixture",
    handler: async (_args, ctx) => {
      const selected = await ctx.ui.select("Cancel select", ["one", "two"], { timeout: 100 });
      ctx.ui.notify("select=" + String(selected));
      const confirmed = await ctx.ui.confirm("Cancel confirm", "Proceed?", { timeout: 100 });
      ctx.ui.notify("confirm=" + String(confirmed));
      const input = await ctx.ui.input("Cancel input", "placeholder", { timeout: 100 });
      ctx.ui.notify("input=" + String(input));
      const edited = await ctx.ui.editor("Cancel editor", "prefill");
      ctx.ui.notify("editor=" + String(edited));
      ctx.ui.notify("info notice", "info");
      ctx.ui.notify("success notice", "success");
      ctx.ui.notify("error notice", "error");
      ctx.ui.setStatus("full-status", "working");
      ctx.ui.setStatus("full-status", undefined);
      ctx.ui.setWidget("full-widget", ["row a", "row b"], { placement: "belowEditor" });
      ctx.ui.setWidget("full-widget", undefined);
      ctx.ui.setTitle("Full RPC fixture title");
      ctx.ui.setEditorText("full seed");
      ctx.ui.pasteToEditor("full pasted");
      const timedOut = await ctx.ui.select("Timeout select", ["x"], { timeout: 20 });
      ctx.ui.notify("timeout=" + String(timedOut));
      let themeRejected = false;
      try {
        ctx.ui.setTheme("dark");
      } catch (error) {
        themeRejected = String(error && error.message || error).includes("Theme runtime is not supported");
      }
      ctx.ui.notify("themeRejected=" + String(themeRejected));
      return { prompt: "UIFULL|" + String(selected) + "|" + String(confirmed) + "|" +
        String(input) + "|" + String(edited) + "|" + String(timedOut) + "|" +
        String(themeRejected) };
    },
  });
}
