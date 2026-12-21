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
