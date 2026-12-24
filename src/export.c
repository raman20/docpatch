#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Helpers ---- */
static void buf_md_cell(Buf *b, const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '|') buf_puts(b, "\\|");
        else if (c == '\n' || c == '\r') buf_putc(b, ' ');
        else buf_putc(b, c);
    }
}

static void buf_html_text(Buf *b, const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        switch (s[i]) {
            case '&':  buf_puts(b, "&amp;"); break;
            case '<':  buf_puts(b, "&lt;"); break;
            case '>':  buf_puts(b, "&gt;"); break;
            case '"':  buf_puts(b, "&quot;"); break;
            default:   buf_putc(b, s[i]); break;
        }
    }
}

static bool docx_block_is_list(const Doc *d, const Block *b) {
    if (d->kind != DOC_DOCX || b->type != BLK_PARA) return false;
    size_t rlen = 0;
    const uint8_t *raw = docx_get_entry_buf(d, b->entry, &rlen);
    if (!raw || b->end > rlen || b->end <= b->start) return false;
    size_t ns, ne;
    return xml_find_first_elem((const char *)raw, b->start, b->end, "w:numPr", &ns, &ne);
}

/* Parse "tN_rR_cC" -> row R, col C (0-based) */
static bool parse_table_cell_id(const char *id, const char *tbl_id, int *row, int *col) {
    size_t tlen = strlen(tbl_id);
    if (strncmp(id, tbl_id, tlen) != 0 || id[tlen] != '_' || id[tlen + 1] != 'r') return false;
    const char *p = id + tlen + 2;
    *row = atoi(p);
    const char *c = strstr(p, "_c");
    if (!c) return false;
    *col = atoi(c + 2);
    return true;
}

/* Parse XLSX cell ref "B3" -> col (0-based), row (1-based) */
static bool parse_xlsx_cell_ref(const char *ref, int *col, int *row) {
    int c = 0;
    const char *p = ref;
    while (*p && isalpha((unsigned char)*p)) {
        c = c * 26 + (toupper((unsigned char)*p) - 'A' + 1);
        p++;
    }
    if (c == 0 || !isdigit((unsigned char)*p)) return false;
    int r = atoi(p);
    if (r <= 0) return false;
    *col = c - 1;
    *row = r;
    return true;
}

static void emit_table_blocks(const Doc *d, const char *tbl_id, size_t start_idx,
                              const char *to_fmt, Buf *out) {
    int max_r = -1, max_c = -1;
    for (size_t k = start_idx; k < d->n_blocks; k++) {
        if (d->blocks[k].type != BLK_CELL) break;
        int r = 0, c = 0;
        if (!parse_table_cell_id(d->blocks[k].id, tbl_id, &r, &c)) break;
        if (r > max_r) max_r = r;
        if (c > max_c) max_c = c;
    }
    if (max_r < 0 || max_c < 0) return;
    int nrows = max_r + 1, ncols = max_c + 1;
    const Block **grid = calloc((size_t)nrows * (size_t)ncols, sizeof(Block *));
    if (!grid) return;

    for (size_t k = start_idx; k < d->n_blocks; k++) {
        if (d->blocks[k].type != BLK_CELL) break;
        int r = 0, c = 0;
        if (!parse_table_cell_id(d->blocks[k].id, tbl_id, &r, &c)) break;
        if (r >= 0 && r < nrows && c >= 0 && c < ncols) {
            grid[(size_t)r * (size_t)ncols + (size_t)c] = &d->blocks[k];
        }
    }

    if (strcmp(to_fmt, "md") == 0) {
        for (int r = 0; r < nrows; r++) {
            buf_putc(out, '|');
            for (int c = 0; c < ncols; c++) {
                const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                buf_putc(out, ' ');
                if (cb && cb->text) buf_md_cell(out, cb->text, cb->text_len);
                buf_puts(out, " |");
            }
            buf_putc(out, '\n');
            if (r == 0) {
                buf_putc(out, '|');
                for (int c = 0; c < ncols; c++) buf_puts(out, " --- |");
                buf_putc(out, '\n');
            }
        }
        buf_putc(out, '\n');
    } else if (strcmp(to_fmt, "html") == 0) {
        buf_puts(out, "<table>\n");
        for (int r = 0; r < nrows; r++) {
            buf_puts(out, r == 0 ? "<thead><tr>" : (r == 1 ? "<tbody><tr>" : "<tr>"));
            const char *tag = (r == 0) ? "th" : "td";
            for (int c = 0; c < ncols; c++) {
                const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                buf_printf(out, "<%s>", tag);
                if (cb && cb->text) buf_html_text(out, cb->text, cb->text_len);
                buf_printf(out, "</%s>", tag);
            }
            buf_puts(out, r == 0 ? "</tr></thead>\n" : "</tr>\n");
        }
        if (nrows > 1) buf_puts(out, "</tbody>\n");
        buf_puts(out, "</table>\n");
    } else {
        for (int r = 0; r < nrows; r++) {
            for (int c = 0; c < ncols; c++) {
                if (c) buf_putc(out, '\t');
                const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                if (cb && cb->text) buf_append(out, cb->text, cb->text_len);
            }
            buf_putc(out, '\n');
        }
        buf_putc(out, '\n');
    }
    free(grid);
}

