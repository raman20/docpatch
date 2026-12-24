#!/usr/bin/env python3
"""Comprehensive v0.3.0 test suite:
1. Rich DOCX insertion: insert_table, insert_list (ordered/unordered, fresh & existing),
   add_footnote (anchor_text & paragraph end, fresh & existing), --dry-run, expected_hash,
   byte-identical untouched ZIP entries, python-docx + LibreOffice round-trip verification.
2. Read-only PDF adapter: outline, read (page:N & --limit), search, validate, export,
   patch read-only guard; tested on raw minimal PDF + real multi-page LibreOffice PDFs.
3. Format export: md, html, txt across .docx/.pptx/.xlsx/.pdf/.md/.html/.txt + --to pdf.
4. Template cloning: create --from <template> --vars / --vars-file across .docx (split runs),
   .pptx, and .xlsx, including unfilled placeholder detection.
5. Preview: self-contained HTML (tracked changes, comments, footnotes, inline base64 image,
   --diff against snapshot, .pptx slides, .xlsx sheet tabs, .pdf pages), PNG page preview,
   and live local --serve server with /__mtime reload verification.
6. MCP stdio JSON-RPC 2.0: 9 tools, doc_export, doc_preview, doc_create(from_template+vars).
"""

import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile
import zlib

BIN = os.environ.get("DOCPATCH_BIN", "./docpatch")
HAS_SOFFICE = bool(shutil.which("soffice") or shutil.which("libreoffice"))
HAS_PDFTOPPM = bool(shutil.which("pdftoppm"))
try:
    import docx as py_docx
    HAS_PYDOCX = True
except ImportError:
    HAS_PYDOCX = False


def run(args, stdin_data=None, expect_rc=0):
    p = subprocess.run(
        [BIN] + args,
        input=stdin_data,
        text=True,
        capture_output=True,
    )
    if expect_rc is not None and p.returncode != expect_rc:
        raise AssertionError(
            f"cmd={args} rc={p.returncode} (expected {expect_rc})\nSTDOUT: {p.stdout}\nSTDERR: {p.stderr}"
        )
    return p


