/* the file of a database: a header page like the one of Windows' engine, then the contents of the database. */
#include "ese.h"

#define ESE_FILE_LIMIT 0x7fffffff

typedef struct BUF {
    BYTE *data;
    SIZE_T size, cap, limit;
    JET_ERR err;
} BUF;

static void put(BUF *b, const void *p, SIZE_T n)
{
    if (b->err || !n)
        return;
    if (n > b->limit - b->size) {
        b->err = JET_errOutOfDatabaseSpace;
        return;
    }
    SIZE_T needed = b->size + n;
    if (needed > b->cap) {
        ULONG64 growth = (ULONG64)needed * 2 + 4096;
        SIZE_T cap = growth > b->limit ? b->limit : (SIZE_T)growth;
        BYTE *data = ese_realloc(b->data, cap);
        if (!data) {
            b->err = JET_errOutOfMemory;
            return;
        }
        b->data = data;
        b->cap = cap;
    }
    memcpy(b->data + b->size, p, n);
    b->size = needed;
}

static void put32(BUF *b, ULONG v)
{
    put(b, &v, 4);
}

static void put64(BUF *b, ULONG64 v)
{
    put(b, &v, 8);
}

static void put_str(BUF *b, const WCHAR *s)
{
    ULONG n = (ULONG)lstrlenW(s);
    put32(b, n);
    put(b, s, n * sizeof(WCHAR));
}

typedef struct RD {
    const BYTE *data;
    ULONG size, at;
    BOOL bad;
} RD;

static const BYTE *get_bytes(RD *r, ULONG n)
{
    if (r->bad || n > r->size - r->at) {
        r->bad = TRUE;
        return nullptr;
    }
    const BYTE *p = r->data + r->at;
    r->at += n;
    return p;
}

static ULONG get32(RD *r)
{
    ULONG v = 0;
    const BYTE *p = get_bytes(r, sizeof(v));
    if (p)
        memcpy(&v, p, sizeof(v));
    return v;
}

static ULONG64 get64(RD *r)
{
    ULONG64 v = 0;
    const BYTE *p = get_bytes(r, sizeof(v));
    if (p)
        memcpy(&v, p, sizeof(v));
    return v;
}

static void get_str(RD *r, WCHAR *out, ULONG max)
{
    ULONG n = get32(r);
    const BYTE *p = n < max ? get_bytes(r, n * 2) : nullptr;
    if (!p) {
        r->bad = TRUE;
        out[0] = 0;
        return;
    }
    memcpy(out, p, n * 2);
    out[n] = 0;
}

static VERSION *saved_version(RECORD *rec)
{
    for (VERSION *v = rec->head; v; v = v->older)
        if (v->commit)
            return v->deleted ? nullptr : v;
    return nullptr;
}

/* Schema edits change the catalog in place. Project other sessions' undo
 * entries in reverse without changing their cursors, locks or live schema.
 * A backup has no writer. A committing session includes its own edits. */
static LPCWSTR saved_name(TABLE *t, COLUMN *col, INDEX *idx, SESSION *writer)
{
    LPCWSTR name = col ? col->name : idx ? idx->name : t->name;
    BOOL deleted = col ? col->deleted : idx ? idx->deleted : t->deleted;
    for (SESSION *s = t->db->inst->sessions; s; s = s->next) {
        if (s == writer || !s->level)
            continue;
        for (ULONG i = s->nundo; i; i--) {
            UNDO *u = &s->undo[i - 1];
            if (u->table != t)
                continue;
            if (col) {
                if (u->col != col->id)
                    continue;
                if (u->kind == U_ADD_COLUMN)
                    deleted = TRUE;
                else if (u->kind == U_DELETE_COLUMN)
                    deleted = FALSE;
                else if (u->kind == U_RENAME_COLUMN)
                    name = u->name;
            } else if (idx) {
                if (u->data == idx && (u->kind == U_CREATE_INDEX || u->kind == U_DELETE_INDEX))
                    deleted = u->kind == U_CREATE_INDEX;
            } else if (u->kind == U_CREATE_TABLE) {
                deleted = TRUE;
            } else if (u->kind == U_DELETE_TABLE) {
                deleted = FALSE;
            } else if (u->kind == U_RENAME_TABLE) {
                name = u->name;
            }
        }
    }
    return deleted ? nullptr : name;
}

