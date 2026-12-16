/*
 * dcomp.dll: DirectComposition objects and the compositor that draws them
 * into windows, all in the calling process. Commit turns the pending changes
 * into the tree the compositor draws, on the calling thread with the device's
 * Direct3D device.
 */
#ifndef DCOMP_PRIVATE_H
#define DCOMP_PRIVATE_H

#define MIME_BUILD_DCOMP
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/d3d11.h>
#include <mime/win32/dcomp.h>
#include <mime/dxgi_mime.h>
#include <mime/d2d_mime.h>
#include <mime/dcomp_mime.h>
#include <mime/vblank.h>

#define VTBL_FN(f) ((void *)(f))

#define E_ACCESSDENIED_HR ((HRESULT)0x80070005)
#define E_HANDLE_HR ((HRESULT)0x80070006)
#define RPC_E_WRONG_THREAD_HR ((HRESULT)0x8001010E)

#define DC_PI 3.14159265358979323846
#define DC_MIN(a, b) ((a) < (b) ? (a) : (b))

typedef struct DcDevice DcDevice;
typedef struct DcObject DcObject;
typedef struct DcAnimation DcAnimation;
typedef struct DcVisual DcVisual;
typedef struct DcTarget DcTarget;
typedef struct DcContent DcContent;
typedef struct DcSurface DcSurface;
typedef struct DcGpu DcGpu;

/* ------------------------------------------------------------------ objects */

typedef enum DcKind {
    DC_ANIMATION,
    DC_VISUAL,
    DC_TARGET,
    DC_TRANSFORM,
    DC_EFFECT_GROUP,
    DC_CLIP,
    DC_FILTER,
    DC_SURFACE,
    DC_TEXTURE,
    DC_DYNAMIC_TEXTURE,
    DC_FACTORY,
    DC_HANDLE_SURFACE,
    DC_HWND_SURFACE
} DcKind;

typedef struct DcClass {
    DcKind kind;
    /* copies the pending state into the committed one. */
    void (*commit)(DcObject *object);
    void (*destroy)(DcObject *object);
} DcClass;

/* refs counts program interface references and the ones the tree holds. every object keeps its device alive. */
struct DcObject {
    const DcClass *cls;
    LONG refs;
    DcDevice *device;
    DcObject *dirty_next, *dirty_prev;
    BOOL dirty;
};

void DcObjectInit(DcObject *object, DcDevice *device, const DcClass *cls);
ULONG DcObjectAddRef(DcObject *object);
ULONG DcObjectRelease(DcObject *object);
/* called with the device lock held. */
void DcObjectDirty(DcObject *object);
void DcObjectUndirty(DcObject *object);
/* the referenced object behind an interface pointer of this dll, or NULL. */
DcObject *DcObjectFrom(IUnknown *unknown);

MIME_DEFINE_GUID(IID_MimeDcObject, 0x2F1B6A90, 0x3C74, 0x4D58, 0x81, 0xE6, 0xA9, 0x47, 0x0B, 0x5C, 0xDE, 0x12);

typedef struct DcInterface {
    const GUID *iid;
    void *pointer;
} DcInterface;
HRESULT DcQuery(DcObject *object, const DcInterface *interfaces, UINT count, REFIID riid, void **out);

/* ------------------------------------------------------------------ animation */

typedef struct DcAnimPrimitive {
    UINT kind;
    UINT64 offset;
    UINT64 duration;
    float a, b, c, d;
} DcAnimPrimitive;

enum { DC_PRIM_CUBIC = 1, DC_PRIM_SINE, DC_PRIM_REPEAT, DC_PRIM_END, DC_PRIM_FREEZE };

typedef struct DcAnimData {
    DcAnimPrimitive *items;
    UINT count, capacity;
    BOOL ended, absolute;
    LARGE_INTEGER absolute_begin;
} DcAnimData;

struct DcAnimation {
    IDCompositionAnimation iface;
    DcObject base;
    DcAnimData pending, committed;
    /* the commit that brought the committed data, or an absolute time. */
    UINT64 begin;
};

extern const IDCompositionAnimationVtbl g_animation_vtbl;
HRESULT DcCreateAnimation(DcDevice *device, IDCompositionAnimation **out);
DcAnimation *DcAnimationFrom(IDCompositionAnimation *animation);
float DcAnimationValue(const DcAnimation *animation, UINT64 now);

