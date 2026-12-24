#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

#define DBGHELP DECLSPEC_EXPORT

typedef unsigned int ULONG32;

#if defined(__x86_64__)
#define NATIVE_MACHINE IMAGE_FILE_MACHINE_AMD64
#elif defined(__i386__)
#define NATIVE_MACHINE IMAGE_FILE_MACHINE_I386
#else
#define NATIVE_MACHINE IMAGE_FILE_MACHINE_ARM64
#endif

#define SYMOPT_CASE_INSENSITIVE 0x00000001
#define SYMOPT_UNDNAME 0x00000002
#define SYMOPT_DEFERRED_LOADS 0x00000004
#define SYMOPT_LOAD_LINES 0x00000010
#define SYMOPT_LOAD_ANYTHING 0x00000040

#define UNDNAME_NAME_ONLY 0x1000

#define SYMFLAG_EXPORT 0x00000200
#define SYMFLAG_FUNCTION 0x00000800

#define SymTagNull 0
#define SymTagFunction 5
#define SymTagPublicSymbol 10
#define SymTagUDT 11
#define SymTagEnum 12
#define SymTagTypedef 17
#define SymTagBaseType 16

#define SymNone 0
#define SymCoff 1
#define SymCv 2
#define SymPdb 3
#define SymExport 4
#define SymDeferred 5

#define IMAGE_DEBUG_TYPE_CODEVIEW 2
#define IMAGE_DEBUG_TYPE_FPO 3
#define CV_SIGNATURE_RSDS 0x53445352
#define CV_SIGNATURE_NB10 0x3031424E

#define INLINE_FRAME_CONTEXT_INIT 0x00000000u
#define INLINE_FRAME_CONTEXT_IGNORE 0xFFFFFFFFu

#define SYM_INLINE_COMP_ERROR 0
#define SYM_INLINE_COMP_IDENTICAL 1
#define SYM_INLINE_COMP_STEPIN 2
#define SYM_INLINE_COMP_STEPOUT 3
#define SYM_INLINE_COMP_STEPOVER 4
#define SYM_INLINE_COMP_DIFFERENT 5

#define SSRVOPT_GUIDPTR 0x00000008
#define SSRVOPT_DWORD 0x00000002
#define SSRVOPT_DWORDPTR 0x00000004

#define SF_IMAGE 0
#define SF_DBG 1
#define SF_PDB 2

#define TI_GET_SYMTAG 0
#define TI_GET_SYMNAME 1
#define TI_GET_LENGTH 2
#define TI_GET_TYPE 3
#define TI_GET_TYPEID 4
#define TI_GET_BASETYPE 5
#define TI_GET_ARRAYINDEXTYPEID 6
#define TI_FINDCHILDREN 7
#define TI_GET_DATAKIND 8
#define TI_GET_ADDRESSOFFSET 9
#define TI_GET_OFFSET 10
#define TI_GET_VALUE 11
#define TI_GET_COUNT 12
#define TI_GET_CHILDRENCOUNT 13
#define TI_GET_BITPOSITION 14
#define TI_GET_VIRTUALBASECLASS 15
#define TI_GET_VIRTUALTABLESHAPEID 16
#define TI_GET_VIRTUALBASEPOINTEROFFSET 17
#define TI_GET_CLASSPARENTID 18
#define TI_GET_NESTED 19
#define TI_GET_SYMINDEX 20
#define TI_GET_LEXICALPARENT 21
#define TI_GET_ADDRESS 22
#define TI_GET_THISADJUST 23
#define TI_GET_UDTKIND 24
#define TI_IS_EQUIV_TO 25
#define TI_GET_CALLING_CONVENTION 26

typedef enum {
  AddrMode1616,
  AddrMode1632,
  AddrModeReal,
  AddrModeFlat,
} ADDRESS_MODE;

typedef struct _ADDRESS {
  DWORD Offset;
  WORD Segment;
  ADDRESS_MODE Mode;
} ADDRESS, *LPADDRESS;

typedef struct _ADDRESS64 {
  DWORD64 Offset;
  WORD Segment;
  ADDRESS_MODE Mode;
} ADDRESS64, *LPADDRESS64;

typedef struct _KDHELP {
  DWORD Thread;
  DWORD ThCallbackStack;
  DWORD NextCallback;
  DWORD FramePointer;
  DWORD KiCallUserMode;
  DWORD KeUserCallbackDispatcher;
  DWORD SystemRangeStart;
  DWORD ThCallbackBStore;
  DWORD KiUserExceptionDispatcher;
  DWORD StackBase;
  DWORD StackLimit;
  DWORD Reserved[5];
} KDHELP, *PKDHELP;

typedef struct _KDHELP64 {
  DWORD64 Thread;
  DWORD ThCallbackStack;
  DWORD ThCallbackBStore;
  DWORD NextCallback;
  DWORD FramePointer;
  DWORD64 KiCallUserMode;
  DWORD64 KeUserCallbackDispatcher;
  DWORD64 SystemRangeStart;
  DWORD64 KiUserExceptionDispatcher;
  DWORD64 StackBase;
  DWORD64 StackLimit;
  DWORD BuildVersion;
  DWORD RetpolineStubFunctionTableSize;
  DWORD64 RetpolineStubFunctionTable;
  DWORD RetpolineStubOffset;
  DWORD RetpolineStubSize;
  DWORD64 Reserved0[2];
} KDHELP64;

typedef struct _STACKFRAME {
  ADDRESS AddrPC;
  ADDRESS AddrReturn;
  ADDRESS AddrFrame;
  ADDRESS AddrStack;
  PVOID FuncTableEntry;
  DWORD Params[4];
  BOOL Far;
  BOOL Virtual;
  DWORD Reserved[3];
  KDHELP KdHelp;
  ADDRESS AddrBStore;
} STACKFRAME, *LPSTACKFRAME;

typedef struct _STACKFRAME64 {
  ADDRESS64 AddrPC;
  ADDRESS64 AddrReturn;
  ADDRESS64 AddrFrame;
  ADDRESS64 AddrStack;
  ADDRESS64 AddrBStore;
  PVOID FuncTableEntry;
  DWORD64 Params[4];
  BOOL Far;
  BOOL Virtual;
  DWORD64 Reserved[3];
  KDHELP64 KdHelp;
} STACKFRAME64, *LPSTACKFRAME64;

typedef struct _STACKFRAME_EX {
  ADDRESS64 AddrPC;
  ADDRESS64 AddrReturn;
  ADDRESS64 AddrFrame;
  ADDRESS64 AddrStack;
  ADDRESS64 AddrBStore;
  PVOID FuncTableEntry;
  DWORD64 Params[4];
  BOOL Far;
  BOOL Virtual;
  DWORD64 Reserved[3];
  KDHELP64 KdHelp;
  DWORD StackFrameSize;
  DWORD InlineFrameContext;
} STACKFRAME_EX, *LPSTACKFRAME_EX;

typedef struct _SYMBOL_INFO {
  ULONG SizeOfStruct;
  ULONG TypeIndex;
  ULONG64 Reserved[2];
  ULONG Index;
  ULONG Size;
  ULONG64 ModBase;
  ULONG Flags;
  ULONG64 Value;
  ULONG64 Address;
  ULONG Register;
  ULONG Scope;
  ULONG Tag;
  ULONG NameLen;
  ULONG MaxNameLen;
  CHAR Name[1];
} SYMBOL_INFO, *PSYMBOL_INFO;

typedef struct _SYMBOL_INFOW {
  ULONG SizeOfStruct;
  ULONG TypeIndex;
  ULONG64 Reserved[2];
  ULONG Index;
  ULONG Size;
  ULONG64 ModBase;
  ULONG Flags;
  ULONG64 Value;
  ULONG64 Address;
  ULONG Register;
  ULONG Scope;
  ULONG Tag;
  ULONG NameLen;
  ULONG MaxNameLen;
  WCHAR Name[1];
} SYMBOL_INFOW, *PSYMBOL_INFOW;

typedef struct _IMAGEHLP_LINE {
  DWORD SizeOfStruct;
  PVOID Key;
  DWORD LineNumber;
  PCHAR FileName;
  DWORD Address;
} IMAGEHLP_LINE, *PIMAGEHLP_LINE;

typedef struct _IMAGEHLP_LINE64 {
  DWORD SizeOfStruct;
  PVOID Key;
  DWORD LineNumber;
  PCHAR FileName;
  DWORD64 Address;
} IMAGEHLP_LINE64, *PIMAGEHLP_LINE64;

typedef struct _IMAGEHLP_LINEW64 {
  DWORD SizeOfStruct;
  PVOID Key;
  DWORD LineNumber;
  PWSTR FileName;
  DWORD64 Address;
} IMAGEHLP_LINEW64, *PIMAGEHLP_LINEW64;

typedef struct _IMAGEHLP_STACK_FRAME {
  ULONG64 InstructionOffset;
  ULONG64 ReturnOffset;
  ULONG64 FrameOffset;
  ULONG64 StackOffset;
  ULONG64 BackingStoreOffset;
  ULONG64 FuncTableEntry;
  ULONG64 Params[4];
  ULONG64 Reserved[5];
  BOOL Virtual;
  ULONG Reserved2;
} IMAGEHLP_STACK_FRAME, *PIMAGEHLP_STACK_FRAME;

typedef struct _API_VERSION {
  USHORT MajorVersion;
  USHORT MinorVersion;
  USHORT Revision;
  USHORT Reserved;
} API_VERSION, *LPAPI_VERSION;

typedef struct _IMAGE_RUNTIME_FUNCTION_ENTRY {
  DWORD BeginAddress;
  DWORD EndAddress;
  DWORD UnwindData;
} IMAGE_RUNTIME_FUNCTION_ENTRY, *PIMAGE_RUNTIME_FUNCTION_ENTRY;

typedef struct _FPO_DATA {
  DWORD ulOffStart;
  DWORD cbProcSize;
  DWORD cdwLocals;
  WORD cdwParams;
  WORD cbProlog : 8;
  WORD cbRegs : 3;
  WORD fHasSEH : 1;
  WORD fUseBP : 1;
  WORD reserved : 1;
  WORD cbFrame : 2;
} FPO_DATA, *PFPO_DATA;

typedef struct _IMAGE_DEBUG_DIRECTORY {
  DWORD Characteristics;
  DWORD TimeDateStamp;
  WORD MajorVersion;
  WORD MinorVersion;
  DWORD Type;
  DWORD SizeOfData;
  DWORD AddressOfRawData;
  DWORD PointerToRawData;
} IMAGE_DEBUG_DIRECTORY, *PIMAGE_DEBUG_DIRECTORY;

typedef struct _IMAGE_FUNCTION_ENTRY {
  DWORD StartingAddress;
  DWORD EndingAddress;
  DWORD EndOfPrologue;
} IMAGE_FUNCTION_ENTRY, *PIMAGE_FUNCTION_ENTRY;

typedef struct _IMAGE_COFF_SYMBOLS_HEADER {
  DWORD NumberOfSymbols;
  DWORD LvaToFirstSymbol;
  DWORD NumberOfLinenumbers;
  DWORD LvaToFirstLinenumber;
  DWORD RvaToFirstByteOfCode;
  DWORD RvaToLastByteOfCode;
  DWORD RvaToFirstByteOfData;
  DWORD RvaToLastByteOfData;
} IMAGE_COFF_SYMBOLS_HEADER, *PIMAGE_COFF_SYMBOLS_HEADER;

typedef struct _IMAGE_DEBUG_INFORMATION {
  LIST_ENTRY List;
  DWORD ReservedSize;
  PVOID ReservedMappedBase;
  USHORT ReservedMachine;
  USHORT ReservedCharacteristics;
  DWORD ReservedCheckSum;
  DWORD ImageBase;
  DWORD SizeOfImage;
  DWORD ReservedNumberOfSections;
  PIMAGE_SECTION_HEADER ReservedSections;
  DWORD ReservedExportedNamesSize;
  PSTR ReservedExportedNames;
  DWORD ReservedNumberOfFunctionTableEntries;
  PIMAGE_FUNCTION_ENTRY ReservedFunctionTableEntries;
  DWORD ReservedLowestFunctionStartingAddress;
  DWORD ReservedHighestFunctionEndingAddress;
  DWORD ReservedNumberOfFpoTableEntries;
  PFPO_DATA ReservedFpoTableEntries;
  DWORD SizeOfCoffSymbols;
  PIMAGE_COFF_SYMBOLS_HEADER CoffSymbols;
  DWORD ReservedSizeOfCodeViewSymbols;
  PVOID ReservedCodeViewSymbols;
  PSTR ImageFilePath;
  PSTR ImageFileName;
  PSTR ReservedDebugFilePath;
  DWORD ReservedTimeDateStamp;
  BOOL ReservedRomImage;
  PIMAGE_DEBUG_DIRECTORY ReservedDebugDirectory;
  DWORD ReservedNumberOfDebugDirectories;
  DWORD ReservedOriginalFunctionTableBaseAddress;
  DWORD Reserved[2];
} IMAGE_DEBUG_INFORMATION, *PIMAGE_DEBUG_INFORMATION;

typedef struct _IMAGEHLP_GET_TYPE_INFO_PARAMS {
  ULONG SizeOfStruct;
  ULONG Flags;
  ULONG NumIds;
  PULONG TypeIds;
  ULONG64 TagFilter;
  ULONG NumReqs;
  DWORD *ReqKinds;
  PULONG_PTR ReqOffsets;
  PULONG ReqSizes;
  ULONG_PTR ReqStride;
  ULONG_PTR BufferSize;
  PVOID Buffer;
  ULONG EntriesMatched;
  ULONG EntriesFilled;
  ULONG64 TagsFound;
  ULONG64 AllReqsValid;
  ULONG NumReqsValid;
  PULONG64 ReqsValid;
} IMAGEHLP_GET_TYPE_INFO_PARAMS, *PIMAGEHLP_GET_TYPE_INFO_PARAMS;

typedef struct _TI_FINDCHILDREN_PARAMS {
  ULONG Count;
  ULONG Start;
  ULONG ChildId[1];
} TI_FINDCHILDREN_PARAMS;

typedef struct CV_INFO_PDB70 {
  DWORD CvSignature;
  GUID Signature;
  DWORD Age;
  char PdbFileName[1];
} CV_INFO_PDB70;

typedef struct IMAGEHLP_MODULEW64 {
  DWORD SizeOfStruct;
  DWORD64 BaseOfImage;
  DWORD ImageSize;
  DWORD TimeDateStamp;
  DWORD CheckSum;
  DWORD NumSyms;
  DWORD SymType;
  WCHAR ModuleName[32];
  WCHAR ImageName[256];
  WCHAR LoadedImageName[256];
  WCHAR LoadedPdbName[256];
  DWORD CVSig;
  WCHAR CVData[MAX_PATH * 3];
  DWORD PdbSig;
  GUID PdbSig70;
  DWORD PdbAge;
  BOOL PdbUnmatched;
  BOOL DbgUnmatched;
  BOOL LineNumbers;
  BOOL GlobalSymbols;
  BOOL TypeInfo;
  BOOL SourceIndexed;
  BOOL Publics;
  DWORD MachineType;
  DWORD Reserved;
} IMAGEHLP_MODULEW64, *PIMAGEHLP_MODULEW64;

typedef struct IMAGEHLP_MODULE64 {
  DWORD SizeOfStruct;
  DWORD64 BaseOfImage;
  DWORD ImageSize;
  DWORD TimeDateStamp;
  DWORD CheckSum;
  DWORD NumSyms;
  DWORD SymType;
  CHAR ModuleName[32];
  CHAR ImageName[256];
  CHAR LoadedImageName[256];
  CHAR LoadedPdbName[256];
  DWORD CVSig;
  CHAR CVData[MAX_PATH * 3];
  DWORD PdbSig;
  GUID PdbSig70;
  DWORD PdbAge;
  BOOL PdbUnmatched;
  BOOL DbgUnmatched;
  BOOL LineNumbers;
  BOOL GlobalSymbols;
  BOOL TypeInfo;
  BOOL SourceIndexed;
  BOOL Publics;
  DWORD MachineType;
  DWORD Reserved;
} IMAGEHLP_MODULE64, *PIMAGEHLP_MODULE64;

typedef struct _IMAGEHLP_MODULE {
  DWORD SizeOfStruct;
  DWORD BaseOfImage;
  DWORD ImageSize;
  DWORD TimeDateStamp;
  DWORD CheckSum;
  DWORD NumSyms;
  DWORD SymType;
  CHAR ModuleName[32];
  CHAR ImageName[256];
  CHAR LoadedImageName[256];
} IMAGEHLP_MODULE, *PIMAGEHLP_MODULE;

typedef struct _IMAGEHLP_MODULEW {
  DWORD SizeOfStruct;
  DWORD BaseOfImage;
  DWORD ImageSize;
  DWORD TimeDateStamp;
  DWORD CheckSum;
  DWORD NumSyms;
  DWORD SymType;
  WCHAR ModuleName[32];
  WCHAR ImageName[256];
  WCHAR LoadedImageName[256];
} IMAGEHLP_MODULEW, *PIMAGEHLP_MODULEW;

typedef struct _IMAGEHLP_SYMBOL {
  DWORD SizeOfStruct;
  DWORD Address;
  DWORD Size;
  DWORD Flags;
  DWORD MaxNameLength;
  CHAR Name[1];
} IMAGEHLP_SYMBOL, *PIMAGEHLP_SYMBOL;

typedef struct _IMAGEHLP_SYMBOL64 {
  DWORD SizeOfStruct;
  DWORD64 Address;
  DWORD Size;
  DWORD Flags;
  DWORD MaxNameLength;
  CHAR Name[1];
} IMAGEHLP_SYMBOL64, *PIMAGEHLP_SYMBOL64;

typedef struct SYMSRV_INDEX_INFOW {
  DWORD sizeofstruct;
  WCHAR file[MAX_PATH + 1];
  BOOL stripped;
  DWORD timestamp;
  DWORD size;
  WCHAR dbgfile[MAX_PATH + 1];
  WCHAR pdbfile[MAX_PATH + 1];
  GUID guid;
  DWORD sig;
  DWORD age;
} SYMSRV_INDEX_INFOW;

typedef struct SYMSRV_INDEX_INFO {
  DWORD sizeofstruct;
  CHAR file[MAX_PATH + 1];
  BOOL stripped;
  DWORD timestamp;
  DWORD size;
  CHAR dbgfile[MAX_PATH + 1];
  CHAR pdbfile[MAX_PATH + 1];
  GUID guid;
  DWORD sig;
  DWORD age;
} SYMSRV_INDEX_INFO;

typedef PVOID RANGEMAP_HANDLE;

typedef BOOL(WINAPI *PREAD_PROCESS_MEMORY_ROUTINE)(
    HANDLE, DWORD, PVOID, DWORD, LPDWORD);
typedef PVOID(WINAPI *PFUNCTION_TABLE_ACCESS_ROUTINE)(HANDLE, DWORD);
typedef DWORD(WINAPI *PGET_MODULE_BASE_ROUTINE)(HANDLE, DWORD);
typedef DWORD(WINAPI *PTRANSLATE_ADDRESS_ROUTINE)(HANDLE, HANDLE, LPADDRESS);

typedef BOOL(WINAPI *PREAD_PROCESS_MEMORY_ROUTINE64)(
    HANDLE, DWORD64, PVOID, DWORD, LPDWORD);
typedef PVOID(WINAPI *PFUNCTION_TABLE_ACCESS_ROUTINE64)(HANDLE, DWORD64);
typedef DWORD64(WINAPI *PGET_MODULE_BASE_ROUTINE64)(HANDLE, DWORD64);
typedef DWORD64(WINAPI *PTRANSLATE_ADDRESS_ROUTINE64)(
    HANDLE, HANDLE, LPADDRESS64);
typedef BOOL(WINAPI *PGET_TARGET_ATTRIBUTE_VALUE64)(
    HANDLE, DWORD, DWORD64, DWORD64 *);

typedef BOOL(CALLBACK *PSYM_ENUMMODULES_CALLBACK)(PCSTR, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMMODULES_CALLBACK64)(PCSTR, DWORD64, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMSYMBOLS_CALLBACK)(
    PCSTR, ULONG, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMSYMBOLS_CALLBACK64)(
    PCSTR, DWORD64, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMSYMBOLS_CALLBACKW)(
    PCWSTR, ULONG, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMSYMBOLS_CALLBACKW64)(
    PCWSTR, DWORD64, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMERATESYMBOLS_CALLBACK)(
    PSYMBOL_INFO, ULONG, PVOID);
typedef BOOL(CALLBACK *PSYM_ENUMERATESYMBOLS_CALLBACKW)(
    PSYMBOL_INFOW, ULONG, PVOID);

typedef BOOL(CALLBACK *PENUMLOADED_MODULES_CALLBACK)(
    PCSTR, ULONG, ULONG, PVOID);
typedef BOOL(CALLBACK *PENUMLOADED_MODULES_CALLBACK64)(
    PCSTR, DWORD64, ULONG, PVOID);
typedef BOOL(CALLBACK *PENUMLOADED_MODULES_CALLBACKW64)(
    PCWSTR, DWORD64, ULONG, PVOID);

typedef BOOL(CALLBACK *PSYMBOL_REGISTERED_CALLBACK)(
    HANDLE, ULONG, PVOID, PVOID);
typedef BOOL(CALLBACK *PSYMBOL_REGISTERED_CALLBACK64)(
    HANDLE, ULONG, ULONG64, ULONG64);
typedef PVOID(CALLBACK *PSYMBOL_FUNCENTRY_CALLBACK)(HANDLE, DWORD, PVOID);
typedef PVOID(CALLBACK *PSYMBOL_FUNCENTRY_CALLBACK64)(
    HANDLE, ULONG64, ULONG64);

typedef BOOL(CALLBACK *PFIND_DEBUG_FILE_CALLBACK)(HANDLE, PCSTR, PVOID);
typedef BOOL(CALLBACK *PFIND_EXE_FILE_CALLBACK)(HANDLE, PCSTR, PVOID);
typedef BOOL(CALLBACK *PFINDFILEINPATHCALLBACK)(PCSTR, PVOID);
typedef BOOL(CALLBACK *PFINDFILEINPATHCALLBACKW)(PCWSTR, PVOID);

#if defined(__x86_64__) || defined(__aarch64__)
NTSYSAPI PVOID NTAPI RtlVirtualUnwind(
    ULONG type, ULONG64 base, ULONG64 pc, PVOID function, PCONTEXT context,
    PVOID *handler_data, PULONG64 establisher, PVOID pointers);
#endif

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  return TRUE;
}

#if defined(__x86_64__) || defined(__aarch64__)
#pragma comment(linker, "/export:ImageNtHeader=imagehlp.ImageNtHeader")
#pragma comment(linker, "/export:ImageRvaToSection=imagehlp.ImageRvaToSection")
#pragma comment(linker, "/export:ImageRvaToVa=imagehlp.ImageRvaToVa")
#pragma comment(                                                              \
    linker,                                                                   \
    "/export:ImageDirectoryEntryToData=imagehlp.ImageDirectoryEntryToData")
#pragma comment(                                                              \
    linker,                                                                   \
    "/export:ImageDirectoryEntryToDataEx="                                    \
    "imagehlp.ImageDirectoryEntryToDataEx")
#endif

/* COM AddRef and Release helpers for DIA and service manager pointers. */
typedef ULONG(WINAPI *COM_ADDREF_FN)(PVOID);
typedef ULONG(WINAPI *COM_RELEASE_FN)(PVOID);

static void com_addref(PVOID obj)
{
  if (!obj) {
    return;
  }
  PVOID *vtbl = *(PVOID **)obj;
  if (vtbl && vtbl[1]) {
    ((COM_ADDREF_FN)vtbl[1])(obj);
  }
}

static void com_release(PVOID obj)
{
  if (!obj) {
    return;
  }
  PVOID *vtbl = *(PVOID **)obj;
  if (vtbl && vtbl[2]) {
    ((COM_RELEASE_FN)vtbl[2])(obj);
  }
}

static WCHAR ascii_lower_w(WCHAR ch)
{
  if (ch >= L'A' && ch <= L'Z') {
    return (WCHAR)(ch + (L'a' - L'A'));
  }
  return ch;
}

static char ascii_lower_a(char ch)
{
  if (ch >= 'A' && ch <= 'Z') {
    return (char)(ch + ('a' - 'A'));
  }
  return ch;
}

static BOOL match_glob_w(PCWSTR str, PCWSTR pat, BOOL case_sens)
{
  PCWSTR star_pat = nullptr;
  PCWSTR star_str = nullptr;

  while (*str) {
    if (*pat == L'*') {
      star_pat = pat++;
      star_str = str;
    }
    else if (*pat == L'?') {
      pat++;
      str++;
    }
    else if (*pat == L'#') {
      if (*str >= L'0' && *str <= L'9') {
        pat++;
        str++;
      }
      else if (star_pat) {
        pat = star_pat + 1;
        str = ++star_str;
      }
      else {
        return FALSE;
      }
    }
    else if (*pat == L'[') {
      PCWSTR p = pat + 1;
      BOOL invert = FALSE;
      BOOL matched = FALSE;
      WCHAR sc = case_sens ? *str : ascii_lower_w(*str);

      if (*p == L'!' || *p == L'^') {
        invert = TRUE;
        p++;
      }
      while (*p && *p != L']') {
        WCHAR lo = case_sens ? *p : ascii_lower_w(*p);
        if (p[1] == L'-' && p[2] && p[2] != L']') {
          WCHAR hi = case_sens ? p[2] : ascii_lower_w(p[2]);
          if (sc >= lo && sc <= hi) {
            matched = TRUE;
          }
          p += 3;
        }
        else {
          if (sc == lo) {
            matched = TRUE;
          }
          p++;
        }
      }
      if (*p == L']' && (matched != invert)) {
        pat = p + 1;
        str++;
      }
      else if (star_pat) {
        pat = star_pat + 1;
        str = ++star_str;
      }
      else {
        return FALSE;
      }
    }
    else {
      WCHAR sc = case_sens ? *str : ascii_lower_w(*str);
      WCHAR pc = case_sens ? *pat : ascii_lower_w(*pat);
      if (sc == pc) {
        pat++;
        str++;
      }
      else if (star_pat) {
        pat = star_pat + 1;
        str = ++star_str;
      }
      else {
        return FALSE;
      }
    }
  }

  while (*pat == L'*') {
    pat++;
  }
  return *pat == 0;
}

DBGHELP BOOL WINAPI SymMatchStringW(PCWSTR string, PCWSTR expression,
                                    BOOL fCase)
{
  if (!string || !expression) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return match_glob_w(string, expression, fCase);
}

