#!/usr/bin/env python3
"""Run the win32k layer and DirectComposition frame regressions without a guest."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
test = r'''
#include <assert.h>
#include <stdlib.h>
#include "screen.c"
#include "gdi/region.c"

/* Count notifications without sending a host hypercall. */
static int updates;
void *W32Alloc(SIZE_T size) { return calloc(1, size); }
void W32Free(void *p) { free(p); }
#define UserEnter() ((void)0)
#define UserLeave() ((void)0)
#define WndLookup(hwnd) ((WND *)(hwnd))
#define WndIsTopLevel(w) FALSE
#define WndInvalidateRegion(...) ((void)0)
#define ScreenLayersChanged(w) (++updates)
#define W32SetLastError(error) abort()
#define PaintRetireSurface(s) abort()
#include "layered.c"

/* The swap chain path must never attempt a window capture. */
#include "dcomp_private.h"
#define IsWindow(hwnd) FALSE
#define NtUserMimeCapture(...) (abort(),0)
#include "surface.c"

static HRESULT status;
static HRESULT STDMETHODCALLTYPE get_frame(IMimeDXGICompositionSource *source, MIME_COMPOSITION_FRAME *frame)
{
    return status;
}

static void frame_results(void)
{
    static const IMimeDXGICompositionSourceVtbl vt = {.GetFrame = get_frame};
    IMimeDXGICompositionSource source = {&vt};
    DcContent content = {.kind = DCC_SWAPCHAIN, .source = &source};
    DcFrame frame;
    status = S_FALSE;
    assert(DcContentFrame(&content, nullptr, 0, &frame) == S_FALSE);
    status = E_FAIL;
    assert(DcContentFrame(&content, nullptr, 0, &frame) == E_FAIL);
    status = DXGI_ERROR_DEVICE_REMOVED;
    assert(DcContentFrame(&content, nullptr, 0, &frame) == DXGI_ERROR_DEVICE_REMOVED);
}

static void check_area(WND *top, WND *window, LONG left)
{
    REGION area;
    layer_area(top, window, TRUE, &area);
    assert(area.Count == 1 && area.Extents.left == left && area.Extents.right == 64);
    RgnFree(&area);
}

static void occlusion(BOOLEAN sibling)
{
    WND top = {.ClientRect = {0, 0, 64, 64}};
    WND back = {.Parent = &top, .Style = WS_VISIBLE, .ClientRect = top.ClientRect, .WindowRect = top.ClientRect};
    WND cover = {.Parent = &top, .Next = sibling ? &back : nullptr, .Style = WS_VISIBLE,
                 .ExStyle = WS_EX_LAYERED, .WindowRect = {0, 0, 16, 64}};
    top.FirstChild = &cover;
    WND *window = sibling ? &back : &top;
    const BYTE alpha[] = {0, 255, 0};
    updates = 0;
    for (int i = 0; i < 3; i++) {
        assert(NtUserSetLayeredWindowAttributes((HWND)&cover, 0, alpha[i], LWA_ALPHA));
        assert(updates == i + 1);
        check_area(&top, window, alpha[i] ? 16 : 0);
    }
    assert(NtUserSetLayeredWindowAttributes((HWND)&cover, 0, 0, LWA_COLORKEY));
    assert(updates == 4);
    check_area(&top, window, 16);
    assert(NtUserSetLayeredWindowAttributes((HWND)&cover, 0, 128, LWA_ALPHA));
    assert(updates == 5);
    check_area(&top, window, 16);
    cover.ExStyle |= WS_EX_TRANSPARENT;
    check_area(&top, window, 0);
    cover.ExStyle = WS_EX_LAYERED;
    assert(NtUserSetLayeredWindowAttributes((HWND)&cover, 0, 0, LWA_ALPHA));
    cover.ExStyle = 0;
    LayerStyleChanged(&cover);
    assert(updates == 7);
    check_area(&top, window, 16);
}

int main(void)
{
    occlusion(FALSE);
    occlusion(TRUE);
    frame_results();
    return 0;
}
'''

with tempfile.TemporaryDirectory(dir=root) as directory:
    out = Path(directory)
    # Match Windows integer widths on LP64, as in u3-sync-host.py.
    nt = (root / 'guest/include/mime/nt.h').read_text()
    nt = nt.replace('typedef long LONG,', 'typedef int LONG,')
    nt = nt.replace('typedef unsigned long ULONG,', 'typedef unsigned int ULONG,')
    nt = nt.replace('typedef unsigned long long ULONGLONG,', 'typedef uint64_t ULONGLONG,')
    (out / 'mime').mkdir()
    (out / 'mime/nt.h').write_text(nt)
    subprocess.run([
        'clang', '-std=c23', '-fms-extensions', '-fshort-wchar', '-D_WIN64', '-D_WIN32',
        '-Wno-ignored-attributes', '-O2', '-fsanitize=undefined', '-fno-sanitize-recover=all',
        '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-I', out,
        '-Iguest/include', '-Iinclude', '-Iguest/rtl', '-Iguest/lib', '-Ithird_party/khronos',
        '-Iguest/win32k', '-Iguest/dcomp', '-Igen', '-x', 'c', '-', '-o', out / 'test',
    ], input=test, text=True, cwd=root, env=dict(os.environ, TMPDIR=directory), check=True)
    subprocess.run([out / 'test'], check=True)
