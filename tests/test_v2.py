#!/usr/bin/env python3
"""v2 test suite: PPTX, XLSX, create (Markdown -> DOCX), MCP doc_create, LibreOffice + byte-identity."""

import hashlib
import json
import os
import shutil
import statistics
import subprocess
import tempfile
import time
import xml.etree.ElementTree as ET
import zipfile

import docx
import openpyxl
from openpyxl.styles import Font, PatternFill
from pptx import Presentation
from pptx.dml.color import RGBColor
from pptx.util import Inches

BIN = os.path.abspath(os.environ.get("DOCPATCH_BIN", "./docpatch"))


def run(args, stdin_bytes=None):
    p = subprocess.run(args, input=stdin_bytes, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout.decode("utf-8"), p.stderr.decode("utf-8")


def run_json(args, stdin_obj=None, expect_ok=True):
    inp = json.dumps(stdin_obj).encode("utf-8") if stdin_obj is not None else None
    rc, out, err = run(args, inp)
    if expect_ok:
        assert rc == 0, f"cmd failed (rc={rc}): {args}\nSTDOUT: {out}\nSTDERR: {err}"
    return rc, json.loads(out)


def zip_hashes(path):
    with zipfile.ZipFile(path, "r") as z:
        return {n: hashlib.sha256(z.read(n)).hexdigest() for n in z.namelist()}


def verify_xml_all(path):
    with zipfile.ZipFile(path, "r") as z:
        for name in z.namelist():
            if name.endswith(".xml") or name.endswith(".rels"):
                ET.fromstring(z.read(name))


def verify_soffice_pdf(path, tmp_dir, label):
    if not shutil.which("soffice"):
        return 0
    outdir = os.path.join(tmp_dir, f"pdf_{label}")
    os.makedirs(outdir, exist_ok=True)
    rc, out, err = run(["soffice", "--headless", "--convert-to", "pdf", "--outdir", outdir, path])
    assert rc == 0, f"soffice failed on {label} (rc={rc}): {out}\n{err}"
    pdfs = [f for f in os.listdir(outdir) if f.endswith(".pdf")]
    assert len(pdfs) == 1, f"expected 1 PDF for {label}, got {pdfs}"
    pdf_sz = os.path.getsize(os.path.join(outdir, pdfs[0]))
    assert pdf_sz > 1000, f"PDF too small for {label}: {pdf_sz}"
    return pdf_sz


def build_test_pptx(path):
    prs = Presentation()
    s1 = prs.slides.add_slide(prs.slide_layouts[0])
    s1.shapes.title.text = "Q4 Architecture Review"
    s1.placeholders[1].text = "Zero-Dependency Document Harness"
    s1.notes_slide.notes_text_frame.text = "Remind board about 100x latency wins."

    s2 = prs.slides.add_slide(prs.slide_layouts[1])
    s2.shapes.title.text = "Core Engine Highlights"
    tf = s2.placeholders[1].text_frame
    p0 = tf.paragraphs[0]
    r1 = p0.add_run()
    r1.text = "Built on a zero-"
    r1.font.bold = True
    r2 = p0.add_run()
    r2.text = "dependency "
    r2.font.italic = True
    r2.font.color.rgb = RGBColor(0x1F, 0x4E, 0x79)
    r3 = p0.add_run()
    r3.text = "C11 engine."
    p1 = tf.add_paragraph()
    p1.text = "beta build passed beta tests in beta mode"

    s3 = prs.slides.add_slide(prs.slide_layouts[5])
    s3.shapes.title.text = "Benchmark Results"
    tbl = s3.shapes.add_table(3, 3, Inches(1), Inches(2), Inches(8), Inches(2)).table
    rows = [
        ["Metric", "v1", "v2"],
        ["Latency", "4.5 ms", "4.2 ms"],
        ["Formats", "4", "6"],
    ]
    for r_idx, row in enumerate(rows):
        for c_idx, val in enumerate(row):
            tbl.cell(r_idx, c_idx).text = val
    s3.notes_slide.notes_text_frame.text = "Slide 3 notes: compare against SaaS baseline."
    prs.save(path)


def build_test_xlsx(path):
    wb = openpyxl.Workbook()
    ws1 = wb.active
    ws1.title = "Revenue"
    hdr_font = Font(bold=True, color="FFFFFF")
    hdr_fill = PatternFill("solid", fgColor="1F4E79")
    ws1.append(["Product", "Q3", "Q4"])
    for col in range(1, 4):
        c = ws1.cell(row=1, column=col)
        c.font = hdr_font
        c.fill = hdr_fill

    data_font = Font(name="Calibri", size=11)
    for row in [["Starter", 100, 150], ["Pro", 250, 320], ["Team", 400, 510]]:
        ws1.append(row)
    for r in range(2, 5):
        for c in range(1, 4):
            ws1.cell(row=r, column=c).font = data_font

    ws1["A5"] = "Total"
    ws1["B5"] = "=SUM(B2:B4)"
    ws1["C5"] = "=SUM(C2:C4)"

    ws2 = wb.create_sheet("Assumptions")
    ws2.append(["Key", "Value"])
    ws2.append(["Currency", "USD"])
    ws2.append(["TaxRate", 0.18])
    wb.save(path)


def test_pptx(tmp):
    print("[v2 1/3] PPTX lossless outline/read/search/patch/diff/revert/validate + LibreOffice...")
    path = os.path.join(tmp, "deck.pptx")
    build_test_pptx(path)
    orig_hashes = zip_hashes(path)

    _, out = run_json([BIN, "outline", path])
    assert out["format"] == "pptx"
    assert len(out["headings"]) >= 3
    assert any(p["id"] == "s1_note0" for p in out["parts"])
    assert any(p["id"] == "s3_note0" for p in out["parts"])

    _, rd = run_json([BIN, "read", path, "--xml", "s2_p1", "s3_tbl0_r1_c2", "s3_note0"])
    bmap = {b["id"]: b for b in rd["blocks"]}
    assert bmap["s2_p1"]["text"] == "Built on a zero-dependency C11 engine."
    assert "<a:rPr" in bmap["s2_p1"]["xml"]
    assert bmap["s3_tbl0_r1_c2"]["text"] == "4.2 ms"
    assert "SaaS baseline" in bmap["s3_note0"]["text"]

    _, s_lit = run_json([BIN, "search", path, "zero-dependency"])
    assert s_lit["count"] == 2
    _, s_re = run_json([BIN, "search", path, "--regex", "4\\.[0-9] ms"])
    assert s_re["count"] == 2

    rc_bad, bad = run_json([BIN, "patch", path, "-"], [
        {"op": "replace_text", "id": "s2_p1", "old": "zero-dependency", "new": "ultra-fast", "expected_hash": "000000000000"}
    ], expect_ok=False)
    assert rc_bad == 2 and bad["aborted"] is True

    ops = [
        {"op": "replace_block", "id": "s1_p0", "text": "Q4 Final Architecture Review"},
        {"op": "replace_text", "id": "s2_p1", "old": "zero-dependency C11", "new": "lossless native C11", "expected_hash": bmap["s2_p1"]["hash"]},
        {"op": "replace_text", "id": "s2_p2", "old": "beta", "new": "prod", "replace_all": True},
        {"op": "set_cell", "id": "s3_tbl0_r1_c2", "text": "3.8 ms", "expected_hash": bmap["s3_tbl0_r1_c2"]["hash"]},
        {"op": "edit_part", "id": "s3_note0", "old": "SaaS baseline", "new": "cloud SaaS baseline"},
    ]
    _, pres = run_json([BIN, "patch", path, "-"], ops)
    assert pres["ok"] is True and pres["applied"] == 5

    after_hashes = zip_hashes(path)
    changed = {k for k in orig_hashes if orig_hashes[k] != after_hashes[k]}
    expected_changed = {
        "ppt/slides/slide1.xml",
        "ppt/slides/slide2.xml",
        "ppt/slides/slide3.xml",
        "ppt/notesSlides/notesSlide2.xml",
    }
    assert changed.issubset(expected_changed), f"unexpected modified PPTX entries: {changed - expected_changed}"
    untouched = len(orig_hashes) - len(changed)
    assert untouched >= 15, f"expected >=15 untouched ZIP entries, got {untouched}"

    _, v = run_json([BIN, "validate", path])
    assert v["valid"] is True
    verify_xml_all(path)

    prs = Presentation(path)
    assert prs.slides[0].shapes.title.text == "Q4 Final Architecture Review"
    s2_tf = prs.slides[1].placeholders[1].text_frame
    assert s2_tf.paragraphs[0].text == "Built on a lossless native C11 engine."
    assert s2_tf.paragraphs[0].runs[0].font.bold is True
    assert s2_tf.paragraphs[1].text == "prod build passed prod tests in prod mode"
    s3_tbl = [sh.table for sh in prs.slides[2].shapes if sh.has_table][0]
    assert s3_tbl.cell(1, 2).text == "3.8 ms"
    assert "cloud SaaS baseline" in prs.slides[2].notes_slide.notes_text_frame.text

    pdf_sz = verify_soffice_pdf(path, tmp, "pptx")

    _, df = run_json([BIN, "diff", path])
    assert len(df["modified"]) == 5
    _, rv = run_json([BIN, "revert", path])
    assert rv["reverted"] is True
    assert zip_hashes(path) == orig_hashes
    print(f"  PPTX OK ({untouched}/{len(orig_hashes)} ZIP entries byte-identical, PDF {pdf_sz} B)")


def test_xlsx(tmp):
    print("[v2 2/3] XLSX lossless outline/read/search/patch/diff/revert/validate + LibreOffice...")
    path = os.path.join(tmp, "model.xlsx")
    build_test_xlsx(path)
    orig_hashes = zip_hashes(path)

    _, out = run_json([BIN, "outline", path])
    assert out["format"] == "xlsx"
    assert len(out["sheets"]) == 2
    assert out["sheets"][0]["name"] == "Revenue"
    assert out["sheets"][1]["name"] == "Assumptions"

    _, rd_sheet = run_json([BIN, "read", path, "sheet2"])
    assert len(rd_sheet["blocks"]) == 6
    _, rd_range = run_json([BIN, "read", path, "sheet1!1:2"])
    assert len(rd_range["blocks"]) == 6
    _, rd_cell = run_json([BIN, "read", path, "--xml", "sheet1!A2", "sheet1!B2", "sheet1!B5"])
    cmap = {b["id"]: b for b in rd_cell["blocks"]}
    assert cmap["sheet1!A2"]["text"] == "Starter"
    assert cmap["sheet1!B2"]["text"] == "100"
    assert cmap["sheet1!B5"]["formula"] == "=SUM(B2:B4)"
    orig_style_attr = 's="' in cmap["sheet1!A2"]["xml"]

    _, s_str = run_json([BIN, "search", path, "Starter"])
    assert s_str["count"] == 1 and s_str["matches"][0]["id"] == "sheet1!A2"
    _, s_fml = run_json([BIN, "search", path, "SUM"])
    assert s_fml["count"] == 2

    rc_bad, bad = run_json([BIN, "patch", path, "-"], [
        {"op": "set_cell", "id": "sheet1!B2", "value": 999, "expected_hash": "deadbeef1234"}
    ], expect_ok=False)
    assert rc_bad == 2 and bad["aborted"] is True

    ops = [
        {"op": "set_cell", "id": "sheet1!A2", "text": "Starter Plus", "expected_hash": cmap["sheet1!A2"]["hash"]},
        {"op": "set_cell", "id": "sheet1!B2", "value": 125.5, "expected_hash": cmap["sheet1!B2"]["hash"]},
        {"op": "set_cell", "id": "sheet1!D1", "text": "Notes"},
        {"op": "set_cell", "id": "sheet1!D5", "formula": "=AVERAGE(B2:B4)"},
        {"op": "add_row", "sheet": "sheet1", "cells": ["Enterprise", 600, 750]},
        {"op": "delete_row", "sheet": "sheet1", "row": 3},
    ]
    _, pres = run_json([BIN, "patch", path, "-"], ops)
    assert pres["ok"] is True and pres["applied"] == 6

    after_hashes = zip_hashes(path)
    changed = {k for k in orig_hashes if orig_hashes[k] != after_hashes[k]}
    assert changed == {"xl/worksheets/sheet1.xml"}, f"expected ONLY sheet1.xml changed, got {changed}"
    untouched = len(orig_hashes) - len(changed)

    _, v = run_json([BIN, "validate", path])
    assert v["valid"] is True
    verify_xml_all(path)

    wb = openpyxl.load_workbook(path)
    ws = wb["Revenue"]
    assert ws["A2"].value == "Starter Plus"
    assert ws["B2"].value == 125.5
    assert ws["D1"].value == "Notes"
    assert ws["A3"].value == "Team"
    assert ws["A4"].value == "Total"
    assert ws["D4"].value == "=AVERAGE(B2:B4)"
    assert ws["A5"].value == "Enterprise"
    assert ws["B5"].value == 600
    if orig_style_attr:
        _, rd_a2 = run_json([BIN, "read", path, "--xml", "sheet1!A2"])
        assert 's="' in rd_a2["blocks"][0]["xml"]

    pdf_sz = verify_soffice_pdf(path, tmp, "xlsx")

    _, df = run_json([BIN, "diff", path])
    assert len(df["modified"]) >= 1
    _, rv = run_json([BIN, "revert", path])
    assert rv["reverted"] is True
    assert zip_hashes(path) == orig_hashes
    print(f"  XLSX OK ({untouched}/{len(orig_hashes)} ZIP entries byte-identical, PDF {pdf_sz} B)")


def test_create_and_mcp(tmp):
    print("[v2 3/3] create (Markdown -> DOCX) + Tracked Changes round-trip + MCP doc_create...")
    md_path = os.path.join(tmp, "spec.md")
    out_docx = os.path.join(tmp, "spec.docx")
    bt = chr(96)
    md_content = (
        "# Engine Specification\n\n"
        f"This document describes the **zero-dependency** *native* {bt}docpatch{bt} engine.\n\n"
        "## Core Primitives\n\n"
        f"- Fast {bt}outline{bt} and {bt}read{bt} in milliseconds\n"
        "- Lossless **byte-range** patching\n\n"
        "### Workflow Steps\n\n"
        "1. Inspect structure\n"
        "2. Apply atomic patches\n\n"
        "| Format | Engine | Lossless |\n"
        "|--------|--------|----------|\n"
        "| DOCX   | OOXML  | Yes      |\n"
        "| PPTX   | OOXML  | Yes      |\n"
        "| XLSX   | OOXML  | Yes      |\n"
    )
    with open(md_path, "w") as f:
        f.write(md_content)

    _, cr = run_json([BIN, "create", out_docx, "--from", md_path])
    assert cr["ok"] is True and cr["blocks"] >= 8

    _, v = run_json([BIN, "validate", out_docx])
    assert v["valid"] is True
    verify_xml_all(out_docx)

    d = docx.Document(out_docx)
    assert d.paragraphs[0].text == "Engine Specification"
    assert d.paragraphs[0].style.name == "Heading 1"
    assert any(r.bold and r.text == "zero-dependency" for r in d.paragraphs[1].runs)
    assert any(r.italic and r.text == "native" for r in d.paragraphs[1].runs)
    assert len(d.tables) == 1
    assert len(d.tables[0].rows) == 4 and len(d.tables[0].columns) == 3
    assert d.tables[0].cell(1, 0).text == "DOCX"

    pdf_sz1 = verify_soffice_pdf(out_docx, tmp, "create_orig")

    _, ol = run_json([BIN, "outline", out_docx])
    assert ol["format"] == "docx" and ol["counts"]["headings"] == 3 and ol["counts"]["tables"] == 1
    _, pt = run_json([BIN, "patch", out_docx, "-"], {
        "track_changes": True,
        "author": "docpatch-v2",
        "ops": [
            {"op": "replace_text", "id": "p_1", "old": "zero-dependency", "new": "ultra-minimalist"},
            {"op": "set_cell", "id": "tbl_0_r1_c2", "text": "100%"},
        ],
    })
    assert pt["ok"] is True and pt["applied"] == 2
    _, ol2 = run_json([BIN, "outline", out_docx])
    assert ol2["counts"]["tracked_changes"] >= 2
    _, v2 = run_json([BIN, "validate", out_docx])
    assert v2["valid"] is True
    pdf_sz2 = verify_soffice_pdf(out_docx, tmp, "create_redlined")

    stdin_docx = os.path.join(tmp, "stdin.docx")
    rc_in, out_in, err_in = run([BIN, "create", stdin_docx, "--title", "Quick Note", "--from", "-"], b"Body paragraph.\n")
    assert rc_in == 0, err_in
    assert json.loads(out_in)["ok"] is True
    _, v_in = run_json([BIN, "validate", stdin_docx])
    assert v_in["valid"] is True

    mcp_docx = os.path.join(tmp, "mcp_created.docx")
    reqs = "\n".join([
        json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}),
        json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}),
        json.dumps({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {
            "name": "doc_create",
            "arguments": {"path": mcp_docx, "title": "MCP Doc", "markdown": "Created via **MCP**."}
        }}),
        json.dumps({"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {
            "name": "doc_validate", "arguments": {"path": mcp_docx}
        }}),
    ]) + "\n"
    rc_m, out_m, err_m = run([BIN, "mcp"], reqs.encode("utf-8"))
    assert rc_m == 0, err_m
    resps = [json.loads(line) for line in out_m.strip().splitlines()]
    tools_payload = json.dumps(resps[1]["result"])
    tools = resps[1]["result"]["tools"]
    assert len(tools) == 7, f"expected 7 MCP tools, got {len(tools)}"
    assert len(tools_payload) < 2200, f"MCP tools/list too large: {len(tools_payload)} B"
    assert resps[2]["result"]["isError"] is False
    assert json.loads(resps[3]["result"]["content"][0]["text"])["valid"] is True
    print(f"  create + Tracked Changes + MCP OK (PDFs {pdf_sz1} B / {pdf_sz2} B, MCP schema {len(tools_payload)} B / ~{len(tools_payload)//4} tok)")