DBGHELP BOOL WINAPI SymMatchStringA(PCSTR string, PCSTR expression, BOOL fCase)
{
  if (!string || !expression) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR w_str[1024];
  WCHAR w_exp[1024];
  if (!MultiByteToWideChar(CP_ACP, 0, string, -1, w_str,
                           RTL_NUMBER_OF(w_str)) ||
      !MultiByteToWideChar(CP_ACP, 0, expression, -1, w_exp,
                           RTL_NUMBER_OF(w_exp))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return match_glob_w(w_str, w_exp, fCase);
}

DBGHELP BOOL WINAPI SymMatchString(PCSTR string, PCSTR expression, BOOL fCase)
{
  return SymMatchStringA(string, expression, fCase);
}

DBGHELP BOOL WINAPI SymMatchFileNameW(PCWSTR file_name, PCWSTR match,
                                      PWSTR *file_name_stop,
                                      PWSTR *match_stop)
{
  if (!file_name || !match) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PCWSTR fp = file_name + wcslen(file_name);
  PCWSTR mp = match + wcslen(match);

  while (fp > file_name && mp > match) {
    WCHAR fc = ascii_lower_w(fp[-1]);
    WCHAR mc = ascii_lower_w(mp[-1]);
    if (fc == L'/') {
      fc = L'\\';
    }
    if (mc == L'/') {
      mc = L'\\';
    }
    if (fc != mc) {
      break;
    }
    fp--;
    mp--;
  }

  if (file_name_stop) {
    *file_name_stop = (PWSTR)fp;
  }
  if (match_stop) {
    *match_stop = (PWSTR)mp;
  }

  if (mp == match && (fp == file_name || fp[-1] == L'\\' || fp[-1] == L'/')) {
    return TRUE;
  }
  return FALSE;
}

DBGHELP BOOL WINAPI SymMatchFileName(PCSTR file_name, PCSTR match,
                                     PSTR *file_name_stop, PSTR *match_stop)
{
  if (!file_name || !match) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PCSTR fp = file_name + strlen(file_name);
  PCSTR mp = match + strlen(match);

  while (fp > file_name && mp > match) {
    char fc = ascii_lower_a(fp[-1]);
    char mc = ascii_lower_a(mp[-1]);
    if (fc == '/') {
      fc = '\\';
    }
    if (mc == '/') {
      mc = '\\';
    }
    if (fc != mc) {
      break;
    }
    fp--;
    mp--;
  }

  if (file_name_stop) {
    *file_name_stop = (PSTR)fp;
  }
  if (match_stop) {
    *match_stop = (PSTR)mp;
  }

  if (mp == match && (fp == file_name || fp[-1] == '\\' || fp[-1] == '/')) {
    return TRUE;
  }
  return FALSE;
}

/* PDB MSF 7.0 line, checksum, and srcsrv structures. */
typedef struct PDB_FILE {
  PWSTR PathW;
  PSTR PathA;
  BYTE Checksum[64];
  DWORD ChecksumSize;
  DWORD ChecksumType;
} PDB_FILE;

typedef struct PDB_LINE {
  DWORD64 Address;
  DWORD LineNumber;
  DWORD FileIndex;
} PDB_LINE;

typedef struct PDB_LINE_TABLE {
  PDB_FILE *Files;
  DWORD FileCount;
  DWORD FileCapacity;
  PDB_LINE *Entries;
  DWORD EntryCount;
  DWORD EntryCapacity;
  char *SrcSrv;
  DWORD SrcSrvSize;
} PDB_LINE_TABLE;

typedef struct MOD_ENTRY {
  struct MOD_ENTRY *Next;
  DWORD64 Base;
  DWORD Size;
  DWORD TimeDateStamp;
  DWORD CheckSum;
  WCHAR ModuleName[32];
  WCHAR ImageName[MAX_PATH];
  WCHAR LoadedImageName[MAX_PATH];
  WCHAR LoadedPdbName[MAX_PATH];
  PVOID DiaSession;
  PVOID DiaSource;
  BOOL PdbAttempted;
  PDB_LINE_TABLE *Lines;
} MOD_ENTRY;

typedef struct SESSION {
  struct SESSION *Next;
  HANDLE Process;
  WCHAR SearchPath[2048];
  PSYMBOL_REGISTERED_CALLBACK64 Callback64;
  PSYMBOL_REGISTERED_CALLBACK Callback32;
  ULONG64 CallbackContext;
  BOOL CallbackIs64;
  PSYMBOL_FUNCENTRY_CALLBACK64 FuncEntryCallback64;
  PSYMBOL_FUNCENTRY_CALLBACK FuncEntryCallback32;
  ULONG64 FuncEntryContext;
  BOOL FuncEntryIs64;
  IMAGEHLP_STACK_FRAME CurrentFrame;
  BOOL HasContext;
  DWORD64 ScopeBase;
  ULONG ScopeIndex;
  DWORD64 ScopeAddr;
  ULONG ScopeInlineContext;
  PVOID ServiceManager;
  MOD_ENTRY *Modules;
  IMAGE_RUNTIME_FUNCTION_ENTRY CachedRtFunc;
  FPO_DATA CachedFpoData;
} SESSION;

static SRWLOCK g_lock = SRWLOCK_INIT;
static SESSION *g_sessions = nullptr;
static DWORD g_options =
    SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES;
static BOOL g_ext_options[4] = {};
static DWORD g_sym_load_error = 0;
static API_VERSION g_api_version = {10, 0, 12, 0};
static API_VERSION g_app_version = {4, 0, 5, 0};
static PVOID g_parent_window = nullptr;
static PVOID g_src_path_part_cb = nullptr;
static PVOID g_src_url_list_cb = nullptr;

static BOOL own_process(HANDLE process)
{
  return process == GetCurrentProcess() ||
         GetProcessId(process) == GetCurrentProcessId();
}

static SESSION *find_session(HANDLE process)
{
  for (SESSION *s = g_sessions; s; s = s->Next) {
    if (s->Process == process) {
      return s;
    }
  }
  return nullptr;
}

static void free_pdb_table(PDB_LINE_TABLE *tbl)
{
  if (!tbl) {
    return;
  }
  HANDLE heap = GetProcessHeap();
  for (DWORD i = 0; i < tbl->FileCount; i++) {
    HeapFree(heap, 0, tbl->Files[i].PathW);
    HeapFree(heap, 0, tbl->Files[i].PathA);
  }
  HeapFree(heap, 0, tbl->Files);
  HeapFree(heap, 0, tbl->Entries);
  HeapFree(heap, 0, tbl->SrcSrv);
  HeapFree(heap, 0, tbl);
}

static void free_mod_entry(MOD_ENTRY *m)
{
  if (!m) {
    return;
  }
  com_release(m->DiaSession);
  com_release(m->DiaSource);
  free_pdb_table(m->Lines);
  HeapFree(GetProcessHeap(), 0, m);
}

static MOD_ENTRY *find_mod_by_base(SESSION *s, DWORD64 base)
{
  if (!s) {
    return nullptr;
  }
  for (MOD_ENTRY *m = s->Modules; m; m = m->Next) {
    if (m->Base == base) {
      return m;
    }
  }
  return nullptr;
}

static MOD_ENTRY *find_mod_by_addr(SESSION *s, DWORD64 addr)
{
  if (!s) {
    return nullptr;
  }
  for (MOD_ENTRY *m = s->Modules; m; m = m->Next) {
    if (addr >= m->Base && m->Size && addr < m->Base + m->Size) {
      return m;
    }
  }
  return nullptr;
}

static void extract_mod_name_w(PCWSTR path, WCHAR out[32])
{
  PCWSTR slash = wcsrchr(path, L'\\');
  PCWSTR fslash = wcsrchr(path, L'/');
  PCWSTR name = path;
  if (slash && (!fslash || slash > fslash)) {
    name = slash + 1;
  }
  else if (fslash) {
    name = fslash + 1;
  }
  lstrcpynW(out, name, 32);
  PWSTR dot = wcsrchr(out, L'.');
  if (dot) {
    *dot = 0;
  }
}

static MOD_ENTRY *ensure_mod_entry(SESSION *s, HANDLE process, DWORD64 base)
{
  if (!s || !base) {
    return nullptr;
  }
  MOD_ENTRY *m = find_mod_by_base(s, base);
  if (m) {
    return m;
  }

  m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m));
  if (!m) {
    return nullptr;
  }
  m->Base = base;

  IMAGE_DOS_HEADER dos = {};
  if (own_process(process)) {
    const BYTE *img = (const BYTE *)(ULONG_PTR)base;
    dos = *(const IMAGE_DOS_HEADER *)img;
    if (dos.e_magic == IMAGE_DOS_SIGNATURE) {
      const IMAGE_NT_HEADERS *nt =
          (const IMAGE_NT_HEADERS *)(img + dos.e_lfanew);
      if (nt->Signature == IMAGE_NT_SIGNATURE) {
        m->Size = nt->OptionalHeader.SizeOfImage;
        m->TimeDateStamp = nt->FileHeader.TimeDateStamp;
        m->CheckSum = nt->OptionalHeader.CheckSum;
      }
    }
    if (GetModuleFileNameW((HMODULE)(ULONG_PTR)base, m->ImageName, MAX_PATH)) {
      lstrcpynW(m->LoadedImageName, m->ImageName, MAX_PATH);
      extract_mod_name_w(m->ImageName, m->ModuleName);
    }
  }
  else {
    MODULEINFO mi = {};
    if (K32GetModuleInformation(process, (HMODULE)(ULONG_PTR)base, &mi,
                                sizeof(mi))) {
      m->Size = mi.SizeOfImage;
    }
    if (K32GetModuleFileNameExW(process, (HMODULE)(ULONG_PTR)base, m->ImageName,
                                MAX_PATH)) {
      lstrcpynW(m->LoadedImageName, m->ImageName, MAX_PATH);
      extract_mod_name_w(m->ImageName, m->ModuleName);
    }
  }

  m->Next = s->Modules;
  s->Modules = m;
  return m;
}

static void invade_process_modules(SESSION *s, HANDLE process)
{
  HMODULE mods[512];
  DWORD needed = 0;
  if (!K32EnumProcessModules(process, mods, sizeof(mods), &needed)) {
    return;
  }
  DWORD count = needed / sizeof(HMODULE);
  if (count > RTL_NUMBER_OF(mods)) {
    count = RTL_NUMBER_OF(mods);
  }
  for (DWORD i = 0; i < count; i++) {
    ensure_mod_entry(s, process, (DWORD64)(ULONG_PTR)mods[i]);
  }
}

/* MSF 7.0 PDB parser for file index, line numbers, checksums, and srcsrv. */
static const char k_msf7_magic[32] =
    "Microsoft C/C++ MSF 7.00\r\n\x1a" "DS\0\0";

typedef struct MSF_SUPERBLOCK {
  char Magic[32];
  DWORD BlockSize;
  DWORD FreeBlockMapBlock;
  DWORD NumBlocks;
  DWORD NumDirectoryBytes;
  DWORD Unknown;
  DWORD BlockMapAddr;
} MSF_SUPERBLOCK;

static BYTE *msf_read_blocks(const BYTE *file, DWORD file_size,
                             DWORD block_size, const DWORD *blocks,
                             DWORD byte_len)
{
  if (!byte_len || !block_size) {
    return nullptr;
  }
  DWORD num_blocks = (byte_len + block_size - 1) / block_size;
  BYTE *out = HeapAlloc(GetProcessHeap(), 0, byte_len);
  if (!out) {
    return nullptr;
  }
  DWORD copied = 0;
  for (DWORD i = 0; i < num_blocks; i++) {
    DWORD blk = blocks[i];
    ULONG64 off = (ULONG64)blk * block_size;
    DWORD chunk = byte_len - copied;
    if (chunk > block_size) {
      chunk = block_size;
    }
    if (off + chunk > file_size) {
      HeapFree(GetProcessHeap(), 0, out);
      return nullptr;
    }
    memcpy(out + copied, file + off, chunk);
    copied += chunk;
  }
  return out;
}

static BYTE *msf_read_stream(const BYTE *file, DWORD file_size,
                             DWORD block_size, const DWORD *dir,
                             DWORD dir_dwords, DWORD stream_idx,
                             DWORD *out_size)
{
  *out_size = 0;
  if (!dir || dir_dwords < 1) {
    return nullptr;
  }
  DWORD num_streams = dir[0];
  if (stream_idx >= num_streams || 1 + num_streams > dir_dwords) {
    return nullptr;
  }
  const DWORD *sizes = dir + 1;
  DWORD size = sizes[stream_idx];
  if (size == 0 || size == 0xFFFFFFFFu) {
    return nullptr;
  }
  DWORD cursor = 1 + num_streams;
  for (DWORD i = 0; i < stream_idx; i++) {
    if (sizes[i] != 0xFFFFFFFFu && sizes[i] > 0) {
      cursor += (sizes[i] + block_size - 1) / block_size;
    }
    if (cursor > dir_dwords) {
      return nullptr;
    }
  }
  DWORD needed_blocks = (size + block_size - 1) / block_size;
  if (cursor + needed_blocks > dir_dwords) {
    return nullptr;
  }
  BYTE *buf = msf_read_blocks(file, file_size, block_size, dir + cursor, size);
  if (buf) {
    *out_size = size;
  }
  return buf;
}

static BOOL pdb_read_header_info(const BYTE *file, DWORD file_size,
                                 GUID *out_guid, DWORD *out_age,
                                 DWORD *out_sig, DWORD *out_names_stream,
                                 DWORD *out_srcsrv_stream, DWORD **out_dir,
                                 DWORD *out_dir_dwords, DWORD *out_block_size)
{
  if (file_size < sizeof(MSF_SUPERBLOCK)) {
    return FALSE;
  }
  const MSF_SUPERBLOCK *sb = (const MSF_SUPERBLOCK *)file;
  if (memcmp(sb->Magic, k_msf7_magic, 32) != 0) {
    return FALSE;
  }
  if (sb->BlockSize < 512 || sb->BlockSize > 65536 ||
      (sb->BlockSize & (sb->BlockSize - 1)) != 0) {
    return FALSE;
  }
  ULONG64 map_off = (ULONG64)sb->BlockMapAddr * sb->BlockSize;
  DWORD dir_blocks_cnt =
      (sb->NumDirectoryBytes + sb->BlockSize - 1) / sb->BlockSize;
  if (!dir_blocks_cnt || map_off + dir_blocks_cnt * 4ull > file_size) {
    return FALSE;
  }
  const DWORD *map_blocks = (const DWORD *)(file + map_off);
  DWORD *dir = (DWORD *)msf_read_blocks(file, file_size, sb->BlockSize,
                                        map_blocks, sb->NumDirectoryBytes);
  if (!dir) {
    return FALSE;
  }
  DWORD dir_dwords = sb->NumDirectoryBytes / 4;
  DWORD s1_size = 0;
  BYTE *s1 = msf_read_stream(file, file_size, sb->BlockSize, dir, dir_dwords,
                             1, &s1_size);
  if (!s1 || s1_size < 28) {
    HeapFree(GetProcessHeap(), 0, s1);
    HeapFree(GetProcessHeap(), 0, dir);
    return FALSE;
  }

  DWORD sig = *(const DWORD *)(s1 + 4);
  DWORD age = *(const DWORD *)(s1 + 8);
  GUID guid = *(const GUID *)(s1 + 12);

  if (out_guid) {
    *out_guid = guid;
  }
  if (out_age) {
    *out_age = age;
  }
  if (out_sig) {
    *out_sig = sig;
  }
  if (out_names_stream) {
    *out_names_stream = 0xFFFFFFFFu;
  }
  if (out_srcsrv_stream) {
    *out_srcsrv_stream = 0xFFFFFFFFu;
  }

  /* Parse named stream map starting at offset 28 of stream 1. */
  if (s1_size >= 32) {
    DWORD names_bytes = *(const DWORD *)(s1 + 28);
    DWORD pos = 32;
    if (pos + names_bytes + 8 <= s1_size) {
      const char *str_buf = (const char *)(s1 + pos);
      pos += names_bytes;
      DWORD count = *(const DWORD *)(s1 + pos);
      DWORD cap = *(const DWORD *)(s1 + pos + 4);
      pos += 8;
      if (pos + 4 <= s1_size) {
        DWORD present_words = *(const DWORD *)(s1 + pos);
        pos += 4;
        DWORD present_off = pos;
        pos += present_words * 4;
        if (pos + 4 <= s1_size) {
          DWORD deleted_words = *(const DWORD *)(s1 + pos);
          pos += 4 + deleted_words * 4;
          DWORD found = 0;
          for (DWORD b = 0; b < cap && found < count; b++) {
            DWORD wi = b / 32;
            DWORD bi = b % 32;
            if (wi >= present_words) {
              break;
            }
            DWORD word = *(const DWORD *)(s1 + present_off + wi * 4);
            if (!(word & (1u << bi))) {
              continue;
            }
            if (pos + 8 > s1_size) {
              break;
            }
            DWORD str_off = *(const DWORD *)(s1 + pos);
            DWORD strm_id = *(const DWORD *)(s1 + pos + 4);
            pos += 8;
            found++;
            if (str_off < names_bytes) {
              const char *nm = str_buf + str_off;
              if (out_names_stream && lstrcmpiA(nm, "/names") == 0) {
                *out_names_stream = strm_id;
              }
              else if (out_srcsrv_stream && lstrcmpiA(nm, "srcsrv") == 0) {
                *out_srcsrv_stream = strm_id;
              }
            }
          }
        }
      }
    }
  }

  HeapFree(GetProcessHeap(), 0, s1);
  if (out_dir) {
    *out_dir = dir;
  }
  else {
    HeapFree(GetProcessHeap(), 0, dir);
  }
  if (out_dir_dwords) {
    *out_dir_dwords = dir_dwords;
  }
  if (out_block_size) {
    *out_block_size = sb->BlockSize;
  }
  return TRUE;
}

static DWORD pdb_add_file(PDB_LINE_TABLE *tbl, const char *utf8_path,
                          const BYTE *cksum, DWORD cksum_sz, DWORD cksum_type)
{
  WCHAR wide[MAX_PATH * 2];
  int wn = MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wide,
                               RTL_NUMBER_OF(wide));
  if (wn <= 0) {
    wn = MultiByteToWideChar(CP_ACP, 0, utf8_path, -1, wide,
                             RTL_NUMBER_OF(wide));
  }
  if (wn <= 0) {
    return 0xFFFFFFFFu;
  }

  for (DWORD i = 0; i < tbl->FileCount; i++) {
    if (lstrcmpiW(tbl->Files[i].PathW, wide) == 0) {
      if (!tbl->Files[i].ChecksumSize && cksum && cksum_sz &&
          cksum_sz <= sizeof(tbl->Files[i].Checksum)) {
        memcpy(tbl->Files[i].Checksum, cksum, cksum_sz);
        tbl->Files[i].ChecksumSize = cksum_sz;
        tbl->Files[i].ChecksumType = cksum_type;
      }
      return i;
    }
  }

  if (tbl->FileCount == tbl->FileCapacity) {
    DWORD new_cap = tbl->FileCapacity ? tbl->FileCapacity * 2 : 32;
    PDB_FILE *nf = tbl->Files
                       ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                     tbl->Files, new_cap * sizeof(*nf))
                       : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                   new_cap * sizeof(*nf));
    if (!nf) {
      return 0xFFFFFFFFu;
    }
    tbl->Files = nf;
    tbl->FileCapacity = new_cap;
  }

  PDB_FILE *f = &tbl->Files[tbl->FileCount];
  f->PathW = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)wn * sizeof(WCHAR));
  int an = WideCharToMultiByte(CP_ACP, 0, wide, -1, nullptr, 0, nullptr,
                               nullptr);
  f->PathA = an > 0 ? HeapAlloc(GetProcessHeap(), 0, (SIZE_T)an) : nullptr;
  if (!f->PathW || !f->PathA) {
    HeapFree(GetProcessHeap(), 0, f->PathW);
    HeapFree(GetProcessHeap(), 0, f->PathA);
    f->PathW = nullptr;
    f->PathA = nullptr;
    return 0xFFFFFFFFu;
  }
  memcpy(f->PathW, wide, (SIZE_T)wn * sizeof(WCHAR));
  WideCharToMultiByte(CP_ACP, 0, wide, -1, f->PathA, an, nullptr, nullptr);
  if (cksum && cksum_sz && cksum_sz <= sizeof(f->Checksum)) {
    memcpy(f->Checksum, cksum, cksum_sz);
    f->ChecksumSize = cksum_sz;
    f->ChecksumType = cksum_type;
  }
  return tbl->FileCount++;
}

static void pdb_add_line(PDB_LINE_TABLE *tbl, DWORD64 addr, DWORD line_no,
                         DWORD file_idx)
{
  if (tbl->EntryCount == tbl->EntryCapacity) {
    DWORD new_cap = tbl->EntryCapacity ? tbl->EntryCapacity * 2 : 256;
    PDB_LINE *ne = tbl->Entries
                       ? HeapReAlloc(GetProcessHeap(), 0, tbl->Entries,
                                     new_cap * sizeof(*ne))
                       : HeapAlloc(GetProcessHeap(), 0, new_cap * sizeof(*ne));
    if (!ne) {
      return;
    }
    tbl->Entries = ne;
    tbl->EntryCapacity = new_cap;
  }
  tbl->Entries[tbl->EntryCount].Address = addr;
  tbl->Entries[tbl->EntryCount].LineNumber = line_no;
  tbl->Entries[tbl->EntryCount].FileIndex = file_idx;
  tbl->EntryCount++;
}

static void sort_pdb_lines(PDB_LINE *arr, DWORD n)
{
  if (n < 2) {
    return;
  }
  /* Heapsort keeps stack usage constant for large PDBs. */
  for (DWORD i = n / 2; i > 0; i--) {
    DWORD root = i - 1;
    while (root * 2 + 1 < n) {
      DWORD child = root * 2 + 1;
      if (child + 1 < n && arr[child].Address < arr[child + 1].Address) {
        child++;
      }
      if (arr[root].Address < arr[child].Address) {
        PDB_LINE tmp = arr[root];
        arr[root] = arr[child];
        arr[child] = tmp;
        root = child;
      }
      else {
        break;
      }
    }
  }
  for (DWORD end = n - 1; end > 0; end--) {
    PDB_LINE tmp = arr[0];
    arr[0] = arr[end];
    arr[end] = tmp;
    DWORD root = 0;
    while (root * 2 + 1 < end) {
      DWORD child = root * 2 + 1;
      if (child + 1 < end && arr[child].Address < arr[child + 1].Address) {
        child++;
      }
      if (arr[root].Address < arr[child].Address) {
        PDB_LINE t2 = arr[root];
        arr[root] = arr[child];
        arr[child] = t2;
        root = child;
      }
      else {
        break;
      }
    }
  }
}

static PDB_LINE_TABLE *parse_pdb_file(PCWSTR pdb_path, DWORD64 mod_base,
                                      const GUID *expect_guid)
{
  HANDLE hf = CreateFileW(pdb_path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, 0, nullptr);
  if (hf == INVALID_HANDLE_VALUE) {
    return nullptr;
  }
  DWORD file_size = GetFileSize(hf, nullptr);
  if (file_size == INVALID_FILE_SIZE || file_size < sizeof(MSF_SUPERBLOCK)) {
    CloseHandle(hf);
    return nullptr;
  }
  HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (!hm) {
    CloseHandle(hf);
    return nullptr;
  }
  const BYTE *view = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
  if (!view) {
    CloseHandle(hm);
    CloseHandle(hf);
    return nullptr;
  }

  GUID guid = {};
  DWORD names_stream = 0xFFFFFFFFu;
  DWORD srcsrv_stream = 0xFFFFFFFFu;
  DWORD *dir = nullptr;
  DWORD dir_dwords = 0;
  DWORD block_size = 0;
  PDB_LINE_TABLE *tbl = nullptr;

  if (!pdb_read_header_info(view, file_size, &guid, nullptr, nullptr,
                            &names_stream, &srcsrv_stream, &dir, &dir_dwords,
                            &block_size)) {
    goto done;
  }

  if (expect_guid && !(g_options & SYMOPT_LOAD_ANYTHING) &&
      memcmp(&guid, expect_guid, sizeof(GUID)) != 0) {
    goto done;
  }

  tbl = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*tbl));
  if (!tbl) {
    goto done;
  }

  if (srcsrv_stream != 0xFFFFFFFFu) {
    DWORD ss_sz = 0;
    BYTE *ss = msf_read_stream(view, file_size, block_size, dir, dir_dwords,
                               srcsrv_stream, &ss_sz);
    if (ss && ss_sz) {
      tbl->SrcSrv = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)ss_sz + 1);
      if (tbl->SrcSrv) {
        memcpy(tbl->SrcSrv, ss, ss_sz);
        tbl->SrcSrv[ss_sz] = 0;
        tbl->SrcSrvSize = ss_sz;
      }
    }
    HeapFree(GetProcessHeap(), 0, ss);
  }

  DWORD names_sz = 0;
  BYTE *names = names_stream != 0xFFFFFFFFu
                    ? msf_read_stream(view, file_size, block_size, dir,
                                      dir_dwords, names_stream, &names_sz)
                    : nullptr;
  const char *str_table = nullptr;
  DWORD str_table_sz = 0;
  if (names && names_sz >= 12 && *(const DWORD *)names == 0xEFFEEFFEu) {
    str_table_sz = *(const DWORD *)(names + 8);
    if (12 + str_table_sz <= names_sz) {
      str_table = (const char *)(names + 12);
    }
  }

  DWORD dbi_sz = 0;
  BYTE *dbi = msf_read_stream(view, file_size, block_size, dir, dir_dwords, 3,
                              &dbi_sz);
  if (dbi && dbi_sz >= 64 && str_table) {
    DWORD mod_info_sz = *(const DWORD *)(dbi + 12);
    DWORD sec_contrib_sz = *(const DWORD *)(dbi + 16);
    DWORD sec_map_sz = *(const DWORD *)(dbi + 20);
    DWORD src_info_sz = *(const DWORD *)(dbi + 24);
    DWORD tsm_sz = *(const DWORD *)(dbi + 28);
    DWORD opt_dbg_sz = *(const DWORD *)(dbi + 40);
    DWORD ec_sz = *(const DWORD *)(dbi + 44);
    DWORD opt_off = 64 + mod_info_sz + sec_contrib_sz + sec_map_sz +
                    src_info_sz + tsm_sz + ec_sz;

    WORD sec_hdr_stream = 0xFFFFu;
    if (opt_dbg_sz >= 12 && opt_off + 12 <= dbi_sz) {
      sec_hdr_stream = *(const WORD *)(dbi + opt_off + 10);
    }

    DWORD sec_sz = 0;
    IMAGE_SECTION_HEADER *secs =
        sec_hdr_stream != 0xFFFFu
            ? (IMAGE_SECTION_HEADER *)msf_read_stream(
                  view, file_size, block_size, dir, dir_dwords, sec_hdr_stream,
                  &sec_sz)
            : nullptr;
    DWORD sec_count = secs ? sec_sz / sizeof(IMAGE_SECTION_HEADER) : 0;

    DWORD mod_pos = 64;
    DWORD mod_end = 64 + mod_info_sz;
    if (mod_end > dbi_sz) {
      mod_end = dbi_sz;
    }

    while (mod_pos + 64 <= mod_end) {
      WORD sym_stream = *(const WORD *)(dbi + mod_pos + 34);
      DWORD sym_bytes = *(const DWORD *)(dbi + mod_pos + 36);
      DWORD c11_bytes = *(const DWORD *)(dbi + mod_pos + 40);
      DWORD c13_bytes = *(const DWORD *)(dbi + mod_pos + 44);

      DWORD name_pos = mod_pos + 64;
      for (int s = 0; s < 2 && name_pos < mod_end; s++) {
        while (name_pos < mod_end && dbi[name_pos] != 0) {
          name_pos++;
        }
        if (name_pos < mod_end) {
          name_pos++;
        }
      }
      mod_pos = (name_pos + 3u) & ~3u;

      if (sym_stream == 0xFFFFu || c13_bytes == 0) {
        continue;
      }

      DWORD ms_sz = 0;
      BYTE *ms = msf_read_stream(view, file_size, block_size, dir, dir_dwords,
                                 sym_stream, &ms_sz);
      if (!ms || sym_bytes + c11_bytes >= ms_sz) {
        HeapFree(GetProcessHeap(), 0, ms);
        continue;
      }

      DWORD c13_start = sym_bytes + c11_bytes;
      DWORD c13_end = c13_start + c13_bytes;
      if (c13_end > ms_sz) {
        c13_end = ms_sz;
      }

      const BYTE *cksums = nullptr;
      DWORD cksums_sz = 0;
      for (DWORD p = c13_start; p + 8 <= c13_end;) {
        DWORD stype = *(const DWORD *)(ms + p);
        DWORD slen = *(const DWORD *)(ms + p + 4);
        p += 8;
        if (p + slen > c13_end) {
          break;
        }
        if (stype == 0xF4u) {
          cksums = ms + p;
          cksums_sz = slen;
        }
        p += (slen + 3u) & ~3u;
      }

      if (cksums && secs && sec_count) {
        for (DWORD p = c13_start; p + 8 <= c13_end;) {
          DWORD stype = *(const DWORD *)(ms + p);
          DWORD slen = *(const DWORD *)(ms + p + 4);
          p += 8;
          if (p + slen > c13_end) {
            break;
          }
          if (stype == 0xF2u && slen >= 12) {
            const BYTE *sub = ms + p;
            DWORD base_off = *(const DWORD *)(sub + 0);
            WORD seg = *(const WORD *)(sub + 4);
            WORD flags = *(const WORD *)(sub + 6);
            if (seg >= 1 && seg <= sec_count) {
              DWORD64 sec_va = mod_base + secs[seg - 1].VirtualAddress;
              DWORD fb = 12;
              while (fb + 12 <= slen) {
                DWORD file_id = *(const DWORD *)(sub + fb);
                DWORD nlines = *(const DWORD *)(sub + fb + 4);
                DWORD blk_sz = *(const DWORD *)(sub + fb + 8);
                if (blk_sz < 12 || fb + blk_sz > slen) {
                  break;
                }
                DWORD file_idx = 0xFFFFFFFFu;
                if (file_id + 6 <= cksums_sz) {
                  DWORD name_off = *(const DWORD *)(cksums + file_id);
                  BYTE csz = cksums[file_id + 4];
                  BYTE ctype = cksums[file_id + 5];
                  if (name_off < str_table_sz &&
                      file_id + 6 + csz <= cksums_sz) {
                    file_idx = pdb_add_file(tbl, str_table + name_off,
                                            cksums + file_id + 6, csz, ctype);
                  }
                }
                if (file_idx != 0xFFFFFFFFu) {
                  DWORD lp = fb + 12;
                  for (DWORD li = 0; li < nlines && lp + 8 <= fb + blk_sz;
                       li++, lp += 8) {
                    DWORD off = *(const DWORD *)(sub + lp);
                    DWORD info = *(const DWORD *)(sub + lp + 4);
                    DWORD lno = info & 0x00FFFFFFu;
                    if (lno == 0xFEEFEEu || lno == 0xF00F00u || lno == 0) {
                      continue;
                    }
                    pdb_add_line(tbl, sec_va + base_off + off, lno, file_idx);
                  }
                }
                (void)flags;
                fb += blk_sz;
              }
            }
          }
          p += (slen + 3u) & ~3u;
        }
      }
      HeapFree(GetProcessHeap(), 0, ms);
    }

    HeapFree(GetProcessHeap(), 0, secs);
  }

  HeapFree(GetProcessHeap(), 0, dbi);
  HeapFree(GetProcessHeap(), 0, names);
  sort_pdb_lines(tbl->Entries, tbl->EntryCount);