static void export_xlsx(const Doc *d, const char *to_fmt, Buf *out) {
    for (size_t i = 0; i < d->n_blocks; i++) {
        const Block *sb = &d->blocks[i];
        if (sb->type != BLK_SHEET) continue;
        const char *sname = sb->author[0] ? sb->author : sb->id;

        if (strcmp(to_fmt, "md") == 0) {
            buf_printf(out, "## %s\n\n", sname);
        } else if (strcmp(to_fmt, "html") == 0) {
            buf_puts(out, "<section class=\"sheet\"><h2>");
            buf_html_text(out, sname, strlen(sname));
            buf_puts(out, "</h2>\n");
        } else {
            buf_printf(out, "=== %s ===\n", sname);
        }

        int max_r = 0, max_c = -1;
        for (size_t k = 0; k < d->n_blocks; k++) {
            const Block *cb = &d->blocks[k];
            if (cb->type != BLK_CELL || strcmp(cb->entry, sb->entry) != 0) continue;
            const char *bang = strchr(cb->id, '!');
            if (!bang) continue;
            int c = 0, r = 0;
            if (parse_xlsx_cell_ref(bang + 1, &c, &r)) {
                if (r > max_r) max_r = r;
                if (c > max_c) max_c = c;
            }
        }
        if (max_r > 0 && max_c >= 0 && max_r <= 5000 && max_c < 256) {
            int ncols = max_c + 1;
            const Block **grid = calloc((size_t)max_r * (size_t)ncols, sizeof(Block *));
            if (grid) {
                for (size_t k = 0; k < d->n_blocks; k++) {
                    const Block *cb = &d->blocks[k];
                    if (cb->type != BLK_CELL || strcmp(cb->entry, sb->entry) != 0) continue;
                    const char *bang = strchr(cb->id, '!');
                    if (!bang) continue;
                    int c = 0, r = 0;
                    if (parse_xlsx_cell_ref(bang + 1, &c, &r) && r >= 1 && r <= max_r && c >= 0 && c < ncols) {
                        grid[(size_t)(r - 1) * (size_t)ncols + (size_t)c] = cb;
                    }
                }
                if (strcmp(to_fmt, "md") == 0) {
                    for (int r = 0; r < max_r; r++) {
                        buf_putc(out, '|');
                        for (int c = 0; c < ncols; c++) {
                            const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                            buf_putc(out, ' ');
                            if (cb && cb->text) buf_md_cell(out, cb->text, cb->text_len);
                            buf_puts(out, " |");
                        }
                        buf_putc(out, '\n');
                        if (r == 0) {
                            buf_putc(out, '|');
                            for (int c = 0; c < ncols; c++) buf_puts(out, " --- |");
                            buf_putc(out, '\n');
                        }
                    }
                    buf_putc(out, '\n');
                } else if (strcmp(to_fmt, "html") == 0) {
                    buf_puts(out, "<table>\n");
                    for (int r = 0; r < max_r; r++) {
                        buf_puts(out, r == 0 ? "<thead><tr>" : (r == 1 ? "<tbody><tr>" : "<tr>"));
                        const char *tag = (r == 0) ? "th" : "td";
                        for (int c = 0; c < ncols; c++) {
                            const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                            buf_printf(out, "<%s>", tag);
                            if (cb && cb->text) buf_html_text(out, cb->text, cb->text_len);
                            buf_printf(out, "</%s>", tag);
                        }
                        buf_puts(out, r == 0 ? "</tr></thead>\n" : "</tr>\n");
                    }
                    if (max_r > 1) buf_puts(out, "</tbody>\n");
                    buf_puts(out, "</table>\n");
                } else {
                    for (int r = 0; r < max_r; r++) {
                        for (int c = 0; c < ncols; c++) {
                            if (c) buf_putc(out, '\t');
                            const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                            if (cb && cb->text) buf_append(out, cb->text, cb->text_len);
                        }
                        buf_putc(out, '\n');
                    }
                    buf_putc(out, '\n');
                }
                free(grid);
            }
        }
        if (strcmp(to_fmt, "html") == 0) buf_puts(out, "</section>\n");
    }
}

