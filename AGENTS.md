# AGENTS.md

Guide for AI coding agents working **on** or **with** `docpatch`.

## Non-Negotiable Constraints

1. **Zero external runtime dependencies.** The compiled `docpatch` binary must link only `libc` (`ldd ./docpatch` -> `libc.so.6` only on Linux). Do not add libxml2, libzip, OpenSSL, curl, or any third-party runtime libraries. The only vendored code is MIT-licensed `vendor/miniz.{c,h}`.
2. **Strict C11 with zero warnings.** Everything must compile cleanly under `cc -O2 -std=c11 -Wall -Wextra -Werror`.
3. **Lossless byte-range editing.** Never round-trip OOXML or HTML through a lossy DOM serializer. Patch only the targeted byte ranges so untouched ZIP entries and untouched XML/HTML bytes remain 100% byte-identical.
4. **Atomic writes & optimistic concurrency.** Validate every op in a batch in memory before writing; on any error or `expected_hash` mismatch, abort cleanly with exit code `2` and leave the file on disk untouched.
5. **Clean JSON stdout.** All CLI subcommands emit valid JSON on stdout (except `--help`, `--version`, raw `export`/`preview` without `--json`/`-o`, and `preview --serve` which prints the local URL).

## Build & Verify Commands

```bash
make clean && make          # release build (~3s)
make test                   # core + CLI + MCP + nasty-DOCX stress + PPTX/XLSX/create + v0.3 suite
make test-asan              # full suite under -fsanitize=address,undefined (must pass with 0 leaks)
make bench                  # reproducible local latency & fidelity benchmark
make strip                  # strip binary (~319 KB)
```

Always run **both** `make test` and `make test-asan` before committing any C change.

## Architecture Map

| File | Responsibility |
| --- | --- |
| `src/dh.h` | Shared types (`Buf`, `JVal`, `Doc`, `Block`, `PatchOpts`), version macro, module prototypes |
| `src/util.c` | Dynamic `Buf`, FNV-1a 64-bit hashing, base64, JSON parser/emitter, XML escape/unescape, PATH lookup, atomic file I/O |
| `src/docx.c` | Lossless `.docx` engine: ZIP/OOXML loader, cross-run text mapper, Tracked Changes, comments, `insert_table`, `insert_list`, `add_footnote`, `insert_image`, table ops, validator |
| `src/pptx.c` | Lossless `.pptx` engine: presentation-order slides, cross-`<a:r>` run patching, tables, speaker notes |
| `src/xlsx.c` | Lossless `.xlsx` engine: workbook/sheets, shared strings, formulas (`fullCalcOnLoad`), style-preserving cell/row ops |
| `src/pdf.c` | Pure zero-dep C11 read-only `.pdf` reader: classic xref + compressed `/XRef` streams + `/ObjStm`, `/FlateDecode` (PNG predictor), `/ToUnicode` CMap, text extraction, validator |
| `src/create.c` | Zero-dependency Markdown -> styled OOXML `.docx` generator + lossless `--from` template cloning with `{{placeholder}}` fill |
| `src/export.c` | Built-in format export (`md`, `html`, `txt`) across all formats + optional LibreOffice `--to pdf` |
| `src/preview.c` | Self-contained HTML preview (tracked changes, comments, footnotes, inline images, `--diff`), optional PNG page preview (`soffice` + `pdftoppm`), and live local `--serve` HTTP auto-reload server (`127.0.0.1`) |
| `src/html.c` | Byte-range `.html` adapter (preserves all attributes/classes/styles) |
| `src/md.c` | `.md` adapter (headings, paragraphs, fenced code, GFM tables) |
| `src/txt.c` | Plain-text `.txt` block adapter |
| `src/history.c` | Local `.docpatch/` snapshot store, structural `diff`, instant `revert` |
| `src/mcp.c` | Minimal stdio JSON-RPC 2.0 MCP server (9 tools, ~762 tokens) |
| `src/main.c` | CLI dispatcher, `--help`/`--version`, exit codes (`0`/`1`/`2`) |
| `vendor/miniz.{c,h}` | Vendored MIT deflate/inflate + ZIP archive library |
