---
name: docpatch
description: Lossless, zero-dependency CLI & MCP engine for reading, searching, patching, redlining, validating, and creating .docx, .pptx, .xlsx, .html, .md, and .txt files locally.
---

# docpatch

Use `docpatch` whenever you need to inspect or edit office documents (`.docx`, `.pptx`, `.xlsx`) or text/web documents (`.html`, `.md`, `.txt`) without destroying formatting, styles, headers, footnotes, formulas, or untouched XML parts.

## Install / Build from GitHub (3 seconds, zero deps)

Requires only a C11 compiler (`cc` / `gcc` / `clang`) and `make`:

```bash
git clone https://github.com/raman20/docpatch.git
cd docpatch && make
# Optional: make install PREFIX=$HOME/.local
```

## Core Agent Loop (`outline -> read -> patch -> validate`)

Always follow this loop so edits are deterministic, hash-checked, and lossless:

1. **Map structure first** (never dump whole files):
   ```bash
   docpatch outline contract.docx
   ```
2. **Locate or read only target blocks/sections** (gets exact `id` and 12-hex `hash`):
   ```bash
   docpatch search contract.docx "sixty"
   docpatch read contract.docx p_10 tbl_0_r1_c1
   docpatch read contract.docx --section p_2      # heading through next sibling heading
   ```
3. **Apply an atomic, hash-checked patch** (pass JSON file or `-` on stdin):
   ```bash
   docpatch patch contract.docx - <<'EOF'
   [
     {"op":"replace_text","id":"p_10","old":"sixty (60)","new":"thirty (30)","expected_hash":"<hash>"}
   ]
   EOF
   ```
   - Every patch automatically saves a local snapshot in `.docpatch/`.
   - If any op fails or an `expected_hash` conflicts (exit code `2`), the **entire batch aborts** and the file on disk is untouched.
4. **Verify output**:
   ```bash
   docpatch validate contract.docx
   docpatch diff contract.docx
   ```
   Roll back anytime with `docpatch revert contract.docx [version]`.

## Native Word / Google Docs Tracked Changes (Redlines)

Wrap `ops` in an object with `"track_changes": true` and `"author"` to emit native OOXML `<w:del>` / `<w:ins>` revisions (visible in Microsoft Word Review pane, Google Docs Suggesting mode, and LibreOffice Track Changes):

```json
{
  "track_changes": true,
  "author": "Legal Review",
  "ops": [
    {"op": "replace_text", "id": "p_6", "old": "sixty (60)", "new": "thirty (30)"},
    {"op": "add_comment", "id": "p_6", "anchor_text": "thirty (30)", "text": "Shortened notice period."}
  ]
}
```

Resolve pending redlines with `{"op":"accept_changes"}` or `{"op":"reject_changes"}` (optionally scoped by `"revision_id"`).

## Supported Formats & Block IDs

| Format | Block IDs | Notes |
| --- | --- | --- |
| `.docx` | `p_N`, `tbl_T_rR_cC` (`_pN`), `hdr_N_pM`, `ftr_N_pM`, `fn_N`, `cmt_N` | Cross-run patching, Tracked Changes, sub-range comments, `add_row`/`delete_row` |
| `.pptx` | `sN_pM`, `sN_tblT_rR_cC`, `sN_noteM` | Cross-`<a:r>` run patching, table cells, speaker notes |
| `.xlsx` | `sheet1!B3`, `sheet1!1:5` (read), `sheet1` (`add_row`/`delete_row`) | Preserves styles `s="..."`, supports formulas (`=SUM(...)`), untouched sheets byte-identical |
| `.html` | `p_N`, `tbl_T_rR_cC` | Byte-range tag splicing; preserves all classes, attributes, inline styles |
| `.md` | `p_N`, `tbl_T_rR_cC` | Headings, paragraphs, fenced code, GFM tables |
| `.txt` | `p_N` | Plain-text paragraphs & heading blocks |

## All Patch Operations

- `replace_text`: `{op, id, old, new, replace_all?, expected_hash?}`
- `replace_block`: `{op, id, text, expected_hash?}`
- `replace_section`: `{op, id, text, expected_hash?}` (replaces heading's body up to next heading of equal/higher level)
- `insert_after`: `{op, id, text, style?, expected_hash?}`
- `delete`: `{op, id, expected_hash?}`
- `set_cell`: `{op, id, text, expected_hash?}`
- `add_row`: `{op, id, cells:[...], after_row?}`
- `delete_row`: `{op, id, row_index}`
- `edit_part`: `{op, id, old, new, expected_hash?}` (headers, footers, footnotes, slide notes)
- `add_comment`: `{op, id, text, anchor_text?, author?, date?}` (`.docx`)
- `accept_changes` / `reject_changes`: `{op, revision_id?}` (`.docx`)

## Creating New `.docx` Files

```bash
docpatch create memo.docx --from draft.md --title "Q4 Architecture Memo"
```

## Local Stdio MCP Setup (7 tools, ~481 tokens)

```json
{
  "mcpServers": {
    "docpatch": {
      "command": "/path/to/docpatch/docpatch",
      "args": ["mcp"]
    }
  }
}
```

Tools: `doc_outline`, `doc_read`, `doc_search`, `doc_patch`, `doc_history`, `doc_validate`, `doc_create`.

## Exit Codes

- `0`: success (stdout is valid JSON; `--help` / `--version` are plain text)
- `1`: usage, I/O, or runtime error
- `2`: optimistic-concurrency hash conflict (atomic abort) or validation failure
