#include "../../guest/esent/jet.h"
#define DECL(ret,name,args) __declspec(dllimport) ret WINAPI name args
DECL(JET_ERR,JetCreateInstanceW,(JET_INSTANCE*,LPCWSTR));DECL(JET_ERR,JetInit,(JET_INSTANCE*));DECL(JET_ERR,JetBeginSessionW,(JET_INSTANCE,JET_SESID*,LPCWSTR,LPCWSTR));
DECL(JET_ERR,JetCreateDatabaseW,(JET_SESID,LPCWSTR,LPCWSTR,JET_DBID*,JET_GRBIT));DECL(JET_ERR,JetCreateTableW,(JET_SESID,JET_DBID,LPCWSTR,ULONG,ULONG,JET_TABLEID*));
DECL(JET_ERR,JetAddColumnW,(JET_SESID,JET_TABLEID,LPCWSTR,const JET_COLUMNDEF*,const void*,ULONG,JET_COLUMNID*));
DECL(JET_ERR,JetPrepareUpdate,(JET_SESID,JET_TABLEID,ULONG));DECL(JET_ERR,JetUpdate,(JET_SESID,JET_TABLEID,void*,ULONG,ULONG*));
DECL(JET_ERR,JetRetrieveColumn,(JET_SESID,JET_TABLEID,JET_COLUMNID,void*,ULONG,ULONG*,JET_GRBIT,void*));DECL(JET_ERR,JetBeginTransaction,(JET_SESID));DECL(JET_ERR,JetCommitTransaction,(JET_SESID,JET_GRBIT));
DECL(JET_ERR,JetMove,(JET_SESID,JET_TABLEID,LONG,JET_GRBIT));DECL(JET_ERR,JetCloseTable,(JET_SESID,JET_TABLEID));DECL(JET_ERR,JetCloseDatabase,(JET_SESID,JET_DBID,JET_GRBIT));DECL(JET_ERR,JetEndSession,(JET_SESID,JET_GRBIT));DECL(JET_ERR,JetTerm,(JET_INSTANCE));
DECL(JET_ERR,JetOpenDatabaseW,(JET_SESID,LPCWSTR,LPCWSTR,JET_DBID*,JET_GRBIT));DECL(JET_ERR,JetAttachDatabaseW,(JET_SESID,LPCWSTR,JET_GRBIT));DECL(JET_ERR,JetOpenTableW,(JET_SESID,JET_DBID,LPCWSTR,const void*,ULONG,JET_GRBIT,JET_TABLEID*));
DECL(JET_ERR,JetRollback,(JET_SESID,JET_GRBIT));
DECL(JET_ERR,JetDelete,(JET_SESID,JET_TABLEID));
DECL(JET_ERR,JetDetachDatabaseW,(JET_SESID,LPCWSTR));
static unsigned failures;
static void check(BOOL ok,const char *s){DWORD w;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,lstrlenA(s),&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}

static BOOL last_id(JET_SESID ses, JET_TABLEID table, JET_COLUMNID col, ULONGLONG expected)
{
    ULONGLONG id = 0;
    ULONG got = 0;
    return JetMove(ses, table, JET_MoveLast, 0) == 0 &&
           JetRetrieveColumn(ses, table, col, &id, sizeof(id), &got, 0, 0) == 0 && got == sizeof(id) && id == expected;
}

static void persistence_errors(JET_INSTANCE inst, JET_SESID ses, LPCWSTR path, JET_DBID original,
                               JET_TABLEID table, JET_COLUMNID col)
{
    WCHAR second[MAX_PATH], dir[MAX_PATH], moved[MAX_PATH], copy[MAX_PATH];
    lstrcatW(lstrcpyW(dir, path), L".sub");
    lstrcatW(lstrcpyW(moved, dir), L".moved");
    lstrcatW(lstrcpyW(second, dir), L"\\second");
    lstrcatW(lstrcpyW(copy, path), L".copy");
    JET_DBID other = 0, db = 0;
    JET_TABLEID created = 0, reopened = 0;
    if (GetFileAttributesW(second) != INVALID_FILE_ATTRIBUTES || GetFileAttributesW(copy) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(dir) != INVALID_FILE_ATTRIBUTES || GetFileAttributesW(moved) != INVALID_FILE_ATTRIBUTES) {
        check(FALSE, "persistence test paths available");
        return;
    }
    check(CreateDirectoryW(dir, 0) && JetCreateDatabaseW(ses, second, 0, &other, 0) == 0 && MoveFileW(dir, moved),
          "block the second database temporary file");
    check(JetBeginTransaction(ses) == 0 && last_id(ses, table, col, 3) && JetDelete(ses, table) == 0 &&
          JetCreateTableW(ses, other, L"pending", 1, 100, &created) == 0 && JetCloseTable(ses, created) == 0,
          "modify two databases");
    check(JetCommitTransaction(ses, 0) == JET_errFileAccessDenied, "commit reports temporary file failure");
    check(CopyFileW(path, copy, TRUE), "capture first database before rollback");
    check(JetRollback(ses, 0) == 0 && last_id(ses, table, col, 3), "failed commit retains undo");
    check(JetCreateTableW(ses, other, L"pending", 1, 100, &created) == JET_errFileAccessDenied &&
          JetCommitTransaction(ses, 0) == JET_errNotInTransaction, "implicit create reports failure and rolls back");
    check(JetAttachDatabaseW(ses, copy, 0) == 0 && JetOpenDatabaseW(ses, copy, 0, &db, 0) == 0 &&
          JetOpenTableW(ses, db, L"values", 0, 0, 0, &reopened) == 0 && last_id(ses, reopened, col, 3),
          "failed commit restored first database on disk");
    JetCloseDatabase(ses, db, 0);
    JetDetachDatabaseW(ses, copy);
    DeleteFileW(copy);
    check(MoveFileW(moved, dir), "restore second database directory");
    JetCloseDatabase(ses, other, 0);
    JetDetachDatabaseW(ses, second);
    check(DeleteFileW(second) && RemoveDirectoryW(dir), "clean second database directory");

    check(JetBeginTransaction(ses) == 0 && JetDelete(ses, table) == 0, "delete for commit retry");
    check(MoveFileW(path, copy) && CreateDirectoryW(path, 0), "block replacement of database file");
    check(JetCommitTransaction(ses, 0) == JET_errDiskIO, "commit reports replacement failure");
    check(RemoveDirectoryW(path) && MoveFileW(copy, path) && JetCommitTransaction(ses, 0) == 0,
          "retry the same transaction");
    check(JetBeginTransaction(ses) == 0 && last_id(ses, table, col, 2) && JetDelete(ses, table) == 0 &&
          JetCommitTransaction(ses, JET_bitCommitLazyFlush) == 0, "lazy delete before detach");
    GetTempPathW(MAX_PATH, dir);
    lstrcatW(dir, L"batch8-esent");
    lstrcatW(lstrcpyW(moved, dir), L".moved");
    check(MoveFileW(dir, moved), "block detach temporary file");
    check(JetTerm(inst) == JET_errFileAccessDenied && last_id(ses, table, col, 1),
          "failed termination keeps the instance and dirty data");
    JetCloseTable(ses, table);
    JetCloseDatabase(ses, original, 0);
    check(JetDetachDatabaseW(ses, path) == JET_errFileAccessDenied, "detach reports save failure");
    check(JetOpenDatabaseW(ses, path, 0, &db, 0) == 0 &&
          JetOpenTableW(ses, db, L"values", 0, 0, 0, &table) == 0 && last_id(ses, table, col, 1),
          "failed detach keeps dirty database attached");
    JetCloseDatabase(ses, db, 0);
    check(MoveFileW(moved, dir) && JetDetachDatabaseW(ses, path) == 0, "retry detach");
}