done:
  HeapFree(GetProcessHeap(), 0, dir);
  UnmapViewOfFile(view);
  CloseHandle(hm);
  CloseHandle(hf);
  return tbl;
}

static const CV_INFO_PDB70 *codeview_from_mapped(const BYTE *base, DWORD *size)
{
  const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    return nullptr;
  }
  const IMAGE_NT_HEADERS *nt =
      (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    return nullptr;
  }
  const IMAGE_DATA_DIRECTORY *dir =
      &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
  if (!dir->VirtualAddress || !dir->Size) {
    return nullptr;
  }
  const IMAGE_DEBUG_DIRECTORY *entries =
      (const IMAGE_DEBUG_DIRECTORY *)(base + dir->VirtualAddress);
  DWORD count = dir->Size / sizeof(*entries);
  for (DWORD i = 0; i < count; i++) {
    if (entries[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW ||
        !entries[i].AddressOfRawData) {
      continue;
    }
    const CV_INFO_PDB70 *cv =
        (const CV_INFO_PDB70 *)(base + entries[i].AddressOfRawData);
    if (entries[i].SizeOfData < sizeof(*cv) ||
        cv->CvSignature != CV_SIGNATURE_RSDS) {
      continue;
    }
    if (size) {
      *size = entries[i].SizeOfData;
    }
    return cv;
  }
  return nullptr;
}

static BOOL file_exists_w(PCWSTR path)
{
  DWORD attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void try_load_pdb_for_module(SESSION *s, HANDLE process, MOD_ENTRY *m)
{
  if (!m || m->PdbAttempted) {
    return;
  }
  m->PdbAttempted = TRUE;

  WCHAR cand[MAX_PATH * 2];
  WCHAR pdb_base_name[MAX_PATH] = {};
  GUID expect_guid = {};
  BOOL have_guid = FALSE;

  if (own_process(process)) {
    DWORD cv_sz = 0;
    const CV_INFO_PDB70 *cv =
        codeview_from_mapped((const BYTE *)(ULONG_PTR)m->Base, &cv_sz);
    if (cv) {
      expect_guid = cv->Signature;
      have_guid = TRUE;
      if (MultiByteToWideChar(CP_UTF8, 0, cv->PdbFileName, -1, cand,
                              RTL_NUMBER_OF(cand)) > 0) {
        if (file_exists_w(cand)) {
          m->Lines = parse_pdb_file(cand, m->Base, &expect_guid);
          if (m->Lines) {
            lstrcpynW(m->LoadedPdbName, cand, MAX_PATH);
            return;
          }
        }
        PCWSTR sl = wcsrchr(cand, L'\\');
        lstrcpynW(pdb_base_name, sl ? sl + 1 : cand, MAX_PATH);
      }
    }
  }

  if (!pdb_base_name[0] && m->ImageName[0]) {
    PCWSTR sl = wcsrchr(m->ImageName, L'\\');
    lstrcpynW(pdb_base_name, sl ? sl + 1 : m->ImageName, MAX_PATH);
    PWSTR dot = wcsrchr(pdb_base_name, L'.');
    if (dot) {
      lstrcpynW(dot, L".pdb", MAX_PATH - (int)(dot - pdb_base_name));
    }
  }
  if (!pdb_base_name[0]) {
    return;
  }

  /* Check beside the image first. */
  if (m->ImageName[0]) {
    lstrcpynW(cand, m->ImageName, MAX_PATH);
    PWSTR sl = wcsrchr(cand, L'\\');
    if (sl) {
      sl[1] = 0;
      SIZE_T len = wcslen(cand);
      lstrcpynW(cand + len, pdb_base_name,
                (int)(RTL_NUMBER_OF(cand) - len));
      if (file_exists_w(cand)) {
        m->Lines =
            parse_pdb_file(cand, m->Base, have_guid ? &expect_guid : nullptr);
        if (m->Lines) {
          lstrcpynW(m->LoadedPdbName, cand, MAX_PATH);
          return;
        }
      }
    }
  }

  /* Check session search path directories. */
  if (s && s->SearchPath[0]) {
    PCWSTR p = s->SearchPath;
    while (*p) {
      PCWSTR semi = wcschr(p, L';');
      SIZE_T dlen = semi ? (SIZE_T)(semi - p) : wcslen(p);
      if (dlen > 0 && dlen < MAX_PATH) {
        memcpy(cand, p, dlen * sizeof(WCHAR));
        if (cand[dlen - 1] != L'\\' && cand[dlen - 1] != L'/') {
          cand[dlen++] = L'\\';
        }
        lstrcpynW(cand + dlen, pdb_base_name,
                  (int)(RTL_NUMBER_OF(cand) - dlen));
        if (file_exists_w(cand)) {
          m->Lines =
              parse_pdb_file(cand, m->Base, have_guid ? &expect_guid : nullptr);
          if (m->Lines) {
            lstrcpynW(m->LoadedPdbName, cand, MAX_PATH);
            return;
          }
        }
      }
      if (!semi) {
        break;
      }
      p = semi + 1;
    }
  }
}

/* Sessions, options, version, callbacks, DIA, and service manager. */
DBGHELP BOOL WINAPI SymInitializeW(HANDLE process, PCWSTR search, BOOL invade)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (s) {
      s->Process = process;
      s->Next = g_sessions;
      g_sessions = s;
    }
  }
  if (s && search) {
    lstrcpynW(s->SearchPath, search, RTL_NUMBER_OF(s->SearchPath));
  }
  if (s && invade) {
    invade_process_modules(s, process);
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymInitialize(HANDLE process, PCSTR search, BOOL invade)
{
  WCHAR wide[2048];
  if (search) {
    MultiByteToWideChar(CP_ACP, 0, search, -1, wide, RTL_NUMBER_OF(wide));
  }
  return SymInitializeW(process, search ? wide : nullptr, invade);
}

DBGHELP BOOL WINAPI SymCleanup(HANDLE process)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *found = nullptr;
  for (SESSION **p = &g_sessions; *p; p = &(*p)->Next) {
    if ((*p)->Process == process) {
      found = *p;
      *p = found->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!found) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  com_release(found->ServiceManager);
  MOD_ENTRY *m = found->Modules;
  while (m) {
    MOD_ENTRY *next = m->Next;
    free_mod_entry(m);
    m = next;
  }
  HeapFree(GetProcessHeap(), 0, found);
  return TRUE;
}

DBGHELP DWORD WINAPI SymGetOptions(void)
{
  return g_options;
}

DBGHELP DWORD WINAPI SymSetOptions(DWORD options)
{
  g_options = options;
  return g_options;
}

DBGHELP BOOL WINAPI SymGetExtendedOption(DWORD option)
{
  if (option >= RTL_NUMBER_OF(g_ext_options)) {
    return FALSE;
  }
  return g_ext_options[option];
}

DBGHELP BOOL WINAPI SymSetExtendedOption(DWORD option, BOOL value)
{
  if (option >= RTL_NUMBER_OF(g_ext_options)) {
    return FALSE;
  }
  BOOL old = g_ext_options[option];
  g_ext_options[option] = value;
  return old;
}

DBGHELP DWORD WINAPI GetSymLoadError(void)
{
  return g_sym_load_error;
}

DBGHELP void WINAPI SetSymLoadError(DWORD error)
{
  g_sym_load_error = error;
}

DBGHELP LPAPI_VERSION WINAPI ImagehlpApiVersion(void)
{
  return &g_app_version;
}

DBGHELP LPAPI_VERSION WINAPI ImagehlpApiVersionEx(LPAPI_VERSION app_version)
{
  if (app_version) {
    g_app_version = *app_version;
    if (g_app_version.Revision < 6) {
      g_api_version = g_app_version;
    }
  }
  return &g_api_version;
}

DBGHELP BOOL WINAPI SymGetParentWindow(PVOID *hwnd)
{
  if (!hwnd) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *hwnd = g_parent_window;
  return TRUE;
}

DBGHELP void WINAPI RemoveInvalidModuleList(HANDLE process)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    MOD_ENTRY **pp = &s->Modules;
    while (*pp) {
      MOD_ENTRY *m = *pp;
      MEMORY_BASIC_INFORMATION mbi = {};
      BOOL valid = VirtualQueryEx(process, (LPCVOID)(ULONG_PTR)m->Base, &mbi,
                                  sizeof(mbi)) != 0 &&
                   mbi.State == MEM_COMMIT;
      if (!valid) {
        *pp = m->Next;
        free_mod_entry(m);
      }
      else {
        pp = &m->Next;
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
}

DBGHELP BOOL WINAPI ReportSymbolLoadSummary(HANDLE process, PCWSTR load_module,
                                            PVOID symbol_data)
{
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  (void)load_module;
  (void)symbol_data;
  return TRUE;
}

DBGHELP void WINAPI SetCheckUserInterruptShared(LPCVOID start_address)
{
  (void)start_address;
}

DBGHELP BOOL WINAPI SymSetSearchPathW(HANDLE process, PCWSTR search)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    lstrcpynW(s->SearchPath, search ? search : L"",
              RTL_NUMBER_OF(s->SearchPath));
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymSetSearchPath(HANDLE process, PCSTR search)
{
  WCHAR wide[2048];
  if (search) {
    MultiByteToWideChar(CP_ACP, 0, search, -1, wide, RTL_NUMBER_OF(wide));
  }
  return SymSetSearchPathW(process, search ? wide : nullptr);
}

DBGHELP BOOL WINAPI SymGetSearchPathW(HANDLE process, PWSTR search, DWORD size)
{
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  if (s && search && size) {
    lstrcpynW(search, s->SearchPath, (int)size);
  }
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSearchPath(HANDLE process, PSTR search, DWORD size)
{
  WCHAR wide[2048];
  if (!SymGetSearchPathW(process, wide, RTL_NUMBER_OF(wide))) {
    return FALSE;
  }
  if (search && size &&
      !WideCharToMultiByte(CP_ACP, 0, wide, -1, search, (int)size, nullptr,
                           nullptr)) {
    search[size - 1] = 0;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymRegisterCallback64(
    HANDLE process, PSYMBOL_REGISTERED_CALLBACK64 callback, ULONG64 context)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    s->Callback64 = callback;
    s->Callback32 = nullptr;
    s->CallbackContext = context;
    s->CallbackIs64 = TRUE;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymRegisterCallback(HANDLE process,
                                        PSYMBOL_REGISTERED_CALLBACK callback,
                                        PVOID context)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    s->Callback32 = callback;
    s->Callback64 = nullptr;
    s->CallbackContext = (ULONG64)(ULONG_PTR)context;
    s->CallbackIs64 = FALSE;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymRegisterFunctionEntryCallback64(
    HANDLE process, PSYMBOL_FUNCENTRY_CALLBACK64 callback, ULONG64 context)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    s->FuncEntryCallback64 = callback;
    s->FuncEntryCallback32 = nullptr;
    s->FuncEntryContext = context;
    s->FuncEntryIs64 = TRUE;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymRegisterFunctionEntryCallback(
    HANDLE process, PSYMBOL_FUNCENTRY_CALLBACK callback, PVOID context)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    s->FuncEntryCallback32 = callback;
    s->FuncEntryCallback64 = nullptr;
    s->FuncEntryContext = (ULONG64)(ULONG_PTR)context;
    s->FuncEntryIs64 = FALSE;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymSetServiceManager(HANDLE process, PVOID service_manager)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  PVOID old = s->ServiceManager;
  s->ServiceManager = service_manager;
  com_addref(service_manager);
  ReleaseSRWLockExclusive(&g_lock);
  com_release(old);
  return TRUE;
}

DBGHELP PWSTR WINAPI SymAllocDiaString(PCWSTR str)
{
  if (!str) {
    return nullptr;
  }
  SIZE_T chars = wcslen(str);
  SIZE_T bytes = chars * sizeof(WCHAR);
  BYTE *mem = LocalAlloc(LMEM_FIXED, sizeof(DWORD) + bytes + sizeof(WCHAR));
  if (!mem) {
    return nullptr;
  }
  *(DWORD *)mem = (DWORD)bytes;
  WCHAR *out = (WCHAR *)(mem + sizeof(DWORD));
  memcpy(out, str, bytes + sizeof(WCHAR));
  return out;
}

DBGHELP void WINAPI SymFreeDiaString(PWSTR str)
{
  if (!str) {
    return;
  }
  LocalFree((BYTE *)str - sizeof(DWORD));
}

DBGHELP BOOL WINAPI SymSetDiaSession(HANDLE process, DWORD64 mod_base,
                                     PVOID dia_session)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  MOD_ENTRY *m = ensure_mod_entry(s, process, mod_base);
  if (!m) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  PVOID old = m->DiaSession;
  m->DiaSession = dia_session;
  com_addref(dia_session);
  ReleaseSRWLockExclusive(&g_lock);
  com_release(old);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetDiaSession(HANDLE process, DWORD64 mod_base,
                                     PVOID *dia_session)
{
  if (!dia_session) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *dia_session = nullptr;
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockShared(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  MOD_ENTRY *m = find_mod_by_base(s, mod_base);
  PVOID obj = m ? m->DiaSession : nullptr;
  com_addref(obj);
  ReleaseSRWLockShared(&g_lock);
  if (!obj) {
    SetLastError(m ? ERROR_NOT_FOUND : ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  *dia_session = obj;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetDiaSource(HANDLE process, DWORD64 mod_base,
                                    PVOID *dia_source)
{
  if (!dia_source) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *dia_source = nullptr;
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockShared(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  MOD_ENTRY *m = find_mod_by_base(s, mod_base);
  PVOID obj = m ? m->DiaSource : nullptr;
  com_addref(obj);
  ReleaseSRWLockShared(&g_lock);
  if (!obj) {
    SetLastError(m ? ERROR_NOT_FOUND : ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  *dia_source = obj;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

/* Memory reading, module bases, function tables, and PE export helpers. */
static BOOL read_target_mem(HANDLE process, DWORD64 addr, PVOID buf, DWORD size,
                            PREAD_PROCESS_MEMORY_ROUTINE64 read_cb)
{
  if (!size) {
    return TRUE;
  }
  if (read_cb) {
    DWORD got = 0;
    return read_cb(process, addr, buf, size, &got) && got == size;
  }
  if (own_process(process)) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (!VirtualQueryEx(GetCurrentProcess(), (LPCVOID)(ULONG_PTR)addr, &mbi,
                        sizeof(mbi)) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_NOACCESS)) {
      return FALSE;
    }
    memcpy(buf, (const void *)(ULONG_PTR)addr, size);
    return TRUE;
  }
  SIZE_T got = 0;
  return ReadProcessMemory(process, (LPCVOID)(ULONG_PTR)addr, buf, size,
                           &got) &&
         got == size;
}

DBGHELP DWORD64 WINAPI SymGetModuleBase64(HANDLE process, DWORD64 address)
{
  if (own_process(process)) {
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(ULONG_PTR)address, &module)) {
      return (DWORD64)(ULONG_PTR)module;
    }
  }

  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  MOD_ENTRY *m = find_mod_by_addr(s, address);
  DWORD64 base = m ? m->Base : 0;
  ReleaseSRWLockShared(&g_lock);
  if (base) {
    return base;
  }

  if (!own_process(process)) {
    HMODULE mods[512];
    DWORD needed = 0;
    if (K32EnumProcessModules(process, mods, sizeof(mods), &needed)) {
      DWORD count = needed / sizeof(HMODULE);
      if (count > RTL_NUMBER_OF(mods)) {
        count = RTL_NUMBER_OF(mods);
      }
      for (DWORD i = 0; i < count; i++) {
        MODULEINFO mi = {};
        if (K32GetModuleInformation(process, mods[i], &mi, sizeof(mi))) {
          DWORD64 b = (DWORD64)(ULONG_PTR)mi.lpBaseOfDll;
          if (address >= b && address < b + mi.SizeOfImage) {
            return b;
          }
        }
      }
    }
  }
  return 0;
}

DBGHELP DWORD WINAPI SymGetModuleBase(HANDLE process, DWORD address)
{
  return (DWORD)SymGetModuleBase64(process, (DWORD64)address);
}

static IMAGE_RUNTIME_FUNCTION_ENTRY g_fallback_rt_func;
static FPO_DATA g_fallback_fpo_data;

static PVOID lookup_pe_function_table(
    HANDLE process, DWORD64 addr, PREAD_PROCESS_MEMORY_ROUTINE64 read_cb,
    PGET_MODULE_BASE_ROUTINE64 modbase_cb)
{
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  PSYMBOL_FUNCENTRY_CALLBACK64 fe64 = s ? s->FuncEntryCallback64 : nullptr;
  PSYMBOL_FUNCENTRY_CALLBACK fe32 = s ? s->FuncEntryCallback32 : nullptr;
  ULONG64 fe_ctx = s ? s->FuncEntryContext : 0;
  BOOL fe_is64 = s ? s->FuncEntryIs64 : FALSE;
  ReleaseSRWLockShared(&g_lock);

  if (fe_is64 && fe64) {
    PVOID res = fe64(process, addr, fe_ctx);
    if (res) {
      return res;
    }
  }
  else if (!fe_is64 && fe32) {
    PVOID res = fe32(process, (DWORD)addr, (PVOID)(ULONG_PTR)fe_ctx);
    if (res) {
      return res;
    }
  }

#if defined(__x86_64__) || defined(__aarch64__)
  if (!read_cb && !modbase_cb && own_process(process)) {
    ULONG64 rt_base = 0;
    PVOID fn = RtlLookupFunctionEntry(addr, &rt_base, nullptr);
    if (fn) {
      return fn;
    }
  }
#endif

  DWORD64 base = modbase_cb ? modbase_cb(process, addr)
                            : SymGetModuleBase64(process, addr);
  if (!base || addr < base) {
    return nullptr;
  }
  DWORD rva = (DWORD)(addr - base);

  IMAGE_DOS_HEADER dos = {};
  if (!read_target_mem(process, base, &dos, sizeof(dos), read_cb) ||
      dos.e_magic != IMAGE_DOS_SIGNATURE) {
    return nullptr;
  }

  DWORD nt_sig = 0;
  IMAGE_FILE_HEADER fh = {};
  WORD opt_magic = 0;
  DWORD64 nt_addr = base + (DWORD)dos.e_lfanew;
  if (!read_target_mem(process, nt_addr, &nt_sig, sizeof(nt_sig), read_cb) ||
      nt_sig != IMAGE_NT_SIGNATURE ||
      !read_target_mem(process, nt_addr + 4, &fh, sizeof(fh), read_cb) ||
      !read_target_mem(process, nt_addr + 4 + sizeof(fh), &opt_magic,
                       sizeof(opt_magic), read_cb)) {
    return nullptr;
  }

  BOOL local_direct = (!read_cb && own_process(process));

  if (opt_magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    IMAGE_NT_HEADERS64 nt64 = {};
    if (!read_target_mem(process, nt_addr, &nt64, sizeof(nt64), read_cb)) {
      return nullptr;
    }
    IMAGE_DATA_DIRECTORY exc =
        nt64.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!exc.VirtualAddress ||
        exc.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY)) {
      return nullptr;
    }
    DWORD count = exc.Size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
    DWORD lo = 0;
    DWORD hi = count;
    while (lo < hi) {
      DWORD mid = lo + (hi - lo) / 2;
      DWORD64 ent_addr = base + exc.VirtualAddress +
                         (DWORD64)mid * sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
      IMAGE_RUNTIME_FUNCTION_ENTRY entry = {};
      if (!read_target_mem(process, ent_addr, &entry, sizeof(entry), read_cb)) {
        return nullptr;
      }
      if (rva < entry.BeginAddress) {
        hi = mid;
      }
      else if (rva >= entry.EndAddress) {
        lo = mid + 1;
      }
      else {
        if (local_direct) {
          return (PVOID)(ULONG_PTR)ent_addr;
        }
        AcquireSRWLockExclusive(&g_lock);
        SESSION *s2 = find_session(process);
        IMAGE_RUNTIME_FUNCTION_ENTRY *slot =
            s2 ? &s2->CachedRtFunc : &g_fallback_rt_func;
        *slot = entry;
        ReleaseSRWLockExclusive(&g_lock);
        return slot;
      }
    }
    return nullptr;
  }

  if (opt_magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    IMAGE_NT_HEADERS32 nt32 = {};
    if (!read_target_mem(process, nt_addr, &nt32, sizeof(nt32), read_cb)) {
      return nullptr;
    }
    IMAGE_DATA_DIRECTORY dbg =
        nt32.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (!dbg.VirtualAddress || dbg.Size < sizeof(IMAGE_DEBUG_DIRECTORY)) {
      return nullptr;
    }
    DWORD dcount = dbg.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
    for (DWORD i = 0; i < dcount; i++) {
      IMAGE_DEBUG_DIRECTORY dd = {};
      DWORD64 dd_addr = base + dbg.VirtualAddress +
                        (DWORD64)i * sizeof(IMAGE_DEBUG_DIRECTORY);
      if (!read_target_mem(process, dd_addr, &dd, sizeof(dd), read_cb)) {
        break;
      }
      if (dd.Type != IMAGE_DEBUG_TYPE_FPO || !dd.AddressOfRawData ||
          dd.SizeOfData < sizeof(FPO_DATA)) {
        continue;
      }
      DWORD fcount = dd.SizeOfData / sizeof(FPO_DATA);
      for (DWORD k = 0; k < fcount; k++) {
        FPO_DATA fpo = {};
        DWORD64 faddr =
            base + dd.AddressOfRawData + (DWORD64)k * sizeof(FPO_DATA);
        if (!read_target_mem(process, faddr, &fpo, sizeof(fpo), read_cb)) {
          break;
        }
        if (rva >= fpo.ulOffStart && rva < fpo.ulOffStart + fpo.cbProcSize) {
          if (local_direct) {
            return (PVOID)(ULONG_PTR)faddr;
          }
          AcquireSRWLockExclusive(&g_lock);
          SESSION *s2 = find_session(process);
          FPO_DATA *slot = s2 ? &s2->CachedFpoData : &g_fallback_fpo_data;
          *slot = fpo;
          ReleaseSRWLockExclusive(&g_lock);
          return slot;
        }
      }
    }
  }

  return nullptr;
}

DBGHELP PVOID WINAPI SymFunctionTableAccess64AccessRoutines(
    HANDLE process, DWORD64 addr_base,
    PREAD_PROCESS_MEMORY_ROUTINE64 read_cb,
    PGET_MODULE_BASE_ROUTINE64 modbase_cb)
{
  return lookup_pe_function_table(process, addr_base, read_cb, modbase_cb);
}

DBGHELP PVOID WINAPI SymFunctionTableAccess64(HANDLE process, DWORD64 address)
{
  return lookup_pe_function_table(process, address, nullptr, nullptr);
}

DBGHELP PVOID WINAPI SymFunctionTableAccess(HANDLE process, DWORD addr_base)
{
  return lookup_pe_function_table(process, (DWORD64)addr_base, nullptr,
                                  nullptr);
}

/* Export table reading for both local and remote modules. */
typedef struct EXPORT_ENTRY {
  DWORD64 Address;
  DWORD Ordinal;
  char Name[256];
} EXPORT_ENTRY;

static BOOL read_module_exports(HANDLE process, DWORD64 base,
                                EXPORT_ENTRY **out_list, DWORD *out_count)
{
  *out_list = nullptr;
  *out_count = 0;

  IMAGE_DOS_HEADER dos = {};
  if (!read_target_mem(process, base, &dos, sizeof(dos), nullptr) ||
      dos.e_magic != IMAGE_DOS_SIGNATURE) {
    return FALSE;
  }

  DWORD nt_sig = 0;
  IMAGE_FILE_HEADER fh = {};
  WORD magic = 0;
  DWORD64 nt_addr = base + (DWORD)dos.e_lfanew;
  if (!read_target_mem(process, nt_addr, &nt_sig, sizeof(nt_sig), nullptr) ||
      nt_sig != IMAGE_NT_SIGNATURE ||
      !read_target_mem(process, nt_addr + 4, &fh, sizeof(fh), nullptr) ||
      !read_target_mem(process, nt_addr + 4 + sizeof(fh), &magic, sizeof(magic),
                       nullptr)) {
    return FALSE;
  }

  IMAGE_DATA_DIRECTORY exp_dir = {};
  if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    IMAGE_NT_HEADERS64 nt64 = {};
    if (!read_target_mem(process, nt_addr, &nt64, sizeof(nt64), nullptr)) {
      return FALSE;
    }
    exp_dir = nt64.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  }
  else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    IMAGE_NT_HEADERS32 nt32 = {};
    if (!read_target_mem(process, nt_addr, &nt32, sizeof(nt32), nullptr)) {
      return FALSE;
    }
    exp_dir = nt32.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  }
  else {
    return FALSE;
  }

  if (!exp_dir.VirtualAddress || !exp_dir.Size) {
    return TRUE;
  }

  IMAGE_EXPORT_DIRECTORY ed = {};
  if (!read_target_mem(process, base + exp_dir.VirtualAddress, &ed, sizeof(ed),
                       nullptr)) {
    return FALSE;
  }
  if (!ed.NumberOfNames || ed.NumberOfNames > 65536) {
    return TRUE;
  }

  DWORD *funcs =
      HeapAlloc(GetProcessHeap(), 0, (SIZE_T)ed.NumberOfFunctions * 4);
  DWORD *names = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)ed.NumberOfNames * 4);
  WORD *ords = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)ed.NumberOfNames * 2);
  EXPORT_ENTRY *list =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                (SIZE_T)ed.NumberOfNames * sizeof(*list));
  if (!funcs || !names || !ords || !list) {
    HeapFree(GetProcessHeap(), 0, funcs);
    HeapFree(GetProcessHeap(), 0, names);
    HeapFree(GetProcessHeap(), 0, ords);
    HeapFree(GetProcessHeap(), 0, list);
    return FALSE;
  }

  BOOL ok =
      read_target_mem(process, base + ed.AddressOfFunctions, funcs,
                      ed.NumberOfFunctions * 4, nullptr) &&
      read_target_mem(process, base + ed.AddressOfNames, names,
                      ed.NumberOfNames * 4, nullptr) &&
      read_target_mem(process, base + ed.AddressOfNameOrdinals, ords,
                      ed.NumberOfNames * 2, nullptr);

  DWORD kept = 0;
  if (ok) {
    for (DWORD i = 0; i < ed.NumberOfNames; i++) {
      WORD ord = ords[i];
      if (ord >= ed.NumberOfFunctions) {
        continue;
      }
      DWORD rva = funcs[ord];
      if (!rva || (rva >= exp_dir.VirtualAddress &&
                   rva < exp_dir.VirtualAddress + exp_dir.Size)) {
        continue;
      }
      EXPORT_ENTRY *e = &list[kept];
      e->Address = base + rva;
      e->Ordinal = ed.Base + ord;
      DWORD nlen = 0;
      while (nlen + 1 < sizeof(e->Name)) {
        char ch = 0;
        if (!read_target_mem(process, base + names[i] + nlen, &ch, 1,
                             nullptr)) {
          break;
        }
        e->Name[nlen] = ch;
        if (!ch) {
          break;
        }
        nlen++;
      }
      e->Name[sizeof(e->Name) - 1] = 0;
      kept++;
    }
  }

  HeapFree(GetProcessHeap(), 0, funcs);
  HeapFree(GetProcessHeap(), 0, names);
  HeapFree(GetProcessHeap(), 0, ords);
  if (!ok) {
    HeapFree(GetProcessHeap(), 0, list);
    return FALSE;
  }
  *out_list = list;
  *out_count = kept;
  return TRUE;
}

static BOOL nearest_export(HANDLE process, DWORD64 base, DWORD64 address,
                           char name_out[256], DWORD64 *start)
{
  if (own_process(process)) {
    const BYTE *img = (const BYTE *)(ULONG_PTR)base;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)img;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
      return FALSE;
    }
    const IMAGE_NT_HEADERS *nt =
        (const IMAGE_NT_HEADERS *)(img + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
      return FALSE;
    }
    const IMAGE_DATA_DIRECTORY *dir =
        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir->VirtualAddress || !dir->Size) {
      return FALSE;
    }
    const IMAGE_EXPORT_DIRECTORY *ex =
        (const IMAGE_EXPORT_DIRECTORY *)(img + dir->VirtualAddress);
    const DWORD *functions = (const DWORD *)(img + ex->AddressOfFunctions);
    const DWORD *names = (const DWORD *)(img + ex->AddressOfNames);
    const WORD *ordinals = (const WORD *)(img + ex->AddressOfNameOrdinals);
    DWORD rva = (DWORD)(address - base);
    DWORD best = 0;
    const char *best_name = nullptr;
    for (DWORD i = 0; i < ex->NumberOfNames; i++) {
      DWORD f = functions[ordinals[i]];
      if (f >= dir->VirtualAddress && f < dir->VirtualAddress + dir->Size) {
        continue;
      }
      if (f <= rva && f >= best) {
        best = f;
        best_name = (const char *)(img + names[i]);
      }
    }
    if (!best_name) {
      return FALSE;
    }
    lstrcpynA(name_out, best_name, 256);
    *start = base + best;
    return TRUE;
  }

  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, base, &list, &count)) {
    return FALSE;
  }
  DWORD64 best = 0;
  DWORD best_idx = 0xFFFFFFFFu;
  for (DWORD i = 0; i < count; i++) {
    if (list[i].Address <= address && list[i].Address >= best) {
      best = list[i].Address;
      best_idx = i;
    }
  }
  if (best_idx == 0xFFFFFFFFu) {
    HeapFree(GetProcessHeap(), 0, list);
    return FALSE;
  }
  lstrcpynA(name_out, list[best_idx].Name, 256);
  *start = best;
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

