#ifndef DH_H
#define DH_H

#define DOCPATCH_VERSION "0.3.0"

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* ---- Dynamic byte buffer ---- */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} Buf;

void  buf_init(Buf *b);
void  buf_free(Buf *b);
void  buf_reserve(Buf *b, size_t extra);
void  buf_append(Buf *b, const void *src, size_t n);
void  buf_puts(Buf *b, const char *s);
void  buf_putc(Buf *b, char c);
void  buf_printf(Buf *b, const char *fmt, ...);
void  buf_json_str(Buf *b, const char *s, size_t len);
void  buf_json_cstr(Buf *b, const char *s);
void  buf_xml_escape(Buf *b, const char *s, size_t len);
void  buf_xml_unescape(Buf *b, const char *s, size_t len);
void  buf_base64_encode(Buf *b, const uint8_t *data, size_t len);

/* ---- Hashing & file helpers ---- */
uint64_t fnv1a_64(const void *data, size_t len);
void     hash_hex12(const void *data, size_t len, char out[13]);
char    *read_entire_file(const char *path, size_t *out_len);
int      write_file_atomic(const char *path, const void *data, size_t len);
char    *dh_strdup(const char *s);
char    *dh_strndup(const char *s, size_t n);
int      count_words(const char *s, size_t len);
void     iso8601_utc_now(char out[40]);
bool     find_exe_on_path(const char *name, char *out, size_t out_cap);

/* ---- Minimal JSON DOM (for patch ops & MCP JSON-RPC) ---- */
typedef enum {
    J_NULL = 0, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ
} JType;

typedef struct JVal JVal;
struct JVal {
    JType   type;
    bool    bval;
    double  nval;
    char   *sval;
    size_t  slen;
    char  **keys;   /* for J_OBJ */
    JVal   *items;  /* for J_ARR / J_OBJ */
    size_t  len;
    size_t  cap;
};

JVal       *json_parse(const char *src, size_t len, char *err, size_t err_cap);
void        json_free(JVal *v);
JVal       *json_obj_get(const JVal *obj, const char *key);
const char *json_obj_str(const JVal *obj, const char *key);
bool        json_obj_bool(const JVal *obj, const char *key, bool def);
int         json_obj_int(const JVal *obj, const char *key, int def);
double      json_obj_double(const JVal *obj, const char *key, double def);
void        json_emit(Buf *b, const JVal *v);

/* ---- Document Model ---- */
typedef enum {
    DOC_DOCX = 1, DOC_MD = 2, DOC_HTML = 3, DOC_TXT = 4, DOC_PPTX = 5, DOC_XLSX = 6, DOC_PDF = 7
} DocKind;

typedef enum {
    BLK_PARA = 0,
    BLK_HEADING,
    BLK_TABLE,
    BLK_CELL,
    BLK_HEADER,
    BLK_FOOTER,
    BLK_FOOTNOTE,
    BLK_COMMENT,
    BLK_CODE,
    BLK_LIST,
    BLK_QUOTE,
    BLK_SLIDE,
    BLK_NOTE,
    BLK_SHEET,
    BLK_PAGE
} BlockType;

typedef struct {
    char      id[48];
    char      alias[64];   /* optional short alias e.g. hdr_1, s1_title, Sheet1!A1 */
    BlockType type;
    int       level;       /* 1..6 for headings, slide/row count for slides/sheets */
    char      style[96];   /* e.g. Heading1, Normal, formula "=SUM(...)", dimension "A1:D10" */
    char      entry[96];   /* ZIP entry path or "file" */
    size_t    start;       /* byte offset in raw entry buffer */
    size_t    end;         /* byte offset end (exclusive) */
    char     *text;        /* extracted plain text */
    size_t    text_len;
    char      hash[13];    /* 12-hex FNV-1a of text */
    char      author[64];  /* for comments / extra metadata (e.g. sheet name) */
    char      date[40];    /* for comments / extra metadata (e.g. col count) */
    bool      has_tracked_changes;
    int       col_span;    /* >1 for merged table cells (w:gridSpan) */
    char      v_merge[12]; /* "restart" or "continue" (w:vMerge) */
} Block;

typedef struct {
    char  id[32];
    char  type[8];         /* "ins" or "del" */
    char  author[64];
    char  date[40];
    char  entry[96];
    char *text;
} TrackedChange;

typedef struct {
    char    *name;
    uint8_t *data;
    size_t   size;
    bool     modified;
    bool     is_new;
} ZipEntry;

typedef struct {
    DocKind        kind;
    char          *path;
    /* OOXML ZIP storage (DOCX / PPTX / XLSX) */
    ZipEntry      *entries;
    size_t         n_entries;
    /* Raw text storage (MD / HTML / TXT) */
    char          *raw;
    size_t         raw_len;
    /* Indexed blocks */
    Block         *blocks;
    size_t         n_blocks;
    size_t         cap_blocks;
    /* Indexed tracked changes (DOCX) */
    TrackedChange *revisions;
    size_t         n_revisions;
    size_t         cap_revisions;
} Doc;

typedef struct {
    bool        track_changes;
    const char *author;
    const char *date;
} PatchOpts;

const char *block_type_name(BlockType t);
const char *doc_kind_name(DocKind k);
DocKind     detect_doc_kind(const char *path);
bool        is_ooxml_kind(DocKind k);

