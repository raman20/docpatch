#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

/* ---- Dynamic byte buffer ---- */
void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

void buf_reserve(Buf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < need) ncap *= 2;
    char *p = realloc(b->data, ncap);
    if (!p) { fprintf(stderr, "out of memory\n"); abort(); }
    b->data = p;
    b->cap = ncap;
}

void buf_append(Buf *b, const void *src, size_t n) {
    if (n == 0) {
        if (!b->data) { buf_reserve(b, 0); b->data[0] = '\0'; }
        return;
    }
    buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_puts(Buf *b, const char *s) {
    if (!s) return;
    buf_append(b, s, strlen(s));
}

void buf_putc(Buf *b, char c) {
    buf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void buf_printf(Buf *b, const char *fmt, ...) {
    if (!fmt) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        buf_reserve(b, (size_t)n);
        vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

void buf_json_str(Buf *b, const char *s, size_t len) {
    buf_putc(b, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  buf_puts(b, "\\\""); break;
            case '\\': buf_puts(b, "\\\\"); break;
            case '\b': buf_puts(b, "\\b"); break;
            case '\f': buf_puts(b, "\\f"); break;
            case '\n': buf_puts(b, "\\n"); break;
            case '\r': buf_puts(b, "\\r"); break;
            case '\t': buf_puts(b, "\\t"); break;
            default:
                if (c < 0x20) buf_printf(b, "\\u%04x", c);
                else buf_putc(b, (char)c);
        }
    }
    buf_putc(b, '"');
}

void buf_json_cstr(Buf *b, const char *s) {
    if (!s) { buf_puts(b, "null"); return; }
    buf_json_str(b, s, strlen(s));
}

void buf_xml_escape(Buf *b, const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        switch (s[i]) {
            case '&':  buf_puts(b, "&amp;"); break;
            case '<':  buf_puts(b, "&lt;"); break;
            case '>':  buf_puts(b, "&gt;"); break;
            case '"':  buf_puts(b, "&quot;"); break;
            case '\'': buf_puts(b, "&apos;"); break;
            default:   buf_putc(b, s[i]); break;
        }
    }
}

static void append_utf8(Buf *b, unsigned int cp) {
    if (cp < 0x80) {
        buf_putc(b, (char)cp);
    } else if (cp < 0x800) {
        buf_putc(b, (char)(0xC0 | (cp >> 6)));
        buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_putc(b, (char)(0xE0 | (cp >> 12)));
        buf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        buf_putc(b, (char)(0xF0 | (cp >> 18)));
        buf_putc(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    }
}

void buf_base64_encode(Buf *b, const uint8_t *data, size_t len) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0;
    while (i + 3 <= len) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8) | (uint32_t)data[i + 2];
        buf_putc(b, tbl[(v >> 18) & 63]);
        buf_putc(b, tbl[(v >> 12) & 63]);
        buf_putc(b, tbl[(v >> 6) & 63]);
        buf_putc(b, tbl[v & 63]);
        i += 3;
    }
    if (i + 1 == len) {
        uint32_t v = (uint32_t)data[i] << 16;
        buf_putc(b, tbl[(v >> 18) & 63]);
        buf_putc(b, tbl[(v >> 12) & 63]);
        buf_putc(b, '=');
        buf_putc(b, '=');
    } else if (i + 2 == len) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8);
        buf_putc(b, tbl[(v >> 18) & 63]);
        buf_putc(b, tbl[(v >> 12) & 63]);
        buf_putc(b, tbl[(v >> 6) & 63]);
        buf_putc(b, '=');
    }
}

