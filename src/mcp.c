#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TOOLS_JSON =
"["
"{\"name\":\"doc_outline\",\"description\":\"Headings/slides/sheets/pages, counts, parts, and redlines with IDs/hashes (.docx/.pptx/.xlsx/.pdf/.md/.html/.txt).\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}},"
"{\"name\":\"doc_read\",\"description\":\"Read blocks/cells/sheets/ranges/pages by ID or section (section:true), with optional raw XML/HTML.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"ids\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"xml\":{\"type\":\"boolean\"},\"section\":{\"type\":\"boolean\"}},\"required\":[\"path\",\"ids\"]}},"
"{\"name\":\"doc_search\",\"description\":\"Literal or regex search returning matching IDs, hashes, and snippets.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"query\":{\"type\":\"string\"},\"regex\":{\"type\":\"boolean\"}},\"required\":[\"path\",\"query\"]}},"
"{\"name\":\"doc_patch\",\"description\":\"Atomic hash-checked patch ops (replace_text/block/section, insert_after/table/list/image, delete, set_cell, add/delete_row, edit_part, add_comment/footnote, accept/reject_changes; optional dry_run).\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"ops\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}},\"track_changes\":{\"type\":\"boolean\"},\"author\":{\"type\":\"string\"},\"dry_run\":{\"type\":\"boolean\"}},\"required\":[\"path\",\"ops\"]}},"
"{\"name\":\"doc_history\",\"description\":\"Diff against or revert to a local snapshot.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"action\":{\"type\":\"string\",\"enum\":[\"diff\",\"revert\"]},\"version\":{\"type\":\"integer\"}},\"required\":[\"path\",\"action\"]}},"
"{\"name\":\"doc_validate\",\"description\":\"Validate OOXML ZIP/XML/rels, PDF, HTML, Markdown, or text.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}},"
"{\"name\":\"doc_create\",\"description\":\"Create a .docx from Markdown/title, or clone a .docx/.pptx/.xlsx template with {{placeholder}} vars.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"markdown\":{\"type\":\"string\"},\"title\":{\"type\":\"string\"},\"from_template\":{\"type\":\"string\"},\"vars\":{\"type\":\"object\"}},\"required\":[\"path\"]}},"
"{\"name\":\"doc_export\",\"description\":\"Export any supported document to md, html, txt (built-in), or pdf (via LibreOffice).\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"to\":{\"type\":\"string\",\"enum\":[\"md\",\"html\",\"txt\",\"pdf\"]},\"output_path\":{\"type\":\"string\"}},\"required\":[\"path\",\"to\"]}},"
"{\"name\":\"doc_preview\",\"description\":\"Generate self-contained HTML preview (with tracked changes, comments, optional snapshot diff) or PNG page images.\","
  "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"format\":{\"type\":\"string\",\"enum\":[\"html\",\"png\"]},\"output_path\":{\"type\":\"string\"},\"diff\":{\"type\":\"boolean\"},\"snapshot\":{\"type\":\"integer\"},\"dpi\":{\"type\":\"integer\"}},\"required\":[\"path\"]}}"
"]";

static void mcp_send_result(const JVal *id, const char *result_json) {
    Buf b; buf_init(&b);
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    json_emit(&b, id);
    buf_puts(&b, ",\"result\":");
    buf_puts(&b, result_json);
    buf_puts(&b, "}\n");
    fwrite(b.data, 1, b.len, stdout);
    fflush(stdout);
    buf_free(&b);
}

static void mcp_send_error(const JVal *id, int code, const char *msg) {
    Buf b; buf_init(&b);
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    json_emit(&b, id);
    buf_printf(&b, ",\"error\":{\"code\":%d,\"message\":", code);
    buf_json_cstr(&b, msg);
    buf_puts(&b, "}}\n");
    fwrite(b.data, 1, b.len, stdout);
    fflush(stdout);
    buf_free(&b);
}