/* a property value: a number, or an animation that gives it. */
typedef struct DcFloat {
    float value;
    DcAnimation *animation;
} DcFloat;

float DcFloatValue(const DcFloat *f, UINT64 now);
void DcFloatCopy(DcFloat *dst, const DcFloat *src);
void DcFloatClear(DcFloat *f);

/* ------------------------------------------------------------------ transforms, effects and clips */

typedef enum DcTransformKind {
    DCT_TRANSLATE,
    DCT_SCALE,
    DCT_ROTATE,
    DCT_SKEW,
    DCT_MATRIX,
    DCT_GROUP,
    DCT_TRANSLATE3D,
    DCT_SCALE3D,
    DCT_ROTATE3D,
    DCT_MATRIX3D,
    DCT_GROUP3D
} DcTransformKind;

#define DC_TRANSFORM_FLOATS 16

typedef struct DcTransformState {
    DcFloat p[DC_TRANSFORM_FLOATS];
    DcObject **list;
    UINT count;
} DcTransformState;

typedef struct DcTransform {
    union {
        IDCompositionTranslateTransform translate;
        IDCompositionScaleTransform scale;
        IDCompositionRotateTransform rotate;
        IDCompositionSkewTransform skew;
        IDCompositionMatrixTransform matrix;
        IDCompositionTransform group;
        IDCompositionTranslateTransform3D translate3d;
        IDCompositionScaleTransform3D scale3d;
        IDCompositionRotateTransform3D rotate3d;
        IDCompositionMatrixTransform3D matrix3d;
        IDCompositionTransform3D group3d;
        const void *vtbl;
    } iface;
    DcObject base;
    DcTransformKind kind;
    DcTransformState pending, committed;
} DcTransform;

typedef struct DcEffectGroup {
    IDCompositionEffectGroup iface;
    DcObject base;
    struct {
        DcFloat opacity;
        DcObject *transform3d;
    } pending, committed;
} DcEffectGroup;

#define DC_CLIP_FLOATS 12

typedef struct DcClip {
    IDCompositionRectangleClip iface;
    DcObject base;
    /* left, top, right, bottom, then the radii of the top left, top right, bottom left and bottom right corners. */
    DcFloat pending[DC_CLIP_FLOATS], committed[DC_CLIP_FLOATS];
} DcClip;

typedef enum DcFilterKind { DCF_SATURATION, DCF_COLOR_MATRIX, DCF_TABLE, DCF_BLUR } DcFilterKind;

typedef struct DcFilterState {
    DcFloat value[20];
    float table[4][64];
    UINT table_count[4];
    BOOL table_disable[4], clamp;
    UINT alpha_mode;
    UINT border_mode;
} DcFilterState;

typedef struct DcFilter {
    union {
        IDCompositionSaturationEffect saturation;
        IDCompositionColorMatrixEffect color_matrix;
        IDCompositionTableTransferEffect table;
        IDCompositionGaussianBlurEffect blur;
        const void *vtbl;
    } iface;
    DcObject base;
    DcFilterKind kind;
    DcFilterState pending, committed;
} DcFilter;

HRESULT DcCreateTransform(DcDevice *device, DcTransformKind kind, void **out);
HRESULT DcCreateTransformGroup(DcDevice *device, BOOL three_d, void *const *transforms, UINT count, void **out);
HRESULT DcCreateEffectGroup(DcDevice *device, IDCompositionEffectGroup **out);
HRESULT DcCreateRectangleClip(DcDevice *device, IDCompositionRectangleClip **out);
HRESULT DcCreateFilter(DcDevice *device, DcFilterKind kind, void **out);

/* the committed transform's matrix at a time, in Direct3D's row vector convention. */
BOOL DcTransformMatrix(const DcObject *transform, UINT64 now, float m[16]);
BOOL DcEffectOpacity(const DcObject *effect, UINT64 now, float *opacity, float transform3d[16], BOOL *has_transform);
/* five rows of four: a 4x4 color matrix, then an offset. */
BOOL DcFilterColor(const DcObject *effect, UINT64 now, float color[20]);
BOOL DcClipValues(const DcObject *clip, UINT64 now, float rect[4], float radii[8]);

/* ------------------------------------------------------------------ visuals and targets */

/*
 * how a Windows.UI.Composition sprite shows its brush: the content laid out in a box of the sprite's size by a
 * stretch and alignment ratios, or a solid color filling the box. the content is clipped to the box.
 */
