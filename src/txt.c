#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t txt_line_end(const char *s, size_t len, size_t pos) {
    while (pos < len && s[pos] != '\n') pos++;
    return pos;
}

static bool is_all_caps_heading(const char *s, size_t len) {
    if (len == 0 || len > 80) return false;
    bool has_alpha = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n') return false;
        if (islower(c)) return false;
        if (isupper(c)) has_alpha = true;
    }
    return has_alpha;
}

static void txt_splice(Doc *d, size_t start, size_t end, const char *repl, size_t repl_len) {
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

int txt_reindex(Doc *d) {
    doc_clear_blocks(d);
    const char *s = d->raw ? d->raw : "";
    size_t len = d->raw_len, i = 0;
    int p_idx = 0;

    while (i < len) {
        size_t le = txt_line_end(s, len, i);
        size_t lnext = (le < len) ? le + 1 : len;
        size_t t = i;
        while (t < le && (s[t] == ' ' || s[t] == '\t' || s[t] == '\r')) t++;
        if (t == le) { i = lnext; continue; }

        size_t bstart = i, bend = le, j = lnext;
        while (j < len) {
            size_t jle = txt_line_end(s, len, j);
            size_t jt = j;
            while (jt < jle && (s[jt] == ' ' || s[jt] == '\t' || s[jt] == '\r')) jt++;
            if (jt == jle) break;
            bend = jle;
            j = (jle < len) ? jle + 1 : len;
        }
        Block b; memset(&b, 0, sizeof(b));
        snprintf(b.id, sizeof(b.id), "p_%d", p_idx++);
        snprintf(b.entry, sizeof(b.entry), "file");
        b.start = bstart; b.end = bend;
        b.text = dh_strndup(s + bstart, bend - bstart);
        b.text_len = bend - bstart;
        if (is_all_caps_heading(b.text, b.text_len)) {
            b.type = BLK_HEADING;
            b.level = 1;
        } else {
            b.type = BLK_PARA;
        }
        hash_hex12(b.text, b.text_len, b.hash);
        doc_add_block(d, &b);
        i = (bend < len) ? bend + 1 : len;
    }
    return 0;
}

int txt_load(Doc *d, const char *path, char *err, size_t err_cap) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) { snprintf(err, err_cap, "failed to read text file: %s", path); return -1; }
    d->raw = raw;
    d->raw_len = len;
    return txt_reindex(d);
}

int txt_save(Doc *d, char *err, size_t err_cap) {
    if (write_file_atomic(d->path, d->raw, d->raw_len) != 0) {
        snprintf(err, err_cap, "failed writing text file: %s", d->path);
        return -1;
    }
    return 0;
}

int txt_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out,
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
            txt_splice(d, blk->start + off, blk->start + off + old_len, new_s, new_len);
            cur_end = (size_t)((ssize_t)cur_end + ((ssize_t)new_len - (ssize_t)old_len));
            cursor = off + new_len;
            count++;
            if (!rep_all) break;
        }
        if (count == 0) { free(before_text); snprintf(err, err_cap, "old substring not found in %s", id); return -1; }
    } else if (strcmp(kind, "replace_block") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "replace_block requires 'text'"); return -1; }
        txt_splice(d, blk->start, blk->end, text, strlen(text));
    } else if (strcmp(kind, "insert_after") == 0) {
        const char *text = json_obj_str(op, "text");
        if (!text) { free(before_text); snprintf(err, err_cap, "insert_after requires 'text'"); return -1; }
        Buf ins; buf_init(&ins);
        buf_puts(&ins, "\n\n");
        buf_puts(&ins, text);
        txt_splice(d, blk->end, blk->end, ins.data, ins.len);
        buf_free(&ins);
    } else if (strcmp(kind, "delete") == 0) {
        size_t del_end = blk->end;
        while (del_end < d->raw_len && d->raw[del_end] == '\n') del_end++;
        txt_splice(d, blk->start, del_end, "", 0);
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
        txt_splice(d, span_s, span_e, rep.data, rep.len);
        buf_free(&rep);
    } else {
        free(before_text);
        snprintf(err, err_cap, "op '%s' not supported on TXT", kind);
        return -1;
    }

    txt_reindex(d);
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

int txt_validate(const char *path, Buf *out) {
    size_t len = 0;
    char *raw = read_entire_file(path, &len);
    if (!raw) {
        buf_puts(out, "{\"valid\":false,\"errors\":[\"cannot read file\"]}");
        return 1;
    }
    bool has_nul = false;
    for (size_t i = 0; i < len; i++) if (raw[i] == '\0') { has_nul = true; break; }
    free(raw);
    buf_printf(out, "{\"valid\":%s,\"bytes\":%zu,\"errors\":[%s]}",
               has_nul ? "false" : "true", len, has_nul ? "\"contains NUL bytes\"" : "");
    return has_nul ? 1 : 0;
}