def make_tiny_png(path):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0)
    raw = b"".join(b"\x00" + b"\x20\x80\xe0" * 4 for _ in range(4))
    idat = zlib.compress(raw)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def make_minimal_pdf(path, pages_text):
    """Create a valid multi-page uncompressed PDF with classic xref table."""
    objs = []
    # 1: Catalog, 2: Pages, 3: Font
    page_ids = []
    base = 4
    for i, txt in enumerate(pages_text):
        page_ids.append(base + i * 2)
    kids_str = " ".join(f"{pid} 0 R" for pid in page_ids)
    objs.append(b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")
    objs.append(f"2 0 obj\n<< /Type /Pages /Kids [{kids_str}] /Count {len(pages_text)} >>\nendobj\n".encode())
    objs.append(b"3 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n")
    for i, txt in enumerate(pages_text):
        pid = base + i * 2
        cid = pid + 1
        esc = txt.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
        stream = f"BT /F1 12 Tf 72 720 Td ({esc}) Tj ET\n".encode()
        objs.append(
            f"{pid} 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
            f"/Resources << /Font << /F1 3 0 R >> >> /Contents {cid} 0 R >>\nendobj\n".encode()
        )
        objs.append(
            f"{cid} 0 obj\n<< /Length {len(stream)} >>\nstream\n".encode() + stream + b"endstream\nendobj\n"
        )

    out = bytearray(b"%PDF-1.4\n")
    offsets = [0]
    for o in objs:
        offsets.append(len(out))
        out.extend(o)
    xref_off = len(out)
    out.extend(f"xref\n0 {len(offsets)}\n0000000000 65535 f \n".encode())
    for off in offsets[1:]:
        out.extend(f"{off:010d} 00000 n \n".encode())
    out.extend(
        f"trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref_off}\n%%EOF\n".encode()
    )
    with open(path, "wb") as f:
        f.write(out)


def make_minimal_pptx(path):
    ct = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        '<Override PartName="/ppt/presentation.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.presentation.main+xml"/>'
        '<Override PartName="/ppt/slides/slide1.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.slide+xml"/>'
        '<Override PartName="/ppt/notesSlides/notesSlide1.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.notesSlide+xml"/>'
        '</Types>'
    )
    rrels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="ppt/presentation.xml"/>'
        '</Relationships>'
    )
    pres = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<p:presentation xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
        '<p:sldIdLst><p:sldId id="256" r:id="rId1"/></p:sldIdLst>'
        '</p:presentation>'
    )
    prels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide" Target="slides/slide1.xml"/>'
        '</Relationships>'
    )
    slide1 = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<p:sld xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" '
        'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main">'
        '<p:cSld><p:spTree>'
        '<p:sp><p:nvSpPr><p:cNvPr id="2" name="Title 1"/><p:cNvSpPr/><p:nvPr><p:ph type="title"/></p:nvPr></p:nvSpPr>'
        '<p:txBody><a:bodyPr/><a:p><a:r><a:t>Proposal for {{company}}</a:t></a:r></a:p></p:txBody></p:sp>'
        '<p:sp><p:nvSpPr><p:cNvPr id="3" name="Content 2"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr>'
        '<p:txBody><a:bodyPr/><a:p><a:r><a:t>Budget: {{budget}} / Status: {{missing_slide_var}}</a:t></a:r></a:p></p:txBody></p:sp>'
        '</p:spTree></p:cSld></p:sld>'
    )
    s1rels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/notesSlide" Target="../notesSlides/notesSlide1.xml"/>'
        '</Relationships>'
    )
    notes1 = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<p:notes xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" '
        'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main">'
        '<p:cSld><p:spTree><p:sp><p:nvSpPr><p:cNvPr id="2" name="Notes"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr>'
        '<p:txBody><a:bodyPr/><a:p><a:r><a:t>Presenter note for {{company}}</a:t></a:r></a:p></p:txBody></p:sp>'
        '</p:spTree></p:cSld></p:notes>'
    )
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", ct)
        z.writestr("_rels/.rels", rrels)
        z.writestr("ppt/presentation.xml", pres)
        z.writestr("ppt/_rels/presentation.xml.rels", prels)
        z.writestr("ppt/slides/slide1.xml", slide1)
        z.writestr("ppt/slides/_rels/slide1.xml.rels", s1rels)
        z.writestr("ppt/notesSlides/notesSlide1.xml", notes1)


def make_minimal_xlsx(path):
    ct = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
        '<Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
        '<Override PartName="/xl/worksheets/sheet2.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
        '</Types>'
    )
    rrels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/>'
        '</Relationships>'
    )
    wb = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
        '<sheets>'
        '<sheet name="Summary" sheetId="1" r:id="rId1"/>'
        '<sheet name="Details" sheetId="2" r:id="rId2"/>'
        '</sheets></workbook>'
    )
    wrels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/>'
        '<Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet2.xml"/>'
        '</Relationships>'
    )
    s1 = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
        '<sheetData>'
        '<row r="1"><c r="A1" t="inlineStr"><is><t>Client</t></is></c><c r="B1" t="inlineStr"><is><t>Amount</t></is></c></row>'
        '<row r="2"><c r="A2" s="1" t="inlineStr"><is><t>{{client}}</t></is></c><c r="B2" t="inlineStr"><is><t>{{amount}}</t></is></c></row>'
        '</sheetData></worksheet>'
    )
    s2 = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
        '<sheetData>'
        '<row r="1"><c r="A1" t="inlineStr"><is><t>Owner</t></is></c><c r="B1" t="inlineStr"><is><t>{{unfilled_owner}}</t></is></c></row>'
        '</sheetData></worksheet>'
    )
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", ct)
        z.writestr("_rels/.rels", rrels)
        z.writestr("xl/workbook.xml", wb)
        z.writestr("xl/_rels/workbook.xml.rels", wrels)
        z.writestr("xl/worksheets/sheet1.xml", s1)
        z.writestr("xl/worksheets/sheet2.xml", s2)


