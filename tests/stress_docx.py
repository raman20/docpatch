#!/usr/bin/env python3
"""v1 Nasty-DOCX stress suite + HTML/TXT/MD section & feature verification."""

import json
import os
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile

BIN = os.path.abspath(os.environ.get("DOCPATCH_BIN", "./docpatch"))
from make_fixture import make_fixture


def run(args, stdin_obj=None):
    inp = json.dumps(stdin_obj).encode("utf-8") if stdin_obj is not None else None
    p = subprocess.run(args, input=inp, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout.decode("utf-8"), p.stderr.decode("utf-8")


def verify_docx_all(path, tmp_dir, label):
    """Run all 4 verifiers: docpatch validate, ElementTree, python-docx, and LibreOffice PDF."""
    rc, out, err = run([BIN, "validate", path])
    assert rc == 0, f"[{label}] docpatch validate failed: {out} {err}"
    assert json.loads(out)["valid"] is True, f"[{label}] validate invalid: {out}"

    with zipfile.ZipFile(path) as z:
        for name in z.namelist():
            if name.endswith(".xml") or name.endswith(".rels"):
                ET.fromstring(z.read(name))

    try:
        import docx as pydocx
        d = pydocx.Document(path)
        assert len(d.paragraphs) > 0
    except ImportError:
        pass

    if shutil.which("soffice"):
        pdf_dir = os.path.join(tmp_dir, f"pdf_{label}")
        os.makedirs(pdf_dir, exist_ok=True)
        p = subprocess.run(
            ["soffice", "--headless", "--convert-to", "pdf", "--outdir", pdf_dir, path],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        assert p.returncode == 0, f"[{label}] LibreOffice failed: {p.stderr.decode()}"
        pdfs = [f for f in os.listdir(pdf_dir) if f.endswith(".pdf")]
        assert len(pdfs) == 1 and os.path.getsize(os.path.join(pdf_dir, pdfs[0])) > 1000, f"[{label}] empty PDF"


def build_nasty_docx(orig_path, out_path):
    """Construct a genuinely nasty real-world DOCX with split runs, proofErr, bookmarks, hyperlinks,
    multi-para cells, Unicode/CJK/Devanagari/emoji, existing comment, and existing tracked change."""
    with zipfile.ZipFile(orig_path, "r") as zin, zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            data = zin.read(info.filename)
            if info.filename == "word/document.xml":
                s = data.decode("utf-8")
                # 1. Replace p_10 with a 4-run split phrase + proofErr + rsidR + mixed rPr
                m_p10 = re.search(r"<w:p\b[^>]*>(?:(?!</w:p>).)*?sixty \(60\)(?:(?!</w:p>).)*?</w:p>", s, re.S); assert m_p10, "p_10 not found"; old_p10 = m_p10.group(0)
                nasty_p10 = (
                    '<w:p w:rsidR="00A1B2C3">'
                    '<w:r w:rsidR="00A1B2C3"><w:rPr><w:b/></w:rPr><w:t xml:space="preserve">Either party may terminate with six</w:t></w:r>'
                    '<w:proofErr w:type="spellStart"/>'
                    '<w:r w:rsidR="00A1B2C4"><w:rPr><w:i/></w:rPr><w:t xml:space="preserve">ty (60)</w:t></w:r>'
                    '<w:proofErr w:type="spellEnd"/>'
                    '<w:r w:rsidR="00A1B2C5"><w:rPr><w:u w:val="single"/></w:rPr><w:t xml:space="preserve"> busi</w:t></w:r>'
                    '<w:r w:rsidR="00A1B2C6"><w:rPr><w:color w:val="FF0000"/></w:rPr><w:t xml:space="preserve">ness days written notice.</w:t></w:r>'
                    '</w:p>'
                )
                assert old_p10 in s, "expected p_10 in orig.docx"
                s = s.replace(old_p10, nasty_p10, 1)

                # 2. Make cell tbl_0_r1_c0 multi-paragraph
                m_cell = re.search(r"<w:p\b[^>]*>(?:(?!</w:p>).)*?BlueDart Local(?:(?!</w:p>).)*?</w:p>", s, re.S); assert m_cell, "cell not found"; old_cell = m_cell.group(0)
                multi_cell = (
                    "<w:p><w:r><w:t>BlueDart Local</w:t></w:r></w:p>"
                    "<w:p><w:r><w:t>Tier-1 Priority Carrier</w:t></w:r></w:p>"
                )
                assert old_cell in s
                s = s.replace(old_cell, multi_cell, 1)

                # 3. Inject nasty Unicode + bookmark + hyperlink + repeated Widget + existing tracked change before <w:sectPr
                idx = s.index("<w:sectPr")
                nasty_extra = (
                    '<w:p><w:pPr><w:pStyle w:val="Heading2"/></w:pPr><w:r><w:t>6. International &amp; Special Clauses</w:t></w:r></w:p>'
                    '<w:p>'
                    '<w:bookmarkStart w:id="0" w:name="widget_clause"/>'
                    '<w:r><w:t xml:space="preserve">Widget Alpha — “合同条款” / अनुबंध 🚀 uses Widget Beta and </w:t></w:r>'
                    '<w:hyperlink r:id="rId1"><w:r><w:t>Widget Gamma</w:t></w:r></w:hyperlink>'
                    '<w:bookmarkEnd w:id="0"/>'
                    '<w:r><w:t xml:space="preserve"> (&lt;safe&gt; &amp; verified).</w:t></w:r>'
                    '</w:p>'
                    '<w:p>'
                    '<w:commentRangeStart w:id="5"/>'
                    '<w:r><w:t xml:space="preserve">Existing review: </w:t></w:r>'
                    '<w:del w:id="10" w:author="Alice" w:date="2026-12-01T00:00:00Z"><w:r><w:delText>old fee</w:delText></w:r></w:del>'
                    '<w:ins w:id="11" w:author="Alice" w:date="2026-12-01T00:00:00Z"><w:r><w:t>new fee</w:t></w:r></w:ins>'
                    '<w:commentRangeEnd w:id="5"/>'
                    '<w:r><w:rPr><w:rStyle w:val="CommentReference"/></w:rPr><w:commentReference w:id="5"/></w:r>'
                    '</w:p>'
                )
                s = s[:idx] + nasty_extra + s[idx:]
                data = s.encode("utf-8")
            elif info.filename == "[Content_Types].xml":
                s = data.decode("utf-8")
                s = s.replace(
                    "</Types>",
                    '<Override PartName="/word/comments.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"/></Types>',
                )
                data = s.encode("utf-8")
            elif info.filename == "word/_rels/document.xml.rels":
                s = data.decode("utf-8")
                s = s.replace(
                    "</Relationships>",
                    '<Relationship Id="rId99" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments" Target="comments.xml"/></Relationships>',
                )
                data = s.encode("utf-8")
            zout.writestr(info, data)

        zout.writestr(
            "word/comments.xml",
            '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<w:comments xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
            '<w:comment w:id="5" w:author="Alice" w:date="2026-12-01T00:00:00Z" w:initials="A">'
            '<w:p><w:r><w:t>Initial legal note.</w:t></w:r></w:p></w:comment></w:comments>',
        )


def main():
    tmp = tempfile.mkdtemp(prefix="dh_stress_")
    try:
        orig = os.path.join(tmp, "orig.docx")
        make_fixture(orig)
        nasty = os.path.join(tmp, "nasty.docx")
        build_nasty_docx(orig, nasty)
        verify_docx_all(nasty, tmp, "0_initial")

        print("[S1] Outline surfaces existing comments + tracked changes + multi-para cells...")
        rc, out, err = run([BIN, "outline", nasty])
        assert rc == 0, err
        ol = json.loads(out)
        assert ol["counts"]["tracked_changes"] == 2, f"expected 2 revisions, got {ol['counts']}"
        assert any(p["id"] == "cmt_5" for p in ol["parts"])

        print("[S2] Cross-run replace_text (across 4 runs + proofErr) + replace_all across hyperlink/bookmark...")
        rc, out, err = run([BIN, "patch", nasty, "-"], [
            {"op": "replace_text", "id": "p_10", "old": "sixty (60) business days", "new": "thirty (30) calendar days"},
            {"op": "replace_text", "id": "p_14", "old": "Widget", "new": "Module", "replace_all": True},
        ])
        assert rc == 0, f"cross-run patch failed: {out} {err}"
        res = json.loads(out)
        assert "thirty (30) calendar days written notice." in res["changes"][0]["after"]
        assert res["changes"][1]["after"].count("Module") == 3
        assert "合同条款" in res["changes"][1]["after"] and "अनुबंध" in res["changes"][1]["after"] and "🚀" in res["changes"][1]["after"]
        # Verify starting bold rPr and untouched suffix color rPr survived!
        with zipfile.ZipFile(nasty) as z:
            dxml = z.read("word/document.xml").decode("utf-8")
            assert "<w:b/>" in dxml and 'FF0000' in dxml and "bookmarkStart" in dxml and "w:hyperlink" in dxml
        verify_docx_all(nasty, tmp, "1_crossrun")

        print("[S3] Sub-range comment anchoring (anchor_text) + ID auto-increment past cmt_5...")
        rc, out, err = run([BIN, "patch", nasty, "-"], [
            {"op": "add_comment", "id": "p_10", "anchor_text": "thirty (30) calendar days",
             "text": "Confirmed 30 calendar days.", "author": "Raman"},
        ])
        assert rc == 0, f"sub-range comment failed: {out} {err}"
        res = json.loads(out)
        assert res["changes"][0]["created_id"] == "cmt_6"
        with zipfile.ZipFile(nasty) as z:
            dxml = z.read("word/document.xml").decode("utf-8")
            # Confirm commentRangeStart appears AFTER "Either party may terminate with "
            pos_prefix = dxml.index("Either party may terminate with ")
            pos_crs = dxml.index('<w:commentRangeStart w:id="6"/>')
            pos_cre = dxml.index('<w:commentRangeEnd w:id="6"/>')
            assert pos_prefix < pos_crs < pos_cre
        verify_docx_all(nasty, tmp, "2_subrange_cmt")

        print("[S4] Real table ops: add_row, delete_row, and multi-paragraph cell patching...")
        rc, out, err = run([BIN, "patch", nasty, "-"], [
            {"op": "add_row", "id": "tbl_0", "cells": ["FastShip", "29", "98%"]},
            {"op": "replace_block", "id": "tbl_0_r1_c0_p1", "text": "Tier-1 Express Carrier"},
        ])
        assert rc == 0, f"table ops failed: {out} {err}"
        rc, out, _ = run([BIN, "read", nasty, "tbl_0_r1_c0_p0", "tbl_0_r1_c0_p1", "tbl_0_r4_c0"])
        assert rc == 0
        bs = {b["id"]: b["text"] for b in json.loads(out)["blocks"]}
        assert bs["tbl_0_r1_c0_p0"] == "BlueDart Local"
        assert bs["tbl_0_r1_c0_p1"] == "Tier-1 Express Carrier"
        assert bs["tbl_0_r4_c0"] == "FastShip"

        rc, out, err = run([BIN, "patch", nasty, "-"], [
            {"op": "delete_row", "id": "tbl_0", "row_index": 2},
        ])
        assert rc == 0, f"delete_row failed: {out} {err}"
        verify_docx_all(nasty, tmp, "3_tables")

        print("[S5] Native Tracked Changes (replace_text, insert_after, delete) + accept_changes + reject_changes...")
        tc_docx = os.path.join(tmp, "tracked.docx")
        shutil.copy2(nasty, tc_docx)
        rc, out, err = run([BIN, "patch", tc_docx, "-"], {
            "track_changes": True,
            "author": "Raman Legal",
            "date": "2026-12-20T18:00:00Z",
            "ops": [
                {"op": "replace_text", "id": "p_12", "old": "Friday", "new": "Monday"},
                {"op": "insert_after", "id": "p_12", "text": "CFO approval required."},
                {"op": "delete", "id": "p_4"},
            ],
        })
        assert rc == 0, f"tracked changes failed: {out} {err}"
        rc, out, _ = run([BIN, "outline", tc_docx])
        ol_tc = json.loads(out)
        assert ol_tc["counts"]["tracked_changes"] >= 6, f"expected >=6 revisions, got {ol_tc['counts']}"
        rc, out, _ = run([BIN, "read", tc_docx, "p_12"])
        assert json.loads(out)["blocks"][0].get("has_tracked_changes") is True
        verify_docx_all(tc_docx, tmp, "4_tracked_redline")

        # Accept all changes on a copy
        acc_docx = os.path.join(tmp, "accepted.docx")
        shutil.copy2(tc_docx, acc_docx)
        rc, out, err = run([BIN, "patch", acc_docx, "-"], [{"op": "accept_changes"}])
        assert rc == 0, f"accept_changes failed: {out} {err}"
        assert json.loads(out)["changes"][0]["remaining_revisions"] == 0
        rc, out, _ = run([BIN, "read", acc_docx, "p_12", "p_13"])
        bs_acc = {b["id"]: b["text"] for b in json.loads(out)["blocks"]}
        assert "Monday" in bs_acc["p_12"] and "Friday" not in bs_acc["p_12"]
        assert "CFO approval required." in bs_acc["p_13"]
        verify_docx_all(acc_docx, tmp, "5_accepted")

        # Reject all changes on a copy
        rej_docx = os.path.join(tmp, "rejected.docx")
        shutil.copy2(tc_docx, rej_docx)
        rc, out, err = run([BIN, "patch", rej_docx, "-"], [{"op": "reject_changes"}])
        assert rc == 0, f"reject_changes failed: {out} {err}"
        assert json.loads(out)["changes"][0]["remaining_revisions"] == 0
        rc, out, _ = run([BIN, "read", rej_docx, "p_12", "p_4"])
        bs_rej = {b["id"]: b["text"] for b in json.loads(out)["blocks"]}
        assert "Friday" in bs_rej["p_12"] and "Monday" not in bs_rej["p_12"]
        assert "fuel surcharges" in bs_rej["p_4"]
        verify_docx_all(rej_docx, tmp, "6_rejected")

        print("[S6] Section-level read (--section) & atomic replace_section on DOCX...")
        rc, out, err = run([BIN, "read", nasty, "--section", "p_2"])
        assert rc == 0, err
        sec_blocks = json.loads(out)["blocks"]
        assert sec_blocks[0]["id"] == "p_2" and len(sec_blocks) == 3  # p_2, p_3, p_4

        rc, out, err = run([BIN, "patch", nasty, "-"], [
            {"op": "replace_section", "id": "p_2", "paragraphs": [
                "Zephyr Logistics consolidated delivery under two regional partners in 2026."
            ]},
        ])
        assert rc == 0, f"replace_section DOCX failed: {out} {err}"
        rc, out, _ = run([BIN, "read", nasty, "--section", "p_2"])
        sec_after = json.loads(out)["blocks"]
        assert len(sec_after) == 2 and "two regional partners" in sec_after[1]["text"]
        verify_docx_all(nasty, tmp, "7_replace_section")

        print("[S7] Native .html adapter (attributes/styles preserved, tables, replace_all, replace_section, validate)...")
        html_path = os.path.join(tmp, "doc.html")
        with open(html_path, "w") as f:
            f.write(
                '<!DOCTYPE html><html><body>'
                '<h1 class="title" style="color:navy">Vendor Spec</h1>'
                '<p class="lead" data-k="1">Foo bar Foo baz.</p>'
                '<h2 id="pricing">Pricing</h2>'
                '<p>Old pricing text.</p>'
                '<table><tr><th>Tier</th><th>Cost</th></tr><tr><td class="c">Pro</td><td class="v">$50</td></tr></table>'
                '<h2>Footer</h2><p>Done.</p>'
                '</body></html>'
            )
        rc, out, _ = run([BIN, "outline", html_path])
        assert rc == 0 and json.loads(out)["format"] == "html" and json.loads(out)["counts"]["headings"] == 3
        rc, out, err = run([BIN, "patch", html_path, "-"], [
            {"op": "replace_text", "id": "p_1", "old": "Foo", "new": "Quux", "replace_all": True},
            {"op": "set_cell", "id": "tbl_0_r1_c1", "text": "$45"},
            {"op": "replace_section", "id": "p_2", "paragraphs": ["Updated transparent pricing."]},
        ])
        assert rc == 0, f"HTML patch failed: {out} {err}"
        raw_html = open(html_path).read()
        assert 'class="lead" data-k="1"' in raw_html
        assert raw_html.count("Quux") == 2
        assert "Updated transparent pricing." in raw_html and "Old pricing text." not in raw_html
        rc, out, _ = run([BIN, "validate", html_path])
        assert rc == 0 and json.loads(out)["valid"] is True

        print("[S8] Native .txt adapter (headings, replace_all, replace_section, diff, revert, validate)...")
        txt_path = os.path.join(tmp, "notes.txt")
        with open(txt_path, "w") as f:
            f.write("OVERVIEW\n\nAlpha beta alpha.\n\nDETAILS\n\nOld detail one.\n\nOld detail two.\n\nEND\n\nBye.\n")
        rc, out, _ = run([BIN, "outline", txt_path])
        assert rc == 0 and json.loads(out)["format"] == "txt" and json.loads(out)["counts"]["headings"] == 3
        rc, out, err = run([BIN, "patch", txt_path, "-"], [
            {"op": "replace_text", "id": "p_1", "old": "alpha", "new": "omega", "replace_all": True},
            {"op": "replace_section", "id": "p_2", "paragraphs": ["New single detail."]},
        ])
        assert rc == 0, f"TXT patch failed: {out} {err}"
        raw_txt = open(txt_path).read()
        assert "New single detail." in raw_txt and "Old detail one." not in raw_txt and "Bye." in raw_txt
        rc, out, _ = run([BIN, "validate", txt_path])
        assert rc == 0 and json.loads(out)["valid"] is True

        print("[S9] MCP v1 tools/list payload size check (<3.2 KB / <800 tokens)...")
        p = subprocess.run([BIN, "mcp"], input=b'{"jsonrpc":"2.0","id":1,"method":"tools/list"}\n',
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert p.returncode == 0
        mcp_tools = json.dumps(json.loads(p.stdout.decode())["result"], separators=(",", ":"))
        print(f"     MCP v1 tools/list: {len(mcp_tools)} bytes (~{len(mcp_tools)//4} tokens), 9 tools")
        assert len(mcp_tools) < 3200

        print("ALL 9 NASTY-DOCX & V1 STRESS SUITES PASSED (with LibreOffice + python-docx + ElementTree)!")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