static void mcp_handle_call(const JVal *id, const JVal *params) {
    const char *name = json_obj_str(params, "name");
    const JVal *args = json_obj_get(params, "arguments");
    if (!name || !args || args->type != J_OBJ) {
        mcp_send_error(id, -32602, "missing tool name or arguments");
        return;
    }

    const char *path = json_obj_str(args, "path");
    if (!path) { mcp_send_error(id, -32602, "missing required argument: path"); return; }

    Buf res; buf_init(&res);
    int rc = 0;

    if (strcmp(name, "doc_outline") == 0) {
        rc = cmd_outline(path, &res);
    } else if (strcmp(name, "doc_read") == 0) {
        JVal *jids = json_obj_get(args, "ids");
        bool xml = json_obj_bool(args, "xml", false);
        bool sec = json_obj_bool(args, "section", false);
        if (!jids || jids->type != J_ARR || jids->len == 0) {
            buf_free(&res); mcp_send_error(id, -32602, "ids must be a non-empty array"); return;
        }
        const char *ids[256];
        size_t n = 0;
        for (size_t i = 0; i < jids->len && n < 256; i++) {
            if (jids->items[i].type == J_STR) ids[n++] = jids->items[i].sval;
        }
        rc = cmd_read(path, ids, n, xml, sec, &res);
    } else if (strcmp(name, "doc_search") == 0) {
        const char *q = json_obj_str(args, "query");
        bool re = json_obj_bool(args, "regex", false);
        if (!q) { buf_free(&res); mcp_send_error(id, -32602, "missing query"); return; }
        rc = cmd_search(path, q, re, &res);
    } else if (strcmp(name, "doc_patch") == 0) {
        bool dry_run = json_obj_bool(args, "dry_run", false);
        rc = cmd_patch_ex(path, args, dry_run, &res);
    } else if (strcmp(name, "doc_history") == 0) {
        const char *act = json_obj_str(args, "action");
        int ver = json_obj_int(args, "version", 0);
        if (act && strcmp(act, "diff") == 0) rc = cmd_diff(path, ver, &res);
        else if (act && strcmp(act, "revert") == 0) rc = cmd_revert(path, ver, &res);
        else { buf_free(&res); mcp_send_error(id, -32602, "action must be 'diff' or 'revert'"); return; }
    } else if (strcmp(name, "doc_validate") == 0) {
        rc = cmd_validate(path, &res);
    } else if (strcmp(name, "doc_create") == 0) {
        const char *tpl = json_obj_str(args, "from_template");
        if (tpl && tpl[0]) {
            const JVal *vars = json_obj_get(args, "vars");
            rc = cmd_create_from_template(path, tpl, vars, &res);
        } else {
            const char *md = json_obj_str(args, "markdown");
            const char *title = json_obj_str(args, "title");
            rc = cmd_create(path, md ? md : "", md ? strlen(md) : 0, title, &res);
        }
    } else if (strcmp(name, "doc_export") == 0) {
        const char *to = json_obj_str(args, "to");
        const char *outp = json_obj_str(args, "output_path");
        rc = cmd_export(path, to, outp, true, &res);
    } else if (strcmp(name, "doc_preview") == 0) {
        const char *fmt = json_obj_str(args, "format");
        const char *outp = json_obj_str(args, "output_path");
        bool diff = json_obj_bool(args, "diff", false);
        int snap = json_obj_int(args, "snapshot", 0);
        int dpi = json_obj_int(args, "dpi", 150);
        rc = cmd_preview(path, fmt, outp, diff, snap, dpi, true, false, -1, false, &res);
    } else {
        buf_free(&res);
        mcp_send_error(id, -32601, "unknown tool");
        return;
    }

    Buf wrap; buf_init(&wrap);
    buf_puts(&wrap, "{\"content\":[{\"type\":\"text\",\"text\":");
    buf_json_str(&wrap, res.data ? res.data : "", res.len);
    buf_printf(&wrap, "}],\"isError\":%s}", rc != 0 ? "true" : "false");
    mcp_send_result(id, wrap.data);
    buf_free(&wrap);
    buf_free(&res);
}

int mcp_serve(void) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) >= 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (n == 0) continue;

        char err[256] = "";
        JVal *req = json_parse(line, (size_t)n, err, sizeof(err));
        if (!req || req->type != J_OBJ) {
            JVal null_id = { .type = J_NULL };
            mcp_send_error(&null_id, -32700, "parse error");
            json_free(req);
            continue;
        }
        const char *method = json_obj_str(req, "method");
        JVal *id = json_obj_get(req, "id");
        if (!id) { json_free(req); continue; }

        if (!method) {
            mcp_send_error(id, -32600, "missing method");
        } else if (strcmp(method, "initialize") == 0) {
            mcp_send_result(id,
                "{\"protocolVersion\":\"2024-11-05\","
                "\"capabilities\":{\"tools\":{}},"
                "\"serverInfo\":{\"name\":\"docpatch\",\"version\":\"" DOCPATCH_VERSION "\"}}");
        } else if (strcmp(method, "ping") == 0) {
            mcp_send_result(id, "{}");
        } else if (strcmp(method, "tools/list") == 0) {
            Buf b; buf_init(&b);
            buf_puts(&b, "{\"tools\":");
            buf_puts(&b, TOOLS_JSON);
            buf_putc(&b, '}');
            mcp_send_result(id, b.data);
            buf_free(&b);
        } else if (strcmp(method, "tools/call") == 0) {
            mcp_handle_call(id, json_obj_get(req, "params"));
        } else {
            mcp_send_error(id, -32601, "method not found");
        }
        json_free(req);
    }
    free(line);
    return 0;
}
