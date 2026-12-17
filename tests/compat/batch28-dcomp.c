#include "batch28-check.h"
#include <mime/win32/d3d11.h>
#include <mime/win32/winuser.h>
#include <mime/dcomp_mime.h>
#include <mime/dxgi_mime.h>
#include <mime/ntuser.h>

int _fltused;
static ID3D11DeviceContext *context;
static IMimeDCompositionDevice *readback;
static IDCompositionTarget *target;

static HWND window(int x, DWORD ex_style)
{
    HWND hwnd = CreateWindowExW(ex_style, L"Batch28Composition", L"Batch28 composition", WS_POPUP | WS_VISIBLE,
                                x, 64, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hwnd);
    return hwnd;
}

/* Colors in target BGRA byte order, with an asymmetric vertical boundary. */
static void paint(IDXGISwapChain *chain, UINT left, UINT right)
{
    ID3D11Texture2D *back = nullptr;
    EXPECT(chain->lpVtbl->GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back), S_OK);
    D3D11_TEXTURE2D_DESC desc;
    back->lpVtbl->GetDesc(back, &desc);
    REQUIRE(desc.Width && desc.Height && desc.Width <= 64 && desc.Height <= 64);
    static UINT pixels[64 * 64];
    for (UINT y = 0; y < desc.Height; ++y)
        for (UINT x = 0; x < desc.Width; ++x) {
            UINT c = x < desc.Width / 3 ? left : right;
            if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
                c = (c & 0xff00ff00) | ((c >> 16) & 255) | ((c & 255) << 16);
            pixels[y * desc.Width + x] = c;
        }
    context->lpVtbl->UpdateSubresource(context, (ID3D11Resource *)back, 0, nullptr, pixels, desc.Width * 4, 0);
    back->lpVtbl->Release(back);
}

static void pixel(LONG x, LONG y, UINT expected)
{
    RECT rect = {x, y, x + 1, y + 1};
    UINT actual = ~expected;
    EXPECT(readback->lpVtbl->ReadTarget(readback, target, &rect, &actual, sizeof(actual)), S_OK);
    EXPECT(actual, expected);
}

