---
name: billion-context
description: Keep context small by budgeting work, compacting summaries, and avoiding large dumps
whenToUse: Use when the conversation or tool output is growing large and context budget matters
---

BILLION_CONTEXT_SKILL_ACTIVE

Context budget workflow:
1. Reuse existing work instead of re-reading large files.
2. Prefer targeted searches and line ranges over full-file dumps.
3. Summarize decisions and keep only actionable details in working context.
4. When context gets large, ask the user to run compaction or continue from the summary.

Respond concisely and avoid repeating large tool output.
