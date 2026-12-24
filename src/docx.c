#define _POSIX_C_SOURCE 200809L
#include "dh.h"
#include "../vendor/miniz.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ---- Low-level raw XML byte-range scanner ---- */

size_t xml_find_tag_end(const char *s, size_t len, size_t pos, bool *self_close) {
    char q = 0;
    if (self_close) *self_close = false;
    for (size_t i = pos; i < len; i++) {
        char c = s[i];
        if (q) {
            if (c == q) q = 0;
        } else if (c == '"' || c == '\'') {
            q = c;
        } else if (c == '>') {
            if (self_close && i > pos && s[i - 1] == '/') *self_close = true;
            return i;
        }
    }
    return len;
}

bool tag_name_eq(const char *s, size_t len, size_t pos, const char *name) {
    size_t nlen = strlen(name);
    if (pos + nlen > len) return false;
    if (memcmp(s + pos, name, nlen) != 0) return false;
    if (pos + nlen == len) return true;
    char next = s[pos + nlen];
    return next == '>' || next == '/' || isspace((unsigned char)next);
}

size_t xml_skip_special(const char *s, size_t len, size_t pos) {
    if (pos + 4 <= len && memcmp(s + pos, "<!--", 4) == 0) {
        const char *e = strstr(s + pos + 4, "-->");
        return e ? (size_t)(e - s) + 3 : len;
    }
    if (pos + 9 <= len && memcmp(s + pos, "<![CDATA[", 9) == 0) {
        const char *e = strstr(s + pos + 9, "]]>");
        return e ? (size_t)(e - s) + 3 : len;
    }
    if (pos + 2 <= len && memcmp(s + pos, "<?", 2) == 0) {
        const char *e = strstr(s + pos + 2, "?>");
        return e ? (size_t)(e - s) + 2 : len;
    }
    return pos;
}

/* Given open_start at '<' of <name ...>, returns byte offset right after matching </name> (or '/>'). */
size_t xml_find_elem_end(const char *s, size_t len, size_t open_start, const char *name) {
    bool sc = false;
    size_t gt = xml_find_tag_end(s, len, open_start, &sc);
    if (gt >= len) return len;
    if (sc) return gt + 1;
    int depth = 1;
    size_t i = gt + 1;
    while (i < len && depth > 0) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, len, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < len && s[i + 1] == '/') {
            size_t cgt = xml_find_tag_end(s, len, i, NULL);
            if (tag_name_eq(s, len, i + 2, name)) {
                depth--;
                if (depth == 0) return cgt < len ? cgt + 1 : len;
            }
            i = cgt < len ? cgt + 1 : len;
        } else {
            bool sub_sc = false;
            size_t sgt = xml_find_tag_end(s, len, i, &sub_sc);
            if (!sub_sc && tag_name_eq(s, len, i + 1, name)) depth++;
            i = sgt < len ? sgt + 1 : len;
        }
    }
    return len;
}

bool xml_get_attr(const char *tag, size_t tag_len, const char *attr, char *out, size_t out_cap) {
    size_t alen = strlen(attr);
    for (size_t i = 0; i + alen + 2 < tag_len; i++) {
        if (isspace((unsigned char)tag[i]) && memcmp(tag + i + 1, attr, alen) == 0 && tag[i + 1 + alen] == '=') {
            size_t v = i + 1 + alen + 1;
            if (v >= tag_len) return false;
            char q = tag[v];
            if (q != '"' && q != '\'') continue;
            v++;
            size_t start = v;
            while (v < tag_len && tag[v] != q) v++;
            size_t vlen = v - start;
            if (vlen >= out_cap) vlen = out_cap - 1;
            memcpy(out, tag + start, vlen);
            out[vlen] = '\0';
            return true;
        }
    }
    return false;
}

bool xml_find_first_elem(const char *s, size_t start, size_t end, const char *name,
                                size_t *out_s, size_t *out_e) {
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/' && tag_name_eq(s, end, i + 1, name)) {
            size_t ee = xml_find_elem_end(s, end, i, name);
            if (out_s) *out_s = i;
            if (out_e) *out_e = ee;
            return true;
        }
        size_t gt = xml_find_tag_end(s, end, i, NULL);
        i = gt < end ? gt + 1 : end;
    }
    return false;
}

/* Extract visible text from [start, end), skipping <w:del> elements unless include_del=true. */
static char *xml_extract_text_ex(const char *s, size_t start, size_t end, bool include_del, size_t *out_len) {
    Buf b; buf_init(&b);
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            bool sc = false;
            size_t gt = xml_find_tag_end(s, end, i, &sc);
            if (!include_del && tag_name_eq(s, end, i + 1, "w:del")) {
                i = xml_find_elem_end(s, end, i, "w:del");
                continue;
            }
            bool is_wt = tag_name_eq(s, end, i + 1, "w:t");
            bool is_dt = include_del && tag_name_eq(s, end, i + 1, "w:delText");
            if ((is_wt || is_dt) && !sc && gt < end) {
                size_t close = xml_find_elem_end(s, end, i, is_wt ? "w:t" : "w:delText");
                if (close <= end) {
                    size_t cstart = gt + 1;
                    size_t cend = close;
                    while (cend > cstart && s[cend - 1] != '<') cend--;
                    if (cend > cstart) cend--;
                    buf_xml_unescape(&b, s + cstart, cend - cstart);
                }
                i = close;
                continue;
            }
            if (tag_name_eq(s, end, i + 1, "w:tab")) { buf_putc(&b, '\t'); i = gt + 1; continue; }
            if (tag_name_eq(s, end, i + 1, "w:br") || tag_name_eq(s, end, i + 1, "w:cr")) {
                buf_putc(&b, '\n'); i = gt + 1; continue;
            }
            i = gt < end ? gt + 1 : end;
        } else {
            size_t gt = xml_find_tag_end(s, end, i, NULL);
            i = gt < end ? gt + 1 : end;
        }
    }
    if (!b.data) buf_puts(&b, "");
    if (out_len) *out_len = b.len;
    return b.data;
}

static char *xml_extract_text(const char *s, size_t start, size_t end, size_t *out_len) {
    return xml_extract_text_ex(s, start, end, false, out_len);
}

static bool xml_span_has_tracked(const char *s, size_t start, size_t end) {
    size_t dummy_s, dummy_e;
    return xml_find_first_elem(s, start, end, "w:ins", &dummy_s, &dummy_e) ||
           xml_find_first_elem(s, start, end, "w:del", &dummy_s, &dummy_e);
}

static void xml_extract_pstyle(const char *s, size_t start, size_t end,
                               char style[64], int *level) {
    style[0] = '\0';
    *level = 0;
    size_t ps, pe;
    if (!xml_find_first_elem(s, start, end, "w:pPr", &ps, &pe)) return;
    size_t ss, se;
    if (xml_find_first_elem(s, ps, pe, "w:pStyle", &ss, &se)) {
        xml_get_attr(s + ss, se - ss, "w:val", style, 64);
        if (strncasecmp(style, "Heading", 7) == 0 && isdigit((unsigned char)style[7])) {
            *level = style[7] - '0';
        } else if (strncasecmp(style, "heading ", 8) == 0 && isdigit((unsigned char)style[8])) {
            *level = style[8] - '0';
        } else if (strcasecmp(style, "Title") == 0) {
            *level = 1;
        }
    }
    if (*level == 0 && xml_find_first_elem(s, ps, pe, "w:outlineLvl", &ss, &se)) {
        char val[16];
        if (xml_get_attr(s + ss, se - ss, "w:val", val, sizeof(val))) {
            int lv = atoi(val) + 1;
            if (lv >= 1 && lv <= 6) *level = lv;
        }
    }
}

/* ---- Entry lookup & splicing ---- */
ZipEntry *ooxml_find_entry(Doc *d, const char *name) {
    for (size_t i = 0; i < d->n_entries; i++) {
        if (strcmp(d->entries[i].name, name) == 0) return &d->entries[i];
    }
    return NULL;
}

const uint8_t *docx_get_entry_buf(const Doc *d, const char *name, size_t *out_len) {
    for (size_t i = 0; i < d->n_entries; i++) {
        if (strcmp(d->entries[i].name, name) == 0) {
            if (out_len) *out_len = d->entries[i].size;
            return d->entries[i].data;
        }
    }
    return NULL;
}

ZipEntry *ooxml_add_entry(Doc *d, const char *name, const void *data, size_t size) {
    d->entries = realloc(d->entries, (d->n_entries + 1) * sizeof(ZipEntry));
    ZipEntry *e = &d->entries[d->n_entries++];
    e->name = dh_strdup(name);
    e->data = malloc(size + 1);
    memcpy(e->data, data, size);
    e->data[size] = '\0';
    e->size = size;
    e->modified = true;
    e->is_new = true;
    return e;
}

void ooxml_splice_entry(ZipEntry *e, size_t start, size_t end, const char *repl, size_t repl_len) {
    size_t tail = e->size - end;
    size_t nsz = start + repl_len + tail;
    uint8_t *nb = malloc(nsz + 1);
    memcpy(nb, e->data, start);
    if (repl_len > 0) memcpy(nb + start, repl, repl_len);
    if (tail > 0) memcpy(nb + start + repl_len, e->data + end, tail);
    nb[nsz] = '\0';
    free(e->data);
    e->data = nb;
    e->size = nsz;
    e->modified = true;
}

/* ---- Indexing DOCX entries & tracked changes ---- */
static void index_revisions_in_entry(Doc *d, const char *entry_name, const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, len, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < len && s[i + 1] != '/') {
            bool is_ins = tag_name_eq(s, len, i + 1, "w:ins");
            bool is_del = tag_name_eq(s, len, i + 1, "w:del");
            if (is_ins || is_del) {
                bool sc = false;
                size_t gt = xml_find_tag_end(s, len, i, &sc);
                size_t ee = sc ? gt + 1 : xml_find_elem_end(s, len, i, is_ins ? "w:ins" : "w:del");
                if (!sc) {
                    TrackedChange tc; memset(&tc, 0, sizeof(tc));
                    snprintf(tc.type, sizeof(tc.type), "%s", is_ins ? "ins" : "del");
                    snprintf(tc.entry, sizeof(tc.entry), "%s", entry_name);
                    xml_get_attr(s + i, gt - i + 1, "w:id", tc.id, sizeof(tc.id));
                    xml_get_attr(s + i, gt - i + 1, "w:author", tc.author, sizeof(tc.author));
                    xml_get_attr(s + i, gt - i + 1, "w:date", tc.date, sizeof(tc.date));
                    tc.text = xml_extract_text_ex(s, i, ee, is_del, NULL);
                    doc_add_revision(d, &tc);
                }
                i = ee;
                continue;
            }
        }
        size_t gt = xml_find_tag_end(s, len, i, NULL);
        i = gt < len ? gt + 1 : len;
    }
}

