#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void emit_preview(Buf *b, const char *s, size_t len) {
    size_t n = len > 80 ? 80 : len;
    buf_json_str(b, s, n);
}

static void emit_block_json(Buf *out, const Doc *d, const Block *b, bool include_xml) {
    buf_puts(out, "{\"id\":"); buf_json_cstr(out, b->id);
    buf_puts(out, ",\"type\":"); buf_json_cstr(out, block_type_name(b->type));
    if (b->level > 0 && b->type == BLK_HEADING) buf_printf(out, ",\"level\":%d", b->level);
    if (d->kind == DOC_XLSX && b->type == BLK_CELL && b->style[0] == '=') {
        buf_puts(out, ",\"formula\":"); buf_json_cstr(out, b->style);
    } else if (b->style[0]) {
        buf_puts(out, ",\"style\":"); buf_json_cstr(out, b->style);
    }
    buf_puts(out, ",\"hash\":"); buf_json_cstr(out, b->hash);
    if (b->author[0] && b->type != BLK_SHEET) { buf_puts(out, ",\"author\":"); buf_json_cstr(out, b->author); }
    if (b->date[0] && b->type != BLK_SHEET)   { buf_puts(out, ",\"date\":"); buf_json_cstr(out, b->date); }
    if (b->col_span > 1) buf_printf(out, ",\"col_span\":%d", b->col_span);
    if (b->v_merge[0]) { buf_puts(out, ",\"v_merge\":"); buf_json_cstr(out, b->v_merge); }
    if (b->has_tracked_changes) buf_puts(out, ",\"has_tracked_changes\":true");
    buf_puts(out, ",\"text\":"); buf_json_str(out, b->text, b->text_len);
    if (include_xml) {
        const char *raw = NULL;
        size_t rlen = 0;
        if (is_ooxml_kind(d->kind)) raw = (const char *)docx_get_entry_buf(d, b->entry, &rlen);
        else { raw = d->raw; rlen = d->raw_len; }
        if (raw && b->end <= rlen && b->end >= b->start) {
            buf_puts(out, ",\"xml\":");
            buf_json_str(out, raw + b->start, b->end - b->start);
        }
    }
    buf_putc(out, '}');
}

