#define _POSIX_C_SOURCE 200809L
#include "dh.h"
#include "../vendor/miniz.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Pure zero-dependency C11 PDF text/structure reader (uses vendored miniz).
 * Supports classic xref tables, compressed /XRef streams (with PNG predictors),
 * /ObjStm object streams, /Pages trees, /FlateDecode streams, /ToUnicode CMaps
 * (beginbfchar/beginbfrange, UTF-16BE -> UTF-8), literal & hex strings, and
 * standard PDF text operators (BT/ET, Tf, Tj, TJ, ', ", Td, TD, Tm, T*, Do).
 * ============================================================================ */

typedef struct {
    bool   in_use;
    bool   compressed;
    size_t offset;
    int    objstm_num;
    int    objstm_idx;
} PdfXrefEntry;

typedef struct {
    int      objstm_num;
    uint8_t *data;
    size_t   len;
    int      n;
    size_t   first;
    int     *obj_nums;
    size_t  *obj_offs;
} PdfObjStmCache;

typedef struct {
    const uint8_t  *buf;
    size_t          len;
    PdfXrefEntry   *xref;
    size_t          xref_cap;
    int             root_obj;
    PdfObjStmCache *stm_cache;
    size_t          n_stm_cache;
    size_t          cap_stm_cache;
    bool            has_xref_err;
} PdfCtx;

typedef struct {
    uint8_t *data;
    size_t   len;
    bool     owned;
} PdfSlice;

static bool is_pdf_ws(unsigned char c) {
    return c == 0 || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
}

static bool is_pdf_delim(unsigned char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '/' || c == '%';
}

static size_t pdf_skip_ws(const uint8_t *s, size_t len, size_t pos) {
    while (pos < len) {
        if (is_pdf_ws(s[pos])) { pos++; continue; }
        if (s[pos] == '%') {
            while (pos < len && s[pos] != '\n' && s[pos] != '\r') pos++;
            continue;
        }
        break;
    }
    return pos;
}

static void pdf_xref_ensure(PdfCtx *ctx, int obj_num) {
    if (obj_num < 0 || obj_num > 500000) return;
    if ((size_t)obj_num < ctx->xref_cap) return;
    size_t nc = ctx->xref_cap ? ctx->xref_cap * 2 : 1024;
    while (nc <= (size_t)obj_num) nc *= 2;
    if (nc > 524288) nc = (size_t)obj_num + 1;
    PdfXrefEntry *nx = realloc(ctx->xref, nc * sizeof(PdfXrefEntry));
    if (!nx) return;
    memset(nx + ctx->xref_cap, 0, (nc - ctx->xref_cap) * sizeof(PdfXrefEntry));
    ctx->xref = nx;
    ctx->xref_cap = nc;
}

/* ---- Find dictionary key value slice in a PDF dict/object ---- */
static size_t pdf_skip_token(const uint8_t *s, size_t len, size_t pos);

static size_t pdf_skip_value(const uint8_t *s, size_t len, size_t pos) {
    pos = pdf_skip_ws(s, len, pos);
    if (pos >= len) return len;
    if (s[pos] == '<' && pos + 1 < len && s[pos + 1] == '<') {
        int depth = 1;
        pos += 2;
        while (pos + 1 < len && depth > 0) {
            if (s[pos] == '(') { pos = pdf_skip_token(s, len, pos); continue; }
            if (s[pos] == '%') { pos = pdf_skip_ws(s, len, pos); continue; }
            if (s[pos] == '<' && s[pos + 1] == '<') { depth++; pos += 2; continue; }
            if (s[pos] == '>' && s[pos + 1] == '>') { depth--; pos += 2; continue; }
            pos++;
        }
        return pos;
    }
    if (s[pos] == '[') {
        int depth = 1;
        pos++;
        while (pos < len && depth > 0) {
            if (s[pos] == '(') { pos = pdf_skip_token(s, len, pos); continue; }
            if (s[pos] == '%') { pos = pdf_skip_ws(s, len, pos); continue; }
            if (s[pos] == '[') depth++;
            else if (s[pos] == ']') depth--;
            pos++;
        }
        return pos;
    }
    if (s[pos] == '<') {
        pos++;
        while (pos < len && s[pos] != '>') pos++;
        return pos < len ? pos + 1 : len;
    }
    if (s[pos] == '(') {
        int depth = 1;
        pos++;
        while (pos < len && depth > 0) {
            if (s[pos] == '\\' && pos + 1 < len) { pos += 2; continue; }
            if (s[pos] == '(') depth++;
            else if (s[pos] == ')') depth--;
            pos++;
        }
        return pos;
    }
    /* Could be indirect ref: "num gen R" */
    size_t t1 = pdf_skip_token(s, len, pos);
    size_t p2 = pdf_skip_ws(s, len, t1);
    if (p2 < len && isdigit(s[p2])) {
        size_t t2 = pdf_skip_token(s, len, p2);
        size_t p3 = pdf_skip_ws(s, len, t2);
        if (p3 < len && s[p3] == 'R' && (p3 + 1 >= len || is_pdf_ws(s[p3 + 1]) || is_pdf_delim(s[p3 + 1]))) {
            return p3 + 1;
        }
    }
    return t1;
}

static size_t pdf_skip_token(const uint8_t *s, size_t len, size_t pos) {
    pos = pdf_skip_ws(s, len, pos);
    if (pos >= len) return len;
    if (s[pos] == '(') {
        int depth = 1; pos++;
        while (pos < len && depth > 0) {
            if (s[pos] == '\\' && pos + 1 < len) { pos += 2; continue; }
            if (s[pos] == '(') depth++;
            else if (s[pos] == ')') depth--;
            pos++;
        }
        return pos;
    }
    if (s[pos] == '<' && pos + 1 < len && s[pos + 1] == '<') return pos + 2;
    if (s[pos] == '>' && pos + 1 < len && s[pos + 1] == '>') return pos + 2;
    if (s[pos] == '<') {
        pos++;
        while (pos < len && s[pos] != '>') pos++;
        return pos < len ? pos + 1 : len;
    }
    if (s[pos] == '[' || s[pos] == ']' || s[pos] == '{' || s[pos] == '}') return pos + 1;
    if (s[pos] == '/') {
        pos++;
        while (pos < len && !is_pdf_ws(s[pos]) && !is_pdf_delim(s[pos])) pos++;
        return pos;
    }
    while (pos < len && !is_pdf_ws(s[pos]) && !is_pdf_delim(s[pos])) pos++;
    return pos;
}

/* Search top-level keys of a << ... >> dictionary starting at dict_start */
static bool pdf_dict_find(const uint8_t *s, size_t len, const char *key,
                          size_t *val_start, size_t *val_end) {
    /* Find first << */
    size_t pos = 0;
    while (pos + 1 < len) {
        if (s[pos] == '<' && s[pos + 1] == '<') { pos += 2; break; }
        pos++;
    }
    if (pos + 1 >= len) return false;

    size_t klen = strlen(key);
    while (pos < len) {
        pos = pdf_skip_ws(s, len, pos);
        if (pos + 1 < len && s[pos] == '>' && s[pos + 1] == '>') break;
        if (s[pos] != '/') { pos = pdf_skip_value(s, len, pos); continue; }
        size_t ks = pos + 1;
        size_t ke = pdf_skip_token(s, len, pos);
        size_t vs = pdf_skip_ws(s, len, ke);
        size_t ve = pdf_skip_value(s, len, vs);
        if (ke - ks == klen && memcmp(s + ks, key, klen) == 0) {
            *val_start = vs;
            *val_end = ve;
            return true;
        }
        pos = ve;
    }
    return false;
}

static bool pdf_parse_ref(const uint8_t *s, size_t len, int *out_obj) {
    size_t p = pdf_skip_ws(s, len, 0);
    if (p >= len || !isdigit(s[p])) return false;
    int obj = 0;
    while (p < len && isdigit(s[p])) { obj = obj * 10 + (s[p] - '0'); p++; }
    p = pdf_skip_ws(s, len, p);
    if (p >= len || !isdigit(s[p])) return false;
    while (p < len && isdigit(s[p])) p++;
    p = pdf_skip_ws(s, len, p);
    if (p < len && s[p] == 'R') {
        *out_obj = obj;
        return true;
    }
    return false;
}

static bool pdf_parse_int(const uint8_t *s, size_t len, long *out_val) {
    size_t p = pdf_skip_ws(s, len, 0);
    if (p >= len) return false;
    bool neg = false;
    if (s[p] == '-') { neg = true; p++; }
    else if (s[p] == '+') p++;
    if (p >= len || !isdigit(s[p])) return false;
    long v = 0;
    while (p < len && isdigit(s[p])) { v = v * 10 + (s[p] - '0'); p++; }
    *out_val = neg ? -v : v;
    return true;
}

/* ---- Decompression (FlateDecode + optional PNG Predictor) ---- */
static uint8_t *pdf_unfilter_png(const uint8_t *in, size_t in_len, int columns, size_t *out_len) {
    if (columns <= 0) return NULL;
    size_t row_in = (size_t)columns + 1;
    if (in_len == 0 || in_len % row_in != 0) return NULL;
    size_t rows = in_len / row_in;
    uint8_t *out = calloc(rows, (size_t)columns);
    if (!out) return NULL;
    for (size_t r = 0; r < rows; r++) {
        uint8_t filt = in[r * row_in];
        const uint8_t *src = in + r * row_in + 1;
        uint8_t *dst = out + r * (size_t)columns;
        const uint8_t *prev = (r > 0) ? (out + (r - 1) * (size_t)columns) : NULL;
        for (int c = 0; c < columns; c++) {
            uint8_t raw = src[c];
            uint8_t a = (c > 0) ? dst[c - 1] : 0;
            uint8_t b = prev ? prev[c] : 0;
            uint8_t cc = (prev && c > 0) ? prev[c - 1] : 0;
            uint8_t val = raw;
            if (filt == 1) val = (uint8_t)(raw + a);
            else if (filt == 2) val = (uint8_t)(raw + b);
            else if (filt == 3) val = (uint8_t)(raw + ((a + b) >> 1));
            else if (filt == 4) {
                int p = (int)a + (int)b - (int)cc;
                int pa = abs(p - (int)a), pb = abs(p - (int)b), pc = abs(p - (int)cc);
                uint8_t pr = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : cc);
                val = (uint8_t)(raw + pr);
            }
            dst[c] = val;
        }
    }
    *out_len = rows * (size_t)columns;
    return out;
}

