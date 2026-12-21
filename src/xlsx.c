#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- Column / Cell Reference Helpers ---- */

static bool xlsx_parse_ref(const char *ref, int *out_col, int *out_row) {
    if (!ref || !ref[0]) return false;
    int col = 0;
    size_t i = 0;
    while (ref[i] && isalpha((unsigned char)ref[i])) {
        col = col * 26 + (toupper((unsigned char)ref[i]) - 'A' + 1);
        i++;
    }
    if (col <= 0 || !isdigit((unsigned char)ref[i])) return false;
    int row = atoi(ref + i);
    if (row <= 0) return false;
    if (out_col) *out_col = col;
    if (out_row) *out_row = row;
    return true;
}

static void xlsx_col_to_letters(int col, char out[16]) {
    char tmp[16];
    int n = 0;
    while (col > 0 && n < 14) {
        int rem = (col - 1) % 26;
        tmp[n++] = (char)('A' + rem);
        col = (col - 1) / 26;
    }
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

/* ---- Shared Strings Table ---- */

typedef struct {
    char **items;
    size_t len;
    size_t cap;
} SharedStrings;

static void ss_free(SharedStrings *ss) {
    for (size_t i = 0; i < ss->len; i++) free(ss->items[i]);
    free(ss->items);
    ss->items = NULL;
    ss->len = ss->cap = 0;
}

static char *extract_all_t_tags(const char *s, size_t start, size_t end) {
    Buf b; buf_init(&b);
    size_t i = start;
    while (i < end) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, end, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < end && s[i + 1] != '/') {
            bool sc = false;
            size_t gt = xml_find_tag_end(s, end, i, &sc);
            if (tag_name_eq(s, end, i + 1, "t") && !sc && gt < end) {
                size_t close = xml_find_elem_end(s, end, i, "t");
                if (close <= end) {
                    size_t cs = gt + 1;
                    size_t ce = close;
                    while (ce > cs && s[ce - 1] != '<') ce--;
                    if (ce > cs) ce--;
                    buf_xml_unescape(&b, s + cs, ce - cs);
                }
                i = close;
                continue;
            }
            i = gt < end ? gt + 1 : end;
        } else {
            size_t gt = xml_find_tag_end(s, end, i, NULL);
            i = gt < end ? gt + 1 : end;
        }
    }
    if (!b.data) buf_puts(&b, "");
    return b.data;
}

static void ss_load(Doc *d, SharedStrings *ss) {
    memset(ss, 0, sizeof(*ss));
    ZipEntry *e = ooxml_find_entry(d, "xl/sharedStrings.xml");
    if (!e) return;
    const char *s = (const char *)e->data;
    size_t len = e->size;
    size_t i = 0;
    while (i < len) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, len, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < len && s[i + 1] != '/' && tag_name_eq(s, len, i + 1, "si")) {
            size_t se = xml_find_elem_end(s, len, i, "si");
            char *txt = extract_all_t_tags(s, i, se);
            if (ss->len == ss->cap) {
                ss->cap = ss->cap ? ss->cap * 2 : 64;
                ss->items = realloc(ss->items, ss->cap * sizeof(char *));
            }
            ss->items[ss->len++] = txt;
            i = se;
            continue;
        }
        size_t gt = xml_find_tag_end(s, len, i, NULL);
        i = gt < len ? gt + 1 : len;
    }
}

static char *extract_elem_inner_unescaped(const char *s, size_t start, size_t end, const char *tag) {
    size_t es, ee;
    if (!xml_find_first_elem(s, start, end, tag, &es, &ee)) return NULL;
    bool sc = false;
    size_t gt = xml_find_tag_end(s, ee, es, &sc);
    if (sc || gt >= ee) return dh_strdup("");
    size_t cs = gt + 1;
    size_t ce = ee;
    while (ce > cs && s[ce - 1] != '<') ce--;
    if (ce > cs) ce--;
    Buf b; buf_init(&b);
    buf_xml_unescape(&b, s + cs, ce - cs);
    if (!b.data) buf_puts(&b, "");
    return b.data;
}