int cmd_outline(const char *path, Buf *out) {
    Doc d;
    char err[256] = "";
    if (doc_load(&d, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    int n_headings = 0, n_paras = 0, n_tables = 0, n_cells = 0, n_words = 0;
    Buf headings, parts, revs, sheets, pptx_blocks;
    buf_init(&headings); buf_init(&parts); buf_init(&revs); buf_init(&sheets); buf_init(&pptx_blocks);
    int h_cnt = 0, p_cnt = 0, s_cnt = 0, pb_cnt = 0;

    for (size_t i = 0; i < d.n_blocks; i++) {
        Block *b = &d.blocks[i];
        if (b->type == BLK_TABLE) { n_tables++; continue; }
        if (b->type == BLK_SHEET) {
            if (s_cnt++) buf_putc(&sheets, ',');
            buf_puts(&sheets, "{\"id\":"); buf_json_cstr(&sheets, b->id);
            buf_puts(&sheets, ",\"name\":"); buf_json_cstr(&sheets, b->author);
            buf_puts(&sheets, ",\"entry\":"); buf_json_cstr(&sheets, b->entry);
            buf_puts(&sheets, ",\"dimension\":"); buf_json_cstr(&sheets, b->style);
            buf_printf(&sheets, ",\"rows\":%d,\"cols\":%d", b->level, atoi(b->date));
            buf_puts(&sheets, ",\"headers\":"); emit_preview(&sheets, b->text, b->text_len);
            buf_puts(&sheets, ",\"hash\":"); buf_json_cstr(&sheets, b->hash);
            buf_putc(&sheets, '}');
            continue;
        }
        n_words += count_words(b->text, b->text_len);
        if (b->type == BLK_HEADING) {
            n_headings++;
            if (h_cnt++) buf_putc(&headings, ',');
            buf_puts(&headings, "{\"id\":"); buf_json_cstr(&headings, b->id);
            buf_printf(&headings, ",\"level\":%d,\"text\":", b->level);
            buf_json_str(&headings, b->text, b->text_len);
            buf_puts(&headings, ",\"hash\":"); buf_json_cstr(&headings, b->hash);
            buf_putc(&headings, '}');
        } else if (b->type == BLK_PARA || b->type == BLK_CODE || b->type == BLK_LIST || b->type == BLK_QUOTE) {
            n_paras++;
        } else if (b->type == BLK_CELL) {
            n_cells++;
        } else {
            if (p_cnt++) buf_putc(&parts, ',');
            buf_puts(&parts, "{\"id\":"); buf_json_cstr(&parts, b->id);
            buf_puts(&parts, ",\"type\":"); buf_json_cstr(&parts, block_type_name(b->type));
            buf_puts(&parts, ",\"entry\":"); buf_json_cstr(&parts, b->entry);
            buf_puts(&parts, ",\"preview\":"); emit_preview(&parts, b->text, b->text_len);
            buf_puts(&parts, ",\"hash\":"); buf_json_cstr(&parts, b->hash);
            if (b->author[0]) { buf_puts(&parts, ",\"author\":"); buf_json_cstr(&parts, b->author); }
            buf_putc(&parts, '}');
        }
        if (d.kind == DOC_PPTX && (b->type == BLK_HEADING || b->type == BLK_PARA || b->type == BLK_CELL)) {
            if (pb_cnt++) buf_putc(&pptx_blocks, ',');
            buf_puts(&pptx_blocks, "{\"id\":"); buf_json_cstr(&pptx_blocks, b->id);
            buf_puts(&pptx_blocks, ",\"type\":"); buf_json_cstr(&pptx_blocks, block_type_name(b->type));
            buf_puts(&pptx_blocks, ",\"entry\":"); buf_json_cstr(&pptx_blocks, b->entry);
            buf_puts(&pptx_blocks, ",\"preview\":"); emit_preview(&pptx_blocks, b->text, b->text_len);
            buf_puts(&pptx_blocks, ",\"hash\":"); buf_json_cstr(&pptx_blocks, b->hash);
            buf_putc(&pptx_blocks, '}');
        }
    }

    for (size_t i = 0; i < d.n_revisions; i++) {
        TrackedChange *tc = &d.revisions[i];
        if (i) buf_putc(&revs, ',');
        buf_puts(&revs, "{\"id\":"); buf_json_cstr(&revs, tc->id);
        buf_puts(&revs, ",\"type\":"); buf_json_cstr(&revs, tc->type);
        buf_puts(&revs, ",\"author\":"); buf_json_cstr(&revs, tc->author);
        buf_puts(&revs, ",\"date\":"); buf_json_cstr(&revs, tc->date);
        buf_puts(&revs, ",\"text\":"); buf_json_cstr(&revs, tc->text);
        buf_putc(&revs, '}');
    }

    buf_puts(out, "{\"format\":");
    buf_json_cstr(out, doc_kind_name(d.kind));
    buf_printf(out, ",\"counts\":{\"blocks\":%zu,\"headings\":%d,\"paragraphs\":%d,\"tables\":%d,\"cells\":%d,\"parts\":%d,\"words\":%d,\"tracked_changes\":%zu}",
               d.n_blocks, n_headings, n_paras, n_tables, n_cells, p_cnt, n_words, d.n_revisions);
    buf_printf(out, ",\"headings\":[%s],\"parts\":[%s],\"tracked_changes\":[%s]",
               headings.data ? headings.data : "",
               parts.data ? parts.data : "",
               revs.data ? revs.data : "");
    if (d.kind == DOC_XLSX) {
        buf_printf(out, ",\"sheets\":[%s]", sheets.data ? sheets.data : "");
    }
    if (d.kind == DOC_PPTX) {
        buf_printf(out, ",\"blocks\":[%s]", pptx_blocks.data ? pptx_blocks.data : "");
    }
    buf_putc(out, '}');

    buf_free(&headings); buf_free(&parts); buf_free(&revs); buf_free(&sheets); buf_free(&pptx_blocks);
    doc_free(&d);
    return 0;
}

int cmd_read(const char *path, const char **ids, size_t n_ids, bool include_xml, bool section_mode, Buf *out) {
    Doc d;
    char err[256] = "";
    if (doc_load(&d, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    buf_puts(out, "{\"blocks\":[");
    bool missing = false;
    int emitted = 0;

    if (section_mode) {
        for (size_t i = 0; i < n_ids; i++) {
            size_t s = 0, e = 0;
            if (doc_section_range(&d, ids[i], &s, &e) != 0) {
                missing = true;
                if (emitted++) buf_putc(out, ',');
                buf_puts(out, "{\"id\":"); buf_json_cstr(out, ids[i]);
                buf_puts(out, ",\"error\":\"section heading not found\"}");
                continue;
            }
            for (size_t k = s; k < e; k++) {
                if (d.blocks[k].type == BLK_TABLE) continue;
                if (emitted++) buf_putc(out, ',');
                emit_block_json(out, &d, &d.blocks[k], include_xml);
            }
        }
    } else {
        for (size_t i = 0; i < n_ids; i++) {
            /* Special XLSX selectors: "sheet1" (entire sheet) or "sheet1!1:5" (row range) */
            if (d.kind == DOC_XLSX) {
                const char *bang = strchr(ids[i], '!');
                const char *colon = bang ? strchr(bang + 1, ':') : NULL;
                if (bang && colon) {
                    char sref[64];
                    size_t sl = (size_t)(bang - ids[i]);
                    if (sl >= sizeof(sref)) sl = sizeof(sref) - 1;
                    memcpy(sref, ids[i], sl); sref[sl] = '\0';
                    int r1 = atoi(bang + 1);
                    int r2 = atoi(colon + 1);
                    Block *sb = doc_find_block(&d, sref);
                    if (!sb || sb->type != BLK_SHEET || r1 <= 0 || r2 < r1) {
                        missing = true;
                        if (emitted++) buf_putc(out, ',');
                        buf_puts(out, "{\"id\":"); buf_json_cstr(out, ids[i]);
                        buf_puts(out, ",\"error\":\"invalid sheet or row range\"}");
                        continue;
                    }
                    for (size_t k = 0; k < d.n_blocks; k++) {
                        Block *cb = &d.blocks[k];
                        if (cb->type == BLK_CELL && strcmp(cb->entry, sb->entry) == 0 &&
                            cb->level >= r1 && cb->level <= r2) {
                            if (emitted++) buf_putc(out, ',');
                            emit_block_json(out, &d, cb, include_xml);
                        }
                    }
                    continue;
                }
                if (!bang) {
                    Block *sb = doc_find_block(&d, ids[i]);
                    if (sb && sb->type == BLK_SHEET) {
                        for (size_t k = 0; k < d.n_blocks; k++) {
                            Block *cb = &d.blocks[k];
                            if (cb->type == BLK_CELL && strcmp(cb->entry, sb->entry) == 0) {
                                if (emitted++) buf_putc(out, ',');
                                emit_block_json(out, &d, cb, include_xml);
                            }
                        }
                        continue;
                    }
                }
            }

            if (emitted++) buf_putc(out, ',');
            Block *b = doc_find_block(&d, ids[i]);
            if (!b) {
                missing = true;
                buf_puts(out, "{\"id\":"); buf_json_cstr(out, ids[i]);
                buf_puts(out, ",\"error\":\"not found\"}");
                continue;
            }
            emit_block_json(out, &d, b, include_xml);
        }
    }

    buf_puts(out, "]}");
    doc_free(&d);
    return missing ? 1 : 0;
}

static bool ci_strstr(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (nl == 0) return true;
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) k++;
        if (k == nl) return true;
    }
    return false;
}

int cmd_search(const char *path, const char *query, bool use_regex, Buf *out) {
    Doc d;
    char err[256] = "";
    if (doc_load(&d, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    regex_t re;
    if (use_regex) {
        int rc = regcomp(&re, query, REG_EXTENDED | REG_ICASE);
        if (rc != 0) {
            char rerr[128]; regerror(rc, &re, rerr, sizeof(rerr));
            buf_puts(out, "{\"error\":"); buf_json_cstr(out, rerr); buf_putc(out, '}');
            doc_free(&d);
            return 1;
        }
    }

    buf_puts(out, "{\"query\":"); buf_json_cstr(out, query);
    buf_puts(out, ",\"matches\":[");
    int count = 0;
    for (size_t i = 0; i < d.n_blocks; i++) {
        Block *b = &d.blocks[i];
        if (b->type == BLK_TABLE || b->type == BLK_SHEET) continue;
        bool hit = use_regex ? (regexec(&re, b->text, 0, NULL, 0) == 0)
                             : ci_strstr(b->text, query);
        if (!hit && d.kind == DOC_XLSX && b->style[0] == '=') {
            hit = use_regex ? (regexec(&re, b->style, 0, NULL, 0) == 0)
                            : ci_strstr(b->style, query);
        }
        if (!hit) continue;
        if (count++) buf_putc(out, ',');
        buf_puts(out, "{\"id\":"); buf_json_cstr(out, b->id);
        buf_puts(out, ",\"type\":"); buf_json_cstr(out, block_type_name(b->type));
        buf_puts(out, ",\"hash\":"); buf_json_cstr(out, b->hash);
        if (d.kind == DOC_XLSX && b->style[0] == '=') {
            buf_puts(out, ",\"formula\":"); buf_json_cstr(out, b->style);
        }
        buf_puts(out, ",\"snippet\":"); emit_preview(out, b->text, b->text_len);
        buf_putc(out, '}');
    }
    buf_printf(out, "],\"count\":%d}", count);

    if (use_regex) regfree(&re);
    doc_free(&d);
    return 0;
}

int cmd_patch(const char *path, const JVal *ops_json, Buf *out) {
    PatchOpts opts = { .track_changes = false, .author = NULL, .date = NULL };
    const JVal *ops = ops_json;
    if (ops && ops->type == J_OBJ) {
        opts.track_changes = json_obj_bool(ops, "track_changes", false);
        opts.author = json_obj_str(ops, "author");
        opts.date = json_obj_str(ops, "date");
        JVal *inner = json_obj_get(ops, "ops");
        if (inner) ops = inner;
    }
    if (!ops || ops->type != J_ARR || ops->len == 0) {
        buf_puts(out, "{\"ok\":false,\"error\":\"patch ops must be a non-empty JSON array\"}");
        return 1;
    }

    Doc d;
    char err[256] = "";
    if (doc_load(&d, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    Buf diffs; buf_init(&diffs);
    for (size_t i = 0; i < ops->len; i++) {
        if (i) buf_putc(&diffs, ',');
        int rc = -1;
        switch (d.kind) {
            case DOC_DOCX: rc = docx_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err)); break;
            case DOC_PPTX: rc = pptx_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err)); break;
            case DOC_XLSX: rc = xlsx_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err)); break;
            case DOC_HTML: rc = html_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err)); break;
            case DOC_TXT:  rc = txt_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err));  break;
            case DOC_MD:   rc = md_apply_op(&d, &ops->items[i], &opts, &diffs, err, sizeof(err));   break;
        }
        if (rc != 0) {
            buf_puts(out, "{\"ok\":false,\"aborted\":true,\"failed_op_index\":");
            buf_printf(out, "%zu,\"error\":", i);
            buf_json_cstr(out, err);
            buf_putc(out, '}');
            buf_free(&diffs);
            doc_free(&d);
            return (strncmp(err, "hash conflict", 13) == 0) ? 2 : 1;
        }
    }

    int version = 0;
    if (history_save_snapshot(path, (int)ops->len, &version, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        buf_free(&diffs);
        doc_free(&d);
        return 1;
    }

    if (doc_save(&d, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        buf_free(&diffs);
        doc_free(&d);
        return 1;
    }

    buf_printf(out, "{\"ok\":true,\"applied\":%zu,\"snapshot_version\":%d,\"changes\":[%s]}",
               ops->len, version, diffs.data ? diffs.data : "");
    buf_free(&diffs);
    doc_free(&d);
    return 0;
}

int cmd_validate(const char *path, Buf *out) {
    if (access(path, R_OK) != 0) {
        buf_puts(out, "{\"valid\":false,\"errors\":[\"cannot read file\"]}");
        return 1;
    }
    int rc = 1;
    switch (detect_doc_kind(path)) {
        case DOC_DOCX: rc = docx_validate(path, out); break;
        case DOC_PPTX: rc = pptx_validate(path, out); break;
        case DOC_XLSX: rc = xlsx_validate(path, out); break;
        case DOC_HTML: rc = html_validate(path, out); break;
        case DOC_TXT:  rc = txt_validate(path, out);  break;
        case DOC_MD:   rc = md_validate(path, out);   break;
    }
    return (rc == 0) ? 0 : 2;
}

static char *read_stdin_all(size_t *out_len) {
    Buf b; buf_init(&b);
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), stdin)) > 0) buf_append(&b, tmp, n);
    if (!b.data) buf_puts(&b, "");
    if (out_len) *out_len = b.len;
    return b.data;
}