def bench_v2(tmp):
    if "asan" in os.path.basename(BIN):
        return
    print("[v2 bench] Measuring median latencies (10 cold CLI runs each)...")
    pptx_p = os.path.join(tmp, "b.pptx")
    xlsx_p = os.path.join(tmp, "b.xlsx")
    md_p = os.path.join(tmp, "b.md")
    out_p = os.path.join(tmp, "b_out.docx")
    build_test_pptx(pptx_p)
    build_test_xlsx(xlsx_p)
    with open(md_p, "w") as f:
        f.write("# Title\n\nSome **bold** and *italic* text.\n\n| A | B |\n|---|---|\n| 1 | 2 |\n")

    def med_ms(fn):
        ts = []
        for _ in range(10):
            t0 = time.perf_counter()
            fn()
            ts.append((time.perf_counter() - t0) * 1000.0)
        return statistics.median(ts)

    t_pptx_ol = med_ms(lambda: run([BIN, "outline", pptx_p]))
    t_pptx_pt = med_ms(lambda: run([BIN, "patch", pptx_p, "-"], json.dumps([
        {"op": "replace_block", "id": "s1_p0", "text": "Updated Title"}
    ]).encode()))
    t_xlsx_ol = med_ms(lambda: run([BIN, "outline", xlsx_p]))
    t_xlsx_pt = med_ms(lambda: run([BIN, "patch", xlsx_p, "-"], json.dumps([
        {"op": "set_cell", "id": "sheet1!B2", "value": 123}
    ]).encode()))
    t_create = med_ms(lambda: run([BIN, "create", out_p, "--from", md_p]))
    print(f"  PPTX outline: {t_pptx_ol:.2f} ms | PPTX patch: {t_pptx_pt:.2f} ms")
    print(f"  XLSX outline: {t_xlsx_ol:.2f} ms | XLSX patch: {t_xlsx_pt:.2f} ms")
    print(f"  create (.md -> .docx): {t_create:.2f} ms")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        test_pptx(tmp)
        test_xlsx(tmp)
        test_create_and_mcp(tmp)
        bench_v2(tmp)
    print("\nALL V2 TESTS PASSED (PPTX + XLSX + create + MCP + LibreOffice).")


if __name__ == "__main__":
    main()