static void export_pptx(const Doc *d, const char *to_fmt, Buf *out) {
    int cur_slide = 0;
    for (size_t i = 0; i < d->n_blocks; i++) {
        const Block *b = &d->blocks[i];
        int snum = (b->id[0] == 's' && isdigit((unsigned char)b->id[1])) ? atoi(b->id + 1) : 1;
        if (snum != cur_slide) {
            if (strcmp(to_fmt, "html") == 0 && cur_slide > 0) buf_puts(out, "</section>\n");
            cur_slide = snum;
            if (strcmp(to_fmt, "md") == 0) {
                buf_printf(out, "## Slide %d\n\n", cur_slide);
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_printf(out, "<section class=\"slide\"><h2>Slide %d</h2>\n", cur_slide);
            } else {
                buf_printf(out, "--- Slide %d ---\n", cur_slide);
            }
        }
        if (b->type == BLK_SLIDE) continue;
        if (b->type == BLK_HEADING) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "### "); buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<h3>"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</h3>\n");
            } else {
                buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            }
        } else if (b->type == BLK_PARA || b->type == BLK_CELL) {
            if (b->text_len == 0) continue;
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "- "); buf_append(out, b->text, b->text_len); buf_puts(out, "\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<p>"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</p>\n");
            } else {
                buf_append(out, b->text, b->text_len); buf_putc(out, '\n');
            }
        } else if (b->type == BLK_NOTE && b->text_len > 0) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "\n> Notes: "); buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<aside class=\"notes\">"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</aside>\n");
            } else {
                buf_puts(out, "Notes: "); buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            }
        }
    }
    if (strcmp(to_fmt, "html") == 0 && cur_slide > 0) buf_puts(out, "</section>\n");
}

static void export_pdf_doc(const Doc *d, const char *to_fmt, Buf *out) {
    for (size_t i = 0; i < d->n_blocks; i++) {
        const Block *b = &d->blocks[i];
        int pnum = b->level > 0 ? b->level : (int)(i + 1);
        if (strcmp(to_fmt, "md") == 0) {
            buf_printf(out, "## Page %d\n\n", pnum);
            buf_append(out, b->text, b->text_len);
            buf_puts(out, "\n\n");
        } else if (strcmp(to_fmt, "html") == 0) {
            buf_printf(out, "<section class=\"page\"><h2>Page %d</h2>\n<pre>", pnum);
            buf_html_text(out, b->text, b->text_len);
            buf_puts(out, "</pre></section>\n");
        } else {
            buf_printf(out, "--- Page %d ---\n", pnum);
            buf_append(out, b->text, b->text_len);
            buf_puts(out, "\n\n");
        }
    }
}

