#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/dsound.h>

static void say(const char *s)
{
    DWORD n = 0, len = 0;
    while (s[len])
        len++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &n, nullptr);
}

static void fail(const char *msg)
{
    say("FAIL ");
    say(msg);
    say("\n");
    ExitProcess(1);
}

typedef struct LIST_NODE {
    ULONG64 Data;
    struct LIST_NODE *Prev;
    struct LIST_NODE *Next;
    ULONG64 Tag;
} LIST_NODE;

static void test_heap_small_payload_preserved(void)
{
    HANDLE h = HeapCreate(0, 0, 0);
    if (!h)
        fail("HeapCreate growable");

    /* Seed the 32-byte bin with many freed blocks so bin heads are non-null. */
    void *seed[256];
    for (int i = 0; i < 256; i++) {
        seed[i] = HeapAlloc(h, 0, sizeof(LIST_NODE));
        if (!seed[i])
            fail("seed alloc");
    }
    for (int i = 0; i < 256; i++) {
        if (!HeapFree(h, 0, seed[i]))
            fail("seed free");
    }

    /* Build a doubly linked list of 32-byte nodes, then free each node BEFORE
     * reading node->Next (at offset +0x10 on x64), matching EU4's CB list loop. */
    enum { N = 32 };
    LIST_NODE *nodes[N];
    for (int i = 0; i < N; i++) {
        nodes[i] = HeapAlloc(h, 0, sizeof(LIST_NODE));
        if (!nodes[i])
            fail("node alloc");
        nodes[i]->Data = 0x1122334455660000ull | (ULONG64)i;
        nodes[i]->Tag = 0xCAFEBABE00000000ull | (ULONG64)i;
        nodes[i]->Prev = i > 0 ? nodes[i - 1] : nullptr;
        nodes[i]->Next = nullptr;
        if (i > 0)
            nodes[i - 1]->Next = nodes[i];
    }

    int visited = 0;
    LIST_NODE *cur = nodes[0];
    while (cur) {
        ULONG64 expected_data = 0x1122334455660000ull | (ULONG64)visited;
        ULONG64 expected_tag = 0xCAFEBABE00000000ull | (ULONG64)visited;
        if (cur->Data != expected_data || cur->Tag != expected_tag)
            fail("node corrupted before free");
        LIST_NODE *expected_next = (visited + 1 < N) ? nodes[visited + 1] : nullptr;
        if (!HeapFree(h, 0, cur))
            fail("node free");
        /* Immediately after free, validate/double-free must treat it as free. */
        if (HeapValidate(h, 0, cur))
            fail("HeapValidate true on deferred block");
        if (HeapFree(h, 0, cur))
            fail("double-free succeeded on deferred block");
        /* All payload bytes must remain intact immediately after free. */
        if (cur->Data != expected_data || cur->Tag != expected_tag || cur->Next != expected_next)
            fail("32-byte payload clobbered on free");
        cur = cur->Next;
        visited++;
    }
    if (visited != N)
        fail("list traversal count mismatch");

    /* Check sizes 16..256 preserve full payload on free, and adjacent realloc
     * does not clobber a deferred neighbor. */
    static const SIZE_T sizes[] = {16, 24, 32, 48, 64, 96, 128, 256};
    for (int s = 0; s < (int)(sizeof(sizes) / sizeof(sizes[0])); s++) {
        SIZE_T sz = sizes[s];
        BYTE *a = HeapAlloc(h, 0, 32);
        BYTE *b = HeapAlloc(h, 0, sz);
        if (!a || !b)
            fail("neighbor alloc");
        for (SIZE_T k = 0; k < sz; k++)
            b[k] = (BYTE)(0xA5 ^ (k & 0xFF));
        if (!HeapFree(h, 0, b))
            fail("b free");
        BYTE *a2 = HeapReAlloc(h, 0, a, 64);
        if (!a2)
            fail("neighbor realloc");
        for (SIZE_T k = 0; k < sz; k++) {
            if (b[k] != (BYTE)(0xA5 ^ (k & 0xFF)))
                fail("small payload clobbered by free or neighbor realloc");
        }
        if (!HeapFree(h, 0, a2))
            fail("a2 free");
    }

    /* HeapWalk must see 0 busy blocks once everything is freed. */
    PROCESS_HEAP_ENTRY entry = {};
    while (HeapWalk(h, &entry)) {
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY)
            fail("HeapWalk saw busy block after freeing all");
    }

    if (!HeapDestroy(h))
        fail("HeapDestroy growable");

    /* Non-growable heap must flush deferred blocks instead of failing OOM. */
    HANDLE fixed = HeapCreate(0, 0x10000, 0x10000);
    if (!fixed)
        fail("HeapCreate fixed");
    for (int i = 0; i < 4000; i++) {
        void *p = HeapAlloc(fixed, 0, 32);
        if (!p)
            fail("fixed heap OOM due to deferred ring");
        if (!HeapFree(fixed, 0, p))
            fail("fixed heap free");
    }
    if (!HeapDestroy(fixed))
        fail("HeapDestroy fixed");
}

