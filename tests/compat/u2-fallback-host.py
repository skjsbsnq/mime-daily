"""Exercise U2 fallback paths with unavailable OS services, without a VM."""
import subprocess
import sys
from pathlib import Path

guest = Path(__file__).resolve().parents[2] / 'guest'
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)


def section(path, start, end):
    text = (guest / path).read_text()
    first = text.index(start)
    return text[first:text.index(end, first)]


source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
typedef uint32_t ULONG, DWORD, *PDWORD;
typedef uint16_t USHORT;
typedef unsigned char UCHAR, BYTE;
typedef size_t SIZE_T;
typedef void *HANDLE;
typedef int BOOL;
typedef wchar_t WCHAR, *LPWSTR;
typedef const WCHAR *LPCWSTR;
#define TRUE 1
#define FALSE 0
#define WINBASEAPI
#define WINAPI
#define INVALID_HANDLE_VALUE ((HANDLE)-1)
#define QueryDosDeviceW(...) 0
#define CreateFileW(...) INVALID_HANDLE_VALUE
#define DeviceIoControl(...) 0
#define CloseHandle(...) ((void)0)
#define GetLogicalDrives() ((1u<<2) | (1u<<3))
#define GetDriveTypeW(r) 3
#define DRIVE_REMOTE 4
#define _wcsnicmp wcsncasecmp
#define KbAllocZero(n) calloc(1,n)
#define KbFree free
#define KbSetError(e) (error = #e)
static const char *error;
#define InitOnceExecuteOnce(...) ((void)0)
static bool (*gen_random)(BYTE *, ULONG);
''' + section('kernelbase/toolhelp.c', '#define VOLUME_NAME_CHARS', 'WINBASEAPI BOOL WINAPI FindVolumeClose(') + \
    section('secur32/cert.c', 'bool SchRandom(', 'void *mime_crypto_alloc(') + r'''
static int calls;
static bool fail_second(BYTE *data, ULONG n) { return ++calls == 1; }
int main(void)
{
    WCHAR name[50] = L"stale", path[5];
    const WCHAR c[] = L"\\\\?\\Volume{4d696d65-0000-0043-0000-000000000043}\\";
    const WCHAR d[] = L"\\\\?\\Volume{4d696d65-0000-0044-0000-000000000044}\\";
    assert(GetVolumeNameForVolumeMountPointW(L"c:\\", name, 50) && !wcscmp(name, c));
    DWORD need;
    assert(GetVolumePathNamesForVolumeNameW(d, path, 5, &need) && need == 5 && !path[4] && !wcscmp(path, L"D:\\"));
    wcscpy(name, L"stale");
    HANDLE h = FindFirstVolumeW(name, 50);
    assert(h != INVALID_HANDLE_VALUE && !wcscmp(name, c));
    assert(!FindNextVolumeW(h, name, 49) && !strcmp(error, "ERROR_FILENAME_EXCED_RANGE"));
    assert(FindNextVolumeW(h, name, 50) && !wcscmp(name, d));
    assert(!FindNextVolumeW(h, name, 50) && !strcmp(error, "ERROR_NO_MORE_FILES"));
    free(h);
    BYTE data[65537];
    assert(!SchRandom(data, 1));
    gen_random = fail_second;
    assert(!SchRandom(data, sizeof(data)) && calls == 2);
}
'''
test = out / 'fallback.c'
test.write_text(source)
subprocess.run(['clang', '-std=gnu23', '-O1', '-g', '-fsanitize=address,undefined',
                '-fno-sanitize-recover=all', test, '-o', out / 'fallback'], check=True)
subprocess.run([out / 'fallback'], check=True)
print('U2 VOLUME FALLBACK AND RANDOM FAILURE REGRESSION PASS')