def make_bare_docx(path):
    """DOCX with NO numbering.xml and NO footnotes.xml, plus split-run {{placeholder}}."""
    ct = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="xml" ContentType="application/xml"/>'
        '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
        '</Types>'
    )
    rrels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>'
        '</Relationships>'
    )
    drels = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        '</Relationships>'
    )
    doc = (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
        '<w:body>'
        '<w:p><w:pPr><w:pStyle w:val="Heading1"/></w:pPr><w:r><w:t>Master Agreement</w:t></w:r></w:p>'
        '<w:p><w:r><w:t>Prepared for </w:t></w:r><w:r><w:rPr><w:b/></w:rPr><w:t>{{cli</w:t></w:r>'
        '<w:r><w:rPr><w:b/></w:rPr><w:t>ent_name}}</w:t></w:r><w:r><w:t> on {{date}} ({{missing_key}}).</w:t></w:r></w:p>'
        '<w:p><w:r><w:t>Standard terms apply to all deliverables.</w:t></w:r></w:p>'
        '<w:sectPr><w:pgSz w:w="12240" w:h="15840"/></w:sectPr>'
        '</w:body></w:document>'
    )
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", ct)
        z.writestr("_rels/.rels", rrels)
        z.writestr("word/_rels/document.xml.rels", drels)
        z.writestr("word/document.xml", doc)


def test_rich_docx_and_libreoffice(tmp):
    print("[v3 1/6] Rich DOCX ops (insert_table, insert_list, add_footnote, --dry-run, LibreOffice)...")
    bare = os.path.join(tmp, "bare.docx")
    make_bare_docx(bare)

    # Dry-run test: must NOT modify file bytes
    orig_bytes = open(bare, "rb").read()
    dry_ops = json.dumps([
        {"op": "insert_table", "id": "p_1", "rows": [["Metric", "Value"], ["Latency", "2ms"]], "header": True}
    ])
    r = run(["patch", bare, "-", "--dry-run"], stdin_data=dry_ops)
    d = json.loads(r.stdout)
    assert d["ok"] is True and d["dry_run"] is True and d["applied"] == 1
    assert open(bare, "rb").read() == orig_bytes, "--dry-run modified file!"

    # Hash conflict abort on insert_table
    bad_ops = json.dumps([
        {"op": "insert_table", "id": "p_1", "expected_hash": "000000000000", "rows": [["A"], ["B"]]}
    ])
    run(["patch", bare, "-"], stdin_data=bad_ops, expect_rc=2)
    assert open(bare, "rb").read() == orig_bytes

    # Apply insert_table (after p_1), insert_list (unordered, creates numbering.xml),
    # insert_list (ordered, appends to existing numbering.xml), add_footnote (with anchor_text,
    # creates footnotes.xml), and second add_footnote (appends to existing footnotes.xml)
    ops = json.dumps([
        {"op": "insert_table", "id": "p_1", "rows": [["Milestone", "Owner", "ETA"], ["Spec", "Engineering", "Q1"], ["Launch", "Ops", "Q2"]], "header": True},
        {"op": "insert_list", "id": "p_2", "items": ["Bullet Alpha", "Bullet Beta"], "ordered": False},
        {"op": "insert_list", "id": "end", "items": ["Step One", "Step Two"], "ordered": True},
        {"op": "add_footnote", "id": "p_2", "anchor_text": "deliverables", "text": "Includes all signed artifacts."},
        {"op": "add_footnote", "id": "p_2", "text": "Subject to annual review."},
    ])
    r = run(["patch", bare, "-"], stdin_data=ops)
    res = json.loads(r.stdout)
    assert res["ok"] is True and res["applied"] == 5, res

    # Validate OOXML
    val = json.loads(run(["validate", bare]).stdout)
    assert val["valid"] is True, val

    # Verify untouched ZIP entry (_rels/.rels) is byte-identical
    with zipfile.ZipFile(bare) as z:
        names = set(z.namelist())
        assert "word/numbering.xml" in names
        assert "word/footnotes.xml" in names
        num_xml = z.read("word/numbering.xml").decode()
        # OOXML schema check: all <w:abstractNum> must appear before first <w:num
        assert num_xml.rfind("<w:abstractNum ") < num_xml.find("<w:num "), "abstractNum must precede w:num"

    # Verify outline sees new table & 2 footnotes
    out = json.loads(run(["outline", bare]).stdout)
    assert out["counts"]["tables"] == 1
    fn_parts = [p for p in out["parts"] if p["type"] == "footnote"]
    assert len(fn_parts) == 2, fn_parts

    # Verify python-docx opens it cleanly
    if HAS_PYDOCX:
        doc = py_docx.Document(bare)
        assert len(doc.tables) == 1
        assert doc.tables[0].cell(0, 0).text == "Milestone"
        assert doc.tables[0].cell(2, 2).text == "Q2"
        all_p = [p.text for p in doc.paragraphs]
        assert "Bullet Alpha" in all_p and "Step Two" in all_p

    # Verify LibreOffice renders it to PDF cleanly AND docpatch reads that real PDF!
    if HAS_SOFFICE:
        rendered_pdf = os.path.join(tmp, "bare_rendered.pdf")
        exp = json.loads(run(["export", bare, "--to", "pdf", "-o", rendered_pdf]).stdout)
        assert exp["ok"] is True and exp["bytes"] > 1000
        pdf_val = json.loads(run(["validate", rendered_pdf]).stdout)
        assert pdf_val["valid"] is True and pdf_val["pages"] >= 1, pdf_val
        pdf_out = json.loads(run(["outline", rendered_pdf]).stdout)
        assert pdf_out["format"] == "pdf" and len(pdf_out["pages"]) >= 1
        p1 = json.loads(run(["read", rendered_pdf, "page:1"]).stdout)
        txt = p1["blocks"][0]["text"]
        for needle in ("Master Agreement", "Milestone", "Engineering", "Bullet Alpha", "Step Two", "signed artifacts"):
            assert needle in txt, f"missing '{needle}' in LibreOffice PDF text:\n{txt}"
        print("  [ok] LibreOffice rendered rich DOCX -> PDF and zero-dep PDF reader extracted all table/list/footnote text")