static void serialize(DB *db, BUF *b, SESSION *writer)
{
    put(b, "MIMEESE1", 8);
    ULONG ntables = 0;
    SIZE_T table_count_offset = b->size;
    put32(b, ntables);
    put64(b, db->next_objid);
    for (TABLE *t = db->tables; t && !b->err; t = t->next) {
        LPCWSTR name = saved_name(t, nullptr, nullptr, writer);
        if (!name)
            continue;
        ntables++;
        put_str(b, name);
        put64(b, t->objid);
        put32(b, t->pages);
        put32(b, t->density);
        put64(b, t->next_id);
        put32(b, t->last_fixed);
        put32(b, t->last_var);
        put32(b, t->last_tagged);
        put64(b, t->created);
        put64(b, t->updated);
        put32(b, t->is_template);
        /* Keep column slots stable, including tombstones from rolled-back adds. */
        put32(b, t->ncols);
        for (ULONG i = 0; i < t->ncols && !b->err; i++) {
            COLUMN *c = t->cols[i];
            LPCWSTR column_name = saved_name(t, c, nullptr, writer);
            put32(b, c->id);
            put_str(b, column_name ? column_name : c->name);
            put32(b, c->coltyp);
            put32(b, c->cbMax);
            put32(b, c->grbit);
            put32(b, c->cp | (ULONG)c->langid << 16);
            put32(b, c->country | (ULONG)c->collate << 16);
            put32(b, c->defcb);
            put(b, c->def, c->defcb);
            put32(b, !column_name);
            put32(b, (ULONG)c->autoinc);
        }
        ULONG nidx = 0;
        SIZE_T index_count_offset = b->size;
        put32(b, nidx);
        for (ULONG i = 0; i < t->nidx && !b->err; i++) {
            INDEX *idx = t->idx[i];
            if (idx->sequential || !saved_name(t, nullptr, idx, writer))
                continue;
            nidx++;
            put_str(b, idx->name);
            put32(b, idx->grbit);
            put32(b, idx->nsegs);
            for (ULONG s = 0; s < idx->nsegs; s++) {
                put32(b, idx->segs[s].id);
                put32(b, idx->segs[s].desc);
            }
            put32(b, idx->lcid);
            put32(b, idx->map_flags);
            put32(b, idx->keymost);
            put32(b, idx->varsegmac);
            put32(b, idx->density);
            put32(b, idx->ncond);
            for (ULONG s = 0; s < idx->ncond; s++) {
                put32(b, idx->cond[s].id);
                put32(b, idx->cond[s].must_be_null);
            }
            put(b, &idx->tuples, sizeof(idx->tuples));
            put64(b, idx->objid);
        }
        if (!b->err)
            memcpy(b->data + index_count_offset, &nidx, sizeof(nidx));
        ULONG nrec = 0;
        INDEX *primary = t->primary;
        for (ULONG i = 0; i < primary->count && !b->err; i++)
            if (saved_version(primary->entries[i].rec))
                nrec++;
        put32(b, nrec);
        for (ULONG i = 0; i < primary->count && !b->err; i++) {
            RECORD *rec = primary->entries[i].rec;
            VERSION *v = saved_version(rec);
            if (!v)
                continue;
            put32(b, rec->pkcb);
            put(b, rec->pk, rec->pkcb);
            for (ULONG s = 0; s < t->ncols && !b->err; s++) {
                const CELL *cell = ese_cell(v, s);
                put32(b, cell->count | (cell->set ? 0x80000000 : 0));
                for (ULONG k = 0; k < cell->count && !b->err; k++) {
                    put32(b, cell->vals[k].cb);
                    put(b, cell->vals[k].data, cell->vals[k].cb);
                }
            }
        }
    }
    if (!b->err)
        memcpy(b->data + table_count_offset, &ntables, sizeof(ntables));
}

JET_ERR ese_index_record(TABLE *t, RECORD *rec, VERSION *v)
{
    for (ULONG i = 0; i < t->nidx; i++) {
        INDEX *idx = t->idx[i];
        if (idx->primary)
            continue;
        BYTE **keys;
        ULONG *cbs, count;
        JET_ERR err = ese_index_keys(t, idx, v, &keys, &cbs, &count);
        if (err)
            continue;
        for (ULONG k = 0; k < count; k++) {
            BOOL found;
            LONG at = ese_entry_search(idx, keys[k], cbs[k], rec->pk, rec->pkcb, &found);
            if (found) {
                ese_free(keys[k]);
                continue;
            }
            if (idx->count == idx->cap) {
                idx->cap = idx->cap ? idx->cap * 2 : 16;
                idx->entries = ese_realloc(idx->entries, idx->cap * sizeof(ENTRY));
            }
            memmove(&idx->entries[at + 1], &idx->entries[at], (idx->count - at) * sizeof(ENTRY));
            idx->entries[at].key = keys[k];
            idx->entries[at].cb = cbs[k];
            idx->entries[at].rec = rec;
            idx->count++;
        }
        ese_free(keys);
        ese_free(cbs);
    }
    return JET_errSuccess;
}

