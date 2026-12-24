#define _POSIX_C_SOURCE 200809L
#include "dh.h"

#include <errno.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static int mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static void history_dir_for(const char *path, char *out, size_t out_cap) {
    char *p1 = dh_strdup(path);
    char *p2 = dh_strdup(path);
    const char *dir = dirname(p1);
    const char *base = basename(p2);
    snprintf(out, out_cap, "%s/.docpatch/%s", dir, base);
    free(p1);
    free(p2);
}

int history_snapshot_path(const char *path, int version, char *out, size_t out_cap) {
    char hdir[1024];
    history_dir_for(path, hdir, sizeof(hdir));
    snprintf(out, out_cap, "%s/v%04d.bak", hdir, version);
    return 0;
}

int history_latest_version(const char *path) {
    char hdir[1024], mpath[1100];
    history_dir_for(path, hdir, sizeof(hdir));
    snprintf(mpath, sizeof(mpath), "%s/meta.log", hdir);
    FILE *f = fopen(mpath, "r");
    if (!f) return 0;
    int latest = 0, v = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "v%d ", &v) == 1 && v > latest) latest = v;
    }
    fclose(f);
    return latest;
}

int history_save_snapshot(const char *path, int op_count, int *out_version, char *err, size_t err_cap) {
    char hdir[1024];
    history_dir_for(path, hdir, sizeof(hdir));
    if (mkdir_p(hdir) != 0) {
        snprintf(err, err_cap, "failed creating snapshot dir: %s", hdir);
        return -1;
    }
    int next_v = history_latest_version(path) + 1;
    size_t flen = 0;
    char *bytes = read_entire_file(path, &flen);
    if (!bytes) {
        snprintf(err, err_cap, "failed reading file for snapshot: %s", path);
        return -1;
    }
    char spath[1100];
    snprintf(spath, sizeof(spath), "%s/v%04d.bak", hdir, next_v);
    int rc = write_file_atomic(spath, bytes, flen);
    free(bytes);
    if (rc != 0) {
        snprintf(err, err_cap, "failed writing snapshot: %s", spath);
        return -1;
    }

    char mpath[1100];
    snprintf(mpath, sizeof(mpath), "%s/meta.log", hdir);
    FILE *mf = fopen(mpath, "a");
    if (mf) {
        fprintf(mf, "v%04d %ld ops=%d bytes=%zu\n", next_v, (long)time(NULL), op_count, flen);
        fclose(mf);
    }
    if (out_version) *out_version = next_v;
    return 0;
}

static int load_snapshot_with_kind(Doc *d, const char *spath, DocKind kind, char *err, size_t err_cap) {
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    d->path = dh_strdup(spath);
    switch (kind) {
        case DOC_DOCX: return docx_load(d, spath, err, err_cap);
        case DOC_PPTX: return pptx_load(d, spath, err, err_cap);
        case DOC_XLSX: return xlsx_load(d, spath, err, err_cap);
        case DOC_HTML: return html_load(d, spath, err, err_cap);
        case DOC_TXT:  return txt_load(d, spath, err, err_cap);
        case DOC_MD:   return md_load(d, spath, err, err_cap);
        case DOC_PDF:  return pdf_load(d, spath, err, err_cap);
    }
    return -1;
}

int cmd_diff(const char *path, int version, Buf *out) {
    if (version <= 0) version = history_latest_version(path);
    if (version <= 0) {
        buf_puts(out, "{\"error\":\"no snapshots found for file\"}");
        return 1;
    }
    char spath[1100];
    history_snapshot_path(path, version, spath, sizeof(spath));

    Doc old_doc, cur_doc;
    char err[256] = "";
    if (load_snapshot_with_kind(&old_doc, spath, detect_doc_kind(path), err, sizeof(err)) != 0) {
        buf_puts(out, "{\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        doc_free(&old_doc);
        return 1;
    }
    if (doc_load(&cur_doc, path, err, sizeof(err)) != 0) {
        buf_puts(out, "{\"error\":"); buf_json_cstr(out, err); buf_putc(out, '}');
        doc_free(&old_doc);
        return 1;
    }

    Buf mod, add, rem;
    buf_init(&mod); buf_init(&add); buf_init(&rem);
    int n_mod = 0, n_add = 0, n_rem = 0;

    for (size_t i = 0; i < cur_doc.n_blocks; i++) {
        Block *cb = &cur_doc.blocks[i];
        if (cb->type == BLK_TABLE) continue;
        Block *ob = doc_find_block(&old_doc, cb->id);
        if (!ob) {
            if (n_add++) buf_putc(&add, ',');
            buf_puts(&add, "{\"id\":"); buf_json_cstr(&add, cb->id);
            buf_puts(&add, ",\"type\":"); buf_json_cstr(&add, block_type_name(cb->type));
            buf_puts(&add, ",\"text\":"); buf_json_cstr(&add, cb->text);
            buf_puts(&add, ",\"hash\":"); buf_json_cstr(&add, cb->hash);
            buf_putc(&add, '}');
        } else if (strcmp(ob->hash, cb->hash) != 0) {
            if (n_mod++) buf_putc(&mod, ',');
            buf_puts(&mod, "{\"id\":"); buf_json_cstr(&mod, cb->id);
            buf_puts(&mod, ",\"before\":"); buf_json_cstr(&mod, ob->text);
            buf_puts(&mod, ",\"after\":"); buf_json_cstr(&mod, cb->text);
            buf_puts(&mod, ",\"before_hash\":"); buf_json_cstr(&mod, ob->hash);
            buf_puts(&mod, ",\"after_hash\":"); buf_json_cstr(&mod, cb->hash);
            buf_putc(&mod, '}');
        }
    }
    for (size_t i = 0; i < old_doc.n_blocks; i++) {
        Block *ob = &old_doc.blocks[i];
        if (ob->type == BLK_TABLE) continue;
        if (!doc_find_block(&cur_doc, ob->id)) {
            if (n_rem++) buf_putc(&rem, ',');
            buf_puts(&rem, "{\"id\":"); buf_json_cstr(&rem, ob->id);
            buf_puts(&rem, ",\"text\":"); buf_json_cstr(&rem, ob->text);
            buf_putc(&rem, '}');
        }
    }

    buf_printf(out, "{\"compared_version\":%d,\"modified\":[%s],\"added\":[%s],\"removed\":[%s]}",
               version, mod.data ? mod.data : "", add.data ? add.data : "", rem.data ? rem.data : "");
    buf_free(&mod); buf_free(&add); buf_free(&rem);
    doc_free(&old_doc);
    doc_free(&cur_doc);
    return 0;
}

int cmd_revert(const char *path, int version, Buf *out) {
    if (version <= 0) version = history_latest_version(path);
    if (version <= 0) {
        buf_puts(out, "{\"error\":\"no snapshots found to revert\"}");
        return 1;
    }
    char spath[1100];
    history_snapshot_path(path, version, spath, sizeof(spath));
    size_t len = 0;
    char *bytes = read_entire_file(spath, &len);
    if (!bytes) {
        buf_puts(out, "{\"error\":\"snapshot version not found\"}");
        return 1;
    }
    int rc = write_file_atomic(path, bytes, len);
    free(bytes);
    if (rc != 0) {
        buf_puts(out, "{\"error\":\"failed restoring snapshot\"}");
        return 1;
    }
    buf_printf(out, "{\"reverted\":true,\"version\":%d,\"bytes\":%zu}", version, len);
    return 0;
}