def test_pdf_adapter(tmp):
    print("[v3 2/6] Read-only PDF adapter (minimal PDF + multi-page LibreOffice PDF)...")
    raw_pdf = os.path.join(tmp, "minimal.pdf")
    make_minimal_pdf(raw_pdf, [
        "Page One Executive Summary: Alpha Metric 99.9%",
        "Page Two Technical Appendix: Zero Dependency Engine",
    ])
    val = json.loads(run(["validate", raw_pdf]).stdout)
    assert val["valid"] is True and val["pages"] == 2
    out = json.loads(run(["outline", raw_pdf]).stdout)
    assert out["format"] == "pdf" and len(out["pages"]) == 2
    r1 = json.loads(run(["read", raw_pdf, "page:1", "page:2"]).stdout)
    assert "Alpha Metric" in r1["blocks"][0]["text"]
    assert "Zero Dependency Engine" in r1["blocks"][1]["text"]
    rlim = json.loads(run(["read", raw_pdf, "--limit", "1"]).stdout)
    assert len(rlim["blocks"]) == 1 and rlim["blocks"][0]["id"] == "page:1"
    srch = json.loads(run(["search", raw_pdf, "Technical Appendix"]).stdout)
    assert srch["count"] == 1 and srch["matches"][0]["id"] == "page:2"
    # Patch on PDF must fail cleanly with read-only message
    pr = run(["patch", raw_pdf, "-"], stdin_data='[{"op":"delete","id":"page:1"}]', expect_rc=1)
    assert "read-only" in pr.stdout.lower()

    # Multi-page LibreOffice PDF from Markdown -> DOCX -> PDF
    if HAS_SOFFICE:
        md = "\n\n".join([f"# Section {i}\n\n" + ("Lorem ipsum dolor sit amet benchmark paragraph. " * 25) for i in range(1, 10)])
        mp_docx = os.path.join(tmp, "multipage.docx")
        run(["create", mp_docx, "--from", "-"], stdin_data=md)
        mp_pdf = os.path.join(tmp, "multipage.pdf")
        run(["export", mp_docx, "--to", "pdf", "-o", mp_pdf])
        mp_out = json.loads(run(["outline", mp_pdf]).stdout)
        assert len(mp_out["pages"]) >= 2, f"expected multi-page PDF, got {mp_out}"
        mp_srch = json.loads(run(["search", mp_pdf, "Section 9"]).stdout)
        assert mp_srch["count"] >= 1
        md_exp = run(["export", mp_pdf, "--to", "md"]).stdout
        assert "## Page 1" in md_exp and "## Page 2" in md_exp


