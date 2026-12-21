# docpatch

[![CI](https://github.com/raman20/docpatch/actions/workflows/ci.yml/badge.svg)](https://github.com/raman20/docpatch/actions/workflows/ci.yml)

**Lossless, zero-dependency C11 OOXML (`.docx`, `.pptx`, `.xlsx`) and `.html` / `.md` / `.txt` editing engine for AI agents and humans.**

`docpatch` is `ripgrep` + `apply_patch` for real office documents. One ~236 KB native binary—linking only `libc`—reads, searches, patches, redlines, embeds images, diffs, reverts, validates, and creates documents locally in ~1 ms without flattening formatting or touching unrelated XML/ZIP entries.

---

## Install (GitHub-Only)

### 1-Line Install (Prebuilt Binary + SHA-256 Verification)

Installs a verified binary from [GitHub Releases](https://github.com/raman20/docpatch/releases) (`linux-x86_64`, `linux-aarch64`, `darwin-arm64`, `darwin-x86_64`), or falls back to building from source:

```bash
curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh
```

Customize destination or version:

```bash
DOCPATCH_INSTALL_DIR=/usr/local/bin DOCPATCH_VERSION=v0.2.0   curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh
```

### Direct Single-Binary Download

```bash
curl -fsSL https://github.com/raman20/docpatch/releases/latest/download/docpatch-linux-x86_64 -o docpatch
chmod +x docpatch && ./docpatch --version
```

### Build from Source (3 seconds, zero deps)

Requires only a C11 compiler (`cc` / `gcc` / `clang`) and `make`:

```bash
git clone https://github.com/raman20/docpatch.git
cd docpatch && make
# Optional: make install PREFIX=$HOME/.local
```

Try it immediately with the bundled examples:

```bash
docpatch create /tmp/demo.docx --from examples/sample.md
docpatch outline /tmp/demo.docx
docpatch patch /tmp/demo.docx examples/table_ops.json
docpatch patch /tmp/demo.docx examples/redline.json
docpatch validate /tmp/demo.docx
```

---

## Agent-First Design

`docpatch` is built from the ground up for coding agents (Claude Code, Cursor, Codex, OpenClaw, and custom LLM pipelines):

- **Machine-readable specs in-repo:**
  - [`SKILL.md`](SKILL.md) — drop-in agent skill for CLI workflows
  - [`llms.txt`](llms.txt) — ultra-compact one-shot reference for LLM context
  - [`AGENTS.md`](AGENTS.md) — contributor & coding-agent guide
- **CLI mode (zero MCP overhead):** Every command outputs clean JSON on stdout with deterministic exit codes (`0` success, `1` usage/I/O/runtime error, `2` `expected_hash` conflict or validation failure).
- **Local stdio MCP mode (~484 tokens total):** 3-line config exposes 7 tools (`doc_outline`, `doc_read`, `doc_search`, `doc_patch`, `doc_history`, `doc_validate`, `doc_create`) in **1,938 bytes** of schema:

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

- **Atomic & hash-checked:** Pass `"expected_hash"` on any op; if the document changed or any op in a batch fails, `docpatch` aborts with exit code `2` and leaves the file untouched. Every successful patch saves a local snapshot in `.docpatch/` for instant `diff` and `revert`.

---

## Native Word & Google Docs Tracked Changes + Images

Pass `"track_changes": true` and `"author"` to emit real OOXML revision markup (`<w:del>` / `<w:ins>` / `<w:delText>`) and anchored comments (`word/comments.xml`), or embed PNG/JPEG images with automatic aspect-ratio EMU sizing:

```bash
docpatch patch contract.docx - <<'EOF'
{
  "track_changes": true,
  "author": "Legal Review",
  "ops": [
    {"op": "replace_text", "id": "p_6", "old": "sixty (60)", "new": "thirty (30)"},
    {"op": "add_comment", "id": "p_6", "anchor_text": "thirty (30)", "text": "Confirmed with counsel."},
    {"op": "insert_image", "after_id": "p_6", "path": "./diagram.png", "width_inches": 4.5, "alt": "Architecture diagram"}
  ]
}
EOF
```

- **Microsoft Word:** Renders as native redlines in the **Review** pane with one-click Accept / Reject.
- **Google Docs:** Automatically imports as **Suggesting-mode** edits with margin suggestion cards.
- **LibreOffice Writer:** Renders natively under **Edit → Track Changes → Manage**.
- Agents can inspect existing redlines in `outline`/`read` and resolve them with `accept_changes` / `reject_changes`.

---

## Supported Formats

| Format | Outline / Read / Search | Lossless Patch Ops | Special Capabilities |
| --- | --- | --- | --- |
| **`.docx`** | Headings, paragraphs, tables (with `col_span`/`v_merge`), headers, footers, footnotes, comments, redlines | `replace_text` (`replace_all`), `replace_block`, `replace_section`, `insert_after`, `delete`, `set_cell`, `add_row`, `delete_row`, `edit_part`, `add_comment`, `insert_image`, `accept_changes`, `reject_changes` | Cross-run patching across split `<w:r>`/`<w:proofErr/>`/hyperlinks/bookmarks; native Tracked Changes; sub-range comment anchoring; PNG/JPEG embedding |
| **`.pptx`** | Slides in presentation order, text boxes, tables, speaker notes | `replace_text` (`replace_all`), `replace_block`, `set_cell`, `edit_part` | Cross-`<a:r>` run patching; untouched slides/themes/media stay byte-identical |
| **`.xlsx`** | Sheet list, dimensions, headers, cell/range reads (`sheet1!B3`, `sheet1!1:5`), formula-aware search | `set_cell` (values & `=FORMULA`), `add_row`, `delete_row` | Preserves cell styles `s="..."`; strips stale cached `<v>` and sets `fullCalcOnLoad="1"` for automatic Excel/LibreOffice recalculation |
| **`.html`** | Headings, paragraphs, tables | `replace_text`, `replace_block`, `replace_section`, `insert_after`, `delete`, `set_cell`, `add_row`, `delete_row` | Byte-range tag splicing; preserves all classes, attributes, and inline styles |
| **`.md`** | Headings, paragraphs, fenced code, GFM tables | Same unified patch ops | Preserves surrounding Markdown formatting |
| **`.txt`** | Headings, paragraphs | Same unified patch ops | Plain-text block & section editing |
| **`create`** | — | `docpatch create out.docx --from draft.md [--title "..."]` | Zero-dependency Markdown → styled OOXML `.docx` generator |

---

## Scope & Limitations

`docpatch` is intentionally small, surgical, and zero-dependency:

- **Not a layout/rendering engine:** Does not compute page breaks, line wrapping, or export PDFs (use LibreOffice/Word for rendering).
- **Not a formula evaluator:** `.xlsx` formula edits write clean `<f>` expressions, clear stale cached `<v>` values, and set `fullCalcOnLoad="1"` so Excel/LibreOffice compute fresh values on open.
- **No legacy binary formats or PDF editing:** Targets modern OOXML (`.docx`, `.pptx`, `.xlsx`) and text/markup (`.html`, `.md`, `.txt`)—not legacy `.doc`/`.xls`/`.ppt` or binary PDFs.
- **Image embedding:** `insert_image` supports inline PNG and JPEG images in `.docx` (floating text-wrapped anchors and SVG are not yet supported).

---

## Architecture & Zero-Dependency Proof

Instead of parsing a document into an intermediate HTML/DOM representation and re-serializing the whole file, `docpatch` indexes each block's exact byte range inside its native file or OOXML ZIP entry and splices only the bytes that changed.

- **Dependencies:** `libc.so.6` only (vendored MIT [`miniz`](vendor/LICENSE-miniz) for deflate/ZIP)
- **Binary size:** **236 KB** stripped (**255 KB** unstripped)
- **Codebase:** **6,805 LOC** across 12 C11 files (`src/*.c`, `src/*.h`)

```
$ ldd ./docpatch
	linux-vdso.so.1
	libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6
	/lib64/ld-linux-x86-64.so.2
```

---

## Reproducible Benchmarks & Verification

Run locally on any machine after `make`:

```bash
make bench      # median of 10 cold CLI runs + untouched ZIP fidelity + MCP schema size
make test       # 18 core/CLI/MCP groups + 9 nasty-DOCX/HTML/TXT stress suites + PPTX/XLSX/create/v0.2
make test-asan  # full suite under AddressSanitizer + UndefinedBehaviorSanitizer (0 errors, 0 leaks)
```

Measured locally (Linux x86_64, GCC 14.2, median of 10 cold CLI runs):

| Operation | Median Latency | Output Payload |
| --- | ---: | ---: |
| DOCX `outline` | **0.85 ms** | 1,038 B (~259 tok) |
| DOCX single `replace_text` | **1.19 ms** | 317 B (~79 tok) |
| DOCX 5-op redline batch | **1.71 ms** | 1,160 B (~290 tok) |
| DOCX `revert` snapshot | **0.72 ms** | — |
| DOCX 41-section large patch | **1.53 ms** | 321 B (~80 tok) |
| `create` (`.md` → `.docx`) | **0.87 ms** | — |
| PPTX `outline` / `patch` | **1.68 ms** / **2.24 ms** | 45/49 ZIP entries byte-identical |
| XLSX `outline` / `patch` | **0.77 ms** / **1.14 ms** | 9/10 ZIP entries byte-identical |
| MCP `tools/list` (7 tools) | — | **1,938 B (~484 tokens)** |

---

## License

MIT — see [`LICENSE`](LICENSE). Vendored `miniz` is MIT-licensed — see [`vendor/LICENSE-miniz`](vendor/LICENSE-miniz).