static void export_general(const Doc *d, const char *to_fmt, Buf *out) {
    bool in_ul = false;
    bool has_footnotes = false;

    for (size_t i = 0; i < d->n_blocks; i++) {
        const Block *b = &d->blocks[i];
        if (b->type == BLK_FOOTNOTE) { has_footnotes = true; continue; }
        if (b->type == BLK_HEADER || b->type == BLK_FOOTER || b->type == BLK_COMMENT) continue;
        if (b->type == BLK_CELL) continue; /* handled by BLK_TABLE */

        bool is_list = (b->type == BLK_LIST) || docx_block_is_list(d, b);
        if (in_ul && !is_list && strcmp(to_fmt, "html") == 0) {
            buf_puts(out, "</ul>\n");
            in_ul = false;
        }

        if (b->type == BLK_HEADING) {
            int lv = (b->level >= 1 && b->level <= 6) ? b->level : 1;
            if (strcmp(to_fmt, "md") == 0) {
                for (int k = 0; k < lv; k++) buf_putc(out, '#');
                buf_putc(out, ' ');
                buf_append(out, b->text, b->text_len);
                buf_puts(out, "\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_printf(out, "<h%d>", lv);
                buf_html_text(out, b->text, b->text_len);
                buf_printf(out, "</h%d>\n", lv);
            } else {
                buf_append(out, b->text, b->text_len);
                buf_puts(out, "\n\n");
            }
        } else if (b->type == BLK_TABLE) {
            emit_table_blocks(d, b->id, i + 1, to_fmt, out);
        } else if (is_list) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "- ");
                buf_append(out, b->text, b->text_len);
                buf_putc(out, '\n');
            } else if (strcmp(to_fmt, "html") == 0) {
                if (!in_ul) { buf_puts(out, "<ul>\n"); in_ul = true; }
                buf_puts(out, "<li>");
                buf_html_text(out, b->text, b->text_len);
                buf_puts(out, "</li>\n");
            } else {
                buf_puts(out, "* ");
                buf_append(out, b->text, b->text_len);
                buf_putc(out, '\n');
            }
        } else if (b->type == BLK_CODE) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "```\n"); buf_append(out, b->text, b->text_len); buf_puts(out, "\n```\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<pre><code>"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</code></pre>\n");
            } else {
                buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            }
        } else if (b->type == BLK_QUOTE) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_puts(out, "> "); buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<blockquote>"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</blockquote>\n");
            } else {
                buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            }
        } else if (b->text_len > 0) {
            if (strcmp(to_fmt, "md") == 0) {
                buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<p>"); buf_html_text(out, b->text, b->text_len); buf_puts(out, "</p>\n");
            } else {
                buf_append(out, b->text, b->text_len); buf_puts(out, "\n\n");
            }
        }
    }

    if (in_ul && strcmp(to_fmt, "html") == 0) buf_puts(out, "</ul>\n");

    if (has_footnotes) {
        if (strcmp(to_fmt, "md") == 0) buf_puts(out, "\n---\n\n");
        else if (strcmp(to_fmt, "html") == 0) buf_puts(out, "<section class=\"footnotes\"><hr><ol>\n");
        else buf_puts(out, "\nFootnotes:\n");

        for (size_t i = 0; i < d->n_blocks; i++) {
            const Block *b = &d->blocks[i];
            if (b->type != BLK_FOOTNOTE) continue;
            if (strcmp(to_fmt, "md") == 0) {
                buf_printf(out, "[^%s]: ", b->id);
                buf_append(out, b->text, b->text_len);
                buf_putc(out, '\n');
            } else if (strcmp(to_fmt, "html") == 0) {
                buf_puts(out, "<li>");
                buf_html_text(out, b->text, b->text_len);
                buf_puts(out, "</li>\n");
            } else {
                buf_printf(out, "[%s] ", b->id);
                buf_append(out, b->text, b->text_len);
                buf_putc(out, '\n');
            }
        }
        if (strcmp(to_fmt, "html") == 0) buf_puts(out, "</ol></section>\n");
    }
}