void mainCRTStartup(void){
 WCHAR path[MAX_PATH];GetTempPathW(MAX_PATH,path);lstrcatW(path,L"batch8-esent");
 if(!CreateDirectoryW(path,0)){check(FALSE,"private test directory");ExitProcess(1);}
 WCHAR root[MAX_PATH];lstrcpyW(root,path);lstrcatW(path,L"\\batch8-autoinc.edb");
 JET_INSTANCE inst=0;JET_SESID ses=0;JET_DBID db=0;JET_TABLEID table=0;JET_COLUMNID col=0;
 check(JetCreateInstanceW(&inst,L"batch8")==0&&JetInit(&inst)==0&&JetBeginSessionW(inst,&ses,0,0)==0,"ESENT session");
 check(JetCreateDatabaseW(ses,path,0,&db,0)==0&&JetCreateTableW(ses,db,L"values",1,100,&table)==0,"database and table");
 JET_COLUMNDEF def={.cbStruct=sizeof(def),.coltyp=JET_coltypLongLong,.grbit=JET_bitColumnAutoincrement};
 JET_ERR err=JetAddColumnW(ses,table,L"id",&def,0,0,&col);check(err==0,"LongLong autoincrement column");
 if(err==0){
  check(JetBeginTransaction(ses)==0,"begin transaction");
  for(unsigned i=1;i<=3;i++){
   check(JetPrepareUpdate(ses,table,JET_prepInsert)==0,"prepare insert");ULONGLONG v=~0ull;ULONG got=0;
   err=JetRetrieveColumn(ses,table,col,&v,sizeof(v),&got,JET_bitRetrieveCopy,0);check(err==0&&got==8&&v==i,"autoincrement full 64-bit value");check(JetUpdate(ses,table,0,0,0)==0,"insert row");
  }
  check(JetCommitTransaction(ses,JET_bitCommitLazyFlush)==0,"lazy commit");
  check(JetCommitTransaction(ses,JET_bitWaitLastLevel0Commit)==0,"wait outside transaction persists lazy data");
  check(JetCommitTransaction(ses,JET_bitWaitAllLevel0Commit)==0,"wait all commits");
 }
 check(JetCommitTransaction(ses,0)==JET_errNotInTransaction,"ordinary zero-level commit rejected");
 if(err==0) persistence_errors(inst,ses,path,db,table,col);
 JetEndSession(ses,0);check(JetTerm(inst)==0,"retry termination");
 if(err==0){
  inst=0;check(JetCreateInstanceW(&inst,L"batch8-reopen")==0&&JetInit(&inst)==0&&JetBeginSessionW(inst,&ses,0,0)==0,"new instance");
  check(JetAttachDatabaseW(ses,path,0)==0&&JetOpenDatabaseW(ses,path,0,&db,0)==0&&JetOpenTableW(ses,db,L"values",0,0,0,&table)==0,"reopen persisted database");
  check(JetMove(ses,table,(LONG)JET_MoveFirst,0)==0,"first persisted row");ULONGLONG v=~0ull;ULONG got=0;check(JetRetrieveColumn(ses,table,col,&v,sizeof(v),&got,0,0)==0&&got==8&&v==1,"64-bit value survives reopen");
  check(last_id(ses,table,col,1),"retried saves survive reopen");
  JetCloseTable(ses,table);JetCloseDatabase(ses,db,0);JetEndSession(ses,0);JetTerm(inst);
 }
 check(DeleteFileW(path)&&RemoveDirectoryW(root),"no staging or rollback files left");check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