static bool xl_rels_resolve(const char *s, size_t len, const char *rid,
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

/* ---- Sheet Indexing ---- */

static void index_sheet(Doc *d, const SharedStrings *ss, int sheet_idx,
                        const char *sheet_name, ZipEntry *e) {
    const char *s = (const char *)e->data;
    size_t len = e->size;

    char dim[64] = "";
    size_t ds, de;
    if (xml_find_first_elem(s, 0, len, "dimension", &ds, &de)) {
        size_t gt = xml_find_tag_end(s, de, ds, NULL);
        xml_get_attr(s + ds, gt - ds + 1, "ref", dim, sizeof(dim));
    }

    size_t sds, sde;
    if (!xml_find_first_elem(s, 0, len, "sheetData", &sds, &sde)) {
        sds = 0; sde = len;
    }

    size_t sheet_blk_idx = d->n_blocks;
    Block sb; memset(&sb, 0, sizeof(sb));
    snprintf(sb.id, sizeof(sb.id), "sheet%d", sheet_idx);
    snprintf(sb.alias, sizeof(sb.alias), "%s", sheet_name);
    snprintf(sb.author, sizeof(sb.author), "%s", sheet_name);
    snprintf(sb.style, sizeof(sb.style), "%s", dim);
    sb.type = BLK_SHEET;
    snprintf(sb.entry, sizeof(sb.entry), "%s", e->name);
    sb.start = sds; sb.end = sde;
    sb.text = dh_strdup("");
    sb.text_len = 0;
    doc_add_block(d, &sb);

    int row_count = 0, max_col = 0, min_row = 0;
    Buf hdr; buf_init(&hdr);
    int hdr_cnt = 0;

    size_t i = xml_find_tag_end(s, sde, sds, NULL) + 1;
    while (i < sde) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, sde, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < sde && s[i + 1] != '/' && tag_name_eq(s, sde, i + 1, "row")) {
            size_t re = xml_find_elem_end(s, sde, i, "row");
            size_t rgt = xml_find_tag_end(s, re, i, NULL);
            char r_attr[16] = "";
            xml_get_attr(s + i, rgt - i + 1, "r", r_attr, sizeof(r_attr));
            int rnum = r_attr[0] ? atoi(r_attr) : (row_count + 1);
            if (min_row == 0) min_row = rnum;
            row_count++;

            size_t j = rgt + 1;
            while (j < re) {
                if (s[j] != '<') { j++; continue; }
                size_t jsp = xml_skip_special(s, re, j);
                if (jsp != j) { j = jsp; continue; }
                if (j + 1 < re && s[j + 1] != '/' && tag_name_eq(s, re, j + 1, "c")) {
                    size_t ce = xml_find_elem_end(s, re, j, "c");
                    size_t cgt = xml_find_tag_end(s, ce, j, NULL);
                    char cref[24] = "", ctype[24] = "";
                    xml_get_attr(s + j, cgt - j + 1, "r", cref, sizeof(cref));
                    xml_get_attr(s + j, cgt - j + 1, "t", ctype, sizeof(ctype));

                    int col = 0, row = 0;
                    if (xlsx_parse_ref(cref, &col, &row) && col > max_col) max_col = col;

                    char *formula = extract_elem_inner_unescaped(s, j, ce, "f");
                    char *val = NULL;
                    if (strcmp(ctype, "s") == 0) {
                        char *idx_s = extract_elem_inner_unescaped(s, j, ce, "v");
                        if (idx_s) {
                            long idx = strtol(idx_s, NULL, 10);
                            if (idx >= 0 && (size_t)idx < ss->len) val = dh_strdup(ss->items[idx]);
                            else val = dh_strdup("");
                            free(idx_s);
                        }
                    } else if (strcmp(ctype, "inlineStr") == 0) {
                        size_t iss, ise;
                        if (xml_find_first_elem(s, j, ce, "is", &iss, &ise)) {
                            val = extract_all_t_tags(s, iss, ise);
                        }
                    } else if (strcmp(ctype, "b") == 0) {
                        char *bv = extract_elem_inner_unescaped(s, j, ce, "v");
                        val = dh_strdup((bv && strcmp(bv, "1") == 0) ? "TRUE" : "FALSE");
                        free(bv);
                    } else {
                        val = extract_elem_inner_unescaped(s, j, ce, "v");
                    }

                    if (!val) {
                        if (formula && formula[0]) {
                            Buf fb; buf_init(&fb);
                            buf_putc(&fb, '=');
                            buf_puts(&fb, formula);
                            val = fb.data;
                        } else {
                            val = dh_strdup("");
                        }
                    }

                    Block cb; memset(&cb, 0, sizeof(cb));
                    snprintf(cb.id, sizeof(cb.id), "sheet%d!%s", sheet_idx, cref);
                    snprintf(cb.alias, sizeof(cb.alias), "%.38s!%.23s", sheet_name, cref);
                    cb.type = BLK_CELL;
                    cb.level = row;
                    if (formula && formula[0]) {
                        snprintf(cb.style, sizeof(cb.style), "=%s", formula);
                    }
                    snprintf(cb.entry, sizeof(cb.entry), "%s", e->name);
                    cb.start = j; cb.end = ce;
                    cb.text = val;
                    cb.text_len = strlen(val);
                    hash_hex12(cb.text, cb.text_len, cb.hash);
                    doc_add_block(d, &cb);

                    if (rnum == min_row && cb.text_len > 0) {
                        if (hdr_cnt++) buf_puts(&hdr, " | ");
                        buf_append(&hdr, cb.text, cb.text_len);
                    }

                    free(formula);
                    j = ce;
                    continue;
                }
                size_t jgt = xml_find_tag_end(s, re, j, NULL);
                j = jgt < re ? jgt + 1 : re;
            }
            i = re;
            continue;
        }
        size_t gt = xml_find_tag_end(s, sde, i, NULL);
        i = gt < sde ? gt + 1 : sde;
    }

    Block *spb = &d->blocks[sheet_blk_idx];
    spb->level = row_count;
    snprintf(spb->date, sizeof(spb->date), "%d", max_col);
    free(spb->text);
    spb->text = hdr.data ? hdr.data : dh_strdup("");
    spb->text_len = hdr.len;
    hash_hex12(spb->text, spb->text_len, spb->hash);
}