int    doc_load(Doc *d, const char *path, char *err, size_t err_cap);
void   doc_free(Doc *d);
int    doc_save(Doc *d, char *err, size_t err_cap);
Block *doc_find_block(Doc *d, const char *id);
void   doc_add_block(Doc *d, const Block *b);
void   doc_clear_blocks(Doc *d);
void   doc_add_revision(Doc *d, const TrackedChange *tc);
void   doc_clear_revisions(Doc *d);
int    doc_section_range(const Doc *d, const char *heading_id, size_t *out_start, size_t *out_end);
bool   is_body_block_type(BlockType t);

/* Shared OOXML ZIP + XML helpers (in docx.c) */
size_t         xml_find_tag_end(const char *s, size_t len, size_t pos, bool *self_close);
bool           tag_name_eq(const char *s, size_t len, size_t pos, const char *name);
size_t         xml_skip_special(const char *s, size_t len, size_t pos);
size_t         xml_find_elem_end(const char *s, size_t len, size_t open_start, const char *name);
bool           xml_get_attr(const char *tag, size_t tag_len, const char *attr, char *out, size_t out_cap);
bool           xml_find_first_elem(const char *s, size_t start, size_t end, const char *name, size_t *out_s, size_t *out_e);
ZipEntry      *ooxml_find_entry(Doc *d, const char *name);
ZipEntry      *ooxml_add_entry(Doc *d, const char *name, const void *data, size_t size);
void           ooxml_splice_entry(ZipEntry *e, size_t start, size_t end, const char *repl, size_t repl_len);
int            ooxml_zip_load(Doc *d, const char *path, char *err, size_t err_cap);
int            ooxml_zip_save(Doc *d, char *err, size_t err_cap);
int            ooxml_validate_zip(const char *path, const char **req, size_t n_req,
                                  const char *rels_entry, const char *rels_base, Buf *out);
const uint8_t *docx_get_entry_buf(const Doc *d, const char *name, size_t *out_len);

/* DOCX engine */
int   docx_load(Doc *d, const char *path, char *err, size_t err_cap);
int   docx_reindex(Doc *d, char *err, size_t err_cap);
int   docx_save(Doc *d, char *err, size_t err_cap);
int   docx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   docx_validate(const char *path, Buf *out);

/* PPTX engine */
int   pptx_load(Doc *d, const char *path, char *err, size_t err_cap);
int   pptx_reindex(Doc *d, char *err, size_t err_cap);
int   pptx_save(Doc *d, char *err, size_t err_cap);
int   pptx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   pptx_validate(const char *path, Buf *out);

/* XLSX engine */
int   xlsx_load(Doc *d, const char *path, char *err, size_t err_cap);
int   xlsx_reindex(Doc *d, char *err, size_t err_cap);
int   xlsx_save(Doc *d, char *err, size_t err_cap);
int   xlsx_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   xlsx_validate(const char *path, Buf *out);

/* Markdown engine */
int   md_load(Doc *d, const char *path, char *err, size_t err_cap);
int   md_reindex(Doc *d);
int   md_save(Doc *d, char *err, size_t err_cap);
int   md_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   md_validate(const char *path, Buf *out);

/* HTML engine */
int   html_load(Doc *d, const char *path, char *err, size_t err_cap);
int   html_reindex(Doc *d);
int   html_save(Doc *d, char *err, size_t err_cap);
int   html_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   html_validate(const char *path, Buf *out);

/* PDF engine (read-only) */
int   pdf_load(Doc *d, const char *path, char *err, size_t err_cap);
int   pdf_validate(const char *path, Buf *out);

/* Plain text engine */
int   txt_load(Doc *d, const char *path, char *err, size_t err_cap);
int   txt_reindex(Doc *d);
int   txt_save(Doc *d, char *err, size_t err_cap);
int   txt_apply_op(Doc *d, const JVal *op, const PatchOpts *opts, Buf *diff_out, char *err, size_t err_cap);
int   txt_validate(const char *path, Buf *out);

/* High-level commands (emit JSON into out, return 0 on ok, non-zero on error) */
int   cmd_outline(const char *path, Buf *out);
int   cmd_read(const char *path, const char **ids, size_t n_ids, bool include_xml, bool section_mode, Buf *out);
int   cmd_search(const char *path, const char *query, bool use_regex, Buf *out);
int   cmd_patch(const char *path, const JVal *ops_json, Buf *out);
int   cmd_patch_ex(const char *path, const JVal *ops_json, bool dry_run, Buf *out);
int   cmd_diff(const char *path, int version, Buf *out);
int   cmd_revert(const char *path, int version, Buf *out);
int   cmd_validate(const char *path, Buf *out);
int   cmd_create(const char *out_path, const char *md_text, size_t md_len, const char *title, Buf *out);
int   cmd_create_from_template(const char *out_path, const char *tpl_path, const JVal *vars, Buf *out);
int   cmd_export(const char *path, const char *to_fmt, const char *out_path, bool json_mode, Buf *out);
int   cmd_preview(const char *path, const char *fmt, const char *out_path, bool diff_mode, int snapshot_ver, int dpi, bool json_mode, bool serve_mode, int port, bool open_browser, Buf *out);

/* History / snapshots */
int   history_save_snapshot(const char *path, int op_count, int *out_version, char *err, size_t err_cap);
int   history_latest_version(const char *path);
int   history_snapshot_path(const char *path, int version, char *out, size_t out_cap);

/* Stdio MCP server */
int   mcp_serve(void);

#endif /* DH_H */
