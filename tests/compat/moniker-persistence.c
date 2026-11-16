/* Independent OLE persistence regression: no application, registry edits or files. */
#include <mime/win32/ole2.h>
WINOLEAPI HRESULT WINAPI CreatePointerMoniker(IUnknown *object, IMoniker **moniker);

static unsigned failures;
static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}
#define CHECK(c, s) do { if (!(c)) { out("FAIL " s "\n"); failures++; } } while (0)
static void release(IMoniker *m) { if (m) m->lpVtbl->Release(m); }
static void rewind_stream(IStream *s)
{
    LARGE_INTEGER zero = {.QuadPart = 0};
    CHECK(s->lpVtbl->Seek(s, zero, STREAM_SEEK_SET, nullptr) == S_OK, "seek");
}

static void roundtrip(IMoniker *m, ULONG expected_count)
{
    IStream *s = nullptr;
    CHECK(CreateStreamOnHGlobal(nullptr, TRUE, &s) == S_OK, "create stream");
    if (!s) return;
    ULARGE_INTEGER maximum;
    HRESULT hr = m->lpVtbl->GetSizeMax(m, &maximum);
    CHECK(hr == S_OK, "size maximum");
    hr = OleSaveToStream((IPersistStream *)m, s);
    CHECK(hr == S_OK, "save composite");
    if (hr == S_OK) {
        STATSTG stat;
        CHECK(s->lpVtbl->Stat(s, &stat, STATFLAG_NONAME) == S_OK, "stat");
        CHECK(maximum.QuadPart + sizeof(CLSID) >= stat.cbSize.QuadPart, "size bounds saved bytes");
        rewind_stream(s);
        CLSID cls;
        ULONG count = 0, read = 0;
        CHECK(s->lpVtbl->Read(s, &cls, sizeof(cls), &read) == S_OK && read == sizeof(cls), "class bytes");
        CHECK(cls.Data1 == 0x309, "composite class");
        CHECK(s->lpVtbl->Read(s, &count, sizeof(count), &read) == S_OK && count == expected_count,
              "flattened component count");
        rewind_stream(s);
        IMoniker *loaded = nullptr;
        hr = OleLoadFromStream(s, &IID_IMoniker, (void **)&loaded);
        CHECK(hr == S_OK && loaded, "load by system class");
        if (loaded) {
            CHECK(m->lpVtbl->IsEqual(m, loaded) == S_OK, "component order and values");
            LPOLESTR a = nullptr, b = nullptr;
            CHECK(m->lpVtbl->GetDisplayName(m, nullptr, nullptr, &a) == S_OK, "source name");
            CHECK(loaded->lpVtbl->GetDisplayName(loaded, nullptr, nullptr, &b) == S_OK, "loaded name");
            BOOL equal = a && b;
            if (equal) { unsigned i = 0; while (a[i] && a[i] == b[i]) i++; equal = a[i] == b[i]; }
            CHECK(equal, "display name preserved");
            CoTaskMemFree(a); CoTaskMemFree(b);
            /* A failed Load must preserve the receiver's existing state. */
            ULARGE_INTEGER short_size = {.QuadPart = sizeof(CLSID) + sizeof(ULONG) + 3};
            CHECK(s->lpVtbl->SetSize(s, short_size) == S_OK, "truncate fixture");
            LARGE_INTEGER after_class = {.QuadPart = sizeof(CLSID)};
            CHECK(s->lpVtbl->Seek(s, after_class, STREAM_SEEK_SET, nullptr) == S_OK, "seek payload");
            CHECK(FAILED(loaded->lpVtbl->Load(loaded, s)), "truncated load rejected");
            CHECK(m->lpVtbl->IsEqual(m, loaded) == S_OK, "failed load is transactional");
            release(loaded);
        }
    }
    s->lpVtbl->Release(s);
}

void mainCRTStartup(void)
{
    CHECK(OleInitialize(nullptr) == S_OK, "initialize");
    IMoniker *file = nullptr, *item = nullptr, *extra = nullptr, *pair = nullptr, *nested = nullptr;
    CHECK(CreateFileMoniker(L"C:\\Mime-test\\circle.dwg", &file) == S_OK, "file");
    CHECK(CreateItemMoniker(L"!", L"circle", &item) == S_OK, "item");
    CHECK(CreateItemMoniker(L"!", L"part", &extra) == S_OK, "extra");
    if (file && item && extra) {
        CHECK(CreateGenericComposite(file, item, &pair) == S_OK, "pair");
        if (pair) {
            roundtrip(pair, 2);
            CHECK(CreateGenericComposite(pair, extra, &nested) == S_OK, "nested");
            if (nested) roundtrip(nested, 3);
        }
    }
    IMoniker *pointer = nullptr;
    IStream *s = nullptr;
    CHECK(CreatePointerMoniker(nullptr, &pointer) == S_OK, "pointer");
    CHECK(CreateStreamOnHGlobal(nullptr, TRUE, &s) == S_OK, "pointer stream");
    if (pointer && s) CHECK(FAILED(OleSaveToStream((IPersistStream *)pointer, s)), "pointer remains nonpersistent");
    if (s) s->lpVtbl->Release(s);
    release(pointer); release(nested); release(pair); release(extra); release(item); release(file);
    OleUninitialize();
    out(failures ? "REGRESSION FAIL\n" : "REGRESSION PASS\n");
    ExitProcess(failures ? 1 : 0);
}
