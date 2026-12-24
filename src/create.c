#define _POSIX_C_SOURCE 200809L
#include "dh.h"
#include "../vendor/miniz.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- Static OOXML boilerplate parts ---- */

static const char *CT_XML =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
    "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
    "<Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>"
    "</Types>";

static const char *ROOT_RELS_XML =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
    "</Relationships>";

static const char *DOC_RELS_XML =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
    "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" Target=\"numbering.xml\"/>"
    "</Relationships>";

static const char *STYLES_XML =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
    "<w:docDefaults><w:rPrDefault><w:rPr>"
    "<w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:cs=\"Calibri\"/>"
    "<w:sz w:val=\"22\"/><w:szCs w:val=\"22\"/>"
    "</w:rPr></w:rPrDefault>"
    "<w:pPrDefault><w:pPr><w:spacing w:after=\"120\" w:line=\"276\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault>"
    "</w:docDefaults>"
    "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\">"
    "<w:name w:val=\"Normal\"/></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\">"
    "<w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:pPr><w:keepNext/><w:spacing w:before=\"280\" w:after=\"120\"/><w:outlineLvl w:val=\"0\"/></w:pPr>"
    "<w:rPr><w:b/><w:color w:val=\"1F3864\"/><w:sz w:val=\"36\"/><w:szCs w:val=\"36\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\">"
    "<w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:pPr><w:keepNext/><w:spacing w:before=\"220\" w:after=\"80\"/><w:outlineLvl w:val=\"1\"/></w:pPr>"
    "<w:rPr><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"28\"/><w:szCs w:val=\"28\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\">"
    "<w:name w:val=\"heading 3\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:pPr><w:keepNext/><w:spacing w:before=\"160\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>"
    "<w:rPr><w:b/><w:color w:val=\"1F4D78\"/><w:sz w:val=\"24\"/><w:szCs w:val=\"24\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"ListParagraph\">"
    "<w:name w:val=\"List Paragraph\"/><w:basedOn w:val=\"Normal\"/>"
    "<w:pPr><w:contextualSpacing/></w:pPr></w:style>"
    "</w:styles>";

static const char *NUMBERING_XML =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
    "<w:abstractNum w:abstractNumId=\"0\">"
    "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/>"
    "<w:lvlText w:val=\"&#x2022;\"/><w:lvlJc w:val=\"left\"/>"
    "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
    "</w:abstractNum>"
    "<w:abstractNum w:abstractNumId=\"1\">"
    "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
    "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/>"
    "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
    "</w:abstractNum>"
    "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"
    "<w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num>"
    "</w:numbering>";

/* ---- Inline Markdown -> <w:r> runs (**bold**, *italic*, code) ---- */

static void emit_run(Buf *out, const char *s, size_t len, bool bold, bool italic, bool code) {
    if (len == 0) return;
    buf_puts(out, "<w:r>");
    if (bold || italic || code) {
        buf_puts(out, "<w:rPr>");
        if (bold) buf_puts(out, "<w:b/>");
        if (italic) buf_puts(out, "<w:i/>");
        if (code) {
            buf_puts(out, "<w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\" w:cs=\"Courier New\"/>"
                          "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"F0F0F0\"/>");
        }
        buf_puts(out, "</w:rPr>");
    }
    buf_puts(out, "<w:t xml:space=\"preserve\">");
    buf_xml_escape(out, s, len);
    buf_puts(out, "</w:t></w:r>");
}

