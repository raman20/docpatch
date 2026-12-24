#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_preview_stop = 0;

static void preview_sig_handler(int sig) {
    (void)sig;
    g_preview_stop = 1;
}

static void html_esc(Buf *b, const char *s, size_t len) {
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

/* ---- Embedded CSS (zero external dependencies) ---- */
static const char *PREVIEW_CSS =
    ":root{--bg:#f4f5f7;--card:#ffffff;--ink:#1c2128;--muted:#57606a;--border:#d8dee4;"
    "--accent:#0969da;--ins-bg:#dafbe1;--ins-ink:#116329;--del-bg:#ffebe9;--del-ink:#a40e26;}"
    "*{box-sizing:border-box}"
    "body{margin:0;padding:28px 16px;background:var(--bg);color:var(--ink);"
    "font:15px/1.65 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,Arial,sans-serif;}"
    ".dp-wrap{max-width:860px;margin:0 auto;}"
    ".dp-bar{display:flex;justify-content:space-between;align-items:center;gap:12px;"
    "margin-bottom:16px;padding:10px 16px;background:#fff;border:1px solid var(--border);"
    "border-radius:10px;font-size:13px;color:var(--muted);}"
    ".dp-bar strong{color:var(--ink);font-weight:600;}"
    ".dp-badge{display:inline-block;padding:2px 8px;border-radius:999px;font-size:11px;font-weight:600;"
    "background:#ddf4ff;color:#0969da;text-transform:uppercase;letter-spacing:.04em;}"
    ".dp-paper{background:var(--card);border:1px solid var(--border);border-radius:10px;"
    "padding:40px 48px;box-shadow:0 2px 12px rgba(27,31,36,.06);}"
    ".dp-paper h1{font-size:26px;margin:0 0 14px;border-bottom:1px solid var(--border);padding-bottom:8px;}"
    ".dp-paper h2{font-size:20px;margin:24px 0 10px;}"
    ".dp-paper h3{font-size:16px;margin:18px 0 8px;}"
    ".dp-paper p{margin:0 0 12px;}"
    ".dp-paper ul,.dp-paper ol{margin:0 0 14px;padding-left:24px;}"
    ".dp-paper li{margin:4px 0;}"
    ".dp-paper table{width:100%;border-collapse:collapse;margin:16px 0;font-size:14px;}"
    ".dp-paper th,.dp-paper td{border:1px solid var(--border);padding:8px 10px;text-align:left;vertical-align:top;}"
    ".dp-paper th{background:#f6f8fa;font-weight:600;}"
    ".dp-paper img{max-width:100%;height:auto;border-radius:6px;margin:10px 0;display:block;}"
    ".dp-paper pre{background:#f6f8fa;padding:12px 14px;border-radius:6px;overflow-x:auto;font-size:13px;}"
    ".dp-paper blockquote{margin:12px 0;padding:6px 14px;border-left:3px solid var(--accent);color:var(--muted);}"
    ".dp-hdr,.dp-ftr{font-size:12px;color:var(--muted);padding:6px 0;}"
    ".dp-hdr{border-bottom:1px dashed var(--border);margin-bottom:20px;}"
    ".dp-ftr{border-top:1px dashed var(--border);margin-top:24px;}"
    "ins.dp-ins{background:var(--ins-bg);color:var(--ins-ink);text-decoration:underline;padding:0 2px;border-radius:2px;}"
    "del.dp-del{background:var(--del-bg);color:var(--del-ink);text-decoration:line-through;padding:0 2px;border-radius:2px;}"
    ".dp-panel{margin-top:20px;background:#fff;border:1px solid var(--border);border-radius:10px;padding:18px 22px;}"
    ".dp-panel h3{margin:0 0 12px;font-size:14px;text-transform:uppercase;letter-spacing:.05em;color:var(--muted);}"
    ".dp-cmt{padding:10px 12px;border-left:3px solid #bf8700;background:#fff8c5;border-radius:4px;margin-bottom:8px;font-size:13px;}"
    ".dp-cmt-meta{font-weight:600;color:#4d2d00;margin-bottom:2px;}"
    ".dp-fn{font-size:13px;color:var(--muted);border-top:1px solid var(--border);margin-top:28px;padding-top:12px;}"
    ".dp-slide{background:#fff;border:1px solid var(--border);border-radius:10px;padding:28px 34px;"
    "margin-bottom:20px;aspect-ratio:16/9;display:flex;flex-direction:column;justify-content:flex-start;"
    "box-shadow:0 2px 10px rgba(27,31,36,.06);position:relative;overflow:auto;}"
    ".dp-slide-num{position:absolute;top:12px;right:16px;font-size:12px;color:var(--muted);font-weight:600;}"
    ".dp-slide-notes{margin-top:auto;padding-top:10px;border-top:1px dashed var(--border);font-size:12px;color:var(--muted);}"
    ".dp-tabs{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:14px;}"
    ".dp-tab{border:1px solid var(--border);background:#fff;padding:6px 14px;border-radius:8px;cursor:pointer;font-size:13px;}"
    ".dp-tab.active{background:var(--accent);color:#fff;border-color:var(--accent);}"
    ".dp-sheet{display:none;overflow-x:auto;} .dp-sheet.active{display:block;}"
    ".dp-diff-bar{background:#fff8c5;border:1px solid #d4a72c;border-radius:10px;padding:12px 16px;margin-bottom:16px;font-size:13px;}"
    ".dp-diff-add{border-left:4px solid #1a7f37;background:#dafbe1;padding:6px 12px;border-radius:4px;margin:8px 0;}"
    ".dp-diff-mod{border-left:4px solid #9a6700;background:#fff8c5;padding:6px 12px;border-radius:4px;margin:8px 0;}"
    ".dp-diff-del{border-left:4px solid #cf222e;background:#ffebe9;padding:6px 12px;border-radius:4px;margin:8px 0;text-decoration:line-through;color:#a40e26;}"
    ".dp-diff-tag{font-size:11px;font-weight:700;text-transform:uppercase;margin-right:6px;}"
    ".dp-page{background:#fff;border:1px solid var(--border);border-radius:10px;padding:28px 34px;margin-bottom:18px;}"
    ".dp-page-hdr{font-size:12px;font-weight:600;color:var(--muted);margin-bottom:10px;}"
    "@media print{body{background:#fff;padding:0}.dp-bar,.dp-tabs{display:none}"
    ".dp-paper,.dp-slide,.dp-page{border:none;box-shadow:none;padding:0}}";

/* ---- DOCX Rich XML -> HTML renderer (inline formatting, images, tracked changes) ---- */
static bool lookup_rel_target(const Doc *d, const char *rid, char *out, size_t out_cap) {
    size_t rlen = 0;
    const uint8_t *rels = docx_get_entry_buf(d, "word/_rels/document.xml.rels", &rlen);
    if (!rels) return false;
    const char *s = (const char *)rels;
    char needle[96];
    snprintf(needle, sizeof(needle), "Id=\"%s\"", rid);
    const char *hit = strstr(s, needle);
    if (!hit) return false;
    /* Backtrack to <Relationship */
    const char *tag = hit;
    while (tag > s && *tag != '<') tag--;
    const char *gt = strchr(hit, '>');
    if (!gt) return false;
    return xml_get_attr(tag, (size_t)(gt - tag + 1), "Target", out, out_cap);
}

static void render_docx_run_html(const Doc *d, const char *s, size_t rs, size_t re, Buf *out) {
    /* Check inline drawing / image */
    size_t bl_s, bl_e;
    if (xml_find_first_elem(s, rs, re, "a:blip", &bl_s, &bl_e)) {
        char rid[64] = "";
        if (xml_get_attr(s + bl_s, bl_e - bl_s, "r:embed", rid, sizeof(rid))) {
            char target[256] = "";
            if (lookup_rel_target(d, rid, target, sizeof(target))) {
                char entry_path[300];
                if (strncmp(target, "word/", 5) == 0) snprintf(entry_path, sizeof(entry_path), "%s", target);
                else snprintf(entry_path, sizeof(entry_path), "word/%s", target);
                size_t ilen = 0;
                const uint8_t *idata = docx_get_entry_buf(d, entry_path, &ilen);
                if (idata && ilen > 0 && ilen <= 8 * 1024 * 1024) {
                    const char *mime = "image/png";
                    size_t el = strlen(entry_path);
                    if (el > 4 && (strcasecmp(entry_path + el - 4, ".jpg") == 0 ||
                                   strcasecmp(entry_path + el - 5, ".jpeg") == 0)) mime = "image/jpeg";
                    else if (el > 4 && strcasecmp(entry_path + el - 4, ".gif") == 0) mime = "image/gif";
                    buf_printf(out, "<img src=\"data:%s;base64,", mime);
                    buf_base64_encode(out, idata, ilen);
                    buf_puts(out, "\" alt=\"embedded image\"/>");
                }
            }
        }
    }

    /* Check run properties: bold, italic, underline */
    bool bold = false, italic = false, under = false;
    size_t rpr_s, rpr_e;
    if (xml_find_first_elem(s, rs, re, "w:rPr", &rpr_s, &rpr_e)) {
        size_t tmp_s, tmp_e;
        if (xml_find_first_elem(s, rpr_s, rpr_e, "w:b", &tmp_s, &tmp_e)) {
            char v[16] = "";
            if (!xml_get_attr(s + tmp_s, tmp_e - tmp_s, "w:val", v, sizeof(v)) ||
                (strcmp(v, "0") != 0 && strcmp(v, "false") != 0)) bold = true;
        }
        if (xml_find_first_elem(s, rpr_s, rpr_e, "w:i", &tmp_s, &tmp_e)) {
            char v[16] = "";
            if (!xml_get_attr(s + tmp_s, tmp_e - tmp_s, "w:val", v, sizeof(v)) ||
                (strcmp(v, "0") != 0 && strcmp(v, "false") != 0)) italic = true;
        }
        if (xml_find_first_elem(s, rpr_s, rpr_e, "w:u", &tmp_s, &tmp_e)) {
            char v[16] = "";
            if (!xml_get_attr(s + tmp_s, tmp_e - tmp_s, "w:val", v, sizeof(v)) ||
                strcmp(v, "none") != 0) under = true;
        }
    }

    /* Check footnoteReference */
    size_t fn_s, fn_e;
    if (xml_find_first_elem(s, rs, re, "w:footnoteReference", &fn_s, &fn_e)) {
        char fid[16] = "";
        if (xml_get_attr(s + fn_s, fn_e - fn_s, "w:id", fid, sizeof(fid))) {
            buf_printf(out, "<sup>[%s]</sup>", fid);
        }
    }

    /* Extract text from w:t and w:delText */
    Buf txt; buf_init(&txt);
    size_t i = rs;
    while (i < re) {
        if (s[i] == '<') {
            if (tag_name_eq(s, re, i + 1, "w:t") || tag_name_eq(s, re, i + 1, "w:delText")) {
                bool sc = false;
                size_t gt = xml_find_tag_end(s, re, i, &sc);
                if (!sc && gt < re) {
                    const char *tn = tag_name_eq(s, re, i + 1, "w:t") ? "w:t" : "w:delText";
                    size_t ee = xml_find_elem_end(s, re, i, tn);
                    size_t cl = strlen(tn) + 3;
                    if (ee > gt + 1 + cl) {
                        buf_xml_unescape(&txt, s + gt + 1, ee - cl - (gt + 1));
                    }
                    i = ee;
                    continue;
                }
                i = gt + 1;
                continue;
            }
            if (tag_name_eq(s, re, i + 1, "w:tab")) { buf_putc(&txt, '\t'); }
            else if (tag_name_eq(s, re, i + 1, "w:br")) { buf_putc(&txt, '\n'); }
            i = xml_find_tag_end(s, re, i, NULL) + 1;
            continue;
        }
        i++;
    }

    if (txt.len > 0) {
        if (bold) buf_puts(out, "<strong>");
        if (italic) buf_puts(out, "<em>");
        if (under) buf_puts(out, "<u>");
        html_esc(out, txt.data, txt.len);
        if (under) buf_puts(out, "</u>");
        if (italic) buf_puts(out, "</em>");
        if (bold) buf_puts(out, "</strong>");
    }
    buf_free(&txt);
}

static void render_docx_p_inner_html(const Doc *d, const char *s, size_t ps, size_t pe, Buf *out) {
    size_t i = xml_find_tag_end(s, pe, ps, NULL) + 1;
    while (i < pe) {
        if (s[i] == '<' && i + 1 < pe && s[i + 1] != '/') {
            if (tag_name_eq(s, pe, i + 1, "w:pPr")) {
                i = xml_find_elem_end(s, pe, i, "w:pPr");
                continue;
            }
            if (tag_name_eq(s, pe, i + 1, "w:ins")) {
                size_t gt = xml_find_tag_end(s, pe, i, NULL);
                size_t ee = xml_find_elem_end(s, pe, i, "w:ins");
                char author[64] = "", date[40] = "";
                xml_get_attr(s + i, gt - i + 1, "w:author", author, sizeof(author));
                xml_get_attr(s + i, gt - i + 1, "w:date", date, sizeof(date));
                buf_puts(out, "<ins class=\"dp-ins\" title=\"Inserted by ");
                html_esc(out, author[0] ? author : "unknown", strlen(author[0] ? author : "unknown"));
                if (date[0]) { buf_puts(out, " ("); html_esc(out, date, strlen(date)); buf_putc(out, ')'); }
                buf_puts(out, "\">");
                size_t k = gt + 1;
                while (k < ee) {
                    if (s[k] == '<' && k + 1 < ee && s[k + 1] != '/' && tag_name_eq(s, ee, k + 1, "w:r")) {
                        size_t re = xml_find_elem_end(s, ee, k, "w:r");
                        render_docx_run_html(d, s, k, re, out);
                        k = re;
                        continue;
                    }
                    k++;
                }
                buf_puts(out, "</ins>");
                i = ee;
                continue;
            }
            if (tag_name_eq(s, pe, i + 1, "w:del")) {
                size_t gt = xml_find_tag_end(s, pe, i, NULL);
                size_t ee = xml_find_elem_end(s, pe, i, "w:del");
                char author[64] = "", date[40] = "";
                xml_get_attr(s + i, gt - i + 1, "w:author", author, sizeof(author));
                xml_get_attr(s + i, gt - i + 1, "w:date", date, sizeof(date));
                buf_puts(out, "<del class=\"dp-del\" title=\"Deleted by ");
                html_esc(out, author[0] ? author : "unknown", strlen(author[0] ? author : "unknown"));
                if (date[0]) { buf_puts(out, " ("); html_esc(out, date, strlen(date)); buf_putc(out, ')'); }
                buf_puts(out, "\">");
                size_t k = gt + 1;
                while (k < ee) {
                    if (s[k] == '<' && k + 1 < ee && s[k + 1] != '/' && tag_name_eq(s, ee, k + 1, "w:r")) {
                        size_t re = xml_find_elem_end(s, ee, k, "w:r");
                        render_docx_run_html(d, s, k, re, out);
                        k = re;
                        continue;
                    }
                    k++;
                }
                buf_puts(out, "</del>");
                i = ee;
                continue;
            }
            if (tag_name_eq(s, pe, i + 1, "w:r")) {
                size_t re = xml_find_elem_end(s, pe, i, "w:r");
                render_docx_run_html(d, s, i, re, out);
                i = re;
                continue;
            }
            if (tag_name_eq(s, pe, i + 1, "w:hyperlink")) {
                size_t gt = xml_find_tag_end(s, pe, i, NULL);
                size_t ee = xml_find_elem_end(s, pe, i, "w:hyperlink");
                size_t k = gt + 1;
                while (k < ee) {
                    if (s[k] == '<' && k + 1 < ee && s[k + 1] != '/' && tag_name_eq(s, ee, k + 1, "w:r")) {
                        size_t re = xml_find_elem_end(s, ee, k, "w:r");
                        render_docx_run_html(d, s, k, re, out);
                        k = re;
                        continue;
                    }
                    k++;
                }
                i = ee;
                continue;
            }
            i = xml_find_tag_end(s, pe, i, NULL) + 1;
            continue;
        }
        i++;
    }
}

static void render_docx_table_html(const Doc *d, const char *s, size_t ts, size_t te, Buf *out) {
    buf_puts(out, "<table>\n");
    size_t i = xml_find_tag_end(s, te, ts, NULL) + 1;
    int ridx = 0;
    while (i < te) {
        if (s[i] == '<' && i + 1 < te && s[i + 1] != '/' && tag_name_eq(s, te, i + 1, "w:tr")) {
            size_t tre = xml_find_elem_end(s, te, i, "w:tr");
            bool is_hdr = (ridx == 0);
            buf_puts(out, "<tr>");
            size_t ci = xml_find_tag_end(s, tre, i, NULL) + 1;
            while (ci < tre) {
                if (s[ci] == '<' && ci + 1 < tre && s[ci + 1] != '/' && tag_name_eq(s, tre, ci + 1, "w:tc")) {
                    size_t tce = xml_find_elem_end(s, tre, ci, "w:tc");
                    int colspan = 1;
                    size_t gs, ge;
                    if (xml_find_first_elem(s, ci, tce, "w:gridSpan", &gs, &ge)) {
                        char v[16] = "";
                        if (xml_get_attr(s + gs, ge - gs, "w:val", v, sizeof(v))) {
                            int cv = atoi(v);
                            if (cv > 1) colspan = cv;
                        }
                    }
                    const char *tag = is_hdr ? "th" : "td";
                    if (colspan > 1) buf_printf(out, "<%s colspan=\"%d\">", tag, colspan);
                    else buf_printf(out, "<%s>", tag);
                    size_t pi = xml_find_tag_end(s, tce, ci, NULL) + 1;
                    int pcnt = 0;
                    while (pi < tce) {
                        if (s[pi] == '<' && pi + 1 < tce && s[pi + 1] != '/' && tag_name_eq(s, tce, pi + 1, "w:p")) {
                            size_t pe = xml_find_elem_end(s, tce, pi, "w:p");
                            if (pcnt++) buf_puts(out, "<br>");
                            render_docx_p_inner_html(d, s, pi, pe, out);
                            pi = pe;
                            continue;
                        }
                        pi++;
                    }
                    buf_printf(out, "</%s>", tag);
                    ci = tce;
                    continue;
                }
                ci++;
            }
            buf_puts(out, "</tr>\n");
            ridx++;
            i = tre;
            continue;
        }
        i++;
    }
    buf_puts(out, "</table>\n");
}

/* ---- Diff helper: find block status against snapshot ---- */
static const char *diff_status_for_block(const Doc *snap, const Block *b, const Block **out_prev) {
    if (!snap) return NULL;
    for (size_t i = 0; i < snap->n_blocks; i++) {
        if (strcmp(snap->blocks[i].id, b->id) == 0) {
            if (out_prev) *out_prev = &snap->blocks[i];
            if (strcmp(snap->blocks[i].hash, b->hash) != 0) return "mod";
            return "same";
        }
    }
    if (out_prev) *out_prev = NULL;
    return "add";
}

static bool parse_xlsx_ref_local(const char *ref, int *col, int *row) {
    int c = 0;
    const char *p = ref;
    while (*p && isalpha((unsigned char)*p)) { c = c * 26 + (toupper((unsigned char)*p) - 'A' + 1); p++; }
    if (c == 0 || !isdigit((unsigned char)*p)) return false;
    int r = atoi(p);
    if (r <= 0) return false;
    *col = c - 1; *row = r;
    return true;
}

/* ---- Build self-contained HTML preview ---- */
static int build_preview_html(const char *path, bool diff_mode, int snapshot_ver,
                              bool live_reload, Buf *html, char *err, size_t err_cap) {
    Doc d;
    if (doc_load(&d, path, err, err_cap) != 0) return -1;

    Doc snap;
    bool has_snap = false;
    int used_ver = 0;
    if (diff_mode) {
        int v = snapshot_ver > 0 ? snapshot_ver : history_latest_version(path);
        if (v > 0) {
            char spath[1024];
            if (history_snapshot_path(path, v, spath, sizeof(spath)) == 0) {
                char serr[256] = "";
                if (doc_load(&snap, spath, serr, sizeof(serr)) == 0) {
                    has_snap = true;
                    used_ver = v;
                }
            }
        }
    }

    buf_puts(html, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                   "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>");
    html_esc(html, path, strlen(path));
    buf_puts(html, " — docpatch preview</title><style>");
    buf_puts(html, PREVIEW_CSS);
    buf_puts(html, "</style></head><body><div class=\"dp-wrap\">\n");

    /* Header bar */
    buf_puts(html, "<div class=\"dp-bar\"><div><strong>");
    html_esc(html, path, strlen(path));
    buf_puts(html, "</strong></div><div><span class=\"dp-badge\">");
    buf_puts(html, doc_kind_name(d.kind));
    buf_puts(html, "</span>");
    if (d.n_revisions > 0) buf_printf(html, " &middot; %zu tracked change%s", d.n_revisions, d.n_revisions == 1 ? "" : "s");
    if (live_reload) buf_puts(html, " &middot; live reload");
    buf_puts(html, "</div></div>\n");

    /* Optional diff summary bar */
    if (diff_mode) {
        if (has_snap) {
            int n_add = 0, n_mod = 0, n_del = 0;
            for (size_t i = 0; i < d.n_blocks; i++) {
                const Block *b = &d.blocks[i];
                if (b->type == BLK_TABLE || b->type == BLK_SLIDE || b->type == BLK_SHEET) continue;
                const char *st = diff_status_for_block(&snap, b, NULL);
                if (st && strcmp(st, "add") == 0) n_add++;
                else if (st && strcmp(st, "mod") == 0) n_mod++;
            }
            for (size_t i = 0; i < snap.n_blocks; i++) {
                const Block *sb = &snap.blocks[i];
                if (sb->type == BLK_TABLE || sb->type == BLK_SLIDE || sb->type == BLK_SHEET) continue;
                if (!doc_find_block(&d, sb->id)) n_del++;
            }
            buf_printf(html,
                "<div class=\"dp-diff-bar\"><strong>Diff vs snapshot v%d:</strong> "
                "+%d added &middot; ~%d modified &middot; -%d removed</div>\n",
                used_ver, n_add, n_mod, n_del);
        } else {
            buf_puts(html, "<div class=\"dp-diff-bar\">No prior snapshot found in .docpatch/ for diff comparison.</div>\n");
        }
    }

    if (d.kind == DOC_DOCX) {
        buf_puts(html, "<article class=\"dp-paper\">\n");
        /* Headers */
        for (size_t i = 0; i < d.n_blocks; i++) {
            if (d.blocks[i].type == BLK_HEADER && d.blocks[i].text_len > 0) {
                buf_puts(html, "<div class=\"dp-hdr\">");
                html_esc(html, d.blocks[i].text, d.blocks[i].text_len);
                buf_puts(html, "</div>\n");
            }
        }

        size_t rlen = 0;
        const uint8_t *raw = docx_get_entry_buf(&d, "word/document.xml", &rlen);
        const char *s = (const char *)raw;
        bool in_ul = false;

        for (size_t i = 0; i < d.n_blocks; i++) {
            const Block *b = &d.blocks[i];
            if (b->type == BLK_HEADER || b->type == BLK_FOOTER || b->type == BLK_FOOTNOTE ||
                b->type == BLK_COMMENT || b->type == BLK_CELL) continue;
            if (strcmp(b->entry, "word/document.xml") != 0) continue;

            const Block *prev = NULL;
            const char *dst = has_snap ? diff_status_for_block(&snap, b, &prev) : NULL;

            bool is_list = false;
            if (b->type == BLK_PARA && s && b->end <= rlen) {
                size_t ns, ne;
                is_list = xml_find_first_elem(s, b->start, b->end, "w:numPr", &ns, &ne);
            }
            if (in_ul && !is_list) { buf_puts(html, "</ul>\n"); in_ul = false; }

            if (dst && strcmp(dst, "add") == 0) buf_puts(html, "<div class=\"dp-diff-add\"><span class=\"dp-diff-tag\">ADDED</span>");
            else if (dst && strcmp(dst, "mod") == 0) buf_puts(html, "<div class=\"dp-diff-mod\"><span class=\"dp-diff-tag\">MODIFIED</span>");

            if (b->type == BLK_TABLE && s && b->end <= rlen) {
                render_docx_table_html(&d, s, b->start, b->end, html);
            } else if (b->type == BLK_HEADING && s && b->end <= rlen) {
                int lv = (b->level >= 1 && b->level <= 6) ? b->level : 1;
                buf_printf(html, "<h%d>", lv);
                render_docx_p_inner_html(&d, s, b->start, b->end, html);
                buf_printf(html, "</h%d>\n", lv);
            } else if (is_list && s && b->end <= rlen) {
                if (!in_ul) { buf_puts(html, "<ul>\n"); in_ul = true; }
                buf_puts(html, "<li>");
                render_docx_p_inner_html(&d, s, b->start, b->end, html);
                buf_puts(html, "</li>\n");
            } else if (s && b->end <= rlen) {
                buf_puts(html, "<p>");
                render_docx_p_inner_html(&d, s, b->start, b->end, html);
                buf_puts(html, "</p>\n");
            }

            if (dst && (strcmp(dst, "add") == 0 || strcmp(dst, "mod") == 0)) {
                buf_puts(html, "</div>\n");
            }
        }
        if (in_ul) buf_puts(html, "</ul>\n");

        /* Show removed blocks if diff_mode */
        if (has_snap) {
            for (size_t i = 0; i < snap.n_blocks; i++) {
                const Block *sb = &snap.blocks[i];
                if (sb->type == BLK_TABLE || sb->type == BLK_CELL || sb->type == BLK_HEADER ||
                    sb->type == BLK_FOOTER || sb->type == BLK_FOOTNOTE || sb->type == BLK_COMMENT) continue;
                if (!doc_find_block(&d, sb->id) && sb->text_len > 0) {
                    buf_puts(html, "<div class=\"dp-diff-del\"><span class=\"dp-diff-tag\">REMOVED</span>");
                    html_esc(html, sb->text, sb->text_len);
                    buf_puts(html, "</div>\n");
                }
            }
        }

        /* Footnotes */
        bool any_fn = false;
        for (size_t i = 0; i < d.n_blocks; i++) {
            if (d.blocks[i].type == BLK_FOOTNOTE) { any_fn = true; break; }
        }
        if (any_fn) {
            buf_puts(html, "<section class=\"dp-fn\"><strong>Footnotes</strong><ol>\n");
            for (size_t i = 0; i < d.n_blocks; i++) {
                if (d.blocks[i].type != BLK_FOOTNOTE) continue;
                buf_puts(html, "<li>");
                html_esc(html, d.blocks[i].text, d.blocks[i].text_len);
                buf_puts(html, "</li>\n");
            }
            buf_puts(html, "</ol></section>\n");
        }

        /* Footers */
        for (size_t i = 0; i < d.n_blocks; i++) {
            if (d.blocks[i].type == BLK_FOOTER && d.blocks[i].text_len > 0) {
                buf_puts(html, "<div class=\"dp-ftr\">");
                html_esc(html, d.blocks[i].text, d.blocks[i].text_len);
                buf_puts(html, "</div>\n");
            }
        }
        buf_puts(html, "</article>\n");

        /* Comments panel */
        bool any_cmt = false;
        for (size_t i = 0; i < d.n_blocks; i++) {
            if (d.blocks[i].type == BLK_COMMENT) { any_cmt = true; break; }
        }
        if (any_cmt) {
            buf_puts(html, "<section class=\"dp-panel\"><h3>Comments</h3>\n");
            for (size_t i = 0; i < d.n_blocks; i++) {
                const Block *c = &d.blocks[i];
                if (c->type != BLK_COMMENT) continue;
                buf_puts(html, "<div class=\"dp-cmt\"><div class=\"dp-cmt-meta\">");
                html_esc(html, c->author[0] ? c->author : "Reviewer", strlen(c->author[0] ? c->author : "Reviewer"));
                if (c->date[0]) { buf_puts(html, " &middot; "); html_esc(html, c->date, strlen(c->date)); }
                buf_puts(html, "</div><div>");
                html_esc(html, c->text, c->text_len);
                buf_puts(html, "</div></div>\n");
            }
            buf_puts(html, "</section>\n");
        }
    } else if (d.kind == DOC_PPTX) {
        int cur_slide = 0;
        for (size_t i = 0; i < d.n_blocks; i++) {
            const Block *b = &d.blocks[i];
            int snum = (b->id[0] == 's' && isdigit((unsigned char)b->id[1])) ? atoi(b->id + 1) : 1;
            if (snum != cur_slide) {
                if (cur_slide > 0) buf_puts(html, "</div>\n");
                cur_slide = snum;
                buf_printf(html, "<div class=\"dp-slide\"><div class=\"dp-slide-num\">Slide %d</div>\n", cur_slide);
            }
            if (b->type == BLK_SLIDE) continue;
            if (b->type == BLK_HEADING) {
                buf_puts(html, "<h2>"); html_esc(html, b->text, b->text_len); buf_puts(html, "</h2>\n");
            } else if (b->type == BLK_PARA || b->type == BLK_CELL) {
                if (b->text_len > 0) {
                    buf_puts(html, "<p>"); html_esc(html, b->text, b->text_len); buf_puts(html, "</p>\n");
                }
            } else if (b->type == BLK_NOTE && b->text_len > 0) {
                buf_puts(html, "<div class=\"dp-slide-notes\"><strong>Notes:</strong> ");
                html_esc(html, b->text, b->text_len);
                buf_puts(html, "</div>\n");
            }
        }
        if (cur_slide > 0) buf_puts(html, "</div>\n");
    } else if (d.kind == DOC_XLSX) {
        buf_puts(html, "<div class=\"dp-paper\"><div class=\"dp-tabs\">");
        int sidx = 0;
        for (size_t i = 0; i < d.n_blocks; i++) {
            if (d.blocks[i].type != BLK_SHEET) continue;
            const char *sn = d.blocks[i].author[0] ? d.blocks[i].author : d.blocks[i].id;
            buf_printf(html, "<button class=\"dp-tab%s\" onclick=\"dpTab(%d)\">",
                       sidx == 0 ? " active" : "", sidx);
            html_esc(html, sn, strlen(sn));
            buf_puts(html, "</button>");
            sidx++;
        }
        buf_puts(html, "</div>\n");
        sidx = 0;
        for (size_t i = 0; i < d.n_blocks; i++) {
            const Block *sb = &d.blocks[i];
            if (sb->type != BLK_SHEET) continue;
            buf_printf(html, "<div class=\"dp-sheet%s\" id=\"dp-sheet-%d\"><table>\n",
                       sidx == 0 ? " active" : "", sidx);
            int max_r = 0, max_c = -1;
            for (size_t k = 0; k < d.n_blocks; k++) {
                const Block *cb = &d.blocks[k];
                if (cb->type != BLK_CELL || strcmp(cb->entry, sb->entry) != 0) continue;
                const char *bang = strchr(cb->id, '!');
                int c = 0, r = 0;
                if (bang && parse_xlsx_ref_local(bang + 1, &c, &r)) {
                    if (r > max_r) max_r = r;
                    if (c > max_c) max_c = c;
                }
            }
            if (max_r > 0 && max_c >= 0 && max_r <= 5000 && max_c < 256) {
                int ncols = max_c + 1;
                const Block **grid = calloc((size_t)max_r * (size_t)ncols, sizeof(Block *));
                if (grid) {
                    for (size_t k = 0; k < d.n_blocks; k++) {
                        const Block *cb = &d.blocks[k];
                        if (cb->type != BLK_CELL || strcmp(cb->entry, sb->entry) != 0) continue;
                        const char *bang = strchr(cb->id, '!');
                        int c = 0, r = 0;
                        if (bang && parse_xlsx_ref_local(bang + 1, &c, &r) && r >= 1 && r <= max_r && c >= 0 && c < ncols) {
                            grid[(size_t)(r - 1) * (size_t)ncols + (size_t)c] = cb;
                        }
                    }
                    for (int r = 0; r < max_r; r++) {
                        buf_puts(html, "<tr>");
                        const char *tag = (r == 0) ? "th" : "td";
                        for (int c = 0; c < ncols; c++) {
                            const Block *cb = grid[(size_t)r * (size_t)ncols + (size_t)c];
                            buf_printf(html, "<%s>", tag);
                            if (cb && cb->text) html_esc(html, cb->text, cb->text_len);
                            buf_printf(html, "</%s>", tag);
                        }
                        buf_puts(html, "</tr>\n");
                    }
                    free(grid);
                }
            }
            buf_puts(html, "</table></div>\n");
            sidx++;
        }
        buf_puts(html, "</div><script>function dpTab(n){document.querySelectorAll('.dp-tab').forEach((b,i)=>b.classList.toggle('active',i===n));"
                       "document.querySelectorAll('.dp-sheet').forEach((s,i)=>s.classList.toggle('active',i===n));}</script>\n");
    } else if (d.kind == DOC_PDF) {
        for (size_t i = 0; i < d.n_blocks; i++) {
            const Block *b = &d.blocks[i];
            int pnum = b->level > 0 ? b->level : (int)(i + 1);
            buf_printf(html, "<section class=\"dp-page\"><div class=\"dp-page-hdr\">Page %d</div><pre>", pnum);
            html_esc(html, b->text, b->text_len);
            buf_puts(html, "</pre></section>\n");
        }
    } else {
        buf_puts(html, "<article class=\"dp-paper\">\n");
        for (size_t i = 0; i < d.n_blocks; i++) {
            const Block *b = &d.blocks[i];
            if (b->type == BLK_HEADING) {
                int lv = (b->level >= 1 && b->level <= 6) ? b->level : 1;
                buf_printf(html, "<h%d>", lv); html_esc(html, b->text, b->text_len); buf_printf(html, "</h%d>\n", lv);
            } else if (b->type == BLK_CODE) {
                buf_puts(html, "<pre><code>"); html_esc(html, b->text, b->text_len); buf_puts(html, "</code></pre>\n");
            } else if (b->type == BLK_QUOTE) {
                buf_puts(html, "<blockquote>"); html_esc(html, b->text, b->text_len); buf_puts(html, "</blockquote>\n");
            } else if (b->text_len > 0) {
                buf_puts(html, "<p>"); html_esc(html, b->text, b->text_len); buf_puts(html, "</p>\n");
            }
        }
        buf_puts(html, "</article>\n");
    }

    if (live_reload) {
        buf_puts(html,
            "<script>(function(){var last=null;"
            "setInterval(function(){fetch('/__mtime',{cache:'no-store'}).then(function(r){return r.text();})"
            ".then(function(t){if(last===null){last=t;}else if(t!==last){location.reload();}}).catch(function(){});},500);})();</script>\n");
    }

    buf_puts(html, "</div></body></html>\n");

    if (has_snap) doc_free(&snap);
    doc_free(&d);
    return 0;
}

/* ---- PNG page preview via soffice + pdftoppm ---- */
static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int run_proc_silent(const char *exe, char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); close(dn); }
        execv(exe, argv);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int preview_png(const char *path, const char *out_dir, int dpi, Buf *out) {
    char pdftoppm[1024] = "";
    char soffice[1024] = "";
    bool is_pdf = (detect_doc_kind(path) == DOC_PDF);

    if (!find_exe_on_path("pdftoppm", pdftoppm, sizeof(pdftoppm))) {
        buf_puts(out, "{\"ok\":false,\"error\":\"PNG preview requires 'pdftoppm' (poppler-utils) on PATH. Install poppler-utils/poppler, or omit --format png to use the built-in zero-dependency HTML preview.\"}");
        return 1;
    }
    if (!is_pdf &&
        !find_exe_on_path("soffice", soffice, sizeof(soffice)) &&
        !find_exe_on_path("libreoffice", soffice, sizeof(soffice))) {
        buf_puts(out, "{\"ok\":false,\"error\":\"PNG preview for Office documents requires LibreOffice ('soffice') and 'pdftoppm' on PATH. Install libreoffice + poppler-utils, or omit --format png to use the built-in zero-dependency HTML preview.\"}");
        return 1;
    }

    char default_dir[1024];
    const char *dest_dir = out_dir;
    if (!dest_dir || !dest_dir[0]) {
        const char *dot = strrchr(path, '.');
        size_t stem = dot ? (size_t)(dot - path) : strlen(path);
        if (stem >= sizeof(default_dir) - 16) stem = sizeof(default_dir) - 16;
        memcpy(default_dir, path, stem);
        strcpy(default_dir + stem, "-preview");
        dest_dir = default_dir;
    }
    mkdir(dest_dir, 0755);

    char pdf_path[1024] = "";
    char tmpdir[128] = "";
    if (is_pdf) {
        snprintf(pdf_path, sizeof(pdf_path), "%s", path);
    } else {
        snprintf(tmpdir, sizeof(tmpdir), "/tmp/docpatch-prev-%ld", (long)getpid());
        mkdir(tmpdir, 0700);
        char *argv_s[] = { soffice, "--headless", "--convert-to", "pdf", "--outdir", tmpdir, (char *)path, NULL };
        if (run_proc_silent(soffice, argv_s) != 0) {
            rmdir(tmpdir);
            buf_puts(out, "{\"ok\":false,\"error\":\"LibreOffice PDF conversion failed\"}");
            return 1;
        }
        DIR *td = opendir(tmpdir);
        if (td) {
            struct dirent *de;
            while ((de = readdir(td)) != NULL) {
                size_t nl = strlen(de->d_name);
                if (nl > 4 && strcasecmp(de->d_name + nl - 4, ".pdf") == 0) {
                    snprintf(pdf_path, sizeof(pdf_path), "%s/%s", tmpdir, de->d_name);
                    break;
                }
            }
            closedir(td);
        }
        if (!pdf_path[0]) {
            rmdir(tmpdir);
            buf_puts(out, "{\"ok\":false,\"error\":\"LibreOffice produced no PDF file\"}");
            return 1;
        }
    }

    if (dpi <= 0) dpi = 150;
    char dpi_str[16];
    snprintf(dpi_str, sizeof(dpi_str), "%d", dpi);
    char prefix[1080];
    snprintf(prefix, sizeof(prefix), "%s/page", dest_dir);

    char *argv_p[] = { pdftoppm, "-png", "-r", dpi_str, pdf_path, prefix, NULL };
    int prc = run_proc_silent(pdftoppm, argv_p);
    if (tmpdir[0]) {
        unlink(pdf_path);
        rmdir(tmpdir);
    }
    if (prc != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":\"pdftoppm failed rendering PNG pages\"}");
        return 1;
    }

    /* Collect generated page-*.png files */
    char **pages = NULL;
    size_t n_pages = 0, cap_pages = 0;
    DIR *od = opendir(dest_dir);
    if (od) {
        struct dirent *de;
        while ((de = readdir(od)) != NULL) {
            size_t nl = strlen(de->d_name);
            if (strncmp(de->d_name, "page-", 5) == 0 && nl > 9 && strcasecmp(de->d_name + nl - 4, ".png") == 0) {
                char full[1536];
                snprintf(full, sizeof(full), "%s/%s", dest_dir, de->d_name);
                if (n_pages == cap_pages) {
                    cap_pages = cap_pages ? cap_pages * 2 : 16;
                    pages = realloc(pages, cap_pages * sizeof(char *));
                }
                pages[n_pages++] = dh_strdup(full);
            }
        }
        closedir(od);
    }
    if (n_pages > 1) qsort(pages, n_pages, sizeof(char *), cmp_str_ptr);

    buf_puts(out, "{\"ok\":true,\"format\":\"png\",\"out_dir\":"); buf_json_cstr(out, dest_dir);
    buf_printf(out, ",\"dpi\":%d,\"pages\":[", dpi);
    for (size_t i = 0; i < n_pages; i++) {
        if (i) buf_putc(out, ',');
        buf_json_cstr(out, pages[i]);
        free(pages[i]);
    }
    free(pages);
    buf_printf(out, "],\"count\":%zu}", n_pages);
    return 0;
}

