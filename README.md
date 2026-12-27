# docpatch

[![CI](https://github.com/raman20/docpatch/actions/workflows/ci.yml/badge.svg)](https://github.com/raman20/docpatch/actions/workflows/ci.yml)

**Lossless, zero-dependency C11 document engine for `.docx`, `.pptx`, `.xlsx`, `.pdf` (read-only), `.html`, `.md`, and `.txt`.**

`docpatch` is `ripgrep` + `apply_patch` for real office documents. One ~319 KB stripped native binary—linking only `libc`—reads, searches, patches, redlines, inserts tables/lists/footnotes/images, clones templates, exports Markdown/HTML/text, renders live-reloading browser previews, diffs, reverts, and validates documents locally in <1 ms without flattening formatting or touching unrelated XML/ZIP entries.

---

## Install (GitHub-Only)

### 1-Line Install (Prebuilt Binary + SHA-256 Verification)

Installs a verified binary from [GitHub Releases](https://github.com/raman20/docpatch/releases) (`linux-x86_64`, `linux-aarch64`, `darwin-arm64`, `darwin-x86_64`), or falls back to building from source:

```bash
curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh
```

![docpatch local HTML preview showing tracked changes, comments, tables, and footnotes](docs/preview-demo.png)

*Local live browser preview: `docpatch preview agreement.docx --serve --open`*

Customize destination or version:

```bash
INSTALL_DIR=/usr/local/bin DOCPATCH_VERSION=v0.3.0 \
  curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh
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

Try it immediately:

```bash
docpatch create /tmp/demo.docx --from examples/sample.md
docpatch outline /tmp/demo.docx
docpatch patch /tmp/demo.docx examples/rich_ops.json
docpatch export /tmp/demo.docx --to md
docpatch preview /tmp/demo.docx --serve --open
docpatch validate /tmp/demo.docx
```

---

## Agent-First Design

`docpatch` is built for coding agents and local automation pipelines:

- **Machine-readable specs in-repo:**
  - [`SKILL.md`](SKILL.md) — drop-in agent skill for CLI workflows
  - [`llms.txt`](llms.txt) — ultra-compact one-shot reference for LLM context
  - [`AGENTS.md`](AGENTS.md) — contributor & coding-agent guide
- **CLI mode (zero MCP overhead):** Deterministic JSON output with exit codes (`0` success, `1` usage/I/O/runtime error, `2` `expected_hash` conflict or validation failure), plus `--dry-run` on `patch`.
- **Local stdio MCP mode (~762 tokens total):** 3-line config exposes 9 tools (`doc_outline`, `doc_read`, `doc_search`, `doc_patch`, `doc_history`, `doc_validate`, `doc_create`, `doc_export`, `doc_preview`) in **3,049 bytes** of schema:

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

## Key Capabilities

### 1. Rich `.docx` Editing, Redlines, Tables, Lists, Footnotes & Images
- **Native Tracked Changes:** `"track_changes": true` emits real OOXML `<w:ins>` / `<w:del>` revisions (visible in Microsoft Word Review pane, Google Docs Suggesting mode, and LibreOffice Writer).
- **Rich block insertion:** `insert_table` (styled bordered tables with header shading), `insert_list` (ordered/unordered lists wiring `word/numbering.xml` cleanly), `add_footnote` (anchored or end-of-paragraph wiring `word/footnotes.xml`), and `insert_image` (PNG/JPEG with aspect-ratio EMU sizing).

### 2. Built-In Format Export (`docpatch export`)
```bash
docpatch export report.docx --to md -o report.md      # built-in, zero deps
docpatch export workbook.xlsx --to html -o sheet.html # built-in, zero deps
docpatch export paper.pdf --to txt                    # built-in, zero deps
docpatch export report.docx --to pdf -o report.pdf    # invokes LibreOffice (soffice) if on PATH
```

### 3. Zero-Dep Read-Only PDF Engine (`.pdf`)
Pure C11 PDF reader using vendored `miniz`—supports classic `xref` tables, compressed `/XRef` streams (including PNG predictors), `/ObjStm` object streams, `/FlateDecode`, and `/ToUnicode` CMaps:
```bash
docpatch outline spec.pdf
docpatch read spec.pdf page:1 page:2
docpatch search spec.pdf "architecture"
docpatch validate spec.pdf
```

### 4. Lossless Template Cloning (`create --from`)
Clone any `.docx`, `.pptx`, or `.xlsx` template and fill `{{placeholder}}` tags across split XML runs, headers, tables, slide notes, and worksheet cells—reporting exact counts and any `unfilled` variables:
```bash
docpatch create proposal.docx --from templates/msa.docx \
  --vars '{"client_name":"Acme Corp","effective_date":"2026-12-24"}'
```

### 5. Document Preview & Live Local Browser Reload (`docpatch preview`)
- **Self-contained HTML preview (zero deps):** Paper-card rendering with inline base64 images, green/red Word Tracked Changes, comments panel, footnotes, 16:9 slide cards, spreadsheet tab switcher, and `--diff` against any `.docpatch/` snapshot.
- **Live browser auto-reload (`--serve`):** Binds `127.0.0.1` only and polls file `mtime` every 500 ms so edits appear live in your browser:
  ```bash
  docpatch preview contract.docx --serve --open --diff
  ```
- **Pixel-exact PNG pages (`--format png`):** Renders `page-1.png`, `page-2.png`, ... via `soffice` + `pdftoppm` when available on `PATH`.

---

## Supported Formats

| Format | Read / Outline / Search / Export / Preview | Lossless Patch & Template Ops |
| --- | --- | --- |
| **`.docx`** | Headings, paragraphs, tables (`col_span`/`v_merge`), headers, footers, footnotes, comments, redlines | `replace_text` (`replace_all`), `replace_block`, `replace_section`, `insert_after`, `insert_table`, `insert_list`, `insert_image`, `add_footnote`, `add_comment`, `delete`, `set_cell`, `add_row`, `delete_row`, `edit_part`, `accept_changes`, `reject_changes`, `create --from` |
| **`.pptx`** | Slides in presentation order, text boxes, tables, speaker notes | `replace_text`, `replace_block`, `set_cell`, `edit_part`, `create --from` |
| **`.xlsx`** | Sheets, dimensions, headers, cell/range reads (`sheet1!B3`, `sheet1!1:5`), formulas | `set_cell` (values & `=FORMULA` with `fullCalcOnLoad="1"`), `add_row`, `delete_row`, `create --from` |
| **`.pdf`** | Pages (`page:1`, ...), `outline`, `read`, `search`, `validate`, `export`, `preview` | Read-only (returns explicit read-only error on `patch`) |
| **`.html` / `.md` / `.txt`** | Headings, paragraphs, tables, code, quotes | Unified byte-range patch ops |

---

## Architecture & Zero-Dependency Proof

- **Dependencies:** `libc.so.6` only (vendored MIT [`miniz`](vendor/LICENSE-miniz) for deflate/ZIP)
- **Binary size:** **319 KB** stripped (**342 KB** unstripped)
- **Codebase:** **10,931 LOC** across 15 C11 files (`src/*.c`, `src/*.h`)

```
$ ldd ./docpatch
	linux-vdso.so.1
	libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6
	/lib64/ld-linux-x86-64.so.2
```

---

## Benchmarks & Verification

```bash
make test       # core + CLI + MCP + nasty-DOCX stress + PPTX/XLSX/create + v0.3 suite
make test-asan  # full suite under AddressSanitizer + UndefinedBehaviorSanitizer (0 errors, 0 leaks)
make bench      # reproducible local latency & fidelity benchmark
```

Measured locally (Linux x86_64, GCC 14.2, median of 10 cold CLI runs):

| Operation | Median Latency |
| --- | ---: |
| DOCX `outline` | **0.60 ms** |
| DOCX `read` | **0.48 ms** |
| DOCX `patch` (`insert_table`) | **0.57 ms** |
| DOCX `export` (`--to md`) | **0.46 ms** |
| DOCX `preview` (HTML) | **0.52 ms** |
| Template fill (`create --from`) | **0.79 ms** |
| PDF `read` (LibreOffice PDF + CMap) | **0.49 ms** |
| PPTX `outline` / `patch` | **1.71 ms** / **2.32 ms** |
| XLSX `outline` / `patch` | **0.81 ms** / **1.09 ms** |
| MCP `tools/list` (9 tools) | **3,049 B (~762 tokens)** |

---

## License

MIT — see [`LICENSE`](LICENSE). Vendored `miniz` is MIT-licensed — see [`vendor/LICENSE-miniz`](vendor/LICENSE-miniz).