int xlsx_reindex(Doc *d, char *err, size_t err_cap) {
    doc_clear_blocks(d);
    doc_clear_revisions(d);

    ZipEntry *wb = ooxml_find_entry(d, "xl/workbook.xml");
    ZipEntry *wrels = ooxml_find_entry(d, "xl/_rels/workbook.xml.rels");
    if (!wb) {
        snprintf(err, err_cap, "missing xl/workbook.xml");
        return -1;
    }

    SharedStrings ss;
    ss_load(d, &ss);

    const char *s = (const char *)wb->data;
    size_t len = wb->size;
    size_t i = 0;
    int sheet_idx = 0;

    while (i < len) {
        if (s[i] == '<' && i + 1 < len && tag_name_eq(s, len, i + 1, "sheet")) {
            size_t gt = xml_find_tag_end(s, len, i, NULL);
            char name[64] = "", rid[64] = "";
            xml_get_attr(s + i, gt - i + 1, "name", name, sizeof(name));
            xml_get_attr(s + i, gt - i + 1, "r:id", rid, sizeof(rid));
            char target[128] = "";
            if (wrels && rid[0] && xl_rels_resolve((const char *)wrels->data, wrels->size, rid, target, sizeof(target))) {
                char full[160];
                if (target[0] == '/') snprintf(full, sizeof(full), "%s", target + 1);
                else if (strncmp(target, "xl/", 3) == 0) snprintf(full, sizeof(full), "%s", target);
                else snprintf(full, sizeof(full), "xl/%s", target);
                ZipEntry *se = ooxml_find_entry(d, full);
                if (se) {
                    sheet_idx++;
                    index_sheet(d, &ss, sheet_idx, name[0] ? name : "Sheet", se);
                }
            }
            i = gt < len ? gt + 1 : len;
            continue;
        }
        i++;
    }

    ss_free(&ss);
    if (sheet_idx == 0) {
        snprintf(err, err_cap, "no worksheets found in xl/workbook.xml");
        return -1;
    }
    return 0;
}

int xlsx_load(Doc *d, const char *path, char *err, size_t err_cap) {
    if (ooxml_zip_load(d, path, err, err_cap) != 0) return -1;
    return xlsx_reindex(d, err, err_cap);
}

int xlsx_save(Doc *d, char *err, size_t err_cap) {
    return ooxml_zip_save(d, err, err_cap);
}

/* ---- Cell XML Builder ---- */

static void build_cell_xml(Buf *out, const char *cref, const char *style_idx,
                           const char *formula, const JVal *val_node,
                           const char *text_str, const char *explicit_type) {
    buf_printf(out, "<c r=\"%s\"", cref);
    if (style_idx && style_idx[0]) buf_printf(out, " s=\"%s\"", style_idx);

    if ((!formula || !formula[0]) && text_str && text_str[0] == '=') formula = text_str;
    if (formula && formula[0]) {
        const char *f = (formula[0] == '=') ? formula + 1 : formula;
        buf_puts(out, "><f>");
        buf_xml_escape(out, f, strlen(f));
        buf_puts(out, "</f></c>");
        return;
    }
    if (val_node) {
        if (val_node->type == J_NUM) {
            buf_printf(out, "><v>%.15g</v></c>", val_node->nval);
            return;
        }
        if (val_node->type == J_BOOL) {
            buf_printf(out, " t=\"b\"><v>%d</v></c>", val_node->bval ? 1 : 0);
            return;
        }
        if (val_node->type == J_STR) {
            text_str = val_node->sval;
        }
    }
    if (!text_str) text_str = "";
    if (explicit_type && strcmp(explicit_type, "number") == 0) {
        buf_puts(out, "><v>");
        buf_xml_escape(out, text_str, strlen(text_str));
        buf_puts(out, "</v></c>");
    } else {
        buf_puts(out, " t=\"inlineStr\"><is><t>");
        buf_xml_escape(out, text_str, strlen(text_str));
        buf_puts(out, "</t></is></c>");
    }
}