static uint8_t *pdf_inflate(const uint8_t *in, size_t in_len, int predictor, int columns, size_t *out_len) {
    size_t dlen = 0;
    uint8_t *dec = (uint8_t *)tinfl_decompress_mem_to_heap(in, in_len, &dlen, TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (!dec) {
        dec = (uint8_t *)tinfl_decompress_mem_to_heap(in, in_len, &dlen, 0);
    }
    if (!dec) return NULL;
    if (predictor >= 10 && columns > 0) {
        size_t ulen = 0;
        uint8_t *unfilt = pdf_unfilter_png(dec, dlen, columns, &ulen);
        if (unfilt) {
            mz_free(dec);
            *out_len = ulen;
            return unfilt;
        }
    }
    /* Copy into standard malloc buffer so caller always frees with free() */
    uint8_t *res = malloc(dlen + 1);
    if (!res) { mz_free(dec); return NULL; }
    if (dlen > 0) memcpy(res, dec, dlen);
    res[dlen] = 0;
    mz_free(dec);
    *out_len = dlen;
    return res;
}

/* Extract and decompress stream payload from an object slice */
static uint8_t *pdf_extract_stream(PdfCtx *ctx, const uint8_t *obj, size_t obj_len, size_t *out_len) {
    /* Find "stream" keyword outside dict */
    size_t pos = 0;
    while (pos + 6 < obj_len) {
        if (memcmp(obj + pos, "stream", 6) == 0 &&
            (pos == 0 || is_pdf_ws(obj[pos - 1]) || obj[pos - 1] == '>')) {
            size_t s = pos + 6;
            if (s < obj_len && obj[s] == '\r') s++;
            if (s < obj_len && obj[s] == '\n') s++;
            /* Determine stream length from /Length if direct integer, else scan for endstream */
            size_t stream_len = 0;
            bool have_len = false;
            size_t lvs, lve;
            if (pdf_dict_find(obj, pos, "Length", &lvs, &lve)) {
                int lref = 0;
                long lv = 0;
                if (!pdf_parse_ref(obj + lvs, lve - lvs, &lref) &&
                    pdf_parse_int(obj + lvs, lve - lvs, &lv) && lv >= 0 && s + (size_t)lv <= obj_len) {
                    stream_len = (size_t)lv;
                    have_len = true;
                }
            }
            if (!have_len) {
                /* Scan for endstream */
                size_t e = s;
                while (e + 9 <= obj_len && memcmp(obj + e, "endstream", 9) != 0) e++;
                while (e > s && (obj[e - 1] == '\n' || obj[e - 1] == '\r')) e--;
                stream_len = e - s;
            }
            (void)ctx;

            bool is_flate = false;
            size_t fvs, fve;
            if (pdf_dict_find(obj, pos, "Filter", &fvs, &fve)) {
                /* Check if FlateDecode appears in Filter value */
                for (size_t k = fvs; k + 11 <= fve; k++) {
                    if (memcmp(obj + k, "FlateDecode", 11) == 0) { is_flate = true; break; }
                }
            }

            int predictor = 1, columns = 1;
            size_t dvs, dve;
            if (pdf_dict_find(obj, pos, "DecodeParms", &dvs, &dve)) {
                size_t pvs, pve;
                long pv = 0;
                if (pdf_dict_find(obj + dvs, dve - dvs, "Predictor", &pvs, &pve) &&
                    pdf_parse_int(obj + dvs + pvs, pve - pvs, &pv)) {
                    predictor = (int)pv;
                }
                if (pdf_dict_find(obj + dvs, dve - dvs, "Columns", &pvs, &pve) &&
                    pdf_parse_int(obj + dvs + pvs, pve - pvs, &pv)) {
                    columns = (int)pv;
                }
            }

            if (is_flate) {
                return pdf_inflate(obj + s, stream_len, predictor, columns, out_len);
            }
            uint8_t *raw = malloc(stream_len + 1);
            if (!raw) return NULL;
            if (stream_len > 0) memcpy(raw, obj + s, stream_len);
            raw[stream_len] = 0;
            *out_len = stream_len;
            return raw;
        }
        pos++;
    }
    return NULL;
}

/* ---- Object Resolution (uncompressed + /ObjStm) ---- */
static PdfSlice pdf_get_obj(PdfCtx *ctx, int obj_num);

static PdfObjStmCache *pdf_load_objstm(PdfCtx *ctx, int objstm_num) {
    for (size_t i = 0; i < ctx->n_stm_cache; i++) {
        if (ctx->stm_cache[i].objstm_num == objstm_num) return &ctx->stm_cache[i];
    }
    PdfSlice sl = pdf_get_obj(ctx, objstm_num);
    if (!sl.data) return NULL;
    size_t nvs, nve, fvs, fve;
    long n_objs = 0, first = 0;
    if (!pdf_dict_find(sl.data, sl.len, "N", &nvs, &nve) || !pdf_parse_int(sl.data + nvs, nve - nvs, &n_objs) ||
        !pdf_dict_find(sl.data, sl.len, "First", &fvs, &fve) || !pdf_parse_int(sl.data + fvs, fve - fvs, &first) ||
        n_objs <= 0 || n_objs > 100000 || first < 0) {
        if (sl.owned) free(sl.data);
        return NULL;
    }
    size_t dlen = 0;
    uint8_t *dec = pdf_extract_stream(ctx, sl.data, sl.len, &dlen);
    if (sl.owned) free(sl.data);
    if (!dec || (size_t)first > dlen) { free(dec); return NULL; }

    int *nums = calloc((size_t)n_objs, sizeof(int));
    size_t *offs = calloc((size_t)n_objs, sizeof(size_t));
    size_t p = 0;
    for (long i = 0; i < n_objs; i++) {
        p = pdf_skip_ws(dec, (size_t)first, p);
        long onum = 0, ooff = 0;
        size_t t1 = pdf_skip_token(dec, (size_t)first, p);
        pdf_parse_int(dec + p, t1 - p, &onum);
        p = pdf_skip_ws(dec, (size_t)first, t1);
        size_t t2 = pdf_skip_token(dec, (size_t)first, p);
        pdf_parse_int(dec + p, t2 - p, &ooff);
        p = t2;
        nums[i] = (int)onum;
        offs[i] = (size_t)first + (size_t)(ooff >= 0 ? ooff : 0);
    }

    if (ctx->n_stm_cache == ctx->cap_stm_cache) {
        size_t nc = ctx->cap_stm_cache ? ctx->cap_stm_cache * 2 : 16;
        ctx->stm_cache = realloc(ctx->stm_cache, nc * sizeof(PdfObjStmCache));
        ctx->cap_stm_cache = nc;
    }
    PdfObjStmCache *c = &ctx->stm_cache[ctx->n_stm_cache++];
    c->objstm_num = objstm_num;
    c->data = dec;
    c->len = dlen;
    c->n = (int)n_objs;
    c->first = (size_t)first;
    c->obj_nums = nums;
    c->obj_offs = offs;
    return c;
}

static PdfSlice pdf_get_obj(PdfCtx *ctx, int obj_num) {
    PdfSlice empty = { NULL, 0, false };
    if (obj_num <= 0 || (size_t)obj_num >= ctx->xref_cap) return empty;
    PdfXrefEntry *e = &ctx->xref[obj_num];
    if (!e->in_use) return empty;

    if (e->compressed) {
        PdfObjStmCache *c = pdf_load_objstm(ctx, e->objstm_num);
        if (!c) return empty;
        int idx = e->objstm_idx;
        if (idx < 0 || idx >= c->n || c->obj_nums[idx] != obj_num) {
            idx = -1;
            for (int i = 0; i < c->n; i++) {
                if (c->obj_nums[i] == obj_num) { idx = i; break; }
            }
        }
        if (idx < 0 || c->obj_offs[idx] >= c->len) return empty;
        size_t s = c->obj_offs[idx];
        size_t end = (idx + 1 < c->n && c->obj_offs[idx + 1] <= c->len) ? c->obj_offs[idx + 1] : c->len;
        PdfSlice res = { c->data + s, end - s, false };
        return res;
    }

    size_t off = e->offset;
    if (off >= ctx->len) return empty;
    /* Skip "<num> <gen> obj" */
    size_t p = pdf_skip_ws(ctx->buf, ctx->len, off);
    p = pdf_skip_token(ctx->buf, ctx->len, p); /* num */
    p = pdf_skip_token(ctx->buf, ctx->len, p); /* gen */
    p = pdf_skip_ws(ctx->buf, ctx->len, p);
    if (p + 3 <= ctx->len && memcmp(ctx->buf + p, "obj", 3) == 0) p += 3;
    p = pdf_skip_ws(ctx->buf, ctx->len, p);

    /* Find matching endobj (skipping stream ... endstream safely) */
    size_t cur = p;
    size_t end = ctx->len;
    while (cur + 6 <= ctx->len) {
        if (memcmp(ctx->buf + cur, "stream", 6) == 0 &&
            (cur == p || is_pdf_ws(ctx->buf[cur - 1]) || ctx->buf[cur - 1] == '>')) {
            size_t se = cur + 6;
            while (se + 9 <= ctx->len && memcmp(ctx->buf + se, "endstream", 9) != 0) se++;
            cur = se + 9;
            continue;
        }
        if (memcmp(ctx->buf + cur, "endobj", 6) == 0 &&
            (cur == p || is_pdf_ws(ctx->buf[cur - 1]) || ctx->buf[cur - 1] == '>' || ctx->buf[cur - 1] == ']')) {
            end = cur;
            break;
        }
        cur++;
    }
    PdfSlice res = { (uint8_t *)(ctx->buf + p), end - p, false };
    return res;
}

/* ---- XRef Parsing (Classic + Compressed /XRef Stream) ---- */
static uint64_t read_be_uint(const uint8_t *p, int w) {
    uint64_t v = 0;
    for (int i = 0; i < w; i++) v = (v << 8) | p[i];
    return v;
}

static void pdf_parse_xref_at(PdfCtx *ctx, size_t off, int depth) {
    if (depth > 32 || off >= ctx->len) return;
    size_t p = pdf_skip_ws(ctx->buf, ctx->len, off);
    if (p + 4 <= ctx->len && memcmp(ctx->buf + p, "xref", 4) == 0) {
        /* Classic xref table */
        p += 4;
        while (p < ctx->len) {
            p = pdf_skip_ws(ctx->buf, ctx->len, p);
            if (p + 7 <= ctx->len && memcmp(ctx->buf + p, "trailer", 7) == 0) {
                p += 7;
                size_t rvs, rve;
                if (ctx->root_obj == 0 &&
                    pdf_dict_find(ctx->buf + p, ctx->len - p, "Root", &rvs, &rve)) {
                    int r = 0;
                    if (pdf_parse_ref(ctx->buf + p + rvs, rve - rvs, &r)) ctx->root_obj = r;
                }
                size_t pvs, pve;
                if (pdf_dict_find(ctx->buf + p, ctx->len - p, "Prev", &pvs, &pve)) {
                    long prev = 0;
                    if (pdf_parse_int(ctx->buf + p + pvs, pve - pvs, &prev) && prev > 0) {
                        pdf_parse_xref_at(ctx, (size_t)prev, depth + 1);
                    }
                }
                /* Hybrid PDF: trailer may also have /XRefStm */
                if (pdf_dict_find(ctx->buf + p, ctx->len - p, "XRefStm", &pvs, &pve)) {
                    long xstm = 0;
                    if (pdf_parse_int(ctx->buf + p + pvs, pve - pvs, &xstm) && xstm > 0) {
                        pdf_parse_xref_at(ctx, (size_t)xstm, depth + 1);
                    }
                }
                break;
            }
            long start_num = 0, count = 0;
            size_t t1 = pdf_skip_token(ctx->buf, ctx->len, p);
            if (!pdf_parse_int(ctx->buf + p, t1 - p, &start_num)) break;
            p = pdf_skip_ws(ctx->buf, ctx->len, t1);
            size_t t2 = pdf_skip_token(ctx->buf, ctx->len, p);
            if (!pdf_parse_int(ctx->buf + p, t2 - p, &count) || count < 0 || count > 500000) break;
            p = t2;
            for (long i = 0; i < count && p < ctx->len; i++) {
                p = pdf_skip_ws(ctx->buf, ctx->len, p);
                long eoff = 0, egen = 0;
                size_t e1 = pdf_skip_token(ctx->buf, ctx->len, p);
                pdf_parse_int(ctx->buf + p, e1 - p, &eoff);
                p = pdf_skip_ws(ctx->buf, ctx->len, e1);
                size_t e2 = pdf_skip_token(ctx->buf, ctx->len, p);
                pdf_parse_int(ctx->buf + p, e2 - p, &egen);
                p = pdf_skip_ws(ctx->buf, ctx->len, e2);
                char flag = (p < ctx->len) ? (char)ctx->buf[p] : 'f';
                p = pdf_skip_token(ctx->buf, ctx->len, p);
                int onum = (int)(start_num + i);
                if (flag == 'n' && onum > 0 && eoff >= 0) {
                    pdf_xref_ensure(ctx, onum);
                    if ((size_t)onum < ctx->xref_cap && !ctx->xref[onum].in_use) {
                        ctx->xref[onum].in_use = true;
                        ctx->xref[onum].compressed = false;
                        ctx->xref[onum].offset = (size_t)eoff;
                    }
                }
            }
        }
        return;
    }

    /* Cross-reference stream object */
    size_t obj_end = p;
    while (obj_end + 6 <= ctx->len && memcmp(ctx->buf + obj_end, "endobj", 6) != 0) obj_end++;
    const uint8_t *obj = ctx->buf + p;
    size_t obj_len = obj_end - p;

    size_t rvs, rve;
    if (ctx->root_obj == 0 && pdf_dict_find(obj, obj_len, "Root", &rvs, &rve)) {
        int r = 0;
        if (pdf_parse_ref(obj + rvs, rve - rvs, &r)) ctx->root_obj = r;
    }
    size_t pvs, pve;
    long prev_off = -1;
    if (pdf_dict_find(obj, obj_len, "Prev", &pvs, &pve)) {
        pdf_parse_int(obj + pvs, pve - pvs, &prev_off);
    }

    /* Parse /W [w1 w2 w3] */
    int w[3] = { 0, 0, 0 };
    size_t wvs, wve;
    if (!pdf_dict_find(obj, obj_len, "W", &wvs, &wve)) { ctx->has_xref_err = true; return; }
    {
        size_t wp = wvs;
        if (wp < wve && obj[wp] == '[') wp++;
        for (int k = 0; k < 3 && wp < wve; k++) {
            wp = pdf_skip_ws(obj, wve, wp);
            size_t wt = pdf_skip_token(obj, wve, wp);
            long v = 0;
            if (pdf_parse_int(obj + wp, wt - wp, &v)) w[k] = (int)v;
            wp = wt;
        }
    }
    int stride = w[0] + w[1] + w[2];
    if (stride <= 0 || stride > 24) { ctx->has_xref_err = true; return; }

    /* Parse /Size and optional /Index [...] */
    long size_val = 0;
    size_t svs, sve;
    if (pdf_dict_find(obj, obj_len, "Size", &svs, &sve)) {
        pdf_parse_int(obj + svs, sve - svs, &size_val);
    }

    long ranges[256];
    int n_ranges = 0;
    size_t ivs, ive;
    if (pdf_dict_find(obj, obj_len, "Index", &ivs, &ive)) {
        size_t ip = ivs;
        if (ip < ive && obj[ip] == '[') ip++;
        while (ip < ive && n_ranges < 254) {
            ip = pdf_skip_ws(obj, ive, ip);
            if (ip >= ive || obj[ip] == ']') break;
            size_t it = pdf_skip_token(obj, ive, ip);
            long v = 0;
            if (pdf_parse_int(obj + ip, it - ip, &v)) ranges[n_ranges++] = v;
            ip = it;
        }
    } else if (size_val > 0) {
        ranges[0] = 0;
        ranges[1] = size_val;
        n_ranges = 2;
    }

    size_t dlen = 0;
    uint8_t *dec = pdf_extract_stream(ctx, obj, obj_len, &dlen);
    if (dec) {
        size_t pos = 0;
        for (int r = 0; r + 1 < n_ranges; r += 2) {
            long start = ranges[r], cnt = ranges[r + 1];
            for (long i = 0; i < cnt && pos + (size_t)stride <= dlen; i++) {
                uint64_t f1 = (w[0] > 0) ? read_be_uint(dec + pos, w[0]) : 1;
                uint64_t f2 = (w[1] > 0) ? read_be_uint(dec + pos + w[0], w[1]) : 0;
                uint64_t f3 = (w[2] > 0) ? read_be_uint(dec + pos + w[0] + w[1], w[2]) : 0;
                pos += (size_t)stride;
                int onum = (int)(start + i);
                if (onum <= 0) continue;
                pdf_xref_ensure(ctx, onum);
                if ((size_t)onum < ctx->xref_cap && !ctx->xref[onum].in_use) {
                    if (f1 == 1) {
                        ctx->xref[onum].in_use = true;
                        ctx->xref[onum].compressed = false;
                        ctx->xref[onum].offset = (size_t)f2;
                    } else if (f1 == 2) {
                        ctx->xref[onum].in_use = true;
                        ctx->xref[onum].compressed = true;
                        ctx->xref[onum].objstm_num = (int)f2;
                        ctx->xref[onum].objstm_idx = (int)f3;
                    }
                }
            }
        }
        free(dec);
    }

    if (prev_off > 0) pdf_parse_xref_at(ctx, (size_t)prev_off, depth + 1);
}

static void pdf_fallback_scan_objs(PdfCtx *ctx) {
    /* Scan for "<num> <gen> obj" if xref missed anything or was absent */
    size_t i = 0;
    while (i + 6 < ctx->len) {
        if ((i == 0 || ctx->buf[i - 1] == '\n' || ctx->buf[i - 1] == '\r') && isdigit(ctx->buf[i])) {
            size_t p = i;
            long num = 0, gen = 0;
            while (p < ctx->len && isdigit(ctx->buf[p])) { num = num * 10 + (ctx->buf[p] - '0'); p++; }
            if (p < ctx->len && ctx->buf[p] == ' ') {
                p++;
                if (p < ctx->len && isdigit(ctx->buf[p])) {
                    while (p < ctx->len && isdigit(ctx->buf[p])) { gen = gen * 10 + (ctx->buf[p] - '0'); p++; }
                    (void)gen;
                    if (p + 4 <= ctx->len && ctx->buf[p] == ' ' && memcmp(ctx->buf + p + 1, "obj", 3) == 0 &&
                        (p + 4 == ctx->len || is_pdf_ws(ctx->buf[p + 4]) || is_pdf_delim(ctx->buf[p + 4]))) {
                        if (num > 0 && num < 500000) {
                            pdf_xref_ensure(ctx, (int)num);
                            if ((size_t)num < ctx->xref_cap && !ctx->xref[num].in_use) {
                                ctx->xref[num].in_use = true;
                                ctx->xref[num].compressed = false;
                                ctx->xref[num].offset = i;
                            }
                        }
                    }
                }
            }
        }
        i++;
    }
}

/* ---- ToUnicode CMap ---- */
typedef struct {
    uint32_t code;
    char     utf8[16];
} CMapEntry;

typedef struct {
    char       font_name[48];
    int        code_bytes; /* 1 or 2 */
    CMapEntry *entries;
    size_t     n_entries;
    size_t     cap_entries;
} PdfFontCMap;

static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void encode_utf8_cp(uint32_t cp, char *out, size_t *pos, size_t cap) {
    if (cp < 0x80 && *pos + 1 < cap) {
        out[(*pos)++] = (char)cp;
    } else if (cp < 0x800 && *pos + 2 < cap) {
        out[(*pos)++] = (char)(0xC0 | (cp >> 6));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000 && *pos + 3 < cap) {
        out[(*pos)++] = (char)(0xE0 | (cp >> 12));
        out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0x10FFFF && *pos + 4 < cap) {
        out[(*pos)++] = (char)(0xF0 | (cp >> 18));
        out[(*pos)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
    }
    out[*pos] = '\0';
}

static void hex_utf16be_to_utf8(const uint8_t *hex, size_t hlen, char out[16]) {
    uint8_t bytes[32];
    size_t nb = 0;
    int hi = -1;
    for (size_t i = 0; i < hlen && nb < sizeof(bytes); i++) {
        int v = hex_val(hex[i]);
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else { bytes[nb++] = (uint8_t)((hi << 4) | v); hi = -1; }
    }
    if (hi >= 0 && nb < sizeof(bytes)) bytes[nb++] = (uint8_t)(hi << 4);

    size_t opos = 0;
    out[0] = '\0';
    if (nb == 1) {
        encode_utf8_cp(bytes[0], out, &opos, 16);
        return;
    }
    for (size_t i = 0; i + 1 < nb; i += 2) {
        uint32_t u = ((uint32_t)bytes[i] << 8) | bytes[i + 1];
        if (u >= 0xD800 && u <= 0xDBFF && i + 3 < nb) {
            uint32_t u2 = ((uint32_t)bytes[i + 2] << 8) | bytes[i + 3];
            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                u = 0x10000 + (((u - 0xD800) << 10) | (u2 - 0xDC00));
                i += 2;
            }
        }
        encode_utf8_cp(u, out, &opos, 16);
    }
}

static uint32_t parse_hex_uint(const uint8_t *hex, size_t hlen, int *out_bytes) {
    uint32_t v = 0;
    int digits = 0;
    for (size_t i = 0; i < hlen; i++) {
        int d = hex_val(hex[i]);
        if (d < 0) continue;
        v = (v << 4) | (uint32_t)d;
        digits++;
    }
    if (out_bytes) *out_bytes = (digits + 1) / 2;
    return v;
}

static void cmap_add(PdfFontCMap *cm, uint32_t code, const char *utf8) {
    if (!utf8[0]) return;
    if (cm->n_entries == cm->cap_entries) {
        size_t nc = cm->cap_entries ? cm->cap_entries * 2 : 64;
        cm->entries = realloc(cm->entries, nc * sizeof(CMapEntry));
        cm->cap_entries = nc;
    }
    cm->entries[cm->n_entries].code = code;
    snprintf(cm->entries[cm->n_entries].utf8, sizeof(cm->entries[cm->n_entries].utf8), "%s", utf8);
    cm->n_entries++;
}

static const char *cmap_lookup(const PdfFontCMap *cm, uint32_t code) {
    for (size_t i = 0; i < cm->n_entries; i++) {
        if (cm->entries[i].code == code) return cm->entries[i].utf8;
    }
    return NULL;
}

static bool next_hex_token(const uint8_t *s, size_t len, size_t *pos, size_t *hs, size_t *he) {
    size_t p = *pos;
    while (p < len && s[p] != '<') p++;
    if (p >= len) return false;
    p++;
    *hs = p;
    while (p < len && s[p] != '>') p++;
    *he = p;
    *pos = (p < len) ? p + 1 : len;
    return true;
}

static void parse_tounicode_cmap(const uint8_t *s, size_t len, PdfFontCMap *cm) {
    cm->code_bytes = 1;
    /* Check codespacerange for 2-byte codes */
    const uint8_t *cs = NULL;
    for (size_t i = 0; i + 19 <= len; i++) {
        if (memcmp(s + i, "begincodespacerange", 19) == 0) { cs = s + i + 19; break; }
    }
    if (cs) {
        size_t p = (size_t)(cs - s), hs, he;
        if (next_hex_token(s, len, &p, &hs, &he)) {
            int nb = 1;
            parse_hex_uint(s + hs, he - hs, &nb);
            if (nb == 2) cm->code_bytes = 2;
        }
    }

    /* Parse all beginbfchar ... endbfchar blocks */
    size_t pos = 0;
    while (pos + 11 <= len) {
        if (memcmp(s + pos, "beginbfchar", 11) == 0) {
            pos += 11;
            size_t end = pos;
            while (end + 9 <= len && memcmp(s + end, "endbfchar", 9) != 0) end++;
            size_t p = pos;
            while (p < end) {
                size_t s1, e1, s2, e2;
                if (!next_hex_token(s, end, &p, &s1, &e1)) break;
                if (!next_hex_token(s, end, &p, &s2, &e2)) break;
                int nb = 1;
                uint32_t code = parse_hex_uint(s + s1, e1 - s1, &nb);
                if (nb == 2) cm->code_bytes = 2;
                char u8[16];
                hex_utf16be_to_utf8(s + s2, e2 - s2, u8);
                cmap_add(cm, code, u8);
            }
            pos = end + 9;
            continue;
        }
        if (pos + 12 <= len && memcmp(s + pos, "beginbfrange", 12) == 0) {
            pos += 12;
            size_t end = pos;
            while (end + 10 <= len && memcmp(s + end, "endbfrange", 10) != 0) end++;
            size_t p = pos;
            while (p < end) {
                size_t s1, e1, s2, e2;
                if (!next_hex_token(s, end, &p, &s1, &e1)) break;
                if (!next_hex_token(s, end, &p, &s2, &e2)) break;
                int nb = 1;
                uint32_t lo = parse_hex_uint(s + s1, e1 - s1, &nb);
                uint32_t hi = parse_hex_uint(s + s2, e2 - s2, NULL);
                if (nb == 2) cm->code_bytes = 2;
                p = pdf_skip_ws(s, end, p);
                if (p < end && s[p] == '[') {
                    p++;
                    for (uint32_t c = lo; c <= hi && c - lo < 4096 && p < end; c++) {
                        p = pdf_skip_ws(s, end, p);
                        if (p >= end || s[p] == ']') break;
                        size_t s3, e3;
                        if (!next_hex_token(s, end, &p, &s3, &e3)) break;
                        char u8[16];
                        hex_utf16be_to_utf8(s + s3, e3 - s3, u8);
                        cmap_add(cm, c, u8);
                    }
                    while (p < end && s[p] != ']') p++;
                    if (p < end) p++;
                } else {
                    size_t s3, e3;
                    if (!next_hex_token(s, end, &p, &s3, &e3)) break;
                    uint32_t base = parse_hex_uint(s + s3, e3 - s3, NULL);
                    for (uint32_t c = lo; c <= hi && c - lo < 4096; c++) {
                        char u8[16];
                        size_t opos = 0;
                        encode_utf8_cp(base + (c - lo), u8, &opos, 16);
                        cmap_add(cm, c, u8);
                    }
                }
            }
            pos = end + 10;
            continue;
        }
        pos++;
    }
}

typedef struct {
    PdfFontCMap *fonts;
    size_t       n_fonts;
} PdfPageFonts;

static void free_page_fonts(PdfPageFonts *pf) {
    for (size_t i = 0; i < pf->n_fonts; i++) free(pf->fonts[i].entries);
    free(pf->fonts);
    pf->fonts = NULL;
    pf->n_fonts = 0;
}

static void load_page_fonts(PdfCtx *ctx, const uint8_t *res, size_t res_len, PdfPageFonts *pf) {
    pf->fonts = NULL;
    pf->n_fonts = 0;
    if (!res || res_len == 0) return;

    size_t fvs, fve;
    if (!pdf_dict_find(res, res_len, "Font", &fvs, &fve)) return;
    const uint8_t *fd = res + fvs;
    size_t fd_len = fve - fvs;
    PdfSlice fsl = { NULL, 0, false };
    int fref = 0;
    if (pdf_parse_ref(fd, fd_len, &fref)) {
        fsl = pdf_get_obj(ctx, fref);
        if (!fsl.data) return;
        fd = fsl.data;
        fd_len = fsl.len;
    }

    /* Iterate keys in Font dict: /F1 12 0 R ... */
    size_t pos = 0;
    while (pos + 1 < fd_len && !(fd[pos] == '<' && fd[pos + 1] == '<')) pos++;
    if (pos + 1 >= fd_len) { if (fsl.owned) free(fsl.data); return; }
    pos += 2;

    while (pos < fd_len) {
        pos = pdf_skip_ws(fd, fd_len, pos);
        if (pos + 1 < fd_len && fd[pos] == '>' && fd[pos + 1] == '>') break;
        if (fd[pos] != '/') { pos = pdf_skip_value(fd, fd_len, pos); continue; }
        size_t ks = pos + 1;
        size_t ke = pdf_skip_token(fd, fd_len, pos);
        size_t vs = pdf_skip_ws(fd, fd_len, ke);
        size_t ve = pdf_skip_value(fd, fd_len, vs);

        char fname[48];
        size_t nlen = ke - ks;
        if (nlen >= sizeof(fname)) nlen = sizeof(fname) - 1;
        memcpy(fname, fd + ks, nlen);
        fname[nlen] = '\0';

        const uint8_t *fobj = fd + vs;
        size_t fobj_len = ve - vs;
        PdfSlice fobj_sl = { NULL, 0, false };
        int obj_ref = 0;
        if (pdf_parse_ref(fobj, fobj_len, &obj_ref)) {
            fobj_sl = pdf_get_obj(ctx, obj_ref);
            fobj = fobj_sl.data;
            fobj_len = fobj_sl.len;
        }
        if (fobj && fobj_len > 0) {
            size_t tvs, tve;
            if (pdf_dict_find(fobj, fobj_len, "ToUnicode", &tvs, &tve)) {
                int tref = 0;
                if (pdf_parse_ref(fobj + tvs, tve - tvs, &tref)) {
                    PdfSlice tsl = pdf_get_obj(ctx, tref);
                    if (tsl.data) {
                        size_t clen = 0;
                        uint8_t *cdata = pdf_extract_stream(ctx, tsl.data, tsl.len, &clen);
                        if (cdata) {
                            pf->fonts = realloc(pf->fonts, (pf->n_fonts + 1) * sizeof(PdfFontCMap));
                            PdfFontCMap *cm = &pf->fonts[pf->n_fonts++];
                            memset(cm, 0, sizeof(*cm));
                            snprintf(cm->font_name, sizeof(cm->font_name), "%s", fname);
                            parse_tounicode_cmap(cdata, clen, cm);
                            free(cdata);
                        }
                        if (tsl.owned) free(tsl.data);
                    }
                }
            }
        }
        if (fobj_sl.owned) free(fobj_sl.data);
        pos = ve;
    }
    if (fsl.owned) free(fsl.data);
}

static const PdfFontCMap *find_font_cmap(const PdfPageFonts *pf, const char *fname) {
    for (size_t i = 0; i < pf->n_fonts; i++) {
        if (strcmp(pf->fonts[i].font_name, fname) == 0) return &pf->fonts[i];
    }
    return NULL;
}

/* ---- Decode PDF string bytes via CMap or WinAnsi/Latin-1 ---- */
static void decode_pdf_bytes(const uint8_t *bytes, size_t nbytes, const PdfFontCMap *cm, Buf *out) {
    if (cm && cm->n_entries > 0) {
        int step = cm->code_bytes == 2 ? 2 : 1;
        for (size_t i = 0; i < nbytes; ) {
            uint32_t code = 0;
            if (step == 2 && i + 1 < nbytes) {
                code = ((uint32_t)bytes[i] << 8) | bytes[i + 1];
                i += 2;
            } else {
                code = bytes[i++];
            }
            const char *u8 = cmap_lookup(cm, code);
            if (u8) {
                buf_puts(out, u8);
            } else if (code >= 0x20 && code < 0x7F) {
                buf_putc(out, (char)code);
            }
        }
        return;
    }
    /* Fallback: printable ASCII / Latin-1 -> UTF-8 */
    for (size_t i = 0; i < nbytes; i++) {
        uint8_t c = bytes[i];
        if (c == '\t' || c == '\n' || c == '\r') {
            buf_putc(out, ' ');
        } else if (c >= 0x20 && c < 0x7F) {
            buf_putc(out, (char)c);
        } else if (c >= 0xA0) {
            char u8[8];
            size_t opos = 0;
            encode_utf8_cp(c, u8, &opos, sizeof(u8));
            buf_puts(out, u8);
        }
    }
}

static void parse_literal_string(const uint8_t *s, size_t len, size_t *pos, Buf *bytes_out) {
    size_t p = *pos;
    if (p >= len || s[p] != '(') return;
    p++;
    int depth = 1;
    while (p < len && depth > 0) {
        uint8_t c = s[p++];
        if (c == '\\' && p < len) {
            uint8_t n = s[p++];
            switch (n) {
                case 'n': buf_putc(bytes_out, '\n'); break;
                case 'r': buf_putc(bytes_out, '\r'); break;
                case 't': buf_putc(bytes_out, '\t'); break;
                case 'b': buf_putc(bytes_out, '\b'); break;
                case 'f': buf_putc(bytes_out, '\f'); break;
                case '\r': if (p < len && s[p] == '\n') p++; break;
                case '\n': break;
                default:
                    if (n >= '0' && n <= '7') {
                        int val = n - '0';
                        for (int k = 0; k < 2 && p < len && s[p] >= '0' && s[p] <= '7'; k++) {
                            val = val * 8 + (s[p++] - '0');
                        }
                        buf_putc(bytes_out, (char)(val & 0xFF));
                    } else {
                        buf_putc(bytes_out, (char)n);
                    }
            }
            continue;
        }
        if (c == '(') { depth++; buf_putc(bytes_out, '('); }
        else if (c == ')') {
            depth--;
            if (depth > 0) buf_putc(bytes_out, ')');
        } else {
            buf_putc(bytes_out, (char)c);
        }
    }
    *pos = p;
}

static void parse_hex_string(const uint8_t *s, size_t len, size_t *pos, Buf *bytes_out) {
    size_t p = *pos;
    if (p >= len || s[p] != '<') return;
    p++;
    int hi = -1;
    while (p < len && s[p] != '>') {
        int d = hex_val(s[p++]);
        if (d < 0) continue;
        if (hi < 0) hi = d;
        else { buf_putc(bytes_out, (char)((hi << 4) | d)); hi = -1; }
    }
    if (hi >= 0) buf_putc(bytes_out, (char)(hi << 4));
    if (p < len && s[p] == '>') p++;
    *pos = p;
}

/* ---- Content Stream Text Extractor ---- */
typedef struct {
    int      kind; /* 0=num, 1=name, 2=str, 3=arr */
    double   num;
    char     name[48];
    uint8_t *str;
    size_t   str_len;
    size_t   arr_start;
    size_t   arr_end;
} PdfTok;

static void clear_tok_stack(PdfTok *stk, int *sp) {
    for (int i = 0; i < *sp; i++) free(stk[i].str);
    *sp = 0;
}

static void emit_newline_if_needed(Buf *out) {
    if (out->len > 0 && out->data[out->len - 1] != '\n') buf_putc(out, '\n');
}

static void emit_space_if_needed(Buf *out) {
    if (out->len > 0 && out->data[out->len - 1] != ' ' && out->data[out->len - 1] != '\n') {
        buf_putc(out, ' ');
    }
}

static void extract_content_stream(PdfCtx *ctx, const uint8_t *cs, size_t cs_len,
                                   const PdfPageFonts *pf, const uint8_t *res, size_t res_len,
                                   Buf *out, int depth) {
    if (depth > 4 || !cs || cs_len == 0) return;

    PdfTok stk[32];
    int sp = 0;
    const PdfFontCMap *cur_cm = NULL;
    bool in_text = false;
    double cur_ty = 0.0;
    bool have_ty = false;

    size_t p = 0;
    while (p < cs_len) {
        p = pdf_skip_ws(cs, cs_len, p);
        if (p >= cs_len) break;

        if (cs[p] == '(') {
            Buf sb; buf_init(&sb);
            parse_literal_string(cs, cs_len, &p, &sb);
            if (sp < 32) {
                stk[sp].kind = 2;
                stk[sp].str = (uint8_t *)sb.data;
                stk[sp].str_len = sb.len;
                sp++;
            } else {
                buf_free(&sb);
            }
            continue;
        }
        if (cs[p] == '<' && (p + 1 >= cs_len || cs[p + 1] != '<')) {
            Buf sb; buf_init(&sb);
            parse_hex_string(cs, cs_len, &p, &sb);
            if (sp < 32) {
                stk[sp].kind = 2;
                stk[sp].str = (uint8_t *)sb.data;
                stk[sp].str_len = sb.len;
                sp++;
            } else {
                buf_free(&sb);
            }
            continue;
        }
        if (cs[p] == '<' && p + 1 < cs_len && cs[p + 1] == '<') {
            p = pdf_skip_value(cs, cs_len, p);
            continue;
        }
        if (cs[p] == '[') {
            size_t as = p + 1;
            size_t ae = pdf_skip_value(cs, cs_len, p);
            if (sp < 32) {
                stk[sp].kind = 3;
                stk[sp].str = NULL;
                stk[sp].arr_start = as;
                stk[sp].arr_end = (ae > as) ? ae - 1 : as;
                sp++;
            }
            p = ae;
            continue;
        }
        if (cs[p] == '/') {
            size_t ks = p + 1;
            size_t ke = pdf_skip_token(cs, cs_len, p);
            if (sp < 32) {
                stk[sp].kind = 1;
                stk[sp].str = NULL;
                size_t nl = ke - ks;
                if (nl >= sizeof(stk[sp].name)) nl = sizeof(stk[sp].name) - 1;
                memcpy(stk[sp].name, cs + ks, nl);
                stk[sp].name[nl] = '\0';
                sp++;
            }
            p = ke;
            continue;
        }

        size_t ts = p;
        size_t te = pdf_skip_token(cs, cs_len, p);
        p = te;
        size_t tlen = te - ts;
        if (tlen == 0) continue;

        /* Check if number */
        if (isdigit(cs[ts]) || cs[ts] == '-' || cs[ts] == '+' || cs[ts] == '.') {
            char nbuf[64];
            size_t nl = tlen < sizeof(nbuf) - 1 ? tlen : sizeof(nbuf) - 1;
            memcpy(nbuf, cs + ts, nl); nbuf[nl] = '\0';
            if (sp < 32) {
                stk[sp].kind = 0;
                stk[sp].str = NULL;
                stk[sp].num = atof(nbuf);
                sp++;
            }
            continue;
        }

        /* Operator */
        char op[16];
        size_t ol = tlen < sizeof(op) - 1 ? tlen : sizeof(op) - 1;
        memcpy(op, cs + ts, ol); op[ol] = '\0';

        if (strcmp(op, "BT") == 0) {
            in_text = true;
            have_ty = false;
        } else if (strcmp(op, "ET") == 0) {
            in_text = false;
            emit_newline_if_needed(out);
        } else if (strcmp(op, "Tf") == 0 && sp >= 2 && stk[sp - 2].kind == 1) {
            cur_cm = find_font_cmap(pf, stk[sp - 2].name);
        } else if (in_text && strcmp(op, "Tj") == 0 && sp >= 1 && stk[sp - 1].kind == 2) {
            decode_pdf_bytes(stk[sp - 1].str, stk[sp - 1].str_len, cur_cm, out);
        } else if (in_text && (strcmp(op, "'") == 0 || strcmp(op, "\"") == 0) && sp >= 1 && stk[sp - 1].kind == 2) {
            emit_newline_if_needed(out);
            decode_pdf_bytes(stk[sp - 1].str, stk[sp - 1].str_len, cur_cm, out);
        } else if (in_text && strcmp(op, "TJ") == 0 && sp >= 1 && stk[sp - 1].kind == 3) {
            size_t ap = stk[sp - 1].arr_start;
            size_t aend = stk[sp - 1].arr_end;
            while (ap < aend) {
                ap = pdf_skip_ws(cs, aend, ap);
                if (ap >= aend) break;
                if (cs[ap] == '(') {
                    Buf sb; buf_init(&sb);
                    parse_literal_string(cs, aend, &ap, &sb);
                    decode_pdf_bytes((const uint8_t *)sb.data, sb.len, cur_cm, out);
                    buf_free(&sb);
                } else if (cs[ap] == '<') {
                    Buf sb; buf_init(&sb);
                    parse_hex_string(cs, aend, &ap, &sb);
                    decode_pdf_bytes((const uint8_t *)sb.data, sb.len, cur_cm, out);
                    buf_free(&sb);
                } else {
                    size_t ns = ap;
                    size_t ne = pdf_skip_token(cs, aend, ap);
                    char nbuf[32];
                    size_t nl = (ne - ns) < 31 ? (ne - ns) : 31;
                    memcpy(nbuf, cs + ns, nl); nbuf[nl] = '\0';
                    double kern = atof(nbuf);
                    if (kern < -120.0) emit_space_if_needed(out);
                    ap = ne;
                }
            }
        } else if (in_text && (strcmp(op, "Td") == 0 || strcmp(op, "TD") == 0) && sp >= 2) {
            double dx = stk[sp - 2].num;
            double dy = stk[sp - 1].num;
            if (dy > 1.5 || dy < -1.5) emit_newline_if_needed(out);
            else if (dx > 2.0) emit_space_if_needed(out);
            cur_ty += dy;
            have_ty = true;
        } else if (in_text && strcmp(op, "Tm") == 0 && sp >= 6) {
            double ny = stk[sp - 1].num;
            if (have_ty && (ny - cur_ty > 1.5 || cur_ty - ny > 1.5)) {
                emit_newline_if_needed(out);
            } else if (have_ty) {
                emit_space_if_needed(out);
            }
            cur_ty = ny;
            have_ty = true;
        } else if (in_text && strcmp(op, "T*") == 0) {
            emit_newline_if_needed(out);
        } else if (strcmp(op, "Do") == 0 && sp >= 1 && stk[sp - 1].kind == 1 && res && res_len > 0) {
            /* Form XObject recursion */
            size_t xvs, xve;
            if (pdf_dict_find(res, res_len, "XObject", &xvs, &xve)) {
                const uint8_t *xd = res + xvs;
                size_t xd_len = xve - xvs;
                PdfSlice xsl = { NULL, 0, false };
                int xref_n = 0;
                if (pdf_parse_ref(xd, xd_len, &xref_n)) {
                    xsl = pdf_get_obj(ctx, xref_n);
                    xd = xsl.data; xd_len = xsl.len;
                }
                if (xd && xd_len > 0) {
                    size_t fvs, fve;
                    if (pdf_dict_find(xd, xd_len, stk[sp - 1].name, &fvs, &fve)) {
                        int fref = 0;
                        if (pdf_parse_ref(xd + fvs, fve - fvs, &fref)) {
                            PdfSlice fobj = pdf_get_obj(ctx, fref);
                            if (fobj.data) {
                                size_t svs, sve;
                                bool is_form = false;
                                if (pdf_dict_find(fobj.data, fobj.len, "Subtype", &svs, &sve) &&
                                    sve - svs >= 5 && memcmp(fobj.data + svs, "/Form", 5) == 0) {
                                    is_form = true;
                                }
                                if (is_form) {
                                    size_t flen = 0;
                                    uint8_t *fdata = pdf_extract_stream(ctx, fobj.data, fobj.len, &flen);
                                    if (fdata) {
                                        extract_content_stream(ctx, fdata, flen, pf, res, res_len, out, depth + 1);
                                        free(fdata);
                                    }
                                }
                                if (fobj.owned) free(fobj.data);
                            }
                        }
                    }
                }
                if (xsl.owned) free(xsl.data);
            }
        }
        clear_tok_stack(stk, &sp);
    }
    clear_tok_stack(stk, &sp);
}

/* ---- Page Tree Traversal ---- */
typedef struct {
    int            obj_num;
    const uint8_t *inh_res;
    size_t         inh_res_len;
} PdfPageRef;

typedef struct {
    PdfPageRef *pages;
    size_t      n_pages;
    size_t      cap_pages;
} PdfPageList;

static void collect_pages(PdfCtx *ctx, int node_obj, const uint8_t *inh_res, size_t inh_res_len,
                          PdfPageList *list, int depth) {
    if (depth > 32 || list->n_pages >= 10000) return;
    PdfSlice sl = pdf_get_obj(ctx, node_obj);
    if (!sl.data) return;

    /* Check if this node has /Resources */
    const uint8_t *res = inh_res;
    size_t res_len = inh_res_len;
    PdfSlice rsl = { NULL, 0, false };
    size_t rvs, rve;
    if (pdf_dict_find(sl.data, sl.len, "Resources", &rvs, &rve)) {
        int rref = 0;
        if (pdf_parse_ref(sl.data + rvs, rve - rvs, &rref)) {
            rsl = pdf_get_obj(ctx, rref);
            if (rsl.data) { res = rsl.data; res_len = rsl.len; }
        } else {
            res = sl.data + rvs;
            res_len = rve - rvs;
        }
    }

    size_t tvs, tve;
    bool is_pages = false;
    if (pdf_dict_find(sl.data, sl.len, "Type", &tvs, &tve)) {
        size_t tl = tve - tvs;
        if (tl >= 6 && memcmp(sl.data + tvs, "/Pages", 6) == 0 &&
            (tl == 6 || is_pdf_ws(sl.data[tvs + 6]) || is_pdf_delim(sl.data[tvs + 6]))) {
            is_pages = true;
        }
    }

    if (is_pages) {
        size_t kvs, kve;
        if (pdf_dict_find(sl.data, sl.len, "Kids", &kvs, &kve)) {
            const uint8_t *kd = sl.data + kvs;
            size_t kd_len = kve - kvs;
            PdfSlice ksl = { NULL, 0, false };
            int kref = 0;
            if (pdf_parse_ref(kd, kd_len, &kref)) {
                ksl = pdf_get_obj(ctx, kref);
                kd = ksl.data; kd_len = ksl.len;
            }
            if (kd && kd_len > 0) {
                size_t p = 0;
                while (p < kd_len && kd[p] != '[') p++;
                if (p < kd_len) p++;
                while (p < kd_len) {
                    p = pdf_skip_ws(kd, kd_len, p);
                    if (p >= kd_len || kd[p] == ']') break;
                    size_t ve = pdf_skip_value(kd, kd_len, p);
                    int child = 0;
                    if (pdf_parse_ref(kd + p, ve - p, &child)) {
                        collect_pages(ctx, child, res, res_len, list, depth + 1);
                    }
                    p = ve;
                }
            }
            if (ksl.owned) free(ksl.data);
        }
    } else {
        if (list->n_pages == list->cap_pages) {
            size_t nc = list->cap_pages ? list->cap_pages * 2 : 32;
            list->pages = realloc(list->pages, nc * sizeof(PdfPageRef));
            list->cap_pages = nc;
        }
        list->pages[list->n_pages].obj_num = node_obj;
        list->pages[list->n_pages].inh_res = res;
        list->pages[list->n_pages].inh_res_len = res_len;
        list->n_pages++;
    }

    if (rsl.owned) free(rsl.data);
    if (sl.owned) free(sl.data);
}

static void pdf_ctx_free(PdfCtx *ctx) {
    free(ctx->xref);
    for (size_t i = 0; i < ctx->n_stm_cache; i++) {
        free(ctx->stm_cache[i].data);
        free(ctx->stm_cache[i].obj_nums);
        free(ctx->stm_cache[i].obj_offs);
    }
    free(ctx->stm_cache);
}

static int pdf_parse_ctx(PdfCtx *ctx, const uint8_t *buf, size_t len, char *err, size_t err_cap) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->buf = buf;
    ctx->len = len;

    /* Check %PDF- header within first 1024 bytes */
    bool found_hdr = false;
    size_t scan_lim = len < 1024 ? len : 1024;
    for (size_t i = 0; i + 5 <= scan_lim; i++) {
        if (memcmp(buf + i, "%PDF-", 5) == 0) { found_hdr = true; break; }
    }
    if (!found_hdr) {
        snprintf(err, err_cap, "not a valid PDF file (missing %%PDF- header)");
        return -1;
    }

    /* Find last startxref */
    size_t s_back = len > 4096 ? len - 4096 : 0;
    size_t sxref_pos = len;
    for (size_t i = len; i > s_back + 9; i--) {
        if (memcmp(buf + i - 9, "startxref", 9) == 0) {
            sxref_pos = i - 9;
            break;
        }
    }
    if (sxref_pos < len) {
        long xoff = -1;
        if (pdf_parse_int(buf + sxref_pos + 9, len - (sxref_pos + 9), &xoff) && xoff >= 0 && (size_t)xoff < len) {
            pdf_parse_xref_at(ctx, (size_t)xoff, 0);
        }
    }

    /* Fallback scan for any objects not found in xref */
    if (ctx->root_obj == 0 || ctx->xref_cap == 0) {
        pdf_fallback_scan_objs(ctx);
        if (ctx->root_obj == 0) {
            for (size_t i = 1; i < ctx->xref_cap; i++) {
                if (!ctx->xref[i].in_use) continue;
                PdfSlice sl = pdf_get_obj(ctx, (int)i);
                size_t tvs, tve;
                if (sl.data && pdf_dict_find(sl.data, sl.len, "Type", &tvs, &tve) &&
                    tve - tvs >= 8 && memcmp(sl.data + tvs, "/Catalog", 8) == 0) {
                    ctx->root_obj = (int)i;
                    if (sl.owned) free(sl.data);
                    break;
                }
                if (sl.owned) free(sl.data);
            }
        }
    }

    if (ctx->root_obj <= 0) {
        snprintf(err, err_cap, "PDF catalog (/Root) not found");
        return -1;
    }
    return 0;
}

