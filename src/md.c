#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool is_fence_start(const char *s, size_t len) {
    return len >= 3 && ((s[0] == 96 && s[1] == 96 && s[2] == 96) ||
                        (s[0] == '~' && s[1] == '~' && s[2] == '~'));
}

static bool is_table_sep_line(const char *line, size_t len) {
    bool has_dash = false, has_pipe = false;
    for (size_t i = 0; i < len; i++) {
        char c = line[i];
        if (c == '|') has_pipe = true;
        else if (c == '-') has_dash = true;
        else if (c != ':' && c != ' ' && c != '\t' && c != '\r') return false;
    }
    return has_dash && has_pipe;
}

static bool is_table_row(const char *line, size_t len) {
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    return i < len && line[i] == '|';
}

static size_t next_line_end(const char *s, size_t len, size_t pos) {
    while (pos < len && s[pos] != '\n') pos++;
    return pos;
}

static void md_splice(Doc *d, size_t start, size_t end, const char *repl, size_t repl_len) {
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

int md_reindex(Doc *d) {
    doc_clear_blocks(d);
    const char *s = d->raw ? d->raw : "";
    size_t len = d->raw_len;
    size_t i = 0;
    int p_idx = 0, tbl_idx = 0;

    while (i < len) {
        size_t le = next_line_end(s, len, i);
        size_t lnext = (le < len) ? le + 1 : len;
        size_t t = i;
        while (t < le && (s[t] == ' ' || s[t] == '\t' || s[t] == '\r')) t++;
        if (t == le) { i = lnext; continue; }

        /* Fenced code block */
        if (is_fence_start(s + t, le - t)) {
            char fence = s[t];
            size_t bstart = i, j = lnext;
            while (j < len) {
                size_t jle = next_line_end(s, len, j);
                size_t jt = j;
                while (jt < jle && (s[jt] == ' ' || s[jt] == '\t')) jt++;
                size_t jnext = (jle < len) ? jle + 1 : len;
                if (jle - jt >= 3 && s[jt] == fence && s[jt+1] == fence && s[jt+2] == fence) {
                    j = jnext;
                    break;
                }
                j = jnext;
            }
            size_t bend = (j > bstart && s[j - 1] == '\n') ? j - 1 : j;
            Block b; memset(&b, 0, sizeof(b));
            snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
            snprintf(b.entry, sizeof(b.entry), "file");
            b.type = BLK_CODE;
            b.start = bstart; b.end = bend;
            b.text = dh_strndup(s + bstart, bend - bstart);
            b.text_len = bend - bstart;
            hash_hex12(b.text, b.text_len, b.hash);
            doc_add_block(d, &b);
            i = j;
            continue;
        }

        /* ATX Heading */
        if (s[t] == '#') {
            int lv = 0;
            size_t h = t;
            while (h < le && s[h] == '#' && lv < 6) { lv++; h++; }
            if (h < le && (s[h] == ' ' || s[h] == '\t')) {
                while (h < le && (s[h] == ' ' || s[h] == '\t')) h++;
                size_t te = le;
                while (te > h && (s[te - 1] == ' ' || s[te - 1] == '\r' || s[te - 1] == '#')) te--;
                Block b; memset(&b, 0, sizeof(b));
                snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
                snprintf(b.entry, sizeof(b.entry), "file");
                b.type = BLK_HEADING;
                b.level = lv;
                snprintf(b.style, sizeof(b.style), "Heading%d", lv);
                b.start = i; b.end = le;
                b.text = dh_strndup(s + h, te - h);
                b.text_len = te - h;
                hash_hex12(b.text, b.text_len, b.hash);
                doc_add_block(d, &b);
                i = lnext;
                continue;
            }
        }

        /* Markdown pipe table */
        if (is_table_row(s + i, le - i)) {
            int cur_tbl = tbl_idx++;
            int r_idx = 0;
            size_t j = i;
            while (j < len) {
                size_t jle = next_line_end(s, len, j);
                size_t jnext = (jle < len) ? jle + 1 : len;
                if (!is_table_row(s + j, jle - j)) break;
                if (is_table_sep_line(s + j, jle - j)) { j = jnext; continue; }
                size_t c = j;
                while (c < jle && s[c] != '|') c++;
                if (c < jle) c++;
                int c_idx = 0;
                while (c < jle) {
                    size_t next_pipe = c;
                    while (next_pipe < jle && s[next_pipe] != '|') next_pipe++;
                    if (next_pipe == jle) {
                        size_t chk = c;
                        while (chk < jle && (s[chk] == ' ' || s[chk] == '\t' || s[chk] == '\r')) chk++;
                        if (chk == jle) break;
                    }
                    size_t cs = c, ce = next_pipe;
                    while (cs < ce && (s[cs] == ' ' || s[cs] == '\t')) cs++;
                    while (ce > cs && (s[ce - 1] == ' ' || s[ce - 1] == '\t' || s[ce - 1] == '\r')) ce--;
                    Block b; memset(&b, 0, sizeof(b));
                    snprintf(b.id, sizeof(b.id), "tbl_%d_r%d_c%d", cur_tbl, r_idx, c_idx++);
                    snprintf(b.entry, sizeof(b.entry), "file");
                    b.type = BLK_CELL;
                    b.start = c; b.end = next_pipe;
                    b.text = dh_strndup(s + cs, ce - cs);
                    b.text_len = ce - cs;
                    hash_hex12(b.text, b.text_len, b.hash);
                    doc_add_block(d, &b);
                    c = (next_pipe < jle) ? next_pipe + 1 : jle;
                }
                r_idx++;
                j = jnext;
            }
            i = j;
            continue;
        }

        /* Paragraph / list */
        size_t bstart = i, bend = le, j = lnext;
        while (j < len) {
            size_t jle = next_line_end(s, len, j);
            size_t jt = j;
            while (jt < jle && (s[jt] == ' ' || s[jt] == '\t' || s[jt] == '\r')) jt++;
            if (jt == jle) break;
            if (s[jt] == '#' || is_table_row(s + j, jle - j) || is_fence_start(s + jt, jle - jt)) break;
            bend = jle;
            j = (jle < len) ? jle + 1 : len;
        }
        Block b; memset(&b, 0, sizeof(b));
        snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
        snprintf(b.entry, sizeof(b.entry), "file");
        b.type = (s[t] == '-' || s[t] == '*' || isdigit((unsigned char)s[t])) ? BLK_LIST : BLK_PARA;
        b.start = bstart; b.end = bend;
        b.text = dh_strndup(s + bstart, bend - bstart);
        b.text_len = bend - bstart;
        hash_hex12(b.text, b.text_len, b.hash);
        doc_add_block(d, &b);
        i = (bend < len) ? bend + 1 : len;
    }
    return 0;
}

int md_load(Doc *d, const char *path, char *err, size_t err_cap) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) { snprintf(err, err_cap, "failed to read file: %s", path); return -1; }
    d->raw = raw;
    d->raw_len = len;
    return md_reindex(d);
}

