#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- DrawingML text extraction (<a:t>, <a:br/>, <a:tab/>) ---- */

static char *dml_extract_p_text(const char *s, size_t start, size_t end, size_t *out_len) {
    Buf b; buf_init(&b);
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            bool sc = false;
            size_t gt = xml_find_tag_end(s, end, i, &sc);
            if (tag_name_eq(s, end, i + 1, "a:t") && !sc && gt < end) {
                size_t close = xml_find_elem_end(s, end, i, "a:t");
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
            if (tag_name_eq(s, end, i + 1, "a:tab")) { buf_putc(&b, '\t'); i = gt < end ? gt + 1 : end; continue; }
            if (tag_name_eq(s, end, i + 1, "a:br"))  { buf_putc(&b, '\n'); i = gt < end ? gt + 1 : end; continue; }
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

static char *dml_extract_cell_text(const char *s, size_t start, size_t end, size_t *out_len) {
    Buf b; buf_init(&b);
    size_t i = start;
    int p_cnt = 0;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/' && tag_name_eq(s, end, i + 1, "a:p")) {
            size_t pe = xml_find_elem_end(s, end, i, "a:p");
            size_t pl = 0;
            char *pt = dml_extract_p_text(s, i, pe, &pl);
            if (p_cnt > 0) buf_putc(&b, '\n');
            if (pl > 0) buf_append(&b, pt, pl);
            free(pt);
            p_cnt++;
            i = pe;
            continue;
        }
        size_t gt = xml_find_tag_end(s, end, i, NULL);
        i = gt < end ? gt + 1 : end;
    }
    if (!b.data) buf_puts(&b, "");
    if (out_len) *out_len = b.len;
    return b.data;
}

/* ---- Relationship resolution ---- */

static bool rels_resolve_id(const char *s, size_t len, const char *rid,
                            char *out_target, size_t out_cap) {
    size_t i = 0;
    while (i < len) {
        if (s[i] == '<' && i + 1 < len && tag_name_eq(s, len, i + 1, "Relationship")) {
            size_t gt = xml_find_tag_end(s, len, i, NULL);
            char id[64] = "";
            if (xml_get_attr(s + i, gt - i + 1, "Id", id, sizeof(id)) && strcmp(id, rid) == 0) {
                return xml_get_attr(s + i, gt - i + 1, "Target", out_target, out_cap);
            }
            i = gt < len ? gt + 1 : len;
            continue;
        }
        i++;
    }
    return false;
}

static bool rels_find_by_type_substr(const char *s, size_t len, const char *type_sub,
                                     char *out_target, size_t out_cap) {
    size_t i = 0;
    while (i < len) {
        if (s[i] == '<' && i + 1 < len && tag_name_eq(s, len, i + 1, "Relationship")) {
            size_t gt = xml_find_tag_end(s, len, i, NULL);
            char rtype[256] = "";
            if (xml_get_attr(s + i, gt - i + 1, "Type", rtype, sizeof(rtype)) && strstr(rtype, type_sub)) {
                return xml_get_attr(s + i, gt - i + 1, "Target", out_target, out_cap);
            }
            i = gt < len ? gt + 1 : len;
            continue;
        }
        i++;
    }
    return false;
}

static void normalize_ppt_target(const char *base_dir, const char *target, char *out, size_t out_cap) {
    if (target[0] == '/') {
        snprintf(out, out_cap, "%s", target + 1);
    } else if (strncmp(target, "../", 3) == 0) {
        char parent[128];
        snprintf(parent, sizeof(parent), "%s", base_dir);
        size_t plen = strlen(parent);
        if (plen > 0 && parent[plen - 1] == '/') parent[--plen] = '\0';
        char *slash = strrchr(parent, '/');
        if (slash) {
            *(slash + 1) = '\0';
            snprintf(out, out_cap, "%s%s", parent, target + 3);
        } else {
            snprintf(out, out_cap, "%s", target + 3);
        }
    } else {
        snprintf(out, out_cap, "%s%s", base_dir, target);
    }
}

/* ---- Slide & Notes Indexing ---- */

typedef struct {
    int slide_num;
    int p_idx;
    int tbl_idx;
    bool has_title;
} SlideIdxState;