typedef struct DcLayout {
    BOOL on, solid;
    float width, height;
    /* none, fill, uniform and uniform to fill, numbered as CompositionStretch. */
    int stretch;
    float align_x, align_y;
    int interpolation;
    /* premultiplied red, green, blue and alpha. */
    float color[4];
} DcLayout;

typedef struct DcVisualState {
    DcFloat offset_x, offset_y, offset_z, opacity;
    /* none, an object, a 3x2 matrix or a 4x4 matrix. */
    int transform_kind;
    DcObject *transform;
    float matrix[16];
    DcVisual *transform_parent;
    DcObject *effect;
    int interpolation, border_mode, composite_mode, opacity_mode, backface, depth_mode;
    BOOL visible;
    int clip_kind;
    D2D_RECT_F clip_rect;
    DcObject *clip;
    DcContent *content;
    DcLayout layout;
    DcVisual **children;
    UINT child_count, child_capacity;
} DcVisualState;

#define DC_SHARED_VISUAL_MAGIC 0x56434D44u

typedef struct DcSharedVisualData {
    UINT32 magic;
    UINT32 owner_pid;
    UINT64 visual_id;
    UINT32 target_pid;
    UINT64 target_id;
    LONG seq;
    UINT64 source_hwnd;
    float offset_x, offset_y;
    float scale_x, scale_y;
} DcSharedVisualData;

struct DcVisual {
    IDCompositionVisual3 iface;
    DcObject base;
    DcVisualState pending, committed;
    /* parent in the pending tree. */
    DcVisual *parent;
    HANDLE shared_section;
    DcSharedVisualData *shared_data;
    HWND shared_hwnd;
    DcContent *shared_content;
};

extern const IDCompositionVisual3Vtbl g_visual_vtbl;
HRESULT DcCreateVisual(DcDevice *device, IDCompositionVisual3 **out);
void DcVisualSetLayout(IDCompositionVisual3 *visual, const DcLayout *layout);
HRESULT DcVisualMakeShared(DcVisual *visual);
HRESULT DcVisualOpenSharedHandle(DcVisual *visual, HANDLE *handle);
BOOL DcVisualSharedSize(DcVisual *visual, INT32 *width, INT32 *height);

/* per-window compositor state: a swap chain on the drawing device and its back buffer. */
typedef struct DcOutput {
    ID3D11Device *device;
    IDXGISwapChain1 *swapchain;
    ID3D11Texture2D *back;
    ID3D11Texture2D *staging;
    ID3D11RenderTargetView *rtv;
    /* what the cpu composes into when the tree's device has no gpu, put on the window by gdi. */
    HDC dc;
    HBITMAP bitmap, old_bitmap;
    BYTE *bits;
    UINT width, height;
    BOOL composed, opaque_active, staging_pending, retry_native;
    /* the swap chain holds scRGB, where the white of standard content is this many times 80 nits. */
    BOOL wide;
    float white;
    ULONG staging_window_generation, staging_monitor_generation;
    ULONG opaque_window_generation, opaque_monitor_generation;
} DcOutput;

struct DcTarget {
    IDCompositionTarget iface;
    DcObject base;
    HWND hwnd;
    BOOL topmost;
    HANDLE shared_section;
    DcSharedVisualData *shared_data;
    DcVisual *root_pending, *root_committed;
    DcOutput output;
    IMimeDXGICompositionDirect *direct;
    BOOL direct_active;
    BOOL needs_compose;
    DcTarget *next_in_device;
    DcTarget *next_global;
};

HRESULT DcCreateTarget(DcDevice *device, HWND hwnd, BOOL topmost, IDCompositionTarget **out);
HRESULT DcCreateSharedTarget(DcDevice *device, HANDLE handle, IDCompositionTarget **out);
DcTarget *DcTargetTryRefById(UINT64 id);
void DcTargetPublishShared(DcTarget *target);
BOOL DcTargetShared(const DcTarget *target);
void DcTargetDropDirect(DcTarget *target);

/* ------------------------------------------------------------------ content */

typedef enum DcContentKind { DCC_SWAPCHAIN, DCC_SURFACE, DCC_TEXTURE, DCC_DYNAMIC, DCC_HWND } DcContentKind;

/*
 * shared by every visual of a device that shows the same swap chain, surface
 * or program texture. the shader view lives as long as the texture.
 */