static char *clean_page_text(const char *s, size_t len, size_t *out_len) {
    Buf b; buf_init(&b);
    size_t i = 0;
    while (i < len && (s[i] == '\n' || s[i] == '\r' || s[i] == ' ')) i++;
    int nl_run = 0;
    for (; i < len; i++) {
        char c = s[i];
        if (c == '\r') continue;
        if (c == '\n') {
            /* Trim trailing spaces before newline */
            while (b.len > 0 && b.data[b.len - 1] == ' ') b.len--;
            nl_run++;
            if (nl_run <= 2) buf_putc(&b, '\n');
        } else {
            nl_run = 0;
            buf_putc(&b, c);
        }
    }
    while (b.len > 0 && (b.data[b.len - 1] == '\n' || b.data[b.len - 1] == ' ')) b.len--;
    if (!b.data) buf_puts(&b, "");
    b.data[b.len] = '\0';
    *out_len = b.len;
    return b.data;
}

int pdf_load(Doc *d, const char *path, char *err, size_t err_cap) {
    size_t flen = 0;
    char *fbuf = read_entire_file(path, &flen);
    if (!fbuf) {
        snprintf(err, err_cap, "cannot read PDF file: %s", path);
        return -1;
    }

    PdfCtx ctx;
    if (pdf_parse_ctx(&ctx, (const uint8_t *)fbuf, flen, err, err_cap) != 0) {
        pdf_ctx_free(&ctx);
        free(fbuf);
        return -1;
    }

    PdfSlice cat = pdf_get_obj(&ctx, ctx.root_obj);
    size_t pvs, pve;
    int pages_obj = 0;
    if (!cat.data || !pdf_dict_find(cat.data, cat.len, "Pages", &pvs, &pve) ||
        !pdf_parse_ref(cat.data + pvs, pve - pvs, &pages_obj)) {
        if (cat.owned) free(cat.data);
        pdf_ctx_free(&ctx);
        free(fbuf);
        snprintf(err, err_cap, "PDF /Pages tree not found");
        return -1;
    }
    if (cat.owned) free(cat.data);

    PdfPageList plist = { NULL, 0, 0 };
    collect_pages(&ctx, pages_obj, NULL, 0, &plist, 0);

    for (size_t i = 0; i < plist.n_pages; i++) {
        PdfSlice psl = pdf_get_obj(&ctx, plist.pages[i].obj_num);
        Buf raw_txt; buf_init(&raw_txt);

        if (psl.data) {
            /* Resolve page Resources */
            const uint8_t *res = plist.pages[i].inh_res;
            size_t res_len = plist.pages[i].inh_res_len;
            PdfSlice rsl = { NULL, 0, false };
            size_t rvs, rve;
            if (pdf_dict_find(psl.data, psl.len, "Resources", &rvs, &rve)) {
                int rref = 0;
                if (pdf_parse_ref(psl.data + rvs, rve - rvs, &rref)) {
                    rsl = pdf_get_obj(&ctx, rref);
                    if (rsl.data) { res = rsl.data; res_len = rsl.len; }
                } else {
                    res = psl.data + rvs;
                    res_len = rve - rvs;
                }
            }

            PdfPageFonts pf;
            load_page_fonts(&ctx, res, res_len, &pf);

            /* Resolve /Contents (single ref or array of refs) */
            size_t cvs, cve;
            if (pdf_dict_find(psl.data, psl.len, "Contents", &cvs, &cve)) {
                int cref = 0;
                if (pdf_parse_ref(psl.data + cvs, cve - cvs, &cref)) {
                    PdfSlice csl = pdf_get_obj(&ctx, cref);
                    if (csl.data) {
                        size_t dlen = 0;
                        uint8_t *dec = pdf_extract_stream(&ctx, csl.data, csl.len, &dlen);
                        if (dec) {
                            extract_content_stream(&ctx, dec, dlen, &pf, res, res_len, &raw_txt, 0);
                            free(dec);
                        }
                        if (csl.owned) free(csl.data);
                    }
                } else if (psl.data[cvs] == '[') {
                    Buf combined; buf_init(&combined);
                    size_t ap = cvs + 1;
                    while (ap < cve) {
                        ap = pdf_skip_ws(psl.data, cve, ap);
                        if (ap >= cve || psl.data[ap] == ']') break;
                        size_t ae = pdf_skip_value(psl.data, cve, ap);
                        int item_ref = 0;
                        if (pdf_parse_ref(psl.data + ap, ae - ap, &item_ref)) {
                            PdfSlice csl = pdf_get_obj(&ctx, item_ref);
                            if (csl.data) {
                                size_t dlen = 0;
                                uint8_t *dec = pdf_extract_stream(&ctx, csl.data, csl.len, &dlen);
                                if (dec) {
                                    buf_append(&combined, dec, dlen);
                                    buf_putc(&combined, '\n');
                                    free(dec);
                                }
                                if (csl.owned) free(csl.data);
                            }
                        }
                        ap = ae;
                    }
                    if (combined.len > 0) {
                        extract_content_stream(&ctx, (const uint8_t *)combined.data, combined.len,
                                               &pf, res, res_len, &raw_txt, 0);
                    }
                    buf_free(&combined);
                }
            }

            free_page_fonts(&pf);
            if (rsl.owned) free(rsl.data);
            if (psl.owned) free(psl.data);
        }

        size_t clean_len = 0;
        char *clean = clean_page_text(raw_txt.data ? raw_txt.data : "", raw_txt.len, &clean_len);
        buf_free(&raw_txt);

        Block b;
        memset(&b, 0, sizeof(b));
        snprintf(b.id, sizeof(b.id), "page:%zu", i + 1);
        snprintf(b.alias, sizeof(b.alias), "p%zu", i + 1);
        b.type = BLK_PAGE;
        b.level = (int)(i + 1);
        snprintf(b.entry, sizeof(b.entry), "page:%zu", i + 1);
        b.text = clean;
        b.text_len = clean_len;
        hash_hex12(clean, clean_len, b.hash);
        doc_add_block(d, &b);
    }

    free(plist.pages);
    pdf_ctx_free(&ctx);
    free(fbuf);
    return 0;
}