static void index_body(Doc *d, const char *entry_name, const char *s, size_t len) {
    size_t bs, be;
    if (!xml_find_first_elem(s, 0, len, "w:body", &bs, &be)) return;
    size_t bgt = xml_find_tag_end(s, be, bs, NULL);
    if (bgt >= be) return;

    int p_idx = 0, tbl_idx = 0;
    size_t i = bgt + 1;
    while (i < be) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, be, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < be && s[i + 1] != '/') {
            if (tag_name_eq(s, be, i + 1, "w:p")) {
                size_t pe = xml_find_elem_end(s, be, i, "w:p");
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
                snprintf(b.entry, sizeof(b.entry), "%s", entry_name);
                b.start = i; b.end = pe;
                xml_extract_pstyle(s, i, pe, b.style, &b.level);
                b.type = b.level > 0 ? BLK_HEADING : BLK_PARA;
                b.text = xml_extract_text(s, i, pe, &b.text_len);
                b.has_tracked_changes = xml_span_has_tracked(s, i, pe);
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
                i = pe;
                continue;
            }
            if (tag_name_eq(s, be, i + 1, "w:tbl")) {
                size_t te = xml_find_elem_end(s, be, i, "w:tbl");
                int cur_tbl = tbl_idx++;
                /* Index the table itself as tbl_X */
                Block tb; memset(&tb, 0, sizeof(tb));
                snprintf(tb.id, sizeof(tb.id), "tbl_%d", cur_tbl);
                snprintf(tb.entry, sizeof(tb.entry), "%s", entry_name);
                tb.type = BLK_TABLE;
                tb.start = i; tb.end = te;
                tb.text = xml_extract_text(s, i, te, &tb.text_len);
                tb.has_tracked_changes = xml_span_has_tracked(s, i, te);
                hash_hex12(tb.text, tb.text_len, tb.hash);
                doc_add_block(d, &tb);

                int r_idx = 0;
                size_t ti = xml_find_tag_end(s, te, i, NULL) + 1;
                while (ti < te) {
                    if (s[ti] == '<' && ti + 1 < te && s[ti + 1] != '/' && tag_name_eq(s, te, ti + 1, "w:tr")) {
                        size_t re = xml_find_elem_end(s, te, ti, "w:tr");
                        int c_idx = 0;
                        size_t ri = xml_find_tag_end(s, re, ti, NULL) + 1;
                        while (ri < re) {
                            if (s[ri] == '<' && ri + 1 < re && s[ri + 1] != '/' && tag_name_eq(s, re, ri + 1, "w:tc")) {
                                size_t ce = xml_find_elem_end(s, re, ri, "w:tc");
                                int cur_c = c_idx++;
                                /* Count inner <w:p> elements for multi-paragraph cell support */
                                size_t p_starts[64], p_ends[64];
                                int np = 0;
                                size_t ci = xml_find_tag_end(s, ce, ri, NULL) + 1;
                                while (ci < ce && np < 64) {
                                    if (s[ci] == '<' && ci + 1 < ce && s[ci + 1] != '/' && tag_name_eq(s, ce, ci + 1, "w:p")) {
                                        size_t cpe = xml_find_elem_end(s, ce, ci, "w:p");
                                        p_starts[np] = ci;
                                        p_ends[np] = cpe;
                                        np++;
                                        ci = cpe;
                                        continue;
                                    }
                                    ci++;
                                }
                                Block b; memset(&b, 0, sizeof(b));
                                snprintf(b.id, sizeof(b.id), "tbl_%d_r%d_c%d", cur_tbl, r_idx, cur_c);
                                if (np <= 1) snprintf(b.alias, sizeof(b.alias), "tbl_%d_r%d_c%d_p0", cur_tbl, r_idx, cur_c);
                                snprintf(b.entry, sizeof(b.entry), "%s", entry_name);
                                b.type = BLK_CELL;
                                b.start = ri; b.end = ce;
                                /* Join multi-para cell text with newline */
                                if (np > 1) {
                                    Buf joined; buf_init(&joined);
                                    for (int k = 0; k < np; k++) {
                                        if (k) buf_putc(&joined, '\n');
                                        size_t pl = 0;
                                        char *pt = xml_extract_text(s, p_starts[k], p_ends[k], &pl);
                                        buf_append(&joined, pt, pl);
                                        free(pt);
                                    }
                                    b.text = joined.data ? joined.data : dh_strdup("");
                                    b.text_len = joined.len;
                                } else {
                                    b.text = xml_extract_text(s, ri, ce, &b.text_len);
                                }
                                size_t tcprs = 0, tcpre = 0;
                                if (xml_find_first_elem(s, ri, ce, "w:tcPr", &tcprs, &tcpre)) {
                                    size_t gs_s = 0, gs_e = 0;
                                    if (xml_find_first_elem(s, tcprs, tcpre, "w:gridSpan", &gs_s, &gs_e)) {
                                        size_t ggt = xml_find_tag_end(s, gs_e, gs_s, NULL);
                                        char gval[16] = "";
                                        if (xml_get_attr(s + gs_s, ggt - gs_s + 1, "w:val", gval, sizeof(gval))) {
                                            int span = atoi(gval);
                                            if (span > 1) b.col_span = span;
                                        }
                                    }
                                    size_t vm_s = 0, vm_e = 0;
                                    if (xml_find_first_elem(s, tcprs, tcpre, "w:vMerge", &vm_s, &vm_e)) {
                                        size_t vgt = xml_find_tag_end(s, vm_e, vm_s, NULL);
                                        char vval[24] = "";
                                        if (xml_get_attr(s + vm_s, vgt - vm_s + 1, "w:val", vval, sizeof(vval)) &&
                                            strcmp(vval, "restart") == 0) {
                                            snprintf(b.v_merge, sizeof(b.v_merge), "restart");
                                        } else {
                                            snprintf(b.v_merge, sizeof(b.v_merge), "continue");
                                        }
                                    }
                                }
                                b.has_tracked_changes = xml_span_has_tracked(s, ri, ce);
                                hash_hex12(b.text, b.text_len, b.hash);
                                doc_add_block(d, &b);

                                /* If cell has >= 2 paragraphs, index each paragraph individually */
                                if (np > 1) {
                                    for (int k = 0; k < np; k++) {
                                        Block pb; memset(&pb, 0, sizeof(pb));
                                        snprintf(pb.id, sizeof(pb.id), "tbl_%d_r%d_c%d_p%d", cur_tbl, r_idx, cur_c, k);
                                        snprintf(pb.entry, sizeof(pb.entry), "%s", entry_name);
                                        pb.type = BLK_PARA;
                                        pb.start = p_starts[k]; pb.end = p_ends[k];
                                        xml_extract_pstyle(s, p_starts[k], p_ends[k], pb.style, &pb.level);
                                        pb.text = xml_extract_text(s, p_starts[k], p_ends[k], &pb.text_len);
                                        pb.has_tracked_changes = xml_span_has_tracked(s, p_starts[k], p_ends[k]);
                                        hash_hex12(pb.text, pb.text_len, pb.hash);
                                        doc_add_block(d, &pb);
                                    }
                                }
                                ri = ce;
                                continue;
                            }
                            ri++;
                        }
                        r_idx++;
                        ti = re;
                        continue;
                    }
                    ti++;
                }
                i = te;
                continue;
            }
        }
        size_t gt = xml_find_tag_end(s, be, i, NULL);
        i = gt < be ? gt + 1 : be;
    }
}

static void index_header_footer(Doc *d, const char *entry_name, const char *s, size_t len,
                                BlockType type, const char *prefix, int num) {
    int p_idx = 0;
    size_t i = 0;
    while (i < len) {
        if (s[i] == '<' && i + 1 < len && s[i + 1] != '/' && tag_name_eq(s, len, i + 1, "w:p")) {
            size_t pe = xml_find_elem_end(s, len, i, "w:p");
            Block b; memset(&b, 0, sizeof(b));
            snprintf(b.id, sizeof(b.id), "%s_%d_p%d", prefix, num, p_idx);
            if (p_idx == 0) snprintf(b.alias, sizeof(b.alias), "%s_%d", prefix, num);
            p_idx++;
            snprintf(b.entry, sizeof(b.entry), "%s", entry_name);
            b.type = type;
            b.start = i; b.end = pe;
            xml_extract_pstyle(s, i, pe, b.style, &b.level);
            b.text = xml_extract_text(s, i, pe, &b.text_len);
            b.has_tracked_changes = xml_span_has_tracked(s, i, pe);
            hash_hex12(b.text, b.text_len, b.hash);
            doc_add_block(d, &b);
            i = pe;
            continue;
        }
        i++;
    }
}

static void index_footnotes(Doc *d, const char *entry_name, const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        if (s[i] == '<' && i + 1 < len && s[i + 1] != '/' && tag_name_eq(s, len, i + 1, "w:footnote")) {
            size_t gt = xml_find_tag_end(s, len, i, NULL);
            size_t fe = xml_find_elem_end(s, len, i, "w:footnote");
            char fid[32] = "", ftype[32] = "";
            xml_get_attr(s + i, gt - i + 1, "w:id", fid, sizeof(fid));
            xml_get_attr(s + i, gt - i + 1, "w:type", ftype, sizeof(ftype));
            if (ftype[0] == '\0' && atoi(fid) > 0) {
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "fn_%s", fid);
                snprintf(b.entry, sizeof(b.entry), "%s", entry_name);
                b.type = BLK_FOOTNOTE;
                b.start = i; b.end = fe;
                b.text = xml_extract_text(s, i, fe, &b.text_len);
                b.has_tracked_changes = xml_span_has_tracked(s, i, fe);
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
            }
            i = fe;
            continue;
        }
        i++;
    }
}

static void index_comments(Doc *d, const char *entry_name, const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        if (s[i] == '<' && i + 1 < len && s[i + 1] != '/' && tag_name_eq(s, len, i + 1, "w:comment")) {
            size_t gt = xml_find_tag_end(s, len, i, NULL);
            size_t ce = xml_find_elem_end(s, len, i, "w:comment");
            char cid[32] = "";
            xml_get_attr(s + i, gt - i + 1, "w:id", cid, sizeof(cid));
            Block b; memset(&b, 0, sizeof(b));
            snprintf(b.id, sizeof(b.id), "cmt_%s", cid);
            snprintf(b.entry, sizeof(b.entry), "%s", entry_name);
            b.type = BLK_COMMENT;
            b.start = i; b.end = ce;
            xml_get_attr(s + i, gt - i + 1, "w:author", b.author, sizeof(b.author));
            xml_get_attr(s + i, gt - i + 1, "w:date", b.date, sizeof(b.date));
            b.text = xml_extract_text(s, i, ce, &b.text_len);
            hash_hex12(b.text, b.text_len, b.hash);
            doc_add_block(d, &b);
            i = ce;
            continue;
        }
        i++;
    }
}

int docx_reindex(Doc *d, char *err, size_t err_cap) {
    doc_clear_blocks(d);
    doc_clear_revisions(d);
    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml) {
        snprintf(err, err_cap, "missing word/document.xml");
        return -1;
    }
    index_body(d, doc_xml->name, (const char *)doc_xml->data, doc_xml->size);
    index_revisions_in_entry(d, doc_xml->name, (const char *)doc_xml->data, doc_xml->size);

    for (size_t i = 0; i < d->n_entries; i++) {
        const char *n = d->entries[i].name;
        const char *s = (const char *)d->entries[i].data;
        size_t l = d->entries[i].size;
        int num = 0;
        if (sscanf(n, "word/header%d.xml", &num) == 1) {
            index_header_footer(d, n, s, l, BLK_HEADER, "hdr", num);
            index_revisions_in_entry(d, n, s, l);
        } else if (sscanf(n, "word/footer%d.xml", &num) == 1) {
            index_header_footer(d, n, s, l, BLK_FOOTER, "ftr", num);
            index_revisions_in_entry(d, n, s, l);
        } else if (strcmp(n, "word/footnotes.xml") == 0) {
            index_footnotes(d, n, s, l);
            index_revisions_in_entry(d, n, s, l);
        } else if (strcmp(n, "word/comments.xml") == 0) {
            index_comments(d, n, s, l);
        }
    }
    return 0;
}

int ooxml_zip_load(Doc *d, const char *path, char *err, size_t err_cap) {
    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_file(&zip, path, 0)) {
        snprintf(err, err_cap, "failed to open OOXML zip: %s", path);
        return -1;
    }
    mz_uint n = mz_zip_reader_get_num_files(&zip);
    d->entries = calloc(n, sizeof(ZipEntry));
    d->n_entries = 0;
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        if (st.m_is_directory) continue;
        size_t sz = 0;
        void *mem = mz_zip_reader_extract_to_heap(&zip, i, &sz, 0);
        if (!mem) {
            mz_zip_reader_end(&zip);
            snprintf(err, err_cap, "failed to extract zip entry: %s", st.m_filename);
            return -1;
        }
        uint8_t *buf = malloc(sz + 1);
        memcpy(buf, mem, sz);
        buf[sz] = '\0';
        mz_free(mem);
        ZipEntry *e = &d->entries[d->n_entries++];
        e->name = dh_strdup(st.m_filename);
        e->data = buf;
        e->size = sz;
        e->modified = false;
        e->is_new = false;
    }
    mz_zip_reader_end(&zip);
    return 0;
}

int docx_load(Doc *d, const char *path, char *err, size_t err_cap) {
    if (ooxml_zip_load(d, path, err, err_cap) != 0) return -1;
    return docx_reindex(d, err, err_cap);
}

int ooxml_zip_save(Doc *d, char *err, size_t err_cap) {
    mz_zip_archive reader, writer;
    memset(&reader, 0, sizeof(reader));
    memset(&writer, 0, sizeof(writer));
    if (!mz_zip_reader_init_file(&reader, d->path, 0)) {
        snprintf(err, err_cap, "failed to reopen source DOCX for save");
        return -1;
    }
    size_t plen = strlen(d->path);
    char *tmp = malloc(plen + 32);
    snprintf(tmp, plen + 32, "%s.tmp.%ld", d->path, (long)getpid());
    if (!mz_zip_writer_init_file(&writer, tmp, 0)) {
        mz_zip_reader_end(&reader);
        free(tmp);
        snprintf(err, err_cap, "failed to create temp DOCX");
        return -1;
    }

    for (size_t i = 0; i < d->n_entries; i++) {
        ZipEntry *e = &d->entries[i];
        mz_bool ok = MZ_FALSE;
        if (!e->modified && !e->is_new) {
            int orig_idx = mz_zip_reader_locate_file(&reader, e->name, NULL, 0);
            if (orig_idx >= 0) {
                ok = mz_zip_writer_add_from_zip_reader(&writer, &reader, (mz_uint)orig_idx);
            } else {
                ok = mz_zip_writer_add_mem(&writer, e->name, e->data, e->size, MZ_DEFAULT_COMPRESSION);
            }
        } else {
            ok = mz_zip_writer_add_mem(&writer, e->name, e->data, e->size, MZ_DEFAULT_COMPRESSION);
        }
        if (!ok) {
            mz_zip_writer_end(&writer);
            mz_zip_reader_end(&reader);
            unlink(tmp);
            free(tmp);
            snprintf(err, err_cap, "failed writing zip entry: %s", e->name);
            return -1;
        }
    }

    mz_bool fin = mz_zip_writer_finalize_archive(&writer);
    mz_zip_writer_end(&writer);
    mz_zip_reader_end(&reader);
    if (!fin) {
        unlink(tmp);
        free(tmp);
        snprintf(err, err_cap, "failed finalizing DOCX zip");
        return -1;
    }
    if (rename(tmp, d->path) != 0) {
        unlink(tmp);
        free(tmp);
        snprintf(err, err_cap, "failed atomic rename to %s", d->path);
        return -1;
    }
    free(tmp);
    return 0;
}

int docx_save(Doc *d, char *err, size_t err_cap) {
    return ooxml_zip_save(d, err, err_cap);
}

/* ---- Logical-Offset-to-XML-Run Mapper (Cross-Run Engine) ---- */

typedef struct {
    size_t r_s, r_e;         /* enclosing <w:r>...</w:r> */
    size_t rpr_s, rpr_e;     /* <w:rPr>...</w:rPr> inside <w:r>, or 0,0 */
    size_t t_s, c_s, c_e, t_e; /* <w:t ...>content</w:t> */
    char  *text;             /* XML-unescaped text */
    size_t text_len;
    size_t concat_off;       /* byte offset in concatenated paragraph text */
} RunSpan;

static void free_run_spans(RunSpan *runs, size_t n) {
    for (size_t i = 0; i < n; i++) free(runs[i].text);
    free(runs);
}