static int insert_new_cell(ZipEntry *e, int target_col, int target_row,
                           const char *cell_xml, size_t cell_len,
                           char *err, size_t err_cap) {
    const char *s = (const char *)e->data;
    size_t len = e->size;
    size_t sds, sde;
    if (!xml_find_first_elem(s, 0, len, "sheetData", &sds, &sde)) {
        snprintf(err, err_cap, "missing <sheetData> in %s", e->name);
        return -1;
    }
    bool sd_sc = false;
    size_t sd_gt = xml_find_tag_end(s, sde, sds, &sd_sc);
    if (sd_sc) {
        Buf rep; buf_init(&rep);
        buf_printf(&rep, "<sheetData><row r=\"%d\">", target_row);
        buf_append(&rep, cell_xml, cell_len);
        buf_puts(&rep, "</row></sheetData>");
        ooxml_splice_entry(e, sds, sde, rep.data, rep.len);
        buf_free(&rep);
        return 0;
    }

    size_t i = sd_gt + 1;
    size_t insert_row_at = sde - 12;
    if (insert_row_at < sd_gt + 1 || memcmp(s + insert_row_at, "</sheetData>", 12) != 0) {
        const char *cl = strstr(s + sd_gt + 1, "</sheetData>");
        if (!cl) { snprintf(err, err_cap, "malformed </sheetData>"); return -1; }
        insert_row_at = (size_t)(cl - s);
    }

    while (i < insert_row_at) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, insert_row_at, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < insert_row_at && s[i + 1] != '/' && tag_name_eq(s, insert_row_at, i + 1, "row")) {
            size_t re = xml_find_elem_end(s, sde, i, "row");
            bool r_sc = false;
            size_t rgt = xml_find_tag_end(s, re, i, &r_sc);
            char r_attr[16] = "";
            xml_get_attr(s + i, rgt - i + 1, "r", r_attr, sizeof(r_attr));
            int rnum = atoi(r_attr);
            if (rnum == target_row) {
                if (r_sc) {
                    Buf rep; buf_init(&rep);
                    buf_append(&rep, s + i, (rgt - 1) - i);
                    buf_putc(&rep, '>');
                    buf_append(&rep, cell_xml, cell_len);
                    buf_puts(&rep, "</row>");
                    ooxml_splice_entry(e, i, re, rep.data, rep.len);
                    buf_free(&rep);
                    return 0;
                }
                size_t j = rgt + 1;
                size_t cell_ins = re - 6;
                while (j < cell_ins) {
                    if (s[j] == '<' && j + 1 < cell_ins && s[j + 1] != '/' && tag_name_eq(s, cell_ins, j + 1, "c")) {
                        size_t ce = xml_find_elem_end(s, re, j, "c");
                        size_t cgt = xml_find_tag_end(s, ce, j, NULL);
                        char cr[24] = "";
                        xml_get_attr(s + j, cgt - j + 1, "r", cr, sizeof(cr));
                        int ccol = 0, crow = 0;
                        if (xlsx_parse_ref(cr, &ccol, &crow) && ccol > target_col) {
                            cell_ins = j;
                            break;
                        }
                        j = ce;
                        continue;
                    }
                    j++;
                }
                ooxml_splice_entry(e, cell_ins, cell_ins, cell_xml, cell_len);
                return 0;
            }
            if (rnum > target_row) {
                insert_row_at = i;
                break;
            }
            i = re;
            continue;
        }
        size_t gt = xml_find_tag_end(s, insert_row_at, i, NULL);
        i = gt < insert_row_at ? gt + 1 : insert_row_at;
    }

    Buf nrow; buf_init(&nrow);
    buf_printf(&nrow, "<row r=\"%d\">", target_row);
    buf_append(&nrow, cell_xml, cell_len);
    buf_puts(&nrow, "</row>");
    ooxml_splice_entry(e, insert_row_at, insert_row_at, nrow.data, nrow.len);
    buf_free(&nrow);
    return 0;
}