static void index_a_tbl(Doc *d, const char *entry, const char *s, size_t ts, size_t te,
                        SlideIdxState *st) {
    int tid = st->tbl_idx++;
    Block tb; memset(&tb, 0, sizeof(tb));
    snprintf(tb.id, sizeof(tb.id), "s%d_tbl%d", st->slide_num, tid);
    tb.type = BLK_TABLE;
    snprintf(tb.entry, sizeof(tb.entry), "%s", entry);
    tb.start = ts; tb.end = te;
    tb.text = dh_strdup(""); tb.text_len = 0;
    hash_hex12("", 0, tb.hash);
    doc_add_block(d, &tb);

    int r = 0;
    size_t i = xml_find_tag_end(s, te, ts, NULL) + 1;
    while (i < te) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, te, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < te && s[i + 1] != '/' && tag_name_eq(s, te, i + 1, "a:tr")) {
            size_t re = xml_find_elem_end(s, te, i, "a:tr");
            int c = 0;
            size_t j = xml_find_tag_end(s, re, i, NULL) + 1;
            while (j < re) {
                if (s[j] == '<' && j + 1 < re && s[j + 1] != '/' && tag_name_eq(s, re, j + 1, "a:tc")) {
                    size_t ce = xml_find_elem_end(s, re, j, "a:tc");
                    Block cb; memset(&cb, 0, sizeof(cb));
                    snprintf(cb.id, sizeof(cb.id), "s%d_tbl%d_r%d_c%d", st->slide_num, tid, r, c);
                    cb.type = BLK_CELL;
                    snprintf(cb.entry, sizeof(cb.entry), "%s", entry);
                    cb.start = j; cb.end = ce;
                    cb.text = dml_extract_cell_text(s, j, ce, &cb.text_len);
                    hash_hex12(cb.text, cb.text_len, cb.hash);
                    doc_add_block(d, &cb);
                    c++;
                    j = ce;
                    continue;
                }
                j++;
            }
            r++;
            i = re;
            continue;
        }
        i++;
    }
}

static void index_sp_shape(Doc *d, const char *entry, const char *s, size_t ss, size_t se,
                           SlideIdxState *st) {
    char ph_type[32] = "";
    size_t phs, phe;
    if (xml_find_first_elem(s, ss, se, "p:ph", &phs, &phe)) {
        size_t gt = xml_find_tag_end(s, phe, phs, NULL);
        xml_get_attr(s + phs, gt - phs + 1, "type", ph_type, sizeof(ph_type));
    }
    bool is_title = (strcmp(ph_type, "title") == 0 || strcmp(ph_type, "ctrTitle") == 0);
    bool is_sub   = (strcmp(ph_type, "subTitle") == 0);

    size_t tbs, tbe;
    if (!xml_find_first_elem(s, ss, se, "p:txBody", &tbs, &tbe)) return;

    size_t i = xml_find_tag_end(s, tbe, tbs, NULL) + 1;
    bool used_title = false;
    while (i < tbe) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, tbe, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < tbe && s[i + 1] != '/' && tag_name_eq(s, tbe, i + 1, "a:p")) {
            size_t pe = xml_find_elem_end(s, tbe, i, "a:p");
            size_t tl = 0;
            char *txt = dml_extract_p_text(s, i, pe, &tl);
            if (tl > 0) {
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "s%d_p%d", st->slide_num, st->p_idx++);
                if ((is_title || is_sub) && !used_title) {
                    b.type = BLK_HEADING;
                    b.level = is_title ? 1 : 2;
                    snprintf(b.style, sizeof(b.style), "%s", is_title ? "slide_title" : "slide_subtitle");
                    if (is_title && !st->has_title) {
                        snprintf(b.alias, sizeof(b.alias), "s%d_title", st->slide_num);
                        st->has_title = true;
                    }
                    used_title = true;
                } else {
                    b.type = BLK_PARA;
                }
                snprintf(b.entry, sizeof(b.entry), "%s", entry);
                b.start = i; b.end = pe;
                b.text = txt; b.text_len = tl;
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
            } else {
                free(txt);
            }
            i = pe;
            continue;
        }
        size_t gt = xml_find_tag_end(s, tbe, i, NULL);
        i = gt < tbe ? gt + 1 : tbe;
    }
}