static void fill_symbol_info_a(PSYMBOL_INFO sym, DWORD64 base, DWORD64 addr,
                               DWORD index, PCSTR name)
{
  ULONG max = sym->MaxNameLen;
  ULONG length = (ULONG)strlen(name);
  sym->TypeIndex = 0;
  sym->Index = index;
  sym->Size = 0;
  sym->ModBase = base;
  sym->Flags = SYMFLAG_EXPORT;
  sym->Value = 0;
  sym->Address = addr;
  sym->Register = 0;
  sym->Scope = 0;
  sym->Tag = SymTagPublicSymbol;
  sym->NameLen = length;
  if (max) {
    ULONG n = length < max - 1 ? length : max - 1;
    memcpy(sym->Name, name, n);
    sym->Name[n] = 0;
  }
}

static void fill_symbol_info_w(PSYMBOL_INFOW sym, DWORD64 base, DWORD64 addr,
                               DWORD index, PCSTR name_a)
{
  ULONG length = (ULONG)strlen(name_a);
  sym->TypeIndex = 0;
  sym->Index = index;
  sym->Size = 0;
  sym->ModBase = base;
  sym->Flags = SYMFLAG_EXPORT;
  sym->Value = 0;
  sym->Address = addr;
  sym->Register = 0;
  sym->Scope = 0;
  sym->Tag = SymTagPublicSymbol;
  sym->NameLen = length;
  if (sym->MaxNameLen) {
    ULONG n = length < sym->MaxNameLen - 1 ? length : sym->MaxNameLen - 1;
    MultiByteToWideChar(CP_ACP, 0, name_a, (int)n, sym->Name, (int)n);
    sym->Name[n] = 0;
  }
}

DBGHELP BOOL WINAPI SymFromAddr(HANDLE process, DWORD64 address,
                                PDWORD64 displacement, PSYMBOL_INFO symbol)
{
  DWORD64 base = SymGetModuleBase64(process, address);
  if (!base) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  char name[256];
  DWORD64 start = 0;
  if (!symbol || !nearest_export(process, base, address, name, &start)) {
    SetLastError(symbol ? ERROR_INVALID_ADDRESS : ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  fill_symbol_info_a(symbol, base, start, (DWORD)(start - base), name);
  if (displacement) {
    *displacement = address - start;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymFromAddrW(HANDLE process, DWORD64 address,
                                 PDWORD64 displacement, PSYMBOL_INFOW symbol)
{
  if (!symbol) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    SYMBOL_INFO info;
    BYTE storage[sizeof(SYMBOL_INFO) + 1024];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  u.info.MaxNameLen = 1024;
  if (!SymFromAddr(process, address, displacement, &u.info)) {
    return FALSE;
  }
  fill_symbol_info_w(symbol, u.info.ModBase, u.info.Address, u.info.Index,
                     u.info.Name);
  return TRUE;
}

DBGHELP BOOL WINAPI SymFromInlineContext(HANDLE process, DWORD64 address,
                                         ULONG inline_context,
                                         PDWORD64 displacement,
                                         PSYMBOL_INFO symbol)
{
  (void)inline_context;
  return SymFromAddr(process, address, displacement, symbol);
}

DBGHELP BOOL WINAPI SymFromInlineContextW(HANDLE process, DWORD64 address,
                                          ULONG inline_context,
                                          PDWORD64 displacement,
                                          PSYMBOL_INFOW symbol)
{
  (void)inline_context;
  return SymFromAddrW(process, address, displacement, symbol);
}

static BOOL collect_process_module_bases(HANDLE process, DWORD64 **out_bases,
                                         DWORD *out_count)
{
  *out_bases = nullptr;
  *out_count = 0;

  HMODULE mods[512];
  DWORD needed = 0;
  DWORD count = 0;
  if (K32EnumProcessModules(process, mods, sizeof(mods), &needed)) {
    count = needed / sizeof(HMODULE);
    if (count > RTL_NUMBER_OF(mods)) {
      count = RTL_NUMBER_OF(mods);
    }
  }

  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  DWORD sess_cnt = 0;
  for (MOD_ENTRY *m = s ? s->Modules : nullptr; m; m = m->Next) {
    sess_cnt++;
  }
  DWORD64 *bases =
      HeapAlloc(GetProcessHeap(), 0,
                (SIZE_T)(count + sess_cnt + 1) * sizeof(DWORD64));
  DWORD total = 0;
  if (bases) {
    for (DWORD i = 0; i < count; i++) {
      bases[total++] = (DWORD64)(ULONG_PTR)mods[i];
    }
    for (MOD_ENTRY *m = s ? s->Modules : nullptr; m; m = m->Next) {
      BOOL dup = FALSE;
      for (DWORD j = 0; j < total; j++) {
        if (bases[j] == m->Base) {
          dup = TRUE;
          break;
        }
      }
      if (!dup) {
        bases[total++] = m->Base;
      }
    }
  }
  ReleaseSRWLockShared(&g_lock);

  if (!bases) {
    return FALSE;
  }
  *out_bases = bases;
  *out_count = total;
  return TRUE;
}

static void module_short_name_a(HANDLE process, DWORD64 base, char out[64])
{
  out[0] = 0;
  WCHAR path[MAX_PATH] = {};
  if (own_process(process)) {
    GetModuleFileNameW((HMODULE)(ULONG_PTR)base, path, MAX_PATH);
  }
  else {
    K32GetModuleFileNameExW(process, (HMODULE)(ULONG_PTR)base, path, MAX_PATH);
  }
  if (!path[0]) {
    AcquireSRWLockShared(&g_lock);
    SESSION *s = find_session(process);
    MOD_ENTRY *m = find_mod_by_base(s, base);
    if (m) {
      lstrcpynW(path, m->ModuleName[0] ? m->ModuleName : m->ImageName,
                MAX_PATH);
    }
    ReleaseSRWLockShared(&g_lock);
  }
  if (path[0]) {
    WCHAR modw[32];
    extract_mod_name_w(path, modw);
    WideCharToMultiByte(CP_ACP, 0, modw, -1, out, 64, nullptr, nullptr);
  }
}

DBGHELP BOOL WINAPI SymFromName(HANDLE process, PCSTR name,
                                PSYMBOL_INFO symbol)
{
  if (!name || !name[0] || !symbol || symbol->SizeOfStruct < sizeof(*symbol)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  char mod_filter[64] = {};
  PCSTR sym_name = name;
  PCSTR bang = strchr(name, '!');
  if (bang) {
    SIZE_T mlen = (SIZE_T)(bang - name);
    if (mlen >= sizeof(mod_filter)) {
      mlen = sizeof(mod_filter) - 1;
    }
    memcpy(mod_filter, name, mlen);
    mod_filter[mlen] = 0;
    sym_name = bang + 1;
  }

  DWORD64 *bases = nullptr;
  DWORD bcount = 0;
  if (!collect_process_module_bases(process, &bases, &bcount)) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  BOOL case_sens = !(g_options & SYMOPT_CASE_INSENSITIVE);
  BOOL found = FALSE;
  for (DWORD i = 0; i < bcount && !found; i++) {
    if (mod_filter[0]) {
      char mname[64];
      module_short_name_a(process, bases[i], mname);
      if (!SymMatchStringA(mname, mod_filter, FALSE)) {
        continue;
      }
    }
    EXPORT_ENTRY *list = nullptr;
    DWORD ecount = 0;
    if (!read_module_exports(process, bases[i], &list, &ecount)) {
      continue;
    }
    for (DWORD k = 0; k < ecount; k++) {
      BOOL match = case_sens ? (strcmp(list[k].Name, sym_name) == 0)
                             : (lstrcmpiA(list[k].Name, sym_name) == 0);
      if (match) {
        fill_symbol_info_a(symbol, bases[i], list[k].Address, list[k].Ordinal,
                           list[k].Name);
        found = TRUE;
        break;
      }
    }
    HeapFree(GetProcessHeap(), 0, list);
  }

  HeapFree(GetProcessHeap(), 0, bases);
  if (!found) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymFromAddr64(HANDLE process, DWORD64 address,
                                        PDWORD64 displacement,
                                        PIMAGEHLP_SYMBOL64 symbol)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    SYMBOL_INFO info;
    BYTE storage[sizeof(SYMBOL_INFO) + 512];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  u.info.MaxNameLen = 512;
  if (!SymFromAddr(process, address, displacement, &u.info)) {
    return FALSE;
  }
  symbol->Address = u.info.Address;
  symbol->Size = u.info.Size;
  symbol->Flags = u.info.Flags;
  ULONG n = u.info.NameLen < symbol->MaxNameLength - 1
                ? u.info.NameLen
                : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, u.info.Name, n);
  symbol->Name[n] = 0;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymFromAddr(HANDLE process, DWORD address,
                                      PDWORD displacement,
                                      PIMAGEHLP_SYMBOL symbol)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    IMAGEHLP_SYMBOL64 wide;
    BYTE storage[sizeof(IMAGEHLP_SYMBOL64) + 512];
  } u = {};
  u.wide.SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
  u.wide.MaxNameLength = 512;
  DWORD64 shift = 0;
  if (!SymGetSymFromAddr64(process, address, &shift, &u.wide)) {
    return FALSE;
  }
  symbol->Address = (DWORD)u.wide.Address;
  symbol->Size = u.wide.Size;
  symbol->Flags = u.wide.Flags;
  DWORD length = (DWORD)strlen(u.wide.Name);
  DWORD n = length < symbol->MaxNameLength - 1 ? length
                                               : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, u.wide.Name, n);
  symbol->Name[n] = 0;
  if (displacement) {
    *displacement = (DWORD)shift;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymFromName64(HANDLE process, PCSTR name,
                                        PIMAGEHLP_SYMBOL64 symbol)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    SYMBOL_INFO info;
    BYTE storage[sizeof(SYMBOL_INFO) + 512];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  u.info.MaxNameLen = 512;
  if (!SymFromName(process, name, &u.info)) {
    return FALSE;
  }
  symbol->Address = u.info.Address;
  symbol->Size = u.info.Size;
  symbol->Flags = u.info.Flags;
  ULONG n = u.info.NameLen < symbol->MaxNameLength - 1
                ? u.info.NameLen
                : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, u.info.Name, n);
  symbol->Name[n] = 0;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymFromName(HANDLE process, PCSTR name,
                                      PIMAGEHLP_SYMBOL symbol)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    IMAGEHLP_SYMBOL64 s64;
    BYTE storage[sizeof(IMAGEHLP_SYMBOL64) + 512];
  } u = {};
  u.s64.SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
  u.s64.MaxNameLength = 512;
  if (!SymGetSymFromName64(process, name, &u.s64)) {
    return FALSE;
  }
  symbol->Address = (DWORD)u.s64.Address;
  symbol->Size = u.s64.Size;
  symbol->Flags = u.s64.Flags;
  DWORD len = (DWORD)strlen(u.s64.Name);
  DWORD n = len < symbol->MaxNameLength - 1 ? len : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, u.s64.Name, n);
  symbol->Name[n] = 0;
  return TRUE;
}

static BOOL step_symbol64(HANDLE process, PIMAGEHLP_SYMBOL64 symbol, BOOL next)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  DWORD64 base = SymGetModuleBase64(process, symbol->Address);
  if (!base) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, base, &list, &count)) {
    SetLastError(ERROR_INVALID_ADDRESS);
    return FALSE;
  }
  DWORD best_idx = 0xFFFFFFFFu;
  DWORD64 best_addr = next ? 0xFFFFFFFFFFFFFFFFull : 0;
  for (DWORD i = 0; i < count; i++) {
    DWORD64 a = list[i].Address;
    if (next) {
      if (a > symbol->Address && a < best_addr) {
        best_addr = a;
        best_idx = i;
      }
    }
    else {
      if (a < symbol->Address && a > best_addr) {
        best_addr = a;
        best_idx = i;
      }
    }
  }
  if (best_idx == 0xFFFFFFFFu) {
    HeapFree(GetProcessHeap(), 0, list);
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }
  symbol->Address = list[best_idx].Address;
  symbol->Size = 0;
  symbol->Flags = SYMFLAG_EXPORT;
  DWORD len = (DWORD)strlen(list[best_idx].Name);
  DWORD n = len < symbol->MaxNameLength - 1 ? len : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, list[best_idx].Name, n);
  symbol->Name[n] = 0;
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymNext64(HANDLE process, PIMAGEHLP_SYMBOL64 symbol)
{
  return step_symbol64(process, symbol, TRUE);
}

DBGHELP BOOL WINAPI SymGetSymPrev64(HANDLE process, PIMAGEHLP_SYMBOL64 symbol)
{
  return step_symbol64(process, symbol, FALSE);
}

static BOOL step_symbol32(HANDLE process, PIMAGEHLP_SYMBOL symbol, BOOL next)
{
  if (!symbol || symbol->SizeOfStruct < sizeof(*symbol) ||
      !symbol->MaxNameLength) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    IMAGEHLP_SYMBOL64 s64;
    BYTE storage[sizeof(IMAGEHLP_SYMBOL64) + 512];
  } u = {};
  u.s64.SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
  u.s64.Address = symbol->Address;
  u.s64.MaxNameLength = 512;
  if (!step_symbol64(process, &u.s64, next)) {
    return FALSE;
  }
  symbol->Address = (DWORD)u.s64.Address;
  symbol->Size = u.s64.Size;
  symbol->Flags = u.s64.Flags;
  DWORD len = (DWORD)strlen(u.s64.Name);
  DWORD n = len < symbol->MaxNameLength - 1 ? len : symbol->MaxNameLength - 1;
  memcpy(symbol->Name, u.s64.Name, n);
  symbol->Name[n] = 0;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymNext(HANDLE process, PIMAGEHLP_SYMBOL symbol)
{
  return step_symbol32(process, symbol, TRUE);
}

DBGHELP BOOL WINAPI SymGetSymPrev(HANDLE process, PIMAGEHLP_SYMBOL symbol)
{
  return step_symbol32(process, symbol, FALSE);
}

DBGHELP DWORD WINAPI UnDecorateSymbolName(PCSTR decorated, PSTR out, DWORD size,
                                          DWORD flags)
{
  (void)flags;
  if (!decorated || !out || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return 0;
  }
  if (decorated[0] != '?' || decorated[1] == '?' || decorated[1] == '$') {
    lstrcpynA(out, decorated, (int)size);
    return (DWORD)strlen(out);
  }
  const char *parts[32];
  int lengths[32];
  int n = 0;
  const char *p = decorated + 1;
  while (*p && *p != '@' && n < 32) {
    const char *at = strchr(p, '@');
    if (!at) {
      break;
    }
    parts[n] = p;
    lengths[n++] = (int)(at - p);
    p = at + 1;
  }
  DWORD used = 0;
  for (int i = n - 1; i >= 0; i--) {
    for (int k = 0; k < lengths[i] && used + 1 < size; k++) {
      out[used++] = parts[i][k];
    }
    if (i && used + 2 < size) {
      out[used++] = ':';
      out[used++] = ':';
    }
  }
  out[used] = 0;
  if (!n) {
    lstrcpynA(out, decorated, (int)size);
  }
  return (DWORD)strlen(out);
}