static int op_xlsx_add_row(ZipEntry *e, const JVal *cells, int *out_row_num,
                           char *err, size_t err_cap) {
    if (!cells || cells->type != J_ARR) {
        snprintf(err, err_cap, "add_row requires 'cells' array");
        return -1;
    }
    const char *s = (const char *)e->data;
    size_t len = e->size;
    size_t sds, sde;
    if (!xml_find_first_elem(s, 0, len, "sheetData", &sds, &sde)) {
        snprintf(err, err_cap, "missing <sheetData>");
        return -1;
    }
    bool sd_sc = false;
    size_t sd_gt = xml_find_tag_end(s, sde, sds, &sd_sc);

    int last_row_num = 0;
    size_t last_rs = 0, last_re = 0;
    char col_styles[128][16];
    memset(col_styles, 0, sizeof(col_styles));

    if (!sd_sc) {
        size_t i = sd_gt + 1;
        while (i < sde) {
            if (s[i] != '<') { i++; continue; }
            size_t sp = xml_skip_special(s, sde, i);
            if (sp != i) { i = sp; continue; }
            if (i + 1 < sde && s[i + 1] != '/' && tag_name_eq(s, sde, i + 1, "row")) {
                size_t re = xml_find_elem_end(s, sde, i, "row");
                size_t rgt = xml_find_tag_end(s, re, i, NULL);
                char r_attr[16] = "";
                xml_get_attr(s + i, rgt - i + 1, "r", r_attr, sizeof(r_attr));
                int rn = r_attr[0] ? atoi(r_attr) : (last_row_num + 1);
                if (rn > last_row_num) {
                    last_row_num = rn;
                    last_rs = i; last_re = re;
                }
                i = re;
                continue;
            }
            size_t gt = xml_find_tag_end(s, sde, i, NULL);
            i = gt < sde ? gt + 1 : sde;
        }
    }

    if (last_re > last_rs) {
        size_t j = xml_find_tag_end(s, last_re, last_rs, NULL) + 1;
        while (j < last_re) {
            if (s[j] == '<' && j + 1 < last_re && s[j + 1] != '/' && tag_name_eq(s, last_re, j + 1, "c")) {
                size_t ce = xml_find_elem_end(s, last_re, j, "c");
                size_t cgt = xml_find_tag_end(s, ce, j, NULL);
                char cr[24] = "", cs[16] = "";
                xml_get_attr(s + j, cgt - j + 1, "r", cr, sizeof(cr));
                xml_get_attr(s + j, cgt - j + 1, "s", cs, sizeof(cs));
                int col = 0, row = 0;
                if (cs[0] && xlsx_parse_ref(cr, &col, &row) && col >= 1 && col < 128) {
                    snprintf(col_styles[col], sizeof(col_styles[col]), "%s", cs);
                }
                j = ce;
                continue;
            }
            j++;
        }
    }

    int new_row = last_row_num + 1;
    if (out_row_num) *out_row_num = new_row;

    Buf row_buf; buf_init(&row_buf);
    buf_printf(&row_buf, "<row r=\"%d\">", new_row);
    for (size_t c = 0; c < cells->len; c++) {
        const JVal *cv = &cells->items[c];
        if (cv->type == J_NULL) continue;
        int col = (int)c + 1;
        char col_let[16], cref[32];
        xlsx_col_to_letters(col, col_let);
        snprintf(cref, sizeof(cref), "%s%d", col_let, new_row);
        const char *st = (col < 128 && col_styles[col][0]) ? col_styles[col] : NULL;
        if (cv->type == J_STR && cv->sval && cv->sval[0] == '=') {
            build_cell_xml(&row_buf, cref, st, cv->sval, NULL, NULL, NULL);
        } else {
            build_cell_xml(&row_buf, cref, st, NULL, cv, NULL, NULL);
        }
    }
    buf_puts(&row_buf, "</row>");

    if (sd_sc) {
        Buf full; buf_init(&full);
        buf_puts(&full, "<sheetData>");
        buf_append(&full, row_buf.data, row_buf.len);
        buf_puts(&full, "</sheetData>");
        ooxml_splice_entry(e, sds, sde, full.data, full.len);
        buf_free(&full);
    } else {
        const char *cl = strstr(s + sd_gt + 1, "</sheetData>");
        if (!cl) { buf_free(&row_buf); snprintf(err, err_cap, "malformed </sheetData>"); return -1; }
        size_t off = (size_t)(cl - s);
        ooxml_splice_entry(e, off, off, row_buf.data, row_buf.len);
    }
    buf_free(&row_buf);
    return 0;
}

