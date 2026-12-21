#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static size_t html_find_gt(const char *s, size_t len, size_t pos) {
    char q = 0;
    for (size_t i = pos; i < len; i++) {
        if (q) { if (s[i] == q) q = 0; }
        else if (s[i] == '"' || s[i] == '\'') q = s[i];
        else if (s[i] == '>') return i;
    }
    return len;
}

static bool html_tag_eq(const char *s, size_t len, size_t pos, const char *name) {
    size_t n = strlen(name);
    if (pos + n > len) return false;
    if (strncasecmp(s + pos, name, n) != 0) return false;
    if (pos + n == len) return true;
    char c = s[pos + n];
    return c == '>' || c == '/' || isspace((unsigned char)c);
}

static size_t html_find_close(const char *s, size_t len, size_t open_s, const char *tag) {
    size_t gt = html_find_gt(s, len, open_s);
    if (gt >= len) return len;
    if (gt > open_s && s[gt - 1] == '/') return gt + 1;
    int depth = 1;
    size_t i = gt + 1;
    while (i < len && depth > 0) {
        if (s[i] != '<') { i++; continue; }
        if (i + 4 <= len && memcmp(s + i, "<!--", 4) == 0) {
            const char *e = strstr(s + i + 4, "-->");
            i = e ? (size_t)(e - s) + 3 : len;
            continue;
        }
        size_t cgt = html_find_gt(s, len, i);
        if (i + 1 < len && s[i + 1] == '/') {
            if (html_tag_eq(s, len, i + 2, tag)) {
                depth--;
                if (depth == 0) return cgt < len ? cgt + 1 : len;
            }
        } else if (i + 1 < len && !(cgt > i && s[cgt - 1] == '/')) {
            if (html_tag_eq(s, len, i + 1, tag)) depth++;
        }
        i = cgt < len ? cgt + 1 : len;
    }
    return len;
}

static char *html_strip_text(const char *s, size_t start, size_t end, size_t *out_len) {
    Buf b; buf_init(&b);
    size_t i = start;
    while (i < end) {
        if (s[i] == '<') {
            if (i + 4 <= end && memcmp(s + i, "<!--", 4) == 0) {
                const char *e = strstr(s + i + 4, "-->");
                i = e ? (size_t)(e - s) + 3 : end;
                continue;
            }
            size_t gt = html_find_gt(s, end, i);
            i = gt < end ? gt + 1 : end;
            continue;
        }
        size_t ts = i;
        while (i < end && s[i] != '<') i++;
        buf_xml_unescape(&b, s + ts, i - ts);
    }
    if (!b.data) buf_puts(&b, "");
    if (out_len) *out_len = b.len;
    return b.data;
}

static void html_splice(Doc *d, size_t start, size_t end, const char *repl, size_t repl_len) {
    size_t tail = d->raw_len - end;
    size_t nsz = start + repl_len + tail;
    char *nb = malloc(nsz + 1);
    memcpy(nb, d->raw, start);
    if (repl_len > 0) memcpy(nb + start, repl, repl_len);
    if (tail > 0) memcpy(nb + start + repl_len, d->raw + end, tail);
    nb[nsz] = '\0';
    free(d->raw);
    d->raw = nb;
    d->raw_len = nsz;
}