static void index_sptree_children(Doc *d, const char *entry, const char *s, size_t start, size_t end,
                                  SlideIdxState *st) {
    size_t i = xml_find_tag_end(s, end, start, NULL) + 1;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            if (tag_name_eq(s, end, i + 1, "p:sp")) {
                size_t se = xml_find_elem_end(s, end, i, "p:sp");
                index_sp_shape(d, entry, s, i, se, st);
                i = se;
                continue;
            }
            if (tag_name_eq(s, end, i + 1, "p:graphicFrame")) {
                size_t ge = xml_find_elem_end(s, end, i, "p:graphicFrame");
                size_t ts, te;
                if (xml_find_first_elem(s, i, ge, "a:tbl", &ts, &te)) {
                    index_a_tbl(d, entry, s, ts, te, st);
                }
                i = ge;
                continue;
            }
            if (tag_name_eq(s, end, i + 1, "p:grpSp")) {
                size_t ge = xml_find_elem_end(s, end, i, "p:grpSp");
                index_sptree_children(d, entry, s, i, ge, st);
                i = ge;
                continue;
            }
        }
        size_t gt = xml_find_tag_end(s, end, i, NULL);
        i = gt < end ? gt + 1 : end;
    }
}

static void index_notes_slide(Doc *d, const char *entry, const char *s, size_t len, int slide_num) {
    size_t sts, ste;
    if (!xml_find_first_elem(s, 0, len, "p:spTree", &sts, &ste)) return;
    int n_idx = 0;
    size_t i = xml_find_tag_end(s, ste, sts, NULL) + 1;
    while (i < ste) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, ste, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < ste && s[i + 1] != '/' && tag_name_eq(s, ste, i + 1, "p:sp")) {
            size_t se = xml_find_elem_end(s, ste, i, "p:sp");
            char ph_type[32] = "";
            size_t phs, phe;
            if (xml_find_first_elem(s, i, se, "p:ph", &phs, &phe)) {
                size_t gt = xml_find_tag_end(s, phe, phs, NULL);
                xml_get_attr(s + phs, gt - phs + 1, "type", ph_type, sizeof(ph_type));
            }
            if (strcmp(ph_type, "sldNum") != 0 && strcmp(ph_type, "sldImg") != 0 &&
                strcmp(ph_type, "hdr") != 0 && strcmp(ph_type, "ftr") != 0 && strcmp(ph_type, "dt") != 0) {
                size_t tbs, tbe;
                if (xml_find_first_elem(s, i, se, "p:txBody", &tbs, &tbe)) {
                    size_t j = xml_find_tag_end(s, tbe, tbs, NULL) + 1;
                    while (j < tbe) {
                        if (s[j] == '<' && j + 1 < tbe && s[j + 1] != '/' && tag_name_eq(s, tbe, j + 1, "a:p")) {
                            size_t pe = xml_find_elem_end(s, tbe, j, "a:p");
                            size_t tl = 0;
                            char *txt = dml_extract_p_text(s, j, pe, &tl);
                            if (tl > 0 || (strcmp(ph_type, "body") == 0 && n_idx == 0)) {
                                Block b; memset(&b, 0, sizeof(b));
                                snprintf(b.id, sizeof(b.id), "s%d_note%d", slide_num, n_idx++);
                                b.type = BLK_NOTE;
                                snprintf(b.entry, sizeof(b.entry), "%s", entry);
                                b.start = j; b.end = pe;
                                b.text = txt; b.text_len = tl;
                                hash_hex12(b.text, b.text_len, b.hash);
                                doc_add_block(d, &b);
                            } else {
                                free(txt);
                            }
                            j = pe;
                            continue;
                        }
                        j++;
                    }
                }
            }
            i = se;
            continue;
        }
        size_t gt = xml_find_tag_end(s, ste, i, NULL);
        i = gt < ste ? gt + 1 : ste;
    }
}

typedef struct {
    int num;
    char name[128];
} SlideFile;

static int cmp_slide_file(const void *a, const void *b) {
    return ((const SlideFile *)a)->num - ((const SlideFile *)b)->num;
}