static int op_xlsx_delete_row(ZipEntry *e, int target_row, char *err, size_t err_cap) {
    if (target_row <= 0) { snprintf(err, err_cap, "delete_row requires 1-based 'row' > 0"); return -1; }
    const char *s = (const char *)e->data;
    size_t len = e->size;
    size_t sds, sde;
    if (!xml_find_first_elem(s, 0, len, "sheetData", &sds, &sde)) {
        snprintf(err, err_cap, "missing <sheetData>");
        return -1;
    }

    size_t del_s = 0, del_e = 0;
    bool found = false;
    size_t i = xml_find_tag_end(s, sde, sds, NULL) + 1;
    while (i < sde) {
        if (s[i] != '<') { i++; continue; }
        size_t sp = xml_skip_special(s, sde, i);
        if (sp != i) { i = sp; continue; }
        if (i + 1 < sde && s[i + 1] != '/' && tag_name_eq(s, sde, i + 1, "row")) {
            size_t re = xml_find_elem_end(s, sde, i, "row");
            size_t rgt = xml_find_tag_end(s, re, i, NULL);
            char r_attr[16] = "";
            xml_get_attr(s + i, rgt - i + 1, "r", r_attr, sizeof(r_attr));
            if (atoi(r_attr) == target_row) {
                del_s = i; del_e = re; found = true;
                break;
            }
            i = re;
            continue;
        }
        size_t gt = xml_find_tag_end(s, sde, i, NULL);
        i = gt < sde ? gt + 1 : sde;
    }

    if (!found) {
        snprintf(err, err_cap, "row %d not found in %s", target_row, e->name);
        return -1;
    }

    const char *cl = strstr(s + del_e, "</sheetData>");
    if (!cl) { snprintf(err, err_cap, "malformed </sheetData>"); return -1; }
    size_t tail_end = (size_t)(cl - s);

    Buf out; buf_init(&out);
    size_t cur = del_e;
    while (cur < tail_end) {
        if (s[cur] == '<' && cur + 1 < tail_end && s[cur + 1] != '/' &&
            (tag_name_eq(s, tail_end, cur + 1, "row") || tag_name_eq(s, tail_end, cur + 1, "c"))) {
            bool is_row = tag_name_eq(s, tail_end, cur + 1, "row");
            size_t gt = xml_find_tag_end(s, tail_end, cur, NULL);
            size_t k = cur;
            bool replaced_r = false;
            while (k + 3 < gt) {
                if (isspace((unsigned char)s[k]) && s[k + 1] == 'r' && s[k + 2] == '=' &&
                    (s[k + 3] == '"' || s[k + 3] == '\'')) {
                    char q = s[k + 3];
                    size_t vs = k + 4, ve = vs;
                    while (ve < gt && s[ve] != q) ve++;
                    char rval[32];
                    size_t rvl = ve - vs;
                    if (rvl >= sizeof(rval)) rvl = sizeof(rval) - 1;
                    memcpy(rval, s + vs, rvl); rval[rvl] = '\0';

                    if (is_row) {
                        int rn = atoi(rval);
                        if (rn > target_row) {
                            buf_append(&out, s + cur, vs - cur);
                            buf_printf(&out, "%d", rn - 1);
                            buf_append(&out, s + ve, (gt + 1) - ve);
                            replaced_r = true;
                        }
                    } else {
                        int col = 0, rn = 0;
                        if (xlsx_parse_ref(rval, &col, &rn) && rn > target_row) {
                            char cl_str[16];
                            xlsx_col_to_letters(col, cl_str);
                            buf_append(&out, s + cur, vs - cur);
                            buf_printf(&out, "%s%d", cl_str, rn - 1);
                            buf_append(&out, s + ve, (gt + 1) - ve);
                            replaced_r = true;
                        }
                    }
                    break;
                }
                k++;
            }
            if (!replaced_r) buf_append(&out, s + cur, (gt + 1) - cur);
            cur = gt + 1;
            continue;
        }
        buf_putc(&out, s[cur++]);
    }

    ooxml_splice_entry(e, del_s, tail_end, out.data ? out.data : "", out.len);
    buf_free(&out);
    return 0;
}

/* ---- XLSX Patch Dispatcher ---- */

/* Ensure xl/workbook.xml sets <calcPr ... fullCalcOnLoad="1"/> so Excel/LibreOffice recalculate formulas */
static bool xlsx_has_formulas(const Doc *d) {
    for (size_t i = 0; i < d->n_blocks; i++) {
        if (d->blocks[i].type == BLK_CELL && d->blocks[i].style[0] == '=') return true;
    }
    return false;
}