/* Collect all visible <w:r> runs containing <w:t> inside [start, end), skipping <w:del>. */
static void collect_run_spans(const char *s, size_t start, size_t end,
                              RunSpan **out_runs, size_t *out_n, Buf *concat) {
    RunSpan *runs = NULL;
    size_t n = 0, cap = 0;
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            if (tag_name_eq(s, end, i + 1, "w:del")) {
                i = xml_find_elem_end(s, end, i, "w:del");
                continue;
            }
            if (tag_name_eq(s, end, i + 1, "w:r")) {
                size_t re = xml_find_elem_end(s, end, i, "w:r");
                size_t ts, te;
                if (xml_find_first_elem(s, i, re, "w:t", &ts, &te)) {
                    bool sc = false;
                    size_t tgt = xml_find_tag_end(s, te, ts, &sc);
                    if (!sc && tgt < te) {
                        size_t cs = tgt + 1;
                        size_t ce = te;
                        while (ce > cs && s[ce - 1] != '<') ce--;
                        if (ce > cs) ce--;
                        Buf dec; buf_init(&dec);
                        buf_xml_unescape(&dec, s + cs, ce - cs);
                        if (!dec.data) buf_puts(&dec, "");
                        if (n == cap) {
                            cap = cap ? cap * 2 : 8;
                            runs = realloc(runs, cap * sizeof(RunSpan));
                        }
                        RunSpan *r = &runs[n++];
                        memset(r, 0, sizeof(*r));
                        r->r_s = i; r->r_e = re;
                        xml_find_first_elem(s, i, re, "w:rPr", &r->rpr_s, &r->rpr_e);
                        r->t_s = ts; r->c_s = cs; r->c_e = ce; r->t_e = te;
                        r->text = dec.data;
                        r->text_len = dec.len;
                        r->concat_off = concat->len;
                        buf_append(concat, dec.data, dec.len);
                    }
                }
                i = re;
                continue;
            }
            size_t gt = xml_find_tag_end(s, end, i, NULL);
            i = gt < end ? gt + 1 : end;
        } else {
            size_t gt = xml_find_tag_end(s, end, i, NULL);
            i = gt < end ? gt + 1 : end;
        }
    }
    if (!concat->data) buf_puts(concat, "");
    *out_runs = runs;
    *out_n = n;
}

static void emit_t_tag(Buf *out, const char *orig_open, size_t orig_open_len,
                       const char *txt, size_t len) {
    bool needs_preserve = (len > 0 && (txt[0] == ' ' || txt[len - 1] == ' '));
    bool has_preserve = false;
    if (orig_open_len > 0) {
        char *tmp = dh_strndup(orig_open, orig_open_len);
        has_preserve = (strstr(tmp, "xml:space=") != NULL);
        free(tmp);
    }
    if (needs_preserve && !has_preserve) {
        buf_puts(out, "<w:t xml:space=\"preserve\">");
    } else if (orig_open_len > 0) {
        buf_append(out, orig_open, orig_open_len);
    } else {
        buf_puts(out, "<w:t>");
    }
    buf_xml_escape(out, txt, len);
    buf_puts(out, "</w:t>");
}

static void emit_run_with_rpr(Buf *out, const char *xml, size_t rpr_s, size_t rpr_e,
                              const char *tag, const char *txt, size_t len) {
    buf_puts(out, "<w:r>");
    if (rpr_e > rpr_s) buf_append(out, xml + rpr_s, rpr_e - rpr_s);
    buf_printf(out, "<%s xml:space=\"preserve\">", tag);
    buf_xml_escape(out, txt, len);
    buf_printf(out, "</%s></w:r>", tag);
}

static int next_revision_id(const Doc *d) {
    int max_id = 0;
    for (size_t i = 0; i < d->n_entries; i++) {
        const char *n = d->entries[i].name;
        if (strcmp(n, "word/document.xml") != 0 &&
            strncmp(n, "word/header", 11) != 0 &&
            strncmp(n, "word/footer", 11) != 0 &&
            strcmp(n, "word/footnotes.xml") != 0) continue;
        const char *s = (const char *)d->entries[i].data;
        size_t len = d->entries[i].size, k = 0;
        while (k < len) {
            if (s[k] == '<' && k + 1 < len && s[k + 1] != '/' &&
                (tag_name_eq(s, len, k + 1, "w:ins") || tag_name_eq(s, len, k + 1, "w:del"))) {
                size_t gt = xml_find_tag_end(s, len, k, NULL);
                char idv[32] = "";
                if (xml_get_attr(s + k, gt - k + 1, "w:id", idv, sizeof(idv))) {
                    int v = atoi(idv);
                    if (v > max_id) max_id = v;
                }
                k = gt + 1;
                continue;
            }
            k++;
        }
    }
    return max_id + 1;
}

static void resolve_rev_meta(const PatchOpts *opts, const JVal *op,
                             bool *out_tc, const char **out_author, char date_buf[40]) {
    *out_tc = json_obj_bool(op, "track_changes", opts ? opts->track_changes : false);
    const char *a = json_obj_str(op, "author");
    if (!a || !a[0]) a = (opts && opts->author && opts->author[0]) ? opts->author : "docpatch";
    *out_author = a;
    const char *dt = json_obj_str(op, "date");
    if (!dt || !dt[0]) dt = (opts && opts->date && opts->date[0]) ? opts->date : NULL;
    if (dt) snprintf(date_buf, 40, "%s", dt);
    else iso8601_utc_now(date_buf);
}

/* ---- Cross-run replace_text (normal + track_changes + replace_all) ---- */
static int op_replace_text(Doc *d, ZipEntry *e, size_t blk_s, size_t blk_e,
                           const char *old_s, const char *new_s, bool replace_all,
                           bool track_changes, const char *author, const char *date,
                           char *err, size_t err_cap) {
    size_t old_len = strlen(old_s);
    size_t new_len = strlen(new_s);
    if (old_len == 0) { snprintf(err, err_cap, "old substring cannot be empty"); return -1; }

    size_t cursor = 0;
    int replaced = 0;
    int rev_id = track_changes ? next_revision_id(d) : 0;
    size_t cur_end = blk_e;

    for (;;) {
        const char *s = (const char *)e->data;
        RunSpan *runs = NULL;
        size_t n = 0;
        Buf concat; buf_init(&concat);
        collect_run_spans(s, blk_s, cur_end, &runs, &n, &concat);

        const char *hit = (cursor <= concat.len) ? strstr(concat.data + cursor, old_s) : NULL;
        if (!hit) {
            free_run_spans(runs, n);
            buf_free(&concat);
            break;
        }
        size_t m_start = (size_t)(hit - concat.data);
        size_t m_end = m_start + old_len;

        size_t first_r = n, last_r = 0;
        for (size_t i = 0; i < n; i++) {
            size_t rs = runs[i].concat_off;
            size_t re = rs + runs[i].text_len;
            if (re > m_start && rs < m_end) {
                if (first_r == n) first_r = i;
                last_r = i;
            }
        }
        if (first_r == n) {
            free_run_spans(runs, n);
            buf_free(&concat);
            break;
        }

        size_t size_before = e->size;
        if (!track_changes) {
            /* Splice right-to-left so earlier offsets stay valid */
            for (size_t idx = last_r + 1; idx-- > first_r; ) {
                RunSpan *r = &runs[idx];
                size_t rs = r->concat_off;
                size_t re = rs + r->text_len;
                Buf nt; buf_init(&nt);
                if (idx == first_r) {
                    if (m_start > rs) buf_append(&nt, r->text, m_start - rs);
                    buf_append(&nt, new_s, new_len);
                    if (idx == last_r && m_end < re)
                        buf_append(&nt, r->text + (m_end - rs), re - m_end);
                } else if (idx == last_r) {
                    if (m_end < re) buf_append(&nt, r->text + (m_end - rs), re - m_end);
                }
                Buf elem; buf_init(&elem);
                const char *cur = (const char *)e->data;
                emit_t_tag(&elem, cur + r->t_s, r->c_s - r->t_s, nt.data ? nt.data : "", nt.len);
                ooxml_splice_entry(e, r->t_s, r->t_e, elem.data, elem.len);
                buf_free(&elem);
                buf_free(&nt);
            }
        } else {
            /* Tracked changes: trim middle/last runs right-to-left, then replace first_r with prefix + <w:del> + <w:ins> + suffix */
            for (size_t idx = last_r + 1; idx-- > first_r + 1; ) {
                RunSpan *r = &runs[idx];
                size_t rs = r->concat_off;
                size_t re = rs + r->text_len;
                Buf nt; buf_init(&nt);
                if (idx == last_r && m_end < re)
                    buf_append(&nt, r->text + (m_end - rs), re - m_end);
                Buf elem; buf_init(&elem);
                const char *cur = (const char *)e->data;
                emit_t_tag(&elem, cur + r->t_s, r->c_s - r->t_s, nt.data ? nt.data : "", nt.len);
                ooxml_splice_entry(e, r->t_s, r->t_e, elem.data, elem.len);
                buf_free(&elem);
                buf_free(&nt);
            }
            RunSpan *fr = &runs[first_r];
            size_t rs = fr->concat_off, re = rs + fr->text_len;
            const char *cur = (const char *)e->data;
            Buf rep; buf_init(&rep);
            if (m_start > rs) {
                emit_run_with_rpr(&rep, cur, fr->rpr_s, fr->rpr_e, "w:t", fr->text, m_start - rs);
            }
            int id_del = rev_id++, id_ins = rev_id++;
            buf_printf(&rep, "<w:del w:id=\"%d\" w:author=\"", id_del);
            buf_xml_escape(&rep, author, strlen(author));
            buf_printf(&rep, "\" w:date=\"%s\">", date);
            emit_run_with_rpr(&rep, cur, fr->rpr_s, fr->rpr_e, "w:delText", old_s, old_len);
            buf_puts(&rep, "</w:del>");

            buf_printf(&rep, "<w:ins w:id=\"%d\" w:author=\"", id_ins);
            buf_xml_escape(&rep, author, strlen(author));
            buf_printf(&rep, "\" w:date=\"%s\">", date);
            emit_run_with_rpr(&rep, cur, fr->rpr_s, fr->rpr_e, "w:t", new_s, new_len);
            buf_puts(&rep, "</w:ins>");

            if (first_r == last_r && m_end < re) {
                emit_run_with_rpr(&rep, cur, fr->rpr_s, fr->rpr_e, "w:t",
                                  fr->text + (m_end - rs), re - m_end);
            }
            ooxml_splice_entry(e, fr->r_s, fr->r_e, rep.data, rep.len);
            buf_free(&rep);
        }

        cur_end = (size_t)((ssize_t)cur_end + ((ssize_t)e->size - (ssize_t)size_before));
        replaced++;
        cursor = m_start + new_len;
        free_run_spans(runs, n);
        buf_free(&concat);
        if (!replace_all) break;
    }

    if (replaced == 0) {
        snprintf(err, err_cap, "old substring not found in target block");
        return -1;
    }
    return 0;
}

/* Replace text inside a <w:p> preserving <w:p ...>, <w:pPr>, <w:footnoteRef/>, comment markers, and first <w:rPr>. */
static int replace_p_inner(Doc *d, ZipEntry *e, size_t ps, size_t pe, const char *new_text,
                           bool track_changes, const char *author, const char *date) {
    const char *s = (const char *)e->data;
    size_t pgt = xml_find_tag_end(s, pe, ps, NULL);
    if (pgt >= pe) return -1;

    char *old_text = NULL;
    size_t old_len = 0;
    if (track_changes) old_text = xml_extract_text(s, ps, pe, &old_len);

    Buf out; buf_init(&out);
    buf_append(&out, s + ps, pgt - ps + 1);

    size_t pprs, ppre;
    if (xml_find_first_elem(s, pgt + 1, pe, "w:pPr", &pprs, &ppre)) {
        buf_append(&out, s + pprs, ppre - pprs);
    }

    size_t crs, cre;
    if (xml_find_first_elem(s, pgt + 1, pe, "w:commentRangeStart", &crs, &cre)) {
        buf_append(&out, s + crs, cre - crs);
    }

    size_t first_rpr_s = 0, first_rpr_e = 0;
    size_t i = pgt + 1;
    Buf cmt_tail; buf_init(&cmt_tail);
    while (i < pe) {
        if (s[i] == '<' && i + 1 < pe && s[i + 1] != '/' && tag_name_eq(s, pe, i + 1, "w:r")) {
            size_t re = xml_find_elem_end(s, pe, i, "w:r");
            size_t dummy_s, dummy_e;
            if (xml_find_first_elem(s, i, re, "w:footnoteRef", &dummy_s, &dummy_e)) {
                buf_append(&out, s + i, re - i);
            } else if (xml_find_first_elem(s, i, re, "w:commentReference", &dummy_s, &dummy_e)) {
                buf_append(&cmt_tail, s + i, re - i);
            } else if (first_rpr_e == 0) {
                xml_find_first_elem(s, i, re, "w:rPr", &first_rpr_s, &first_rpr_e);
            }
            i = re;
            continue;
        }
        i++;
    }

    size_t tlen = strlen(new_text);
    if (!track_changes) {
        buf_puts(&out, "<w:r>");
        if (first_rpr_e > first_rpr_s) buf_append(&out, s + first_rpr_s, first_rpr_e - first_rpr_s);
        if (tlen > 0 && (new_text[0] == ' ' || new_text[tlen - 1] == ' '))
            buf_puts(&out, "<w:t xml:space=\"preserve\">");
        else
            buf_puts(&out, "<w:t>");
        buf_xml_escape(&out, new_text, tlen);
        buf_puts(&out, "</w:t></w:r>");
    } else {
        int rid = next_revision_id(d);
        if (old_len > 0) {
            buf_printf(&out, "<w:del w:id=\"%d\" w:author=\"", rid++);
            buf_xml_escape(&out, author, strlen(author));
            buf_printf(&out, "\" w:date=\"%s\">", date);
            emit_run_with_rpr(&out, s, first_rpr_s, first_rpr_e, "w:delText", old_text, old_len);
            buf_puts(&out, "</w:del>");
        }
        if (tlen > 0) {
            buf_printf(&out, "<w:ins w:id=\"%d\" w:author=\"", rid++);
            buf_xml_escape(&out, author, strlen(author));
            buf_printf(&out, "\" w:date=\"%s\">", date);
            emit_run_with_rpr(&out, s, first_rpr_s, first_rpr_e, "w:t", new_text, tlen);
            buf_puts(&out, "</w:ins>");
        }
    }

    if (xml_find_first_elem(s, pgt + 1, pe, "w:commentRangeEnd", &crs, &cre)) {
        buf_append(&out, s + crs, cre - crs);
    }
    if (cmt_tail.len > 0) buf_append(&out, cmt_tail.data, cmt_tail.len);
    buf_free(&cmt_tail);
    free(old_text);

    buf_puts(&out, "</w:p>");
    ooxml_splice_entry(e, ps, pe, out.data, out.len);
    buf_free(&out);
    return 0;
}

