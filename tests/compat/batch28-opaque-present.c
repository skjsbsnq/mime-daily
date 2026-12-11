#include "batch28-check.h"
#include <mime/ntuser.h>

enum { width = 41, height = 31 };

static BOOL prepare(HWND window, MIME_OPAQUE_PRESENT *frame)
{
    return !!NtUserCallHwndParam(window, (ULONG_PTR)frame, MIME_HWNDPARAM_PREPAREOPAQUE);
}

static BOOL submit(HWND window, MIME_OPAQUE_PRESENT frame, HBITMAP bitmap)
{
    frame.Bitmap = (ULONG)(ULONG_PTR)bitmap;
    return !!NtUserCallHwndParam(window, (ULONG_PTR)&frame, MIME_HWNDPARAM_PRESENTOPAQUE);
}

static NTSTATUS submit_bits(HWND window, MIME_OPAQUE_PRESENT target, const void *pixels, UINT pitch)
{
    MIME_OPAQUE_BITS frame = {target, pitch, (ULONG64)(ULONG_PTR)pixels};
    return (NTSTATUS)NtUserCallHwndParam(window, (ULONG_PTR)&frame, MIME_HWNDPARAM_PRESENTOPAQUEBITS);
}

static void sample(HWND window)
{
    HDC dc = GetDC(window);
    REQUIRE(dc);
    REQUIRE(GetPixel(dc, 3, 7) == RGB(0x34, 0x79, 0xcd));
    REQUIRE(GetPixel(dc, 32, 19) == RGB(0xe7, 0xa2, 0x18));
    ReleaseDC(window, dc);
}

void mainCRTStartup(void)
{
    REQUIRE(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    MIME_MONITOR_INFO monitors[MIME_USER_MAX_MONITORS];
    UINT n = (UINT)NtUserCallTwoParam((ULONG_PTR)monitors, RTL_NUMBER_OF(monitors), MIME_TWOPARAM_GETMONITORS);
    REQUIRE(n && n <= RTL_NUMBER_OF(monitors));
    UINT i = 0;
    while (i < n && (monitors[i].Flags & MIME_MONITORINFOF_HDR))
        ++i;
    BOOL hdr = i == n;
    RECT bounds = monitors[hdr ? 0 : i].Rect;
    REQUIRE(bounds.right - bounds.left >= width + 20 && bounds.bottom - bounds.top >= height + 20);
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                    .lpszClassName = L"Batch28OpaquePresent"};
    REQUIRE(RegisterClassW(&wc));
    int x = bounds.left + 8, y = bounds.top + 8;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Opaque output", WS_VISIBLE | WS_POPUP,
                                x, y, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    REQUIRE(hwnd);
    UpdateWindow(hwnd);
    MIME_OPAQUE_PRESENT frame;
    if (hdr) {
        REQUIRE(!prepare(hwnd, &frame));
        DestroyWindow(hwnd);
        message("REGRESSION PASS batch28-opaque-present HDR rejection. No SDR monitor for submission.\r\n");
        ExitProcess(0);
    }
    REQUIRE(prepare(hwnd, &frame));
    REQUIRE(frame.Width == width && frame.Height == height);
    UINT colors[width * height];
    for (UINT j = 0; j < RTL_NUMBER_OF(colors); ++j)
        colors[j] = j % width < 13 ? 0xff3479cd : 0xffe7a218;
    HBITMAP bitmap = CreateBitmap(width, height, 1, 32, nullptr);
    REQUIRE(bitmap && SetBitmapBits(bitmap, sizeof(colors), colors) == sizeof(colors));
    REQUIRE(submit(hwnd, frame, bitmap));
    sample(hwnd);

    /* A single translucent texel at the very end rejects the entire submission. */
    for (UINT j = 0; j < RTL_NUMBER_OF(colors); ++j)
        colors[j] = 0xffd71a82;
    colors[width * height - 1] &= 0x7fffffff;
    REQUIRE(SetBitmapBits(bitmap, sizeof(colors), colors) == sizeof(colors));
    REQUIRE(prepare(hwnd, &frame) && !submit(hwnd, frame, bitmap));
    sample(hwnd);
    static UINT padded[height][width + 3];
    for (UINT y = 0; y < height; y++)
        memcpy(padded[y], colors + y * width, width * sizeof(UINT));
    EXPECT(submit_bits(hwnd, frame, padded, sizeof(padded[0])), STATUS_NOT_SUPPORTED);
    sample(hwnd);
    padded[height - 1][width - 1] |= 0xff000000;
    EXPECT(submit_bits(hwnd, frame, padded, (width - 1) * sizeof(UINT)), STATUS_INVALID_PARAMETER);
    colors[width * height - 1] |= 0xff000000;
    REQUIRE(SetBitmapBits(bitmap, sizeof(colors), colors) == sizeof(colors));
    REQUIRE(SetWindowPos(hwnd, nullptr, x, y, width + 2, height + 2, SWP_NOZORDER | SWP_NOACTIVATE));
    REQUIRE(SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE));
    MIME_OPAQUE_PRESENT next;
    REQUIRE(prepare(hwnd, &next) && next.Width == frame.Width && next.Height == frame.Height);
    REQUIRE(!submit(hwnd, frame, bitmap));
    EXPECT(submit_bits(hwnd, frame, padded, sizeof(padded[0])), STATUS_RETRY);
    EXPECT(submit_bits(hwnd, next, padded, sizeof(padded[0])), STATUS_SUCCESS);
    for (UINT j = 0; j < n; j++) {
        RECT other = monitors[j].Rect;
        if (!(monitors[j].Flags & MIME_MONITORINFOF_HDR) ||
            other.right - other.left < width + 20 || other.bottom - other.top < height + 20)
            continue;
        REQUIRE(SetWindowPos(hwnd, nullptr, other.left + 8, other.top + 8, width, height,
                             SWP_NOZORDER | SWP_NOACTIVATE));
        REQUIRE(!prepare(hwnd, &next));
        REQUIRE(SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE));
        REQUIRE(prepare(hwnd, &next));
        EXPECT(submit_bits(hwnd, next, padded, sizeof(padded[0])), STATUS_SUCCESS);
        break;
    }
    HDC dc = GetDC(hwnd);
    REQUIRE(dc && GetPixel(dc, 3, 7) == RGB(0xd7, 0x1a, 0x82));
    ReleaseDC(hwnd, dc);
    ShowWindow(hwnd, SW_HIDE);
    REQUIRE(!prepare(hwnd, &next));
    REQUIRE(DeleteObject(bitmap));
    DestroyWindow(hwnd);
    message("REGRESSION PASS batch28-opaque-present SDR submitted, translucent and stale frames rejected.\r\n");
    ExitProcess(0);
}