struct DcContent {
    LONG refs;
    DcDevice *device;
    DcContent *next;
    DcContentKind kind;
    /* lookup key: the swap chain's source or the object. */
    void *identity;
    DcObject *object;
    IMimeDXGICompositionSource *source;
    IDXGISwapChain1 *ordinary;
    ID3D11Device *ordinary_device;
    UINT64 sample_serial;
    HWND hwnd;
    ID3D11Texture2D *copy;
    ULONG capture_handle;
    BYTE *capture_pixels;
    SIZE_T capture_size;
    UINT capture_width, capture_height;
    UINT64 capture_seq;
    /* the last view used and the texture it was made for. */
    IUnknown *texture;
    ID3D11ShaderResourceView *view;
    DXGI_FORMAT view_format;
};

DcContent *DcContentRef(DcContent *content);
void DcContentUnref(DcContent *content);
HRESULT DcContentForObject(DcDevice *device, IUnknown *object, DcContent **out);
HRESULT DcContentForHwnd(DcDevice *device, HWND hwnd, DcContent **out);

typedef struct DcFrame {
    ID3D11ShaderResourceView *view;
    UINT width, height;
    RECT source;
    DXGI_ALPHA_MODE alpha;
    float matrix[6];
    BOOL has_matrix;
    BOOL scrgb; /* floats, which are linear. */
} DcFrame;

HRESULT DcContentFrame(DcContent *content, ID3D11Device *device, UINT64 serial, DcFrame *frame);

/* ------------------------------------------------------------------ surfaces */

struct DcSurface {
    IDCompositionVirtualSurface iface;
    DcObject base;
    BOOL is_virtual;
    UINT width, height;
    DXGI_FORMAT format;
    DXGI_ALPHA_MODE alpha;
    /* 0 idle, 1 drawing, 2 suspended. */
    int state;
    RECT update;
    ID3D11Device *d3d;
    ID3D11Texture2D *texture;
    UINT texture_width, texture_height;
    /*
     * the Direct2D device the surface was made with, NULL for a Direct3D one. its context draws into a bitmap in
     * memory, and the end of a draw uploads the update rectangle from it, so the texture is never read back.
     */
    ID2D1Device *d2d;
    ID2D1DeviceContext *d2d_context;
    ID2D1Bitmap1 *d2d_bitmap;
    BOOL d2d_drawing;
    /* the texture changed without the bitmap: a draw into the texture itself, or a scroll. */
    BOOL d2d_stale;
};

/* factory surfaces use the device the factory was given. */
typedef struct DcFactory {
    IDCompositionSurfaceFactory iface;
    DcObject base;
    ID3D11Device *d3d;
    ID2D1Device *d2d;
} DcFactory;

HRESULT DcCreateSurface(DcDevice *device, ID3D11Device *d3d, ID2D1Device *d2d, BOOL is_virtual, UINT width,
                        UINT height, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha, void **out);
HRESULT DcCreateSurfaceFactory(DcDevice *device, ID3D11Device *d3d, ID2D1Device *d2d,
                               IDCompositionSurfaceFactory **out);
HRESULT DcCreateTexture(DcDevice *device, IUnknown *texture, IDCompositionTexture **out);
HRESULT DcCreateDynamicTexture(DcDevice *device, IDCompositionDynamicTexture **out);
HRESULT DcCreateSurfaceFromHandle(DcDevice *device, HANDLE handle, IUnknown **out);
HRESULT DcCreateSurfaceFromHwnd(DcDevice *device, HWND hwnd, IUnknown **out);
HRESULT DcResolveRenderingDevice(IUnknown *rendering_device, ID3D11Device **d3d, ID2D1Device **d2d);

/* ------------------------------------------------------------------ the device */

/* a device interface is a table pointer followed by its device. */
typedef struct DcDeviceFace {
    const void *lpVtbl;
    DcDevice *device;
} DcDeviceFace;

struct DcDevice {
    DcDeviceFace dev1, desktop, dev5, debug, mime;
    LONG refs;
    UINT version;
    CRITICAL_SECTION lock;
    /* used by surfaces and the compositor, NULL when the program gave none. */
    ID3D11Device *d3d;
    /* the Direct2D device the program gave in place of a Direct3D one. */
    ID2D1Device *d2d;
    DcObject *dirty;
    BOOL content_changed;
    DcTarget *targets;
    UINT ordinary_count;
    UINT64 sample_serial;
    DcContent *contents;
    DcGpu *gpu;
    /* made by the compositor for trees that show only solid colors. */
    ID3D11Device *own_d3d;
    UINT64 commit_count;
    DcDevice *next_global;
};