/* ---- Live local browser preview server (127.0.0.1 only) ---- */
static void send_http(int fd, const char *status, const char *ctype, const char *body, size_t blen) {
    Buf hdr; buf_init(&hdr);
    buf_printf(&hdr,
        "HTTP/1.1 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        status, ctype, blen);
    ssize_t w1 = write(fd, hdr.data, hdr.len);
    ssize_t w2 = (blen > 0) ? write(fd, body, blen) : 0;
    (void)w1; (void)w2;
    buf_free(&hdr);
}

static int preview_serve(const char *path, bool diff_mode, int snapshot_ver, int req_port, bool open_browser) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        fprintf(stderr, "docpatch preview: socket() failed: %s\n", strerror(errno));
        return 1;
    }
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (req_port < 0) {
        /* Try default 4173 first, fallback to ephemeral 0 */
        addr.sin_port = htons(4173);
        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            addr.sin_port = htons(0);
            if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
                fprintf(stderr, "docpatch preview: bind() failed: %s\n", strerror(errno));
                close(srv);
                return 1;
            }
        }
    } else {
        addr.sin_port = htons((uint16_t)req_port);
        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            fprintf(stderr, "docpatch preview: bind(127.0.0.1:%d) failed: %s\n", req_port, strerror(errno));
            close(srv);
            return 1;
        }
    }

    if (listen(srv, 16) != 0) {
        fprintf(stderr, "docpatch preview: listen() failed: %s\n", strerror(errno));
        close(srv);
        return 1;
    }

    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr *)&addr, &alen) != 0) {
        close(srv);
        return 1;
    }
    int actual_port = ntohs(addr.sin_port);
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d", actual_port);
    printf("%s\n", url);
    fflush(stdout);

    if (open_browser) {
        char opener[1024] = "";
#ifdef __APPLE__
        const char *open_cmd = "open";
#else
        const char *open_cmd = "xdg-open";
#endif
        if (find_exe_on_path(open_cmd, opener, sizeof(opener))) {
            pid_t pid = fork();
            if (pid == 0) {
                int dn = open("/dev/null", O_WRONLY);
                if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); close(dn); }
                execl(opener, opener, url, (char *)NULL);
                _exit(0);
            }
        }
    }

    g_preview_stop = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = preview_sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Do NOT set SA_RESTART so accept() wakes immediately */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    while (!g_preview_stop) {
        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char req[1024];
        ssize_t n = read(cfd, req, sizeof(req) - 1);
        if (n > 0) {
            req[n] = '\0';
            if (strncmp(req, "GET /__mtime", 12) == 0) {
                struct stat st;
                char mbuf[64] = "0:0";
                if (stat(path, &st) == 0) {
                    snprintf(mbuf, sizeof(mbuf), "%lld:%lld", (long long)st.st_mtime, (long long)st.st_size);
                }
                send_http(cfd, "200 OK", "text/plain; charset=utf-8", mbuf, strlen(mbuf));
            } else if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) {
                Buf html; buf_init(&html);
                char err[256] = "";
                if (build_preview_html(path, diff_mode, snapshot_ver, true, &html, err, sizeof(err)) == 0) {
                    send_http(cfd, "200 OK", "text/html; charset=utf-8", html.data, html.len);
                } else {
                    send_http(cfd, "500 Internal Server Error", "text/plain; charset=utf-8", err, strlen(err));
                }
                buf_free(&html);
            } else {
                const char *nf = "Not Found";
                send_http(cfd, "404 Not Found", "text/plain; charset=utf-8", nf, strlen(nf));
            }
        }
        close(cfd);
    }

    close(srv);
    return 0;
}