int pptx_reindex(Doc *d, char *err, size_t err_cap) {
    doc_clear_blocks(d);
    doc_clear_revisions(d);

    char slide_entries[512][128];
    int n_slides = 0;

    ZipEntry *pres = ooxml_find_entry(d, "ppt/presentation.xml");
    ZipEntry *prels = ooxml_find_entry(d, "ppt/_rels/presentation.xml.rels");
    if (!pres) {
        snprintf(err, err_cap, "missing ppt/presentation.xml");
        return -1;
    }

    if (prels) {
        const char *s = (const char *)pres->data;
        size_t len = pres->size;
        size_t i = 0;
        while (i < len && n_slides < 512) {
            if (s[i] == '<' && i + 1 < len && tag_name_eq(s, len, i + 1, "p:sldId")) {
                size_t gt = xml_find_tag_end(s, len, i, NULL);
                char rid[64] = "";
                if (xml_get_attr(s + i, gt - i + 1, "r:id", rid, sizeof(rid))) {
                    char target[128] = "";
                    if (rels_resolve_id((const char *)prels->data, prels->size, rid, target, sizeof(target))) {
                        normalize_ppt_target("ppt/", target, slide_entries[n_slides], sizeof(slide_entries[0]));
                        n_slides++;
                    }
                }
                i = gt < len ? gt + 1 : len;
                continue;
            }
            i++;
        }
    }

    if (n_slides == 0) {
        SlideFile sfs[512];
        int nf = 0;
        for (size_t i = 0; i < d->n_entries && nf < 512; i++) {
            int num = 0;
            if (sscanf(d->entries[i].name, "ppt/slides/slide%d.xml", &num) == 1) {
                sfs[nf].num = num;
                snprintf(sfs[nf].name, sizeof(sfs[nf].name), "%s", d->entries[i].name);
                nf++;
            }
        }
        qsort(sfs, (size_t)nf, sizeof(SlideFile), cmp_slide_file);
        for (int i = 0; i < nf; i++) {
            snprintf(slide_entries[n_slides++], sizeof(slide_entries[0]), "%s", sfs[i].name);
        }
    }

    for (int k = 0; k < n_slides; k++) {
        ZipEntry *se = ooxml_find_entry(d, slide_entries[k]);
        if (!se) continue;
        const char *s = (const char *)se->data;
        size_t len = se->size;
        size_t sts, ste;
        SlideIdxState st = { .slide_num = k + 1, .p_idx = 0, .tbl_idx = 0, .has_title = false };
        if (xml_find_first_elem(s, 0, len, "p:spTree", &sts, &ste)) {
            index_sptree_children(d, se->name, s, sts, ste, &st);
        }

        const char *base = strrchr(se->name, '/');
        if (base) {
            char rpath[160];
            snprintf(rpath, sizeof(rpath), "ppt/slides/_rels/%s.rels", base + 1);
            ZipEntry *srels = ooxml_find_entry(d, rpath);
            if (srels) {
                char ntarget[128] = "";
                if (rels_find_by_type_substr((const char *)srels->data, srels->size, "notesSlide",
                                             ntarget, sizeof(ntarget))) {
                    char npath[160];
                    normalize_ppt_target("ppt/slides/", ntarget, npath, sizeof(npath));
                    ZipEntry *ne = ooxml_find_entry(d, npath);
                    if (ne) index_notes_slide(d, ne->name, (const char *)ne->data, ne->size, k + 1);
                }
            }
        }
    }
    return 0;
}

int pptx_load(Doc *d, const char *path, char *err, size_t err_cap) {
    if (ooxml_zip_load(d, path, err, err_cap) != 0) return -1;
    return pptx_reindex(d, err, err_cap);
}

int pptx_save(Doc *d, char *err, size_t err_cap) {
    return ooxml_zip_save(d, err, err_cap);
}

/* ---- Cross-<a:r>/<a:t> Run Mapper for DrawingML ---- */

typedef struct {
    size_t r_s, r_e;
    size_t rpr_s, rpr_e;
    size_t t_s, c_s, c_e, t_e;
    char  *text;
    size_t text_len;
    size_t concat_off;
} DmlRun;

static void free_dml_runs(DmlRun *runs, size_t n) {
    for (size_t i = 0; i < n; i++) free(runs[i].text);
    free(runs);
}

