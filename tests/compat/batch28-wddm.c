#include "batch28-check.h"
#include <mime/display_config.h>
#include <mime/win32/dxgi.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winspool.h>

/* The guest SDK currently omits the public CCD structs and these GDI thunks. */
typedef struct { UINT n, d; } Rational;
typedef struct {
    struct { LUID adapter; UINT id, mode, status; } source;
    struct { LUID adapter; UINT id, mode, technology, rotation, scaling;
             Rational refresh; UINT scan; BOOL available; UINT status; } target;
    UINT flags;
} Path;
typedef struct {
    UINT type, id;
    LUID adapter;
    union {
        MIME_VIDEO_SIGNAL signal;
        struct { UINT width, height, format; POINT position; } source;
        struct { POINT size; RECT region, clip; } desktop;
    };
} Mode;
typedef struct { UINT type, size; LUID adapter; UINT id; WCHAR name[32]; } SourceName;
typedef struct { UINT handle; LUID adapter; UINT sources; BOOL precise; } Adapter;
typedef struct { UINT count; Adapter *list; } Enumeration;
static_assert(sizeof(Path) == 72 && sizeof(Mode) == 64 && sizeof(SourceName) == 84);

WINUSERAPI LONG WINAPI GetDisplayConfigBufferSizes(UINT, UINT *, UINT *);
WINUSERAPI LONG WINAPI QueryDisplayConfig(UINT, UINT *, void *, UINT *, void *, UINT *);
WINUSERAPI LONG WINAPI DisplayConfigGetDeviceInfo(void *);
WINGDIAPI NTSTATUS WINAPI D3DKMTEnumAdapters2(Enumeration *);
WINGDIAPI NTSTATUS WINAPI D3DKMTOpenAdapterFromHdc(MIME_KMT_OPEN_DC *);
WINGDIAPI NTSTATUS WINAPI D3DKMTCloseAdapter(const UINT *);
WINGDIAPI NTSTATUS WINAPI D3DKMTGetDisplayModeList(MIME_KMT_MODE_LIST *);
WINGDIAPI NTSTATUS WINAPI D3DKMTQueryAdapterInfo(const MIME_KMT_QUERY *);