/* ---- External LibreOffice PDF export ---- */
static int run_soffice_to_pdf(const char *soffice_bin, const char *in_path, const char *out_pdf,
                              char *err, size_t err_cap) {
    char tmpdir[128];
    snprintf(tmpdir, sizeof(tmpdir), "/tmp/docpatch-pdf-%ld", (long)getpid());
    mkdir(tmpdir, 0700);

    pid_t pid = fork();
    if (pid < 0) {
        rmdir(tmpdir);
        snprintf(err, err_cap, "fork failed invoking soffice");
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execl(soffice_bin, soffice_bin, "--headless", "--convert-to", "pdf",
              "--outdir", tmpdir, in_path, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        rmdir(tmpdir);
        snprintf(err, err_cap, "LibreOffice PDF conversion failed (exit %d)",
                 WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }

    /* Find the generated .pdf inside tmpdir */
    DIR *dir = opendir(tmpdir);
    if (!dir) {
        rmdir(tmpdir);
        snprintf(err, err_cap, "failed opening temp directory");
        return -1;
    }
    char found[512] = "";
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        size_t nl = strlen(de->d_name);
        if (nl > 4 && strcasecmp(de->d_name + nl - 4, ".pdf") == 0) {
            snprintf(found, sizeof(found), "%s/%s", tmpdir, de->d_name);
            break;
        }
    }
    closedir(dir);

    if (!found[0]) {
        rmdir(tmpdir);
        snprintf(err, err_cap, "LibreOffice produced no PDF file");
        return -1;
    }

    size_t plen = 0;
    char *pbytes = read_entire_file(found, &plen);
    unlink(found);
    rmdir(tmpdir);
    if (!pbytes) {
        snprintf(err, err_cap, "failed reading converted PDF");
        return -1;
    }
    int wrc = write_file_atomic(out_pdf, pbytes, plen);
    free(pbytes);
    if (wrc != 0) {
        snprintf(err, err_cap, "failed writing output PDF: %.180s", out_pdf);
        return -1;
    }
    return (int)plen;
}

int cmd_export(const char *path, const char *to_fmt, const char *out_path, bool json_mode, Buf *out) {
    if (!to_fmt || !to_fmt[0]) {
        buf_puts(out, "{\"ok\":false,\"error\":\"export requires --to <md|html|txt|pdf>\"}");
        return 1;
    }
    if (strcmp(to_fmt, "md") != 0 && strcmp(to_fmt, "html") != 0 &&
        strcmp(to_fmt, "txt") != 0 && strcmp(to_fmt, "pdf") != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":\"unsupported --to format (expected md, html, txt, or pdf)\"}");
        return 1;
    }

    if (strcmp(to_fmt, "pdf") == 0) {
        char bin[1024] = "";
        if (!find_exe_on_path("soffice", bin, sizeof(bin)) &&
            !find_exe_on_path("libreoffice", bin, sizeof(bin))) {
            buf_puts(out, "{\"ok\":false,\"error\":\"PDF export requires LibreOffice (soffice) on PATH; built-in exports (md, html, txt) require no external dependencies.\"}");
            return 1;
        }
        char default_pdf[1024];
        const char *dest = out_path;
        if (!dest || !dest[0]) {
            const char *dot = strrchr(path, '.');
            size_t stem = dot ? (size_t)(dot - path) : strlen(path);
            if (stem >= sizeof(default_pdf) - 8) stem = sizeof(default_pdf) - 8;
            memcpy(default_pdf, path, stem);
            strcpy(default_pdf + stem, ".pdf");
            dest = default_pdf;
        }
        char err[256] = "";
        int bytes = run_soffice_to_pdf(bin, path, dest, err, sizeof(err));
        if (bytes < 0) {
            buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
            return 1;
        }
        buf_puts(out, "{\"ok\":true,\"format\":\"pdf\",\"path\":");
        buf_json_cstr(out, dest);
        buf_printf(out, ",\"bytes\":%d}", bytes);
        return 0;
    }

    Doc d;
    char err[256] = "";
    if (doc_load(&d, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    Buf content; buf_init(&content);
    if (strcmp(to_fmt, "html") == 0) {
        buf_puts(&content, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\"><title>");
        buf_html_text(&content, path, strlen(path));
        buf_puts(&content, "</title></head>\n<body>\n");
    }

    if (d.kind == DOC_XLSX) export_xlsx(&d, to_fmt, &content);
    else if (d.kind == DOC_PPTX) export_pptx(&d, to_fmt, &content);
    else if (d.kind == DOC_PDF) export_pdf_doc(&d, to_fmt, &content);
    else export_general(&d, to_fmt, &content);

    if (strcmp(to_fmt, "html") == 0) {
        buf_puts(&content, "</body></html>\n");
    }

    doc_free(&d);

    if (out_path && out_path[0]) {
        if (write_file_atomic(out_path, content.data ? content.data : "", content.len) != 0) {
            buf_free(&content);
            buf_puts(out, "{\"ok\":false,\"error\":\"failed writing export output file\"}");
            return 1;
        }
        buf_puts(out, "{\"ok\":true,\"format\":"); buf_json_cstr(out, to_fmt);
        buf_puts(out, ",\"path\":"); buf_json_cstr(out, out_path);
        buf_printf(out, ",\"bytes\":%zu}", content.len);
        buf_free(&content);
        return 0;
    }

    if (json_mode) {
        buf_puts(out, "{\"ok\":true,\"format\":"); buf_json_cstr(out, to_fmt);
        buf_puts(out, ",\"content\":"); buf_json_str(out, content.data ? content.data : "", content.len);
        buf_putc(out, '}');
    } else {
        if (content.len > 0) buf_append(out, content.data, content.len);
    }
    buf_free(&content);
    return 0;
}