typedef HRESULT(WINAPI *PFN_DSCreate8)(LPCGUID, LPDIRECTSOUND8 *, IUnknown *);
typedef HRESULT(WINAPI *PFN_DllCanUnloadNow)(void);

static void test_dsound_unload_safe(void)
{
    for (int iter = 0; iter < 5; iter++) {
        HMODULE mod = LoadLibraryW(L"dsound.dll");
        if (!mod)
            fail("LoadLibraryW dsound.dll");
        PFN_DSCreate8 create8 = (PFN_DSCreate8)GetProcAddress(mod, "DirectSoundCreate8");
        PFN_DllCanUnloadNow can_unload = (PFN_DllCanUnloadNow)GetProcAddress(mod, "DllCanUnloadNow");
        if (!create8 || !can_unload)
            fail("GetProcAddress dsound");

        IDirectSound8 *ds = nullptr;
        HRESULT hr = create8(nullptr, &ds, nullptr);
        if (hr == DS_OK && ds) {
            if (can_unload() != S_FALSE)
                fail("DllCanUnloadNow returned S_OK while device alive");

            WAVEFORMATEX fmt = {};
            fmt.wFormatTag = WAVE_FORMAT_PCM;
            fmt.nChannels = 2;
            fmt.nSamplesPerSec = 44100;
            fmt.wBitsPerSample = 16;
            fmt.nBlockAlign = 4;
            fmt.nAvgBytesPerSec = 44100 * 4;

            DSBUFFERDESC desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = DSBCAPS_GLOBALFOCUS;
            desc.dwBufferBytes = 44100 * 4 / 10;
            desc.lpwfxFormat = &fmt;

            IDirectSoundBuffer *buf = nullptr;
            if (ds->lpVtbl->CreateSoundBuffer(ds, &desc, &buf, nullptr) == DS_OK && buf) {
                buf->lpVtbl->Play(buf, 0, 0, DSBPLAY_LOOPING);
                Sleep(25);
                buf->lpVtbl->Stop(buf);
                buf->lpVtbl->Release(buf);
            }
            ds->lpVtbl->Release(ds);
            if (can_unload() != S_OK)
                fail("DllCanUnloadNow returned S_FALSE after device release");
        }

        if (!FreeLibrary(mod))
            fail("FreeLibrary dsound.dll");
        /* Previously the orphaned mixer thread woke after ~3-5ms and crashed
         * executing unmapped dsound.dll! */
        Sleep(60);
    }
}

void mainCRTStartup(void)
{
    test_heap_small_payload_preserved();
    test_dsound_unload_safe();
    say("REGRESSION PASS heap-uaf-and-dsound-unload\n");
    ExitProcess(0);
}
