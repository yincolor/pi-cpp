import { definePlugin } from "pi-cpp";

function squeeze(text: string): string {
  const lines: string[] = [];
  for (const raw of text.replace(/\r\n/g, "\n").replace(/\r/g, "\n").split("\n")) {
    const line = raw.trim().replace(/[ \t]+/g, " ");
    if (!line) continue;
    if (lines.length > 0 && lines[lines.length - 1] === line) continue;
    lines.push(line);
  }
  return lines.join("\n");
}

export default definePlugin({
  name: "pi-squeeze",
  setup(api) {
    api.on("tool.after", (event) => {
      if (!event || event.toolName !== "bash" || event.isError) return;
      const content = Array.isArray(event.content) ? event.content : [];
      const original = content
        .filter((part: any) => part && part.type === "text")
        .map((part: any) => String(part.text || ""))
        .join("\n");
      const squeezed = squeeze(original);
      if (!squeezed || squeezed === original) return;
      return { content: [{ type: "text", text: squeezed }] };
    });
  },
});