/* Tracked deletion of a <w:p>: marks pPr/rPr/del and wraps runs in <w:del><w:r><w:delText> */
static int tracked_delete_p(Doc *d, ZipEntry *e, size_t ps, size_t pe,
                            const char *author, const char *date) {
    const char *s = (const char *)e->data;
    size_t pgt = xml_find_tag_end(s, pe, ps, NULL);
    if (pgt >= pe) return -1;

    size_t old_len = 0;
    char *old_text = xml_extract_text(s, ps, pe, &old_len);
    int rid1 = next_revision_id(d);
    int rid2 = rid1 + 1;

    Buf out; buf_init(&out);
    buf_append(&out, s + ps, pgt - ps + 1);

    /* Inject <w:rPr><w:del .../></w:rPr> into <w:pPr> */
    size_t pprs, ppre;
    Buf pdel; buf_init(&pdel);
    buf_printf(&pdel, "<w:rPr><w:del w:id=\"%d\" w:author=\"", rid1);
    buf_xml_escape(&pdel, author, strlen(author));
    buf_printf(&pdel, "\" w:date=\"%s\"/></w:rPr>", date);

    if (xml_find_first_elem(s, pgt + 1, pe, "w:pPr", &pprs, &ppre)) {
        /* Insert before </w:pPr> */
        size_t close_ppr = ppre - 8; /* strlen("</w:pPr>") */
        buf_append(&out, s + pprs, close_ppr - pprs);
        buf_append(&out, pdel.data, pdel.len);
        buf_puts(&out, "</w:pPr>");
    } else {
        buf_puts(&out, "<w:pPr>");
        buf_append(&out, pdel.data, pdel.len);
        buf_puts(&out, "</w:pPr>");
    }
    buf_free(&pdel);

    size_t first_rpr_s = 0, first_rpr_e = 0;
    xml_find_first_elem(s, pgt + 1, pe, "w:rPr", &first_rpr_s, &first_rpr_e);

    if (old_len > 0) {
        buf_printf(&out, "<w:del w:id=\"%d\" w:author=\"", rid2);
        buf_xml_escape(&out, author, strlen(author));
        buf_printf(&out, "\" w:date=\"%s\">", date);
        emit_run_with_rpr(&out, s, first_rpr_s, first_rpr_e, "w:delText", old_text, old_len);
        buf_puts(&out, "</w:del>");
    }
    buf_puts(&out, "</w:p>");
    free(old_text);
    ooxml_splice_entry(e, ps, pe, out.data, out.len);
    buf_free(&out);
    return 0;
}

/* ---- Accept / Reject Tracked Changes ---- */
static void convert_deltext_to_t(Buf *out, const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        if (i + 10 <= len && memcmp(s + i, "<w:delText", 10) == 0 &&
            (s[i + 10] == '>' || s[i + 10] == ' ' || s[i + 10] == '/')) {
            buf_puts(out, "<w:t");
            i += 10;
        } else if (i + 12 <= len && memcmp(s + i, "</w:delText>", 12) == 0) {
            buf_puts(out, "</w:t>");
            i += 12;
        } else {
            buf_putc(out, s[i++]);
        }
    }
}

static int resolve_revisions_in_entry(ZipEntry *e, bool accept, const char *target_rev_id) {
    int count = 0;
    /* Pass 1: handle <w:ins> and <w:del> elements */
    size_t i = 0;
    while (i < e->size) {
        const char *s = (const char *)e->data;
        size_t len = e->size;
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, len, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < len && s[i + 1] != '/') {
            bool is_ins = tag_name_eq(s, len, i + 1, "w:ins");
            bool is_del = tag_name_eq(s, len, i + 1, "w:del");
            if (is_ins || is_del) {
                bool sc = false;
                size_t gt = xml_find_tag_end(s, len, i, &sc);
                char rid[32] = "";
                xml_get_attr(s + i, gt - i + 1, "w:id", rid, sizeof(rid));
                if (target_rev_id && target_rev_id[0] && strcmp(rid, target_rev_id) != 0) {
                    i = gt + 1;
                    continue;
                }
                size_t ee = sc ? gt + 1 : xml_find_elem_end(s, len, i, is_ins ? "w:ins" : "w:del");
                count++;
                if (sc) {
                    /* Self-closing marker (e.g. inside <w:pPr><w:rPr>): remove it */
                    ooxml_splice_entry(e, i, ee, "", 0);
                    continue;
                }
                size_t inner_s = gt + 1;
                size_t close_len = is_ins ? 8 : 8; /* strlen("</w:ins>") == strlen("</w:del>") == 8 */
                size_t inner_e = (ee >= inner_s + close_len) ? ee - close_len : inner_s;
                if ((accept && is_ins) || (!accept && is_del)) {
                    /* Unwrap inner content */
                    Buf rep; buf_init(&rep);
                    if (!accept && is_del)
                        convert_deltext_to_t(&rep, s + inner_s, inner_e - inner_s);
                    else
                        buf_append(&rep, s + inner_s, inner_e - inner_s);
                    ooxml_splice_entry(e, i, ee, rep.data ? rep.data : "", rep.len);
                    buf_free(&rep);
                    continue;
                } else {
                    /* Remove element completely */
                    ooxml_splice_entry(e, i, ee, "", 0);
                    continue;
                }
            }
        }
        size_t gt = xml_find_tag_end(s, len, i, NULL);
        i = gt < len ? gt + 1 : len;
    }
    return count;
}

/* ---- Sub-Range & Full-Paragraph Comment Anchoring ---- */
static int op_add_comment(Doc *d, Block *blk, const char *text, const char *author,
                          const char *date, const char *anchor_text,
                          char *err, size_t err_cap) {
    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml || strcmp(blk->entry, "word/document.xml") != 0) {
        snprintf(err, err_cap, "add_comment target must be a body block in word/document.xml");
        return -1;
    }

    int next_id = 0;
    ZipEntry *cmts = ooxml_find_entry(d, "word/comments.xml");
    if (cmts) {
        const char *cs = (const char *)cmts->data;
        size_t cl = cmts->size, ci = 0;
        while (ci < cl) {
            if (cs[ci] == '<' && ci + 1 < cl && cs[ci + 1] != '/' && tag_name_eq(cs, cl, ci + 1, "w:comment")) {
                size_t gt = xml_find_tag_end(cs, cl, ci, NULL);
                char cid[32] = "";
                if (xml_get_attr(cs + ci, gt - ci + 1, "w:id", cid, sizeof(cid))) {
                    int idv = atoi(cid);
                    if (idv >= next_id) next_id = idv + 1;
                }
                ci = gt + 1;
                continue;
            }
            ci++;
        }
    }

    char date_buf[40];
    if (!author || !author[0]) author = "docpatch";
    if (!date || !date[0]) { iso8601_utc_now(date_buf); date = date_buf; }
    char initials[4] = { (char)toupper((unsigned char)author[0]), '\0', '\0', '\0' };

    const char *ds = (const char *)doc_xml->data;
    size_t ps = blk->start, pe = blk->end;
    if (blk->type == BLK_CELL) {
        if (!xml_find_first_elem(ds, blk->start, blk->end, "w:p", &ps, &pe)) {
            snprintf(err, err_cap, "no <w:p> inside target cell");
            return -1;
        }
    }

    Buf end_mark; buf_init(&end_mark);
    buf_printf(&end_mark,
        "<w:commentRangeEnd w:id=\"%d\"/><w:r><w:rPr><w:rStyle w:val=\"CommentReference\"/></w:rPr>"
        "<w:commentReference w:id=\"%d\"/></w:r>", next_id, next_id);
    Buf start_mark; buf_init(&start_mark);
    buf_printf(&start_mark, "<w:commentRangeStart w:id=\"%d\"/>", next_id);

    if (anchor_text && anchor_text[0]) {
        /* Sub-range comment anchoring using cross-run mapper */
        RunSpan *runs = NULL;
        size_t n = 0;
        Buf concat; buf_init(&concat);
        collect_run_spans(ds, ps, pe, &runs, &n, &concat);
        const char *hit = strstr(concat.data, anchor_text);
        if (!hit) {
            free_run_spans(runs, n); buf_free(&concat);
            buf_free(&start_mark); buf_free(&end_mark);
            snprintf(err, err_cap, "anchor_text not found in target block");
            return -1;
        }
        size_t m_s = (size_t)(hit - concat.data);
        size_t m_e = m_s + strlen(anchor_text);
        size_t first_r = n, last_r = 0;
        for (size_t i = 0; i < n; i++) {
            size_t rs = runs[i].concat_off, re = rs + runs[i].text_len;
            if (re > m_s && rs < m_e) {
                if (first_r == n) first_r = i;
                last_r = i;
            }
        }
        if (first_r == last_r) {
            RunSpan *r = &runs[first_r];
            size_t rs = r->concat_off, re = rs + r->text_len;
            Buf rep; buf_init(&rep);
            if (m_s > rs) emit_run_with_rpr(&rep, ds, r->rpr_s, r->rpr_e, "w:t", r->text, m_s - rs);
            buf_append(&rep, start_mark.data, start_mark.len);
            emit_run_with_rpr(&rep, ds, r->rpr_s, r->rpr_e, "w:t", r->text + (m_s - rs), m_e - m_s);
            buf_append(&rep, end_mark.data, end_mark.len);
            if (m_e < re) emit_run_with_rpr(&rep, ds, r->rpr_s, r->rpr_e, "w:t", r->text + (m_e - rs), re - m_e);
            ooxml_splice_entry(doc_xml, r->r_s, r->r_e, rep.data, rep.len);
            buf_free(&rep);
        } else {
            /* Splice last_r first, then first_r */
            RunSpan *lr = &runs[last_r];
            size_t lrs = lr->concat_off, lre = lrs + lr->text_len;
            Buf lrep; buf_init(&lrep);
            emit_run_with_rpr(&lrep, ds, lr->rpr_s, lr->rpr_e, "w:t", lr->text, m_e - lrs);
            buf_append(&lrep, end_mark.data, end_mark.len);
            if (m_e < lre) emit_run_with_rpr(&lrep, ds, lr->rpr_s, lr->rpr_e, "w:t", lr->text + (m_e - lrs), lre - m_e);
            ooxml_splice_entry(doc_xml, lr->r_s, lr->r_e, lrep.data, lrep.len);
            buf_free(&lrep);

            const char *ds2 = (const char *)doc_xml->data;
            RunSpan *fr = &runs[first_r];
            size_t frs = fr->concat_off, fre = frs + fr->text_len;
            Buf frep; buf_init(&frep);
            if (m_s > frs) emit_run_with_rpr(&frep, ds2, fr->rpr_s, fr->rpr_e, "w:t", fr->text, m_s - frs);
            buf_append(&frep, start_mark.data, start_mark.len);
            emit_run_with_rpr(&frep, ds2, fr->rpr_s, fr->rpr_e, "w:t", fr->text + (m_s - frs), fre - m_s);
            ooxml_splice_entry(doc_xml, fr->r_s, fr->r_e, frep.data, frep.len);
            buf_free(&frep);
        }
        free_run_spans(runs, n);
        buf_free(&concat);
    } else {
        /* Full-paragraph comment anchor */
        size_t pgt = xml_find_tag_end(ds, pe, ps, NULL);
        size_t insert_start = pgt + 1;
        size_t pprs, ppre;
        if (xml_find_first_elem(ds, pgt + 1, pe, "w:pPr", &pprs, &ppre)) insert_start = ppre;
        size_t insert_end = pe - 6;
        if (insert_end < insert_start || memcmp(ds + insert_end, "</w:p>", 6) != 0) {
            buf_free(&start_mark); buf_free(&end_mark);
            snprintf(err, err_cap, "malformed </w:p> on comment target");
            return -1;
        }
        ooxml_splice_entry(doc_xml, insert_end, insert_end, end_mark.data, end_mark.len);
        ooxml_splice_entry(doc_xml, insert_start, insert_start, start_mark.data, start_mark.len);
    }
    buf_free(&start_mark);
    buf_free(&end_mark);

    /* Update/create word/comments.xml */
    Buf cel; buf_init(&cel);
    buf_printf(&cel, "<w:comment w:id=\"%d\" w:author=\"", next_id);
    buf_xml_escape(&cel, author, strlen(author));
    buf_puts(&cel, "\" w:date=\"");
    buf_xml_escape(&cel, date, strlen(date));
    buf_printf(&cel, "\" w:initials=\"%s\"><w:p><w:r><w:t>", initials);
    buf_xml_escape(&cel, text, strlen(text));
    buf_puts(&cel, "</w:t></w:r></w:p></w:comment>");

    if (cmts) {
        const char *close = strstr((const char *)cmts->data, "</w:comments>");
        if (!close) { buf_free(&cel); snprintf(err, err_cap, "malformed word/comments.xml"); return -1; }
        size_t off = (size_t)(close - (const char *)cmts->data);
        ooxml_splice_entry(cmts, off, off, cel.data, cel.len);
    } else {
        Buf full; buf_init(&full);
        buf_puts(&full, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                        "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">");
        buf_append(&full, cel.data, cel.len);
        buf_puts(&full, "</w:comments>");
        ooxml_add_entry(d, "word/comments.xml", full.data, full.len);
        buf_free(&full);
    }
    buf_free(&cel);

    /* Ensure [Content_Types].xml & word/_rels/document.xml.rels have comments wired */
    ZipEntry *ct = ooxml_find_entry(d, "[Content_Types].xml");
    if (ct && !strstr((const char *)ct->data, "/word/comments.xml")) {
        const char *close = strstr((const char *)ct->data, "</Types>");
        if (close) {
            size_t off = (size_t)(close - (const char *)ct->data);
            const char *ov = "<Override PartName=\"/word/comments.xml\" "
                             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml\"/>";
            ooxml_splice_entry(ct, off, off, ov, strlen(ov));
        }
    }
    ZipEntry *rels = ooxml_find_entry(d, "word/_rels/document.xml.rels");
    if (rels && !strstr((const char *)rels->data, "relationships/comments")) {
        int max_rid = 0;
        const char *p = (const char *)rels->data;
        while ((p = strstr(p, "Id=\"rId")) != NULL) {
            int num = atoi(p + 7);
            if (num > max_rid) max_rid = num;
            p += 7;
        }
        const char *close = strstr((const char *)rels->data, "</Relationships>");
        if (close) {
            size_t off = (size_t)(close - (const char *)rels->data);
            Buf rel; buf_init(&rel);
            buf_printf(&rel, "<Relationship Id=\"rId%d\" "
                             "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments\" "
                             "Target=\"comments.xml\"/>", max_rid + 1);
            ooxml_splice_entry(rels, off, off, rel.data, rel.len);
            buf_free(&rel);
        }
    }
    return next_id;
}

