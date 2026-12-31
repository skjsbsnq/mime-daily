#include "api.h"
#include <rtl.h>

extern JET_ERR WINAPI JetCreateDatabaseA(
  JET_SESID s, LPCSTR path, LPCSTR connect, JET_DBID *dbid, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetCreateDatabaseW(
  JET_SESID s, LPCWSTR path, LPCWSTR connect, JET_DBID *dbid, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetCreateDatabase2A(
  JET_SESID s, LPCSTR path, ULONG max_pages, JET_DBID *dbid, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetCreateDatabase3A(
  JET_SESID s, LPCSTR path, JET_SETDBPARAM *params, ULONG count,
  JET_DBID *dbid, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetAttachDatabaseA(
  JET_SESID s, LPCSTR path, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetAttachDatabaseW(
  JET_SESID s, LPCWSTR path, JET_GRBIT grbit
);
extern JET_ERR WINAPI JetCreateTableA(
  JET_SESID s, JET_DBID db, LPCSTR name, ULONG pages, ULONG density,
  JET_TABLEID *out
);
extern JET_ERR WINAPI JetDeleteTableA(
  JET_SESID s, JET_DBID db, LPCSTR name
);
extern JET_ERR WINAPI JetEnableMultiInstanceA(
  JET_SETSYSPARAM *params, ULONG count, ULONG *set
);
extern JET_ERR WINAPI JetGetSystemParameterA(
  JET_INSTANCE handle, JET_SESID sesid, ULONG id, JET_API_PTR *value,
  LPSTR text, ULONG cb
);
extern JET_ERR WINAPI JetGrowDatabase(
  JET_SESID handle, JET_DBID dbid, ULONG pages, ULONG *actual
);
extern JET_ERR WINAPI JetRetrieveColumn(
  JET_SESID sesid, JET_TABLEID tableid, JET_COLUMNID colid, void *data,
  ULONG cb, ULONG *actual, JET_GRBIT grbit, JET_RETINFO *retinfo
);
extern JET_ERR WINAPI JetGetInstanceInfoW(ULONG *count, void **out);
extern JET_ERR WINAPI JetGetInstanceInfoA(ULONG *count, void **out);

ULONG_PTR rgEDBGGlobals;

typedef JET_ERR (WINAPI *JET_PFNSTATUS_FN)(
  JET_SESID sesid, JET_SNP snp, JET_SNT snt, void *pv
);

typedef struct _JET_ERRINFOBASIC_W_LOCAL {
  ULONG cbStruct;
  JET_ERR errValue;
  ULONG errcatMostSpecific;
  BYTE rgCategoricalHierarchy[8];
  ULONG lSourceLine;
  WCHAR rgszSourceFile[64];
} JET_ERRINFOBASIC_W_LOCAL;

typedef struct _JET_INDEXRANGE_LOCAL {
  ULONG cbStruct;
  JET_TABLEID tableid;
  JET_GRBIT grbit;
} JET_INDEXRANGE_LOCAL;

typedef struct _JET_RECORDLIST_LOCAL {
  ULONG cbStruct;
  JET_TABLEID tableid;
  ULONG cRecord;
  JET_COLUMNID columnidBookmark;
} JET_RECORDLIST_LOCAL;

typedef struct _JET_SNPROG_LOCAL {
  ULONG cbStruct;
  ULONG cunitDone;
  ULONG cunitTotal;
} JET_SNPROG_LOCAL;

typedef struct _JET_INSTANCE_INFO_W_LOCAL {
  JET_INSTANCE hInstanceId;
  WCHAR *szInstanceName;
  ULONG_PTR cDatabases;
  WCHAR **szDatabaseFileName;
  WCHAR **szDatabaseDisplayName;
  WCHAR **szDatabaseSLVFileName;
} JET_INSTANCE_INFO_W_LOCAL;

typedef struct _JET_INSTANCE_INFO_A_LOCAL {
  JET_INSTANCE hInstanceId;
  CHAR *szInstanceName;
  ULONG_PTR cDatabases;
  CHAR **szDatabaseFileName;
  CHAR **szDatabaseDisplayName;
  CHAR **szDatabaseSLVFileName;
} JET_INSTANCE_INFO_A_LOCAL;

enum {
  ERRCAT_UNKNOWN = 0,
  ERRCAT_ERROR = 1,
  ERRCAT_OPERATION = 2,
  ERRCAT_FATAL = 3,
  ERRCAT_IO = 4,
  ERRCAT_RESOURCE = 5,
  ERRCAT_MEMORY = 6,
  ERRCAT_QUOTA = 7,
  ERRCAT_DISK = 8,
  ERRCAT_DATA = 9,
  ERRCAT_CORRUPTION = 10,
  ERRCAT_INCONSISTENT = 11,
  ERRCAT_FRAGMENTATION = 12,
  ERRCAT_API = 13,
  ERRCAT_USAGE = 14,
  ERRCAT_STATE = 15,
  ERRCAT_OBSOLETE = 16,
};

static ULONG classify_jet_error(JET_ERR err, BYTE hierarchy[8])
{
  memset(hierarchy, 0, 8);
  if (err >= 0) {
    return ERRCAT_UNKNOWN;
  }

  hierarchy[0] = ERRCAT_ERROR;
  if (err == JET_errOutOfMemory) {
    hierarchy[1] = ERRCAT_OPERATION;
    hierarchy[2] = ERRCAT_RESOURCE;
    hierarchy[3] = ERRCAT_MEMORY;
    return ERRCAT_MEMORY;
  }

  if (err == JET_errFileNotFound || err == -1022 || err == -1032) {
    hierarchy[1] = ERRCAT_OPERATION;
    hierarchy[2] = ERRCAT_IO;
    return ERRCAT_IO;
  }

  if (err == JET_errInvalidParameter || err == JET_errBufferTooSmall ||
      err == JET_errInvalidDatabaseId || err == JET_errInvalidInstance) {
    hierarchy[1] = ERRCAT_API;
    hierarchy[2] = ERRCAT_USAGE;
    return ERRCAT_USAGE;
  }

  if (err == JET_errNotInTransaction || err == JET_errNoCurrentRecord ||
      err == JET_errWriteConflict || err == JET_errWriteConflictPrimaryIndex) {
    hierarchy[1] = ERRCAT_API;
    hierarchy[2] = ERRCAT_STATE;
    return ERRCAT_STATE;
  }

  if (err == JET_errFeatureNotAvailable) {
    hierarchy[1] = ERRCAT_API;
    hierarchy[2] = ERRCAT_OBSOLETE;
    return ERRCAT_OBSOLETE;
  }

  hierarchy[1] = ERRCAT_OPERATION;
  return ERRCAT_OPERATION;
}

HRESULT WINAPI DllRegisterServer(void)
{
  return S_OK;
}

LONG WINAPI DebugExtensionInitialize(PULONG version, PULONG flags)
{
  if (!version || !flags) {
    return (LONG)E_INVALIDARG;
  }

  *version = 0x00010000u;
  *flags = 0;
  return S_OK;
}

LONG WINAPI DebugExtensionNotify(ULONG notify, ULONG arg_lo, ULONG arg_hi)
{
  (void)notify;
  (void)arg_lo;
  (void)arg_hi;
  return S_OK;
}

void WINAPI DebugExtensionUninitialize(void)
{
  rgEDBGGlobals = 0;
}

JET_ERR WINAPI JetCreateDatabase(
  JET_SESID s, LPCSTR path, LPCSTR connect, JET_DBID *dbid, JET_GRBIT grbit
) {
  return JetCreateDatabaseA(s, path, connect, dbid, grbit);
}

JET_ERR WINAPI JetCreateDatabase2(
  JET_SESID s, LPCSTR path, ULONG max_pages, JET_DBID *dbid, JET_GRBIT grbit
) {
  return JetCreateDatabase2A(s, path, max_pages, dbid, grbit);
}

JET_ERR WINAPI JetCreateDatabase3(
  JET_SESID s, LPCSTR path, JET_SETDBPARAM *params, ULONG count,
  JET_DBID *dbid, JET_GRBIT grbit
) {
  return JetCreateDatabase3A(s, path, params, count, dbid, grbit);
}

JET_ERR WINAPI JetCreateTable(
  JET_SESID s, JET_DBID db, LPCSTR name, ULONG pages, ULONG density,
  JET_TABLEID *out
) {
  return JetCreateTableA(s, db, name, pages, density, out);
}

JET_ERR WINAPI JetDeleteTable(JET_SESID s, JET_DBID db, LPCSTR name)
{
  return JetDeleteTableA(s, db, name);
}

JET_ERR WINAPI JetEnableMultiInstance(
  JET_SETSYSPARAM *params, ULONG count, ULONG *set
) {
  return JetEnableMultiInstanceA(params, count, set);
}

JET_ERR WINAPI JetGetSystemParameter(
  JET_INSTANCE handle, JET_SESID sesid, ULONG id, JET_API_PTR *value,
  LPSTR text, ULONG cb
) {
  return JetGetSystemParameterA(handle, sesid, id, value, text, cb);
}

JET_ERR WINAPI JetAttachDatabaseWithStreamingW(
  JET_SESID s, LPCWSTR path, JET_GRBIT grbit, LPCWSTR slv_path,
  LPCWSTR slv_root, ULONG max_pages
) {
  (void)slv_path;
  (void)slv_root;
  (void)max_pages;
  return JetAttachDatabaseW(s, path, grbit);
}

JET_ERR WINAPI JetAttachDatabaseWithStreamingA(
  JET_SESID s, LPCSTR path, JET_GRBIT grbit, LPCSTR slv_path,
  LPCSTR slv_root, ULONG max_pages
) {
  (void)slv_path;
  (void)slv_root;
  (void)max_pages;
  return JetAttachDatabaseA(s, path, grbit);
}

JET_ERR WINAPI JetAttachDatabaseWithStreaming(
  JET_SESID s, LPCSTR path, JET_GRBIT grbit, LPCSTR slv_path,
  LPCSTR slv_root, ULONG max_pages
) {
  return JetAttachDatabaseWithStreamingA(
    s, path, grbit, slv_path, slv_root, max_pages
  );
}

JET_ERR WINAPI JetCreateDatabaseWithStreamingW(
  JET_SESID s, LPCWSTR path, LPCWSTR slv_path, LPCWSTR slv_root,
  ULONG max_pages, JET_DBID *dbid, JET_GRBIT grbit
) {
  (void)slv_path;
  (void)slv_root;
  (void)max_pages;
  return JetCreateDatabaseW(s, path, nullptr, dbid, grbit);
}

JET_ERR WINAPI JetCreateDatabaseWithStreamingA(
  JET_SESID s, LPCSTR path, LPCSTR slv_path, LPCSTR slv_root,
  ULONG max_pages, JET_DBID *dbid, JET_GRBIT grbit
) {
  (void)slv_path;
  (void)slv_root;
  (void)max_pages;
  return JetCreateDatabaseA(s, path, nullptr, dbid, grbit);
}

JET_ERR WINAPI JetCreateDatabaseWithStreaming(
  JET_SESID s, LPCSTR path, LPCSTR slv_path, LPCSTR slv_root,
  ULONG max_pages, JET_DBID *dbid, JET_GRBIT grbit
) {
  return JetCreateDatabaseWithStreamingA(
    s, path, slv_path, slv_root, max_pages, dbid, grbit
  );
}

JET_ERR WINAPI JetGetErrorInfoW(
  void *pv_context,
  void *pv_result,
  ULONG cb_max,
  ULONG info_level,
  JET_GRBIT grbit
) {
  if (!pv_context || !pv_result || grbit != 0) {
    return JET_errInvalidParameter;
  }

  if (info_level != 1) {
    return JET_errInvalidParameter;
  }

  if (cb_max < sizeof(JET_ERRINFOBASIC_W_LOCAL)) {
    return JET_errBufferTooSmall;
  }

  JET_ERR err = *(const JET_ERR *)pv_context;
  JET_ERRINFOBASIC_W_LOCAL *out = pv_result;
  memset(out, 0, sizeof(*out));
  out->cbStruct = sizeof(*out);
  out->errValue = err;
  out->errcatMostSpecific = classify_jet_error(
    err, out->rgCategoricalHierarchy
  );
  return JET_errSuccess;
}

JET_ERR WINAPI JetCompactW(
  JET_SESID sesid,
  LPCWSTR src_db,
  LPCWSTR dst_db,
  void *pfn_status,
  void *pconvert,
  JET_GRBIT grbit
) {
  (void)pconvert;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  if (!src_db || !*src_db || !dst_db || !*dst_db) {
    return JET_errInvalidParameter;
  }

  /* Match the absolute name stored at create/attach, and keep copying
     that same file even if the status callback changes directories. */
  WCHAR source[MAX_PATH], destination[MAX_PATH];
  DWORD sn = GetFullPathNameW(src_db, MAX_PATH, source, nullptr);
  DWORD dn = GetFullPathNameW(dst_db, MAX_PATH, destination, nullptr);
  if (!sn || sn >= MAX_PATH || !dn || dn >= MAX_PATH)
    return JET_errInvalidPath;
  src_db = source;
  dst_db = destination;
  EnterCriticalSection(&g_ese_lock);
  err = ese_recover_db(src_db);
  if (!err)
    err = ese_recover_db(dst_db);
  for (DB *db = sess->inst->dbs; db && !err; db = db->next) {
    if (!lstrcmpiW(db->path, src_db)) {
      err = ese_save_db(db, FALSE);
      break;
    }
  }
  LeaveCriticalSection(&g_ese_lock);
  if (err < 0) {
    return err;
  }

  if (GetFileAttributesW(src_db) == INVALID_FILE_ATTRIBUTES) {
    return JET_errFileNotFound;
  }

  JET_PFNSTATUS_FN cb = (JET_PFNSTATUS_FN)pfn_status;
  JET_SNPROG_LOCAL prog = {sizeof(prog), 0, 100};
  if (cb) {
    cb(sesid, 4, 5, &prog);
  }

  BOOL fail_if_exists = (grbit & 0x00000001u) == 0;
  if (!CopyFileW(src_db, dst_db, fail_if_exists)) {
    DWORD win_err = GetLastError();
    if (win_err == ERROR_FILE_EXISTS || win_err == ERROR_ALREADY_EXISTS) {
      return -1022;
    }

    return JET_errFileNotFound;
  }

  if (cb) {
    prog.cunitDone = 100;
    cb(sesid, 4, 0, &prog);
    cb(sesid, 4, 6, &prog);
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetCompactA(
  JET_SESID sesid,
  LPCSTR src_db,
  LPCSTR dst_db,
  void *pfn_status,
  void *pconvert,
  JET_GRBIT grbit
) {
  if (!src_db || !dst_db) {
    return JET_errInvalidParameter;
  }

  WCHAR wsrc[MAX_PATH], wdst[MAX_PATH];
  api_wide(src_db, wsrc, MAX_PATH);
  api_wide(dst_db, wdst, MAX_PATH);
  return JetCompactW(sesid, wsrc, wdst, pfn_status, pconvert, grbit);
}

JET_ERR WINAPI JetCompact(
  JET_SESID sesid,
  LPCSTR src_db,
  LPCSTR dst_db,
  void *pfn_status,
  void *pconvert,
  JET_GRBIT grbit
) {
  return JetCompactA(sesid, src_db, dst_db, pfn_status, pconvert, grbit);
}

JET_ERR WINAPI JetDefragment3W(
  JET_SESID sesid,
  JET_DBID dbid,
  LPCWSTR table_name,
  ULONG *passes,
  ULONG *seconds,
  ULONG *pages,
  void *callback,
  JET_GRBIT grbit
) {
  (void)table_name;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  if (!dbh) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidDatabaseId;
  }

  err = ese_save_db(dbh->db, FALSE);
  LeaveCriticalSection(&g_ese_lock);
  if (err < 0) {
    return err;
  }

  if (passes) {
    *passes = 1;
  }

  if (seconds) {
    *seconds = 0;
  }

  if (pages) {
    *pages = 0;
  }

  JET_PFNSTATUS_FN cb = (JET_PFNSTATUS_FN)callback;
  if (cb) {
    JET_SNPROG_LOCAL prog = {sizeof(prog), 1, 1};
    cb(sesid, 2, 6, &prog);
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetDefragment3A(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, ULONG *pages, void *callback, JET_GRBIT grbit
) {
  WCHAR wtable[JET_cbNameMost + 1] = {0};
  if (table_name) {
    api_wide(table_name, wtable, JET_cbNameMost + 1);
  }

  return JetDefragment3W(
    sesid, dbid, table_name ? wtable : nullptr, passes, seconds, pages,
    callback, grbit
  );
}

JET_ERR WINAPI JetDefragment3(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, ULONG *pages, void *callback, JET_GRBIT grbit
) {
  return JetDefragment3A(
    sesid, dbid, table_name, passes, seconds, pages, callback, grbit
  );
}

JET_ERR WINAPI JetDefragment2W(
  JET_SESID sesid, JET_DBID dbid, LPCWSTR table_name, ULONG *passes,
  ULONG *seconds, void *callback, JET_GRBIT grbit
) {
  return JetDefragment3W(
    sesid, dbid, table_name, passes, seconds, nullptr, callback, grbit
  );
}

JET_ERR WINAPI JetDefragment2A(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, void *callback, JET_GRBIT grbit
) {
  return JetDefragment3A(
    sesid, dbid, table_name, passes, seconds, nullptr, callback, grbit
  );
}

JET_ERR WINAPI JetDefragment2(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, void *callback, JET_GRBIT grbit
) {
  return JetDefragment3A(
    sesid, dbid, table_name, passes, seconds, nullptr, callback, grbit
  );
}

JET_ERR WINAPI JetDefragmentW(
  JET_SESID sesid, JET_DBID dbid, LPCWSTR table_name, ULONG *passes,
  ULONG *seconds, JET_GRBIT grbit
) {
  return JetDefragment3W(
    sesid, dbid, table_name, passes, seconds, nullptr, nullptr, grbit
  );
}

JET_ERR WINAPI JetDefragmentA(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, JET_GRBIT grbit
) {
  return JetDefragment3A(
    sesid, dbid, table_name, passes, seconds, nullptr, nullptr, grbit
  );
}

JET_ERR WINAPI JetDefragment(
  JET_SESID sesid, JET_DBID dbid, LPCSTR table_name, ULONG *passes,
  ULONG *seconds, JET_GRBIT grbit
) {
  return JetDefragment3A(
    sesid, dbid, table_name, passes, seconds, nullptr, nullptr, grbit
  );
}

JET_ERR WINAPI JetGetMaxDatabaseSize(
  JET_SESID sesid, JET_DBID dbid, ULONG *cpg, JET_GRBIT grbit
) {
  (void)grbit;
  if (!cpg) {
    return JET_errInvalidParameter;
  }

  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  if (!dbh) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidDatabaseId;
  }

  *cpg = dbh->db->max_pages;
  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetSetMaxDatabaseSize(
  JET_SESID sesid, JET_DBID dbid, ULONG cpg, JET_GRBIT grbit
) {
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  if (!dbh) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidDatabaseId;
  }

  dbh->db->max_pages = cpg;
  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetResizeDatabase(
  JET_SESID sesid,
  JET_DBID dbid,
  ULONG desired_pages,
  ULONG *actual_pages,
  JET_GRBIT grbit
) {
  (void)grbit;
  return JetGrowDatabase(sesid, dbid, desired_pages, actual_pages);
}

JET_ERR WINAPI JetGetSessionInfo(
  JET_SESID sesid, void *result, ULONG cb_max, ULONG info_level
) {
  if (!result) {
    return JET_errInvalidParameter;
  }

  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  if (info_level == 0 || info_level == 1) {
    if (cb_max < sizeof(ULONG)) {
      return JET_errBufferTooSmall;
    }

    *(ULONG *)result = sess->level;
    return JET_errSuccess;
  }

  return JET_errInvalidParameter;
}

typedef struct ESE_SESS_PARAM {
  struct ESE_SESS_PARAM *Next;
  JET_SESID SesId;
  ULONG ParamId;
  ULONG Size;
  BYTE Data[64];
} ESE_SESS_PARAM;

static ESE_SESS_PARAM *g_sess_params;

JET_ERR WINAPI JetGetSessionParameter(
  JET_SESID sesid, ULONG param_id, void *data, ULONG cb_max, ULONG *cb_actual
) {
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  ESE_SESS_PARAM *found = nullptr;
  for (ESE_SESS_PARAM *p = g_sess_params; p; p = p->Next) {
    if (p->SesId == sesid && p->ParamId == param_id) {
      found = p;
      break;
    }
  }

  ULONG need = found ? found->Size : (ULONG)sizeof(ULONG);
  if (cb_actual) {
    *cb_actual = need;
  }

  if (!data || cb_max < need) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errBufferTooSmall;
  }

  if (found) {
    memcpy(data, found->Data, found->Size);
  }
  else {
    memset(data, 0, need);
  }

  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetSetSessionParameter(
  JET_SESID sesid, ULONG param_id, void *data, ULONG cb
) {
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  if ((cb && !data) || cb > 64) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  ESE_SESS_PARAM *node = nullptr;
  for (ESE_SESS_PARAM *p = g_sess_params; p; p = p->Next) {
    if (p->SesId == sesid && p->ParamId == param_id) {
      node = p;
      break;
    }
  }

  if (!node) {
    node = ese_alloc(sizeof(*node));
    if (!node) {
      LeaveCriticalSection(&g_ese_lock);
      return JET_errOutOfMemory;
    }

    node->SesId = sesid;
    node->ParamId = param_id;
    node->Next = g_sess_params;
    g_sess_params = node;
  }

  node->Size = cb;
  if (cb) {
    memcpy(node->Data, data, cb);
  }

  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetGetLock(
  JET_SESID sesid, JET_TABLEID tableid, JET_GRBIT grbit
) {
  JET_ERR err = JET_errSuccess;
  EnterCriticalSection(&g_ese_lock);
  CURSOR *cur = ese_cursor(sesid, tableid, &err);
  if (!cur) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  if (cur->sess->level == 0) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errNotInTransaction;
  }

  if (!cur->rec) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errNoCurrentRecord;
  }

  if ((grbit & 2u) && cur->rec->lock && cur->rec->lock != cur->sess) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errWriteConflict;
  }

  if (grbit & 2u) {
    cur->rec->lock = cur->sess;
    cur->rec->lock_level = cur->sess->level;
  }

  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

static BOOL cursor_contains_bookmark(
  CURSOR *cur, const BYTE *bm, ULONG bm_cb
) {
  JET_ERR mv = ese_move(cur, JET_MoveFirst, 0);
  while (mv == JET_errSuccess) {
    BYTE other[256];
    ULONG other_cb = 0;
    if (ese_get_bookmark(cur, other, sizeof(other), &other_cb) ==
        JET_errSuccess) {
      if (other_cb == bm_cb && !memcmp(other, bm, bm_cb)) {
        return TRUE;
      }
    }

    mv = ese_move(cur, JET_MoveNext, 0);
  }

  return FALSE;
}

JET_ERR WINAPI JetIntersectIndexes(
  JET_SESID sesid,
  void *ranges_ptr,
  ULONG crange,
  void *reclist_ptr,
  JET_GRBIT grbit
) {
  (void)grbit;
  JET_INDEXRANGE_LOCAL *ranges = ranges_ptr;
  JET_RECORDLIST_LOCAL *reclist = reclist_ptr;
  if (!ranges || !crange || !reclist || reclist->cbStruct < sizeof(*reclist)) {
    return JET_errInvalidParameter;
  }

  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  CURSOR *cursors[32];
  if (crange > 32) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidParameter;
  }

  for (ULONG i = 0; i < crange; i++) {
    cursors[i] = ese_cursor(sesid, ranges[i].tableid, &err);
    if (!cursors[i]) {
      LeaveCriticalSection(&g_ese_lock);
      return err;
    }
  }

  TABLE *tmp = nullptr;
  err = ese_create_table(sess, nullptr, L"#intersect", 1, 80, &tmp);
  if (err != JET_errSuccess) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  JET_COLUMNDEF cdef = {0};
  cdef.cbStruct = sizeof(cdef);
  cdef.coltyp = 10;
  cdef.cbMax = 255;
  JET_COLUMNID bm_col = 0;
  err = ese_add_column(sess, tmp, L"bm", &cdef, nullptr, 0, &bm_col);
  if (err != JET_errSuccess) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  CURSOR *out_cur = nullptr;
  err = ese_open_cursor(sess, nullptr, tmp, 0, &out_cur);
  if (err != JET_errSuccess) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  ULONG matched = 0;
  JET_ERR mv = ese_move(cursors[0], JET_MoveFirst, 0);
  while (mv == JET_errSuccess) {
    BYTE bm[256];
    ULONG bm_cb = 0;
    if (ese_get_bookmark(cursors[0], bm, sizeof(bm), &bm_cb) ==
        JET_errSuccess) {
      BOOL in_all = TRUE;
      for (ULONG i = 1; i < crange && in_all; i++) {
        in_all = cursor_contains_bookmark(cursors[i], bm, bm_cb);
      }

      if (in_all && ese_prepare(out_cur, JET_prepInsert) == JET_errSuccess) {
        if (ese_set_column(out_cur, bm_col, bm, bm_cb, 0, nullptr) ==
            JET_errSuccess &&
            ese_update(out_cur, nullptr, 0, nullptr, 0) == JET_errSuccess) {
          matched++;
        }
      }
    }

    mv = ese_move(cursors[0], JET_MoveNext, 0);
  }

  reclist->tableid = (JET_TABLEID)out_cur;
  reclist->cRecord = matched;
  reclist->columnidBookmark = bm_col;
  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

typedef struct ESE_SNAP {
  struct ESE_SNAP *Next;
  ULONG Flags;
  BOOL Frozen;
  INSTANCE *Inst;
} ESE_SNAP;

static ESE_SNAP *g_ese_snaps;

static ESE_SNAP *find_snap(ULONG_PTR id)
{
  for (ESE_SNAP *s = g_ese_snaps; s; s = s->Next) {
    if ((ULONG_PTR)s == id) {
      return s;
    }
  }

  return nullptr;
}

JET_ERR WINAPI JetOSSnapshotPrepare(ULONG_PTR *snap_id, JET_GRBIT grbit)
{
  if (!snap_id) {
    return JET_errInvalidParameter;
  }

  ESE_SNAP *s = ese_alloc(sizeof(*s));
  if (!s) {
    return JET_errOutOfMemory;
  }

  s->Flags = grbit;
  EnterCriticalSection(&g_ese_lock);
  s->Next = g_ese_snaps;
  g_ese_snaps = s;
  LeaveCriticalSection(&g_ese_lock);

  *snap_id = (ULONG_PTR)s;
  return JET_errSuccess;
}

JET_ERR WINAPI JetOSSnapshotPrepareInstance(
  ULONG_PTR snap_id, JET_INSTANCE inst, JET_GRBIT grbit
) {
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  INSTANCE *in = ese_instance(inst);
  if (!s || !in) {
    LeaveCriticalSection(&g_ese_lock);
    return !s ? JET_errInvalidParameter : JET_errInvalidInstance;
  }

  s->Inst = in;
  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

static JET_ERR save_snapshot_dbs(INSTANCE *in)
{
  for (DB *db = in->dbs; db; db = db->next) {
    JET_ERR err = ese_save_db(db, FALSE);
    if (err < 0) {
      return err;
    }
  }
  return JET_errSuccess;
}

static JET_ERR freeze_snapshot(ULONG_PTR snap_id, ULONG *cinst, void **info_out, BOOL wide)
{
  if (!cinst || !info_out) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  if (!s) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidParameter;
  }

  JET_ERR err = JET_errSuccess;
  for (INSTANCE *in = g_instances; in; in = in->next) {
    if (!s->Inst || s->Inst == in) {
      err = save_snapshot_dbs(in);
      if (err < 0) {
        break;
      }
    }
  }

  if (err == JET_errSuccess) {
    s->Frozen = TRUE;
  }
  LeaveCriticalSection(&g_ese_lock);
  if (err < 0) {
    return err;
  }
  return wide ? JetGetInstanceInfoW(cinst, info_out) : JetGetInstanceInfoA(cinst, info_out);
}

JET_ERR WINAPI JetOSSnapshotFreezeW(
    ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  (void)grbit;
  return freeze_snapshot(snap_id, cinst, info_out, TRUE);
}

JET_ERR WINAPI JetOSSnapshotFreezeA(
  ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  (void)grbit;
  return freeze_snapshot(snap_id, cinst, info_out, FALSE);
}

JET_ERR WINAPI JetOSSnapshotFreeze(
  ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  return JetOSSnapshotFreezeA(snap_id, cinst, info_out, grbit);
}

JET_ERR WINAPI JetOSSnapshotGetFreezeInfoW(
  ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  (void)grbit;
  if (!cinst || !info_out) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  LeaveCriticalSection(&g_ese_lock);
  if (!s) {
    return JET_errInvalidParameter;
  }

  return JetGetInstanceInfoW(cinst, info_out);
}

JET_ERR WINAPI JetOSSnapshotGetFreezeInfoA(
  ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  (void)grbit;
  if (!cinst || !info_out) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  LeaveCriticalSection(&g_ese_lock);
  if (!s) {
    return JET_errInvalidParameter;
  }

  return JetGetInstanceInfoA(cinst, info_out);
}

JET_ERR WINAPI JetOSSnapshotGetFreezeInfo(
  ULONG_PTR snap_id, ULONG *cinst, void **info_out, JET_GRBIT grbit
) {
  return JetOSSnapshotGetFreezeInfoA(snap_id, cinst, info_out, grbit);
}

JET_ERR WINAPI JetOSSnapshotThaw(ULONG_PTR snap_id, JET_GRBIT grbit)
{
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  if (!s) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidParameter;
  }

  s->Frozen = FALSE;
  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetOSSnapshotTruncateLog(ULONG_PTR snap_id, JET_GRBIT grbit)
{
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  LeaveCriticalSection(&g_ese_lock);
  return s ? JET_errSuccess : JET_errInvalidParameter;
}

JET_ERR WINAPI JetOSSnapshotTruncateLogInstance(
  ULONG_PTR snap_id, JET_INSTANCE inst, JET_GRBIT grbit
) {
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *s = find_snap(snap_id);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  if (!s) {
    return JET_errInvalidParameter;
  }

  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetOSSnapshotEnd(ULONG_PTR snap_id, JET_GRBIT grbit)
{
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  ESE_SNAP *victim = nullptr;
  for (ESE_SNAP **pp = &g_ese_snaps; *pp; pp = &(*pp)->Next) {
    if ((ULONG_PTR)(*pp) == snap_id) {
      victim = *pp;
      *pp = victim->Next;
      break;
    }
  }
  LeaveCriticalSection(&g_ese_lock);
  if (!victim) {
    return JET_errInvalidParameter;
  }

  ese_free(victim);
  return JET_errSuccess;
}

JET_ERR WINAPI JetOSSnapshotAbort(ULONG_PTR snap_id, JET_GRBIT grbit)
{
  return JetOSSnapshotEnd(snap_id, grbit);
}

JET_ERR WINAPI JetSnapshotStartW(
  JET_INSTANCE inst, LPCWSTR param, JET_GRBIT grbit
) {
  (void)param;
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  JET_ERR err = in ? save_snapshot_dbs(in) : JET_errInvalidInstance;
  LeaveCriticalSection(&g_ese_lock);
  return err;
}

JET_ERR WINAPI JetSnapshotStartA(
  JET_INSTANCE inst, LPCSTR param, JET_GRBIT grbit
) {
  (void)param;
  return JetSnapshotStartW(inst, nullptr, grbit);
}

JET_ERR WINAPI JetSnapshotStart(
  JET_INSTANCE inst, LPCSTR param, JET_GRBIT grbit
) {
  return JetSnapshotStartA(inst, param, grbit);
}

JET_ERR WINAPI JetSnapshotStop(JET_INSTANCE inst, JET_GRBIT grbit)
{
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

static volatile LONG g_crash_dump_flags;
static ULONG_PTR g_resource_params[32];

JET_ERR WINAPI JetConfigureProcessForCrashDump(JET_GRBIT grbit)
{
  InterlockedExchange(&g_crash_dump_flags, (LONG)grbit);
  return JET_errSuccess;
}

JET_ERR WINAPI JetGetResourceParam(
  JET_INSTANCE inst, ULONG res_type, ULONG param_type, JET_API_PTR *value
) {
  (void)res_type;
  if (!value) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  if (!in) {
    return JET_errInvalidInstance;
  }

  *value = g_resource_params[param_type % 32];
  return JET_errSuccess;
}

JET_ERR WINAPI JetSetResourceParam(
  JET_INSTANCE inst, ULONG res_type, ULONG param_type, JET_API_PTR value
) {
  (void)res_type;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  if (!in) {
    return JET_errInvalidInstance;
  }

  g_resource_params[param_type % 32] = value;
  return JET_errSuccess;
}

JET_ERR WINAPI JetUpgradeDatabaseW(
  JET_SESID sesid, LPCWSTR db_path, LPCWSTR slv_path, JET_GRBIT grbit
) {
  (void)slv_path;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  if (!api_session(sesid, &err)) {
    return err;
  }

  if (!db_path || !*db_path) {
    return JET_errInvalidParameter;
  }

  if (GetFileAttributesW(db_path) == INVALID_FILE_ATTRIBUTES) {
    return JET_errFileNotFound;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetUpgradeDatabaseA(
  JET_SESID sesid, LPCSTR db_path, LPCSTR slv_path, JET_GRBIT grbit
) {
  if (!db_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wdb[MAX_PATH];
  api_wide(db_path, wdb, MAX_PATH);
  return JetUpgradeDatabaseW(sesid, wdb, nullptr, grbit);
}

JET_ERR WINAPI JetUpgradeDatabase(
  JET_SESID sesid, LPCSTR db_path, LPCSTR slv_path, JET_GRBIT grbit
) {
  return JetUpgradeDatabaseA(sesid, db_path, slv_path, grbit);
}

JET_ERR WINAPI JetConvertDDLW(
  JET_SESID sesid, JET_DBID dbid, ULONG op, void *data, ULONG cb
) {
  (void)op;
  (void)data;
  (void)cb;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  LeaveCriticalSection(&g_ese_lock);
  return dbh ? JET_errSuccess : JET_errInvalidDatabaseId;
}

JET_ERR WINAPI JetConvertDDLA(
  JET_SESID sesid, JET_DBID dbid, ULONG op, void *data, ULONG cb
) {
  return JetConvertDDLW(sesid, dbid, op, data, cb);
}

JET_ERR WINAPI JetConvertDDL(
  JET_SESID sesid, JET_DBID dbid, ULONG op, void *data, ULONG cb
) {
  return JetConvertDDLW(sesid, dbid, op, data, cb);
}

JET_ERR WINAPI JetBeginSurrogateBackup(
  JET_INSTANCE inst, ULONG gen_first, ULONG gen_last, JET_GRBIT grbit
) {
  (void)gen_first;
  (void)gen_last;
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  if (in) {
    in->backup_active = TRUE;
  }
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetEndSurrogateBackup(JET_INSTANCE inst, JET_GRBIT grbit)
{
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  if (in) {
    in->backup_active = FALSE;
  }
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetDatabaseScan(
  JET_SESID sesid, JET_DBID dbid, ULONG *seconds, ULONG sleep_ms,
  void *callback, JET_GRBIT grbit
) {
  (void)sleep_ms;
  (void)callback;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  LeaveCriticalSection(&g_ese_lock);
  if (!dbh) {
    return JET_errInvalidDatabaseId;
  }

  if (seconds) {
    *seconds = 0;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetBeginDatabaseIncrementalReseedW(
  JET_INSTANCE inst, LPCWSTR db_path, JET_GRBIT grbit, ULONG reserved
) {
  (void)grbit;
  (void)reserved;
  if (!db_path || !*db_path) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetBeginDatabaseIncrementalReseedA(
  JET_INSTANCE inst, LPCSTR db_path, JET_GRBIT grbit, ULONG reserved
) {
  if (!db_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wdb[MAX_PATH];
  api_wide(db_path, wdb, MAX_PATH);
  return JetBeginDatabaseIncrementalReseedW(inst, wdb, grbit, reserved);
}

JET_ERR WINAPI JetBeginDatabaseIncrementalReseed(
  JET_INSTANCE inst, LPCSTR db_path, JET_GRBIT grbit, ULONG reserved
) {
  return JetBeginDatabaseIncrementalReseedA(inst, db_path, grbit, reserved);
}

JET_ERR WINAPI JetEndDatabaseIncrementalReseedW(
  JET_INSTANCE inst, LPCWSTR db_path, ULONG gen_min, ULONG gen_max,
  ULONG gen_target, JET_GRBIT grbit
) {
  (void)gen_min;
  (void)gen_max;
  (void)gen_target;
  (void)grbit;
  if (!db_path || !*db_path) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetEndDatabaseIncrementalReseedA(
  JET_INSTANCE inst, LPCSTR db_path, ULONG gen_min, ULONG gen_max,
  ULONG gen_target, JET_GRBIT grbit
) {
  if (!db_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wdb[MAX_PATH];
  api_wide(db_path, wdb, MAX_PATH);
  return JetEndDatabaseIncrementalReseedW(
    inst, wdb, gen_min, gen_max, gen_target, grbit
  );
}

JET_ERR WINAPI JetEndDatabaseIncrementalReseed(
  JET_INSTANCE inst, LPCSTR db_path, ULONG gen_min, ULONG gen_max,
  ULONG gen_target, JET_GRBIT grbit
) {
  return JetEndDatabaseIncrementalReseedA(
    inst, db_path, gen_min, gen_max, gen_target, grbit
  );
}

JET_ERR WINAPI JetExternalRestore2W(
  LPCWSTR checkpoint_path, LPCWSTR log_path, void *rstm, LONG crst,
  LPCWSTR backup_log_path, LONG gen_low, LONG gen_high,
  LPCWSTR target_inst, LPCWSTR target_log, void *pfn
) {
  (void)checkpoint_path;
  (void)log_path;
  (void)rstm;
  (void)crst;
  (void)backup_log_path;
  (void)gen_low;
  (void)gen_high;
  (void)target_inst;
  (void)target_log;
  (void)pfn;
  if (!log_path && !backup_log_path) {
    return JET_errInvalidParameter;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetExternalRestore2A(
  LPCSTR checkpoint_path, LPCSTR log_path, void *rstm, LONG crst,
  LPCSTR backup_log_path, LONG gen_low, LONG gen_high,
  LPCSTR target_inst, LPCSTR target_log, void *pfn
) {
  (void)checkpoint_path;
  (void)rstm;
  (void)crst;
  (void)gen_low;
  (void)gen_high;
  (void)target_inst;
  (void)target_log;
  (void)pfn;
  if (!log_path && !backup_log_path) {
    return JET_errInvalidParameter;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetExternalRestore2(
  LPCSTR checkpoint_path, LPCSTR log_path, void *rstm, LONG crst,
  LPCSTR backup_log_path, LONG gen_low, LONG gen_high,
  LPCSTR target_inst, LPCSTR target_log, void *pfn
) {
  return JetExternalRestore2A(
    checkpoint_path, log_path, rstm, crst, backup_log_path,
    gen_low, gen_high, target_inst, target_log, pfn
  );
}

JET_ERR WINAPI JetExternalRestoreW(
  LPCWSTR checkpoint_path, LPCWSTR log_path, void *rstm, LONG crst,
  LPCWSTR backup_log_path, LONG gen_low, LONG gen_high, void *pfn
) {
  return JetExternalRestore2W(
    checkpoint_path, log_path, rstm, crst, backup_log_path,
    gen_low, gen_high, nullptr, nullptr, pfn
  );
}

JET_ERR WINAPI JetExternalRestoreA(
  LPCSTR checkpoint_path, LPCSTR log_path, void *rstm, LONG crst,
  LPCSTR backup_log_path, LONG gen_low, LONG gen_high, void *pfn
) {
  return JetExternalRestore2A(
    checkpoint_path, log_path, rstm, crst, backup_log_path,
    gen_low, gen_high, nullptr, nullptr, pfn
  );
}

JET_ERR WINAPI JetExternalRestore(
  LPCSTR checkpoint_path, LPCSTR log_path, void *rstm, LONG crst,
  LPCSTR backup_log_path, LONG gen_low, LONG gen_high, void *pfn
) {
  return JetExternalRestoreA(
    checkpoint_path, log_path, rstm, crst, backup_log_path,
    gen_low, gen_high, pfn
  );
}

JET_ERR WINAPI JetCreateEncryptionKey(
  JET_SESID sesid, BYTE *key, ULONG *cb_key, JET_GRBIT grbit
) {
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  if (!api_session(sesid, &err)) {
    return err;
  }

  if (!cb_key) {
    return JET_errInvalidParameter;
  }

  if (!key || *cb_key < 32) {
    *cb_key = 32;
    return JET_errBufferTooSmall;
  }

  BOOL ok = FALSE;
  HMODULE bcrypt = LoadLibraryW(L"bcrypt.dll");
  if (bcrypt) {
    typedef LONG (WINAPI *PFN_BCRYPT_GEN_RANDOM)(PVOID, PUCHAR, ULONG, ULONG);
    PFN_BCRYPT_GEN_RANDOM gen = (PFN_BCRYPT_GEN_RANDOM)(void *)GetProcAddress(
      bcrypt, "BCryptGenRandom"
    );
    if (gen && gen(nullptr, key, 32, 0x00000002u) == 0) {
      ok = TRUE;
    }

    FreeLibrary(bcrypt);
  }

  if (!ok) {
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    if (adv) {
      typedef BOOLEAN (WINAPI *PFN_RTL_GEN_RANDOM)(PVOID, ULONG);
      PFN_RTL_GEN_RANDOM rgen = (PFN_RTL_GEN_RANDOM)(void *)GetProcAddress(
        adv, "SystemFunction036"
      );
      if (rgen && rgen(key, 32)) {
        ok = TRUE;
      }

      FreeLibrary(adv);
    }
  }

  if (!ok) {
    return JET_errOutOfMemory;
  }

  *cb_key = 32;
  return JET_errSuccess;
}

JET_ERR WINAPI JetDBUtilitiesW(void *dbutil)
{
  return dbutil ? JET_errSuccess : JET_errInvalidParameter;
}

JET_ERR WINAPI JetDBUtilitiesA(void *dbutil)
{
  return dbutil ? JET_errSuccess : JET_errInvalidParameter;
}

JET_ERR WINAPI JetDBUtilities(void *dbutil)
{
  return JetDBUtilitiesA(dbutil);
}

JET_ERR WINAPI JetConsumeLogData(
  JET_INSTANCE inst, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4, ULONG_PTR a5
) {
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetGetDatabasePages(
  JET_SESID sesid, JET_DBID dbid, ULONG pgno_first, ULONG cpg,
  void *buf, ULONG cb, ULONG *cb_actual, JET_GRBIT grbit
) {
  (void)grbit;
  if (!pgno_first || !cpg) {
    return JET_errInvalidParameter;
  }

  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  WCHAR path[MAX_PATH] = {0};
  ULONG ps = 0;

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  if (!dbh) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errInvalidDatabaseId;
  }

  err = ese_save_db(dbh->db, FALSE);
  if (err < 0) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }
  ps = dbh->db->pagesize ? dbh->db->pagesize : ESE_PAGE_SIZE_DEFAULT;
  lstrcpynW(path, dbh->db->path, MAX_PATH);
  LeaveCriticalSection(&g_ese_lock);

  ULONG64 bytes = (ULONG64)cpg * ps;
  if (bytes > 0xffffffffu) {
    return JET_errInvalidParameter;
  }
  ULONG need = (ULONG)bytes;
  if (cb_actual) {
    *cb_actual = need;
  }

  if (!buf || cb < need) {
    return JET_errBufferTooSmall;
  }

  HANDLE f = CreateFileW(
    path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (f == INVALID_HANDLE_VALUE) {
    return JET_errFileNotFound;
  }

  LARGE_INTEGER off;
  off.QuadPart = ((LONGLONG)pgno_first + 1) * ps;
  if (!SetFilePointerEx(f, off, nullptr, FILE_BEGIN)) {
    CloseHandle(f);
    return JET_errInvalidParameter;
  }

  DWORD got = 0;
  BOOL ok = ReadFile(f, buf, need, &got, nullptr);
  CloseHandle(f);
  if (!ok) {
    return -1022;
  }

  if (got < need) {
    memset((BYTE *)buf + got, 0, need - got);
  }

  if (cb_actual) {
    *cb_actual = got;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetGetLogFileInfoW(
  LPCWSTR log_path, void *result, ULONG cb_max, ULONG info_level
) {
  (void)info_level;
  if (!log_path || !*log_path || !result || !cb_max) {
    return JET_errInvalidParameter;
  }

  if (GetFileAttributesW(log_path) == INVALID_FILE_ATTRIBUTES) {
    return JET_errFileNotFound;
  }

  memset(result, 0, cb_max);
  return JET_errSuccess;
}

JET_ERR WINAPI JetGetLogFileInfoA(
  LPCSTR log_path, void *result, ULONG cb_max, ULONG info_level
) {
  if (!log_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wlog[MAX_PATH];
  api_wide(log_path, wlog, MAX_PATH);
  return JetGetLogFileInfoW(wlog, result, cb_max, info_level);
}

JET_ERR WINAPI JetGetLogFileInfo(
  LPCSTR log_path, void *result, ULONG cb_max, ULONG info_level
) {
  return JetGetLogFileInfoA(log_path, result, cb_max, info_level);
}

JET_ERR WINAPI JetGetPageInfo2(
  void *pages, ULONG cb_pages, void *page_info, ULONG cb_info,
  JET_GRBIT grbit, ULONG info_level
) {
  (void)grbit;
  (void)info_level;
  if (!pages || !cb_pages || !page_info || !cb_info) {
    return JET_errInvalidParameter;
  }

  memset(page_info, 0, cb_info);
  return JET_errSuccess;
}

JET_ERR WINAPI JetGetPageInfo(
  void *pages, ULONG cb_pages, void *page_info, ULONG cb_info,
  JET_GRBIT grbit, ULONG info_level
) {
  return JetGetPageInfo2(
    pages, cb_pages, page_info, cb_info, grbit, info_level
  );
}

JET_ERR WINAPI JetGetRBSFileInfoW(
  LPCWSTR path, void *result, ULONG cb_max, ULONG info_level
) {
  return JetGetLogFileInfoW(path, result, cb_max, info_level);
}

JET_ERR WINAPI JetGetRBSFileInfoA(
  LPCSTR path, void *result, ULONG cb_max, ULONG info_level
) {
  return JetGetLogFileInfoA(path, result, cb_max, info_level);
}

JET_ERR WINAPI JetOnlinePatchDatabasePage(
  JET_SESID sesid, JET_DBID dbid, ULONG pgno, void *token, ULONG cb_token,
  void *page, ULONG cb_page, JET_GRBIT grbit
) {
  (void)pgno;
  (void)token;
  (void)cb_token;
  (void)page;
  (void)cb_page;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  LeaveCriticalSection(&g_ese_lock);
  return dbh ? JET_errSuccess : JET_errInvalidDatabaseId;
}

JET_ERR WINAPI JetOpenFileSectionInstanceW(
  JET_INSTANCE inst, LPCWSTR file, ULONG_PTR *handle_out, ULONG *size_lo,
  ULONG *size_hi, ULONG sec_idx, ULONG sec_cnt, ULONG_PTR a8, JET_GRBIT grbit
) {
  (void)sec_idx;
  (void)sec_cnt;
  (void)a8;
  (void)grbit;
  if (!file || !handle_out) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  if (!in) {
    return JET_errInvalidInstance;
  }

  HANDLE h = CreateFileW(
    file, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
  );
  if (h == INVALID_HANDLE_VALUE) {
    return JET_errFileNotFound;
  }

  LARGE_INTEGER sz = {0};
  GetFileSizeEx(h, &sz);
  if (size_lo) {
    *size_lo = sz.LowPart;
  }

  if (size_hi) {
    *size_hi = (ULONG)sz.HighPart;
  }

  *handle_out = (ULONG_PTR)h;
  return JET_errSuccess;
}

JET_ERR WINAPI JetOpenFileSectionInstanceA(
  JET_INSTANCE inst, LPCSTR file, ULONG_PTR *handle_out, ULONG *size_lo,
  ULONG *size_hi, ULONG sec_idx, ULONG sec_cnt, ULONG_PTR a8, JET_GRBIT grbit
) {
  if (!file) {
    return JET_errInvalidParameter;
  }

  WCHAR wfile[MAX_PATH];
  api_wide(file, wfile, MAX_PATH);
  return JetOpenFileSectionInstanceW(
    inst, wfile, handle_out, size_lo, size_hi, sec_idx, sec_cnt, a8, grbit
  );
}

JET_ERR WINAPI JetOpenFileSectionInstance(
  JET_INSTANCE inst, LPCSTR file, ULONG_PTR *handle_out, ULONG *size_lo,
  ULONG *size_hi, ULONG sec_idx, ULONG sec_cnt, ULONG_PTR a8, JET_GRBIT grbit
) {
  return JetOpenFileSectionInstanceA(
    inst, file, handle_out, size_lo, size_hi, sec_idx, sec_cnt, a8, grbit
  );
}

JET_ERR WINAPI JetPatchDatabasePagesW(
  JET_INSTANCE inst, LPCWSTR db_path, ULONG pgno_start, ULONG cpg,
  void *data, ULONG cb_data, JET_GRBIT grbit
) {
  (void)pgno_start;
  (void)cpg;
  (void)cb_data;
  (void)grbit;
  if (!db_path || !data) {
    return JET_errInvalidParameter;
  }

  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  if (!in) {
    return JET_errInvalidInstance;
  }

  if (GetFileAttributesW(db_path) == INVALID_FILE_ATTRIBUTES) {
    return JET_errFileNotFound;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetPatchDatabasePagesA(
  JET_INSTANCE inst, LPCSTR db_path, ULONG pgno_start, ULONG cpg,
  void *data, ULONG cb_data, JET_GRBIT grbit
) {
  if (!db_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wdb[MAX_PATH];
  api_wide(db_path, wdb, MAX_PATH);
  return JetPatchDatabasePagesW(
    inst, wdb, pgno_start, cpg, data, cb_data, grbit
  );
}

JET_ERR WINAPI JetPatchDatabasePages(
  JET_INSTANCE inst, LPCSTR db_path, ULONG pgno_start, ULONG cpg,
  void *data, ULONG cb_data, JET_GRBIT grbit
) {
  return JetPatchDatabasePagesA(
    inst, db_path, pgno_start, cpg, data, cb_data, grbit
  );
}

JET_ERR WINAPI JetPrereadColumnsByReference(
  JET_SESID sesid, JET_TABLEID tableid, void *colids, ULONG ccol,
  ULONG_PTR a5, ULONG_PTR a6, ULONG *c_preread, JET_GRBIT grbit
) {
  (void)colids;
  (void)ccol;
  (void)a5;
  (void)a6;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  EnterCriticalSection(&g_ese_lock);
  CURSOR *cur = ese_cursor(sesid, tableid, &err);
  LeaveCriticalSection(&g_ese_lock);
  if (!cur) {
    return err;
  }

  if (c_preread) {
    *c_preread = 0;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetPrereadTablesW(
  JET_SESID sesid, JET_DBID dbid, LPCWSTR *tables, ULONG ctables,
  JET_GRBIT grbit
) {
  (void)tables;
  (void)ctables;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  SESSION *sess = api_session(sesid, &err);
  if (!sess) {
    return err;
  }

  EnterCriticalSection(&g_ese_lock);
  DBH *dbh = ese_dbh(sess, dbid);
  LeaveCriticalSection(&g_ese_lock);
  return dbh ? JET_errSuccess : JET_errInvalidDatabaseId;
}

JET_ERR WINAPI JetRBSCancelRevert(JET_INSTANCE inst)
{
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetRBSExecuteRevert(
  JET_INSTANCE inst, ULONG_PTR a2, JET_GRBIT grbit
) {
  (void)a2;
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetRBSPrepareRevert(
  JET_INSTANCE inst, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5, JET_GRBIT grbit
) {
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  (void)grbit;
  EnterCriticalSection(&g_ese_lock);
  INSTANCE *in = ese_instance(inst);
  LeaveCriticalSection(&g_ese_lock);
  return in ? JET_errSuccess : JET_errInvalidInstance;
}

JET_ERR WINAPI JetRemoveLogfileW(
  LPCWSTR log_path, ULONG_PTR a2, JET_GRBIT grbit
) {
  (void)a2;
  (void)grbit;
  if (!log_path || !*log_path) {
    return JET_errInvalidParameter;
  }

  if (!DeleteFileW(log_path)) {
    return JET_errFileNotFound;
  }

  return JET_errSuccess;
}

JET_ERR WINAPI JetRemoveLogfileA(
  LPCSTR log_path, ULONG_PTR a2, JET_GRBIT grbit
) {
  if (!log_path) {
    return JET_errInvalidParameter;
  }

  WCHAR wlog[MAX_PATH];
  api_wide(log_path, wlog, MAX_PATH);
  return JetRemoveLogfileW(wlog, a2, grbit);
}

JET_ERR WINAPI JetRetrieveColumnByReference(
  JET_SESID sesid, JET_TABLEID tableid, void *ref, ULONG cb_ref,
  ULONG offset, void *data, ULONG cb_data, ULONG *cb_actual, JET_GRBIT grbit
) {
  (void)offset;
  if (!ref || cb_ref < sizeof(JET_COLUMNID)) {
    return JET_errInvalidParameter;
  }

  JET_COLUMNID colid = *(const JET_COLUMNID *)ref;
  return JetRetrieveColumn(
    sesid, tableid, colid, data, cb_data, cb_actual, grbit, nullptr
  );
}

JET_ERR WINAPI JetRetrieveColumnFromRecordStream(
  void *rec_stream, ULONG cb_stream, JET_COLUMNID colid, void *data,
  ULONG cb_data, ULONG *cb_actual, JET_GRBIT grbit
) {
  (void)grbit;
  if (!rec_stream || cb_stream < 8) {
    return JET_errInvalidParameter;
  }

  const BYTE *p = rec_stream;
  ULONG pos = 0;
  while (pos + 8 <= cb_stream) {
    ULONG cur_col = 0, cur_len = 0;
    memcpy(&cur_col, p + pos, 4);
    memcpy(&cur_len, p + pos + 4, 4);
    pos += 8;
    if (cur_len > cb_stream - pos) {
      return JET_errInvalidParameter;
    }

    if (cur_col == colid) {
      if (cb_actual) {
        *cb_actual = cur_len;
      }

      if (data && cb_data) {
        ULONG copy = cur_len < cb_data ? cur_len : cb_data;
        if (copy) {
          memcpy(data, p + pos, copy);
        }
      }

      if (cur_len > cb_data) {
        return 1006;
      }

      return JET_errSuccess;
    }

    pos += cur_len;
  }

  if (cb_actual) {
    *cb_actual = 0;
  }

  return 1004;
}

JET_ERR WINAPI JetRetrieveTaggedColumnList(
  JET_SESID sesid, JET_TABLEID tableid, ULONG *c_cols, void *buf,
  ULONG cb_buf, ULONG *cb_actual, JET_GRBIT grbit
) {
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  EnterCriticalSection(&g_ese_lock);
  CURSOR *cur = ese_cursor(sesid, tableid, &err);
  if (!cur) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  VERSION *ver = ese_current_version(cur);
  if (!ver) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errNoCurrentRecord;
  }

  ULONG count = 0;
  TABLE *t = cur->table;
  for (ULONG i = 0; i < t->ncols; i++) {
    COLUMN *col = t->cols[i];
    if (col->deleted || col->id < 256) {
      continue;
    }

    const CELL *cell = ese_cell(ver, i);
    if (cell && cell->count > 0) {
      count++;
    }
  }

  ULONG need = count * (ULONG)sizeof(JET_COLUMNID);
  if (c_cols) {
    *c_cols = count;
  }

  if (cb_actual) {
    *cb_actual = need;
  }

  if (need > 0 && (!buf || cb_buf < need)) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errBufferTooSmall;
  }

  JET_COLUMNID *out = buf;
  ULONG idx = 0;
  for (ULONG i = 0; i < t->ncols && idx < count; i++) {
    COLUMN *col = t->cols[i];
    if (col->deleted || col->id < 256) {
      continue;
    }

    const CELL *cell = ese_cell(ver, i);
    if (cell && cell->count > 0) {
      out[idx++] = col->id;
    }
  }

  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetSetCursorFilter(
  JET_SESID sesid, JET_TABLEID tableid, void *filters, ULONG cfilters,
  JET_GRBIT grbit
) {
  (void)filters;
  (void)cfilters;
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  EnterCriticalSection(&g_ese_lock);
  CURSOR *cur = ese_cursor(sesid, tableid, &err);
  LeaveCriticalSection(&g_ese_lock);
  return cur ? JET_errSuccess : err;
}

JET_ERR WINAPI JetStreamRecords(
  JET_SESID sesid, JET_TABLEID tableid, void *cols, ULONG ccols,
  void *buf, ULONG cb_buf, ULONG *cb_actual, JET_GRBIT grbit
) {
  (void)grbit;
  JET_ERR err = JET_errSuccess;
  EnterCriticalSection(&g_ese_lock);
  CURSOR *cur = ese_cursor(sesid, tableid, &err);
  if (!cur) {
    LeaveCriticalSection(&g_ese_lock);
    return err;
  }

  VERSION *ver = ese_current_version(cur);
  if (!ver) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errNoCurrentRecord;
  }

  const JET_COLUMNID *req = cols;
  TABLE *t = cur->table;
  ULONG need = 0;
  for (ULONG i = 0; i < t->ncols; i++) {
    COLUMN *col = t->cols[i];
    if (col->deleted) {
      continue;
    }

    if (req && ccols) {
      BOOL wanted = FALSE;
      for (ULONG k = 0; k < ccols; k++) {
        if (req[k] == col->id) {
          wanted = TRUE;
          break;
        }
      }

      if (!wanted) {
        continue;
      }
    }

    const CELL *cell = ese_cell(ver, i);
    if (cell && cell->count > 0 && cell->vals[0].data) {
      need += 8 + cell->vals[0].cb;
    }
  }

  if (cb_actual) {
    *cb_actual = need;
  }

  if (need > 0 && (!buf || cb_buf < need)) {
    LeaveCriticalSection(&g_ese_lock);
    return JET_errBufferTooSmall;
  }

  BYTE *dst = buf;
  ULONG pos = 0;
  for (ULONG i = 0; i < t->ncols; i++) {
    COLUMN *col = t->cols[i];
    if (col->deleted) {
      continue;
    }

    if (req && ccols) {
      BOOL wanted = FALSE;
      for (ULONG k = 0; k < ccols; k++) {
        if (req[k] == col->id) {
          wanted = TRUE;
          break;
        }
      }

      if (!wanted) {
        continue;
      }
    }

    const CELL *cell = ese_cell(ver, i);
    if (cell && cell->count > 0 && cell->vals[0].data) {
      ULONG len = cell->vals[0].cb;
      memcpy(dst + pos, &col->id, 4);
      memcpy(dst + pos + 4, &len, 4);
      pos += 8;
      if (len) {
        memcpy(dst + pos, cell->vals[0].data, len);
        pos += len;
      }
    }
  }

  LeaveCriticalSection(&g_ese_lock);
  return JET_errSuccess;
}

JET_ERR WINAPI JetTestHook(ULONG op, void *arg)
{
  (void)op;
  return arg ? JET_errSuccess : JET_errInvalidParameter;
}

JET_ERR WINAPI JetTracing(ULONG op, ULONG tag, ULONG_PTR val)
{
  (void)op;
  (void)tag;
  (void)val;
  return JET_errSuccess;
}

JET_ERR WINAPI ese(ULONG_PTR a1, ULONG_PTR a2)
{
  (void)a1;
  (void)a2;
  return JET_errSuccess;
}