int cmd_preview(const char *path, const char *fmt, const char *out_path, bool diff_mode,
                int snapshot_ver, int dpi, bool json_mode, bool serve_mode, int port,
                bool open_browser, Buf *out) {
    if (serve_mode) {
        return preview_serve(path, diff_mode, snapshot_ver, port, open_browser);
    }

    const char *use_fmt = (fmt && fmt[0]) ? fmt : "html";
    if (strcmp(use_fmt, "png") == 0) {
        return preview_png(path, out_path, dpi, out);
    }
    if (strcmp(use_fmt, "html") != 0) {
        buf_puts(out, "{\"ok\":false,\"error\":\"unsupported preview format (expected html or png)\"}");
        return 1;
    }

    Buf html; buf_init(&html);
    char err[256] = "";
    if (build_preview_html(path, diff_mode, snapshot_ver, false, &html, err, sizeof(err)) != 0) {
        buf_free(&html);
        buf_puts(out, "{\"ok\":false,\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        return 1;
    }

    if (out_path && out_path[0]) {
        if (write_file_atomic(out_path, html.data ? html.data : "", html.len) != 0) {
            buf_free(&html);
            buf_puts(out, "{\"ok\":false,\"error\":\"failed writing preview HTML\"}");
            return 1;
        }
        buf_puts(out, "{\"ok\":true,\"format\":\"html\",\"path\":"); buf_json_cstr(out, out_path);
        buf_printf(out, ",\"bytes\":%zu}", html.len);
        buf_free(&html);
        return 0;
    }

    if (json_mode) {
        buf_puts(out, "{\"ok\":true,\"format\":\"html\",\"content\":");
        buf_json_str(out, html.data ? html.data : "", html.len);
        buf_putc(out, '}');
    } else {
        if (html.len > 0) buf_append(out, html.data, html.len);
    }
    buf_free(&html);
    return 0;
}
