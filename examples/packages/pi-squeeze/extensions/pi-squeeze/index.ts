import type { ExtensionAPI } from "@earendil-works/pi-coding-agent";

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

export default function (pi: ExtensionAPI) {
  pi.on("tool_result", (event) => {
    if (event.toolName !== "bash" || event.isError) return;
    const content = Array.isArray(event.content) ? event.content : [];
    const original = content
      .filter((part) => part && part.type === "text")
      .map((part) => String(part.text || ""))
      .join("\n");
    const squeezed = squeeze(original);
    if (!squeezed || squeezed === original) return;
    return { content: [{ type: "text", text: squeezed }] };
  });
}