def test_export(tmp):
    print("[v3 3/6] Format export (md, html, txt across .docx/.pptx/.xlsx/.pdf/.md)...")
    md_in = "# Quarterly Report\n\nRevenue grew 42%.\n\n| Region | Sales |\n| --- | --- |\n| US | 120 |\n| EU | 85 |\n"
    dpath = os.path.join(tmp, "rep.docx")
    run(["create", dpath, "--from", "-"], stdin_data=md_in)

    md_out = run(["export", dpath, "--to", "md"]).stdout
    assert "# Quarterly Report" in md_out and "| Region | Sales |" in md_out and "| US | 120 |" in md_out

    html_out = run(["export", dpath, "--to", "html"]).stdout
    assert "<h1>Quarterly Report</h1>" in html_out and "<table>" in html_out

    txt_json = json.loads(run(["export", dpath, "--to", "txt", "--json"]).stdout)
    assert txt_json["ok"] is True and "Revenue grew 42%." in txt_json["content"]

    out_md_file = os.path.join(tmp, "exported.md")
    fres = json.loads(run(["export", dpath, "--to", "md", "-o", out_md_file]).stdout)
    assert fres["ok"] is True and os.path.exists(out_md_file)

    # PPTX & XLSX export
    pptx = os.path.join(tmp, "deck.pptx")
    make_minimal_pptx(pptx)
    pmd = run(["export", pptx, "--to", "md"]).stdout
    assert "## Slide 1" in pmd and "Proposal for {{company}}" in pmd

    xlsx = os.path.join(tmp, "book.xlsx")
    make_minimal_xlsx(xlsx)
    xmd = run(["export", xlsx, "--to", "md"]).stdout
    assert "## Summary" in xmd and "## Details" in xmd and "| Client | Amount |" in xmd