static void emit_inline_md(Buf *out, const char *s, size_t len, bool force_bold) {
    size_t i = 0, plain_s = 0;
    while (i < len) {
        /* Inline code: backtick ... backtick */
        if (s[i] == 96) {
            const char *end = memchr(s + i + 1, 96, len - (i + 1));
            if (end && end > s + i + 1) {
                emit_run(out, s + plain_s, i - plain_s, force_bold, false, false);
                emit_run(out, s + i + 1, (size_t)(end - (s + i + 1)), force_bold, false, true);
                i = (size_t)(end - s) + 1;
                plain_s = i;
                continue;
            }
        }
        /* Bold: **...** */
        if (i + 1 < len && s[i] == '*' && s[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < len && !(s[j] == '*' && s[j + 1] == '*')) j++;
            if (j + 1 < len && j > i + 2) {
                emit_run(out, s + plain_s, i - plain_s, force_bold, false, false);
                emit_run(out, s + i + 2, j - (i + 2), true, false, false);
                i = j + 2;
                plain_s = i;
                continue;
            }
        }
        /* Italic: *...* */
        if (s[i] == '*' && !(i + 1 < len && s[i + 1] == '*')) {
            size_t j = i + 1;
            while (j < len && s[j] != '*') j++;
            if (j < len && j > i + 1) {
                emit_run(out, s + plain_s, i - plain_s, force_bold, false, false);
                emit_run(out, s + i + 1, j - (i + 1), force_bold, true, false);
                i = j + 1;
                plain_s = i;
                continue;
            }
        }
        i++;
    }
    emit_run(out, s + plain_s, len - plain_s, force_bold, false, false);
}

/* ---- Markdown Line Helpers ---- */

typedef struct {
    const char *s;
    size_t len;
} Line;

static bool is_blank(const Line *l) {
    for (size_t i = 0; i < l->len; i++) {
        if (!isspace((unsigned char)l->s[i])) return false;
    }
    return true;
}

static int parse_heading(const Line *l, const char **out_txt, size_t *out_len) {
    size_t i = 0;
    while (i < l->len && i < 6 && l->s[i] == '#') i++;
    if (i == 0 || i > 3 || i >= l->len || l->s[i] != ' ') return 0;
    size_t ts = i + 1;
    while (ts < l->len && l->s[ts] == ' ') ts++;
    size_t te = l->len;
    while (te > ts && (l->s[te - 1] == ' ' || l->s[te - 1] == '#')) te--;
    *out_txt = l->s + ts;
    *out_len = te - ts;
    return (int)i;
}

static bool is_bullet_line(const Line *l, const char **out_txt, size_t *out_len) {
    size_t i = 0;
    while (i < l->len && l->s[i] == ' ') i++;
    if (i + 1 < l->len && (l->s[i] == '-' || l->s[i] == '*') && l->s[i + 1] == ' ') {
        *out_txt = l->s + i + 2;
        *out_len = l->len - (i + 2);
        return true;
    }
    return false;
}

static bool is_numbered_line(const Line *l, const char **out_txt, size_t *out_len) {
    size_t i = 0;
    while (i < l->len && l->s[i] == ' ') i++;
    size_t ds = i;
    while (i < l->len && isdigit((unsigned char)l->s[i])) i++;
    if (i > ds && i + 1 < l->len && l->s[i] == '.' && l->s[i + 1] == ' ') {
        *out_txt = l->s + i + 2;
        *out_len = l->len - (i + 2);
        return true;
    }
    return false;
}

static bool is_table_line(const Line *l) {
    size_t i = 0;
    while (i < l->len && isspace((unsigned char)l->s[i])) i++;
    return (i < l->len && l->s[i] == '|');
}

static bool is_table_sep(const Line *l) {
    if (!is_table_line(l)) return false;
    bool has_dash = false;
    for (size_t i = 0; i < l->len; i++) {
        char c = l->s[i];
        if (c == '-') has_dash = true;
        else if (c != '|' && c != ':' && !isspace((unsigned char)c)) return false;
    }
    return has_dash;
}

static int split_pipe_row(const Line *l, Line cells[32]) {
    size_t s = 0, e = l->len;
    while (s < e && isspace((unsigned char)l->s[s])) s++;
    while (e > s && isspace((unsigned char)l->s[e - 1])) e--;
    if (s < e && l->s[s] == '|') s++;
    if (e > s && l->s[e - 1] == '|') e--;
    int n = 0;
    size_t cur = s;
    while (cur <= e && n < 32) {
        size_t next = cur;
        while (next < e && l->s[next] != '|') next++;
        size_t cs = cur, ce = next;
        while (cs < ce && isspace((unsigned char)l->s[cs])) cs++;
        while (ce > cs && isspace((unsigned char)l->s[ce - 1])) ce--;
        cells[n].s = l->s + cs;
        cells[n].len = ce - cs;
        n++;
        cur = next + 1;
    }
    return n;
}

