#!/usr/bin/env python3
"""Self-contained reproducible local benchmark for docpatch (C11)."""

import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tests"))
from make_fixture import make_fixture

BIN = os.path.abspath(os.environ.get("DOCPATCH_BIN", "./docpatch"))
RUNS = 10


def run_timed(args, stdin_bytes=None):
    t0 = time.perf_counter()
    p = subprocess.run(args, input=stdin_bytes, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if p.returncode != 0:
        raise RuntimeError(f"cmd failed ({p.returncode}): {args}\n{p.stdout.decode()}\n{p.stderr.decode()}")
    return dt_ms, p.stdout


def median_ms(fn, runs=RUNS):
    times = []
    last_out = b""
    for _ in range(runs):
        dt, out = fn()
        times.append(dt)
        last_out = out
    return statistics.median(times), last_out


def build_large_docx(base_docx, out_path, extra_sections=35):
    with zipfile.ZipFile(base_docx, "r") as zin, zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            data = zin.read(info.filename)
            if info.filename == "word/document.xml":
                xml = data.decode("utf-8")
                idx = xml.index("<w:sectPr")
                chunks = []
                for i in range(extra_sections):
                    chunks.append(
                        f'<w:p><w:pPr><w:pStyle w:val="Heading2"/></w:pPr>'
                        f'<w:r><w:t>Appendix {i+1}. Operational SLA Schedule</w:t></w:r></w:p>'
                        f'<w:p><w:r><w:t>Regional carrier tier {i+1} maintains 99.{i%10}% dispatch reliability '
                        f'across metro fulfillment nodes with automated exception reporting.</w:t></w:r></w:p>'
                    )
                xml = xml[:idx] + "".join(chunks) + xml[idx:]
                data = xml.encode("utf-8")
            zout.writestr(info, data)


def main():
    tmp = tempfile.mkdtemp(prefix="docpatch_bench_")
    try:
        base_docx = os.path.join(tmp, "base.docx")
        make_fixture(base_docx)

        large_docx = os.path.join(tmp, "large_41sec.docx")
        build_large_docx(base_docx, large_docx, extra_sections=35)

        sample_md = os.path.join(os.path.dirname(__file__), "..", "examples", "sample.md")
        if not os.path.exists(sample_md):
            sample_md = os.path.join(tmp, "sample.md")
            with open(sample_md, "w") as f:
                f.write("# Memo\n\nBody paragraph.\n")

        print(f"docpatch local benchmark (median of {RUNS} cold CLI runs)")
        print("=" * 68)

        # 1. Outline
        med_outline, out_outline = median_ms(lambda: run_timed([BIN, "outline", base_docx]))

        # 2. Single-op DOCX patch (fresh copy each run)
        ops_single = json.dumps([
            {"op": "replace_text", "id": "p_10", "old": "sixty (60)", "new": "thirty (30)"}
        ]).encode()
        def bench_single():
            p = os.path.join(tmp, "single.docx")
            shutil.copy2(base_docx, p)
            return run_timed([BIN, "patch", p, "-"], ops_single)
        med_single, out_single = median_ms(bench_single)

        # 3. 5-op atomic batch + Tracked Changes
        ops_batch = json.dumps({
            "track_changes": True,
            "author": "docpatch",
            "ops": [
                {"op": "replace_text", "id": "p_10", "old": "sixty (60)", "new": "thirty (30)"},
                {"op": "edit_part", "id": "fn_2", "old": "August 2026", "new": "September 2026"},
                {"op": "set_cell", "id": "tbl_0_r1_c1", "text": "39"},
                {"op": "edit_part", "id": "hdr_1_p0", "old": "CONFIDENTIAL", "new": "INTERNAL"},
                {"op": "add_comment", "id": "p_10", "anchor_text": "thirty (30)", "text": "Approved."},
            ],
        }).encode()
        batch_path = os.path.join(tmp, "batch.docx")
        def bench_batch():
            shutil.copy2(base_docx, batch_path)
            return run_timed([BIN, "patch", batch_path, "-"], ops_batch)
        med_batch, out_batch = median_ms(bench_batch)

        # Verify untouched ZIP entries on single-op patch
        single_path = os.path.join(tmp, "single.docx")
        with zipfile.ZipFile(base_docx) as z0, zipfile.ZipFile(single_path) as z1:
            same = sum(1 for n in z0.namelist() if z0.read(n) == z1.read(n))
            total_entries = len(z0.namelist())

        # 4. Revert
        def bench_revert():
            shutil.copy2(base_docx, batch_path)
            run_timed([BIN, "patch", batch_path, "-"], ops_single)
            return run_timed([BIN, "revert", batch_path, "1"])
        med_revert, _ = median_ms(bench_revert)

        # 5. 41-section large DOCX patch
        ops_lg = json.dumps([
            {"op": "replace_text", "id": "p_10", "old": "sixty (60)", "new": "forty-five (45)"}
        ]).encode()
        def bench_large():
            p = os.path.join(tmp, "lg.docx")
            shutil.copy2(large_docx, p)
            return run_timed([BIN, "patch", p, "-"], ops_lg)
        med_large, out_large = median_ms(bench_large)

        # 6. Create DOCX from Markdown
        def bench_create():
            p = os.path.join(tmp, "created.docx")
            return run_timed([BIN, "create", p, "--from", sample_md])
        med_create, _ = median_ms(bench_create)

        # 7. MCP tools/list payload size
        mcp_req = (
            '{"jsonrpc":"2.0","id":1,"method":"tools/list"}\n'
        ).encode()
        _, mcp_out = run_timed([BIN, "mcp"], mcp_req)
        mcp_res = json.loads(mcp_out.decode().strip())["result"]
        mcp_compact = json.dumps(mcp_res, separators=(",", ":"))

        rows = [
            ("DOCX outline", med_outline, len(out_outline)),
            ("DOCX single replace_text", med_single, len(out_single)),
            ("DOCX 5-op redline batch", med_batch, len(out_batch)),
            ("DOCX revert snapshot", med_revert, 0),
            ("DOCX 41-section patch", med_large, len(out_large)),
            ("create (.md -> .docx)", med_create, 0),
        ]
        print(f"{'Operation':30s} {'Median':>10s} {'Output':>14s}")
        print("-" * 68)
        for name, ms, nbytes in rows:
            out_s = f"{nbytes:,} B (~{nbytes//4} tok)" if nbytes else "-"
            print(f"{name:30s} {ms:8.2f} ms {out_s:>14s}")
        print("-" * 68)
        print(f"Untouched ZIP entries (1-op):  {same}/{total_entries} byte-identical")
        print(f"MCP tools/list schema:         {len(mcp_compact):,} B (~{len(mcp_compact)//4} tokens, {len(mcp_res['tools'])} tools)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