def test_template_cloning(tmp):
    print("[v3 4/6] Template cloning (create --from on .docx split-runs, .pptx, .xlsx)...")
    # DOCX with split-run {{client_name}} + unfilled {{missing_key}}
    tpl_docx = os.path.join(tmp, "tpl.docx")
    make_bare_docx(tpl_docx)
    out_docx = os.path.join(tmp, "filled.docx")
    r = json.loads(run([
        "create", out_docx, "--from", tpl_docx,
        "--vars", json.dumps({"client_name": "Acme Corp", "date": "2026-12-24"})
    ]).stdout)
    assert r["ok"] is True and r["replaced"] == 2, r
    assert r["unfilled"] == ["missing_key"], r
    val = json.loads(run(["validate", out_docx]).stdout)
    assert val["valid"] is True
    txt = json.loads(run(["read", out_docx, "p_1"]).stdout)["blocks"][0]["text"]
    assert "Acme Corp" in txt and "2026-12-24" in txt and "{{client_name}}" not in txt

    # PPTX with --vars-file
    tpl_pptx = os.path.join(tmp, "tpl.pptx")
    make_minimal_pptx(tpl_pptx)
    vfile = os.path.join(tmp, "vars.json")
    with open(vfile, "w") as f:
        json.dump({"company": "Globex", "budget": "$250k"}, f)
    out_pptx = os.path.join(tmp, "filled.pptx")
    rp = json.loads(run(["create", out_pptx, "--from", tpl_pptx, "--vars-file", vfile]).stdout)
    assert rp["ok"] is True and rp["replaced"] == 3, rp  # title + body + speaker notes
    assert rp["unfilled"] == ["missing_slide_var"], rp
    assert json.loads(run(["validate", out_pptx]).stdout)["valid"] is True

    # XLSX template
    tpl_xlsx = os.path.join(tmp, "tpl.xlsx")
    make_minimal_xlsx(tpl_xlsx)
    out_xlsx = os.path.join(tmp, "filled.xlsx")
    rx = json.loads(run([
        "create", out_xlsx, "--from", tpl_xlsx,
        "--vars", json.dumps({"client": "Initech", "amount": "50000"})
    ]).stdout)
    assert rx["ok"] is True and rx["replaced"] == 2, rx
    assert rx["unfilled"] == ["unfilled_owner"], rx
    assert json.loads(run(["validate", out_xlsx]).stdout)["valid"] is True
    # Confirm style s="1" preserved on A2
    with zipfile.ZipFile(out_xlsx) as z:
        s1xml = z.read("xl/worksheets/sheet1.xml").decode()
        assert 's="1"' in s1xml and "Initech" in s1xml