static BOOL same(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static void untouched(const void *ptr, SIZE_T size)
{
    const BYTE *p = ptr;
    for (SIZE_T i = 0; i < size; ++i)
        REQUIRE(p[i] == 0xa5);
}

static void check_modes(UINT adapter, const Path *path, const Mode *source, const Mode *target)
{
    struct { UINT source; MIME_KMT_MODE mode; } current;
    memset(&current, 0xa5, sizeof(current));
    current.source = path->source.id;
    MIME_KMT_QUERY query = {adapter, 9, &current, sizeof(current) - 1};
    EXPECT(D3DKMTQueryAdapterInfo(&query), STATUS_INVALID_PARAMETER);
    untouched(&current.mode, sizeof(current.mode));
    query.Size++;
    EXPECT(D3DKMTQueryAdapterInfo(&query), 0);
    REQUIRE(current.mode.Width == source->source.width && current.mode.Height == source->source.height);
    REQUIRE(current.mode.Width == target->signal.ActiveWidth && current.mode.Height == target->signal.ActiveHeight);
    REQUIRE(current.mode.RefreshDenominator && path->target.refresh.d && target->signal.VSyncDenominator);
    REQUIRE(current.mode.RefreshNumerator && (UINT64)current.mode.RefreshNumerator * path->target.refresh.d ==
            (UINT64)path->target.refresh.n * current.mode.RefreshDenominator);
    REQUIRE((UINT64)target->signal.VSyncNumerator * path->target.refresh.d ==
            (UINT64)path->target.refresh.n * target->signal.VSyncDenominator);

    MIME_KMT_MODE_LIST list = {.Adapter = adapter, .Source = path->source.id};
    EXPECT(D3DKMTGetDisplayModeList(&list), 0);
    UINT n = list.Count;
    REQUIRE(n && n < 65536);
    SIZE_T bytes = (n + 1) * sizeof(*list.Modes);
    list.Modes = HeapAlloc(GetProcessHeap(), 0, bytes);
    REQUIRE(list.Modes);
    memset(list.Modes, 0xa5, bytes);
    list.Count--;
    EXPECT(D3DKMTGetDisplayModeList(&list), STATUS_BUFFER_TOO_SMALL);
    REQUIRE(list.Count == n);
    untouched(list.Modes, bytes);
    EXPECT(D3DKMTGetDisplayModeList(&list), 0);
    REQUIRE(list.Count == n);
    untouched(list.Modes + n, sizeof(*list.Modes));
    BOOL found = FALSE;
    for (UINT i = 0; i < n; i++) {
        MIME_KMT_MODE m = list.Modes[i];
        if (m.Width == current.mode.Width && m.Height == current.mode.Height && m.Format == current.mode.Format &&
            m.RefreshDenominator && (UINT64)m.RefreshNumerator * current.mode.RefreshDenominator ==
                                    (UINT64)current.mode.RefreshNumerator * m.RefreshDenominator)
            found = TRUE;
    }
    REQUIRE(found);
    HeapFree(GetProcessHeap(), 0, list.Modes);
}

static void check_output(IDXGIFactory4 *factory, const SourceName *name, UINT count)
{
    IDXGIAdapter *adapter = nullptr;
    EXPECT(factory->lpVtbl->EnumAdapterByLuid(factory, name->adapter, &IID_IDXGIAdapter, (void **)&adapter), S_OK);
    BOOL matched = FALSE;
    IDXGIOutput *output;
    for (UINT i = 0; i < count; i++) {
        EXPECT(adapter->lpVtbl->EnumOutputs(adapter, i, &output), S_OK);
        DXGI_OUTPUT_DESC desc;
        EXPECT(output->lpVtbl->GetDesc(output, &desc), S_OK);
        output->lpVtbl->Release(output);
        if (!lstrcmpiW(desc.DeviceName, name->name)) {
            REQUIRE(desc.AttachedToDesktop && desc.Monitor && !matched);
            matched = TRUE;
        }
    }
    REQUIRE(matched);
    EXPECT(adapter->lpVtbl->EnumOutputs(adapter, count, &output), DXGI_ERROR_NOT_FOUND);
    adapter->lpVtbl->Release(adapter);
}

static void topology(UINT flags, Enumeration adapters, MIME_KMT_OPEN_DC dc, IDXGIFactory4 *factory)
{
    UINT np, nm;
    EXPECT(GetDisplayConfigBufferSizes(flags, &np, &nm), 0);
    BOOL virt = !!(flags & MIME_QDC_VIRTUAL);
    BOOL database = (flags & 7) == MIME_QDC_DATABASE;
    UINT kind = 0, *topology_id = database ? &kind : nullptr;
    REQUIRE(np && np <= MIME_USER_MAX_MONITORS && nm == np * (virt ? 3 : 2));
    Path paths[MIME_USER_MAX_MONITORS + 1];
    Mode modes[3 * MIME_USER_MAX_MONITORS + 1];
    memset(paths, 0xa5, sizeof(paths));
    memset(modes, 0xa5, sizeof(modes));
    for (UINT i = 0; i < 2; ++i) {
        UINT p = np - (i == 0), m = nm - (i == 1);
        EXPECT(QueryDisplayConfig(flags, &p, paths, &m, modes, topology_id), ERROR_INSUFFICIENT_BUFFER);
        untouched(paths, sizeof(paths));
        untouched(modes, sizeof(modes));
    }
    UINT p = np, m = nm;
    EXPECT(QueryDisplayConfig(flags, &p, paths, &m, modes, topology_id), 0);
    REQUIRE(p == np && m == nm);
    if (database)
        REQUIRE(kind == 1 || kind == 2 || kind == 4 || kind == 8);
    untouched(paths + p, sizeof(Path));
    untouched(modes + m, sizeof(Mode));
    BOOL saw_dc = FALSE;
    for (UINT i = 0; i < np; ++i) {
        Path path = paths[i];
        REQUIRE((path.flags & 1) && path.target.available && same(path.source.adapter, path.target.adapter));
        EXPECT(path.target.scaling, database ? 4 : 1);
        UINT s = path.source.mode, t = path.target.mode;
        if (virt) {
            REQUIRE(path.flags & 8);
            UINT image = t & 0xffff;
            s >>= 16;
            t >>= 16;
            REQUIRE(image < nm && modes[image].type == 3 && modes[image].id == path.target.id);
            REQUIRE(same(modes[image].adapter, path.target.adapter));
        }
        REQUIRE(s < nm && t < nm && modes[s].type == 1 && modes[t].type == 2);
        REQUIRE(modes[s].id == path.source.id && modes[t].id == path.target.id);
        REQUIRE(same(modes[s].adapter, path.source.adapter) && same(modes[t].adapter, path.target.adapter));
        for (UINT j = 0; j < i; ++j)
            REQUIRE(!same(path.target.adapter, paths[j].target.adapter) || path.target.id != paths[j].target.id);
        SourceName name = {1, sizeof(name), path.source.adapter, path.source.id};
        EXPECT(DisplayConfigGetDeviceInfo(&name), 0);
        REQUIRE(name.name[0] && !name.name[31]);
        const DPI_AWARENESS_CONTEXT awareness[] = {DPI_AWARENESS_CONTEXT_UNAWARE,
                                                   DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2};
        for (UINT context = 0; context < RTL_NUMBER_OF(awareness); context++) {
            DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(awareness[context]);
            REQUIRE(previous);
            MIME_KMT_OPEN_DC named = {.Dc = CreateDCW(L"DISPLAY", name.name, nullptr, nullptr)};
            REQUIRE(named.Dc);
            EXPECT(D3DKMTOpenAdapterFromHdc(&named), 0);
            REQUIRE(named.Source == path.source.id && same(named.Luid, path.source.adapter));
            check_modes(named.Adapter, &path, &modes[s], &modes[t]);
            EXPECT(D3DKMTCloseAdapter(&named.Adapter), 0);
            REQUIRE(DeleteDC(named.Dc));
            REQUIRE(SetThreadDpiAwarenessContext(previous));
        }
        DEVMODEW settings = {.dmSize = sizeof(settings)};
        REQUIRE(EnumDisplaySettingsW(name.name, ENUM_CURRENT_SETTINGS, &settings));
        REQUIRE(settings.dmPelsWidth == modes[s].source.width && settings.dmPelsHeight == modes[s].source.height);
        REQUIRE(settings.dmPosition.x == modes[s].source.position.x && settings.dmPosition.y == modes[s].source.position.y);
        UINT a = 0;
        while (a < adapters.count && !same(adapters.list[a].adapter, path.source.adapter))
            ++a;
        REQUIRE(a < adapters.count);
        UINT sources = 0;
        for (UINT j = 0; j < np; ++j)
            sources += same(paths[j].source.adapter, path.source.adapter);
        REQUIRE(adapters.list[a].sources == sources);
        check_output(factory, &name, sources);
        check_modes(adapters.list[a].handle, &path, &modes[s], &modes[t]);
        if (same(dc.Luid, path.source.adapter) && dc.Source == path.source.id) {
            check_modes(dc.Adapter, &path, &modes[s], &modes[t]);
            saw_dc = TRUE;
        }
    }
    REQUIRE(saw_dc);
}

void mainCRTStartup(void)
{
    Enumeration adapters = {};
    EXPECT(D3DKMTEnumAdapters2(&adapters), 0);
    UINT count = adapters.count;
    Adapter records[17];
    REQUIRE(count && count < RTL_NUMBER_OF(records));
    memset(records, 0xa5, sizeof(records));
    adapters.list = records;
    adapters.count--;
    EXPECT(D3DKMTEnumAdapters2(&adapters), STATUS_BUFFER_TOO_SMALL);
    REQUIRE(adapters.count == count);
    untouched(records, sizeof(records));
    EXPECT(D3DKMTEnumAdapters2(&adapters), 0);
    REQUIRE(adapters.count == count);
    untouched(records + count, sizeof(Adapter));
    MIME_KMT_OPEN_DC dc = {.Dc = GetDC(nullptr)};
    REQUIRE(dc.Dc);
    EXPECT(D3DKMTOpenAdapterFromHdc(&dc), 0);
    IDXGIFactory4 *factory = nullptr;
    EXPECT(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory), S_OK);
    topology(MIME_QDC_ACTIVE, adapters, dc, factory);
    topology(MIME_QDC_ACTIVE | MIME_QDC_VIRTUAL, adapters, dc, factory);
    topology(MIME_QDC_ALL_PATHS, adapters, dc, factory);
    topology(MIME_QDC_DATABASE, adapters, dc, factory);
    UINT version = 0xa5a5a5a5u;
    MIME_KMT_QUERY query = {dc.Adapter, 13, &version, sizeof(version)};
    EXPECT(D3DKMTQueryAdapterInfo(&query), STATUS_NOT_SUPPORTED);
    REQUIRE(version == 0xa5a5a5a5u);
    factory->lpVtbl->Release(factory);
    for (UINT i = 0; i < count; ++i)
        EXPECT(D3DKMTCloseAdapter(&records[i].handle), 0);
    MIME_KMT_MODE_LIST list = {.Adapter = dc.Adapter, .Source = dc.Source};
    EXPECT(D3DKMTGetDisplayModeList(&list), 0);
    EXPECT(D3DKMTCloseAdapter(&dc.Adapter), 0);
    EXPECT(D3DKMTGetDisplayModeList(&list), STATUS_INVALID_PARAMETER);
    ReleaseDC(nullptr, dc.Dc);
    message("REGRESSION PASS batch28-wddm\r\n");
    ExitProcess(0);
}