int md_save(Doc *d, char *err, size_t err_cap) {
    if (write_file_atomic(d->path, d->raw, d->raw_len) != 0) {
        snprintf(err, err_cap, "failed writing file: %s", d->path);
        return -1;
    }
    return 0;
}

int md_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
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
        size_t old_len = strlen(old_s), new_len = strlen(new_s);
        size_t cur_end = blk->end, cursor = 0;
        int count = 0;
        for (;;) {
            char *slice = dh_strndup(d->raw + blk->start, cur_end - blk->start);
            char *hit = (cursor <= cur_end - blk->start) ? strstr(slice + cursor, old_s) : NULL;
            if (!hit) { free(slice); break; }
            size_t off = (size_t)(hit - slice);
            free(slice);
            md_splice(d, blk->start + off, blk->start + off + old_len, new_s, new_len);
            cur_end = (size_t)((ssize_t)cur_end + ((ssize_t)new_len - (ssize_t)old_len));
            cursor = off + new_len;
            count++;
            if (!rep_all) break;
        }
        if (count == 0) { free(before_text); snprintf(err, err_cap, "old substring not found in %s", id); return -1; }
    } else if (strcmp(kind, "replace_block") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "replace_block requires 'text'"); return -1; }
        Buf rep; buf_init(&rep);
        if (blk->type == BLK_HEADING && blk->level > 0) {
            for (int k = 0; k < blk->level; k++) buf_putc(&rep, '#');
            buf_putc(&rep, ' ');
        }
        buf_puts(&rep, text);
        md_splice(d, blk->start, blk->end, rep.data, rep.len);
        buf_free(&rep);
    } else if (strcmp(kind, "set_cell") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "set_cell requires 'text'"); return -1; }
        if (blk->type != BLK_CELL) { free(before_text); snprintf(err, err_cap, "%s is not a table cell", id); return -1; }
        Buf rep; buf_init(&rep);
        buf_putc(&rep, ' '); buf_puts(&rep, text); buf_putc(&rep, ' ');
        md_splice(d, blk->start, blk->end, rep.data, rep.len);
        buf_free(&rep);
    } else if (strcmp(kind, "insert_after") == 0) {
        const char *text = json_obj_str(op, "text");
        const char *style = json_obj_str(op, "style");
        if (!text) { free(before_text); snprintf(err, err_cap, "insert_after requires 'text'"); return -1; }
        Buf ins; buf_init(&ins);
        buf_puts(&ins, "\n\n");
        if (style && strncasecmp(style, "Heading", 7) == 0 && isdigit((unsigned char)style[7])) {
            int lv = style[7] - '0';
            for (int k = 0; k < lv; k++) buf_putc(&ins, '#');
            buf_putc(&ins, ' ');
        }
        buf_puts(&ins, text);
        md_splice(d, blk->end, blk->end, ins.data, ins.len);
        buf_free(&ins);
    } else if (strcmp(kind, "delete") == 0) {
        size_t del_end = blk->end;
        while (del_end < d->raw_len && d->raw[del_end] == '\n') del_end++;
        md_splice(d, blk->start, del_end, "", 0);
    } else if (strcmp(kind, "replace_section") == 0) {
        size_t sec_s = 0, sec_e = 0;
        if (doc_section_range(d, target_id, &sec_s, &sec_e) != 0) {
            free(before_text); snprintf(err, err_cap, "section heading not found: %s", target_id); return -1;
        }
        size_t span_s = d->blocks[sec_s].end;
        size_t span_e = (sec_e < d->n_blocks) ? d->blocks[sec_e].start : d->raw_len;
        Buf rep; buf_init(&rep);
        JVal *jparas = json_obj_get(op, "paragraphs");
        const char *text = json_obj_str(op, "text");
        if (jparas && jparas->type == J_ARR) {
            for (size_t k = 0; k < jparas->len; k++) {
                if (jparas->items[k].type != J_STR) continue;
                buf_puts(&rep, "\n\n");
                buf_append(&rep, jparas->items[k].sval, jparas->items[k].slen);
            }
        } else if (text) {
            buf_puts(&rep, "\n\n");
            buf_puts(&rep, text);
        } else {
            buf_free(&rep); free(before_text);
            snprintf(err, err_cap, "replace_section requires 'paragraphs' or 'text'");
            return -1;
        }
        buf_puts(&rep, (sec_e < d->n_blocks) ? "\n\n" : "\n");
        md_splice(d, span_s, span_e, rep.data, rep.len);
        buf_free(&rep);
    } else {
        free(before_text);
        snprintf(err, err_cap, "op '%s' not supported on Markdown", kind);
        return -1;
    }

    md_reindex(d);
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

int md_validate(const char *path, Buf *out) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) {
        buf_puts(out, "{\"valid\":false,\"errors\":[\"cannot read file\"]}");
        return 1;
    }
    bool in_fence = false, has_nul = false;
    size_t i = 0;
    while (i < len) {
        if (raw[i] == '\0') has_nul = true;
        size_t le = next_line_end(raw, len, i);
        size_t t = i;
        while (t < le && (raw[t] == ' ' || raw[t] == '\t')) t++;
        if (is_fence_start(raw + t, le - t)) in_fence = !in_fence;
        i = (le < len) ? le + 1 : len;
    }
    free(raw);
    Buf errs; buf_init(&errs);
    int n_errs = 0;
    if (has_nul) { n_errs++; buf_json_cstr(&errs, "contains NUL bytes"); }
    if (in_fence) { if (n_errs++) buf_putc(&errs, ','); buf_json_cstr(&errs, "unclosed fenced code block"); }
    buf_printf(out, "{\"valid\":%s,\"bytes\":%zu,\"errors\":[%s]}",
               n_errs == 0 ? "true" : "false", len, errs.data ? errs.data : "");
    buf_free(&errs);
    return n_errs == 0 ? 0 : 1;
}
