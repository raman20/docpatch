#!/usr/bin/env bash
set -euo pipefail

BIN="${DOCPATCH_BIN:-./docpatch}"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

ORIG_DOCX="$TMP/orig.docx"
python3 tests/make_fixture.py "$ORIG_DOCX"
DOCX="$TMP/test.docx"
MD="$TMP/test.md"
cp "$ORIG_DOCX" "$DOCX"

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

pass=0
check_json() {
    local payload="$1"
    local expr="$2"
    printf '%s' "$payload" | python3 -c "import sys, json; d = json.load(sys.stdin); $expr"
    pass=$((pass + 1))
}

echo "[1/9] DOCX outline, read, search (literal & regex)..."
check_json "$($BIN outline "$DOCX")" \
    "assert d['format']=='docx' and d['counts']['headings']==6 and d['counts']['parts']==3 and d['headings'][0]['id']=='p_0'"

check_json "$($BIN read "$DOCX" --xml p_4 fn_2 tbl_0_r1_c1)" \
    "bs={b['id']:b for b in d['blocks']}; assert bs['p_4']['style']=='CalloutNote' and '<w:pStyle' in bs['p_4']['xml'] and 'scorecard' in bs['fn_2']['text'] and bs['tbl_0_r1_c1']['text']=='42'"

check_json "$($BIN search "$DOCX" 'sixty')" \
    "assert d['count']==1 and d['matches'][0]['id']=='p_10'"

check_json "$($BIN search "$DOCX" --regex '9[0-9]%')" \
    "assert d['count']>=3"

echo "[2/9] DOCX hash-conflict atomicity (must abort and leave file untouched)..."
SHA_BEFORE="$(sha256_file "$DOCX")"
set +e
CONFLICT_OUT="$($BIN patch "$DOCX" - <<'EOF'
[
  {"op":"replace_text","id":"p_10","old":"sixty (60)","new":"thirty (30)"},
  {"op":"set_cell","id":"tbl_0_r1_c1","text":"99","expected_hash":"deadbeef0000"}
]
EOF
)"
CONFLICT_RC=$?
set -e
SHA_AFTER="$(sha256_file "$DOCX")"
check_json "$CONFLICT_OUT" \
    "assert $CONFLICT_RC == 2 and d['ok']==False and d['aborted']==True and d['failed_op_index']==1 and '$SHA_BEFORE'=='$SHA_AFTER'"

echo "[3/9] DOCX atomic multi-op patch (replace_text, replace_block, set_cell, edit_part, insert_after, add_comment)..."
H_P10="$($BIN read "$DOCX" p_10 | python3 -c "import sys,json; print(json.load(sys.stdin)['blocks'][0]['hash'])")"
PATCH_OUT="$($BIN patch "$DOCX" - <<EOF
[
  {"op":"replace_text","id":"p_10","old":"sixty (60)","new":"thirty (30) & <verified>","expected_hash":"$H_P10"},
  {"op":"replace_block","id":"p_4","text":"Updated callout note with XML <tags> & \"quotes\"."},
  {"op":"set_cell","id":"tbl_0_r2_c1","text":"35"},
  {"op":"edit_part","id":"fn_2","old":"August 2026","new":"September 2026"},
  {"op":"edit_part","id":"hdr_1_p0","old":"CONFIDENTIAL","new":"INTERNAL DRAFT"},
  {"op":"insert_after","id":"p_12","text":"Board sign-off scheduled for Monday."},
  {"op":"add_comment","id":"p_10","text":"Confirmed 30-day notice with Legal.","author":"Raman","date":"2026-12-20T12:00:00Z"}
]
EOF
)"
check_json "$PATCH_OUT" \
    "assert d['ok']==True and d['applied']==7 and d['snapshot_version']==1"

echo "[4/9] DOCX verify XML escaping, preserved styles, comments.xml, rels, and validate..."
check_json "$($BIN validate "$DOCX")" \
    "assert d['valid']==True and d['errors']==[]"

python3 - "$DOCX" <<'PY'
import sys, zipfile, xml.etree.ElementTree as ET
with zipfile.ZipFile(sys.argv[1]) as z:
    doc = z.read('word/document.xml').decode()
    assert 'thirty (30) &amp; &lt;verified&gt;' in doc
    assert 'CalloutNote' in doc
    assert 'commentRangeStart' in doc and 'commentRangeEnd' in doc and 'commentReference' in doc
    cmts = z.read('word/comments.xml').decode()
    assert 'Confirmed 30-day notice with Legal.' in cmts and 'w:author="Raman"' in cmts
    ct = z.read('[Content_Types].xml').decode()
    assert '/word/comments.xml' in ct
    rels = z.read('word/_rels/document.xml.rels').decode()
    assert 'relationships/comments' in rels
    for name in z.namelist():
        if name.endswith('.xml') or name.endswith('.rels'):
            ET.fromstring(z.read(name))
PY
pass=$((pass + 1))

echo "[5/9] DOCX delete op + diff + revert..."
$BIN patch "$DOCX" - >/dev/null <<'EOF'
[{"op":"delete","id":"p_13"}]
EOF
check_json "$($BIN diff "$DOCX" 1)" \
    "assert len(d['modified'])>=5 and any(a['id']=='cmt_0' for a in d['added'])"

REV_OUT="$($BIN revert "$DOCX" 1)"
SHA_REVERTED="$(sha256_file "$DOCX")"
check_json "$REV_OUT" \
    "assert d['reverted']==True and '$SHA_REVERTED'=='$SHA_BEFORE'"