static void usage(FILE *stream) {
    fprintf(stream,
        "docpatch " DOCPATCH_VERSION " - lossless, zero-dependency C11 document engine\n"
        "Formats: .docx .pptx .xlsx .html .md .txt\n"
        "\n"
        "Usage:\n"
        "  docpatch outline  <file>\n"
        "  docpatch read     <file> [--xml] [--section|-s] <id> [id...]\n"
        "  docpatch search   <file> [--regex|-E] <query>\n"
        "  docpatch patch    <file> <ops.json | ->\n"
        "  docpatch diff     <file> [version]\n"
        "  docpatch revert   <file> [version]\n"
        "  docpatch validate <file>\n"
        "  docpatch create   <out.docx> [--from <input.md | ->] [--title \"...\"]\n"
        "  docpatch mcp\n"
        "  docpatch --version | -V\n"
        "  docpatch --help    | -h\n"
        "\n"
        "Patch JSON:\n"
        "  Array of ops, or wrapper {\"track_changes\":true,\"author\":\"...\",\"ops\":[...]}\n"
        "  Ops: replace_text (replace_all), replace_block, replace_section,\n"
        "       insert_after, delete, set_cell, add_row, delete_row, edit_part,\n"
        "       add_comment (anchor_text), insert_image, accept_changes, reject_changes\n"
        "  Optional optimistic concurrency on any op: \"expected_hash\":\"<12-hex>\"\n"
        "\n"
        "Exit codes:\n"
        "  0  success\n"
        "  1  usage, I/O, or runtime error\n"
        "  2  hash conflict (atomic abort) or validation failure\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(stderr); return 1; }
    const char *cmd = argv[1];
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0) {
        puts("docpatch " DOCPATCH_VERSION);
        return 0;
    }
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "mcp") == 0) return mcp_serve();

    Buf out; buf_init(&out);
    int rc = 0;

    if (strcmp(cmd, "outline") == 0 && argc == 3) {
        rc = cmd_outline(argv[2], &out);
    } else if (strcmp(cmd, "read") == 0 && argc >= 4) {
        bool xml = false, section = false;
        const char *ids[256];
        size_t n_ids = 0;
        for (int i = 3; i < argc && n_ids < 256; i++) {
            if (strcmp(argv[i], "--xml") == 0) xml = true;
            else if (strcmp(argv[i], "--section") == 0 || strcmp(argv[i], "-s") == 0) section = true;
            else ids[n_ids++] = argv[i];
        }
        if (n_ids == 0) { usage(stderr); buf_free(&out); return 1; }
        rc = cmd_read(argv[2], ids, n_ids, xml, section, &out);
    } else if (strcmp(cmd, "search") == 0 && argc >= 4) {
        bool re = false;
        const char *q = NULL;
        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--regex") == 0 || strcmp(argv[i], "-E") == 0) re = true;
            else q = argv[i];
        }
        if (!q) { usage(stderr); buf_free(&out); return 1; }
        rc = cmd_search(argv[2], q, re, &out);
    } else if (strcmp(cmd, "patch") == 0 && argc == 4) {
        size_t jlen = 0;
        char *jtxt = (strcmp(argv[3], "-") == 0) ? read_stdin_all(&jlen) : read_entire_file(argv[3], &jlen);
        if (!jtxt) {
            buf_puts(&out, "{\"ok\":false,\"error\":\"failed reading patch ops JSON\"}");
            rc = 1;
        } else {
            char err[256] = "";
            JVal *ops = json_parse(jtxt, jlen, err, sizeof(err));
            free(jtxt);
            if (!ops) {
                buf_puts(&out, "{\"ok\":false,\"error\":"); buf_json_cstr(&out, err); buf_putc(&out, '}');
                rc = 1;
            } else {
                rc = cmd_patch(argv[2], ops, &out);
                json_free(ops);
            }
        }
    } else if (strcmp(cmd, "diff") == 0 && (argc == 3 || argc == 4)) {
        int v = (argc == 4) ? atoi(argv[3]) : 0;
        rc = cmd_diff(argv[2], v, &out);
    } else if (strcmp(cmd, "revert") == 0 && (argc == 3 || argc == 4)) {
        int v = (argc == 4) ? atoi(argv[3]) : 0;
        rc = cmd_revert(argv[2], v, &out);
    } else if (strcmp(cmd, "validate") == 0 && argc == 3) {
        rc = cmd_validate(argv[2], &out);
    } else if (strcmp(cmd, "create") == 0 && argc >= 3) {
        const char *out_path = argv[2];
        const char *from_path = NULL;
        const char *title = NULL;
        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--from") == 0 && i + 1 < argc) from_path = argv[++i];
            else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) title = argv[++i];
            else { usage(stderr); buf_free(&out); return 1; }
        }
        char *md_buf = NULL;
        size_t md_len = 0;
        if (from_path) {
            md_buf = (strcmp(from_path, "-") == 0) ? read_stdin_all(&md_len) : read_entire_file(from_path, &md_len);
            if (!md_buf) {
                buf_puts(&out, "{\"ok\":false,\"error\":\"failed reading --from input\"}");
                rc = 1;
            }
        }
        if (rc == 0) {
            rc = cmd_create(out_path, md_buf ? md_buf : "", md_len, title, &out);
        }
        free(md_buf);
    } else {
        usage(stderr);
        buf_free(&out);
        return 1;
    }

    if (out.len > 0) {
        fwrite(out.data, 1, out.len, stdout);
        fputc('\n', stdout);
    }
    buf_free(&out);
    return rc;
}