bool find_exe_on_path(const char *name, char *out, size_t out_cap) {
    if (!name || !name[0]) return false;
    if (strchr(name, '/')) {
        if (access(name, X_OK) == 0) {
            if (out && out_cap) snprintf(out, out_cap, "%s", name);
            return true;
        }
        return false;
    }
    const char *path_env = getenv("PATH");
    if (!path_env) return false;
    const char *p = path_env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen > 0 && dlen + 1 + strlen(name) + 1 < 1024) {
            char cand[1024];
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            strcpy(cand + dlen + 1, name);
            if (access(cand, X_OK) == 0) {
                if (out && out_cap) snprintf(out, out_cap, "%s", cand);
                return true;
            }
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

void buf_xml_unescape(Buf *b, const char *s, size_t len) {
    for (size_t i = 0; i < len; ) {
        if (s[i] == '&') {
            size_t j = i + 1;
            while (j < len && j - i < 12 && s[j] != ';') j++;
            if (j < len && s[j] == ';') {
                size_t elen = j - i - 1;
                const char *e = s + i + 1;
                if (elen == 3 && memcmp(e, "amp", 3) == 0)  { buf_putc(b, '&');  i = j + 1; continue; }
                if (elen == 2 && memcmp(e, "lt", 2) == 0)   { buf_putc(b, '<');  i = j + 1; continue; }
                if (elen == 2 && memcmp(e, "gt", 2) == 0)   { buf_putc(b, '>');  i = j + 1; continue; }
                if (elen == 4 && memcmp(e, "quot", 4) == 0) { buf_putc(b, '"');  i = j + 1; continue; }
                if (elen == 4 && memcmp(e, "apos", 4) == 0) { buf_putc(b, '\''); i = j + 1; continue; }
                if (elen == 4 && memcmp(e, "nbsp", 4) == 0) { buf_putc(b, ' ');  i = j + 1; continue; }
                if (elen > 1 && e[0] == '#') {
                    unsigned int cp = 0;
                    if (e[1] == 'x' || e[1] == 'X') cp = (unsigned int)strtoul(e + 2, NULL, 16);
                    else cp = (unsigned int)strtoul(e + 1, NULL, 10);
                    if (cp > 0) { append_utf8(b, cp); i = j + 1; continue; }
                }
            }
        }
        buf_putc(b, s[i++]);
    }
}

/* ---- Hashing & string/file helpers ---- */
uint64_t fnv1a_64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void hash_hex12(const void *data, size_t len, char out[13]) {
    uint64_t h = fnv1a_64(data, len);
    snprintf(out, 13, "%012llx", (unsigned long long)(h & 0xFFFFFFFFFFFFULL));
}

char *dh_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) abort();
    memcpy(p, s, n + 1);
    return p;
}

char *dh_strndup(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) abort();
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

int count_words(const char *s, size_t len) {
    int w = 0;
    bool in = false;
    for (size_t i = 0; i < len; i++) {
        if (isspace((unsigned char)s[i])) in = false;
        else if (!in) { in = true; w++; }
    }
    return w;
}

void iso8601_utc_now(char out[40]) {
    time_t now = time(NULL);
    struct tm gm;
    gmtime_r(&now, &gm);
    strftime(out, 40, "%Y-%m-%dT%H:%M:%SZ", &gm);
}

char *read_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

int write_file_atomic(const char *path, const void *data, size_t len) {
    size_t plen = strlen(path);
    char *tmp = malloc(plen + 32);
    if (!tmp) return -1;
    snprintf(tmp, plen + 32, "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(tmp); return -1; }
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f); unlink(tmp); free(tmp); return -1;
    }
    if (fclose(f) != 0) { unlink(tmp); free(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); free(tmp); return -1; }
    free(tmp);
    return 0;
}

/* ---- Minimal recursive-descent JSON parser ---- */
typedef struct {
    const char *s;
    size_t      len;
    size_t      pos;
    char       *err;
    size_t      err_cap;
} JP;

static void jp_skip_ws(JP *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static int jp_err(JP *p, const char *msg) {
    if (p->err && p->err_cap > 0)
        snprintf(p->err, p->err_cap, "JSON error at byte %zu: %s", p->pos, msg);
    return -1;
}

static int jp_parse_val(JP *p, JVal *out);

static int jp_parse_str(JP *p, char **out_s, size_t *out_len) {
    if (p->pos >= p->len || p->s[p->pos] != '"') return jp_err(p, "expected quote");
    p->pos++;
    Buf b; buf_init(&b);
    while (p->pos < p->len) {
        char c = p->s[p->pos++];
        if (c == '"') {
            if (!b.data) buf_puts(&b, "");
            *out_s = b.data;
            if (out_len) *out_len = b.len;
            return 0;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { buf_free(&b); return jp_err(p, "unterminated escape"); }
            char e = p->s[p->pos++];
            switch (e) {
                case '"':  buf_putc(&b, '"'); break;
                case '\\': buf_putc(&b, '\\'); break;
                case '/':  buf_putc(&b, '/'); break;
                case 'b':  buf_putc(&b, '\b'); break;
                case 'f':  buf_putc(&b, '\f'); break;
                case 'n':  buf_putc(&b, '\n'); break;
                case 'r':  buf_putc(&b, '\r'); break;
                case 't':  buf_putc(&b, '\t'); break;
                case 'u': {
                    if (p->pos + 4 > p->len) { buf_free(&b); return jp_err(p, "bad \\u"); }
                    char hx[5]; memcpy(hx, p->s + p->pos, 4); hx[4] = '\0';
                    unsigned int cp = (unsigned int)strtoul(hx, NULL, 16);
                    p->pos += 4;
                    /* Handle UTF-16 surrogate pairs */
                    if (cp >= 0xD800 && cp <= 0xDBFF && p->pos + 6 <= p->len &&
                        p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                        char hx2[5]; memcpy(hx2, p->s + p->pos + 2, 4); hx2[4] = '\0';
                        unsigned int lo = (unsigned int)strtoul(hx2, NULL, 16);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            p->pos += 6;
                        }
                    }
                    append_utf8(&b, cp);
                    break;
                }
                default: buf_free(&b); return jp_err(p, "invalid escape");
            }
        } else {
            buf_putc(&b, c);
        }
    }
    buf_free(&b);
    return jp_err(p, "unterminated string");
}