int html_reindex(Doc *d) {
    doc_clear_blocks(d);
    const char *s = d->raw ? d->raw : "";
    size_t len = d->raw_len, i = 0;
    int p_idx = 0, tbl_idx = 0;

    while (i < len) {
        if (s[i] != '<') { i++; continue; }
        if (i + 4 <= len && memcmp(s + i, "<!--", 4) == 0) {
            const char *e = strstr(s + i + 4, "-->");
            i = e ? (size_t)(e - s) + 3 : len;
            continue;
        }
        if (i + 1 >= len || s[i + 1] == '/' || s[i + 1] == '!') {
            size_t gt = html_find_gt(s, len, i);
            i = gt < len ? gt + 1 : len;
            continue;
        }
        if (html_tag_eq(s, len, i + 1, "script")) { i = html_find_close(s, len, i, "script"); continue; }
        if (html_tag_eq(s, len, i + 1, "style"))  { i = html_find_close(s, len, i, "style");  continue; }

        /* Headings h1..h6 */
        if ((s[i + 1] == 'h' || s[i + 1] == 'H') && i + 2 < len &&
            s[i + 2] >= '1' && s[i + 2] <= '6') {
            char tname[3] = { s[i + 1], s[i + 2], '\0' };
            if (html_tag_eq(s, len, i + 1, tname)) {
                size_t ee = html_find_close(s, len, i, tname);
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
                snprintf(b.entry, sizeof(b.entry), "file");
                b.type = BLK_HEADING;
                b.level = s[i + 2] - '0';
                snprintf(b.style, sizeof(b.style), "h%d", b.level);
                b.start = i; b.end = ee;
                b.text = html_strip_text(s, i, ee, &b.text_len);
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
                i = ee;
                continue;
            }
        }

        /* Table */
        if (html_tag_eq(s, len, i + 1, "table")) {
            size_t te = html_find_close(s, len, i, "table");
            int cur_tbl = tbl_idx++;
            Block tb; memset(&tb, 0, sizeof(tb));
            snprintf(tb.id, sizeof(tb.id), "tbl_%d", cur_tbl);
            snprintf(tb.entry, sizeof(tb.entry), "file");
            tb.type = BLK_TABLE;
            tb.start = i; tb.end = te;
            tb.text = html_strip_text(s, i, te, &tb.text_len);
            hash_hex12(tb.text, tb.text_len, tb.hash);
            doc_add_block(d, &tb);

            int r_idx = 0;
            size_t ti = html_find_gt(s, te, i) + 1;
            while (ti < te) {
                if (s[ti] == '<' && ti + 1 < te && s[ti + 1] != '/' && html_tag_eq(s, te, ti + 1, "tr")) {
                    size_t re = html_find_close(s, te, ti, "tr");
                    int c_idx = 0;
                    size_t ri = html_find_gt(s, re, ti) + 1;
                    while (ri < re) {
                        if (s[ri] == '<' && ri + 1 < re && s[ri + 1] != '/' &&
                            (html_tag_eq(s, re, ri + 1, "td") || html_tag_eq(s, re, ri + 1, "th"))) {
                            const char *ctag = html_tag_eq(s, re, ri + 1, "th") ? "th" : "td";
                            size_t ce = html_find_close(s, re, ri, ctag);
                            Block b; memset(&b, 0, sizeof(b));
                            snprintf(b.id, sizeof(b.id), "tbl_%d_r%d_c%d", cur_tbl, r_idx, c_idx++);
                            snprintf(b.entry, sizeof(b.entry), "file");
                            b.type = BLK_CELL;
                            snprintf(b.style, sizeof(b.style), "%s", ctag);
                            b.start = ri; b.end = ce;
                            b.text = html_strip_text(s, ri, ce, &b.text_len);
                            hash_hex12(b.text, b.text_len, b.hash);
                            doc_add_block(d, &b);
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

        /* Block elements: p, li, blockquote, pre */
        const char *btags[] = { "p", "li", "blockquote", "pre" };
        BlockType   btypes[] = { BLK_PARA, BLK_LIST, BLK_QUOTE, BLK_CODE };
        bool matched = false;
        for (int k = 0; k < 4; k++) {
            if (html_tag_eq(s, len, i + 1, btags[k])) {
                size_t ee = html_find_close(s, len, i, btags[k]);
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
                snprintf(b.entry, sizeof(b.entry), "file");
                b.type = btypes[k];
                snprintf(b.style, sizeof(b.style), "%s", btags[k]);
                b.start = i; b.end = ee;
                b.text = html_strip_text(s, i, ee, &b.text_len);
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
                i = ee;
                matched = true;
                break;
            }
        }
        if (matched) continue;

        size_t gt = html_find_gt(s, len, i);
        i = gt < len ? gt + 1 : len;
    }
    return 0;
}

int html_load(Doc *d, const char *path, char *err, size_t err_cap) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) { snprintf(err, err_cap, "failed to read HTML file: %s", path); return -1; }
    d->raw = raw;
    d->raw_len = len;
    return html_reindex(d);
}

int html_save(Doc *d, char *err, size_t err_cap) {
    if (write_file_atomic(d->path, d->raw, d->raw_len) != 0) {
        snprintf(err, err_cap, "failed writing HTML file: %s", d->path);
        return -1;
    }
    return 0;
}

static int html_replace_inner(Doc *d, Block *blk, const char *new_text) {
    size_t open_gt = html_find_gt(d->raw, blk->end, blk->start);
    if (open_gt >= blk->end) return -1;
    size_t close_lt = blk->end;
    while (close_lt > open_gt && d->raw[close_lt - 1] != '<') close_lt--;
    if (close_lt <= open_gt) return -1;
    close_lt--;

    Buf esc; buf_init(&esc);
    buf_xml_escape(&esc, new_text, strlen(new_text));
    html_splice(d, open_gt + 1, close_lt, esc.data ? esc.data : "", esc.len);
    buf_free(&esc);
    return 0;
}

int html_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
                  char *err, size_t err_cap) {
    (void)opts;
    const char *kind = json_obj_str(op, "op");
    const char *id = json_obj_str(op, "id");
    const char *exp_hash = json_obj_str(op, "expected_hash");
    if (!kind || !id) { snprintf(err, err_cap, "patch op missing 'op' or 'id'"); return -1; }

    Block *blk = doc_find_block(d, id);
    if (!blk) { snprintf(err, err_cap, "block not found: %s", id); return -1; }
    if (exp_hash && exp_hash[0] && strcmp(blk->hash, exp_hash) != 0) {
        snprintf(err, err_cap, "hash conflict on %s: expected %s, actual %s", id, exp_hash, blk->hash);
        return -1;
    }

    char *before_text = dh_strdup(blk->text);
    char  before_hash[13]; memcpy(before_hash, blk->hash, 13);
    char  target_id[48]; snprintf(target_id, sizeof(target_id), "%s", blk->id);

    if (strcmp(kind, "replace_text") == 0) {
        const char *old_s = json_obj_str(op, "old");
        const char *new_s = json_obj_str(op, "new");
        bool rep_all = json_obj_bool(op, "replace_all", false);
        if (!old_s || !new_s || !old_s[0]) { free(before_text); snprintf(err, err_cap, "replace_text requires non-empty 'old' and 'new'"); return -1; }
        Buf esc_old, esc_new; buf_init(&esc_old); buf_init(&esc_new);
        buf_xml_escape(&esc_old, old_s, strlen(old_s));
        buf_xml_escape(&esc_new, new_s, strlen(new_s));
        size_t open_gt = html_find_gt(d->raw, blk->end, blk->start);
        size_t inner_s = open_gt + 1, cur_end = blk->end, cursor = 0;
        int count = 0;
        for (;;) {
            char *slice = dh_strndup(d->raw + inner_s, cur_end - inner_s);
            char *hit = (cursor <= cur_end - inner_s) ? strstr(slice + cursor, esc_old.data) : NULL;
            if (!hit) { free(slice); break; }
            size_t off = (size_t)(hit - slice);
            free(slice);
            html_splice(d, inner_s + off, inner_s + off + esc_old.len, esc_new.data, esc_new.len);
            cur_end = (size_t)((ssize_t)cur_end + ((ssize_t)esc_new.len - (ssize_t)esc_old.len));
            cursor = off + esc_new.len;
            count++;
            if (!rep_all) break;
        }
        buf_free(&esc_old); buf_free(&esc_new);
        if (count == 0) { free(before_text); snprintf(err, err_cap, "old substring not found in %s", id); return -1; }
    } else if (strcmp(kind, "replace_block") == 0 || strcmp(kind, "set_cell") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "%s requires 'text'", kind); return -1; }
        if (strcmp(kind, "set_cell") == 0 && blk->type != BLK_CELL) {
            free(before_text); snprintf(err, err_cap, "%s is not a table cell", id); return -1;
        }
        if (html_replace_inner(d, blk, text) != 0) {
            free(before_text); snprintf(err, err_cap, "failed replacing HTML block %s", id); return -1;
        }
    } else if (strcmp(kind, "insert_after") == 0) {
        const char *text = json_obj_str(op, "text");
        const char *style = json_obj_str(op, "style");
        if (!text) { free(before_text); snprintf(err, err_cap, "insert_after requires 'text'"); return -1; }
        const char *tag = (style && style[0]) ? style : "p";
        Buf ins; buf_init(&ins);
        buf_printf(&ins, "\n<%s>", tag);
        buf_xml_escape(&ins, text, strlen(text));
        buf_printf(&ins, "</%s>", tag);
        html_splice(d, blk->end, blk->end, ins.data, ins.len);
        buf_free(&ins);
    } else if (strcmp(kind, "delete") == 0) {
        html_splice(d, blk->start, blk->end, "", 0);
    } else if (strcmp(kind, "replace_section") == 0) {
        size_t sec_s = 0, sec_e = 0;
        if (doc_section_range(d, target_id, &sec_s, &sec_e) != 0) {
            free(before_text); snprintf(err, err_cap, "section heading not found: %s", target_id); return -1;
        }
        size_t span_s = d->blocks[sec_s].end;
        size_t span_e = span_s;
        if (sec_e > sec_s + 1) {
            for (size_t k = sec_s + 1; k < sec_e; k++) {
                if (d->blocks[k].end > span_e) span_e = d->blocks[k].end;
            }
        }
        Buf rep; buf_init(&rep);
        JVal *jparas = json_obj_get(op, "paragraphs");
        const char *text = json_obj_str(op, "text");
        if (jparas && jparas->type == J_ARR) {
            for (size_t k = 0; k < jparas->len; k++) {
                if (jparas->items[k].type != J_STR) continue;
                buf_puts(&rep, "\n<p>");
                buf_xml_escape(&rep, jparas->items[k].sval, jparas->items[k].slen);
                buf_puts(&rep, "</p>");
            }
        } else if (text) {
            buf_puts(&rep, "\n<p>");
            buf_xml_escape(&rep, text, strlen(text));
            buf_puts(&rep, "</p>");
        } else {
            buf_free(&rep); free(before_text);
            snprintf(err, err_cap, "replace_section requires 'paragraphs' or 'text'");
            return -1;
        }
        html_splice(d, span_s, span_e, rep.data, rep.len);
        buf_free(&rep);
    } else {
        free(before_text);
        snprintf(err, err_cap, "op '%s' not supported on HTML", kind);
        return -1;
    }

    html_reindex(d);
    Block *after = doc_find_block(d, target_id);
    buf_puts(diff_out, "{\"op\":"); buf_json_cstr(diff_out, kind);
    buf_puts(diff_out, ",\"id\":"); buf_json_cstr(diff_out, target_id);
    buf_puts(diff_out, ",\"before\":"); buf_json_cstr(diff_out, before_text);
    buf_puts(diff_out, ",\"before_hash\":"); buf_json_cstr(diff_out, before_hash);
    if (strcmp(kind, "delete") == 0 || !after) {
        buf_puts(diff_out, ",\"after\":null,\"after_hash\":null}");
    } else {
        buf_puts(diff_out, ",\"after\":"); buf_json_cstr(diff_out, after->text);
        buf_puts(diff_out, ",\"after_hash\":"); buf_json_cstr(diff_out, after->hash);
        buf_putc(diff_out, '}');
    }
    free(before_text);
    return 0;
}

int html_validate(const char *path, Buf *out) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) {
        buf_puts(out, "{\"valid\":false,\"errors\":[\"cannot read file\"]}");
        return 1;
    }
    bool has_nul = false, unclosed_tag = false;
    for (size_t i = 0; i < len; i++) {
        if (raw[i] == '\0') has_nul = true;
        if (raw[i] == '<') {
            size_t gt = html_find_gt(raw, len, i);
            if (gt >= len) { unclosed_tag = true; break; }
            i = gt;
        }
    }
    free(raw);
    Buf errs; buf_init(&errs);
    int n_errs = 0;
    if (has_nul) { n_errs++; buf_json_cstr(&errs, "contains NUL bytes"); }
    if (unclosed_tag) { if (n_errs++) buf_putc(&errs, ','); buf_json_cstr(&errs, "unterminated HTML tag"); }
    buf_printf(out, "{\"valid\":%s,\"bytes\":%zu,\"errors\":[%s]}",
               n_errs == 0 ? "true" : "false", len, errs.data ? errs.data : "");
    buf_free(&errs);
    return n_errs == 0 ? 0 : 1;
}