static void collect_dml_runs(const char *s, size_t start, size_t end,
                             DmlRun **out_runs, size_t *out_n, Buf *concat) {
    DmlRun *runs = NULL;
    size_t n = 0, cap = 0;
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            if (tag_name_eq(s, end, i + 1, "a:r")) {
                size_t re = xml_find_elem_end(s, end, i, "a:r");
                size_t rprs = 0, rpre = 0;
                xml_find_first_elem(s, i, re, "a:rPr", &rprs, &rpre);
                size_t ts = 0, te = 0;
                if (xml_find_first_elem(s, i, re, "a:t", &ts, &te)) {
                    bool sc = false;
                    size_t tgt = xml_find_tag_end(s, te, ts, &sc);
                    if (!sc && tgt < te) {
                        size_t cs = tgt + 1;
                        size_t ce = te;
                        while (ce > cs && s[ce - 1] != '<') ce--;
                        if (ce > cs) ce--;
                        Buf u; buf_init(&u);
                        buf_xml_unescape(&u, s + cs, ce - cs);
                        if (!u.data) buf_puts(&u, "");
                        if (n == cap) {
                            cap = cap ? cap * 2 : 16;
                            runs = realloc(runs, cap * sizeof(DmlRun));
                        }
                        runs[n++] = (DmlRun){
                            .r_s = i, .r_e = re,
                            .rpr_s = rprs, .rpr_e = rpre,
                            .t_s = ts, .c_s = cs, .c_e = ce, .t_e = te,
                            .text = u.data, .text_len = u.len,
                            .concat_off = concat->len
                        };
                        buf_append(concat, u.data, u.len);
                    }
                }
                i = re;
                continue;
            }
            if (tag_name_eq(s, end, i + 1, "a:tab")) { buf_putc(concat, '\t'); }
            else if (tag_name_eq(s, end, i + 1, "a:br")) { buf_putc(concat, '\n'); }
        }
        size_t gt = xml_find_tag_end(s, end, i, NULL);
        i = gt < end ? gt + 1 : end;
    }
    if (!concat->data) buf_puts(concat, "");
    *out_runs = runs;
    *out_n = n;
}

static int dml_replace_one(ZipEntry *e, size_t start, size_t end,
                           const char *old_s, const char *new_s, size_t search_from,
                           size_t *next_from, bool *found) {
    *found = false;
    const char *s = (const char *)e->data;
    Buf concat; buf_init(&concat);
    DmlRun *runs = NULL;
    size_t n = 0;
    collect_dml_runs(s, start, end, &runs, &n, &concat);

    size_t old_len = strlen(old_s);
    size_t new_len = strlen(new_s);
    if (old_len == 0 || search_from > concat.len) {
        free_dml_runs(runs, n); buf_free(&concat);
        return 0;
    }
    const char *pos = strstr(concat.data + search_from, old_s);
    if (!pos) {
        free_dml_runs(runs, n); buf_free(&concat);
        return 0;
    }

    size_t ms = (size_t)(pos - concat.data);
    size_t me = ms + old_len;
    size_t first_idx = n, last_idx = n;
    for (size_t k = 0; k < n; k++) {
        size_t rs = runs[k].concat_off;
        size_t re = rs + runs[k].text_len;
        if (re > ms && rs < me) {
            if (first_idx == n) first_idx = k;
            last_idx = k;
        }
    }
    if (first_idx == n) {
        free_dml_runs(runs, n); buf_free(&concat);
        return 0;
    }

    *found = true;
    if (next_from) *next_from = ms + new_len;

    if (first_idx == last_idx) {
        DmlRun *r = &runs[first_idx];
        size_t lo = ms - r->concat_off;
        size_t hi = me - r->concat_off;
        Buf nt; buf_init(&nt);
        buf_append(&nt, r->text, lo);
        buf_append(&nt, new_s, new_len);
        buf_append(&nt, r->text + hi, r->text_len - hi);
        Buf esc; buf_init(&esc);
        buf_xml_escape(&esc, nt.data, nt.len);
        ooxml_splice_entry(e, r->c_s, r->c_e, esc.data ? esc.data : "", esc.len);
        buf_free(&nt); buf_free(&esc);
    } else {
        for (size_t k = last_idx; k > first_idx; k--) {
            DmlRun *r = &runs[k];
            size_t rs = r->concat_off;
            size_t re = rs + r->text_len;
            if (re <= me) {
                ooxml_splice_entry(e, r->c_s, r->c_e, "", 0);
            } else {
                size_t cut = me - rs;
                Buf esc; buf_init(&esc);
                buf_xml_escape(&esc, r->text + cut, r->text_len - cut);
                ooxml_splice_entry(e, r->c_s, r->c_e, esc.data ? esc.data : "", esc.len);
                buf_free(&esc);
            }
        }
        DmlRun *fr = &runs[first_idx];
        size_t lo = ms - fr->concat_off;
        Buf nt; buf_init(&nt);
        buf_append(&nt, fr->text, lo);
        buf_append(&nt, new_s, new_len);
        Buf esc; buf_init(&esc);
        buf_xml_escape(&esc, nt.data, nt.len);
        ooxml_splice_entry(e, fr->c_s, fr->c_e, esc.data ? esc.data : "", esc.len);
        buf_free(&nt); buf_free(&esc);
    }

    free_dml_runs(runs, n);
    buf_free(&concat);
    return 0;
}