static void jval_free_contents(JVal *v) {
    if (!v) return;
    if (v->type == J_STR) free(v->sval);
    else if (v->type == J_ARR) {
        for (size_t i = 0; i < v->len; i++) jval_free_contents(&v->items[i]);
        free(v->items);
    } else if (v->type == J_OBJ) {
        for (size_t i = 0; i < v->len; i++) {
            free(v->keys[i]);
            jval_free_contents(&v->items[i]);
        }
        free(v->keys);
        free(v->items);
    }
    memset(v, 0, sizeof(*v));
}

void json_free(JVal *v) {
    if (!v) return;
    jval_free_contents(v);
    free(v);
}

static int jp_parse_val(JP *p, JVal *out) {
    memset(out, 0, sizeof(*out));
    jp_skip_ws(p);
    if (p->pos >= p->len) return jp_err(p, "unexpected EOF");
    char c = p->s[p->pos];
    if (c == '"') {
        out->type = J_STR;
        return jp_parse_str(p, &out->sval, &out->slen);
    }
    if (c == '{') {
        out->type = J_OBJ;
        p->pos++;
        jp_skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return 0; }
        for (;;) {
            jp_skip_ws(p);
            char *k = NULL;
            if (jp_parse_str(p, &k, NULL) != 0) { jval_free_contents(out); return -1; }
            jp_skip_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') {
                free(k); jval_free_contents(out); return jp_err(p, "expected ':'");
            }
            p->pos++;
            if (out->len == out->cap) {
                size_t nc = out->cap ? out->cap * 2 : 8;
                out->keys = realloc(out->keys, nc * sizeof(char *));
                out->items = realloc(out->items, nc * sizeof(JVal));
                out->cap = nc;
            }
            out->keys[out->len] = k;
            if (jp_parse_val(p, &out->items[out->len]) != 0) {
                out->len++;
                jval_free_contents(out);
                return -1;
            }
            out->len++;
            jp_skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return 0; }
            jval_free_contents(out);
            return jp_err(p, "expected ',' or '}'");
        }
    }
    if (c == '[') {
        out->type = J_ARR;
        p->pos++;
        jp_skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return 0; }
        for (;;) {
            if (out->len == out->cap) {
                size_t nc = out->cap ? out->cap * 2 : 8;
                out->items = realloc(out->items, nc * sizeof(JVal));
                out->cap = nc;
            }
            if (jp_parse_val(p, &out->items[out->len]) != 0) {
                out->len++;
                jval_free_contents(out);
                return -1;
            }
            out->len++;
            jp_skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return 0; }
            jval_free_contents(out);
            return jp_err(p, "expected ',' or ']'");
        }
    }
    if (c == 't' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) {
        out->type = J_BOOL; out->bval = true; p->pos += 4; return 0;
    }
    if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) {
        out->type = J_BOOL; out->bval = false; p->pos += 5; return 0;
    }
    if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) {
        out->type = J_NULL; p->pos += 4; return 0;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        char *endp = NULL;
        out->type = J_NUM;
        out->nval = strtod(p->s + p->pos, &endp);
        if (!endp || endp == p->s + p->pos) return jp_err(p, "invalid number");
        p->pos = (size_t)(endp - p->s);
        return 0;
    }
    return jp_err(p, "unexpected token");
}