void DcDeviceLock(DcDevice *device);
void DcDeviceUnlock(DcDevice *device);
HRESULT DcDeviceCreate(UINT version, IUnknown *rendering_device, DcDevice **out);
ULONG DcDeviceAddRef(DcDevice *device);
ULONG DcDeviceRelease(DcDevice *device);
HRESULT DcDeviceCommit(DcDevice *device);
HRESULT DcDeviceQuery(DcDevice *device, REFIID riid, void **out);
/* adds a reference if the device is still alive, for callbacks that outlive their registration. */
DcDevice *DcDeviceTryRef(DcDevice *device);

MIME_DEFINE_GUID(IID_IDCompositionDesktopDevicePartner, 0xD14B6158, 0xC3FA, 0x4BCE, 0x9C, 0x1F, 0xB6, 0x1D, 0x86, 0x65,
                 0xEA, 0xB0);

typedef struct IDCompositionDesktopDevicePartnerVtbl {
    IDCompositionDesktopDeviceVtbl desktop;
    HRESULT(STDMETHODCALLTYPE *CreateSharedResource)(void *This, REFIID iid, void **object);
    HRESULT(STDMETHODCALLTYPE *OpenSharedResourceHandle)(void *This, IUnknown *resource, HANDLE *handle);
    HRESULT(STDMETHODCALLTYPE *OpenSharedResource)(void *This, HANDLE handle, REFIID iid, void **object);
    HRESULT(STDMETHODCALLTYPE *CreateAnimationTrigger)(void *This, void **out);
    HRESULT(STDMETHODCALLTYPE *CreateGradientSurface)(void *This, UINT a, DXGI_FORMAT b, DXGI_ALPHA_MODE c, UINT d,
                                                      void **e, UINT *f);
    HRESULT(STDMETHODCALLTYPE *EnableWhitePixelOptimization)(void *This, BOOL enable);
    HRESULT(STDMETHODCALLTYPE *EnableDDASupport)(void *This);
    HRESULT(STDMETHODCALLTYPE *ReclaimSurfaceResources)(void *This);
    HRESULT(STDMETHODCALLTYPE *DisableD2DStatePreservation)(void *This);
    HRESULT(STDMETHODCALLTYPE *Flush)(void *This);
} IDCompositionDesktopDevicePartnerVtbl;

extern const IDCompositionDeviceVtbl g_device1_vtbl;
extern const IDCompositionDesktopDevicePartnerVtbl g_desktop_vtbl;
extern const IDCompositionDevice5Vtbl g_device5_vtbl;
extern const IDCompositionDeviceDebugVtbl g_debug_vtbl;
extern const IMimeDCompositionDeviceVtbl g_mime_vtbl;

/* ------------------------------------------------------------------ the compositor */

HRESULT DcComposeAll(DcDevice *device, BOOL changed);
HRESULT DcComposeVisualToTexture(DcVisual *visual, ID3D11Texture2D *target, UINT64 *serial, INT32 *out_w,
                                 INT32 *out_h);
void DcOutputRelease(DcOutput *output);
void DcGpuRelease(DcDevice *device);
HRESULT DcReadTarget(DcTarget *target, const RECT *rect, void *pixels, UINT pitch);
/* a source produced a frame: recompose the targets that show it. */
void DcSourceFrame(DcDevice *device, IUnknown *source);

/* ------------------------------------------------------------------ Windows.UI.Composition */

HRESULT DcWucFactory(void *class_id, void **factory);

/* ------------------------------------------------------------------ matrices, clocks and the registry */

double DcSin(double x);
double DcCos(double x);
double DcTan(double x);
double DcSqrt(double x);
void DcMatrixIdentity(float m[16]);
void DcMatrixMultiply(float out[16], const float a[16], const float b[16]);
void DcMatrixFrom3x2(float m[16], const D2D_MATRIX_3X2_F *matrix);

UINT64 DcNow(void);
UINT64 DcFrequency(void);

HRESULT DcResultFromStatus(LONG status);
void DcListenerAdd(DcDevice *device);
void DcListenerRemove(DcDevice *device);
void WINAPI DcSourceNotify(void *context, IUnknown *source);
void DcObjectCountChange(LONG delta);

#endif