static JET_ERR deserialize(DB *db, const BYTE *data, ULONG size)
{
    /* Signature, table count and next object ID precede all table data. */
    if (size < 20 || memcmp(data, "MIMEESE1", 8))
        return JET_errDatabaseCorrupted;
    RD r = {data, size, 8, FALSE};
    ULONG ntables = get32(&r);
    db->next_objid = get64(&r);
    for (ULONG ti = 0; ti < ntables && !r.bad; ti++) {
        TABLE *t = ese_alloc(sizeof(*t));
        t->db = db;
        get_str(&r, t->name, JET_cbNameMost + 1);
        t->objid = get64(&r);
        t->pages = get32(&r);
        t->density = get32(&r);
        t->next_id = get64(&r);
        t->last_fixed = get32(&r);
        t->last_var = get32(&r);
        t->last_tagged = get32(&r);
        t->created = get64(&r);
        t->updated = get64(&r);
        t->is_template = get32(&r);
        ULONG ncols = get32(&r);
        if (r.bad || ncols > 0x10000) {
            ese_free(t);
            return JET_errDatabaseCorrupted;
        }
        t->cols = ese_alloc((ncols + 1) * sizeof(COLUMN *));
        t->ncap = ncols + 1;
        for (ULONG i = 0; i < ncols && !r.bad; i++) {
            COLUMN *c = ese_alloc(sizeof(*c));
            c->id = get32(&r);
            get_str(&r, c->name, JET_cbNameMost + 1);
            c->coltyp = get32(&r);
            c->cbMax = get32(&r);
            c->grbit = get32(&r);
            ULONG x = get32(&r);
            c->cp = (USHORT)x;
            c->langid = (USHORT)(x >> 16);
            x = get32(&r);
            c->country = (USHORT)x;
            c->collate = (USHORT)(x >> 16);
            c->defcb = get32(&r);
            const BYTE *def = get_bytes(&r, c->defcb);
            c->def = def ? ese_dup(def, c->defcb) : nullptr;
            c->deleted = get32(&r);
            c->autoinc = (LONG)get32(&r);
            t->cols[t->ncols++] = c;
        }
        t->primary = ese_alloc(sizeof(INDEX));
        t->primary->primary = TRUE;
        t->primary->sequential = TRUE;
        t->idx = ese_alloc(16 * sizeof(INDEX *));
        t->nicap = 16;
        t->idx[t->nidx++] = t->primary;
        ULONG nidx = get32(&r);
        for (ULONG i = 0; i < nidx && !r.bad; i++) {
            INDEX *idx = ese_alloc(sizeof(*idx));
            get_str(&r, idx->name, JET_cbNameMost + 1);
            idx->grbit = get32(&r);
            idx->nsegs = get32(&r);
            if (idx->nsegs > 16) {
                r.bad = TRUE;
                ese_free(idx);
                break;
            }
            for (ULONG s = 0; s < idx->nsegs; s++) {
                idx->segs[s].id = get32(&r);
                idx->segs[s].desc = get32(&r);
            }
            idx->lcid = get32(&r);
            idx->map_flags = get32(&r);
            idx->keymost = get32(&r);
            idx->varsegmac = get32(&r);
            idx->density = get32(&r);
            idx->ncond = get32(&r);
            if (idx->ncond > 12) {
                r.bad = TRUE;
                ese_free(idx);
                break;
            }
            for (ULONG s = 0; s < idx->ncond; s++) {
                idx->cond[s].id = get32(&r);
                idx->cond[s].must_be_null = get32(&r);
            }
            const BYTE *tl = get_bytes(&r, sizeof(idx->tuples));
            if (tl)
                memcpy(&idx->tuples, tl, sizeof(idx->tuples));
            idx->objid = get64(&r);
            idx->primary = (idx->grbit & JET_bitIndexPrimary) != 0;
            if (t->nidx == t->nicap) {
                t->nicap *= 2;
                t->idx = ese_realloc(t->idx, t->nicap * sizeof(INDEX *));
            }
            if (idx->primary) {
                ese_free(t->primary);
                t->idx[0] = idx;
                t->primary = idx;
            } else {
                t->idx[t->nidx++] = idx;
            }
        }
        ULONG nrec = get32(&r);
        for (ULONG i = 0; i < nrec && !r.bad; i++) {
            RECORD *rec = ese_alloc(sizeof(*rec));
            rec->pkcb = get32(&r);
            const BYTE *pk = get_bytes(&r, rec->pkcb);
            if (!pk) {
                ese_free(rec);
                break;
            }
            rec->pk = ese_dup(pk, rec->pkcb);
            VERSION *v = ese_new_version(t);
            v->commit = ESE_INITIAL_STAMP;
            for (ULONG s = 0; s < t->ncols && !r.bad; s++) {
                ULONG x = get32(&r);
                CELL *cell = &v->cells[s];
                cell->set = (x & 0x80000000) != 0;
                ULONG count = x & 0x7fffffff;
                if (count > 100000) {
                    r.bad = TRUE;
                    break;
                }
                cell->vals = ese_alloc((count ? count : 1) * sizeof(VAL));
                for (ULONG k = 0; k < count && !r.bad; k++) {
                    ULONG cb = get32(&r);
                    const BYTE *p = get_bytes(&r, cb);
                    if (!p)
                        break;
                    cell->vals[k].cb = cb;
                    cell->vals[k].data = ese_dup(p, cb);
                    cell->count++;
                }
            }
            rec->head = v;
            BOOL found;
            LONG at = ese_entry_search(t->primary, rec->pk, rec->pkcb, rec->pk, rec->pkcb, &found);
            if (found || r.bad) {
                ese_free_cells(t, v);
                ese_free(v);
                ese_free(rec->pk);
                ese_free(rec);
                if (found)
                    r.bad = TRUE;
                continue;
            }
            INDEX *primary = t->primary;
            if (primary->count == primary->cap) {
                primary->cap = primary->cap ? primary->cap * 2 : 16;
                primary->entries = ese_realloc(primary->entries, primary->cap * sizeof(ENTRY));
            }
            memmove(&primary->entries[at + 1], &primary->entries[at], (primary->count - at) * sizeof(ENTRY));
            primary->entries[at].key = ese_dup(rec->pk, rec->pkcb);
            primary->entries[at].cb = rec->pkcb;
            primary->entries[at].rec = rec;
            primary->count++;
            ese_index_record(t, rec, v);
        }
        t->next = db->tables;
        db->tables = t;
    }
    return r.bad ? JET_errDatabaseCorrupted : JET_errSuccess;
}