JVal *json_parse(const char *src, size_t len, char *err, size_t err_cap) {
    JVal *v = calloc(1, sizeof(JVal));
    if (!v) return NULL;
    JP p = { .s = src, .len = len, .pos = 0, .err = err, .err_cap = err_cap };
    if (jp_parse_val(&p, v) != 0) { free(v); return NULL; }
    jp_skip_ws(&p);
    if (p.pos != p.len) {
        jp_err(&p, "trailing garbage");
        json_free(v);
        return NULL;
    }
    return v;
}

JVal *json_obj_get(const JVal *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->len; i++) {
        if (strcmp(obj->keys[i], key) == 0) return &obj->items[i];
    }
    return NULL;
}

const char *json_obj_str(const JVal *obj, const char *key) {
    JVal *v = json_obj_get(obj, key);
    return (v && v->type == J_STR) ? v->sval : NULL;
}

bool json_obj_bool(const JVal *obj, const char *key, bool def) {
    JVal *v = json_obj_get(obj, key);
    return (v && v->type == J_BOOL) ? v->bval : def;
}

int json_obj_int(const JVal *obj, const char *key, int def) {
    JVal *v = json_obj_get(obj, key);
    return (v && v->type == J_NUM) ? (int)v->nval : def;
}

double json_obj_double(const JVal *obj, const char *key, double def) {
    JVal *v = json_obj_get(obj, key);
    return (v && v->type == J_NUM) ? v->nval : def;
}

void json_emit(Buf *b, const JVal *v) {
    if (!v) { buf_puts(b, "null"); return; }
    switch (v->type) {
        case J_NULL: buf_puts(b, "null"); break;
        case J_BOOL: buf_puts(b, v->bval ? "true" : "false"); break;
        case J_NUM:  buf_printf(b, "%.15g", v->nval); break;
        case J_STR:  buf_json_str(b, v->sval, v->slen); break;
        case J_ARR:
            buf_putc(b, '[');
            for (size_t i = 0; i < v->len; i++) {
                if (i) buf_putc(b, ',');
                json_emit(b, &v->items[i]);
            }
            buf_putc(b, ']');
            break;
        case J_OBJ:
            buf_putc(b, '{');
            for (size_t i = 0; i < v->len; i++) {
                if (i) buf_putc(b, ',');
                buf_json_cstr(b, v->keys[i]);
                buf_putc(b, ':');
                json_emit(b, &v->items[i]);
            }
            buf_putc(b, '}');
            break;
    }
}

/* ---- Document helpers ---- */
const char *block_type_name(BlockType t) {
    switch (t) {
        case BLK_PARA:     return "paragraph";
        case BLK_HEADING:  return "heading";
        case BLK_TABLE:    return "table";
        case BLK_CELL:     return "cell";
        case BLK_HEADER:   return "header";
        case BLK_FOOTER:   return "footer";
        case BLK_FOOTNOTE: return "footnote";
        case BLK_COMMENT:  return "comment";
        case BLK_CODE:     return "code";
        case BLK_LIST:     return "list";
        case BLK_QUOTE:    return "quote";
        case BLK_SLIDE:    return "slide";
        case BLK_NOTE:     return "note";
        case BLK_SHEET:    return "sheet";
        case BLK_PAGE:     return "page";
    }
    return "paragraph";
}

const char *doc_kind_name(DocKind k) {
    switch (k) {
        case DOC_DOCX: return "docx";
        case DOC_MD:   return "md";
        case DOC_HTML: return "html";
        case DOC_TXT:  return "txt";
        case DOC_PPTX: return "pptx";
        case DOC_XLSX: return "xlsx";
        case DOC_PDF:  return "pdf";
    }
    return "md";
}

bool is_ooxml_kind(DocKind k) {
    return k == DOC_DOCX || k == DOC_PPTX || k == DOC_XLSX;
}

DocKind detect_doc_kind(const char *path) {
    size_t n = strlen(path);
    if (n >= 5 && strcasecmp(path + n - 5, ".docx") == 0) return DOC_DOCX;
    if (n >= 5 && strcasecmp(path + n - 5, ".pptx") == 0) return DOC_PPTX;
    if (n >= 5 && strcasecmp(path + n - 5, ".xlsx") == 0) return DOC_XLSX;
    if (n >= 5 && strcasecmp(path + n - 5, ".html") == 0) return DOC_HTML;
    if (n >= 4 && strcasecmp(path + n - 4, ".htm") == 0)  return DOC_HTML;
    if (n >= 4 && strcasecmp(path + n - 4, ".txt") == 0)  return DOC_TXT;
    if (n >= 4 && strcasecmp(path + n - 4, ".pdf") == 0)  return DOC_PDF;
    return DOC_MD;
}