static void emit_table(Buf *body, const Line *lines, size_t start, size_t end) {
    Line hdr_cells[32];
    int ncols = split_pipe_row(&lines[start], hdr_cells);
    if (ncols <= 0) return;

    int col_w = 9000 / ncols;
    buf_puts(body,
        "<w:tbl><w:tblPr>"
        "<w:tblW w:w=\"9000\" w:type=\"dxa\"/>"
        "<w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"D9D9D9\"/>"
        "<w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"D9D9D9\"/>"
        "</w:tblBorders>"
        "<w:tblCellMar>"
        "<w:top w:w=\"80\" w:type=\"dxa\"/><w:left w:w=\"120\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"80\" w:type=\"dxa\"/><w:right w:w=\"120\" w:type=\"dxa\"/>"
        "</w:tblCellMar></w:tblPr><w:tblGrid>");
    for (int c = 0; c < ncols; c++) buf_printf(body, "<w:gridCol w:w=\"%d\"/>", col_w);
    buf_puts(body, "</w:tblGrid>");

    for (size_t r = start; r < end; r++) {
        if (r == start + 1 && is_table_sep(&lines[r])) continue;
        bool is_hdr = (r == start);
        Line cells[32];
        int nc = split_pipe_row(&lines[r], cells);
        buf_puts(body, "<w:tr>");
        if (is_hdr) buf_puts(body, "<w:trPr><w:tblHeader/></w:trPr>");
        for (int c = 0; c < ncols; c++) {
            buf_puts(body, "<w:tc><w:tcPr>");
            buf_printf(body, "<w:tcW w:w=\"%d\" w:type=\"dxa\"/>", col_w);
            if (is_hdr) buf_puts(body, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"E8EEF5\"/>");
            buf_puts(body, "</w:tcPr><w:p><w:pPr><w:spacing w:after=\"40\"/></w:pPr>");
            if (c < nc && cells[c].len > 0) {
                emit_inline_md(body, cells[c].s, cells[c].len, is_hdr);
            }
            buf_puts(body, "</w:p></w:tc>");
        }
        buf_puts(body, "</w:tr>");
    }
    buf_puts(body, "</w:tbl>");
}

/* ---- Main Create Entrypoint ---- */

