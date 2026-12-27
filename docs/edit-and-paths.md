# Edit fuzzy matching, diff details, and Unicode path lookup

## edit

- `edits[]` are matched against the original LF-normalized file (unless fuzzy matching is needed).
  Each `oldText` must be non-empty and unique; matched ranges must not overlap.
- Exact matching is tried first. If any edit does not match exactly, all edits are matched in a
  fuzzy-normalized view:
  - trailing whitespace on each line is stripped
  - smart single/double quotes are normalized to ASCII
  - Unicode dashes/hyphens (U+2010–U+2015, U+2212) are normalized to `-`
  - special spaces (U+00A0, U+2002–U+200A, U+202F, U+205F, U+3000) are normalized to ASCII space
- Fuzzy matches are widened to whole affected lines and overlaid on the original LF-normalized
  content, so untouched lines keep their original bytes.
- When the source contains CRLF or lone CR line endings, replacements are spliced into the
  original content: untouched lines keep their exact endings, and newlines inside `newText` use
  the line ending at the replacement start. BOM is preserved.
- On success, `details` contains:
  - `diff`: display-oriented diff with line numbers and 4 lines of context (`+N`/`-N`, skip
    markers `...`)
  - `patch`: unified patch (`--- path`, `+++ path`, `@@` hunks, 4 context lines)
  - `firstChangedLine`: 1-based line number of the first change in the new file (when present)
- Tool description remains exact-text oriented; fuzzy matching is a best-effort recovery path.

### Known limits

- Full Unicode NFKC normalization is not performed; only the character classes listed above are
  normalized.
- Diff/patch is line-based with common prefix/suffix trimming and LCS over the changed middle.
  Repeated-line alignment may differ from jsdiff in rare cases.

## Unicode and macOS path spellings

`read` and `edit` try candidate spellings when locating an existing file (the path as written is
always first):

1. the spelling as written
2. macOS screenshot narrow no-break space before AM/PM (`file 1 AM.png` → `file 1\u202FAM.png`)
3. straight apostrophes replaced by typographic apostrophe `’`
4. Unicode spaces replaced by ASCII space and variants 2/3 applied to that form
5. candidates are deduplicated by absolute path; the first existing entry wins, and messages use
   the found spelling

`write` continues to create/overwrite the exact path as written. Dangling symlinks count as
existing entries so the subsequent read/write error reports the actual problem.

### Known limits

- NFD/NFKD decomposition forms (e.g. macOS decomposed accents) are not generated; only the
  apostrophe and space variants above are tried.
- `file://` URL candidates are not supported in this layer.