bool is_body_block_type(BlockType t) {
    return t != BLK_HEADER && t != BLK_FOOTER && t != BLK_FOOTNOTE && t != BLK_COMMENT;
}

void doc_add_block(Doc *d, const Block *b) {
    if (d->n_blocks == d->cap_blocks) {
        size_t nc = d->cap_blocks ? d->cap_blocks * 2 : 64;
        d->blocks = realloc(d->blocks, nc * sizeof(Block));
        d->cap_blocks = nc;
    }
    d->blocks[d->n_blocks++] = *b;
}

void doc_clear_blocks(Doc *d) {
    for (size_t i = 0; i < d->n_blocks; i++) free(d->blocks[i].text);
    free(d->blocks);
    d->blocks = NULL;
    d->n_blocks = d->cap_blocks = 0;
}

void doc_add_revision(Doc *d, const TrackedChange *tc) {
    if (d->n_revisions == d->cap_revisions) {
        size_t nc = d->cap_revisions ? d->cap_revisions * 2 : 16;
        d->revisions = realloc(d->revisions, nc * sizeof(TrackedChange));
        d->cap_revisions = nc;
    }
    d->revisions[d->n_revisions++] = *tc;
}

void doc_clear_revisions(Doc *d) {
    for (size_t i = 0; i < d->n_revisions; i++) free(d->revisions[i].text);
    free(d->revisions);
    d->revisions = NULL;
    d->n_revisions = d->cap_revisions = 0;
}

Block *doc_find_block(Doc *d, const char *id) {
    for (size_t i = 0; i < d->n_blocks; i++) {
        if (strcmp(d->blocks[i].id, id) == 0) return &d->blocks[i];
        if (d->blocks[i].alias[0] && strcmp(d->blocks[i].alias, id) == 0) return &d->blocks[i];
    }
    return NULL;
}

int doc_section_range(const Doc *d, const char *heading_id, size_t *out_start, size_t *out_end) {
    size_t idx = d->n_blocks;
    for (size_t i = 0; i < d->n_blocks; i++) {
        if (strcmp(d->blocks[i].id, heading_id) == 0) { idx = i; break; }
    }
    if (idx >= d->n_blocks || d->blocks[idx].type != BLK_HEADING) return -1;
    int lv = d->blocks[idx].level;
    size_t end = idx + 1;
    while (end < d->n_blocks) {
        if (!is_body_block_type(d->blocks[end].type)) break;
        if (d->blocks[end].type == BLK_HEADING && d->blocks[end].level <= lv) break;
        end++;
    }
    if (out_start) *out_start = idx;
    if (out_end) *out_end = end;
    return 0;
}

int doc_load(Doc *d, const char *path, char *err, size_t err_cap) {
    memset(d, 0, sizeof(*d));
    d->kind = detect_doc_kind(path);
    d->path = dh_strdup(path);
    switch (d->kind) {
        case DOC_DOCX: return docx_load(d, path, err, err_cap);
        case DOC_PPTX: return pptx_load(d, path, err, err_cap);
        case DOC_XLSX: return xlsx_load(d, path, err, err_cap);
        case DOC_HTML: return html_load(d, path, err, err_cap);
        case DOC_TXT:  return txt_load(d, path, err, err_cap);
        case DOC_MD:   return md_load(d, path, err, err_cap);
        case DOC_PDF:  return pdf_load(d, path, err, err_cap);
    }
    return -1;
}

void doc_free(Doc *d) {
    doc_clear_blocks(d);
    doc_clear_revisions(d);
    for (size_t i = 0; i < d->n_entries; i++) {
        free(d->entries[i].name);
        free(d->entries[i].data);
    }
    free(d->entries);
    free(d->raw);
    free(d->path);
    memset(d, 0, sizeof(*d));
}

int doc_save(Doc *d, char *err, size_t err_cap) {
    switch (d->kind) {
        case DOC_DOCX: return docx_save(d, err, err_cap);
        case DOC_PPTX: return pptx_save(d, err, err_cap);
        case DOC_XLSX: return xlsx_save(d, err, err_cap);
        case DOC_HTML: return html_save(d, err, err_cap);
        case DOC_TXT:  return txt_save(d, err, err_cap);
        case DOC_MD:   return md_save(d, err, err_cap);
        case DOC_PDF:  snprintf(err, err_cap, "PDF files are read-only in docpatch"); return -1;
    }
    return -1;
}