/* ---- Real Table Operations: add_row & delete_row ---- */
static int collect_table_rows(const char *s, size_t tbl_s, size_t tbl_e,
                              size_t *starts, size_t *ends, int max_rows) {
    int n = 0;
    size_t i = xml_find_tag_end(s, tbl_e, tbl_s, NULL) + 1;
    while (i < tbl_e && n < max_rows) {
        if (s[i] == '<' && i + 1 < tbl_e && s[i + 1] != '/' && tag_name_eq(s, tbl_e, i + 1, "w:tr")) {
            size_t re = xml_find_elem_end(s, tbl_e, i, "w:tr");
            starts[n] = i;
            ends[n] = re;
            n++;
            i = re;
            continue;
        }
        i++;
    }
    return n;
}

static int op_add_row(ZipEntry *e, Block *tbl, const JVal *cells, int row_index,
                      char *err, size_t err_cap) {
    if (tbl->type != BLK_TABLE) { snprintf(err, err_cap, "%s is not a table", tbl->id); return -1; }
    if (!cells || cells->type != J_ARR) { snprintf(err, err_cap, "add_row requires 'cells' array"); return -1; }

    const char *s = (const char *)e->data;
    size_t r_s[256], r_e[256];
    int nr = collect_table_rows(s, tbl->start, tbl->end, r_s, r_e, 256);
    if (nr == 0) { snprintf(err, err_cap, "table %s has no rows to clone", tbl->id); return -1; }

    int tpl_idx = (row_index >= 0 && row_index < nr) ? row_index : nr - 1;
    size_t insert_off = (row_index >= 0 && row_index < nr) ? r_e[row_index] : r_e[nr - 1];

    /* Build cloned <w:tr> from template row */
    size_t ts = r_s[tpl_idx], te = r_e[tpl_idx];
    Buf row; buf_init(&row);
    buf_puts(&row, "<w:tr>");
    size_t trps, trpe;
    if (xml_find_first_elem(s, ts, te, "w:trPr", &trps, &trpe)) {
        buf_append(&row, s + trps, trpe - trps);
    }

    size_t ci = xml_find_tag_end(s, te, ts, NULL) + 1;
    size_t col = 0;
    while (ci < te) {
        if (s[ci] == '<' && ci + 1 < te && s[ci + 1] != '/' && tag_name_eq(s, te, ci + 1, "w:tc")) {
            size_t ce = xml_find_elem_end(s, te, ci, "w:tc");
            buf_puts(&row, "<w:tc>");
            size_t tcps, tcpe;
            if (xml_find_first_elem(s, ci, ce, "w:tcPr", &tcps, &tcpe)) {
                buf_append(&row, s + tcps, tcpe - tcps);
            }
            buf_puts(&row, "<w:p>");
            size_t pps, ppe, rps, rpe;
            if (xml_find_first_elem(s, ci, ce, "w:pPr", &pps, &ppe)) {
                buf_append(&row, s + pps, ppe - pps);
            }
            buf_puts(&row, "<w:r>");
            if (xml_find_first_elem(s, ci, ce, "w:rPr", &rps, &rpe)) {
                buf_append(&row, s + rps, rpe - rps);
            }
            const char *txt = (col < cells->len && cells->items[col].type == J_STR)
                              ? cells->items[col].sval : "";
            buf_puts(&row, "<w:t>");
            buf_xml_escape(&row, txt, strlen(txt));
            buf_puts(&row, "</w:t></w:r></w:p></w:tc>");
            col++;
            ci = ce;
            continue;
        }
        ci++;
    }
    buf_puts(&row, "</w:tr>");
    ooxml_splice_entry(e, insert_off, insert_off, row.data, row.len);
    buf_free(&row);
    return 0;
}

static int op_delete_row(ZipEntry *e, Block *tbl, int row_index, char *err, size_t err_cap) {
    if (tbl->type != BLK_TABLE) { snprintf(err, err_cap, "%s is not a table", tbl->id); return -1; }
    const char *s = (const char *)e->data;
    size_t r_s[256], r_e[256];
    int nr = collect_table_rows(s, tbl->start, tbl->end, r_s, r_e, 256);
    if (row_index < 0 || row_index >= nr) {
        snprintf(err, err_cap, "row_index %d out of range (table has %d rows)", row_index, nr);
        return -1;
    }
    ooxml_splice_entry(e, r_s[row_index], r_e[row_index], "", 0);
    return 0;
}

/* ---- Atomic Section-Level Replacement ---- */
static int op_replace_section(Doc *d, const char *heading_id, const JVal *op,
                              char *err, size_t err_cap) {
    size_t sec_s = 0, sec_e = 0;
    if (doc_section_range(d, heading_id, &sec_s, &sec_e) != 0) {
        snprintf(err, err_cap, "section heading not found: %s", heading_id);
        return -1;
    }
    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml) { snprintf(err, err_cap, "missing word/document.xml"); return -1; }

    size_t span_s = d->blocks[sec_s].end;
    size_t span_e = span_s;
    if (sec_e > sec_s + 1) {
        /* Last top-level block in section */
        span_e = d->blocks[sec_e - 1].end;
        /* If last block is a cell or cell-para inside a table, take the table's end */
        for (size_t k = sec_s + 1; k < sec_e; k++) {
            if (d->blocks[k].end > span_e) span_e = d->blocks[k].end;
        }
    }

    Buf np; buf_init(&np);
    JVal *jparas = json_obj_get(op, "paragraphs");
    const char *text = json_obj_str(op, "text");
    if (jparas && jparas->type == J_ARR) {
        for (size_t k = 0; k < jparas->len; k++) {
            if (jparas->items[k].type != J_STR) continue;
            buf_puts(&np, "<w:p><w:r><w:t>");
            buf_xml_escape(&np, jparas->items[k].sval, jparas->items[k].slen);
            buf_puts(&np, "</w:t></w:r></w:p>");
        }
    } else if (text) {
        const char *p = text;
        while (*p) {
            const char *sep = strstr(p, "\n\n");
            size_t plen = sep ? (size_t)(sep - p) : strlen(p);
            if (plen > 0) {
                buf_puts(&np, "<w:p><w:r><w:t>");
                buf_xml_escape(&np, p, plen);
                buf_puts(&np, "</w:t></w:r></w:p>");
            }
            if (!sep) break;
            p = sep + 2;
        }
    } else {
        buf_free(&np);
        snprintf(err, err_cap, "replace_section requires 'paragraphs' array or 'text'");
        return -1;
    }

    ooxml_splice_entry(doc_xml, span_s, span_e, np.data ? np.data : "", np.len);
    buf_free(&np);

    /* Optional heading text update */
    const char *new_hdr = json_obj_str(op, "heading");
    if (new_hdr) {
        if (replace_p_inner(d, doc_xml, d->blocks[sec_s].start, d->blocks[sec_s].end,
                            new_hdr, false, NULL, NULL) != 0) {
            snprintf(err, err_cap, "failed updating section heading");
            return -1;
        }
    }
    return 0;
}

/* ---- Zero-Dep PNG & JPEG Dimension Parser + insert_image ---- */

static bool parse_image_dims(const uint8_t *buf, size_t len,
                             const char **out_ext, const char **out_mime,
                             uint32_t *out_w, uint32_t *out_h) {
    /* PNG: 8-byte signature + IHDR chunk (width @ 16..19, height @ 20..23) */
    if (len >= 24 &&
        buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G' &&
        buf[4] == 0x0D && buf[5] == 0x0A && buf[6] == 0x1A && buf[7] == 0x0A &&
        buf[12] == 'I' && buf[13] == 'H' && buf[14] == 'D' && buf[15] == 'R') {
        uint32_t w = ((uint32_t)buf[16] << 24) | ((uint32_t)buf[17] << 16) |
                     ((uint32_t)buf[18] << 8)  |  (uint32_t)buf[19];
        uint32_t h = ((uint32_t)buf[20] << 24) | ((uint32_t)buf[21] << 16) |
                     ((uint32_t)buf[22] << 8)  |  (uint32_t)buf[23];
        if (w == 0 || h == 0) return false;
        *out_ext = "png"; *out_mime = "image/png"; *out_w = w; *out_h = h;
        return true;
    }
    /* JPEG: SOI 0xFF 0xD8, scan markers to SOFn */
    if (len >= 4 && buf[0] == 0xFF && buf[1] == 0xD8) {
        size_t i = 2;
        while (i + 3 < len) {
            while (i < len && buf[i] != 0xFF) i++;
            while (i < len && buf[i] == 0xFF) i++;
            if (i >= len) break;
            uint8_t m = buf[i++];
            if (m == 0xD8 || m == 0xD9 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
            if (i + 1 >= len) break;
            uint16_t seglen = (uint16_t)(((uint16_t)buf[i] << 8) | buf[i + 1]);
            if (seglen < 2 || i + seglen > len) break;
            if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) ||
                (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
                if (seglen >= 7) {
                    uint32_t h = ((uint32_t)buf[i + 3] << 8) | buf[i + 4];
                    uint32_t w = ((uint32_t)buf[i + 5] << 8) | buf[i + 6];
                    if (w == 0 || h == 0) return false;
                    *out_ext = "jpg"; *out_mime = "image/jpeg"; *out_w = w; *out_h = h;
                    return true;
                }
                return false;
            }
            i += seglen;
        }
    }
    return false;
}

static int op_insert_image(Doc *d, Block *blk, const char *img_path,
                           double width_inches, const char *alt,
                           char *err, size_t err_cap) {
    if (strcmp(blk->entry, "word/document.xml") != 0) {
        snprintf(err, err_cap, "insert_image target must be a block in word/document.xml");
        return -1;
    }
    if (width_inches <= 0.0 || width_inches > 20.0) width_inches = 5.0;

    size_t img_len = 0;
    char *img_bytes = read_entire_file(img_path, &img_len);
    if (!img_bytes || img_len < 16) {
        free(img_bytes);
        snprintf(err, err_cap, "cannot read image file: %s", img_path);
        return -1;
    }

    const char *ext = NULL, *mime = NULL;
    uint32_t pw = 0, ph = 0;
    if (!parse_image_dims((const uint8_t *)img_bytes, img_len, &ext, &mime, &pw, &ph)) {
        free(img_bytes);
        snprintf(err, err_cap, "unsupported or invalid PNG/JPEG image: %s", img_path);
        return -1;
    }

    long long cx = (long long)(width_inches * 914400.0 + 0.5);
    long long cy = (long long)((double)cx * (double)ph / (double)pw + 0.5);
    if (cy < 1) cy = 1;

    /* Pick next unused word/media/imageN.* across all extensions (keeps imageN & docPr id unique) */
    int img_num = 1;
    char media_entry[96], rel_target[64], prefix[48];
    for (;;) {
        snprintf(prefix, sizeof(prefix), "word/media/image%d.", img_num);
        size_t plen = strlen(prefix);
        bool used = false;
        for (size_t i = 0; i < d->n_entries; i++) {
            if (strncmp(d->entries[i].name, prefix, plen) == 0) { used = true; break; }
        }
        if (!used) break;
        img_num++;
    }
    snprintf(media_entry, sizeof(media_entry), "word/media/image%d.%s", img_num, ext);
    snprintf(rel_target, sizeof(rel_target), "media/image%d.%s", img_num, ext);

    /* Save target insertion offset before ooxml_add_entry may realloc d->entries */
    size_t insert_at = blk->end;

    /* Add image bytes into ZIP */
    if (!ooxml_add_entry(d, media_entry, img_bytes, img_len)) {
        free(img_bytes);
        snprintf(err, err_cap, "failed adding image entry to archive");
        return -1;
    }
    free(img_bytes);

    /* Ensure [Content_Types].xml declares <Default Extension="..." ContentType="..."/> before Overrides */
    ZipEntry *ct = ooxml_find_entry(d, "[Content_Types].xml");
    if (ct && ct->data) {
        char needle[48];
        snprintf(needle, sizeof(needle), "Extension=\"%s\"", ext);
        if (!strstr((const char *)ct->data, needle)) {
            const char *ts = strstr((const char *)ct->data, "<Types");
            if (ts) {
                size_t toff = (size_t)(ts - (const char *)ct->data);
                size_t tgt = xml_find_tag_end((const char *)ct->data, ct->size, toff, NULL);
                if (tgt < ct->size) {
                    Buf def; buf_init(&def);
                    buf_printf(&def, "<Default Extension=\"%s\" ContentType=\"%s\"/>", ext, mime);
                    ooxml_splice_entry(ct, tgt + 1, tgt + 1, def.data, def.len);
                    buf_free(&def);
                }
            }
        }
    }

    /* Wire image relationship in word/_rels/document.xml.rels */
    ZipEntry *rels = ooxml_find_entry(d, "word/_rels/document.xml.rels");
    if (!rels || !rels->data) {
        snprintf(err, err_cap, "missing word/_rels/document.xml.rels");
        return -1;
    }
    int max_rid = 0;
    const char *rp = (const char *)rels->data;
    while ((rp = strstr(rp, "Id=\"rId")) != NULL) {
        int num = atoi(rp + 7);
        if (num > max_rid) max_rid = num;
        rp += 7;
    }
    int rid_num = max_rid + 1;
    const char *rclose = strstr((const char *)rels->data, "</Relationships>");
    if (!rclose) {
        snprintf(err, err_cap, "malformed word/_rels/document.xml.rels");
        return -1;
    }
    size_t roff = (size_t)(rclose - (const char *)rels->data);
    Buf rel; buf_init(&rel);
    buf_printf(&rel,
        "<Relationship Id=\"rId%d\" "
        "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" "
        "Target=\"%s\"/>", rid_num, rel_target);
    ooxml_splice_entry(rels, roff, roff, rel.data, rel.len);
    buf_free(&rel);

    /* Insert drawing paragraph into word/document.xml */
    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml || !doc_xml->data || insert_at > doc_xml->size) {
        snprintf(err, err_cap, "missing word/document.xml");
        return -1;
    }
    int docpr_id = 100 + img_num;
    const char *descr = (alt && alt[0]) ? alt : rel_target;

    Buf dp; buf_init(&dp);
    buf_puts(&dp,
        "<w:p><w:r><w:drawing>"
        "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">");
    buf_printf(&dp, "<wp:extent cx=\"%lld\" cy=\"%lld\"/>", cx, cy);
    buf_printf(&dp, "<wp:docPr id=\"%d\" name=\"Picture %d\" descr=\"", docpr_id, img_num);
    buf_xml_escape(&dp, descr, strlen(descr));
    buf_puts(&dp,
        "\"/><wp:cNvGraphicFramePr>"
        "<a:graphicFrameLocks xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" noChangeAspect=\"1\"/>"
        "</wp:cNvGraphicFramePr>"
        "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
        "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:nvPicPr>");
    buf_printf(&dp, "<pic:cNvPr id=\"%d\" name=\"image%d.%s\" descr=\"", docpr_id, img_num, ext);
    buf_xml_escape(&dp, descr, strlen(descr));
    buf_puts(&dp, "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill>");
    buf_printf(&dp,
        "<a:blip xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:embed=\"rId%d\"/>"
        "<a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
        "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%lld\" cy=\"%lld\"/></a:xfrm>"
        "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
        "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>",
        rid_num, cx, cy);

    ooxml_splice_entry(doc_xml, insert_at, insert_at, dp.data, dp.len);
    buf_free(&dp);
    return img_num;
}