int cmd_create(const char *out_path, const char *md_text, size_t md_len, const char *title, Buf *out) {
    Line *lines = NULL;
    size_t n_lines = 0, cap_lines = 0;
    size_t pos = 0;
    while (pos < md_len) {
        size_t nl = pos;
        while (nl < md_len && md_text[nl] != '\n') nl++;
        size_t llen = nl - pos;
        if (llen > 0 && md_text[pos + llen - 1] == '\r') llen--;
        if (n_lines == cap_lines) {
            cap_lines = cap_lines ? cap_lines * 2 : 64;
            lines = realloc(lines, cap_lines * sizeof(Line));
        }
        lines[n_lines++] = (Line){ .s = md_text + pos, .len = llen };
        pos = (nl < md_len) ? nl + 1 : md_len;
    }

    Buf body; buf_init(&body);
    buf_puts(&body,
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:body>");

    int n_blocks = 0;
    if (title && title[0]) {
        buf_puts(&body, "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr>");
        emit_inline_md(&body, title, strlen(title), false);
        buf_puts(&body, "</w:p>");
        n_blocks++;
    }

    size_t i = 0;
    while (i < n_lines) {
        if (is_blank(&lines[i])) { i++; continue; }

        const char *txt = NULL;
        size_t tlen = 0;
        int hlv = parse_heading(&lines[i], &txt, &tlen);
        if (hlv > 0) {
            buf_printf(&body, "<w:p><w:pPr><w:pStyle w:val=\"Heading%d\"/></w:pPr>", hlv);
            emit_inline_md(&body, txt, tlen, false);
            buf_puts(&body, "</w:p>");
            n_blocks++;
            i++;
            continue;
        }

        if (is_table_line(&lines[i]) && i + 1 < n_lines && is_table_sep(&lines[i + 1])) {
            size_t ts = i;
            i += 2;
            while (i < n_lines && is_table_line(&lines[i])) i++;
            emit_table(&body, lines, ts, i);
            n_blocks++;
            continue;
        }

        if (is_bullet_line(&lines[i], &txt, &tlen)) {
            buf_puts(&body,
                "<w:p><w:pPr><w:pStyle w:val=\"ListParagraph\"/>"
                "<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr>");
            emit_inline_md(&body, txt, tlen, false);
            buf_puts(&body, "</w:p>");
            n_blocks++;
            i++;
            continue;
        }

        if (is_numbered_line(&lines[i], &txt, &tlen)) {
            buf_puts(&body,
                "<w:p><w:pPr><w:pStyle w:val=\"ListParagraph\"/>"
                "<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"2\"/></w:numPr></w:pPr>");
            emit_inline_md(&body, txt, tlen, false);
            buf_puts(&body, "</w:p>");
            n_blocks++;
            i++;
            continue;
        }

        Buf para; buf_init(&para);
        while (i < n_lines && !is_blank(&lines[i]) &&
               parse_heading(&lines[i], &txt, &tlen) == 0 &&
               !is_bullet_line(&lines[i], &txt, &tlen) &&
               !is_numbered_line(&lines[i], &txt, &tlen) &&
               !(is_table_line(&lines[i]) && i + 1 < n_lines && is_table_sep(&lines[i + 1]))) {
            if (para.len > 0) buf_putc(&para, ' ');
            buf_append(&para, lines[i].s, lines[i].len);
            i++;
        }
        buf_puts(&body, "<w:p>");
        emit_inline_md(&body, para.data ? para.data : "", para.len, false);
        buf_puts(&body, "</w:p>");
        buf_free(&para);
        n_blocks++;
    }

    if (n_blocks == 0) {
        buf_puts(&body, "<w:p><w:r><w:t></w:t></w:r></w:p>");
    }

    buf_puts(&body,
        "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/>"
        "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr>"
        "</w:body></w:document>");

    free(lines);

    size_t plen = strlen(out_path);
    char *tmp = malloc(plen + 32);
    snprintf(tmp, plen + 32, "%s.tmp.%ld", out_path, (long)getpid());

    mz_zip_archive writer;
    memset(&writer, 0, sizeof(writer));
    if (!mz_zip_writer_init_file(&writer, tmp, 0)) {
        free(tmp);
        buf_free(&body);
        buf_puts(out, "{\"ok\":false,\"error\":\"failed to create output docx zip\"}");
        return 1;
    }

    bool ok =
        mz_zip_writer_add_mem(&writer, "[Content_Types].xml", CT_XML, strlen(CT_XML), MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_add_mem(&writer, "_rels/.rels", ROOT_RELS_XML, strlen(ROOT_RELS_XML), MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_add_mem(&writer, "word/_rels/document.xml.rels", DOC_RELS_XML, strlen(DOC_RELS_XML), MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_add_mem(&writer, "word/styles.xml", STYLES_XML, strlen(STYLES_XML), MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_add_mem(&writer, "word/numbering.xml", NUMBERING_XML, strlen(NUMBERING_XML), MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_add_mem(&writer, "word/document.xml", body.data, body.len, MZ_DEFAULT_COMPRESSION) &&
        mz_zip_writer_finalize_archive(&writer);
    mz_zip_writer_end(&writer);
    buf_free(&body);

    if (!ok || rename(tmp, out_path) != 0) {
        unlink(tmp);
        free(tmp);
        buf_puts(out, "{\"ok\":false,\"error\":\"failed writing docx archive\"}");
        return 1;
    }
    free(tmp);

    buf_puts(out, "{\"ok\":true,\"path\":");
    buf_json_cstr(out, out_path);
    buf_printf(out, ",\"blocks\":%d}", n_blocks);
    return 0;
}


/* ---- Template Cloning & Structured {{placeholder}} Fill ---- */

static int count_substr(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return 0;
    int cnt = 0;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        cnt++;
        p += nlen;
    }
    return cnt;
}

static char *replace_all_cstr(const char *src, const char *needle, const char *repl) {
    size_t nlen = strlen(needle), rlen = strlen(repl);
    Buf b; buf_init(&b);
    const char *p = src;
    while (*p) {
        const char *hit = strstr(p, needle);
        if (!hit) { buf_puts(&b, p); break; }
        buf_append(&b, p, (size_t)(hit - p));
        buf_append(&b, repl, rlen);
        p = hit + nlen;
    }
    if (!b.data) buf_puts(&b, "");
    return b.data;
}

int cmd_create_from_template(const char *out_path, const char *tpl_path, const JVal *vars, Buf *out) {
    DocKind tk = detect_doc_kind(tpl_path);
    if (!is_ooxml_kind(tk)) {
        buf_puts(out, "{\"ok\":false,\"error\":\"template must be .docx, .pptx, or .xlsx\"}");
        return 1;
    }

    size_t tlen = 0;
    char *tbytes = read_entire_file(tpl_path, &tlen);
    if (!tbytes) {
        buf_puts(out, "{\"ok\":false,\"error\":\"failed reading template file\"}");
        return 1;
    }
    if (write_file_atomic(out_path, tbytes, tlen) != 0) {
        free(tbytes);
        buf_puts(out, "{\"ok\":false,\"error\":\"failed writing output file\"}");
        return 1;
    }
    free(tbytes);

    Doc d;
    char err[256] = "";
    if (doc_load(&d, out_path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    int total_replaced = 0;
    Buf keys_json; buf_init(&keys_json);
    int keys_emitted = 0;
    PatchOpts popts = { .track_changes = false, .author = NULL, .date = NULL };

    if (vars && vars->type == J_OBJ) {
        for (size_t vi = 0; vi < vars->len; vi++) {
            const char *k = vars->keys[vi];
            const JVal *v = &vars->items[vi];
            Buf val_buf; buf_init(&val_buf);
            if (v->type == J_STR) buf_append(&val_buf, v->sval, v->slen);
            else if (v->type == J_NUM) buf_printf(&val_buf, "%.15g", v->nval);
            else if (v->type == J_BOOL) buf_puts(&val_buf, v->bval ? "true" : "false");
            else buf_puts(&val_buf, "");

            Buf needle; buf_init(&needle);
            buf_printf(&needle, "{{%s}}", k);

            /* Snapshot matching block IDs before applying ops (since reindex invalidates pointers) */
            char **ids = NULL;
            size_t n_ids = 0, cap_ids = 0;
            for (size_t bi = 0; bi < d.n_blocks; bi++) {
                Block *b = &d.blocks[bi];
                if (b->type == BLK_TABLE || b->type == BLK_SLIDE || b->type == BLK_SHEET) continue;
                if (b->text && strstr(b->text, needle.data)) {
                    if (n_ids == cap_ids) {
                        cap_ids = cap_ids ? cap_ids * 2 : 16;
                        ids = realloc(ids, cap_ids * sizeof(char *));
                    }
                    ids[n_ids++] = dh_strdup(b->id);
                }
            }

            int key_hits = 0;
            for (size_t ii = 0; ii < n_ids; ii++) {
                Block *b = doc_find_block(&d, ids[ii]);
                if (!b || !b->text) { free(ids[ii]); continue; }
                int occ = count_substr(b->text, needle.data);
                if (occ <= 0) { free(ids[ii]); continue; }

                Buf op_json; buf_init(&op_json);
                if (d.kind == DOC_XLSX) {
                    char *nt = replace_all_cstr(b->text, needle.data, val_buf.data ? val_buf.data : "");
                    buf_puts(&op_json, "{\"op\":\"set_cell\",\"id\":");
                    buf_json_cstr(&op_json, b->id);
                    buf_puts(&op_json, ",\"text\":");
                    buf_json_cstr(&op_json, nt);
                    buf_putc(&op_json, '}');
                    free(nt);
                } else {
                    buf_puts(&op_json, "{\"op\":\"replace_text\",\"id\":");
                    buf_json_cstr(&op_json, b->id);
                    buf_puts(&op_json, ",\"old\":");
                    buf_json_cstr(&op_json, needle.data);
                    buf_puts(&op_json, ",\"new\":");
                    buf_json_cstr(&op_json, val_buf.data ? val_buf.data : "");
                    buf_puts(&op_json, ",\"replace_all\":true}");
                }

                char jerr[128] = "";
                JVal *op = json_parse(op_json.data, op_json.len, jerr, sizeof(jerr));
                buf_free(&op_json);
                if (op) {
                    Buf diff_tmp; buf_init(&diff_tmp);
                    int rc = -1;
                    if (d.kind == DOC_DOCX) rc = docx_apply_op(&d, op, &popts, &diff_tmp, err, sizeof(err));
                    else if (d.kind == DOC_PPTX) rc = pptx_apply_op(&d, op, &popts, &diff_tmp, err, sizeof(err));
                    else if (d.kind == DOC_XLSX) rc = xlsx_apply_op(&d, op, &popts, &diff_tmp, err, sizeof(err));
                    buf_free(&diff_tmp);
                    json_free(op);
                    if (rc == 0) key_hits += occ;
                }
                free(ids[ii]);
            }
            free(ids);

            total_replaced += key_hits;
            if (keys_emitted++) buf_putc(&keys_json, ',');
            buf_json_cstr(&keys_json, k);
            buf_printf(&keys_json, ":%d", key_hits);

            buf_free(&needle);
            buf_free(&val_buf);
        }
    }

    if (doc_save(&d, err, sizeof(err)) != 0) {
        buf_free(&keys_json);
        doc_free(&d);
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    /* Scan for any unfilled {{...}} placeholders */
    char **unfilled = NULL;
    size_t n_unfilled = 0, cap_unfilled = 0;
    for (size_t bi = 0; bi < d.n_blocks; bi++) {
        Block *b = &d.blocks[bi];
        if (b->type == BLK_TABLE || b->type == BLK_SLIDE || b->type == BLK_SHEET || !b->text) continue;
        const char *p = b->text;
        while ((p = strstr(p, "{{")) != NULL) {
            const char *close = strstr(p + 2, "}}");
            if (!close) break;
            size_t plen = (size_t)(close - (p + 2));
            bool ok_name = (plen >= 1 && plen <= 64);
            for (size_t k = 0; k < plen && ok_name; k++) {
                char c = p[2 + k];
                if (c == '{' || c == '}' || c == '\n' || c == '\r') ok_name = false;
            }
            if (ok_name) {
                char ph[80];
                memcpy(ph, p + 2, plen);
                ph[plen] = '\0';
                bool dup = false;
                for (size_t u = 0; u < n_unfilled; u++) {
                    if (strcmp(unfilled[u], ph) == 0) { dup = true; break; }
                }
                if (!dup) {
                    if (n_unfilled == cap_unfilled) {
                        cap_unfilled = cap_unfilled ? cap_unfilled * 2 : 16;
                        unfilled = realloc(unfilled, cap_unfilled * sizeof(char *));
                    }
                    unfilled[n_unfilled++] = dh_strdup(ph);
                }
            }
            p = close + 2;
        }
    }

    buf_puts(out, "{\"ok\":true,\"path\":"); buf_json_cstr(out, out_path);
    buf_puts(out, ",\"template\":"); buf_json_cstr(out, tpl_path);
    buf_printf(out, ",\"replaced\":%d,\"keys\":{%s},\"unfilled\":[",
               total_replaced, keys_json.data ? keys_json.data : "");
    for (size_t u = 0; u < n_unfilled; u++) {
        if (u) buf_putc(out, ',');
        buf_json_cstr(out, unfilled[u]);
        free(unfilled[u]);
    }
    buf_puts(out, "]}");

    free(unfilled);
    buf_free(&keys_json);
    doc_free(&d);
    return 0;
}