int pdf_validate(const char *path, Buf *out) {
    size_t flen = 0;
    char *fbuf = read_entire_file(path, &flen);
    if (!fbuf) {
        buf_puts(out, "{\"valid\":false,\"format\":\"pdf\",\"errors\":[\"cannot read file\"]}");
        return 1;
    }

    Buf errs; buf_init(&errs);
    int n_errs = 0;

    /* Check %%EOF within last 1024 bytes */
    bool has_eof = false;
    size_t tail = flen > 1024 ? flen - 1024 : 0;
    for (size_t i = tail; i + 5 <= flen; i++) {
        if (memcmp(fbuf + i, "%%EOF", 5) == 0) { has_eof = true; break; }
    }
    if (!has_eof) {
        if (n_errs++) buf_putc(&errs, ',');
        buf_puts(&errs, "\"missing %%EOF marker\"");
    }

    PdfCtx ctx;
    char perr[256] = "";
    size_t n_pages = 0;
    if (pdf_parse_ctx(&ctx, (const uint8_t *)fbuf, flen, perr, sizeof(perr)) != 0) {
        if (n_errs++) buf_putc(&errs, ',');
        buf_json_cstr(&errs, perr);
    } else {
        if (ctx.has_xref_err) {
            if (n_errs++) buf_putc(&errs, ',');
            buf_puts(&errs, "\"malformed xref stream\"");
        }
        PdfSlice cat = pdf_get_obj(&ctx, ctx.root_obj);
        size_t pvs, pve;
        int pages_obj = 0;
        if (!cat.data || !pdf_dict_find(cat.data, cat.len, "Pages", &pvs, &pve) ||
            !pdf_parse_ref(cat.data + pvs, pve - pvs, &pages_obj)) {
            if (n_errs++) buf_putc(&errs, ',');
            buf_puts(&errs, "\"missing /Pages tree in catalog\"");
        } else {
            PdfPageList plist = { NULL, 0, 0 };
            collect_pages(&ctx, pages_obj, NULL, 0, &plist, 0);
            n_pages = plist.n_pages;
            if (n_pages == 0) {
                if (n_errs++) buf_putc(&errs, ',');
                buf_puts(&errs, "\"PDF contains 0 pages\"");
            }
            free(plist.pages);
        }
        if (cat.owned) free(cat.data);
    }
    pdf_ctx_free(&ctx);
    free(fbuf);

    bool valid = (n_errs == 0);
    buf_printf(out, "{\"valid\":%s,\"format\":\"pdf\",\"pages\":%zu,\"errors\":[%s]}",
               valid ? "true" : "false", n_pages, errs.data ? errs.data : "");
    buf_free(&errs);
    return valid ? 0 : 1;
}