/* ---- Rich Block Insertion: insert_table, insert_list, add_footnote ---- */

static size_t docx_body_end_insert_pos(const char *s, size_t len) {
    /* Insert before final <w:sectPr inside <w:body>, else before </w:body> */
    const char *body_close = strstr(s, "</w:body>");
    if (!body_close) return len;
    size_t bc_off = (size_t)(body_close - s);
    /* Scan backwards from </w:body> for a direct child <w:sectPr */
    const char *p = s;
    const char *last_sect = NULL;
    while ((p = strstr(p, "<w:sectPr")) != NULL && (size_t)(p - s) < bc_off) {
        char next = p[9];
        if (next == '>' || next == ' ' || next == '/' || next == '\t' || next == '\n') {
            last_sect = p;
        }
        p += 9;
    }
    if (last_sect) {
        /* Make sure last_sect is not inside a <w:pPr> */
        size_t loff = (size_t)(last_sect - s);
        size_t se = xml_find_elem_end(s, bc_off, loff, "w:sectPr");
        /* Only treat as body sectPr if nothing but whitespace lies between se and </w:body> */
        bool only_ws = true;
        for (size_t k = se; k < bc_off; k++) {
            if (!isspace((unsigned char)s[k])) { only_ws = false; break; }
        }
        if (only_ws) return loff;
    }
    return bc_off;
}

static void jval_to_cell_str(const JVal *v, Buf *out) {
    if (!v || v->type == J_NULL) return;
    if (v->type == J_STR) buf_append(out, v->sval, v->slen);
    else if (v->type == J_NUM) buf_printf(out, "%.15g", v->nval);
    else if (v->type == J_BOOL) buf_puts(out, v->bval ? "true" : "false");
}

static int op_insert_table(Doc *d, size_t insert_at, const JVal *rows, bool has_header,
                           char *err, size_t err_cap) {
    if (!rows || rows->type != J_ARR || rows->len == 0) {
        snprintf(err, err_cap, "insert_table requires non-empty 'rows' array");
        return -1;
    }
    size_t n_cols = 0;
    for (size_t r = 0; r < rows->len; r++) {
        if (rows->items[r].type != J_ARR) {
            snprintf(err, err_cap, "insert_table row %zu must be an array", r);
            return -1;
        }
        if (rows->items[r].len > n_cols) n_cols = rows->items[r].len;
    }
    if (n_cols == 0) {
        snprintf(err, err_cap, "insert_table rows must contain at least one column");
        return -1;
    }

    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml || !doc_xml->data || insert_at > doc_xml->size) {
        snprintf(err, err_cap, "missing word/document.xml");
        return -1;
    }

    int col_w = (int)(9360 / n_cols);
    if (col_w < 360) col_w = 360;

    Buf tbl; buf_init(&tbl);
    buf_puts(&tbl,
        "<w:tbl><w:tblPr>"
        "<w:tblW w:w=\"9360\" w:type=\"dxa\"/>"
        "<w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "<w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
        "</w:tblBorders>"
        "<w:tblCellMar>"
        "<w:top w:w=\"80\" w:type=\"dxa\"/><w:left w:w=\"120\" w:type=\"dxa\"/>"
        "<w:bottom w:w=\"80\" w:type=\"dxa\"/><w:right w:w=\"120\" w:type=\"dxa\"/>"
        "</w:tblCellMar></w:tblPr><w:tblGrid>");
    for (size_t c = 0; c < n_cols; c++) {
        buf_printf(&tbl, "<w:gridCol w:w=\"%d\"/>", col_w);
    }
    buf_puts(&tbl, "</w:tblGrid>");

    for (size_t r = 0; r < rows->len; r++) {
        const JVal *row = &rows->items[r];
        bool is_hdr = (r == 0 && has_header);
        buf_puts(&tbl, "<w:tr>");
        if (is_hdr) buf_puts(&tbl, "<w:trPr><w:tblHeader/></w:trPr>");
        for (size_t c = 0; c < n_cols; c++) {
            buf_printf(&tbl, "<w:tc><w:tcPr><w:tcW w:w=\"%d\" w:type=\"dxa\"/>", col_w);
            if (is_hdr) buf_puts(&tbl, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"E8EEF5\"/>");
            buf_puts(&tbl, "</w:tcPr><w:p><w:r>");
            if (is_hdr) buf_puts(&tbl, "<w:rPr><w:b/></w:rPr>");
            buf_puts(&tbl, "<w:t xml:space=\"preserve\">");
            if (c < row->len) {
                Buf cs; buf_init(&cs);
                jval_to_cell_str(&row->items[c], &cs);
                if (cs.len > 0) buf_xml_escape(&tbl, cs.data, cs.len);
                buf_free(&cs);
            }
            buf_puts(&tbl, "</w:t></w:r></w:p></w:tc>");
        }
        buf_puts(&tbl, "</w:tr>");
    }
    buf_puts(&tbl, "</w:tbl>");

    ooxml_splice_entry(doc_xml, insert_at, insert_at, tbl.data, tbl.len);
    buf_free(&tbl);
    return 0;
}

static int op_insert_list(Doc *d, size_t insert_at, const JVal *items, bool ordered,
                          char *err, size_t err_cap) {
    if (!items || items->type != J_ARR || items->len == 0) {
        snprintf(err, err_cap, "insert_list requires non-empty 'items' array");
        return -1;
    }

    int num_id = 1;
    int abs_id = 0;
    ZipEntry *num_xml = ooxml_find_entry(d, "word/numbering.xml");
    if (num_xml && num_xml->data) {
        int max_abs = -1, max_num = 0;
        const char *p = (const char *)num_xml->data;
        while ((p = strstr(p, "w:abstractNumId=\"")) != NULL) {
            int v = atoi(p + 17);
            if (v > max_abs) max_abs = v;
            p += 17;
        }
        p = (const char *)num_xml->data;
        while ((p = strstr(p, "w:numId=\"")) != NULL) {
            int v = atoi(p + 9);
            if (v > max_num) max_num = v;
            p += 9;
        }
        abs_id = max_abs + 1;
        num_id = max_num + 1;

        Buf abs_el; buf_init(&abs_el);
        if (ordered) {
            buf_printf(&abs_el,
                "<w:abstractNum w:abstractNumId=\"%d\">"
                "<w:multiLevelType w:val=\"hybridMultilevel\"/>"
                "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
                "<w:lvlText w:val=\"%%1.\"/><w:lvlJc w:val=\"left\"/>"
                "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
                "</w:abstractNum>", abs_id);
        } else {
            buf_printf(&abs_el,
                "<w:abstractNum w:abstractNumId=\"%d\">"
                "<w:multiLevelType w:val=\"hybridMultilevel\"/>"
                "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/>"
                "<w:lvlText w:val=\"\xE2\x80\xA2\"/><w:lvlJc w:val=\"left\"/>"
                "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
                "</w:abstractNum>", abs_id);
        }
        Buf num_el; buf_init(&num_el);
        buf_printf(&num_el,
            "<w:num w:numId=\"%d\"><w:abstractNumId w:val=\"%d\"/></w:num>",
            num_id, abs_id);

        const char *first_num = strstr((const char *)num_xml->data, "<w:num ");
        const char *close_tag = strstr((const char *)num_xml->data, "</w:numbering>");
        if (!close_tag) {
            buf_free(&abs_el); buf_free(&num_el);
            snprintf(err, err_cap, "malformed word/numbering.xml");
            return -1;
        }
        /* Insert <w:num> before </w:numbering> first (higher offset), then <w:abstractNum> before first <w:num */
        size_t close_off = (size_t)(close_tag - (const char *)num_xml->data);
        size_t abs_off = first_num ? (size_t)(first_num - (const char *)num_xml->data) : close_off;
        ooxml_splice_entry(num_xml, close_off, close_off, num_el.data, num_el.len);
        ooxml_splice_entry(num_xml, abs_off, abs_off, abs_el.data, abs_el.len);
        buf_free(&abs_el);
        buf_free(&num_el);
    } else {
        Buf full; buf_init(&full);
        buf_puts(&full,
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">");
        if (ordered) {
            buf_puts(&full,
                "<w:abstractNum w:abstractNumId=\"0\">"
                "<w:multiLevelType w:val=\"hybridMultilevel\"/>"
                "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/>"
                "<w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/>"
                "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
                "</w:abstractNum>");
        } else {
            buf_puts(&full,
                "<w:abstractNum w:abstractNumId=\"0\">"
                "<w:multiLevelType w:val=\"hybridMultilevel\"/>"
                "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/>"
                "<w:lvlText w:val=\"\xE2\x80\xA2\"/><w:lvlJc w:val=\"left\"/>"
                "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
                "</w:abstractNum>");
        }
        buf_puts(&full,
            "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"
            "</w:numbering>");
        ooxml_add_entry(d, "word/numbering.xml", full.data, full.len);
        buf_free(&full);
    }

    /* Wire [Content_Types].xml & word/_rels/document.xml.rels if missing */
    ZipEntry *ct = ooxml_find_entry(d, "[Content_Types].xml");
    if (ct && !strstr((const char *)ct->data, "/word/numbering.xml")) {
        const char *close = strstr((const char *)ct->data, "</Types>");
        if (close) {
            size_t off = (size_t)(close - (const char *)ct->data);
            const char *ov = "<Override PartName=\"/word/numbering.xml\" "
                             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>";
            ooxml_splice_entry(ct, off, off, ov, strlen(ov));
        }
    }
    ZipEntry *rels = ooxml_find_entry(d, "word/_rels/document.xml.rels");
    if (rels && !strstr((const char *)rels->data, "relationships/numbering")) {
        int max_rid = 0;
        const char *p = (const char *)rels->data;
        while ((p = strstr(p, "Id=\"rId")) != NULL) {
            int num = atoi(p + 7);
            if (num > max_rid) max_rid = num;
            p += 7;
        }
        const char *close = strstr((const char *)rels->data, "</Relationships>");
        if (close) {
            size_t off = (size_t)(close - (const char *)rels->data);
            Buf rel; buf_init(&rel);
            buf_printf(&rel,
                "<Relationship Id=\"rId%d\" "
                "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" "
                "Target=\"numbering.xml\"/>", max_rid + 1);
            ooxml_splice_entry(rels, off, off, rel.data, rel.len);
            buf_free(&rel);
        }
    }

    ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
    if (!doc_xml || !doc_xml->data || insert_at > doc_xml->size) {
        snprintf(err, err_cap, "missing word/document.xml");
        return -1;
    }

    Buf lp; buf_init(&lp);
    for (size_t i = 0; i < items->len; i++) {
        Buf txt; buf_init(&txt);
        jval_to_cell_str(&items->items[i], &txt);
        buf_printf(&lp,
            "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"%d\"/></w:numPr></w:pPr>"
            "<w:r><w:t xml:space=\"preserve\">", num_id);
        if (txt.len > 0) buf_xml_escape(&lp, txt.data, txt.len);
        buf_puts(&lp, "</w:t></w:r></w:p>");
        buf_free(&txt);
    }

    ooxml_splice_entry(doc_xml, insert_at, insert_at, lp.data, lp.len);
    buf_free(&lp);
    return num_id;
}