static int dml_replace_text(ZipEntry *e, size_t start, size_t end,
                            const char *old_s, const char *new_s, bool replace_all,
                            char *err, size_t err_cap) {
    if (!old_s || !old_s[0]) {
        snprintf(err, err_cap, "replace_text requires non-empty 'old'");
        return -1;
    }
    size_t cur_end = end;
    size_t search_from = 0;
    int count = 0;
    while (1) {
        size_t before_sz = e->size;
        bool found = false;
        size_t next_from = 0;
        dml_replace_one(e, start, cur_end, old_s, new_s, search_from, &next_from, &found);
        if (!found) break;
        count++;
        cur_end = (size_t)((ssize_t)cur_end + ((ssize_t)e->size - (ssize_t)before_sz));
        search_from = next_from;
        if (!replace_all) break;
    }
    if (count == 0) {
        snprintf(err, err_cap, "text not found in block: %.60s", old_s);
        return -1;
    }
    return 0;
}

static int dml_replace_p_inner(ZipEntry *e, size_t ps, size_t pe, const char *new_text) {
    const char *s = (const char *)e->data;
    size_t open_gt = xml_find_tag_end(s, pe, ps, NULL);
    if (open_gt >= pe) return -1;

    size_t pprs = 0, ppre = 0;
    bool has_ppr = xml_find_first_elem(s, open_gt + 1, pe, "a:pPr", &pprs, &ppre);
    size_t rprs = 0, rpre = 0;
    bool has_rpr = xml_find_first_elem(s, open_gt + 1, pe, "a:rPr", &rprs, &rpre);
    size_t eprs = 0, epre = 0;
    bool has_epr = xml_find_first_elem(s, open_gt + 1, pe, "a:endParaRPr", &eprs, &epre);

    Buf rep; buf_init(&rep);
    buf_append(&rep, s + ps, (open_gt + 1) - ps);
    if (has_ppr) buf_append(&rep, s + pprs, ppre - pprs);
    buf_puts(&rep, "<a:r>");
    if (has_rpr) buf_append(&rep, s + rprs, rpre - rprs);
    buf_puts(&rep, "<a:t>");
    buf_xml_escape(&rep, new_text, strlen(new_text));
    buf_puts(&rep, "</a:t></a:r>");
    if (has_epr) buf_append(&rep, s + eprs, epre - eprs);
    buf_puts(&rep, "</a:p>");

    ooxml_splice_entry(e, ps, pe, rep.data, rep.len);
    buf_free(&rep);
    return 0;
}

/* ---- PPTX Patch Dispatcher ---- */

