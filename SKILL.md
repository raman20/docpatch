---
name: docpatch
description: Lossless, zero-dependency CLI & MCP engine for reading, searching, patching, redlining, inserting tables/lists/footnotes/images, cloning templates, exporting, previewing, and validating .docx, .pptx, .xlsx, .pdf (read-only), .html, .md, and .txt files locally.
---

# docpatch

Use `docpatch` whenever you need to inspect, edit, template-fill, export, or preview OOXML office documents (`.docx`, `.pptx`, `.xlsx`), read `.pdf` reference documents, or edit web/text documents (`.html`, `.md`, `.txt`) locally without destroying formatting, styles, headers, footnotes, formulas, or untouched XML parts.

## Install (1-Line GitHub Release or Build from Source)

```bash
# Prebuilt binary with SHA-256 verification (Linux/macOS, x86_64/arm64)
curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh

# Or build from source in ~3s (needs only cc + make)
git clone https://github.com/raman20/docpatch.git && cd docpatch && make
```

## Core Agent Loop (`outline -> read -> patch -> validate`)

1. **Map structure first** (never dump whole files):
   ```bash
   docpatch outline contract.docx
   docpatch outline spec.pdf
   ```
2. **Locate or read only target blocks/sections/pages**:
   ```bash
   docpatch search contract.docx "sixty"
   docpatch read contract.docx p_10 tbl_0_r1_c1
   docpatch read contract.docx --section p_2
   docpatch read spec.pdf page:1 page:2
   ```
3. **Apply an atomic, hash-checked patch** (add `--dry-run` to preview diffs without writing):
   ```bash
   docpatch patch contract.docx - <<'EOF'
   [
     {"op":"replace_text","id":"p_10","old":"sixty (60)","new":"thirty (30)","expected_hash":"<hash>"},
     {"op":"insert_table","id":"p_10","rows":[["Item","Owner"],["Review","Legal"]],"header":true},
     {"op":"insert_list","id":"p_10","items":["First item","Second item"],"ordered":false},
     {"op":"add_footnote","id":"p_10","anchor_text":"thirty (30)","text":"Confirmed in addendum."}
   ]
   EOF
   ```
4. **Verify, export, or visually preview**:
   ```bash
   docpatch validate contract.docx
   docpatch diff contract.docx
   docpatch export contract.docx --to md -o contract.md
   docpatch preview contract.docx -o preview.html --diff
   docpatch preview contract.docx --serve --open          # live-reloading local browser preview
   docpatch preview contract.docx --format png --dpi 150  # pixel-exact page PNGs (soffice + pdftoppm)
   ```

## Template Cloning & Structured `{{placeholder}}` Fill

Losslessly clone any `.docx`, `.pptx`, or `.xlsx` template and fill `{{key}}` placeholders across split runs, headers, tables, notes, and cells—returning exact replacement counts and any `unfilled` placeholders:

```bash
docpatch create filled.docx --from template.docx --vars '{"client":"Acme Corp","date":"2026-12-24"}'
docpatch create deck.pptx   --from template.pptx --vars-file vars.json
```

## Supported Formats & Block IDs

| Format | Block IDs | Notes |
| --- | --- | --- |
| `.docx` | `p_N`, `tbl_T_rR_cC`, `hdr_N_pM`, `ftr_N_pM`, `fn_N`, `cmt_N` | Cross-run patching, Tracked Changes, comments, `insert_table`, `insert_list`, `add_footnote`, `insert_image`, `col_span`/`v_merge`, `add_row`/`delete_row` |
| `.pptx` | `sN_pM`, `sN_tblT_rR_cC`, `sN_noteM` | Cross-`<a:r>` run patching, tables, speaker notes, template cloning |
| `.xlsx` | `sheet1!B3`, `sheet1!1:5`, `sheet1` | Preserves styles `s="..."`, sets `fullCalcOnLoad="1"`, template cloning |
| `.pdf` | `page:1`, `page:2`, ... | Read-only zero-dep reader (`/FlateDecode`, `/XRef` streams, `/ObjStm`, `/ToUnicode` CMap): `outline`, `read`, `search`, `validate`, `export`, `preview` |
| `.html` / `.md` / `.txt` | `p_N`, `tbl_T_rR_cC` | Byte-range patching, export, preview |

## Local Stdio MCP Setup (9 tools, 3,049 bytes / ~762 tokens)

```json
{
  "mcpServers": {
    "docpatch": {
      "command": "docpatch",
      "args": ["mcp"]
    }
  }
}
```

Tools: `doc_outline`, `doc_read`, `doc_search`, `doc_patch`, `doc_history`, `doc_validate`, `doc_create`, `doc_export`, `doc_preview`.