/* ------------------------------------------------------------------ the header page */

static ULONG header_checksum(const BYTE *page, ULONG size)
{
    ULONG sum = 0x89abcdef;
    for (ULONG i = 4; i < size; i += 4)
        sum ^= *(const ULONG *)(page + i);
    return sum;
}

static void fill_header(DB *db, BYTE *page, BOOL clean)
{
    memset(page, 0, db->pagesize);
    *(ULONG *)(page + 4) = 0x89abcdef;
    *(ULONG *)(page + 8) = 0x620;
    *(ULONG *)(page + 12) = 0;
    *(ULONG64 *)(page + 0x10) = db->dbtime;
    memcpy(page + 0x18, &db->sign, 28);
    *(ULONG *)(page + 0x34) = clean ? JET_dbstateCleanShutdown : JET_dbstateDirtyShutdown;
    *(ULONG *)(page + 0xd4) = 10;
    *(ULONG *)(page + 0xd8) = 0;
    *(ULONG *)(page + 0xe0) = 26300;
    *(ULONG *)(page + 0xe8) = 20;
    *(ULONG *)(page + 0xec) = db->pagesize;
    *(ULONG *)page = header_checksum(page, db->pagesize);
}

JET_ERR ese_stage_db(DB *db, SESSION *writer, ESE_FILE *file_out)
{
    ULONG ps = db->pagesize;
    if (!ese_valid_page_size(ps))
        return JET_errPageSizeMismatch;
    /* Reserve both headers and the length within the last complete page boundary. */
    BUF b = {};
    b.limit = ESE_FILE_LIMIT - ESE_FILE_LIMIT % ps - 2 * ps - sizeof(ULONG64);
    serialize(db, &b, writer);
    if (b.err) {
        ese_free(b.data);
        return b.err;
    }
    ULONG64 bytes = 2ULL * ps + sizeof(ULONG64) + b.size;
    ULONG total = (ULONG)(((bytes + ps - 1) / ps) * ps);
    BYTE *file = ese_alloc(total);
    if (!file) {
        ese_free(b.data);
        return JET_errOutOfMemory;
    }
    fill_header(db, file, TRUE);
    memcpy(file + ps, file, ps);
    *(ULONG64 *)(file + 2 * ps) = b.size;
    memcpy(file + 2 * ps + 8, b.data, b.size);
    ese_free(b.data);
    JET_ERR err = ese_stage_data(file_out, db->path, file, total);
    ese_free(file);
    return err;
}