static int op_add_footnote(Doc *d, Block *blk, const char *text, const char *anchor_text,
                           char *err, size_t err_cap) {
    if (!text || !text[0]) {
        snprintf(err, err_cap, "add_footnote requires non-empty 'text'");
        return -1;
    }
    ZipEntry *doc_xml = ooxml_find_entry(d, blk->entry);
    if (!doc_xml || !doc_xml->data) {
        snprintf(err, err_cap, "entry not found: %s", blk->entry);
        return -1;
    }

    int next_id = 1;
    ZipEntry *fns = ooxml_find_entry(d, "word/footnotes.xml");
    if (fns && fns->data) {
        const char *p = (const char *)fns->data;
        while ((p = strstr(p, "<w:footnote ")) != NULL) {
            const char *gt = strchr(p, '>');
            if (!gt) break;
            char idbuf[32];
            if (xml_get_attr(p, (size_t)(gt - p + 1), "w:id", idbuf, sizeof(idbuf))) {
                int id = atoi(idbuf);
                if (id >= next_id) next_id = id + 1;
            }
            p = gt + 1;
        }
    }

    const char *ds = (const char *)doc_xml->data;
    size_t ps = blk->start, pe = blk->end;
    if (blk->type == BLK_CELL) {
        if (!xml_find_first_elem(ds, blk->start, blk->end, "w:p", &ps, &pe)) {
            snprintf(err, err_cap, "no <w:p> inside target cell");
            return -1;
        }
    }

    Buf fn_ref; buf_init(&fn_ref);
    buf_printf(&fn_ref,
        "<w:r><w:rPr><w:rStyle w:val=\"FootnoteReference\"/><w:vertAlign w:val=\"superscript\"/></w:rPr>"
        "<w:footnoteReference w:id=\"%d\"/></w:r>", next_id);

    if (anchor_text && anchor_text[0]) {
        RunSpan *runs = NULL;
        size_t n = 0;
        Buf concat; buf_init(&concat);
        collect_run_spans(ds, ps, pe, &runs, &n, &concat);
        const char *hit = concat.data ? strstr(concat.data, anchor_text) : NULL;
        if (!hit) {
            free_run_spans(runs, n); buf_free(&concat); buf_free(&fn_ref);
            snprintf(err, err_cap, "anchor_text not found in target block");
            return -1;
        }
        size_t m_e = (size_t)(hit - concat.data) + strlen(anchor_text);
        size_t target_r = n;
        for (size_t i = 0; i < n; i++) {
            size_t rs = runs[i].concat_off, re = rs + runs[i].text_len;
            if (m_e > rs && m_e <= re) { target_r = i; break; }
        }
        if (target_r == n) {
            free_run_spans(runs, n); buf_free(&concat); buf_free(&fn_ref);
            snprintf(err, err_cap, "failed locating anchor run for footnote");
            return -1;
        }
        RunSpan *r = &runs[target_r];
        size_t rs = r->concat_off, re = rs + r->text_len;
        Buf rep; buf_init(&rep);
        emit_run_with_rpr(&rep, ds, r->rpr_s, r->rpr_e, "w:t", r->text, m_e - rs);
        buf_append(&rep, fn_ref.data, fn_ref.len);
        if (m_e < re) emit_run_with_rpr(&rep, ds, r->rpr_s, r->rpr_e, "w:t", r->text + (m_e - rs), re - m_e);
        ooxml_splice_entry(doc_xml, r->r_s, r->r_e, rep.data, rep.len);
        buf_free(&rep);
        free_run_spans(runs, n);
        buf_free(&concat);
    } else {
        size_t insert_end = pe - 6;
        if (pe < 6 || memcmp(ds + insert_end, "</w:p>", 6) != 0) {
            buf_free(&fn_ref);
            snprintf(err, err_cap, "malformed </w:p> on footnote target");
            return -1;
        }
        ooxml_splice_entry(doc_xml, insert_end, insert_end, fn_ref.data, fn_ref.len);
    }
    buf_free(&fn_ref);

    Buf fnel; buf_init(&fnel);
    buf_printf(&fnel,
        "<w:footnote w:id=\"%d\"><w:p>"
        "<w:r><w:rPr><w:vertAlign w:val=\"superscript\"/></w:rPr><w:footnoteRef/></w:r>"
        "<w:r><w:t xml:space=\"preserve\"> ", next_id);
    buf_xml_escape(&fnel, text, strlen(text));
    buf_puts(&fnel, "</w:t></w:r></w:p></w:footnote>");

    fns = ooxml_find_entry(d, "word/footnotes.xml");
    if (fns && fns->data) {
        const char *close = strstr((const char *)fns->data, "</w:footnotes>");
        if (!close) { buf_free(&fnel); snprintf(err, err_cap, "malformed word/footnotes.xml"); return -1; }
        size_t off = (size_t)(close - (const char *)fns->data);
        ooxml_splice_entry(fns, off, off, fnel.data, fnel.len);
    } else {
        Buf full; buf_init(&full);
        buf_puts(&full,
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
            "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
            "<w:footnote w:type=\"continuationSeparator\" w:id=\"0\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:footnote>");
        buf_append(&full, fnel.data, fnel.len);
        buf_puts(&full, "</w:footnotes>");
        ooxml_add_entry(d, "word/footnotes.xml", full.data, full.len);
        buf_free(&full);
    }
    buf_free(&fnel);

    ZipEntry *ct = ooxml_find_entry(d, "[Content_Types].xml");
    if (ct && !strstr((const char *)ct->data, "/word/footnotes.xml")) {
        const char *close = strstr((const char *)ct->data, "</Types>");
        if (close) {
            size_t off = (size_t)(close - (const char *)ct->data);
            const char *ov = "<Override PartName=\"/word/footnotes.xml\" "
                             "ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml\"/>";
            ooxml_splice_entry(ct, off, off, ov, strlen(ov));
        }
    }
    ZipEntry *rels = ooxml_find_entry(d, "word/_rels/document.xml.rels");
    if (rels && !strstr((const char *)rels->data, "relationships/footnotes")) {
        int max_rid = 0;
        const char *p = (const char *)rels->data;
        while ((p = strstr(p, "Id=\"rId")) != NULL) {
            int num = atoi(p + 7);
            if (num > max_rid) max_rid = num;
            p += 7;
        }
        const char *close = strstr((const char *)rels->data, "</Relationships>");
        if (close) {
            size_t off = (size_t)(close - (const char *)rels->data);
            Buf rel; buf_init(&rel);
            buf_printf(&rel,
                "<Relationship Id=\"rId%d\" "
                "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes\" "
                "Target=\"footnotes.xml\"/>", max_rid + 1);
            ooxml_splice_entry(rels, off, off, rel.data, rel.len);
            buf_free(&rel);
        }
    }
    return next_id;
}

/* ---- Main DOCX Op Dispatcher ---- */
int docx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
                  char *err, size_t err_cap) {
    const char *kind = json_obj_str(op, "op");
    if (!kind) { snprintf(err, err_cap, "patch op missing 'op'"); return -1; }

    /* Document-wide ops that don't require a block id */
    if (strcmp(kind, "accept_changes") == 0 || strcmp(kind, "reject_changes") == 0) {
        bool accept = (strcmp(kind, "accept_changes") == 0);
        const char *rev_id = json_obj_str(op, "revision_id");
        int total = 0;
        for (size_t i = 0; i < d->n_entries; i++) {
            const char *n = d->entries[i].name;
            if (strcmp(n, "word/document.xml") == 0 ||
                strncmp(n, "word/header", 11) == 0 ||
                strncmp(n, "word/footer", 11) == 0 ||
                strcmp(n, "word/footnotes.xml") == 0) {
                total += resolve_revisions_in_entry(&d->entries[i], accept, rev_id);
            }
        }
        if (docx_reindex(d, err, err_cap) != 0) return -1;
        buf_puts(diff_out, "{\"op\":"); buf_json_cstr(diff_out, kind);
        buf_printf(diff_out, ",\"resolved\":%d,\"remaining_revisions\":%zu}", total, d->n_revisions);
        return 0;
    }

    if (strcmp(kind, "insert_table") == 0 || strcmp(kind, "insert_list") == 0) {
        const char *id = json_obj_str(op, "id");
        if (!id) id = json_obj_str(op, "after_id");
        const char *exp_hash = json_obj_str(op, "expected_hash");
        ZipEntry *doc_xml = ooxml_find_entry(d, "word/document.xml");
        if (!doc_xml || !doc_xml->data) { snprintf(err, err_cap, "missing word/document.xml"); return -1; }
        size_t insert_at = 0;
        char target_id[48] = "end";
        if (id && id[0] && strcmp(id, "end") != 0) {
            Block *blk = doc_find_block(d, id);
            if (!blk) { snprintf(err, err_cap, "block not found: %s", id); return -1; }
            if (exp_hash && exp_hash[0] && strcmp(blk->hash, exp_hash) != 0) {
                snprintf(err, err_cap, "hash conflict on %s: expected %s, actual %s", id, exp_hash, blk->hash);
                return -1;
            }
            if (strcmp(blk->entry, "word/document.xml") != 0) {
                snprintf(err, err_cap, "%s target must be in word/document.xml", kind);
                return -1;
            }
            insert_at = blk->end;
            snprintf(target_id, sizeof(target_id), "%s", blk->id);
        } else {
            insert_at = docx_body_end_insert_pos((const char *)doc_xml->data, doc_xml->size);
        }
        int prev_tables = 0;
        for (size_t i = 0; i < d->n_blocks; i++) {
            if (d->blocks[i].type == BLK_TABLE) prev_tables++;
        }
        if (strcmp(kind, "insert_table") == 0) {
            JVal *rows = json_obj_get(op, "rows");
            bool hdr = json_obj_bool(op, "header", true);
            if (op_insert_table(d, insert_at, rows, hdr, err, err_cap) != 0) return -1;
            if (docx_reindex(d, err, err_cap) != 0) return -1;
            buf_puts(diff_out, "{\"op\":\"insert_table\",\"id\":");
            buf_json_cstr(diff_out, target_id);
            buf_printf(diff_out, ",\"created_id\":\"t%d\",\"rows\":%zu}", prev_tables + 1, rows->len);
            return 0;
        } else {
            JVal *items = json_obj_get(op, "items");
            bool ordered = json_obj_bool(op, "ordered", false);
            int nid = op_insert_list(d, insert_at, items, ordered, err, err_cap);
            if (nid < 0) return -1;
            if (docx_reindex(d, err, err_cap) != 0) return -1;
            buf_puts(diff_out, "{\"op\":\"insert_list\",\"id\":");
            buf_json_cstr(diff_out, target_id);
            buf_printf(diff_out, ",\"num_id\":%d,\"ordered\":%s,\"items\":%zu}",
                       nid, ordered ? "true" : "false", items->len);
            return 0;
        }
    }

    const char *id = json_obj_str(op, "id");
    if (!id && strcmp(kind, "insert_image") == 0) id = json_obj_str(op, "after_id");
    const char *exp_hash = json_obj_str(op, "expected_hash");
    if (!id) { snprintf(err, err_cap, "patch op '%s' missing 'id'", kind); return -1; }

    Block *blk = doc_find_block(d, id);
    if (!blk) { snprintf(err, err_cap, "block not found: %s", id); return -1; }
    if (exp_hash && exp_hash[0] && strcmp(blk->hash, exp_hash) != 0) {
        snprintf(err, err_cap, "hash conflict on %s: expected %s, actual %s", id, exp_hash, blk->hash);
        return -1;
    }

    ZipEntry *e = ooxml_find_entry(d, blk->entry);
    if (!e) { snprintf(err, err_cap, "entry not found: %s", blk->entry); return -1; }

    bool tc = false;
    const char *author = NULL;
    char date_buf[40] = "";
    resolve_rev_meta(opts, op, &tc, &author, date_buf);

    char *before_text = dh_strdup(blk->text);
    char  before_hash[13]; memcpy(before_hash, blk->hash, 13);
    char  target_id[48]; snprintf(target_id, sizeof(target_id), "%s", blk->id);
    char  result_id[48]; snprintf(result_id, sizeof(result_id), "%s", blk->id);

    if (strcmp(kind, "replace_text") == 0) {
        const char *old_s = json_obj_str(op, "old");
        const char *new_s = json_obj_str(op, "new");
        bool rep_all = json_obj_bool(op, "replace_all", false);
        if (!old_s || !new_s) { free(before_text); snprintf(err, err_cap, "replace_text requires 'old' and 'new'"); return -1; }
        if (op_replace_text(d, e, blk->start, blk->end, old_s, new_s, rep_all, tc, author, date_buf, err, err_cap) != 0) {
            free(before_text); return -1;
        }
    } else if (strcmp(kind, "replace_block") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "replace_block requires 'text'"); return -1; }
        size_t ps = blk->start, pe = blk->end;
        if (blk->type != BLK_PARA && blk->type != BLK_HEADING && blk->type != BLK_HEADER && blk->type != BLK_FOOTER) {
            if (!xml_find_first_elem((const char *)e->data, blk->start, blk->end, "w:p", &ps, &pe)) {
                free(before_text); snprintf(err, err_cap, "no <w:p> inside %s", id); return -1;
            }
        }
        if (replace_p_inner(d, e, ps, pe, text, tc, author, date_buf) != 0) {
            free(before_text); snprintf(err, err_cap, "failed replacing block %s", id); return -1;
        }
    } else if (strcmp(kind, "set_cell") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "set_cell requires 'text'"); return -1; }
        if (blk->type != BLK_CELL) { free(before_text); snprintf(err, err_cap, "%s is not a table cell", id); return -1; }
        size_t ps, pe;
        if (!xml_find_first_elem((const char *)e->data, blk->start, blk->end, "w:p", &ps, &pe)) {
            free(before_text); snprintf(err, err_cap, "no <w:p> inside cell %s", id); return -1;
        }
        if (replace_p_inner(d, e, ps, pe, text, tc, author, date_buf) != 0) {
            free(before_text); snprintf(err, err_cap, "failed updating cell %s", id); return -1;
        }
    } else if (strcmp(kind, "edit_part") == 0) {
        const char *old_s = json_obj_str(op, "old");
        const char *new_s = json_obj_str(op, "new");
        const char *text = json_obj_str(op, "text");
        bool rep_all = json_obj_bool(op, "replace_all", false);
        if (old_s && new_s) {
            if (op_replace_text(d, e, blk->start, blk->end, old_s, new_s, rep_all, tc, author, date_buf, err, err_cap) != 0) {
                free(before_text); return -1;
            }
        } else if (text) {
            size_t ps = blk->start, pe = blk->end;
            if (blk->type == BLK_FOOTNOTE || blk->type == BLK_COMMENT) {
                if (!xml_find_first_elem((const char *)e->data, blk->start, blk->end, "w:p", &ps, &pe)) {
                    free(before_text); snprintf(err, err_cap, "no <w:p> inside part %s", id); return -1;
                }
            }
            if (replace_p_inner(d, e, ps, pe, text, tc, author, date_buf) != 0) {
                free(before_text); snprintf(err, err_cap, "failed editing part %s", id); return -1;
            }
        } else {
            free(before_text); snprintf(err, err_cap, "edit_part requires 'text' or ('old' and 'new')"); return -1;
        }
    } else if (strcmp(kind, "insert_after") == 0) {
        const char *text = json_obj_str(op, "text");
        const char *style = json_obj_str(op, "style");
        if (!text) { free(before_text); snprintf(err, err_cap, "insert_after requires 'text'"); return -1; }
        Buf np; buf_init(&np);
        buf_puts(&np, "<w:p>");
        if (tc) {
            int rid1 = next_revision_id(d), rid2 = rid1 + 1;
            buf_puts(&np, "<w:pPr>");
            if (style && style[0]) {
                buf_puts(&np, "<w:pStyle w:val=\"");
                buf_xml_escape(&np, style, strlen(style));
                buf_puts(&np, "\"/>");
            }
            buf_printf(&np, "<w:rPr><w:ins w:id=\"%d\" w:author=\"", rid1);
            buf_xml_escape(&np, author, strlen(author));
            buf_printf(&np, "\" w:date=\"%s\"/></w:rPr></w:pPr>", date_buf);
            buf_printf(&np, "<w:ins w:id=\"%d\" w:author=\"", rid2);
            buf_xml_escape(&np, author, strlen(author));
            buf_printf(&np, "\" w:date=\"%s\"><w:r><w:t xml:space=\"preserve\">", date_buf);
            buf_xml_escape(&np, text, strlen(text));
            buf_puts(&np, "</w:t></w:r></w:ins></w:p>");
        } else {
            if (style && style[0]) {
                buf_puts(&np, "<w:pPr><w:pStyle w:val=\"");
                buf_xml_escape(&np, style, strlen(style));
                buf_puts(&np, "\"/></w:pPr>");
            } else if (blk->type == BLK_PARA) {
                size_t pprs, ppre;
                if (xml_find_first_elem((const char *)e->data, blk->start, blk->end, "w:pPr", &pprs, &ppre)) {
                    buf_append(&np, (const char *)e->data + pprs, ppre - pprs);
                }
            }
            buf_puts(&np, "<w:r><w:t>");
            buf_xml_escape(&np, text, strlen(text));
            buf_puts(&np, "</w:t></w:r></w:p>");
        }
        ooxml_splice_entry(e, blk->end, blk->end, np.data, np.len);
        buf_free(&np);
    } else if (strcmp(kind, "delete") == 0) {
        if (tc) {
            if (tracked_delete_p(d, e, blk->start, blk->end, author, date_buf) != 0) {
                free(before_text); snprintf(err, err_cap, "failed tracked delete on %s", id); return -1;
            }
        } else {
            ooxml_splice_entry(e, blk->start, blk->end, "", 0);
        }
    } else if (strcmp(kind, "add_comment") == 0) {
        const char *text = json_obj_str(op, "text");
        const char *anchor = json_obj_str(op, "anchor_text");
        if (!text) { free(before_text); snprintf(err, err_cap, "add_comment requires 'text'"); return -1; }
        int cid = op_add_comment(d, blk, text, author, date_buf, anchor, err, err_cap);
        if (cid < 0) { free(before_text); return -1; }
        snprintf(result_id, sizeof(result_id), "cmt_%d", cid);
    } else if (strcmp(kind, "add_row") == 0) {
        JVal *cells = json_obj_get(op, "cells");
        int ridx = json_obj_int(op, "row_index", -1);
        if (op_add_row(e, blk, cells, ridx, err, err_cap) != 0) { free(before_text); return -1; }
    } else if (strcmp(kind, "delete_row") == 0) {
        int ridx = json_obj_int(op, "row_index", -1);
        if (op_delete_row(e, blk, ridx, err, err_cap) != 0) { free(before_text); return -1; }
    } else if (strcmp(kind, "replace_section") == 0) {
        if (op_replace_section(d, target_id, op, err, err_cap) != 0) { free(before_text); return -1; }
    } else if (strcmp(kind, "add_footnote") == 0) {
        const char *text = json_obj_str(op, "text");
        const char *anchor = json_obj_str(op, "anchor_text");
        int fid = op_add_footnote(d, blk, text, anchor, err, err_cap);
        if (fid < 0) { free(before_text); return -1; }
        snprintf(result_id, sizeof(result_id), "fn_%d", fid);
    } else if (strcmp(kind, "insert_image") == 0) {
        const char *img_path = json_obj_str(op, "path");
        double width_in = json_obj_double(op, "width_inches", 5.0);
        const char *alt = json_obj_str(op, "alt");
        if (!img_path || !img_path[0]) {
            free(before_text);
            snprintf(err, err_cap, "insert_image requires 'path'");
            return -1;
        }
        int inum = op_insert_image(d, blk, img_path, width_in, alt, err, err_cap);
        if (inum < 0) { free(before_text); return -1; }
        snprintf(result_id, sizeof(result_id), "img_%d", inum);
    } else {
        free(before_text);
        snprintf(err, err_cap, "unknown op: %s", kind);
        return -1;
    }

    if (docx_reindex(d, err, err_cap) != 0) { free(before_text); return -1; }

    Block *after = doc_find_block(d, result_id);
    buf_puts(diff_out, "{\"op\":"); buf_json_cstr(diff_out, kind);
    buf_puts(diff_out, ",\"id\":"); buf_json_cstr(diff_out, target_id);
    if (strcmp(result_id, target_id) != 0) {
        buf_puts(diff_out, ",\"created_id\":"); buf_json_cstr(diff_out, result_id);
    }
    if (tc) buf_puts(diff_out, ",\"tracked\":true");
    buf_puts(diff_out, ",\"before\":"); buf_json_cstr(diff_out, before_text);
    buf_puts(diff_out, ",\"before_hash\":"); buf_json_cstr(diff_out, before_hash);
    if (strcmp(kind, "delete") == 0 && !tc) {
        buf_puts(diff_out, ",\"after\":null,\"after_hash\":null}");
    } else if (after) {
        buf_puts(diff_out, ",\"after\":"); buf_json_cstr(diff_out, after->text);
        buf_puts(diff_out, ",\"after_hash\":"); buf_json_cstr(diff_out, after->hash);
        buf_putc(diff_out, '}');
    } else {
        buf_puts(diff_out, ",\"after\":null,\"after_hash\":null}");
    }

    free(before_text);
    return 0;
}