DBGHELP BOOL WINAPI SymUnDName64(PIMAGEHLP_SYMBOL64 symbol, PSTR out,
                                 DWORD size)
{
  if (!symbol || !out || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return UnDecorateSymbolName(symbol->Name, out, size, 0) != 0;
}

DBGHELP BOOL WINAPI SymUnDName(PIMAGEHLP_SYMBOL symbol, PSTR out, DWORD size)
{
  if (!symbol || !out || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return UnDecorateSymbolName(symbol->Name, out, size, 0) != 0;
}

/* Line lookup backed by PDB MSF 7.0 C13 line tables. */
static MOD_ENTRY *get_module_with_pdb(HANDLE process, DWORD64 addr)
{
  DWORD64 base = SymGetModuleBase64(process, addr);
  if (!base) {
    return nullptr;
  }
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  MOD_ENTRY *m = s ? ensure_mod_entry(s, process, base) : nullptr;
  if (m && !m->PdbAttempted) {
    try_load_pdb_for_module(s, process, m);
  }
  ReleaseSRWLockExclusive(&g_lock);
  return m;
}

static BOOL find_line_entry(PDB_LINE_TABLE *tbl, DWORD64 addr, DWORD *out_idx)
{
  if (!tbl || !tbl->EntryCount) {
    return FALSE;
  }
  if (addr < tbl->Entries[0].Address) {
    return FALSE;
  }
  DWORD lo = 0;
  DWORD hi = tbl->EntryCount;
  while (lo + 1 < hi) {
    DWORD mid = lo + (hi - lo) / 2;
    if (tbl->Entries[mid].Address <= addr) {
      lo = mid;
    }
    else {
      hi = mid;
    }
  }
  *out_idx = lo;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineFromAddr64(HANDLE process, DWORD64 address,
                                         PDWORD displacement,
                                         PIMAGEHLP_LINE64 line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  MOD_ENTRY *m = get_module_with_pdb(process, address);
  if (!m) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  DWORD idx = 0;
  BOOL ok = m->Lines && find_line_entry(m->Lines, address, &idx);
  if (ok) {
    PDB_LINE *e = &m->Lines->Entries[idx];
    line->Key = (PVOID)(ULONG_PTR)(idx + 1);
    line->LineNumber = e->LineNumber;
    line->FileName = m->Lines->Files[e->FileIndex].PathA;
    line->Address = e->Address;
    if (displacement) {
      *displacement = (DWORD)(address - e->Address);
    }
  }
  ReleaseSRWLockShared(&g_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_ADDRESS);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineFromAddrW64(HANDLE process, DWORD64 address,
                                          PDWORD displacement,
                                          PIMAGEHLP_LINEW64 line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  MOD_ENTRY *m = get_module_with_pdb(process, address);
  if (!m) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  DWORD idx = 0;
  BOOL ok = m->Lines && find_line_entry(m->Lines, address, &idx);
  if (ok) {
    PDB_LINE *e = &m->Lines->Entries[idx];
    line->Key = (PVOID)(ULONG_PTR)(idx + 1);
    line->LineNumber = e->LineNumber;
    line->FileName = m->Lines->Files[e->FileIndex].PathW;
    line->Address = e->Address;
    if (displacement) {
      *displacement = (DWORD)(address - e->Address);
    }
  }
  ReleaseSRWLockShared(&g_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_ADDRESS);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineFromAddr(HANDLE process, DWORD address,
                                       PDWORD displacement,
                                       PIMAGEHLP_LINE line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_LINE64 l64 = {.SizeOfStruct = sizeof(l64)};
  if (!SymGetLineFromAddr64(process, (DWORD64)address, displacement, &l64)) {
    return FALSE;
  }
  line->Key = l64.Key;
  line->LineNumber = l64.LineNumber;
  line->FileName = l64.FileName;
  line->Address = (DWORD)l64.Address;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineFromInlineContext(
    HANDLE process, DWORD64 addr, ULONG inline_context, DWORD64 mod_base,
    PDWORD displacement, PIMAGEHLP_LINE64 line)
{
  (void)inline_context;
  (void)mod_base;
  return SymGetLineFromAddr64(process, addr, displacement, line);
}

DBGHELP BOOL WINAPI SymGetLineFromInlineContextW(
    HANDLE process, DWORD64 addr, ULONG inline_context, DWORD64 mod_base,
    PDWORD displacement, PIMAGEHLP_LINEW64 line)
{
  (void)inline_context;
  (void)mod_base;
  return SymGetLineFromAddrW64(process, addr, displacement, line);
}

DBGHELP BOOL WINAPI SymGetLineFromName64(HANDLE process, PCSTR mod_name,
                                         PCSTR file_name, DWORD line_number,
                                         PLONG displacement,
                                         PIMAGEHLP_LINE64 line)
{
  if (!file_name || !line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  BOOL found = FALSE;
  for (MOD_ENTRY *m = s->Modules; m && !found; m = m->Next) {
    if (mod_name && mod_name[0]) {
      char mn[64];
      WideCharToMultiByte(CP_ACP, 0, m->ModuleName, -1, mn, sizeof(mn),
                          nullptr, nullptr);
      if (lstrcmpiA(mn, mod_name) != 0) {
        continue;
      }
    }
    if (!m->PdbAttempted) {
      try_load_pdb_for_module(s, process, m);
    }
    if (!m->Lines || !m->Lines->EntryCount) {
      continue;
    }
    DWORD best_idx = 0xFFFFFFFFu;
    LONG best_diff = 0x7FFFFFFF;
    for (DWORD i = 0; i < m->Lines->EntryCount; i++) {
      PDB_LINE *e = &m->Lines->Entries[i];
      if (!SymMatchFileName(m->Lines->Files[e->FileIndex].PathA, file_name,
                            nullptr, nullptr)) {
        continue;
      }
      LONG diff = (LONG)line_number - (LONG)e->LineNumber;
      LONG abs_diff = diff < 0 ? -diff : diff;
      if (abs_diff < best_diff) {
        best_diff = abs_diff;
        best_idx = i;
        if (abs_diff == 0) {
          break;
        }
      }
    }
    if (best_idx != 0xFFFFFFFFu) {
      PDB_LINE *e = &m->Lines->Entries[best_idx];
      line->Key = (PVOID)(ULONG_PTR)(best_idx + 1);
      line->LineNumber = e->LineNumber;
      line->FileName = m->Lines->Files[e->FileIndex].PathA;
      line->Address = e->Address;
      if (displacement) {
        *displacement = (LONG)line_number - (LONG)e->LineNumber;
      }
      found = TRUE;
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!found) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineFromName(HANDLE process, PCSTR mod_name,
                                       PCSTR file_name, DWORD line_number,
                                       PLONG displacement, PIMAGEHLP_LINE line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_LINE64 l64 = {.SizeOfStruct = sizeof(l64)};
  if (!SymGetLineFromName64(process, mod_name, file_name, line_number,
                            displacement, &l64)) {
    return FALSE;
  }
  line->Key = l64.Key;
  line->LineNumber = l64.LineNumber;
  line->FileName = l64.FileName;
  line->Address = (DWORD)l64.Address;
  return TRUE;
}

static BOOL step_line64(HANDLE process, PIMAGEHLP_LINE64 line, BOOL next)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  MOD_ENTRY *m = get_module_with_pdb(process, line->Address);
  if (!m) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  BOOL ok = FALSE;
  if (m->Lines && m->Lines->EntryCount) {
    DWORD idx = (DWORD)(ULONG_PTR)line->Key;
    if (idx > 0 && idx <= m->Lines->EntryCount) {
      idx--;
    }
    else if (!find_line_entry(m->Lines, line->Address, &idx)) {
      idx = 0xFFFFFFFFu;
    }
    if (idx != 0xFFFFFFFFu) {
      if (next && idx + 1 < m->Lines->EntryCount) {
        idx++;
        ok = TRUE;
      }
      else if (!next && idx > 0) {
        idx--;
        ok = TRUE;
      }
      if (ok) {
        PDB_LINE *e = &m->Lines->Entries[idx];
        line->Key = (PVOID)(ULONG_PTR)(idx + 1);
        line->LineNumber = e->LineNumber;
        line->FileName = m->Lines->Files[e->FileIndex].PathA;
        line->Address = e->Address;
      }
    }
  }
  ReleaseSRWLockShared(&g_lock);
  if (!ok) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLineNext64(HANDLE process, PIMAGEHLP_LINE64 line)
{
  return step_line64(process, line, TRUE);
}

DBGHELP BOOL WINAPI SymGetLinePrev64(HANDLE process, PIMAGEHLP_LINE64 line)
{
  return step_line64(process, line, FALSE);
}

DBGHELP BOOL WINAPI SymGetLineNext(HANDLE process, PIMAGEHLP_LINE line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_LINE64 l64 = {
      .SizeOfStruct = sizeof(l64),
      .Key = line->Key,
      .LineNumber = line->LineNumber,
      .FileName = line->FileName,
      .Address = line->Address,
  };
  if (!step_line64(process, &l64, TRUE)) {
    return FALSE;
  }
  line->Key = l64.Key;
  line->LineNumber = l64.LineNumber;
  line->FileName = l64.FileName;
  line->Address = (DWORD)l64.Address;
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetLinePrev(HANDLE process, PIMAGEHLP_LINE line)
{
  if (!line || line->SizeOfStruct < sizeof(*line)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_LINE64 l64 = {
      .SizeOfStruct = sizeof(l64),
      .Key = line->Key,
      .LineNumber = line->LineNumber,
      .FileName = line->FileName,
      .Address = line->Address,
  };
  if (!step_line64(process, &l64, FALSE)) {
    return FALSE;
  }
  line->Key = l64.Key;
  line->LineNumber = l64.LineNumber;
  line->FileName = l64.FileName;
  line->Address = (DWORD)l64.Address;
  return TRUE;
}

/* Inline trace and scope/context management. */
DBGHELP DWORD WINAPI SymAddrIncludeInlineTrace(HANDLE process, DWORD64 address)
{
  if (!process && !address) {
    return 0;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
  }
  SetLastError(ERROR_SUCCESS);
  return 0;
}

DBGHELP DWORD WINAPI SymCompareInlineTrace(
    HANDLE process, DWORD64 addr1, DWORD inline_ctx1, DWORD64 ret_addr1,
    DWORD64 addr2, DWORD64 ret_addr2)
{
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return SYM_INLINE_COMP_ERROR;
  }
  (void)inline_ctx1;
  if (addr1 == addr2 && ret_addr1 == ret_addr2) {
    return SYM_INLINE_COMP_IDENTICAL;
  }
  return SYM_INLINE_COMP_DIFFERENT;
}

DBGHELP BOOL WINAPI SymQueryInlineTrace(
    HANDLE process, DWORD64 start_addr, DWORD start_ctx, DWORD64 start_ret,
    DWORD64 cur_addr, LPDWORD cur_ctx, LPDWORD cur_frame_idx)
{
  if (!cur_ctx || !cur_frame_idx) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  (void)start_addr;
  (void)start_ctx;
  (void)start_ret;
  (void)cur_addr;
  *cur_ctx = INLINE_FRAME_CONTEXT_IGNORE;
  *cur_frame_idx = 0;
  return TRUE;
}

DBGHELP BOOL WINAPI SymSetContext(HANDLE process,
                                  PIMAGEHLP_STACK_FRAME stack_frame,
                                  PVOID context)
{
  (void)context;
  if (!stack_frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  BOOL same = s->HasContext &&
              memcmp(&s->CurrentFrame, stack_frame, sizeof(*stack_frame)) == 0;
  s->CurrentFrame = *stack_frame;
  s->HasContext = TRUE;
  s->ScopeAddr = stack_frame->InstructionOffset;
  ReleaseSRWLockExclusive(&g_lock);
  SetLastError(ERROR_SUCCESS);
  return !same;
}

DBGHELP BOOL WINAPI SymSetScopeFromInlineContext(HANDLE process,
                                                 ULONG64 address,
                                                 ULONG inline_context)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  s->ScopeAddr = address;
  s->ScopeInlineContext = inline_context;
  s->ScopeBase = SymGetModuleBase64(process, address);
  ReleaseSRWLockExclusive(&g_lock);
  if (!s->ScopeBase) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymSetScopeFromAddr(HANDLE process, ULONG64 address)
{
  return SymSetScopeFromInlineContext(process, address, 0);
}

DBGHELP BOOL WINAPI SymSetScopeFromIndex(HANDLE process, ULONG64 base_of_dll,
                                         DWORD index)
{
  if (!base_of_dll) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  s->ScopeBase = base_of_dll;
  s->ScopeIndex = index;
  ReleaseSRWLockExclusive(&g_lock);
  return TRUE;
}

/* Symbol and module enumeration. */
DBGHELP BOOL WINAPI SymEnumerateModules64(HANDLE process,
                                          PSYM_ENUMMODULES_CALLBACK64 callback,
                                          PVOID context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  DWORD64 *bases = nullptr;
  DWORD count = 0;
  if (!collect_process_module_bases(process, &bases, &count)) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    char name[64];
    module_short_name_a(process, bases[i], name);
    if (!callback(name, bases[i], context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, bases);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumerateModules(HANDLE process,
                                        PSYM_ENUMMODULES_CALLBACK callback,
                                        PVOID context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  DWORD64 *bases = nullptr;
  DWORD count = 0;
  if (!collect_process_module_bases(process, &bases, &count)) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    char name[64];
    module_short_name_a(process, bases[i], name);
    if (!callback(name, (ULONG)bases[i], context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, bases);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumSymbolsExW(
    HANDLE process, ULONG64 base_of_dll, PCWSTR mask,
    PSYM_ENUMERATESYMBOLS_CALLBACKW callback, PVOID user_context, DWORD options)
{
  (void)options;
  if (!callback) {
    return TRUE;
  }

  WCHAR mod_pat[64] = {};
  PCWSTR sym_pat = (mask && mask[0]) ? mask : L"*";
  PCWSTR bang = wcschr(sym_pat, L'!');
  if (bang) {
    SIZE_T mlen = (SIZE_T)(bang - sym_pat);
    if (mlen >= RTL_NUMBER_OF(mod_pat)) {
      mlen = RTL_NUMBER_OF(mod_pat) - 1;
    }
    memcpy(mod_pat, sym_pat, mlen * sizeof(WCHAR));
    mod_pat[mlen] = 0;
    sym_pat = bang + 1;
  }

  DWORD64 single_base = base_of_dll;
  DWORD64 *bases = &single_base;
  DWORD bcount = 1;
  BOOL free_bases = FALSE;
  if (!base_of_dll) {
    if (!collect_process_module_bases(process, &bases, &bcount)) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    free_bases = TRUE;
  }

  BOOL case_sens = !(g_options & SYMOPT_CASE_INSENSITIVE);
  BOOL keep_going = TRUE;
  for (DWORD i = 0; i < bcount && keep_going; i++) {
    if (mod_pat[0]) {
      char mn_a[64];
      WCHAR mn_w[64];
      module_short_name_a(process, bases[i], mn_a);
      MultiByteToWideChar(CP_ACP, 0, mn_a, -1, mn_w, RTL_NUMBER_OF(mn_w));
      if (!match_glob_w(mn_w, mod_pat, FALSE)) {
        continue;
      }
    }
    EXPORT_ENTRY *list = nullptr;
    DWORD ecount = 0;
    if (!read_module_exports(process, bases[i], &list, &ecount)) {
      continue;
    }
    for (DWORD k = 0; k < ecount && keep_going; k++) {
      WCHAR name_w[256];
      MultiByteToWideChar(CP_ACP, 0, list[k].Name, -1, name_w,
                          RTL_NUMBER_OF(name_w));
      if (!match_glob_w(name_w, sym_pat, case_sens)) {
        continue;
      }
      union {
        SYMBOL_INFOW info;
        BYTE storage[sizeof(SYMBOL_INFOW) + 512];
      } u = {};
      u.info.SizeOfStruct = sizeof(SYMBOL_INFOW);
      u.info.MaxNameLen = 256;
      fill_symbol_info_w(&u.info, bases[i], list[k].Address, list[k].Ordinal,
                         list[k].Name);
      if (!callback(&u.info, u.info.Size, user_context)) {
        keep_going = FALSE;
      }
    }
    HeapFree(GetProcessHeap(), 0, list);
  }

  if (free_bases) {
    HeapFree(GetProcessHeap(), 0, bases);
  }
  return TRUE;
}

typedef struct ENUM_ANSI_CTX {
  PSYM_ENUMERATESYMBOLS_CALLBACK Callback;
  PVOID UserContext;
} ENUM_ANSI_CTX;

static BOOL CALLBACK enum_sym_w_to_a(PSYMBOL_INFOW sym_w, ULONG size, PVOID ctx)
{
  ENUM_ANSI_CTX *c = ctx;
  union {
    SYMBOL_INFO info;
    BYTE storage[sizeof(SYMBOL_INFO) + 512];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  u.info.TypeIndex = sym_w->TypeIndex;
  u.info.Index = sym_w->Index;
  u.info.Size = sym_w->Size;
  u.info.ModBase = sym_w->ModBase;
  u.info.Flags = sym_w->Flags;
  u.info.Value = sym_w->Value;
  u.info.Address = sym_w->Address;
  u.info.Register = sym_w->Register;
  u.info.Scope = sym_w->Scope;
  u.info.Tag = sym_w->Tag;
  u.info.MaxNameLen = 512;
  int n = WideCharToMultiByte(CP_ACP, 0, sym_w->Name, -1, u.info.Name, 512,
                              nullptr, nullptr);
  u.info.NameLen = n > 0 ? (ULONG)(n - 1) : 0;
  return c->Callback(&u.info, size, c->UserContext);
}

DBGHELP BOOL WINAPI SymEnumSymbolsEx(HANDLE process, ULONG64 base_of_dll,
                                     PCSTR mask,
                                     PSYM_ENUMERATESYMBOLS_CALLBACK callback,
                                     PVOID user_context, DWORD options)
{
  if (!callback) {
    return TRUE;
  }
  WCHAR mask_w[512];
  if (mask) {
    MultiByteToWideChar(CP_ACP, 0, mask, -1, mask_w, RTL_NUMBER_OF(mask_w));
  }
  ENUM_ANSI_CTX ctx = {callback, user_context};
  return SymEnumSymbolsExW(process, base_of_dll, mask ? mask_w : nullptr,
                           enum_sym_w_to_a, &ctx, options);
}

DBGHELP BOOL WINAPI SymEnumSymbols(HANDLE process, ULONG64 base_of_dll,
                                   PCSTR mask,
                                   PSYM_ENUMERATESYMBOLS_CALLBACK callback,
                                   PVOID user_context)
{
  return SymEnumSymbolsEx(process, base_of_dll, mask, callback, user_context,
                          1);
}

DBGHELP BOOL WINAPI SymEnumSym(HANDLE process, ULONG64 base_of_dll,
                               PSYM_ENUMERATESYMBOLS_CALLBACK callback,
                               PVOID user_context)
{
  return SymEnumSymbolsEx(process, base_of_dll, nullptr, callback, user_context,
                          1);
}

DBGHELP BOOL WINAPI SymEnumSymbolsForAddr(
    HANDLE process, DWORD64 address, PSYM_ENUMERATESYMBOLS_CALLBACK callback,
    PVOID user_context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  union {
    SYMBOL_INFO info;
    BYTE storage[sizeof(SYMBOL_INFO) + 512];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFO);
  u.info.MaxNameLen = 512;
  DWORD64 disp = 0;
  if (!SymFromAddr(process, address, &disp, &u.info)) {
    return FALSE;
  }
  callback(&u.info, u.info.Size, user_context);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumerateSymbols64(HANDLE process, ULONG64 base_of_dll,
                                          PSYM_ENUMSYMBOLS_CALLBACK64 callback,
                                          PVOID user_context)
{
  if (!callback || !base_of_dll) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, base_of_dll, &list, &count)) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    if (!callback(list[i].Name, list[i].Address, 0, user_context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumerateSymbols(HANDLE process, ULONG base_of_dll,
                                        PSYM_ENUMSYMBOLS_CALLBACK callback,
                                        PVOID user_context)
{
  if (!callback || !base_of_dll) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, (ULONG64)base_of_dll, &list, &count)) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    if (!callback(list[i].Name, (ULONG)list[i].Address, 0, user_context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumerateSymbolsW64(
    HANDLE process, ULONG64 base_of_dll, PSYM_ENUMSYMBOLS_CALLBACKW64 callback,
    PVOID user_context)
{
  if (!callback || !base_of_dll) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, base_of_dll, &list, &count)) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    WCHAR name_w[256];
    MultiByteToWideChar(CP_ACP, 0, list[i].Name, -1, name_w,
                        RTL_NUMBER_OF(name_w));
    if (!callback(name_w, list[i].Address, 0, user_context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumerateSymbolsW(HANDLE process, ULONG base_of_dll,
                                         PSYM_ENUMSYMBOLS_CALLBACKW callback,
                                         PVOID user_context)
{
  if (!callback || !base_of_dll) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  EXPORT_ENTRY *list = nullptr;
  DWORD count = 0;
  if (!read_module_exports(process, (ULONG64)base_of_dll, &list, &count)) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    WCHAR name_w[256];
    MultiByteToWideChar(CP_ACP, 0, list[i].Name, -1, name_w,
                        RTL_NUMBER_OF(name_w));
    if (!callback(name_w, (ULONG)list[i].Address, 0, user_context)) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

/* Builtin primitive type table for SymEnumTypes and SymGetTypeInfo. */
typedef struct BUILTIN_TYPE {
  ULONG TypeId;
  ULONG BaseType;
  ULONG64 Length;
  PCWSTR NameW;
  PCSTR NameA;
} BUILTIN_TYPE;

static const BUILTIN_TYPE k_builtin_types[] = {
    {1, 1, 0, L"void", "void"},
    {2, 2, 1, L"char", "char"},
    {3, 3, 2, L"wchar_t", "wchar_t"},
    {4, 6, 4, L"int", "int"},
    {5, 7, 4, L"unsigned int", "unsigned int"},
    {6, 6, 8, L"__int64", "__int64"},
    {7, 7, 8, L"unsigned __int64", "unsigned __int64"},
    {8, 8, 4, L"float", "float"},
    {9, 8, 8, L"double", "double"},
    {10, 10, 1, L"bool", "bool"},
    {11, 13, 4, L"long", "long"},
    {12, 14, 4, L"unsigned long", "unsigned long"},
};

DBGHELP BOOL WINAPI SymEnumTypesByNameW(
    HANDLE process, ULONG64 base_of_dll, PCWSTR mask,
    PSYM_ENUMERATESYMBOLS_CALLBACKW callback, PVOID user_context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  PCWSTR pat = (mask && mask[0]) ? mask : L"*";
  BOOL case_sens = !(g_options & SYMOPT_CASE_INSENSITIVE);
  for (DWORD i = 0; i < RTL_NUMBER_OF(k_builtin_types); i++) {
    if (!match_glob_w(k_builtin_types[i].NameW, pat, case_sens)) {
      continue;
    }
    union {
      SYMBOL_INFOW info;
      BYTE storage[sizeof(SYMBOL_INFOW) + 128];
    } u = {};
    u.info.SizeOfStruct = sizeof(SYMBOL_INFOW);
    u.info.TypeIndex = k_builtin_types[i].TypeId;
    u.info.Index = k_builtin_types[i].TypeId;
    u.info.Size = (ULONG)k_builtin_types[i].Length;
    u.info.ModBase = base_of_dll;
    u.info.Tag = SymTagBaseType;
    u.info.MaxNameLen = 64;
    lstrcpynW(u.info.Name, k_builtin_types[i].NameW, 64);
    u.info.NameLen = (ULONG)wcslen(u.info.Name);
    if (!callback(&u.info, u.info.Size, user_context)) {
      break;
    }
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymEnumTypesW(HANDLE process, ULONG64 base_of_dll,
                                  PSYM_ENUMERATESYMBOLS_CALLBACKW callback,
                                  PVOID user_context)
{
  return SymEnumTypesByNameW(process, base_of_dll, nullptr, callback,
                             user_context);
}

DBGHELP BOOL WINAPI SymEnumTypesByName(HANDLE process, ULONG64 base_of_dll,
                                       PCSTR mask,
                                       PSYM_ENUMERATESYMBOLS_CALLBACK callback,
                                       PVOID user_context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR mask_w[256];
  if (mask) {
    MultiByteToWideChar(CP_ACP, 0, mask, -1, mask_w, RTL_NUMBER_OF(mask_w));
  }
  ENUM_ANSI_CTX ctx = {callback, user_context};
  return SymEnumTypesByNameW(process, base_of_dll, mask ? mask_w : nullptr,
                             enum_sym_w_to_a, &ctx);
}

DBGHELP BOOL WINAPI SymEnumTypes(HANDLE process, ULONG64 base_of_dll,
                                 PSYM_ENUMERATESYMBOLS_CALLBACK callback,
                                 PVOID user_context)
{
  return SymEnumTypesByName(process, base_of_dll, nullptr, callback,
                            user_context);
}

DBGHELP BOOL WINAPI SymGetTypeFromNameW(HANDLE process, ULONG64 base_of_dll,
                                        PCWSTR name, PSYMBOL_INFOW symbol)
{
  if (!name || !symbol || symbol->SizeOfStruct < sizeof(*symbol)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  for (DWORD i = 0; i < RTL_NUMBER_OF(k_builtin_types); i++) {
    if (lstrcmpiW(k_builtin_types[i].NameW, name) == 0) {
      symbol->TypeIndex = k_builtin_types[i].TypeId;
      symbol->Index = k_builtin_types[i].TypeId;
      symbol->Size = (ULONG)k_builtin_types[i].Length;
      symbol->ModBase = base_of_dll;
      symbol->Tag = SymTagBaseType;
      symbol->Flags = 0;
      symbol->Address = 0;
      symbol->NameLen = (ULONG)wcslen(k_builtin_types[i].NameW);
      if (symbol->MaxNameLen) {
        lstrcpynW(symbol->Name, k_builtin_types[i].NameW,
                  (int)symbol->MaxNameLen);
      }
      return TRUE;
    }
  }
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

DBGHELP BOOL WINAPI SymGetTypeFromName(HANDLE process, ULONG64 base_of_dll,
                                       PCSTR name, PSYMBOL_INFO symbol)
{
  if (!name || !symbol || symbol->SizeOfStruct < sizeof(*symbol)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR name_w[256];
  MultiByteToWideChar(CP_ACP, 0, name, -1, name_w, RTL_NUMBER_OF(name_w));
  union {
    SYMBOL_INFOW info;
    BYTE storage[sizeof(SYMBOL_INFOW) + 512];
  } u = {};
  u.info.SizeOfStruct = sizeof(SYMBOL_INFOW);
  u.info.MaxNameLen = 256;
  if (!SymGetTypeFromNameW(process, base_of_dll, name_w, &u.info)) {
    return FALSE;
  }
  symbol->TypeIndex = u.info.TypeIndex;
  symbol->Index = u.info.Index;
  symbol->Size = u.info.Size;
  symbol->ModBase = u.info.ModBase;
  symbol->Tag = u.info.Tag;
  symbol->Flags = u.info.Flags;
  symbol->Address = u.info.Address;
  symbol->NameLen = u.info.NameLen;
  if (symbol->MaxNameLen) {
    WideCharToMultiByte(CP_ACP, 0, u.info.Name, -1, symbol->Name,
                        (int)symbol->MaxNameLen, nullptr, nullptr);
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetTypeInfo(HANDLE process, DWORD64 mod_base,
                                   ULONG type_id, DWORD get_type, PVOID info)
{
  if (!info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  (void)mod_base;

  const BUILTIN_TYPE *bt = nullptr;
  for (DWORD i = 0; i < RTL_NUMBER_OF(k_builtin_types); i++) {
    if (k_builtin_types[i].TypeId == type_id) {
      bt = &k_builtin_types[i];
      break;
    }
  }
  if (!bt) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }

  switch (get_type) {
    case TI_GET_SYMTAG:
      *(DWORD *)info = SymTagBaseType;
      return TRUE;
    case TI_GET_SYMNAME: {
      SIZE_T bytes = (wcslen(bt->NameW) + 1) * sizeof(WCHAR);
      PWSTR copy = LocalAlloc(LMEM_FIXED, bytes);
      if (!copy) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
      }
      memcpy(copy, bt->NameW, bytes);
      *(PWSTR *)info = copy;
      return TRUE;
    }
    case TI_GET_LENGTH:
      *(ULONG64 *)info = bt->Length;
      return TRUE;
    case TI_GET_TYPE:
    case TI_GET_TYPEID:
    case TI_GET_SYMINDEX:
      *(DWORD *)info = bt->TypeId;
      return TRUE;
    case TI_GET_BASETYPE:
      *(DWORD *)info = bt->BaseType;
      return TRUE;
    case TI_GET_CHILDRENCOUNT:
    case TI_GET_COUNT:
    case TI_GET_OFFSET:
    case TI_GET_BITPOSITION:
    case TI_GET_NESTED:
      *(DWORD *)info = 0;
      return TRUE;
    case TI_GET_ADDRESS:
      *(ULONG64 *)info = 0;
      return TRUE;
    case TI_FINDCHILDREN: {
      TI_FINDCHILDREN_PARAMS *fp = info;
      fp->Count = 0;
      return TRUE;
    }
    default:
      SetLastError(ERROR_INVALID_FUNCTION);
      return FALSE;
  }
}

DBGHELP BOOL WINAPI SymGetTypeInfoEx(HANDLE process, DWORD64 mod_base,
                                     PIMAGEHLP_GET_TYPE_INFO_PARAMS params)
{
  if (!params || params->SizeOfStruct < sizeof(*params) || !params->TypeIds ||
      !params->ReqKinds || !params->ReqOffsets || !params->Buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  params->EntriesMatched = 0;
  params->EntriesFilled = 0;
  params->TagsFound = 0;
  params->AllReqsValid = 0;

  for (ULONG i = 0; i < params->NumIds; i++) {
    DWORD tag = 0;
    if (!SymGetTypeInfo(process, mod_base, params->TypeIds[i], TI_GET_SYMTAG,
                        &tag)) {
      continue;
    }
    if (params->TagFilter && !(params->TagFilter & (1ull << (tag & 63)))) {
      continue;
    }
    params->EntriesMatched++;
    params->TagsFound |= (1ull << (tag & 63));

    ULONG_PTR row_off = (ULONG_PTR)params->EntriesFilled * params->ReqStride;
    if (row_off + params->ReqStride > params->BufferSize) {
      break;
    }
    BYTE *row = (BYTE *)params->Buffer + row_off;
    ULONG64 valid_mask = 0;
    for (ULONG r = 0; r < params->NumReqs; r++) {
      if (SymGetTypeInfo(process, mod_base, params->TypeIds[i],
                         params->ReqKinds[r], row + params->ReqOffsets[r])) {
        if (r < 64) {
          valid_mask |= (1ull << r);
        }
      }
    }
    if (params->ReqsValid && params->EntriesFilled < params->NumReqsValid) {
      params->ReqsValid[params->EntriesFilled] = valid_mask;
    }
    params->AllReqsValid =
        params->EntriesFilled == 0 ? valid_mask
                                   : (params->AllReqsValid & valid_mask);
    params->EntriesFilled++;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

typedef struct WALK_ROUTINES {
  PREAD_PROCESS_MEMORY_ROUTINE64 Read64;
  PFUNCTION_TABLE_ACCESS_ROUTINE64 Table64;
  PGET_MODULE_BASE_ROUTINE64 Module64;
  PREAD_PROCESS_MEMORY_ROUTINE Read32;
  PFUNCTION_TABLE_ACCESS_ROUTINE Table32;
  PGET_MODULE_BASE_ROUTINE Module32;
} WALK_ROUTINES;

static BOOL walk_read_mem(HANDLE process, DWORD64 addr, PVOID buf, DWORD size,
                          const WALK_ROUTINES *r)
{
  if (!size) {
    return TRUE;
  }
  if (r && r->Read64) {
    DWORD got = 0;
    return r->Read64(process, addr, buf, size, &got) && got == size;
  }
  if (r && r->Read32) {
    DWORD got = 0;
    return r->Read32(process, (DWORD)addr, buf, size, &got) && got == size;
  }
  return read_target_mem(process, addr, buf, size, nullptr);
}

static PVOID walk_func_table(HANDLE process, DWORD64 addr,
                             const WALK_ROUTINES *r)
{
  if (r && r->Table64) {
    return r->Table64(process, addr);
  }
  if (r && r->Table32) {
    return r->Table32(process, (DWORD)addr);
  }
  if (r && (r->Read64 || r->Module64)) {
    return SymFunctionTableAccess64AccessRoutines(process, addr, r->Read64,
                                                  r->Module64);
  }
  return SymFunctionTableAccess64(process, addr);
}

/* Stack walks for local, remote, and callback-backed targets. */
static BOOL unwind_context(HANDLE process, CONTEXT *c, const WALK_ROUTINES *r)
{
  BOOL has_custom_read = r && (r->Read64 || r->Read32);
#ifdef __x86_64__
  if (!has_custom_read && own_process(process)) {
    ULONG64 base = 0;
    PVOID function = RtlLookupFunctionEntry(c->Rip, &base, nullptr);
    if (function) {
      PVOID data = nullptr;
      ULONG64 establisher = 0;
      RtlVirtualUnwind(0, base, c->Rip, function, c, &data, &establisher,
                       nullptr);
    }
    else {
      ULONG64 ret = 0;
      if (!walk_read_mem(process, c->Rsp, &ret, sizeof(ret), nullptr)) {
        return FALSE;
      }
      c->Rip = ret;
      c->Rsp += 8;
    }
    return c->Rip != 0;
  }
  ULONG64 pair[2] = {};
  if (c->Rbp && !(c->Rbp & 7) && c->Rbp >= c->Rsp &&
      walk_read_mem(process, c->Rbp, pair, sizeof(pair), r)) {
    c->Rip = pair[1];
    c->Rsp = c->Rbp + 16;
    c->Rbp = pair[0];
    return c->Rip != 0;
  }
  return FALSE;
#elif defined(__i386__)
  ULONG frame = c->Ebp;
  if (!frame || (frame & 3) || frame < c->Esp) {
    return FALSE;
  }
  if (!has_custom_read && own_process(process)) {
    PNT_TIB tib = (PNT_TIB)NtCurrentTeb();
    if (frame + 8 > (ULONG)(ULONG_PTR)tib->StackBase) {
      return FALSE;
    }
  }
  ULONG words[2] = {};
  if (!walk_read_mem(process, (DWORD64)frame, words, sizeof(words), r)) {
    return FALSE;
  }
  c->Eip = words[1];
  c->Esp = frame + 8;
  c->Ebp = words[0];
  return c->Eip != 0;
#else
  if (!has_custom_read && own_process(process)) {
    ULONG64 base = 0;
    ULONG64 stack = c->Sp;
    ULONG64 pc = c->Pc;
    ULONG64 lookup_pc =
        (c->ContextFlags & CONTEXT_UNWOUND_TO_CALL) ? pc - 4 : pc;
    PVOID function = RtlLookupFunctionEntry(lookup_pc, &base, nullptr);
    if (function) {
      PVOID data = nullptr;
      ULONG64 establisher = 0;
      RtlVirtualUnwind(0, base, pc, function, c, &data, &establisher, nullptr);
    }
    else {
      c->Pc = c->Lr;
      c->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
    }
    return c->Pc != 0 && (c->Sp > stack || (c->Sp == stack && c->Pc != pc));
  }
  ULONG64 pair[2] = {};
  if (c->Fp && !(c->Fp & 7) && c->Fp >= c->Sp &&
      walk_read_mem(process, c->Fp, pair, sizeof(pair), r)) {
    c->Pc = pair[1];
    c->Sp = c->Fp + 16;
    c->Fp = pair[0];
    return c->Pc != 0;
  }
  return FALSE;
#endif
}

static void fill_stack_frame64(HANDLE process, LPSTACKFRAME64 frame,
                               const CONTEXT *c, const WALK_ROUTINES *r)
{
#ifdef __x86_64__
  frame->AddrPC.Offset = c->Rip;
  frame->AddrStack.Offset = c->Rsp;
  frame->AddrFrame.Offset = c->Rbp;
#elif defined(__i386__)
  frame->AddrPC.Offset = c->Eip;
  frame->AddrStack.Offset = c->Esp;
  frame->AddrFrame.Offset = c->Ebp;
#else
  frame->AddrPC.Offset = c->Pc;
  frame->AddrStack.Offset = c->Sp;
  frame->AddrFrame.Offset = c->Fp;
#endif
  frame->AddrPC.Mode = AddrModeFlat;
  frame->AddrStack.Mode = AddrModeFlat;
  frame->AddrFrame.Mode = AddrModeFlat;
  frame->AddrReturn.Mode = AddrModeFlat;

  CONTEXT next = *c;
  frame->AddrReturn.Offset = 0;
  if (unwind_context(process, &next, r)) {
#if defined(__x86_64__)
    frame->AddrReturn.Offset = next.Rip;
#elif defined(__i386__)
    frame->AddrReturn.Offset = next.Eip;
#else
    frame->AddrReturn.Offset = next.Pc;
#endif
  }
}

static BOOL stack_walk_core(DWORD machine, HANDLE process, HANDLE thread,
                            LPSTACKFRAME64 frame, PVOID context,
                            const WALK_ROUTINES *r)
{
  (void)thread;
  if (!frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!context) {
    /* Walk x86 frame chain purely from STACKFRAME64 when context is omitted. */
    if (machine == IMAGE_FILE_MACHINE_I386) {
      if (frame->Reserved[0] != 1) {
        frame->Reserved[0] = 1;
        return frame->AddrPC.Offset != 0;
      }
      DWORD64 fp = frame->AddrFrame.Offset;
      if (!fp || (fp & 3)) {
        return FALSE;
      }
      ULONG words[2] = {};
      if (!walk_read_mem(process, fp, words, sizeof(words), r) || !words[1]) {
        return FALSE;
      }
      frame->AddrPC.Offset = words[1];
      frame->AddrStack.Offset = fp + 8;
      frame->AddrFrame.Offset = words[0];
      frame->AddrReturn.Offset = 0;
      ULONG next_w[2] = {};
      if (words[0] && !(words[0] & 3) &&
          walk_read_mem(process, words[0], next_w, sizeof(next_w), r)) {
        frame->AddrReturn.Offset = next_w[1];
      }
      frame->FuncTableEntry = walk_func_table(process, frame->AddrPC.Offset, r);
      return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (machine != NATIVE_MACHINE) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  CONTEXT *c = context;
  if (frame->Reserved[0] != 1) {
    frame->Reserved[0] = 1;
    fill_stack_frame64(process, frame, c, r);
    frame->FuncTableEntry = walk_func_table(process, frame->AddrPC.Offset, r);
    return frame->AddrPC.Offset != 0;
  }
  if (!unwind_context(process, c, r)) {
    return FALSE;
  }
  fill_stack_frame64(process, frame, c, r);
  frame->FuncTableEntry = walk_func_table(process, frame->AddrPC.Offset, r);
  return TRUE;
}

DBGHELP BOOL WINAPI StackWalk64(
    DWORD machine, HANDLE process, HANDLE thread, LPSTACKFRAME64 frame,
    PVOID context, PREAD_PROCESS_MEMORY_ROUTINE64 read_cb,
    PFUNCTION_TABLE_ACCESS_ROUTINE64 table_cb,
    PGET_MODULE_BASE_ROUTINE64 module_cb,
    PTRANSLATE_ADDRESS_ROUTINE64 translate_cb)
{
  (void)translate_cb;
  WALK_ROUTINES r = {.Read64 = read_cb,
                     .Table64 = table_cb,
                     .Module64 = module_cb};
  return stack_walk_core(machine, process, thread, frame, context, &r);
}

DBGHELP BOOL WINAPI StackWalk2(
    DWORD machine, HANDLE process, HANDLE thread, LPSTACKFRAME_EX frame,
    PVOID context, PREAD_PROCESS_MEMORY_ROUTINE64 read_cb,
    PFUNCTION_TABLE_ACCESS_ROUTINE64 table_cb,
    PGET_MODULE_BASE_ROUTINE64 module_cb,
    PTRANSLATE_ADDRESS_ROUTINE64 translate_cb,
    PGET_TARGET_ATTRIBUTE_VALUE64 get_attr_cb, DWORD flags)
{
  (void)translate_cb;
  (void)get_attr_cb;
  (void)flags;
  if (!frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WALK_ROUTINES r = {.Read64 = read_cb,
                     .Table64 = table_cb,
                     .Module64 = module_cb};
  BOOL ok = stack_walk_core(machine, process, thread, (LPSTACKFRAME64)frame,
                            context, &r);
  if (ok && frame->StackFrameSize >= sizeof(STACKFRAME_EX)) {
    frame->InlineFrameContext = INLINE_FRAME_CONTEXT_IGNORE;
  }
  return ok;
}

DBGHELP BOOL WINAPI StackWalkEx(
    DWORD machine, HANDLE process, HANDLE thread, LPSTACKFRAME_EX frame,
    PVOID context, PREAD_PROCESS_MEMORY_ROUTINE64 read_cb,
    PFUNCTION_TABLE_ACCESS_ROUTINE64 table_cb,
    PGET_MODULE_BASE_ROUTINE64 module_cb,
    PTRANSLATE_ADDRESS_ROUTINE64 translate_cb, DWORD flags)
{
  return StackWalk2(machine, process, thread, frame, context, read_cb, table_cb,
                    module_cb, translate_cb, nullptr, flags);
}

DBGHELP BOOL WINAPI StackWalk(
    DWORD machine, HANDLE process, HANDLE thread, LPSTACKFRAME frame,
    PVOID context, PREAD_PROCESS_MEMORY_ROUTINE read_cb,
    PFUNCTION_TABLE_ACCESS_ROUTINE table_cb,
    PGET_MODULE_BASE_ROUTINE module_cb, PTRANSLATE_ADDRESS_ROUTINE translate_cb)
{
  (void)translate_cb;
  if (!frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  STACKFRAME64 f64 = {};
  f64.AddrPC.Offset = frame->AddrPC.Offset;
  f64.AddrPC.Segment = frame->AddrPC.Segment;
  f64.AddrPC.Mode = frame->AddrPC.Mode;
  f64.AddrReturn.Offset = frame->AddrReturn.Offset;
  f64.AddrReturn.Segment = frame->AddrReturn.Segment;
  f64.AddrReturn.Mode = frame->AddrReturn.Mode;
  f64.AddrFrame.Offset = frame->AddrFrame.Offset;
  f64.AddrFrame.Segment = frame->AddrFrame.Segment;
  f64.AddrFrame.Mode = frame->AddrFrame.Mode;
  f64.AddrStack.Offset = frame->AddrStack.Offset;
  f64.AddrStack.Segment = frame->AddrStack.Segment;
  f64.AddrStack.Mode = frame->AddrStack.Mode;
  f64.FuncTableEntry = frame->FuncTableEntry;
  for (int i = 0; i < 4; i++) {
    f64.Params[i] = frame->Params[i];
  }
  f64.Far = frame->Far;
  f64.Virtual = frame->Virtual;
  for (int i = 0; i < 3; i++) {
    f64.Reserved[i] = frame->Reserved[i];
  }

  WALK_ROUTINES r = {.Read32 = read_cb,
                     .Table32 = table_cb,
                     .Module32 = module_cb};
  BOOL ok = stack_walk_core(machine, process, thread, &f64, context, &r);

  frame->AddrPC.Offset = (DWORD)f64.AddrPC.Offset;
  frame->AddrPC.Segment = f64.AddrPC.Segment;
  frame->AddrPC.Mode = f64.AddrPC.Mode;
  frame->AddrReturn.Offset = (DWORD)f64.AddrReturn.Offset;
  frame->AddrReturn.Segment = f64.AddrReturn.Segment;
  frame->AddrReturn.Mode = f64.AddrReturn.Mode;
  frame->AddrFrame.Offset = (DWORD)f64.AddrFrame.Offset;
  frame->AddrFrame.Segment = f64.AddrFrame.Segment;
  frame->AddrFrame.Mode = f64.AddrFrame.Mode;
  frame->AddrStack.Offset = (DWORD)f64.AddrStack.Offset;
  frame->AddrStack.Segment = f64.AddrStack.Segment;
  frame->AddrStack.Mode = f64.AddrStack.Mode;
  frame->FuncTableEntry = f64.FuncTableEntry;
  for (int i = 0; i < 4; i++) {
    frame->Params[i] = (DWORD)f64.Params[i];
  }
  frame->Far = f64.Far;
  frame->Virtual = f64.Virtual;
  for (int i = 0; i < 3; i++) {
    frame->Reserved[i] = (DWORD)f64.Reserved[i];
  }
  return ok;
}

/* Minidump generation. */
#define MINIDUMP_SIGNATURE 0x504D444D
#define MINIDUMP_VERSION 0xA793
#define ThreadListStream 3
#define ModuleListStream 4
#define MemoryListStream 5
#define ExceptionStream 6
#define SystemInfoStream 7
#define MiscInfoStream 15

#pragma pack(push, 4)
typedef struct _MINIDUMP_HEADER {
  ULONG32 Signature;
  ULONG32 Version;
  ULONG32 NumberOfStreams;
  ULONG32 StreamDirectoryRva;
  ULONG32 CheckSum;
  ULONG32 TimeDateStamp;
  ULONG64 Flags;
} MINIDUMP_HEADER;

typedef struct _MINIDUMP_LOCATION_DESCRIPTOR {
  ULONG32 DataSize;
  ULONG32 Rva;
} MINIDUMP_LOCATION_DESCRIPTOR;

typedef struct _MINIDUMP_DIRECTORY {
  ULONG32 StreamType;
  MINIDUMP_LOCATION_DESCRIPTOR Location;
} MINIDUMP_DIRECTORY;

typedef struct _MINIDUMP_SYSTEM_INFO {
  USHORT ProcessorArchitecture;
  USHORT ProcessorLevel;
  USHORT ProcessorRevision;
  UCHAR NumberOfProcessors;
  UCHAR ProductType;
  ULONG32 MajorVersion;
  ULONG32 MinorVersion;
  ULONG32 BuildNumber;
  ULONG32 PlatformId;
  ULONG32 CSDVersionRva;
  USHORT SuiteMask;
  USHORT Reserved2;
  ULONG64 ProcessorFeatures[2];
} MINIDUMP_SYSTEM_INFO;

typedef struct _VS_FIXEDFILEINFO_ {
  DWORD Fields[13];
} VS_FIXEDFILEINFO_;

typedef struct _MINIDUMP_MODULE {
  ULONG64 BaseOfImage;
  ULONG32 SizeOfImage;
  ULONG32 CheckSum;
  ULONG32 TimeDateStamp;
  ULONG32 ModuleNameRva;
  VS_FIXEDFILEINFO_ VersionInfo;
  MINIDUMP_LOCATION_DESCRIPTOR CvRecord;
  MINIDUMP_LOCATION_DESCRIPTOR MiscRecord;
  ULONG64 Reserved0;
  ULONG64 Reserved1;
} MINIDUMP_MODULE;

typedef struct _MINIDUMP_MEMORY_DESCRIPTOR {
  ULONG64 StartOfMemoryRange;
  MINIDUMP_LOCATION_DESCRIPTOR Memory;
} MINIDUMP_MEMORY_DESCRIPTOR;

typedef struct _MINIDUMP_THREAD {
  ULONG32 ThreadId;
  ULONG32 SuspendCount;
  ULONG32 PriorityClass;
  ULONG32 Priority;
  ULONG64 Teb;
  MINIDUMP_MEMORY_DESCRIPTOR Stack;
  MINIDUMP_LOCATION_DESCRIPTOR ThreadContext;
} MINIDUMP_THREAD;

typedef struct _MINIDUMP_MISC_INFO {
  ULONG32 SizeOfInfo;
  ULONG32 Flags1;
  ULONG32 ProcessId;
  ULONG32 ProcessCreateTime;
  ULONG32 ProcessUserTime;
  ULONG32 ProcessKernelTime;
} MINIDUMP_MISC_INFO;

typedef struct _MINIDUMP_EXCEPTION {
  ULONG32 ExceptionCode;
  ULONG32 ExceptionFlags;
  ULONG64 ExceptionRecord;
  ULONG64 ExceptionAddress;
  ULONG32 NumberParameters;
  ULONG32 __unusedAlignment;
  ULONG64 ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS];
} MINIDUMP_EXCEPTION;

typedef struct _MINIDUMP_EXCEPTION_STREAM {
  ULONG32 ThreadId;
  ULONG32 __alignment;
  MINIDUMP_EXCEPTION ExceptionRecord;
  MINIDUMP_LOCATION_DESCRIPTOR ThreadContext;
} MINIDUMP_EXCEPTION_STREAM;

typedef struct _MINIDUMP_EXCEPTION_INFORMATION {
  DWORD ThreadId;
  PEXCEPTION_POINTERS ExceptionPointers;
  BOOL ClientPointers;
} MINIDUMP_EXCEPTION_INFORMATION, *PMINIDUMP_EXCEPTION_INFORMATION;
#pragma pack(pop)

typedef struct DUMP {
  HANDLE File;
  ULONG32 Rva;
  BOOL Ok;
} DUMP;

static ULONG32 dump_put(DUMP *d, const void *data, ULONG32 size)
{
  ULONG32 at = d->Rva;
  DWORD written = 0;
  if (d->Ok && size &&
      (!WriteFile(d->File, data, size, &written, nullptr) || written != size)) {
    d->Ok = FALSE;
  }
  d->Rva += size;
  return at;
}

static ULONG32 dump_put_string(DUMP *d, PCWSTR text)
{
  ULONG32 bytes = (ULONG32)wcslen(text) * sizeof(WCHAR);
  ULONG32 at = dump_put(d, &bytes, sizeof(bytes));
  dump_put(d, text, bytes + sizeof(WCHAR));
  return at;
}

static BOOL dump_put_memory(DUMP *d, HANDLE process, ULONG64 start,
                            ULONG64 size, MINIDUMP_MEMORY_DESCRIPTOR *out)
{
  BYTE *buffer = size ? HeapAlloc(GetProcessHeap(), 0, (SIZE_T)size) : nullptr;
  SIZE_T got = 0;
  if (!buffer ||
      !ReadProcessMemory(process, (PCVOID)(ULONG_PTR)start, buffer,
                         (SIZE_T)size, &got) ||
      !got) {
    HeapFree(GetProcessHeap(), 0, buffer);
    return FALSE;
  }
  out->StartOfMemoryRange = start;
  out->Memory.DataSize = (ULONG32)got;
  out->Memory.Rva = dump_put(d, buffer, (ULONG32)got);
  HeapFree(GetProcessHeap(), 0, buffer);
  return TRUE;
}

static DWORD *process_threads(DWORD pid, ULONG *count)
{
  *count = 0;
  ULONG size = 1 << 16;
  BYTE *info = nullptr;
  NTSTATUS status;
  for (;;) {
    info = HeapAlloc(GetProcessHeap(), 0, size);
    if (!info) {
      return nullptr;
    }
    status = NtQuerySystemInformation(SystemProcessInformation, info, size,
                                      &size);
    if (status != STATUS_INFO_LENGTH_MISMATCH) {
      break;
    }
    HeapFree(GetProcessHeap(), 0, info);
    size += 1 << 16;
  }
  DWORD *ids = nullptr;
  if (NT_SUCCESS(status)) {
    for (SYSTEM_PROCESS_INFORMATION *p = (SYSTEM_PROCESS_INFORMATION *)info;;
         p = (SYSTEM_PROCESS_INFORMATION *)((BYTE *)p + p->NextEntryOffset)) {
      if ((DWORD)(ULONG_PTR)p->UniqueProcessId == pid) {
        ULONG cap = p->NumberOfThreads ? p->NumberOfThreads : 1;
        ids = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(DWORD));
        SYSTEM_THREAD_INFORMATION *t = (SYSTEM_THREAD_INFORMATION *)(p + 1);
        for (ULONG i = 0; ids && i < p->NumberOfThreads; i++) {
          ids[(*count)++] = (DWORD)(ULONG_PTR)t[i].ClientId.UniqueThread;
        }
        break;
      }
      if (!p->NextEntryOffset) {
        break;
      }
    }
  }
  HeapFree(GetProcessHeap(), 0, info);
  return ids;
}

DBGHELP BOOL WINAPI MiniDumpWriteDump(HANDLE process, DWORD process_id,
                                      HANDLE file, DWORD type,
                                      PMINIDUMP_EXCEPTION_INFORMATION exception,
                                      PVOID user_streams, PVOID callback)
{
  (void)user_streams;
  (void)callback;
  if (!process_id) {
    process_id = GetProcessId(process);
  }
  if (SetFilePointer(file, 0, nullptr, FILE_BEGIN) ==
      INVALID_SET_FILE_POINTER) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  BOOL self = process_id == GetCurrentProcessId();

  EXCEPTION_RECORD record = {};
  CONTEXT exception_context = {};
  BOOL have_record = FALSE;
  BOOL have_context = FALSE;
  DWORD exception_thread = 0;
  if (exception) {
    exception_thread = exception->ThreadId;
    EXCEPTION_POINTERS pointers = {};
    BOOL ok = TRUE;
    if (exception->ClientPointers) {
      ok = exception->ExceptionPointers &&
           ReadProcessMemory(process, exception->ExceptionPointers, &pointers,
                             sizeof(pointers), nullptr);
    }
    else if (exception->ExceptionPointers) {
      pointers = *exception->ExceptionPointers;
    }
    if (ok && pointers.ExceptionRecord) {
      if (exception->ClientPointers) {
        have_record = ReadProcessMemory(process, pointers.ExceptionRecord,
                                        &record, sizeof(record), nullptr);
      }
      else {
        record = *pointers.ExceptionRecord;
        have_record = TRUE;
      }
    }
    if (ok && pointers.ContextRecord) {
      if (exception->ClientPointers) {
        have_context = ReadProcessMemory(process, pointers.ContextRecord,
                                         &exception_context,
                                         sizeof(exception_context), nullptr);
      }
      else {
        exception_context = *pointers.ContextRecord;
        have_context = TRUE;
      }
    }
  }

  DUMP d = {file, 0, TRUE};
  enum { STREAMS = 6 };
  MINIDUMP_HEADER header = {MINIDUMP_SIGNATURE,
                            MINIDUMP_VERSION,
                            STREAMS,
                            sizeof(MINIDUMP_HEADER),
                            0,
                            0,
                            type};
  LARGE_INTEGER now = {};
  NtQuerySystemTime(&now);
  header.TimeDateStamp = (ULONG32)(now.QuadPart / 10000000 - 11644473600ll);
  dump_put(&d, &header, sizeof(header));
  MINIDUMP_DIRECTORY directory[STREAMS] = {};
  ULONG32 directory_rva = dump_put(&d, directory, sizeof(directory));
  ULONG32 streams = 0;

  SYSTEM_INFO si = {};
  GetSystemInfo(&si);
  RTL_OSVERSIONINFOEXW version = {sizeof(version)};
  RtlGetVersion(&version);
  MINIDUMP_SYSTEM_INFO sys = {};
  sys.ProcessorArchitecture = si.wProcessorArchitecture;
  sys.ProcessorLevel = si.wProcessorLevel;
  sys.ProcessorRevision = si.wProcessorRevision;
  sys.NumberOfProcessors = (UCHAR)si.dwNumberOfProcessors;
  sys.ProductType = 1;
  sys.MajorVersion = version.dwMajorVersion;
  sys.MinorVersion = version.dwMinorVersion;
  sys.BuildNumber = version.dwBuildNumber;
  sys.PlatformId = 2;
  sys.CSDVersionRva = dump_put_string(&d, L"");
  directory[streams++] = (MINIDUMP_DIRECTORY){
      SystemInfoStream, {sizeof(sys), dump_put(&d, &sys, sizeof(sys))}};

  MINIDUMP_MISC_INFO misc = {sizeof(misc), 1, process_id};
  FILETIME created, exited, kernel, user;
  if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
    misc.Flags1 |= 2;
    ULONG64 c64 =
        ((ULONG64)created.dwHighDateTime << 32) | created.dwLowDateTime;
    ULONG64 u64 = ((ULONG64)user.dwHighDateTime << 32) | user.dwLowDateTime;
    ULONG64 k64 = ((ULONG64)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
    misc.ProcessCreateTime = (ULONG32)((c64 / 10000000) - 11644473600ull);
    misc.ProcessUserTime = (ULONG32)(u64 / 10000000);
    misc.ProcessKernelTime = (ULONG32)(k64 / 10000000);
  }
  directory[streams++] = (MINIDUMP_DIRECTORY){
      MiscInfoStream, {sizeof(misc), dump_put(&d, &misc, sizeof(misc))}};

  ULONG thread_count = 0;
  DWORD *ids = process_threads(process_id, &thread_count);
  ULONG tcap = thread_count ? thread_count : 1;
  MINIDUMP_THREAD *threads =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, tcap * sizeof(*threads));
  MINIDUMP_MEMORY_DESCRIPTOR *stacks =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, tcap * sizeof(*stacks));
  ULONG written = 0;
  ULONG stack_count = 0;
  for (ULONG i = 0; ids && threads && stacks && i < thread_count; i++) {
    HANDLE thread = OpenThread(
        THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
        FALSE, ids[i]);
    if (!thread) {
      continue;
    }
    BOOL current = self && ids[i] == GetCurrentThreadId();
    DWORD suspended = current ? 0 : SuspendThread(thread);
    CONTEXT context;
    memset(&context, 0, sizeof(context));
#ifdef __x86_64__
    context.ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
#else
    context.ContextFlags = CONTEXT_FULL;
#endif
    BOOL have = FALSE;
    if (ids[i] == exception_thread && have_context) {
      context = exception_context;
      have = TRUE;
    }
    else if (current) {
      RtlCaptureContext(&context);
      have = TRUE;
    }
    else {
      have = GetThreadContext(thread, &context);
    }
    MINIDUMP_THREAD *t = &threads[written];
    t->ThreadId = ids[i];
    t->SuspendCount = suspended == (DWORD)-1 ? 0 : suspended;
    t->Priority = (ULONG32)GetThreadPriority(thread);
    t->PriorityClass = GetPriorityClass(process);
    THREAD_BASIC_INFORMATION basic = {};
    NT_TIB tib = {};
    if (NT_SUCCESS(NtQueryInformationThread(thread, ThreadBasicInformation,
                                            &basic, sizeof(basic), nullptr))) {
      t->Teb = (ULONG64)(ULONG_PTR)basic.TebBaseAddress;
      ReadProcessMemory(process, basic.TebBaseAddress, &tib, sizeof(tib),
                        nullptr);
    }
    if (have) {
      t->ThreadContext.DataSize = sizeof(context);
      t->ThreadContext.Rva = dump_put(&d, &context, sizeof(context));
#if defined(__x86_64__)
      ULONG64 sp = context.Rsp & ~15ull;
#elif defined(__aarch64__)
      ULONG64 sp = context.Sp & ~15ull;
#else
      ULONG64 sp = context.Esp & ~15ull;
#endif
      ULONG64 base = (ULONG64)(ULONG_PTR)tib.StackBase;
      if (sp && base > sp && base - sp <= (16u << 20) &&
          dump_put_memory(&d, process, sp, base - sp, &t->Stack)) {
        stacks[stack_count++] = t->Stack;
      }
    }
    if (!current && suspended != (DWORD)-1) {
      ResumeThread(thread);
    }
    CloseHandle(thread);
    written++;
  }
  ULONG32 threads_rva = dump_put(&d, &written, sizeof(written));
  if (threads) {
    dump_put(&d, threads, written * sizeof(*threads));
  }
  directory[streams++] = (MINIDUMP_DIRECTORY){
      ThreadListStream,
      {sizeof(written) + written * sizeof(MINIDUMP_THREAD), threads_rva}};
  ULONG32 memory_rva = dump_put(&d, &stack_count, sizeof(stack_count));
  if (stacks) {
    dump_put(&d, stacks, stack_count * sizeof(*stacks));
  }
  directory[streams++] = (MINIDUMP_DIRECTORY){
      MemoryListStream,
      {sizeof(stack_count) + stack_count * sizeof(MINIDUMP_MEMORY_DESCRIPTOR),
       memory_rva}};
  HeapFree(GetProcessHeap(), 0, threads);
  HeapFree(GetProcessHeap(), 0, stacks);
  HeapFree(GetProcessHeap(), 0, ids);

  HMODULE modules[512];
  DWORD needed = 0;
  if (!K32EnumProcessModules(process, modules, sizeof(modules), &needed)) {
    needed = 0;
  }
  ULONG32 count = needed / sizeof(HMODULE);
  if (count > RTL_NUMBER_OF(modules)) {
    count = RTL_NUMBER_OF(modules);
  }
  MINIDUMP_MODULE *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                    (count ? count : 1) * sizeof(*list));
  if (!list) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  ULONG32 kept = 0;
  for (ULONG32 i = 0; i < count; i++) {
    BYTE *base = (BYTE *)modules[i];
    IMAGE_DOS_HEADER dos = {};
    IMAGE_NT_HEADERS nt = {};
    if (!ReadProcessMemory(process, base, &dos, sizeof(dos), nullptr) ||
        !ReadProcessMemory(process, base + dos.e_lfanew, &nt, sizeof(nt),
                           nullptr)) {
      continue;
    }
    WCHAR path[MAX_PATH];
    if (!K32GetModuleFileNameExW(process, modules[i], path, MAX_PATH)) {
      path[0] = 0;
    }
    list[kept].BaseOfImage = (ULONG64)(ULONG_PTR)base;
    list[kept].SizeOfImage = nt.OptionalHeader.SizeOfImage;
    list[kept].CheckSum = nt.OptionalHeader.CheckSum;
    list[kept].TimeDateStamp = nt.FileHeader.TimeDateStamp;
    list[kept].ModuleNameRva = dump_put_string(&d, path);
    kept++;
  }
  ULONG32 modules_rva = dump_put(&d, &kept, sizeof(kept));
  dump_put(&d, list, kept * sizeof(*list));
  HeapFree(GetProcessHeap(), 0, list);
  directory[streams++] = (MINIDUMP_DIRECTORY){
      ModuleListStream,
      {sizeof(kept) + kept * sizeof(MINIDUMP_MODULE), modules_rva}};

  if (exception) {
    MINIDUMP_EXCEPTION_STREAM e = {};
    e.ThreadId = exception_thread;
    if (have_record) {
      e.ExceptionRecord.ExceptionCode = record.ExceptionCode;
      e.ExceptionRecord.ExceptionFlags = record.ExceptionFlags;
      e.ExceptionRecord.ExceptionAddress =
          (ULONG64)(ULONG_PTR)record.ExceptionAddress;
      e.ExceptionRecord.NumberParameters = record.NumberParameters;
      for (DWORD i = 0;
           i < record.NumberParameters && i < EXCEPTION_MAXIMUM_PARAMETERS;
           i++) {
        e.ExceptionRecord.ExceptionInformation[i] =
            record.ExceptionInformation[i];
      }
    }
    if (have_context) {
      e.ThreadContext.DataSize = sizeof(CONTEXT);
      e.ThreadContext.Rva =
          dump_put(&d, &exception_context, sizeof(CONTEXT));
    }
    directory[streams++] = (MINIDUMP_DIRECTORY){
        ExceptionStream, {sizeof(e), dump_put(&d, &e, sizeof(e))}};
  }

  LONG end = (LONG)d.Rva;
  header.NumberOfStreams = streams;
  SetFilePointer(file, 0, nullptr, FILE_BEGIN);
  d.Rva = 0;
  dump_put(&d, &header, sizeof(header));
  SetFilePointer(file, (LONG)directory_rva, nullptr, FILE_BEGIN);
  d.Rva = directory_rva;
  dump_put(&d, directory, sizeof(directory));
  SetFilePointer(file, end, nullptr, FILE_BEGIN);
  return d.Ok;
}

/* Module information, loading, unloading, and loaded module enumeration. */
DBGHELP BOOL WINAPI SymGetModuleInfoW64(HANDLE process, DWORD64 address,
                                        IMAGEHLP_MODULEW64 *info)
{
  if (!info ||
      info->SizeOfStruct < offsetof(IMAGEHLP_MODULEW64, LoadedPdbName)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  DWORD64 module = SymGetModuleBase64(process, address);
  if (!module) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
  }
  BYTE *base = (BYTE *)(ULONG_PTR)module;
  IMAGE_NT_HEADERS *nt =
      (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
  DWORD size = info->SizeOfStruct > sizeof(*info) ? sizeof(*info)
                                                  : info->SizeOfStruct;
  memset((BYTE *)info + sizeof(DWORD), 0, size - sizeof(DWORD));
  info->BaseOfImage = module;
  info->ImageSize = nt->OptionalHeader.SizeOfImage;
  info->TimeDateStamp = nt->FileHeader.TimeDateStamp;
  info->CheckSum = nt->OptionalHeader.CheckSum;
  info->SymType = SymExport;

  WCHAR path[MAX_PATH] = {};
  if (own_process(process)) {
    GetModuleFileNameW((HMODULE)base, path, MAX_PATH);
  }
  else {
    K32GetModuleFileNameExW(process, (HMODULE)base, path, MAX_PATH);
  }
  if (path[0]) {
    lstrcpynW(info->ImageName, path, 256);
    lstrcpynW(info->LoadedImageName, path, 256);
    extract_mod_name_w(path, info->ModuleName);
  }

  IMAGE_DATA_DIRECTORY *exports =
      &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (exports->VirtualAddress && exports->Size) {
    info->NumSyms =
        ((IMAGE_EXPORT_DIRECTORY *)(base + exports->VirtualAddress))
            ->NumberOfNames;
  }

  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  MOD_ENTRY *m = find_mod_by_base(s, module);
  if (m && m->Lines) {
    info->SymType = SymPdb;
    if (size >= offsetof(IMAGEHLP_MODULEW64, CVSig)) {
      lstrcpynW(info->LoadedPdbName, m->LoadedPdbName, 256);
    }
    if (size >= offsetof(IMAGEHLP_MODULEW64, GlobalSymbols)) {
      info->LineNumbers = m->Lines->EntryCount != 0;
    }
  }
  ReleaseSRWLockShared(&g_lock);

  if (size < offsetof(IMAGEHLP_MODULEW64, CVSig)) {
    return TRUE;
  }
  DWORD cv_size = 0;
  const CV_INFO_PDB70 *cv = codeview_from_mapped(base, &cv_size);
  if (cv) {
    info->CVSig = cv->CvSignature;
    MultiByteToWideChar(CP_UTF8, 0, cv->PdbFileName, -1, info->CVData,
                        RTL_NUMBER_OF(info->CVData));
    if (size >= offsetof(IMAGEHLP_MODULEW64, PdbUnmatched)) {
      info->PdbSig70 = cv->Signature;
      info->PdbAge = cv->Age;
    }
  }
  if (size >= offsetof(IMAGEHLP_MODULEW64, Reserved)) {
    info->Publics = info->NumSyms != 0;
    info->MachineType = nt->FileHeader.Machine;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetModuleInfo64(HANDLE process, DWORD64 address,
                                       IMAGEHLP_MODULE64 *info)
{
  if (!info ||
      info->SizeOfStruct < offsetof(IMAGEHLP_MODULE64, LoadedPdbName)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_MODULEW64 wide = {.SizeOfStruct = sizeof(wide)};
  if (!SymGetModuleInfoW64(process, address, &wide)) {
    return FALSE;
  }
  DWORD size = info->SizeOfStruct > sizeof(*info) ? sizeof(*info)
                                                  : info->SizeOfStruct;
  memset((BYTE *)info + sizeof(DWORD), 0, size - sizeof(DWORD));
  info->BaseOfImage = wide.BaseOfImage;
  info->ImageSize = wide.ImageSize;
  info->TimeDateStamp = wide.TimeDateStamp;
  info->CheckSum = wide.CheckSum;
  info->NumSyms = wide.NumSyms;
  info->SymType = wide.SymType;
  WideCharToMultiByte(CP_ACP, 0, wide.ModuleName, -1, info->ModuleName, 32,
                      nullptr, nullptr);
  WideCharToMultiByte(CP_ACP, 0, wide.ImageName, -1, info->ImageName, 256,
                      nullptr, nullptr);
  WideCharToMultiByte(CP_ACP, 0, wide.LoadedImageName, -1,
                      info->LoadedImageName, 256, nullptr, nullptr);
  if (size >= offsetof(IMAGEHLP_MODULE64, CVSig)) {
    WideCharToMultiByte(CP_ACP, 0, wide.LoadedPdbName, -1, info->LoadedPdbName,
                        256, nullptr, nullptr);
  }
  if (size >= offsetof(IMAGEHLP_MODULE64, PdbSig)) {
    info->CVSig = wide.CVSig;
    WideCharToMultiByte(CP_ACP, 0, wide.CVData, -1, info->CVData,
                        sizeof(info->CVData), nullptr, nullptr);
  }
  if (size >= offsetof(IMAGEHLP_MODULE64, PdbUnmatched)) {
    info->PdbSig70 = wide.PdbSig70;
    info->PdbAge = wide.PdbAge;
  }
  if (size >= offsetof(IMAGEHLP_MODULE64, GlobalSymbols)) {
    info->LineNumbers = wide.LineNumbers;
  }
  if (size >= offsetof(IMAGEHLP_MODULE64, Reserved)) {
    info->Publics = wide.Publics;
    info->MachineType = wide.MachineType;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetModuleInfo(HANDLE process, DWORD address,
                                     PIMAGEHLP_MODULE info)
{
  if (!info || info->SizeOfStruct < sizeof(*info)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_MODULE64 wide = {.SizeOfStruct = sizeof(wide)};
  if (!SymGetModuleInfo64(process, (DWORD64)address, &wide)) {
    return FALSE;
  }
  memset((BYTE *)info + sizeof(DWORD), 0, sizeof(*info) - sizeof(DWORD));
  info->BaseOfImage = (DWORD)wide.BaseOfImage;
  info->ImageSize = wide.ImageSize;
  info->TimeDateStamp = wide.TimeDateStamp;
  info->CheckSum = wide.CheckSum;
  info->NumSyms = wide.NumSyms;
  info->SymType = wide.SymType;
  memcpy(info->ModuleName, wide.ModuleName, sizeof(info->ModuleName));
  memcpy(info->ImageName, wide.ImageName, sizeof(info->ImageName));
  memcpy(info->LoadedImageName, wide.LoadedImageName,
         sizeof(info->LoadedImageName));
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetModuleInfoW(HANDLE process, DWORD address,
                                      PIMAGEHLP_MODULEW info)
{
  if (!info || info->SizeOfStruct < sizeof(*info)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  IMAGEHLP_MODULEW64 wide = {.SizeOfStruct = sizeof(wide)};
  if (!SymGetModuleInfoW64(process, (DWORD64)address, &wide)) {
    return FALSE;
  }
  memset((BYTE *)info + sizeof(DWORD), 0, sizeof(*info) - sizeof(DWORD));
  info->BaseOfImage = (DWORD)wide.BaseOfImage;
  info->ImageSize = wide.ImageSize;
  info->TimeDateStamp = wide.TimeDateStamp;
  info->CheckSum = wide.CheckSum;
  info->NumSyms = wide.NumSyms;
  info->SymType = wide.SymType;
  memcpy(info->ModuleName, wide.ModuleName, sizeof(info->ModuleName));
  memcpy(info->ImageName, wide.ImageName, sizeof(info->ImageName));
  memcpy(info->LoadedImageName, wide.LoadedImageName,
         sizeof(info->LoadedImageName));
  return TRUE;
}

DBGHELP DWORD64 WINAPI SymLoadModuleExW(HANDLE process, HANDLE file,
                                        PCWSTR image, PCWSTR module,
                                        DWORD64 base, DWORD size, PVOID data,
                                        DWORD flags)
{
  (void)file;
  (void)data;
  (void)flags;
  DWORD64 resolved = base;
  if (!resolved) {
    HMODULE found = own_process(process)
                        ? GetModuleHandleW(image ? image : module)
                        : nullptr;
    if (!found) {
      SetLastError(ERROR_MOD_NOT_FOUND);
      return 0;
    }
    resolved = (DWORD64)(ULONG_PTR)found;
  }

  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (s) {
    MOD_ENTRY *m = ensure_mod_entry(s, process, resolved);
    if (m) {
      if (size && !m->Size) {
        m->Size = size;
      }
      if (image && image[0]) {
        lstrcpynW(m->ImageName, image, MAX_PATH);
        lstrcpynW(m->LoadedImageName, image, MAX_PATH);
      }
      if (module && module[0]) {
        lstrcpynW(m->ModuleName, module, 32);
      }
      else if (image && image[0] && !m->ModuleName[0]) {
        extract_mod_name_w(image, m->ModuleName);
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  return resolved;
}

DBGHELP DWORD64 WINAPI SymLoadModule64(HANDLE process, HANDLE file, PCSTR image,
                                       PCSTR module, DWORD64 base, DWORD size)
{
  WCHAR wimg[MAX_PATH];
  WCHAR wmod[MAX_PATH];
  if (image) {
    MultiByteToWideChar(CP_ACP, 0, image, -1, wimg, MAX_PATH);
  }
  if (module) {
    MultiByteToWideChar(CP_ACP, 0, module, -1, wmod, MAX_PATH);
  }
  return SymLoadModuleExW(process, file, image ? wimg : nullptr,
                          module ? wmod : nullptr, base, size, nullptr, 0);
}

DBGHELP DWORD WINAPI SymLoadModule(HANDLE process, HANDLE file, PCSTR image,
                                   PCSTR module, DWORD base, DWORD size)
{
  return (DWORD)SymLoadModule64(process, file, image, module, (DWORD64)base,
                                size);
}

DBGHELP BOOL WINAPI SymUnloadModule64(HANDLE process, DWORD64 base)
{
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  MOD_ENTRY *removed = nullptr;
  if (s) {
    for (MOD_ENTRY **pp = &s->Modules; *pp; pp = &(*pp)->Next) {
      if ((*pp)->Base == base) {
        removed = *pp;
        *pp = removed->Next;
        break;
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  free_mod_entry(removed);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymUnloadModule(HANDLE process, DWORD base)
{
  return SymUnloadModule64(process, (DWORD64)base);
}

typedef struct LOADED_MODULE {
  DWORD64 Base;
  ULONG Size;
  WCHAR Name[MAX_PATH];
} LOADED_MODULE;

enum { LOADED_WIDE, LOADED_ANSI, LOADED_ANSI32 };

static BOOL enumerate_loaded(HANDLE process, PVOID callback, ULONG kind,
                             PVOID context)
{
  if (!callback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  PROCESS_BASIC_INFORMATION basic = {};
  NTSTATUS status = NtQueryInformationProcess(
      process, ProcessBasicInformation, &basic, sizeof(basic), nullptr);
  if (!NT_SUCCESS(status)) {
    SetLastError((DWORD)status);
    return FALSE;
  }
  HMODULE *handles = nullptr;
  DWORD capacity = 0;
  DWORD needed = 0;
  for (;;) {
    if (!K32EnumProcessModules(process, handles, capacity, &needed)) {
      HeapFree(GetProcessHeap(), 0, handles);
      return FALSE;
    }
    if (needed <= capacity) {
      break;
    }
    HeapFree(GetProcessHeap(), 0, handles);
    capacity = needed + 16 * sizeof(HMODULE);
    handles = HeapAlloc(GetProcessHeap(), 0, capacity);
    if (!handles) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
  }
  DWORD count = needed / sizeof(HMODULE);
  DWORD kept = 0;
  LOADED_MODULE *list =
      HeapAlloc(GetProcessHeap(), 0, (count ? count : 1) * sizeof(*list));
  if (!list) {
    HeapFree(GetProcessHeap(), 0, handles);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (DWORD i = 0; i < count; i++) {
    MODULEINFO info = {};
    LOADED_MODULE *m = &list[kept];
    if (!K32GetModuleInformation(process, handles[i], &info, sizeof(info)) ||
        !K32GetModuleFileNameExW(process, handles[i], m->Name,
                                 RTL_NUMBER_OF(m->Name))) {
      continue;
    }
    m->Base = (DWORD64)(ULONG_PTR)info.lpBaseOfDll;
    m->Size = info.SizeOfImage;
    kept++;
  }
  HeapFree(GetProcessHeap(), 0, handles);
  for (DWORD i = 0; i < kept; i++) {
    BOOL more;
    if (kind == LOADED_WIDE) {
      more = ((PENUMLOADED_MODULES_CALLBACKW64)callback)(
          list[i].Name, list[i].Base, list[i].Size, context);
    }
    else {
      char name[MAX_PATH * 2];
      if (!WideCharToMultiByte(CP_ACP, 0, list[i].Name, -1, name, sizeof(name),
                               nullptr, nullptr)) {
        continue;
      }
      if (kind == LOADED_ANSI) {
        more = ((PENUMLOADED_MODULES_CALLBACK64)callback)(
            name, list[i].Base, list[i].Size, context);
      }
      else {
        more = ((PENUMLOADED_MODULES_CALLBACK)callback)(
            name, (ULONG)list[i].Base, list[i].Size, context);
      }
    }
    if (!more) {
      break;
    }
  }
  HeapFree(GetProcessHeap(), 0, list);
  return TRUE;
}

DBGHELP BOOL WINAPI EnumerateLoadedModulesExW(
    HANDLE process, PENUMLOADED_MODULES_CALLBACKW64 callback, PVOID context)
{
  return enumerate_loaded(process, (PVOID)callback, LOADED_WIDE, context);
}

DBGHELP BOOL WINAPI EnumerateLoadedModulesW64(
    HANDLE process, PENUMLOADED_MODULES_CALLBACKW64 callback, PVOID context)
{
  return enumerate_loaded(process, (PVOID)callback, LOADED_WIDE, context);
}

DBGHELP BOOL WINAPI EnumerateLoadedModulesEx(
    HANDLE process, PENUMLOADED_MODULES_CALLBACK64 callback, PVOID context)
{
  return enumerate_loaded(process, (PVOID)callback, LOADED_ANSI, context);
}

DBGHELP BOOL WINAPI EnumerateLoadedModules64(
    HANDLE process, PENUMLOADED_MODULES_CALLBACK64 callback, PVOID context)
{
  return enumerate_loaded(process, (PVOID)callback, LOADED_ANSI, context);
}

DBGHELP BOOL WINAPI EnumerateLoadedModules(
    HANDLE process, PENUMLOADED_MODULES_CALLBACK callback, PVOID context)
{
  return enumerate_loaded(process, (PVOID)callback, LOADED_ANSI32, context);
}

/* Symbol server file indexing. */
static BOOL ends_with_ci_w(PCWSTR str, PCWSTR suffix)
{
  SIZE_T slen = wcslen(str);
  SIZE_T xlen = wcslen(suffix);
  if (slen < xlen) {
    return FALSE;
  }
  return lstrcmpiW(str + slen - xlen, suffix) == 0;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexInfoW(PCWSTR file,
                                            SYMSRV_INDEX_INFOW *info,
                                            DWORD flags)
{
  (void)flags;
  if (!file || !info || info->sizeofstruct != sizeof(*info)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (ends_with_ci_w(file, L".pdb")) {
    HANDLE hf = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
      return FALSE;
    }
    DWORD fsz = GetFileSize(hf, nullptr);
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    const BYTE *view = hm ? MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0) : nullptr;
    BOOL ok = FALSE;
    if (view && fsz >= sizeof(MSF_SUPERBLOCK)) {
      GUID g = {};
      DWORD age = 0;
      DWORD sig = 0;
      if (pdb_read_header_info(view, fsz, &g, &age, &sig, nullptr, nullptr,
                               nullptr, nullptr, nullptr)) {
        memset((BYTE *)info + sizeof(DWORD), 0, sizeof(*info) - sizeof(DWORD));
        PCWSTR name = wcsrchr(file, L'\\') ? wcsrchr(file, L'\\') + 1 : file;
        lstrcpynW(info->file, name, MAX_PATH + 1);
        lstrcpynW(info->pdbfile, name, MAX_PATH + 1);
        info->guid = g;
        info->sig = sig;
        info->age = age;
        ok = TRUE;
      }
    }
    if (view) {
      UnmapViewOfFile(view);
    }
    if (hm) {
      CloseHandle(hm);
    }
    CloseHandle(hf);
    if (!ok) {
      SetLastError(ERROR_BAD_EXE_FORMAT);
    }
    return ok;
  }

  HMODULE image = LoadLibraryExW(file, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
  if (!image) {
    return FALSE;
  }
  BYTE *base = (BYTE *)((ULONG_PTR)image & ~(ULONG_PTR)3);
  IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
  BOOL ok = dos->e_magic == IMAGE_DOS_SIGNATURE;
  if (ok) {
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    memset((BYTE *)info + sizeof(DWORD), 0, sizeof(*info) - sizeof(DWORD));
    PCWSTR name = wcsrchr(file, L'\\') ? wcsrchr(file, L'\\') + 1 : file;
    lstrcpynW(info->file, name, MAX_PATH + 1);
    info->timestamp = nt->FileHeader.TimeDateStamp;
    info->size = nt->OptionalHeader.SizeOfImage;
    info->stripped = (nt->FileHeader.Characteristics & 0x0200) != 0;
    DWORD cv_size = 0;
    const CV_INFO_PDB70 *cv = codeview_from_mapped(base, &cv_size);
    if (cv) {
      const char *pdb = strrchr(cv->PdbFileName, '\\')
                            ? strrchr(cv->PdbFileName, '\\') + 1
                            : cv->PdbFileName;
      MultiByteToWideChar(CP_UTF8, 0, pdb, -1, info->pdbfile, MAX_PATH + 1);
      info->guid = cv->Signature;
      info->age = cv->Age;
    }
  }
  else {
    SetLastError(ERROR_BAD_EXE_FORMAT);
  }
  FreeLibrary(image);
  return ok;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexInfo(PCSTR file, SYMSRV_INDEX_INFO *info,
                                           DWORD flags)
{
  if (!file || !info || info->sizeofstruct != sizeof(*info)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR path[MAX_PATH];
  MultiByteToWideChar(CP_ACP, 0, file, -1, path, MAX_PATH);
  SYMSRV_INDEX_INFOW wide = {.sizeofstruct = sizeof(wide)};
  if (!SymSrvGetFileIndexInfoW(path, &wide, flags)) {
    return FALSE;
  }
  memset((BYTE *)info + sizeof(DWORD), 0, sizeof(*info) - sizeof(DWORD));
  WideCharToMultiByte(CP_ACP, 0, wide.file, -1, info->file, MAX_PATH + 1,
                      nullptr, nullptr);
  WideCharToMultiByte(CP_ACP, 0, wide.pdbfile, -1, info->pdbfile, MAX_PATH + 1,
                      nullptr, nullptr);
  info->stripped = wide.stripped;
  info->timestamp = wide.timestamp;
  info->size = wide.size;
  info->guid = wide.guid;
  info->sig = wide.sig;
  info->age = wide.age;
  return TRUE;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexesW(PCWSTR file, GUID *id, PDWORD val1,
                                          PDWORD val2, DWORD flags)
{
  if (!file || !file[0] || !id || !val1) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (val2) {
    *val2 = 0;
  }
  SYMSRV_INDEX_INFOW info = {.sizeofstruct = sizeof(info)};
  if (!SymSrvGetFileIndexInfoW(file, &info, flags)) {
    return FALSE;
  }
  if (ends_with_ci_w(file, L".pdb")) {
    *id = info.guid;
    *val1 = info.age;
    return TRUE;
  }
  memset(id, 0, sizeof(*id));
  id->Data1 = info.timestamp;
  *val1 = info.size;
  return TRUE;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexes(PCSTR file, GUID *id, PDWORD val1,
                                         PDWORD val2, DWORD flags)
{
  if (!file || !file[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wide[MAX_PATH];
  MultiByteToWideChar(CP_ACP, 0, file, -1, wide, MAX_PATH);
  return SymSrvGetFileIndexesW(wide, id, val1, val2, flags);
}

static void fmt_hex_u32_upper(DWORD val, int digits, WCHAR *out)
{
  static const WCHAR hex[17] = L"0123456789ABCDEF";
  for (int i = digits - 1; i >= 0; i--) {
    out[i] = hex[val & 0xFu];
    val >>= 4;
  }
}

static int fmt_hex_u32_lower_min(DWORD val, WCHAR *out)
{
  static const WCHAR hex[17] = L"0123456789abcdef";
  WCHAR tmp[8];
  int n = 0;
  do {
    tmp[n++] = hex[val & 0xFu];
    val >>= 4;
  } while (val);
  for (int i = 0; i < n; i++) {
    out[i] = tmp[n - 1 - i];
  }
  return n;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexStringW(HANDLE process, PCWSTR srv_path,
                                              PCWSTR file, PWSTR index,
                                              SIZE_T size, DWORD flags)
{
  (void)process;
  (void)srv_path;
  if (!file || !file[0] || !index || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  GUID id = {};
  DWORD val1 = 0;
  DWORD val2 = 0;
  if (!SymSrvGetFileIndexesW(file, &id, &val1, &val2, flags)) {
    return FALSE;
  }

  WCHAR buf[64];
  int pos = 0;
  BOOL is_guid = id.Data2 != 0 || id.Data3 != 0;
  for (int i = 0; !is_guid && i < 8; i++) {
    if (id.Data4[i] != 0) {
      is_guid = TRUE;
    }
  }

  if (is_guid) {
    fmt_hex_u32_upper(id.Data1, 8, buf + pos);
    pos += 8;
    fmt_hex_u32_upper(id.Data2, 4, buf + pos);
    pos += 4;
    fmt_hex_u32_upper(id.Data3, 4, buf + pos);
    pos += 4;
    for (int i = 0; i < 8; i++) {
      fmt_hex_u32_upper(id.Data4[i], 2, buf + pos);
      pos += 2;
    }
    pos += fmt_hex_u32_lower_min(val1, buf + pos);
  }
  else {
    fmt_hex_u32_upper(id.Data1, 8, buf + pos);
    pos += 8;
    pos += fmt_hex_u32_lower_min(val1, buf + pos);
  }
  buf[pos] = 0;

  if ((SIZE_T)(pos + 1) > size) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  memcpy(index, buf, (SIZE_T)(pos + 1) * sizeof(WCHAR));
  return TRUE;
}

DBGHELP BOOL WINAPI SymSrvGetFileIndexString(HANDLE process, PCSTR srv_path,
                                             PCSTR file, PSTR index,
                                             SIZE_T size, DWORD flags)
{
  if (!file || !file[0] || !index || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wfile[MAX_PATH];
  WCHAR wsrv[MAX_PATH];
  WCHAR widx[64];
  MultiByteToWideChar(CP_ACP, 0, file, -1, wfile, MAX_PATH);
  if (srv_path) {
    MultiByteToWideChar(CP_ACP, 0, srv_path, -1, wsrv, MAX_PATH);
  }
  if (!SymSrvGetFileIndexStringW(process, srv_path ? wsrv : nullptr, wfile,
                                 widx, RTL_NUMBER_OF(widx), flags)) {
    return FALSE;
  }
  int need = WideCharToMultiByte(CP_ACP, 0, widx, -1, nullptr, 0, nullptr,
                                 nullptr);
  if (need <= 0 || (SIZE_T)need > size) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  WideCharToMultiByte(CP_ACP, 0, widx, -1, index, (int)size, nullptr, nullptr);
  return TRUE;
}

/* Source server checksum, token, variable, and callback APIs. */
static const char *find_char_n(const char *s, char ch, SIZE_T n)
{
  for (SIZE_T i = 0; i < n; i++) {
    if (s[i] == ch) {
      return s + i;
    }
  }
  return nullptr;
}

DBGHELP BOOL WINAPI SymGetSourceFileChecksumW(
    HANDLE process, ULONG64 base, PCWSTR file_spec, DWORD *checksum_type,
    BYTE *checksum, DWORD checksum_size, DWORD *actual_bytes)
{
  if (!file_spec || !file_spec[0] || !checksum_type || !actual_bytes) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  MOD_ENTRY *m = ensure_mod_entry(s, process, base);
  if (m && !m->PdbAttempted) {
    try_load_pdb_for_module(s, process, m);
  }
  BOOL found = FALSE;
  DWORD err = ERROR_NOT_FOUND;
  if (m && m->Lines) {
    for (DWORD i = 0; i < m->Lines->FileCount; i++) {
      PDB_FILE *f = &m->Lines->Files[i];
      if (!SymMatchFileNameW(f->PathW, file_spec, nullptr, nullptr)) {
        continue;
      }
      *checksum_type = f->ChecksumType;
      *actual_bytes = f->ChecksumSize;
      if (!checksum || checksum_size < f->ChecksumSize) {
        err = ERROR_INSUFFICIENT_BUFFER;
        break;
      }
      if (f->ChecksumSize) {
        memcpy(checksum, f->Checksum, f->ChecksumSize);
      }
      found = TRUE;
      break;
    }
  }
  else if (!m) {
    err = ERROR_MOD_NOT_FOUND;
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!found) {
    SetLastError(err);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSourceFileTokenByTokenNameW(
    HANDLE process, ULONG64 base, PCWSTR file_spec, PCWSTR token_name,
    PCWSTR token_params, PVOID *token, DWORD *size)
{
  (void)token_name;
  (void)token_params;
  if (!file_spec || !file_spec[0] || !token || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *token = nullptr;
  *size = 0;

  AcquireSRWLockExclusive(&g_lock);
  SESSION *s = find_session(process);
  if (!s) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  MOD_ENTRY *m = ensure_mod_entry(s, process, base);
  if (m && !m->PdbAttempted) {
    try_load_pdb_for_module(s, process, m);
  }

  BOOL found = FALSE;
  if (m && m->Lines && m->Lines->SrcSrv && m->Lines->SrcSrvSize) {
    const char *ss = m->Lines->SrcSrv;
    const char *files_hdr = strstr(ss, "SRCSRV: source files");
    if (files_hdr) {
      const char *line = strchr(files_hdr, '\n');
      while (line && *line) {
        line++;
        if (strncmp(line, "SRCSRV:", 7) == 0) {
          break;
        }
        const char *eol = strchr(line, '\n');
        SIZE_T llen = eol ? (SIZE_T)(eol - line) : strlen(line);
        while (llen > 0 && (line[llen - 1] == '\r' || line[llen - 1] == '\n')) {
          llen--;
        }
        const char *star = find_char_n(line, '*', llen);
        if (star && star > line) {
          char path_a[MAX_PATH * 2];
          SIZE_T plen = (SIZE_T)(star - line);
          if (plen >= sizeof(path_a)) {
            plen = sizeof(path_a) - 1;
          }
          memcpy(path_a, line, plen);
          path_a[plen] = 0;
          WCHAR path_w[MAX_PATH * 2];
          MultiByteToWideChar(CP_UTF8, 0, path_a, -1, path_w,
                              RTL_NUMBER_OF(path_w));
          if (SymMatchFileNameW(path_w, file_spec, nullptr, nullptr)) {
            DWORD tsz = m->Lines->SrcSrvSize + 1;
            char *buf = HeapAlloc(GetProcessHeap(), 0, tsz);
            if (buf) {
              memcpy(buf, ss, tsz);
              *token = buf;
              *size = tsz;
              found = TRUE;
            }
            break;
          }
        }
        line = eol;
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!found) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSourceFileTokenByTokenName(
    HANDLE process, ULONG64 base, PCSTR file_spec, PCSTR token_name,
    PCSTR token_params, PVOID *token, DWORD *size)
{
  if (!file_spec || !file_spec[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wfile[MAX_PATH * 2];
  WCHAR wname[128];
  WCHAR wparams[256];
  MultiByteToWideChar(CP_ACP, 0, file_spec, -1, wfile, RTL_NUMBER_OF(wfile));
  if (token_name) {
    MultiByteToWideChar(CP_ACP, 0, token_name, -1, wname,
                        RTL_NUMBER_OF(wname));
  }
  if (token_params) {
    MultiByteToWideChar(CP_ACP, 0, token_params, -1, wparams,
                        RTL_NUMBER_OF(wparams));
  }
  return SymGetSourceFileTokenByTokenNameW(
      process, base, wfile, token_name ? wname : nullptr,
      token_params ? wparams : nullptr, token, size);
}

DBGHELP BOOL WINAPI SymGetSourceFileTokenW(HANDLE process, ULONG64 base,
                                           PCWSTR file_spec, PVOID *token,
                                           DWORD *size)
{
  return SymGetSourceFileTokenByTokenNameW(process, base, file_spec, L"srcsrv",
                                           nullptr, token, size);
}

DBGHELP BOOL WINAPI SymGetSourceVarFromTokenW(HANDLE process, PVOID token,
                                              PCWSTR params, PCWSTR var_name,
                                              PWSTR value, DWORD size)
{
  (void)params;
  if (!token || !var_name || !var_name[0] || !value || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  char vname_a[256];
  WideCharToMultiByte(CP_ACP, 0, var_name, -1, vname_a, sizeof(vname_a),
                      nullptr, nullptr);
  SIZE_T vlen = strlen(vname_a);

  const char *p = (const char *)token;
  while (*p) {
    const char *eol = strchr(p, '\n');
    SIZE_T llen = eol ? (SIZE_T)(eol - p) : strlen(p);
    while (llen > 0 && (p[llen - 1] == '\r' || p[llen - 1] == '\n')) {
      llen--;
    }
    const char *eq = find_char_n(p, '=', llen);
    if (eq && (SIZE_T)(eq - p) == vlen) {
      char key[256];
      memcpy(key, p, vlen);
      key[vlen] = 0;
      if (lstrcmpiA(key, vname_a) == 0) {
        SIZE_T val_len = llen - vlen - 1;
        char val_a[1024];
        if (val_len >= sizeof(val_a)) {
          val_len = sizeof(val_a) - 1;
        }
        memcpy(val_a, eq + 1, val_len);
        val_a[val_len] = 0;
        MultiByteToWideChar(CP_UTF8, 0, val_a, -1, value, (int)size);
        return TRUE;
      }
    }
    if (!eol) {
      break;
    }
    p = eol + 1;
  }
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

DBGHELP BOOL WINAPI SymGetSourceFileFromTokenByTokenNameW(
    HANDLE process, PVOID token, PCWSTR token_name, PCWSTR params,
    PWSTR file_path, DWORD size)
{
  (void)token_name;
  (void)params;
  if (!file_path || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_lock);
  SESSION *s = find_session(process);
  ReleaseSRWLockShared(&g_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!token) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (SymGetSourceVarFromTokenW(process, token, params, L"SRCSRVTRG", file_path,
                                size) &&
      file_exists_w(file_path)) {
    return TRUE;
  }
  SetLastError(ERROR_FILE_NOT_FOUND);
  return FALSE;
}

DBGHELP BOOL WINAPI SymGetSourceFileFromTokenByTokenName(
    HANDLE process, PVOID token, PCSTR token_name, PCSTR params,
    PSTR file_path, DWORD size)
{
  if (!file_path || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wname[128];
  WCHAR wparams[256];
  WCHAR wpath[MAX_PATH * 2];
  if (token_name) {
    MultiByteToWideChar(CP_ACP, 0, token_name, -1, wname,
                        RTL_NUMBER_OF(wname));
  }
  if (params) {
    MultiByteToWideChar(CP_ACP, 0, params, -1, wparams, RTL_NUMBER_OF(wparams));
  }
  if (!SymGetSourceFileFromTokenByTokenNameW(
          process, token, token_name ? wname : nullptr,
          params ? wparams : nullptr, wpath, RTL_NUMBER_OF(wpath))) {
    return FALSE;
  }
  WideCharToMultiByte(CP_ACP, 0, wpath, -1, file_path, (int)size, nullptr,
                      nullptr);
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSourceFileFromTokenW(HANDLE process, PVOID token,
                                               PCWSTR params, PWSTR file_path,
                                               DWORD size)
{
  return SymGetSourceFileFromTokenByTokenNameW(process, token, L"srcsrv",
                                               params, file_path, size);
}

DBGHELP void WINAPI SymRegisterGetSourcePathPartCallback(PVOID callback,
                                                         PVOID *old_callback)
{
  AcquireSRWLockExclusive(&g_lock);
  if (old_callback) {
    *old_callback = g_src_path_part_cb;
  }
  g_src_path_part_cb = callback;
  ReleaseSRWLockExclusive(&g_lock);
}

DBGHELP void WINAPI SymRegisterSourceFileUrlListCallback(PVOID callback,
                                                         PVOID *old_callback)
{
  AcquireSRWLockExclusive(&g_lock);
  if (old_callback) {
    *old_callback = g_src_url_list_cb;
  }
  g_src_url_list_cb = callback;
  ReleaseSRWLockExclusive(&g_lock);
}

/* Directory creation, recursive file search, and symbol/image path lookup. */
DBGHELP BOOL WINAPI MakeSureDirectoryPathExists(PCSTR dir_path)
{
  if (!dir_path || !dir_path[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  char buf[MAX_PATH * 2];
  lstrcpynA(buf, dir_path, sizeof(buf));

  char *p = buf;
  if (p[0] && p[1] == ':') {
    p += 2;
    if (*p == '\\' || *p == '/') {
      p++;
    }
  }
  else if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/')) {
    p += 2;
    while (*p && *p != '\\' && *p != '/') {
      p++;
    }
    if (*p) {
      p++;
    }
    while (*p && *p != '\\' && *p != '/') {
      p++;
    }
    if (*p) {
      p++;
    }
  }

  for (; *p; p++) {
    if (*p == '\\' || *p == '/') {
      char saved = *p;
      *p = 0;
      if (buf[0]) {
        if (!CreateDirectoryA(buf, nullptr)) {
          DWORD err = GetLastError();
          if (err != ERROR_ALREADY_EXISTS) {
            DWORD attr = GetFileAttributesA(buf);
            if (attr == INVALID_FILE_ATTRIBUTES ||
                !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
              return FALSE;
            }
          }
        }
      }
      *p = saved;
    }
  }
  return TRUE;
}

static BOOL search_tree_rec_a(const char *dir, const char *target_name,
                              PSTR out_buf, int depth)
{
  if (depth > 64) {
    return FALSE;
  }
  char pattern[MAX_PATH * 2];
  SIZE_T dlen = strlen(dir);
  if (dlen + 3 >= sizeof(pattern)) {
    return FALSE;
  }
  memcpy(pattern, dir, dlen);
  if (dlen > 0 && pattern[dlen - 1] != '\\' && pattern[dlen - 1] != '/') {
    pattern[dlen++] = '\\';
  }
  pattern[dlen] = '*';
  pattern[dlen + 1] = 0;

  WIN32_FIND_DATAA fd = {};
  HANDLE hf = FindFirstFileA(pattern, &fd);
  if (hf == INVALID_HANDLE_VALUE) {
    return FALSE;
  }
  BOOL found = FALSE;
  do {
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
      continue;
    }
    char full[MAX_PATH * 2];
    SIZE_T flen = strlen(fd.cFileName);
    if (dlen + flen + 1 >= sizeof(full)) {
      continue;
    }
    memcpy(full, pattern, dlen);
    memcpy(full + dlen, fd.cFileName, flen + 1);

    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (search_tree_rec_a(full, target_name, out_buf, depth + 1)) {
        found = TRUE;
        break;
      }
    }
    else if (lstrcmpiA(fd.cFileName, target_name) == 0) {
      lstrcpynA(out_buf, full, MAX_PATH);
      found = TRUE;
      break;
    }
  } while (FindNextFileA(hf, &fd));

  FindClose(hf);
  return found;
}

DBGHELP BOOL WINAPI SearchTreeForFile(PCSTR root_path, PCSTR input_path_name,
                                      PSTR output_path_buffer)
{
  if (!root_path || !input_path_name || !output_path_buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  PCSTR sl = strrchr(input_path_name, '\\');
  PCSTR fsl = strrchr(input_path_name, '/');
  PCSTR name = input_path_name;
  if (sl && (!fsl || sl > fsl)) {
    name = sl + 1;
  }
  else if (fsl) {
    name = fsl + 1;
  }
  if (!search_tree_rec_a(root_path, name, output_path_buffer, 0)) {
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

static HANDLE try_open_candidate_a(const char *path,
                                   PFIND_DEBUG_FILE_CALLBACK cb,
                                   PVOID caller_data, PSTR out_path)
{
  HANDLE hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, 0, nullptr);
  if (hf == INVALID_HANDLE_VALUE) {
    return nullptr;
  }
  char full[MAX_PATH];
  if (!GetFullPathNameA(path, MAX_PATH, full, nullptr)) {
    lstrcpynA(full, path, MAX_PATH);
  }
  if (cb && !cb(hf, full, caller_data)) {
    CloseHandle(hf);
    return nullptr;
  }
  if (out_path) {
    lstrcpynA(out_path, full, MAX_PATH);
  }
  return hf;
}

static HANDLE search_dirs_for_handle_a(PCSTR file_name, PCSTR sym_path,
                                       PSTR out_path,
                                       PFIND_DEBUG_FILE_CALLBACK cb,
                                       PVOID caller_data, BOOL check_sub_ext)
{
  if (!file_name || !file_name[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  HANDLE hf = try_open_candidate_a(file_name, cb, caller_data, out_path);
  if (hf) {
    return hf;
  }

  PCSTR base_name = strrchr(file_name, '\\');
  base_name = base_name ? base_name + 1 : file_name;
  PCSTR ext = strrchr(base_name, '.');
  ext = ext ? ext + 1 : "";

  if (sym_path && sym_path[0]) {
    PCSTR p = sym_path;
    while (*p) {
      PCSTR semi = strchr(p, ';');
      SIZE_T dlen = semi ? (SIZE_T)(semi - p) : strlen(p);
      if (dlen > 0 && dlen < MAX_PATH) {
        char dir[MAX_PATH];
        memcpy(dir, p, dlen);
        dir[dlen] = 0;
        while (dlen > 0 && (dir[dlen - 1] == '\\' || dir[dlen - 1] == '/')) {
          dir[--dlen] = 0;
        }
        char cand[MAX_PATH * 2];
        lstrcpynA(cand, dir, MAX_PATH);
        SIZE_T c = strlen(cand);
        cand[c++] = '\\';
        lstrcpynA(cand + c, base_name, (int)(sizeof(cand) - c));
        hf = try_open_candidate_a(cand, cb, caller_data, out_path);
        if (hf) {
          return hf;
        }
        if (check_sub_ext && ext[0]) {
          lstrcpynA(cand, dir, MAX_PATH);
          c = strlen(cand);
          cand[c++] = '\\';
          lstrcpynA(cand + c, ext, (int)(sizeof(cand) - c));
          c = strlen(cand);
          if (c + 2 < sizeof(cand)) {
            cand[c++] = '\\';
            lstrcpynA(cand + c, base_name, (int)(sizeof(cand) - c));
            hf = try_open_candidate_a(cand, cb, caller_data, out_path);
            if (hf) {
              return hf;
            }
          }
          lstrcpynA(cand, dir, MAX_PATH);
          c = strlen(cand);
          lstrcpynA(cand + c, "\\symbols\\", (int)(sizeof(cand) - c));
          c = strlen(cand);
          lstrcpynA(cand + c, ext, (int)(sizeof(cand) - c));
          c = strlen(cand);
          if (c + 2 < sizeof(cand)) {
            cand[c++] = '\\';
            lstrcpynA(cand + c, base_name, (int)(sizeof(cand) - c));
            hf = try_open_candidate_a(cand, cb, caller_data, out_path);
            if (hf) {
              return hf;
            }
          }
        }
      }
      if (!semi) {
        break;
      }
      p = semi + 1;
    }
  }

  SetLastError(ERROR_FILE_NOT_FOUND);
  return nullptr;
}

DBGHELP HANDLE WINAPI FindDebugInfoFileEx(PCSTR file_name, PCSTR sym_path,
                                          PSTR debug_file_path,
                                          PFIND_DEBUG_FILE_CALLBACK callback,
                                          PVOID caller_data)
{
  return search_dirs_for_handle_a(file_name, sym_path, debug_file_path,
                                  callback, caller_data, TRUE);
}

DBGHELP HANDLE WINAPI FindDebugInfoFile(PCSTR file_name, PCSTR sym_path,
                                        PSTR debug_file_path)
{
  return FindDebugInfoFileEx(file_name, sym_path, debug_file_path, nullptr,
                             nullptr);
}

DBGHELP HANDLE WINAPI FindExecutableImageEx(PCSTR file_name, PCSTR sym_path,
                                            PSTR image_file_path,
                                            PFIND_EXE_FILE_CALLBACK callback,
                                            PVOID caller_data)
{
  return search_dirs_for_handle_a(file_name, sym_path, image_file_path,
                                  callback, caller_data, FALSE);
}

DBGHELP HANDLE WINAPI FindExecutableImage(PCSTR file_name, PCSTR sym_path,
                                          PSTR image_file_path)
{
  return FindExecutableImageEx(file_name, sym_path, image_file_path, nullptr,
                               nullptr);
}

static BOOL match_file_id_w(PCWSTR path, PVOID id, DWORD two, DWORD three,
                            DWORD flags)
{
  (void)three;
  if (!id && !two) {
    return TRUE;
  }
  GUID fg = {};
  DWORD v1 = 0;
  DWORD v2 = 0;
  if (!SymSrvGetFileIndexesW(path, &fg, &v1, &v2, 0)) {
    return FALSE;
  }
  if (flags & SSRVOPT_GUIDPTR) {
    return id && memcmp(&fg, id, sizeof(GUID)) == 0 && (!two || v1 == two);
  }
  DWORD want_id =
      (flags & SSRVOPT_DWORDPTR) ? (id ? *(const DWORD *)id : 0)
                                 : (DWORD)(ULONG_PTR)id;
  if (want_id && fg.Data1 != want_id) {
    return FALSE;
  }
  if (two && v1 != two) {
    return FALSE;
  }
  return TRUE;
}

DBGHELP BOOL WINAPI SymFindFileInPathW(HANDLE process, PCWSTR search_path,
                                       PCWSTR file_name, PVOID id, DWORD two,
                                       DWORD three, DWORD flags,
                                       PWSTR found_file,
                                       PFINDFILEINPATHCALLBACKW callback,
                                       PVOID context)
{
  if (!file_name || !file_name[0] || !found_file) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR eff_path[2048] = {};
  if (search_path && search_path[0]) {
    lstrcpynW(eff_path, search_path, RTL_NUMBER_OF(eff_path));
  }
  else {
    SymGetSearchPathW(process, eff_path, RTL_NUMBER_OF(eff_path));
  }

  PCWSTR base_name = wcsrchr(file_name, L'\\');
  base_name = base_name ? base_name + 1 : file_name;

  /* Try direct path first if it exists. */
  if (file_exists_w(file_name) &&
      match_file_id_w(file_name, id, two, three, flags)) {
    WCHAR full[MAX_PATH];
    if (!GetFullPathNameW(file_name, MAX_PATH, full, nullptr)) {
      lstrcpynW(full, file_name, MAX_PATH);
    }
    if (!callback || !callback(full, context)) {
      lstrcpynW(found_file, full, MAX_PATH);
      return TRUE;
    }
  }

  PCWSTR p = eff_path;
  while (*p) {
    PCWSTR semi = wcschr(p, L';');
    SIZE_T dlen = semi ? (SIZE_T)(semi - p) : wcslen(p);
    if (dlen > 0 && dlen < MAX_PATH) {
      WCHAR cand[MAX_PATH * 2];
      memcpy(cand, p, dlen * sizeof(WCHAR));
      while (dlen > 0 && (cand[dlen - 1] == L'\\' || cand[dlen - 1] == L'/')) {
        dlen--;
      }
      cand[dlen++] = L'\\';
      lstrcpynW(cand + dlen, base_name, (int)(RTL_NUMBER_OF(cand) - dlen));
      if (file_exists_w(cand) && match_file_id_w(cand, id, two, three, flags)) {
        WCHAR full[MAX_PATH];
        if (!GetFullPathNameW(cand, MAX_PATH, full, nullptr)) {
          lstrcpynW(full, cand, MAX_PATH);
        }
        if (!callback || !callback(full, context)) {
          lstrcpynW(found_file, full, MAX_PATH);
          return TRUE;
        }
      }
    }
    if (!semi) {
      break;
    }
    p = semi + 1;
  }

  SetLastError(ERROR_FILE_NOT_FOUND);
  return FALSE;
}

typedef struct FIND_ANSI_CTX {
  PFINDFILEINPATHCALLBACK Callback;
  PVOID Context;
} FIND_ANSI_CTX;

static BOOL CALLBACK find_file_w_to_a(PCWSTR path_w, PVOID ctx)
{
  FIND_ANSI_CTX *c = ctx;
  char path_a[MAX_PATH];
  WideCharToMultiByte(CP_ACP, 0, path_w, -1, path_a, sizeof(path_a), nullptr,
                      nullptr);
  return c->Callback(path_a, c->Context);
}

DBGHELP BOOL WINAPI SymFindFileInPath(HANDLE process, PCSTR search_path,
                                      PCSTR file_name, PVOID id, DWORD two,
                                      DWORD three, DWORD flags,
                                      PSTR found_file,
                                      PFINDFILEINPATHCALLBACK callback,
                                      PVOID context)
{
  if (!file_name || !file_name[0] || !found_file) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wsearch[2048];
  WCHAR wfile[MAX_PATH];
  WCHAR wfound[MAX_PATH];
  if (search_path) {
    MultiByteToWideChar(CP_ACP, 0, search_path, -1, wsearch,
                        RTL_NUMBER_OF(wsearch));
  }
  MultiByteToWideChar(CP_ACP, 0, file_name, -1, wfile, RTL_NUMBER_OF(wfile));
  FIND_ANSI_CTX ctx = {callback, context};
  if (!SymFindFileInPathW(process, search_path ? wsearch : nullptr, wfile, id,
                          two, three, flags, wfound,
                          callback ? find_file_w_to_a : nullptr, &ctx)) {
    return FALSE;
  }
  WideCharToMultiByte(CP_ACP, 0, wfound, -1, found_file, MAX_PATH, nullptr,
                      nullptr);
  return TRUE;
}

DBGHELP BOOL WINAPI FindFileInPath(HANDLE process, PCSTR search_path,
                                   PCSTR file_name, PVOID id, DWORD two,
                                   DWORD three, DWORD flags, PSTR file_path)
{
  return SymFindFileInPath(process, search_path, file_name, id, two, three,
                           flags, file_path, nullptr, nullptr);
}

DBGHELP BOOL WINAPI FindFileInSearchPath(HANDLE process, PCSTR search_path,
                                         PCSTR file_name, DWORD one, DWORD two,
                                         DWORD three, PSTR file_path)
{
  return SymFindFileInPath(process, search_path, file_name,
                           (PVOID)(ULONG_PTR)one, two, three, SSRVOPT_DWORD,
                           file_path, nullptr, nullptr);
}

DBGHELP BOOL WINAPI SymGetSymbolFileW(HANDLE process, PCWSTR sym_path,
                                      PCWSTR image_file, DWORD type,
                                      PWSTR symbol_file, SIZE_T c_symbol_file,
                                      PWSTR dbg_file, SIZE_T c_dbg_file)
{
  if (!image_file || !image_file[0] || !symbol_file || !c_symbol_file) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (dbg_file && c_dbg_file) {
    dbg_file[0] = 0;
  }
  SYMSRV_INDEX_INFOW info = {.sizeofstruct = sizeof(info)};
  if (!SymSrvGetFileIndexInfoW(image_file, &info, 0)) {
    return FALSE;
  }
  WCHAR found[MAX_PATH] = {};
  BOOL ok = FALSE;
  if (type == SF_IMAGE) {
    ok = SymFindFileInPathW(process, sym_path, info.file,
                            (PVOID)(ULONG_PTR)info.timestamp, info.size, 0,
                            SSRVOPT_DWORD, found, nullptr, nullptr);
  }
  else if (type == SF_PDB && info.pdbfile[0]) {
    ok = SymFindFileInPathW(process, sym_path, info.pdbfile, &info.guid,
                            info.age, 0, SSRVOPT_GUIDPTR, found, nullptr,
                            nullptr);
  }
  else if (type == SF_DBG && info.dbgfile[0]) {
    ok = SymFindFileInPathW(process, sym_path, info.dbgfile,
                            (PVOID)(ULONG_PTR)info.timestamp, info.size, 0,
                            SSRVOPT_DWORD, found, nullptr, nullptr);
  }
  if (!ok) {
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }
  if (wcslen(found) + 1 > c_symbol_file) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  lstrcpynW(symbol_file, found, (int)c_symbol_file);
  return TRUE;
}

DBGHELP BOOL WINAPI SymGetSymbolFile(HANDLE process, PCSTR sym_path,
                                     PCSTR image_file, DWORD type,
                                     PSTR symbol_file, SIZE_T c_symbol_file,
                                     PSTR dbg_file, SIZE_T c_dbg_file)
{
  if (!image_file || !image_file[0] || !symbol_file || !c_symbol_file) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wsym[2048];
  WCHAR wimg[MAX_PATH];
  WCHAR wout[MAX_PATH];
  WCHAR wdbg[MAX_PATH];
  if (sym_path) {
    MultiByteToWideChar(CP_ACP, 0, sym_path, -1, wsym, RTL_NUMBER_OF(wsym));
  }
  MultiByteToWideChar(CP_ACP, 0, image_file, -1, wimg, RTL_NUMBER_OF(wimg));
  if (!SymGetSymbolFileW(process, sym_path ? wsym : nullptr, wimg, type, wout,
                         RTL_NUMBER_OF(wout), wdbg, RTL_NUMBER_OF(wdbg))) {
    return FALSE;
  }
  WideCharToMultiByte(CP_ACP, 0, wout, -1, symbol_file, (int)c_symbol_file,
                      nullptr, nullptr);
  if (dbg_file && c_dbg_file) {
    WideCharToMultiByte(CP_ACP, 0, wdbg, -1, dbg_file, (int)c_dbg_file, nullptr,
                        nullptr);
  }
  return TRUE;
}

/* MapDebugInformation and UnmapDebugInformation. */
typedef struct MAPPED_DEBUG_WRAP {
  IMAGE_DEBUG_INFORMATION Info;
  HANDLE FileHandle;
  BOOL OwnsFile;
  HANDLE MappingHandle;
  PVOID ViewBase;
  char PathBuf[MAX_PATH];
} MAPPED_DEBUG_WRAP;

static DWORD pe_rva_to_off(const IMAGE_SECTION_HEADER *secs, WORD nsecs,
                           DWORD rva)
{
  for (WORD i = 0; i < nsecs; i++) {
    DWORD vsz = secs[i].Misc.VirtualSize ? secs[i].Misc.VirtualSize
                                         : secs[i].SizeOfRawData;
    if (rva >= secs[i].VirtualAddress && rva < secs[i].VirtualAddress + vsz) {
      return secs[i].PointerToRawData + (rva - secs[i].VirtualAddress);
    }
  }
  return rva;
}

DBGHELP PIMAGE_DEBUG_INFORMATION WINAPI MapDebugInformation(HANDLE file_handle,
                                                            PCSTR file_name,
                                                            PCSTR sym_path,
                                                            ULONG image_base)
{
  HANDLE hf = file_handle;
  BOOL owns = FALSE;
  char found_path[MAX_PATH] = {};

  if (!hf || hf == INVALID_HANDLE_VALUE) {
    if (!file_name || !file_name[0]) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return nullptr;
    }
    hf = FindExecutableImage(file_name, sym_path, found_path);
    if (!hf) {
      return nullptr;
    }
    owns = TRUE;
  }
  else if (file_name) {
    lstrcpynA(found_path, file_name, MAX_PATH);
  }

  DWORD fsz = GetFileSize(hf, nullptr);
  if (fsz == INVALID_FILE_SIZE || fsz < sizeof(IMAGE_DOS_HEADER)) {
    if (owns) {
      CloseHandle(hf);
    }
    SetLastError(ERROR_BAD_EXE_FORMAT);
    return nullptr;
  }

  HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (!hm) {
    if (owns) {
      CloseHandle(hf);
    }
    return nullptr;
  }
  BYTE *view = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
  if (!view) {
    CloseHandle(hm);
    if (owns) {
      CloseHandle(hf);
    }
    return nullptr;
  }

  MAPPED_DEBUG_WRAP *wrap =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*wrap));
  if (!wrap) {
    UnmapViewOfFile(view);
    CloseHandle(hm);
    if (owns) {
      CloseHandle(hf);
    }
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }

  wrap->FileHandle = hf;
  wrap->OwnsFile = owns;
  wrap->MappingHandle = hm;
  wrap->ViewBase = view;
  lstrcpynA(wrap->PathBuf, found_path, MAX_PATH);

  IMAGE_DEBUG_INFORMATION *di = &wrap->Info;
  di->ReservedSize = sizeof(*di);
  di->ReservedMappedBase = view;
  di->ImageFilePath = wrap->PathBuf;
  char *sl = strrchr(wrap->PathBuf, '\\');
  di->ImageFileName = sl ? sl + 1 : wrap->PathBuf;

  IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)view;
  if (dos->e_magic == IMAGE_DOS_SIGNATURE &&
      (DWORD)dos->e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + 2 <=
          fsz) {
    BYTE *nt_raw = view + dos->e_lfanew;
    DWORD sig = *(DWORD *)nt_raw;
    if (sig == IMAGE_NT_SIGNATURE) {
      IMAGE_FILE_HEADER *fh = (IMAGE_FILE_HEADER *)(nt_raw + 4);
      WORD opt_magic = *(WORD *)(nt_raw + 4 + sizeof(IMAGE_FILE_HEADER));
      di->ReservedMachine = fh->Machine;
      di->ReservedCharacteristics = fh->Characteristics;
      di->ReservedTimeDateStamp = fh->TimeDateStamp;
      di->ReservedNumberOfSections = fh->NumberOfSections;

      IMAGE_SECTION_HEADER *secs =
          (IMAGE_SECTION_HEADER *)(nt_raw + 4 + sizeof(IMAGE_FILE_HEADER) +
                                   fh->SizeOfOptionalHeader);
      if ((BYTE *)(secs + fh->NumberOfSections) <= view + fsz) {
        di->ReservedSections = secs;
      }

      IMAGE_DATA_DIRECTORY dbg_dir = {};
      if (opt_magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
          (DWORD)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) <= fsz) {
        IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt_raw;
        di->ReservedCheckSum = nt32->OptionalHeader.CheckSum;
        di->ImageBase =
            image_base ? image_base : nt32->OptionalHeader.ImageBase;
        di->SizeOfImage = nt32->OptionalHeader.SizeOfImage;
        dbg_dir =
            nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
      }
      else if (opt_magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
               (DWORD)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) <= fsz) {
        IMAGE_NT_HEADERS64 *nt64 = (IMAGE_NT_HEADERS64 *)nt_raw;
        di->ReservedCheckSum = nt64->OptionalHeader.CheckSum;
        di->ImageBase =
            image_base ? image_base : (DWORD)nt64->OptionalHeader.ImageBase;
        di->SizeOfImage = nt64->OptionalHeader.SizeOfImage;
        dbg_dir =
            nt64->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
      }

      if (dbg_dir.VirtualAddress && dbg_dir.Size && di->ReservedSections) {
        DWORD doff =
            pe_rva_to_off(secs, fh->NumberOfSections, dbg_dir.VirtualAddress);
        if (doff + dbg_dir.Size <= fsz) {
          IMAGE_DEBUG_DIRECTORY *dd = (IMAGE_DEBUG_DIRECTORY *)(view + doff);
          DWORD dcnt = dbg_dir.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
          di->ReservedDebugDirectory = dd;
          di->ReservedNumberOfDebugDirectories = dcnt;
          for (DWORD i = 0; i < dcnt; i++) {
            if (dd[i].PointerToRawData + dd[i].SizeOfData > fsz) {
              continue;
            }
            if (dd[i].Type == IMAGE_DEBUG_TYPE_FPO) {
              di->ReservedFpoTableEntries =
                  (PFPO_DATA)(view + dd[i].PointerToRawData);
              di->ReservedNumberOfFpoTableEntries =
                  dd[i].SizeOfData / sizeof(FPO_DATA);
            }
            else if (dd[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW) {
              di->ReservedCodeViewSymbols = view + dd[i].PointerToRawData;
              di->ReservedSizeOfCodeViewSymbols = dd[i].SizeOfData;
            }
          }
        }
      }
    }
  }

  return di;
}

DBGHELP BOOL WINAPI UnmapDebugInformation(PIMAGE_DEBUG_INFORMATION debug_info)
{
  if (!debug_info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  MAPPED_DEBUG_WRAP *wrap =
      CONTAINING_RECORD(debug_info, MAPPED_DEBUG_WRAP, Info);
  if (wrap->ViewBase) {
    UnmapViewOfFile(wrap->ViewBase);
  }
  if (wrap->MappingHandle) {
    CloseHandle(wrap->MappingHandle);
  }
  if (wrap->OwnsFile && wrap->FileHandle) {
    CloseHandle(wrap->FileHandle);
  }
  HeapFree(GetProcessHeap(), 0, wrap);
  return TRUE;
}

/* RangeMap for virtual-address reads over mapped PE image sections. */
typedef struct RANGE_ENTRY {
  ULONG64 Start;
  ULONG64 Size;
  const BYTE *Data;
  ULONG64 UserTag;
} RANGE_ENTRY;

typedef struct RANGE_MAP {
  RANGE_ENTRY *Entries;
  DWORD Count;
  DWORD Capacity;
} RANGE_MAP;

static BOOL rangemap_insert(RANGE_MAP *rm, ULONG64 start, ULONG64 size,
                            const BYTE *data, ULONG64 user_tag)
{
  if (!size || !data) {
    return TRUE;
  }
  if (rm->Count == rm->Capacity) {
    DWORD ncap = rm->Capacity ? rm->Capacity * 2 : 16;
    RANGE_ENTRY *ne = rm->Entries
                          ? HeapReAlloc(GetProcessHeap(), 0, rm->Entries,
                                        ncap * sizeof(*ne))
                          : HeapAlloc(GetProcessHeap(), 0, ncap * sizeof(*ne));
    if (!ne) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    rm->Entries = ne;
    rm->Capacity = ncap;
  }
  DWORD pos = rm->Count;
  while (pos > 0 && rm->Entries[pos - 1].Start > start) {
    rm->Entries[pos] = rm->Entries[pos - 1];
    pos--;
  }
  rm->Entries[pos].Start = start;
  rm->Entries[pos].Size = size;
  rm->Entries[pos].Data = data;
  rm->Entries[pos].UserTag = user_tag;
  rm->Count++;
  return TRUE;
}

DBGHELP RANGEMAP_HANDLE WINAPI RangeMapCreate(void)
{
  RANGE_MAP *rm = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rm));
  if (!rm) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
  }
  return rm;
}

DBGHELP void WINAPI RangeMapFree(RANGEMAP_HANDLE handle)
{
  RANGE_MAP *rm = handle;
  if (!rm) {
    return;
  }
  HeapFree(GetProcessHeap(), 0, rm->Entries);
  HeapFree(GetProcessHeap(), 0, rm);
}

DBGHELP BOOL WINAPI RangeMapAddPeImageSections(
    RANGEMAP_HANDLE handle, PCWSTR image_name, PVOID mapped_image,
    DWORD mapping_bytes, ULONG64 image_base, ULONG64 user_tag,
    DWORD mapping_flags)
{
  (void)image_name;
  RANGE_MAP *rm = handle;
  if (!rm || !mapped_image || mapping_bytes < sizeof(IMAGE_DOS_HEADER) ||
      (mapping_flags & 0x0FFFFFF8u) != 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  const BYTE *img = mapped_image;
  const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)img;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
      (DWORD)dos->e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + 2 >
          mapping_bytes) {
    SetLastError(ERROR_BAD_EXE_FORMAT);
    return FALSE;
  }

  const BYTE *nt_raw = img + dos->e_lfanew;
  if (*(const DWORD *)nt_raw != IMAGE_NT_SIGNATURE) {
    SetLastError(ERROR_BAD_EXE_FORMAT);
    return FALSE;
  }

  const IMAGE_FILE_HEADER *fh = (const IMAGE_FILE_HEADER *)(nt_raw + 4);
  WORD opt_magic = *(const WORD *)(nt_raw + 4 + sizeof(IMAGE_FILE_HEADER));
  DWORD size_of_headers = 0;
  DWORD size_of_image = 0;

  if (opt_magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    if ((DWORD)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > mapping_bytes) {
      SetLastError(ERROR_BAD_EXE_FORMAT);
      return FALSE;
    }
    const IMAGE_NT_HEADERS32 *nt32 = (const IMAGE_NT_HEADERS32 *)nt_raw;
    size_of_headers = nt32->OptionalHeader.SizeOfHeaders;
    size_of_image = nt32->OptionalHeader.SizeOfImage;
  }
  else if (opt_magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    if ((DWORD)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > mapping_bytes) {
      SetLastError(ERROR_BAD_EXE_FORMAT);
      return FALSE;
    }
    const IMAGE_NT_HEADERS64 *nt64 = (const IMAGE_NT_HEADERS64 *)nt_raw;
    size_of_headers = nt64->OptionalHeader.SizeOfHeaders;
    size_of_image = nt64->OptionalHeader.SizeOfImage;
  }
  else {
    SetLastError(ERROR_BAD_EXE_FORMAT);
    return FALSE;
  }

  DWORD hdr_len = size_of_headers < mapping_bytes ? size_of_headers
                                                  : mapping_bytes;
  if (!rangemap_insert(rm, image_base, hdr_len, img, user_tag)) {
    return FALSE;
  }

  const IMAGE_SECTION_HEADER *secs =
      (const IMAGE_SECTION_HEADER *)(nt_raw + 4 + sizeof(IMAGE_FILE_HEADER) +
                                     fh->SizeOfOptionalHeader);
  if ((const BYTE *)(secs + fh->NumberOfSections) > img + mapping_bytes) {
    SetLastError(ERROR_BAD_EXE_FORMAT);
    return FALSE;
  }

  BOOL is_mapped_layout = (mapping_flags & 1u) != 0;
  BOOL include_writable = (mapping_flags & 2u) != 0;

  for (WORD i = 0; i < fh->NumberOfSections; i++) {
    const IMAGE_SECTION_HEADER *sec = &secs[i];
    DWORD raw_sz = sec->SizeOfRawData;
    if (!raw_sz) {
      continue;
    }
    BOOL is_rw =
        (sec->Characteristics & (IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)) ==
        (IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE);
    if (is_rw && !include_writable) {
      continue;
    }
    if (sec->VirtualAddress >= size_of_image ||
        sec->VirtualAddress + raw_sz > size_of_image) {
      continue;
    }
    DWORD src_off =
        is_mapped_layout ? sec->VirtualAddress : sec->PointerToRawData;
    if (src_off >= mapping_bytes) {
      continue;
    }
    if (src_off + raw_sz > mapping_bytes) {
      raw_sz = mapping_bytes - src_off;
    }
    if (!rangemap_insert(rm, image_base + sec->VirtualAddress, raw_sz,
                         img + src_off, user_tag)) {
      return FALSE;
    }
  }
  return TRUE;
}

DBGHELP BOOL WINAPI RangeMapRead(RANGEMAP_HANDLE handle, ULONG64 offset,
                                 PVOID buffer, DWORD size, DWORD flags,
                                 PDWORD bytes_read)
{
  (void)flags;
  RANGE_MAP *rm = handle;
  if (!rm || (size && !buffer)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (bytes_read) {
    *bytes_read = 0;
  }
  if (!size) {
    return TRUE;
  }

  DWORD total = 0;
  BYTE *dst = buffer;
  while (total < size) {
    ULONG64 cur = offset + total;
    const RANGE_ENTRY *hit = nullptr;
    for (DWORD i = 0; i < rm->Count; i++) {
      if (cur >= rm->Entries[i].Start &&
          cur < rm->Entries[i].Start + rm->Entries[i].Size) {
        hit = &rm->Entries[i];
        break;
      }
    }
    if (!hit) {
      break;
    }
    ULONG64 avail = (hit->Start + hit->Size) - cur;
    DWORD want = size - total;
    DWORD chunk = avail < want ? (DWORD)avail : want;
    memcpy(dst + total, hit->Data + (cur - hit->Start), chunk);
    total += chunk;
  }

  if (bytes_read) {
    *bytes_read = total;
  }
  if (total == 0) {
    SetLastError(ERROR_INVALID_ADDRESS);
    return FALSE;
  }
  if (total < size) {
    SetLastError(ERROR_PARTIAL_COPY);
    return FALSE;
  }
  return TRUE;
}