JET_ERR ese_store_db(DB *db, SESSION *writer, BOOL replace)
{
    if (db->readonly || !db->path[0])
        return JET_errSuccess;
    ESE_FILE file = {};
    JET_ERR err = ese_stage_db(db, writer, &file);
    if (!err) {
        HANDLE mutex;
        err = ese_lock_snapshot(db->path, &mutex);
        if (!err) {
            err = ese_publish(&file, db->path, replace);
            ese_unlock_snapshot(mutex);
        }
        if (err && !ese_discard(&file))
            return JET_errDiskIO;
    }
    if (!err)
        db->dirty = FALSE;
    return err;
}

JET_ERR ese_save_db(DB *db, BOOL final)
{
    return ese_store_db(db, nullptr, TRUE);
}

JET_ERR ese_load_db(DB *db, LPCWSTR path)
{
    /* A private staged backup has no instance. An attached database needs
     * a stable handle before a different process can start the next rename. */
    HANDLE mutex = nullptr;
    if (db->inst) {
        JET_ERR err = ese_lock_snapshot(path, &mutex);
        if (err)
            return err;
    }
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD error = GetLastError();
    if (mutex)
        ese_unlock_snapshot(mutex);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND ? JET_errFileNotFound : JET_errFileAccessDenied;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 4096 || size.QuadPart > ESE_FILE_LIMIT) {
        CloseHandle(h);
        return JET_errDatabaseCorrupted;
    }
    BYTE *file = ese_alloc((SIZE_T)size.QuadPart);
    if (!file) {
        CloseHandle(h);
        return JET_errOutOfMemory;
    }
    DWORD got;
    BOOL ok = ReadFile(h, file, (DWORD)size.QuadPart, &got, nullptr) && got == size.QuadPart;
    CloseHandle(h);
    if (!ok) {
        ese_free(file);
        return JET_errDiskIO;
    }
    JET_ERR err = JET_errDatabaseCorrupted;
    ULONG ps = *(ULONG *)(file + 0xec);
    if (*(ULONG *)(file + 4) == 0x89abcdef && ese_valid_page_size(ps) &&
        size.QuadPart >= 2 * ps + 16 && *(ULONG *)file == header_checksum(file, ps)) {
        db->pagesize = ps;
        db->version = *(ULONG *)(file + 8);
        memcpy(&db->sign, file + 0x18, 28);
        db->dbtime = *(ULONG64 *)(file + 0x10);
        const BYTE *payload = file + 2 * ps + sizeof(ULONG64);
        if (!memcmp(payload, "MIMEESE1", 8)) {
            ULONG64 length = *(ULONG64 *)(file + 2 * ps);
            ULONG64 remaining = (ULONG64)size.QuadPart - 2 * ps - sizeof(ULONG64);
            if (length <= remaining && !(size.QuadPart % ps))
                err = deserialize(db, payload, (ULONG)length);
        } else if (ps >= 4096) {
            err = ese_load_real(db, file, (ULONG)size.QuadPart);
        }
    } else {
        err = JET_errDatabaseCorrupted;
    }
    ese_free(file);
    return err;
}

/* the header page alone, which says what the file is without attaching it. */
JET_ERR ese_read_header(DB *db, LPCWSTR path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return JET_errFileAccessDenied;
    BYTE page[32768];
    DWORD got;
    BOOL ok = ReadFile(h, page, sizeof(page), &got, nullptr) && got >= 512;
    ULONG ps = ok ? *(ULONG *)(page + 0xec) : 0;
    ok = ok && *(ULONG *)(page + 4) == 0x89abcdef && ese_valid_page_size(ps) && got >= ps &&
         *(ULONG *)page == header_checksum(page, ps);
    /* Only Mime has a 2 KiB format. Never infer support for real ESE pages
     * from a page size alone, even for JetGetDatabaseFileInfo. */
    if (ok && ps < 4096) {
        LARGE_INTEGER size;
        ok = got >= 2 * ps + 28 && !memcmp(page + 2 * ps + 8, "MIMEESE1", 8) &&
             GetFileSizeEx(h, &size) && !(size.QuadPart % ps) &&
             *(ULONG64 *)(page + 2 * ps) >= 20 &&
             *(ULONG64 *)(page + 2 * ps) <= (ULONG64)size.QuadPart - 2 * ps - 8;
    }
    CloseHandle(h);
    if (!ok)
        return JET_errDatabaseCorrupted;
    db->pagesize = ps;
    db->version = *(ULONG *)(page + 8);
    memcpy(&db->sign, page + 0x18, 28);
    return JET_errSuccess;
}