/* ---- XML & OOXML Validator ---- */
static int validate_xml_wellformed(const char *s, size_t len, char *err, size_t err_cap) {
    char **stack = NULL;
    size_t sp_len = 0, sp_cap = 0;
    size_t i = 0;
    int root_count = 0;

    while (i < len) {
        if (s[i] == '&') {
            size_t j = i + 1;
            while (j < len && j - i < 16 && s[j] != ';' && s[j] != '<' && !isspace((unsigned char)s[j])) j++;
            if (j >= len || s[j] != ';') {
                snprintf(err, err_cap, "unescaped '&' at byte %zu", i);
                goto fail;
            }
            i = j + 1;
            continue;
        }
        if (s[i] != '<') { i++; continue; }
        size_t sk = xml_skip_special(s, len, i);
        if (sk != i) { i = sk; continue; }
        if (i + 1 >= len) { snprintf(err, err_cap, "truncated '<' at EOF"); goto fail; }

        bool is_close = (s[i + 1] == '/');
        size_t nstart = is_close ? i + 2 : i + 1;
        size_t nend = nstart;
        while (nend < len && !isspace((unsigned char)s[nend]) && s[nend] != '>' && s[nend] != '/') nend++;
        if (nend == nstart) { snprintf(err, err_cap, "empty tag name at byte %zu", i); goto fail; }

        char q = 0;
        size_t gt = len;
        bool sc = false;
        for (size_t k = nend; k < len; k++) {
            if (q) { if (s[k] == q) q = 0; }
            else if (s[k] == '"' || s[k] == '\'') q = s[k];
            else if (s[k] == '<') { snprintf(err, err_cap, "unescaped '<' inside tag at byte %zu", k); goto fail; }
            else if (s[k] == '>') { gt = k; sc = (k > nend && s[k - 1] == '/'); break; }
        }
        if (gt >= len || q != 0) { snprintf(err, err_cap, "unterminated tag at byte %zu", i); goto fail; }

        char *tname = dh_strndup(s + nstart, nend - nstart);
        if (is_close) {
            if (sp_len == 0 || strcmp(stack[sp_len - 1], tname) != 0) {
                snprintf(err, err_cap, "mismatched closing tag </%s> at byte %zu (expected </%s>)",
                         tname, i, sp_len ? stack[sp_len - 1] : "EOF");
                free(tname);
                goto fail;
            }
            free(stack[--sp_len]);
            free(tname);
        } else {
            if (sp_len == 0) root_count++;
            if (!sc) {
                if (sp_len == sp_cap) {
                    sp_cap = sp_cap ? sp_cap * 2 : 32;
                    stack = realloc(stack, sp_cap * sizeof(char *));
                }
                stack[sp_len++] = tname;
            } else {
                free(tname);
            }
        }
        i = gt + 1;
    }

    if (sp_len != 0) { snprintf(err, err_cap, "unclosed tag <%s>", stack[sp_len - 1]); goto fail; }
    if (root_count != 1) { snprintf(err, err_cap, "expected 1 root element, found %d", root_count); goto fail; }
    free(stack);
    return 0;

fail:
    for (size_t k = 0; k < sp_len; k++) free(stack[k]);
    free(stack);
    return -1;
}

int ooxml_validate_zip(const char *path, const char **req, size_t n_req,
                       const char *rels_entry, const char *rels_base, Buf *out) {
    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_file(&zip, path, 0)) {
        buf_puts(out, "{\"valid\":false,\"errors\":[\"invalid or unreadable ZIP archive\"]}");
        return 1;
    }

    Buf errs; buf_init(&errs);
    int n_errs = 0, xml_checked = 0, entries_checked = 0;

    for (size_t r = 0; r < n_req; r++) {
        if (mz_zip_reader_locate_file(&zip, req[r], NULL, 0) < 0) {
            if (n_errs++) buf_putc(&errs, ',');
            char msg[160]; snprintf(msg, sizeof(msg), "missing required part: %s", req[r]);
            buf_json_cstr(&errs, msg);
        }
    }

    mz_uint n = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory) continue;
        entries_checked++;
        size_t sz = 0;
        void *mem = mz_zip_reader_extract_to_heap(&zip, i, &sz, 0);
        if (!mem) {
            if (n_errs++) buf_putc(&errs, ',');
            char msg[600]; snprintf(msg, sizeof(msg), "CRC/decompress failure: %.512s", st.m_filename);
            buf_json_cstr(&errs, msg);
            continue;
        }
        size_t fnlen = strlen(st.m_filename);
        bool is_xml = (fnlen >= 4 && strcasecmp(st.m_filename + fnlen - 4, ".xml") == 0) ||
                      (fnlen >= 5 && strcasecmp(st.m_filename + fnlen - 5, ".rels") == 0);
        if (is_xml) {
            xml_checked++;
            char xerr[256] = "";
            if (validate_xml_wellformed((const char *)mem, sz, xerr, sizeof(xerr)) != 0) {
                if (n_errs++) buf_putc(&errs, ',');
                char msg[800]; snprintf(msg, sizeof(msg), "%.512s: %.255s", st.m_filename, xerr);
                buf_json_cstr(&errs, msg);
            }
            if (rels_entry && strcmp(st.m_filename, rels_entry) == 0) {
                const char *s = (const char *)mem;
                size_t k = 0;
                while (k < sz) {
                    if (s[k] == '<' && k + 1 < sz && tag_name_eq(s, sz, k + 1, "Relationship")) {
                        size_t gt = xml_find_tag_end(s, sz, k, NULL);
                        char target[256] = "", tmode[32] = "";
                        xml_get_attr(s + k, gt - k + 1, "Target", target, sizeof(target));
                        xml_get_attr(s + k, gt - k + 1, "TargetMode", tmode, sizeof(tmode));
                        if (target[0] && strcasecmp(tmode, "External") != 0) {
                            char full[300];
                            if (target[0] == '/') snprintf(full, sizeof(full), "%s", target + 1);
                            else if (strncmp(target, "../", 3) == 0) snprintf(full, sizeof(full), "%s", target + 3);
                            else snprintf(full, sizeof(full), "%s%s", rels_base ? rels_base : "", target);
                            if (mz_zip_reader_locate_file(&zip, full, NULL, 0) < 0) {
                                if (n_errs++) buf_putc(&errs, ',');
                                char msg[384]; snprintf(msg, sizeof(msg), "broken relationship target: %s", full);
                                buf_json_cstr(&errs, msg);
                            }
                        }
                        k = gt + 1;
                        continue;
                    }
                    k++;
                }
            }
        }
        mz_free(mem);
    }
    mz_zip_reader_end(&zip);

    buf_printf(out, "{\"valid\":%s,\"entries_checked\":%d,\"xml_checked\":%d,\"errors\":[%s]}",
               n_errs == 0 ? "true" : "false", entries_checked, xml_checked,
               errs.data ? errs.data : "");
    buf_free(&errs);
    return n_errs == 0 ? 0 : 1;
}

int docx_validate(const char *path, Buf *out) {
    const char *req[] = {
        "[Content_Types].xml", "_rels/.rels", "word/document.xml", "word/_rels/document.xml.rels"
    };
    return ooxml_validate_zip(path, req, 4, "word/_rels/document.xml.rels", "word/", out);
}