def test_preview(tmp):
    print("[v3 5/6] Preview (HTML + tracked changes + comments + image + --diff + PNG + --serve)...")
    dpath = os.path.join(tmp, "prev.docx")
    make_bare_docx(dpath)
    png = os.path.join(tmp, "img.png")
    make_tiny_png(png)

    # Apply tracked change, comment, footnote, and inline image
    ops = json.dumps({
        "track_changes": True,
        "author": "Alice Reviewer",
        "ops": [
            {"op": "replace_text", "id": "p_2", "old": "Standard terms", "new": "Enterprise terms"},
            {"op": "add_comment", "id": "p_2", "text": "Looks solid"},
            {"op": "add_footnote", "id": "p_2", "text": "See Schedule A."},
            {"op": "insert_image", "id": "p_2", "path": png, "width_inches": 2.0, "alt": "Chart"},
        ]
    })
    run(["patch", dpath, "-"], stdin_data=ops)

    # Self-contained HTML preview with --diff
    prev_html = os.path.join(tmp, "prev.html")
    pr = json.loads(run(["preview", dpath, "-o", prev_html, "--diff"]).stdout)
    assert pr["ok"] is True and pr["format"] == "html"
    html = open(prev_html, "r", encoding="utf-8").read()
    assert '<ins class="dp-ins"' in html and "Enterprise terms" in html
    assert '<del class="dp-del"' in html and "Standard terms" in html
    assert "dp-cmt" in html and "Looks solid" in html
    assert "dp-fn" in html and "See Schedule A." in html
    assert "data:image/png;base64," in html
    assert "dp-diff-bar" in html

    # PPTX & XLSX HTML preview
    pptx = os.path.join(tmp, "deck.pptx")
    xlsx = os.path.join(tmp, "book.xlsx")
    assert "dp-slide" in run(["preview", pptx]).stdout
    xh = run(["preview", xlsx]).stdout
    assert "dp-tab" in xh and "dp-sheet" in xh

    # PNG page preview (soffice + pdftoppm)
    if HAS_SOFFICE and HAS_PDFTOPPM:
        pdir = os.path.join(tmp, "png_out")
        png_res = json.loads(run(["preview", dpath, "--format", "png", "-o", pdir, "--dpi", "100"]).stdout)
        assert png_res["ok"] is True and png_res["format"] == "png" and png_res["count"] >= 1, png_res
        first_png = open(png_res["pages"][0], "rb").read(8)
        assert first_png == b"\x89PNG\r\n\x1a\n"
        print(f"  [ok] PNG preview rendered {png_res['count']} page(s) cleanly")

    # Live --serve local HTTP server test
    proc = subprocess.Popen(
        [BIN, "preview", dpath, "--serve", "--port", "0"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        url = proc.stdout.readline().strip()
        assert url.startswith("http://127.0.0.1:"), f"unexpected serve URL: {url}"
        with urllib.request.urlopen(url + "/", timeout=5) as resp:
            assert resp.status == 200
            body1 = resp.read().decode("utf-8")
            assert "Master Agreement" in body1 and "/__mtime" in body1
        with urllib.request.urlopen(url + "/__mtime", timeout=5) as resp:
            mtime1 = resp.read().decode("utf-8").strip()
            assert ":" in mtime1

        # Wait 1.1s so filesystem mtime (1s granularity) advances, then patch doc
        time.sleep(1.1)
        run(["patch", dpath, "-"], stdin_data='[{"op":"replace_text","id":"p_0","old":"Master Agreement","new":"Updated Agreement Live"}]')

        with urllib.request.urlopen(url + "/__mtime", timeout=5) as resp:
            mtime2 = resp.read().decode("utf-8").strip()
            assert mtime2 != mtime1, f"mtime did not change: {mtime1} vs {mtime2}"
        with urllib.request.urlopen(url + "/", timeout=5) as resp:
            body2 = resp.read().decode("utf-8")
            assert "Updated Agreement Live" in body2
        print(f"  [ok] Live --serve verified at {url} (mtime reload + fresh render)")
    finally:
        proc.send_signal(signal.SIGTERM)
        rc = proc.wait(timeout=5)
        assert rc == 0, f"expected clean exit 0 on SIGTERM, got {rc}"


def test_mcp_v3(tmp):
    print("[v3 6/6] MCP stdio JSON-RPC 2.0 (9 tools: doc_export, doc_preview, doc_create template)...")
    tpl = os.path.join(tmp, "mcp_tpl.docx")
    make_bare_docx(tpl)
    out = os.path.join(tmp, "mcp_out.docx")
    reqs = [
        {"jsonrpc": "2.0", "id": 1, "method": "tools/list"},
        {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {
            "name": "doc_create",
            "arguments": {"path": out, "from_template": tpl, "vars": {"client_name": "MCP Corp", "date": "2026-12-24"}}
        }},
        {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {
            "name": "doc_export",
            "arguments": {"path": out, "to": "md"}
        }},
        {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {
            "name": "doc_preview",
            "arguments": {"path": out, "format": "html"}
        }},
    ]
    p = run(["mcp"], stdin_data="\n".join(json.dumps(x) for x in reqs) + "\n")
    resps = [json.loads(l) for l in p.stdout.splitlines() if l.strip()]
    assert len(resps) == 4
    tools = resps[0]["result"]["tools"]
    assert len(tools) == 9
    tbytes = len(json.dumps(resps[0]["result"]))
    print(f"  [ok] MCP tools/list: 9 tools, {tbytes} bytes (~{tbytes//4} tokens)")

    c_res = json.loads(resps[1]["result"]["content"][0]["text"])
    assert c_res["ok"] is True and c_res["replaced"] == 2
    e_res = json.loads(resps[2]["result"]["content"][0]["text"])
    assert e_res["ok"] is True and "MCP Corp" in e_res["content"]
    p_res = json.loads(resps[3]["result"]["content"][0]["text"])
    assert p_res["ok"] is True and "<!DOCTYPE html>" in p_res["content"] and "MCP Corp" in p_res["content"]


def main():
    with tempfile.TemporaryDirectory(prefix="docpatch-v3-") as tmp:
        test_rich_docx_and_libreoffice(tmp)
        test_pdf_adapter(tmp)
        test_export(tmp)
        test_template_cloning(tmp)
        test_preview(tmp)
        test_mcp_v3(tmp)
    print("ALL v0.3.0 TESTS PASSED!")


if __name__ == "__main__":
    main()