static void xlsx_ensure_full_calc_on_load(Doc *d) {
    ZipEntry *wb = ooxml_find_entry(d, "xl/workbook.xml");
    if (!wb || !wb->data || wb->size == 0) return;
    const char *s = (const char *)wb->data;
    size_t len = wb->size;

    size_t cs = 0, ce = 0;
    if (xml_find_first_elem(s, 0, len, "calcPr", &cs, &ce)) {
        bool sc = false;
        size_t gt = xml_find_tag_end(s, ce, cs, &sc);
        char cur[16] = "";
        if (xml_get_attr(s + cs, gt - cs + 1, "fullCalcOnLoad", cur, sizeof(cur))) {
            if (strcmp(cur, "1") == 0 || strcmp(cur, "true") == 0) return;
            /* Replace existing fullCalcOnLoad="..." value */
            const char *attr = strstr(s + cs, "fullCalcOnLoad=");
            if (attr && (size_t)(attr - s) < gt) {
                const char *q1 = strchr(attr, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                if (q1 && q2 && (size_t)(q2 - s) < gt) {
                    ooxml_splice_entry(wb, (size_t)(q1 + 1 - s), (size_t)(q2 - s), "1", 1);
                    return;
                }
            }
        }
        size_t ins = sc ? (gt - 1) : gt;
        const char *add = " fullCalcOnLoad=\"1\"";
        ooxml_splice_entry(wb, ins, ins, add, strlen(add));
        return;
    }

    const char *close = strstr(s, "</workbook>");
    if (close) {
        size_t off = (size_t)(close - s);
        const char *tag = "<calcPr fullCalcOnLoad=\"1\"/>";
        ooxml_splice_entry(wb, off, off, tag, strlen(tag));
    }
}

int xlsx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
                  char *err, size_t err_cap) {
    (void)opts;
    if (!op || op->type != J_OBJ) { snprintf(err, err_cap, "op must be a JSON object"); return -1; }
    const char *kind = json_obj_str(op, "op");
    if (!kind) { snprintf(err, err_cap, "op requires 'op'"); return -1; }

    if (strcmp(kind, "set_cell") == 0) {
        const char *id = json_obj_str(op, "id");
        if (!id) { snprintf(err, err_cap, "set_cell requires 'id' (e.g. sheet1!B3)"); return -1; }
        const char *bang = strchr(id, '!');
        if (!bang) { snprintf(err, err_cap, "set_cell id must be '<sheet>!<cell>' (got %s)", id); return -1; }

        char sheet_ref[64];
        size_t slen = (size_t)(bang - id);
        if (slen >= sizeof(sheet_ref)) slen = sizeof(sheet_ref) - 1;
        memcpy(sheet_ref, id, slen); sheet_ref[slen] = '\0';
        const char *cref = bang + 1;

        int tcol = 0, trow = 0;
        if (!xlsx_parse_ref(cref, &tcol, &trow)) {
            snprintf(err, err_cap, "invalid cell reference: %s", cref);
            return -1;
        }

        Block *sheet_blk = doc_find_block(d, sheet_ref);
        if (!sheet_blk || sheet_blk->type != BLK_SHEET) {
            snprintf(err, err_cap, "sheet not found: %s", sheet_ref);
            return -1;
        }
        ZipEntry *e = ooxml_find_entry(d, sheet_blk->entry);
        if (!e) { snprintf(err, err_cap, "missing sheet entry: %s", sheet_blk->entry); return -1; }

        char norm_id[80];
        snprintf(norm_id, sizeof(norm_id), "%s!%s", sheet_blk->id, cref);
        Block *cell_blk = doc_find_block(d, norm_id);

        const char *exp_hash = json_obj_str(op, "expected_hash");
        if (exp_hash && exp_hash[0]) {
            if (!cell_blk) {
                snprintf(err, err_cap, "hash conflict: cell %s does not exist", norm_id);
                return -1;
            }
            if (strcmp(exp_hash, cell_blk->hash) != 0) {
                snprintf(err, err_cap, "hash conflict on %s: expected %s, actual %s",
                         norm_id, exp_hash, cell_blk->hash);
                return -1;
            }
        }

        char *before_text = dh_strdup(cell_blk ? cell_blk->text : "");
        char before_hash[13];
        if (cell_blk) memcpy(before_hash, cell_blk->hash, 13);
        else hash_hex12("", 0, before_hash);

        char existing_s[16] = "";
        if (cell_blk) {
            const char *s = (const char *)e->data;
            size_t cgt = xml_find_tag_end(s, cell_blk->end, cell_blk->start, NULL);
            xml_get_attr(s + cell_blk->start, cgt - cell_blk->start + 1, "s", existing_s, sizeof(existing_s));
        }

        const char *formula = json_obj_str(op, "formula");
        const char *text_s  = json_obj_str(op, "text");
        const char *etype   = json_obj_str(op, "type");
        JVal *val_node      = json_obj_get(op, "value");

        if (!formula && !text_s && !val_node) {
            free(before_text);
            snprintf(err, err_cap, "set_cell requires 'text', 'value', or 'formula'");
            return -1;
        }

        Buf cxml; buf_init(&cxml);
        build_cell_xml(&cxml, cref, existing_s, formula, val_node, text_s, etype);

        if (cell_blk) {
            ooxml_splice_entry(e, cell_blk->start, cell_blk->end, cxml.data, cxml.len);
        } else {
            if (insert_new_cell(e, tcol, trow, cxml.data, cxml.len, err, err_cap) != 0) {
                buf_free(&cxml); free(before_text); return -1;
            }
        }
        buf_free(&cxml);

        bool edited_formula = (formula && formula[0]) || (text_s && text_s[0] == '=');
        if (edited_formula || xlsx_has_formulas(d)) {
            xlsx_ensure_full_calc_on_load(d);
        }

        if (xlsx_reindex(d, err, err_cap) != 0) { free(before_text); return -1; }
        Block *after = doc_find_block(d, norm_id);
        buf_puts(diff_out, "{\"op\":\"set_cell\",\"id\":"); buf_json_cstr(diff_out, norm_id);
        buf_puts(diff_out, ",\"before\":"); buf_json_cstr(diff_out, before_text);
        buf_puts(diff_out, ",\"before_hash\":"); buf_json_cstr(diff_out, before_hash);
        if (after) {
            buf_puts(diff_out, ",\"after\":"); buf_json_cstr(diff_out, after->text);
            buf_puts(diff_out, ",\"after_hash\":"); buf_json_cstr(diff_out, after->hash);
            if (after->style[0]) { buf_puts(diff_out, ",\"formula\":"); buf_json_cstr(diff_out, after->style); }
            buf_putc(diff_out, '}');
        } else {
            buf_puts(diff_out, ",\"after\":null,\"after_hash\":null}");
        }
        free(before_text);
        return 0;
    }

    if (strcmp(kind, "add_row") == 0) {
        const char *sid = json_obj_str(op, "sheet");
        if (!sid) sid = json_obj_str(op, "id");
        if (!sid) { snprintf(err, err_cap, "add_row requires 'sheet' or 'id'"); return -1; }
        Block *sb = doc_find_block(d, sid);
        if (!sb || sb->type != BLK_SHEET) { snprintf(err, err_cap, "sheet not found: %s", sid); return -1; }
        ZipEntry *e = ooxml_find_entry(d, sb->entry);
        if (!e) { snprintf(err, err_cap, "missing entry: %s", sb->entry); return -1; }
        char sheet_id[48];
        snprintf(sheet_id, sizeof(sheet_id), "%s", sb->id);
        int new_row = 0;
        if (op_xlsx_add_row(e, json_obj_get(op, "cells"), &new_row, err, err_cap) != 0) return -1;
        if (xlsx_reindex(d, err, err_cap) != 0) return -1;
        buf_puts(diff_out, "{\"op\":\"add_row\",\"id\":"); buf_json_cstr(diff_out, sheet_id);
        buf_printf(diff_out, ",\"row\":%d}", new_row);
        return 0;
    }

    if (strcmp(kind, "delete_row") == 0) {
        const char *sid = json_obj_str(op, "sheet");
        if (!sid) sid = json_obj_str(op, "id");
        if (!sid) { snprintf(err, err_cap, "delete_row requires 'sheet' or 'id'"); return -1; }
        int row = json_obj_int(op, "row", -1);
        if (row <= 0) row = json_obj_int(op, "row_index", -1);
        Block *sb = doc_find_block(d, sid);
        if (!sb || sb->type != BLK_SHEET) { snprintf(err, err_cap, "sheet not found: %s", sid); return -1; }
        char sheet_id[48];
        snprintf(sheet_id, sizeof(sheet_id), "%s", sb->id);
        ZipEntry *e = ooxml_find_entry(d, sb->entry);
        if (!e) { snprintf(err, err_cap, "missing entry: %s", sb->entry); return -1; }
        if (op_xlsx_delete_row(e, row, err, err_cap) != 0) return -1;
        if (xlsx_reindex(d, err, err_cap) != 0) return -1;
        buf_puts(diff_out, "{\"op\":\"delete_row\",\"id\":"); buf_json_cstr(diff_out, sheet_id);
        buf_printf(diff_out, ",\"row\":%d}", row);
        return 0;
    }

    snprintf(err, err_cap, "unsupported xlsx op: %s", kind);
    return -1;
}

int xlsx_validate(const char *path, Buf *out) {
    const char *req[] = {
        "[Content_Types].xml", "_rels/.rels", "xl/workbook.xml", "xl/_rels/workbook.xml.rels"
    };
    return ooxml_validate_zip(path, req, 4, "xl/_rels/workbook.xml.rels", "xl/", out);
}