static void commit_frame(IDCompositionDevice *device)
{
    ULONGLONG deadline = GetTickCount64() + 2000;
    HRESULT hr;
    do {
        hr = device->lpVtbl->Commit(device);
        if (hr != S_FALSE)
            break;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    EXPECT(hr, S_OK);
}

static void host_pixels(HWND output, UINT left, UINT right)
{
    MIME_CAPTURE_WINDOW shot = {.Flags = MIME_CAPTURE_CLIENT_ONLY | MIME_CAPTURE_FULL_CONTENT};
    static UINT data[64 * 64];
    EXPECT(NtUserMimeCapture(MIME_CAPOP_WINDOW, (ULONG)(ULONG_PTR)output, (PUCHAR)&shot,
                             (PUCHAR)data, sizeof(data)), STATUS_SUCCESS);
    REQUIRE(shot.Width == 64 && shot.Height == 64);
    EXPECT(data[8 * shot.Width + 4], left);
    EXPECT(data[8 * shot.Width + 44], right);
}

static void resource_luid(IDXGIFactory6 *factory, ID3D11Device *device, LUID expected)
{
    D3D11_TEXTURE2D_DESC td = {.Width = 16, .Height = 16, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_RENDER_TARGET,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    ID3D11Texture2D *texture = nullptr;
    EXPECT(device->lpVtbl->CreateTexture2D(device, &td, nullptr, &texture), S_OK);
    IDXGIResource1 *resource = nullptr;
    EXPECT(texture->lpVtbl->QueryInterface(texture, &IID_IDXGIResource1, (void **)&resource), S_OK);
    HANDLE readable = nullptr, no_access, read_only;
    EXPECT(resource->lpVtbl->CreateSharedHandle(resource, nullptr, 0x80000000u, nullptr, &readable),
           DXGI_ERROR_UNSUPPORTED);
    REQUIRE(!readable);
    EXPECT(resource->lpVtbl->CreateSharedHandle(resource, nullptr, 0x80000001u, nullptr, &readable), S_OK);
    REQUIRE(DuplicateHandle(GetCurrentProcess(), readable, GetCurrentProcess(), &no_access, 0, FALSE, 0));
    REQUIRE(DuplicateHandle(GetCurrentProcess(), readable, GetCurrentProcess(), &read_only, 1, FALSE, 0));
    ID3D11Device1 *dev1 = nullptr;
    EXPECT(device->lpVtbl->QueryInterface(device, &IID_ID3D11Device1, (void **)&dev1), S_OK);
    ID3D11Texture2D *opened = nullptr;
    EXPECT(dev1->lpVtbl->OpenSharedResource1(dev1, readable, &IID_ID3D11Texture2D, (void **)&opened), S_OK);
    REQUIRE(opened);
    opened->lpVtbl->Release(opened);
    opened = nullptr;
    EXPECT(dev1->lpVtbl->OpenSharedResource1(dev1, read_only, &IID_ID3D11Texture2D, (void **)&opened), HRESULT_FROM_NT(STATUS_ACCESS_DENIED));
    REQUIRE(!opened);
    dev1->lpVtbl->Release(dev1);
    resource->lpVtbl->Release(resource);
    texture->lpVtbl->Release(texture);
    LUID luid = {};
    EXPECT(factory->lpVtbl->GetSharedResourceAdapterLuid(factory, readable, &luid), S_OK);
    REQUIRE(luid.LowPart == expected.LowPart && luid.HighPart == expected.HighPart);
    luid = (LUID){};
    EXPECT(factory->lpVtbl->GetSharedResourceAdapterLuid(factory, read_only, &luid), S_OK);
    REQUIRE(luid.LowPart == expected.LowPart && luid.HighPart == expected.HighPart);
    REQUIRE(CloseHandle(read_only));
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    REQUIRE(event);
    REQUIRE(CloseHandle(readable));
    HANDLE rejected[] = {no_access, event, readable};
    for (UINT i = 0; i < RTL_NUMBER_OF(rejected); ++i) {
        luid = (LUID){0x76543210u, -3};
        EXPECT(factory->lpVtbl->GetSharedResourceAdapterLuid(factory, rejected[i], &luid), DXGI_ERROR_INVALID_CALL);
        REQUIRE(luid.LowPart == 0x76543210u && luid.HighPart == -3);
    }
    REQUIRE(CloseHandle(event) && CloseHandle(no_access));
}

void mainCRTStartup(void)
{
    SetProcessDPIAware();
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                    .lpszClassName = L"Batch28Composition"};
    REQUIRE(RegisterClassW(&wc));
    /* The opaque GDI fallback cannot submit to a no-redirection target. */
    HWND producer = window(40, 0), output = window(140, WS_EX_NOREDIRECTIONBITMAP);
    DXGI_SWAP_CHAIN_DESC desc = {.BufferDesc = {24, 18, {60, 1}, DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 1,
        .OutputWindow = producer, .Windowed = TRUE, .SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL};
    IDXGISwapChain *ordinary = nullptr;
    ID3D11Device *device = nullptr;
    IDXGIFactory6 *factory = nullptr;
    EXPECT(CreateDXGIFactory1(&IID_IDXGIFactory6, (void **)&factory), S_OK);
    IDXGIAdapter1 *preferred = nullptr;
    EXPECT(factory->lpVtbl->EnumAdapterByGpuPreference(factory, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                       &IID_IDXGIAdapter1, (void **)&preferred), S_OK);
    DXGI_ADAPTER_DESC1 gpu;
    EXPECT(preferred->lpVtbl->GetDesc1(preferred, &gpu), S_OK);
    IMimeDXGIAdapter *backend = nullptr;
    MIME_DXGI_VULKAN vk = {};
    EXPECT(preferred->lpVtbl->QueryInterface(preferred, &IID_IMimeDXGIAdapter, (void **)&backend), S_OK);
    EXPECT(backend->lpVtbl->GetVulkan(backend, &vk), S_OK);
    backend->lpVtbl->Release(backend);
    if (!vk.PhysicalDevice) {
        WCHAR require_gpu[2];
        REQUIRE(!GetEnvironmentVariableW(L"MIME_TEST_REQUIRE_GPU", require_gpu, RTL_NUMBER_OF(require_gpu)));
        REQUIRE(gpu.VendorId == 0x1414 && gpu.DeviceId == 0x8c && !vk.Instance);
        ID3D11Device *warp = nullptr;
        EXPECT(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &warp, nullptr, nullptr), S_OK);
        IDXGIDevice *missing = nullptr;
        EXPECT(warp->lpVtbl->QueryInterface(warp, &IID_IDXGIDevice, (void **)&missing), E_NOINTERFACE);
        REQUIRE(!missing);
        EXPECT(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
               D3D11_SDK_VERSION, &desc, &ordinary, &device, nullptr, &context), E_NOINTERFACE);
        REQUIRE(!ordinary && !device && !context);
        warp->lpVtbl->Release(warp);
        preferred->lpVtbl->Release(preferred);
        factory->lpVtbl->Release(factory);
        DestroyWindow(output);
        DestroyWindow(producer);
        message("REGRESSION PASS batch28-dcomp FALLBACK software WARP, legacy HWND chain returned E_NOINTERFACE. "
                "Hardware pixel cases skipped.\r\n");
        ExitProcess(0);
    }
    REQUIRE(vk.Instance);
    EXPECT(D3D11CreateDeviceAndSwapChain((IDXGIAdapter *)preferred, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
               D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
               &ordinary, &device, nullptr, &context), S_OK);
    IMimeDXGICompositionSource *source = nullptr;
    EXPECT(ordinary->lpVtbl->QueryInterface(ordinary, &IID_IMimeDXGICompositionSource, (void **)&source), E_NOINTERFACE);
    REQUIRE(!source);
    IDXGIDevice *dxgi = nullptr;
    EXPECT(device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi), S_OK);
    IDCompositionDevice *comp = nullptr;
    EXPECT(DCompositionCreateDevice(dxgi, &IID_IDCompositionDevice, (void **)&comp), S_OK);
    EXPECT(comp->lpVtbl->QueryInterface(comp, &IID_IMimeDCompositionDevice, (void **)&readback), S_OK);
    EXPECT(comp->lpVtbl->CreateTargetForHwnd(comp, output, TRUE, &target), S_OK);
    IDCompositionVisual *root = nullptr, *overlay = nullptr;
    EXPECT(comp->lpVtbl->CreateVisual(comp, &root), S_OK);
    EXPECT(comp->lpVtbl->CreateVisual(comp, &overlay), S_OK);
    EXPECT(target->lpVtbl->SetRoot(target, root), S_OK);
    EXPECT(root->lpVtbl->AddVisual(root, overlay, TRUE, nullptr), S_OK);

    DXGI_SWAP_CHAIN_DESC1 flip = {.Width = 64, .Height = 64, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    IDXGISwapChain1 *background = nullptr;
    EXPECT(factory->lpVtbl->CreateSwapChainForComposition(factory, (IUnknown *)device, &flip, nullptr, &background), S_OK);
    EXPECT(background->lpVtbl->QueryInterface(background, &IID_IMimeDXGICompositionSource, (void **)&source), S_OK);
    source->lpVtbl->Release(source);
    {
        /* A device without a rendering device yields to the content's device. Until an empty tree or a source's
         * first frame exists, Commit is still a successful asynchronous commit, not an S_FALSE retry. */
        HWND contract_hwnd = window(300, WS_EX_NOREDIRECTIONBITMAP);
        IDCompositionDevice *empty = nullptr;
        IDCompositionTarget *empty_target = nullptr;
        IDCompositionVisual *empty_root = nullptr;
        EXPECT(DCompositionCreateDevice(nullptr, &IID_IDCompositionDevice, (void **)&empty), S_OK);
        REQUIRE(empty != nullptr);
        EXPECT(empty->lpVtbl->CreateTargetForHwnd(empty, contract_hwnd, TRUE, &empty_target), S_OK);
        EXPECT(empty->lpVtbl->CreateVisual(empty, &empty_root), S_OK);
        EXPECT(empty_target->lpVtbl->SetRoot(empty_target, empty_root), S_OK);
        EXPECT(empty->lpVtbl->Commit(empty), S_OK);
        EXPECT(empty->lpVtbl->Commit(empty), S_OK);
        EXPECT(empty_root->lpVtbl->SetContent(empty_root, (IUnknown *)background), S_OK);
        EXPECT(empty->lpVtbl->Commit(empty), S_OK);
        empty_root->lpVtbl->Release(empty_root);
        empty_target->lpVtbl->Release(empty_target);
        empty->lpVtbl->Release(empty);
        DestroyWindow(contract_hwnd);
    }
    EXPECT(root->lpVtbl->SetContent(root, (IUnknown *)background), S_OK);
    commit_frame(comp);
    const UINT base = 0xff286193, accent = 0xffe4ad36;
    paint((IDXGISwapChain *)background, base, accent);
    EXPECT(background->lpVtbl->Present(background, 0, 0), S_OK);
    commit_frame(comp);
    pixel(4, 8, base);
    pixel(44, 8, accent);
    host_pixels(output, base, accent);
    message("GPU composition source updated the committed target on Present.\r\n");

    const UINT a = 0xffdc2163, b = 0xff19a74e, c = 0xff5879d6;
    paint(ordinary, a, b);
    EXPECT(ordinary->lpVtbl->Present(ordinary, 1, 0), S_OK);
    EXPECT(overlay->lpVtbl->SetContent(overlay, (IUnknown *)ordinary), S_OK);
    commit_frame(comp);
    pixel(3, 5, a);
    pixel(14, 7, b);
    pixel(29, 10, accent);
    paint(ordinary, c, a);
    EXPECT(ordinary->lpVtbl->Present(ordinary, 0, 0), S_OK);
    commit_frame(comp);
    pixel(3, 5, c);
    pixel(14, 7, a);
    host_pixels(output, c, accent);

    EXPECT(ordinary->lpVtbl->ResizeBuffers(ordinary, 1, 42, 29, DXGI_FORMAT_R8G8B8A8_UNORM, 0), S_OK);
    paint(ordinary, b, c);
    commit_frame(comp);
    pixel(10, 22, b);
    pixel(37, 25, c);
    pixel(49, 25, accent);

    /* A second device on the very same adapter must still be rejected. */
    HWND foreign_hwnd = window(240, 0);
    desc.OutputWindow = foreign_hwnd;
    ID3D11Device *other = nullptr;
    IDXGISwapChain *foreign = nullptr;
    EXPECT(D3D11CreateDeviceAndSwapChain((IDXGIAdapter *)preferred, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
               D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
               &foreign, &other, nullptr, nullptr), S_OK);
    EXPECT(overlay->lpVtbl->SetContent(overlay, (IUnknown *)foreign), DXGI_ERROR_UNSUPPORTED);
    commit_frame(comp);
    pixel(10, 22, b);
    pixel(37, 25, c);
    message("Cross-device SetContent returned DXGI_ERROR_UNSUPPORTED and retained the previous frame.\r\n");

    /* A linked chain can change format without SetContent. The underlying
       patterned visual must show through, both before and after reattachment. */
    const DXGI_FORMAT unsupported[] = {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
    for (UINT i = 0; i < RTL_NUMBER_OF(unsupported); ++i) {
        EXPECT(ordinary->lpVtbl->ResizeBuffers(ordinary, 1, 42, 29, unsupported[i], 0), S_OK);
        paint(ordinary, 0xffffffff, 0xffffffff);
        commit_frame(comp);
        pixel(10, 22, base);
        pixel(37, 25, accent);
        EXPECT(overlay->lpVtbl->SetContent(overlay, (IUnknown *)ordinary), S_OK);
        commit_frame(comp);
        pixel(10, 22, base);
        pixel(37, 25, accent);
        EXPECT(ordinary->lpVtbl->ResizeBuffers(ordinary, 1, 42, 29, DXGI_FORMAT_B8G8R8A8_UNORM, 0), S_OK);
        paint(ordinary, a, b);
        EXPECT(overlay->lpVtbl->SetContent(overlay, (IUnknown *)ordinary), S_OK);
        commit_frame(comp);
        pixel(10, 22, a);
        pixel(37, 25, b);
    }
    message("Ordinary sequential DX11 chain sampled across update, resize, unsupported format and recovery.\r\n");
    resource_luid(factory, device, gpu.AdapterLuid);

    foreign->lpVtbl->Release(foreign);
    other->lpVtbl->Release(other);
    target->lpVtbl->Release(target);
    root->lpVtbl->Release(root);
    overlay->lpVtbl->Release(overlay);
    readback->lpVtbl->Release(readback);
    comp->lpVtbl->Release(comp);
    background->lpVtbl->Release(background);
    ordinary->lpVtbl->Release(ordinary);
    dxgi->lpVtbl->Release(dxgi);
    context->lpVtbl->Release(context);
    device->lpVtbl->Release(device);
    preferred->lpVtbl->Release(preferred);
    factory->lpVtbl->Release(factory);
    DestroyWindow(foreign_hwnd);
    DestroyWindow(output);
    DestroyWindow(producer);
    message("REGRESSION PASS batch28-dcomp\r\n");
    ExitProcess(0);
}