int pptx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
                  char *err, size_t err_cap) {
    (void)opts;
    if (!op || op->type != J_OBJ) { snprintf(err, err_cap, "op must be a JSON object"); return -1; }
    const char *kind = json_obj_str(op, "op");
    const char *id   = json_obj_str(op, "id");
    if (!kind || !id) { snprintf(err, err_cap, "op requires 'op' and 'id'"); return -1; }

    Block *blk = doc_find_block(d, id);
    if (!blk) { snprintf(err, err_cap, "block not found: %s", id); return -1; }

    const char *exp_hash = json_obj_str(op, "expected_hash");
    if (exp_hash && exp_hash[0] && strcmp(exp_hash, blk->hash) != 0) {
        snprintf(err, err_cap, "hash conflict on %s: expected %s, actual %s", id, exp_hash, blk->hash);
        return -1;
    }

    ZipEntry *e = ooxml_find_entry(d, blk->entry);
    if (!e) { snprintf(err, err_cap, "missing zip entry: %s", blk->entry); return -1; }

    char *before_text = dh_strdup(blk->text);
    char before_hash[13]; memcpy(before_hash, blk->hash, 13);
    char target_id[48]; snprintf(target_id, sizeof(target_id), "%s", blk->id);

    if (strcmp(kind, "replace_text") == 0) {
        const char *old_s = json_obj_str(op, "old");
        const char *new_s = json_obj_str(op, "new");
        bool rep_all = json_obj_bool(op, "replace_all", false);
        if (!old_s || !new_s) { free(before_text); snprintf(err, err_cap, "replace_text requires 'old' and 'new'"); return -1; }
        if (dml_replace_text(e, blk->start, blk->end, old_s, new_s, rep_all, err, err_cap) != 0) {
            free(before_text); return -1;
        }
    } else if (strcmp(kind, "replace_block") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "replace_block requires 'text'"); return -1; }
        size_t ps = blk->start, pe = blk->end;
        if (blk->type == BLK_CELL) {
            if (!xml_find_first_elem((const char *)e->data, blk->start, blk->end, "a:p", &ps, &pe)) {
                free(before_text); snprintf(err, err_cap, "no <a:p> inside %s", id); return -1;
            }
        }
        if (dml_replace_p_inner(e, ps, pe, text) != 0) {
            free(before_text); snprintf(err, err_cap, "failed replacing block %s", id); return -1;
        }
    } else if (strcmp(kind, "set_cell") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "set_cell requires 'text'"); return -1; }
        if (blk->type != BLK_CELL) { free(before_text); snprintf(err, err_cap, "%s is not a table cell", id); return -1; }
        size_t ps, pe;
        if (!xml_find_first_elem((const char *)e->data, blk->start, blk->end, "a:p", &ps, &pe)) {
            free(before_text); snprintf(err, err_cap, "no <a:p> inside cell %s", id); return -1;
        }
        if (dml_replace_p_inner(e, ps, pe, text) != 0) {
            free(before_text); snprintf(err, err_cap, "failed updating cell %s", id); return -1;
        }
    } else if (strcmp(kind, "edit_part") == 0) {
        const char *old_s = json_obj_str(op, "old");
        const char *new_s = json_obj_str(op, "new");
        const char *text  = json_obj_str(op, "text");
        bool rep_all = json_obj_bool(op, "replace_all", false);
        if (old_s && new_s) {
            if (dml_replace_text(e, blk->start, blk->end, old_s, new_s, rep_all, err, err_cap) != 0) {
                free(before_text); return -1;
            }
        } else if (text) {
            if (dml_replace_p_inner(e, blk->start, blk->end, text) != 0) {
                free(before_text); snprintf(err, err_cap, "failed editing note %s", id); return -1;
            }
        } else {
            free(before_text); snprintf(err, err_cap, "edit_part requires 'text' or ('old' and 'new')"); return -1;
        }
    } else {
        free(before_text);
        snprintf(err, err_cap, "unsupported pptx op: %s", kind);
        return -1;
    }

    if (pptx_reindex(d, err, err_cap) != 0) { free(before_text); return -1; }

    Block *after = doc_find_block(d, target_id);
    buf_puts(diff_out, "{\"op\":"); buf_json_cstr(diff_out, kind);
    buf_puts(diff_out, ",\"id\":"); buf_json_cstr(diff_out, target_id);
    buf_puts(diff_out, ",\"before\":"); buf_json_cstr(diff_out, before_text);
    buf_puts(diff_out, ",\"before_hash\":"); buf_json_cstr(diff_out, before_hash);
    if (after) {
        buf_puts(diff_out, ",\"after\":"); buf_json_cstr(diff_out, after->text);
        buf_puts(diff_out, ",\"after_hash\":"); buf_json_cstr(diff_out, after->hash);
        buf_putc(diff_out, '}');
    } else {
        buf_puts(diff_out, ",\"after\":null,\"after_hash\":null}");
    }
    free(before_text);
    return 0;
}

int pptx_validate(const char *path, Buf *out) {
    const char *req[] = {
        "[Content_Types].xml", "_rels/.rels", "ppt/presentation.xml", "ppt/_rels/presentation.xml.rels"
    };
    return ooxml_validate_zip(path, req, 4, "ppt/_rels/presentation.xml.rels", "ppt/", out);
}