echo "[6/9] DOCX untouched ZIP entries byte-identical check..."
$BIN patch "$DOCX" - >/dev/null <<'EOF'
[{"op":"replace_text","id":"p_10","old":"sixty (60)","new":"forty-five (45)"}]
EOF
python3 - "$ORIG_DOCX" "$DOCX" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z0, zipfile.ZipFile(sys.argv[2]) as z1:
    for name in z0.namelist():
        if name != 'word/document.xml':
            assert z0.read(name) == z1.read(name), f'untouched entry changed: {name}'
PY
pass=$((pass + 1))

echo "[7/9] Markdown full workflow (outline, read, search, patch, conflict, diff, revert, validate)..."
cat > "$MD" <<'EOF'
# Project Spec

Intro paragraph about latency.

## Pricing

| Plan | Price |
| --- | --- |
| Starter | $10 |
| Pro | $50 |

Footer note.
EOF
MD_SHA0="$(sha256_file "$MD")"
check_json "$($BIN outline "$MD")" \
    "assert d['format']=='md' and d['counts']['headings']==2 and d['counts']['cells']==6"

$BIN patch "$MD" - >/dev/null <<'EOF'
[
  {"op":"replace_text","id":"p_1","old":"latency","new":"sub-millisecond latency"},
  {"op":"set_cell","id":"tbl_0_r2_c1","text":"$45"},
  {"op":"insert_after","id":"p_3","text":"Appended section.","style":"Heading2"}
]
EOF
check_json "$($BIN validate "$MD")" "assert d['valid']==True"
check_json "$($BIN diff "$MD")" "assert len(d['modified'])>=2"
$BIN revert "$MD" 1 >/dev/null
MD_SHA1="$(sha256_file "$MD")"
python3 -c "assert '$MD_SHA0'=='$MD_SHA1'"
pass=$((pass + 1))

echo "[8/9] Validate rejects corrupted XML inside DOCX..."
BAD_DOCX="$TMP/bad.docx"
python3 - "$ORIG_DOCX" "$BAD_DOCX" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z0, zipfile.ZipFile(sys.argv[2], 'w') as z1:
    for info in z0.infolist():
        data = z0.read(info.filename)
        if info.filename == 'word/document.xml':
            data = data.replace(b'</w:body>', b'<w:broken></w:body>')
        z1.writestr(info, data)
PY
set +e
BAD_VAL="$($BIN validate "$BAD_DOCX")"
BAD_RC=$?
set -e
check_json "$BAD_VAL" "assert $BAD_RC == 2 and d['valid']==False and len(d['errors'])>=1"

echo "[9/9] MCP stdio JSON-RPC 2.0 end-to-end (initialize, tools/list, all 6 tools)..."
MCP_DOCX="$TMP/mcp.docx"
cp "$ORIG_DOCX" "$MCP_DOCX"
MCP_OUT="$($BIN mcp <<EOF
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"doc_outline","arguments":{"path":"$MCP_DOCX"}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"doc_read","arguments":{"path":"$MCP_DOCX","ids":["p_10"]}}}
{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"doc_search","arguments":{"path":"$MCP_DOCX","query":"sixty"}}}
{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"doc_patch","arguments":{"path":"$MCP_DOCX","ops":[{"op":"replace_text","id":"p_10","old":"sixty (60)","new":"ninety (90)"}]}}}
{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"doc_history","arguments":{"path":"$MCP_DOCX","action":"diff"}}}
{"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"doc_validate","arguments":{"path":"$MCP_DOCX"}}}
EOF
)"
python3 - "$MCP_OUT" <<'PY'
import sys, json
lines = [l for l in sys.argv[1].splitlines() if l.strip()]
assert len(lines) == 8, f"expected 8 JSON-RPC responses (notification has none), got {len(lines)}"
resps = [json.loads(l) for l in lines]
assert resps[0]["id"] == 1 and resps[0]["result"]["serverInfo"]["name"] == "docpatch"
tools = resps[1]["result"]["tools"]
assert len(tools) == 9
tools_bytes = len(json.dumps(resps[1]["result"]))
print(f"  MCP tools/list payload: {tools_bytes} bytes (~{tools_bytes//4} tokens), 9 tools")
assert tools_bytes < 3200
for r in resps[2:]:
    assert r["result"]["isError"] is False, f"tool error: {r}"
patch_res = json.loads(resps[5]["result"]["content"][0]["text"])
assert patch_res["ok"] is True and "ninety (90)" in patch_res["changes"][0]["after"]
PY
pass=$((pass + 1))


echo "[10/10] CLI --version, --help, and deterministic exit codes (0, 1, 2)..."
VER_OUT="$($BIN --version)"
python3 - "$VER_OUT" <<'PY'
import sys
assert sys.argv[1].startswith("docpatch 0.3."), f"unexpected version: {sys.argv[1]}"
PY
HELP_OUT="$($BIN --help)"
python3 - "$HELP_OUT" <<'PY'
import sys
h = sys.argv[1]
for tok in ("outline", "patch", "validate", "create", "export", "preview", "mcp", "Exit codes", "replace_text", "track_changes"):
    assert tok in h, f"missing {tok} in --help"
PY
set +e
$BIN >/dev/null 2>&1
USAGE_RC=$?
$BIN outline "$TMP/does_not_exist.docx" >/dev/null 2>&1
MISSING_RC=$?
$BIN validate "$TMP/does_not_exist.docx" >/dev/null 2>&1
MISSING_VAL_RC=$?
set -e
python3 -c "assert $USAGE_RC == 1 and $MISSING_RC == 1 and $MISSING_VAL_RC == 1, ($USAGE_RC, $MISSING_RC, $MISSING_VAL_RC)"
pass=$((pass + 1))

echo "ALL $pass ASSERTION GROUPS PASSED!"
