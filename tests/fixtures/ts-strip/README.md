# ts-strip differential corpus

These `.ts` fixtures are copied from the upstream pi 1.11.0 TypeScript sources
(`tmp/pi-1.11.0/packages/...`, MIT license) and are used to check that
`third_party/ts-strip` preserves the runtime code after type stripping.

Each `<name>.expected.js` was generated during development with the local
TypeScript 7 CLI:

```sh
tsc --target ESNext --module ESNext --noCheck --outDir /tmp/tsout <name>.ts
```

`tests/test_ts_strip.cpp` compares the stripped output against the expected
file ignoring whitespace, comments, and trailing commas before closing
delimiters. Comments are ignored because tsc drops leading doc comments
attached to erased declarations, and trailing commas are ignored because tsc
removes them while ts-strip preserves byte offsets. The stripped output must
also keep the exact input byte length and newline count.

Sources (all MIT, from pi 1.11.0):
- `packages/tui/src/keys.ts`
- `packages/tui/src/fuzzy.ts`
- `packages/tui/src/autocomplete.ts`
- `packages/tui/src/terminal-image.ts`
- `packages/tui/src/components/box.ts`
- `packages/tui/src/components/input.ts`
- `packages/tui/src/components/markdown.ts`
- `packages/coding-agent/src/core/slash-commands.ts`
- `packages/coding-agent/src/core/tools/edit.ts`
- `packages/ai/src/compat.ts`
