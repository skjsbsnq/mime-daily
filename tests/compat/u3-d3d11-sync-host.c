/* Test production binding and clear paths, counting commands before pixel readback can hide a missing barrier. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "context.c"
#include "context_copy.c"

static unsigned begins, ends, rects, barriers;
static VkRenderingAttachmentInfo color, depth, stencil;
static VkMemoryBarrier2 last;

static void VKAPI_CALL on_begin(VkCommandBuffer cmd, const VkRenderingInfo *info)
{
    begins++;
    if (info->colorAttachmentCount)
        color = info->pColorAttachments[0];
    if (info->pDepthAttachment)
        depth = *info->pDepthAttachment;
    if (info->pStencilAttachment)
        stencil = *info->pStencilAttachment;
}

static void VKAPI_CALL on_end(VkCommandBuffer cmd) { ends++; }
static void VKAPI_CALL on_clear(VkCommandBuffer cmd, UINT n, const VkClearAttachment *a, UINT count,
                                const VkClearRect *r)
{
    assert(n == 1 && count == 1 && r->rect.extent.width == 1);
    rects++;
}

void D3dBarrierScoped(VkCommandBuffer cmd, D3dDevice *d, VkPipelineStageFlags2 src, VkAccessFlags2 sa,
                      VkPipelineStageFlags2 dst, VkAccessFlags2 da)
{
    last = (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, src, sa, dst, da};
    barriers++;
}

void D3dBarrier(VkCommandBuffer cmd, D3dDevice *d) { assert(0); }
void D3dQueriesClose(D3dContext *c, VkCommandBuffer cmd) {}
BOOL D3dPreserveDirectBackBuffers(D3dContext *c, const D3dResource *r) { abort(); }
UINT64 D3dCompleted(D3dDevice *d) { abort(); }
void D3dResourceAddRef(D3dResource *r) { abort(); }
void D3dResourceRelease(D3dResource *r) { abort(); }
void EnterCriticalSection(LPCRITICAL_SECTION cs) { abort(); }
void LeaveCriticalSection(LPCRITICAL_SECTION cs) { abort(); }
void AcquireSRWLockExclusive(PSRWLOCK lock) { abort(); }
void ReleaseSRWLockExclusive(PSRWLOCK lock) { abort(); }
HANDLE GetProcessHeap(void) { abort(); }
void *HeapAlloc(HANDLE h, DWORD f, SIZE_T n) { abort(); }
void *HeapReAlloc(HANDLE h, DWORD f, void *p, SIZE_T n) { abort(); }

D3dView *D3dViewFrom(void *p, D3dViewKind kind)
{
    D3dView *v = p;
    assert(!v || v->kind == kind);
    return v;
}

static ULONG release_view(ID3D11RenderTargetView1 *iface)
{
    D3dView *v = (D3dView *)iface;
    assert(v->child.refs > 1);
    return --v->child.refs;
}

static ULONG release_unknown(IUnknown *iface) { return release_view((void *)iface); }

static D3dView make_view(D3dResource *r, D3dViewKind kind)
{
    /* Context bindings release through IUnknown, queued clears through the view interface. */
    static const IUnknownVtbl vt = {.Release = release_unknown};
    return (D3dView){.iface.rtv.lpVtbl = (const void *)&vt, .child.refs = 1, .resource = r, .kind = kind, .samples = 1,
                     .extent = {2, 1, 1}, .range = {r->tex.aspect, 0, 1, 0, 1}};
}

int main(void)
{
    static D3dDevice device;
    static D3dContext c;
    D3dCommandBuffer cmd = {.buffer = (VkCommandBuffer)1};
    c.child.device = &device;
    c.cmd = &cmd;
    device.vk.vkCmdBeginRendering = on_begin;
    device.vk.vkCmdEndRendering = on_end;
    device.vk.vkCmdClearAttachments = on_clear;
    D3dResource a = {.id = 1, .tex = {.aspect = VK_IMAGE_ASPECT_COLOR_BIT, .layers = 1, .mips = 1}};
    D3dResource b = a, z = a;
    b.id = 2;
    z.id = 3;
    z.tex.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    D3dView va = make_view(&a, D3D_VIEW_RTV), vb = make_view(&b, D3D_VIEW_RTV), vz = make_view(&z, D3D_VIEW_DSV);
    ID3D11RenderTargetView *ra = (void *)&va, *rb = (void *)&vb;
    set_render_targets(&c, 1, &ra, (void *)&vz);
    begin_rendering(&c, cmd.buffer);
    c.rp_dsv_store = TRUE;
    set_render_targets(&c, 1, &ra, (void *)&vz);
    assert(c.rendering && !ends);
    set_render_targets(&c, 1, &rb, nullptr);
    assert(!c.rendering && ends == 1 && hazard_find(&c, a.id) && !hazard_find(&c, b.id));
    assert(hazard_find(&c, z.id)->write_access == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    VkPipelineStageFlags2 src = 0, dst = 0;
    VkAccessFlags2 access = 0;
    check_read_hazard(&c, &a, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, &src, &access, &dst);
    assert(src == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT && access == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    assert(dst == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    begin_rendering(&c, cmd.buffer);
    set_render_targets(&c, 0, nullptr, nullptr);
    assert(!c.rendering && hazard_find(&c, b.id));
    reset_hazards(&c);

    set_render_targets(&c, 1, &ra, nullptr);
    begin_rendering(&c, cmd.buffer);
    D3dContextUnbindResource(&c, &a);
    assert(!c.rendering && !c.rtv[0] && hazard_find(&c, a.id));
    reset_hazards(&c);
    set_render_targets(&c, 1, &rb, nullptr);
    begin_rendering(&c, cmd.buffer);
    clear_state(&c);
    assert(!c.rendering && !c.rtv_count && hazard_find(&c, b.id));
    reset_hazards(&c);

    D3dView ua = make_view(&a, D3D_VIEW_UAV), ub = make_view(&b, D3D_VIEW_UAV);
    ID3D11UnorderedAccessView *uav = (void *)&ua;
    set_om_uavs(&c, 0, 1, &uav, nullptr);
    begin_rendering(&c, cmd.buffer);
    c.rp_wrote_uav = TRUE;
    set_om_uavs(&c, 0, 1, &uav, nullptr);
    assert(c.rendering);
    uav = (void *)&ub;
    set_om_uavs(&c, 0, 1, &uav, nullptr);
    assert(!c.rendering && !hazard_find(&c, b.id));
    assert(hazard_find(&c, a.id)->write_access == VK_ACCESS_2_SHADER_WRITE_BIT);
    clear_state(&c);
    assert(ua.child.refs == 1 && ub.child.refs == 1);
    reset_hazards(&c);

    static const ID3D11RenderTargetView1Vtbl typed = {.Release = release_view};
    va.iface.rtv.lpVtbl = vz.iface.rtv.lpVtbl = &typed;
    const VkClearValue red = {.color.float32 = {1, 0, 0, 1}}, blue = {.color.float32 = {0, 0, 1, 1}};
    UINT before = begins;
    clear_attachment(&c, &va, &red, a.tex.aspect, nullptr, 0);
    clear_attachment(&c, &va, &blue, a.tex.aspect, nullptr, 0);
    assert(begins == before && c.pending_clear_count == 1 && va.child.refs == 2);
    D3dContextFlushClears(&c);
    assert(begins == before + 1 && begins == ends && !c.pending_clear_count && va.child.refs == 1);
    assert(color.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && color.clearValue.color.float32[2] == 1);
    const VkClearValue ds = {.depthStencil = {0.5f, 42}};
    clear_attachment(&c, &vz, &ds, VK_IMAGE_ASPECT_DEPTH_BIT, nullptr, 0);
    clear_attachment(&c, &vz, &ds, VK_IMAGE_ASPECT_STENCIL_BIT, nullptr, 0);
    assert(c.pending_clear_count == 1);
    D3dContextFlushClears(&c);
    assert(depth.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && stencil.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(depth.clearValue.depthStencil.depth == 0.5f && stencil.clearValue.depthStencil.stencil == 42);

    D3D11_RECT right = {1, 0, 2, 1};
    for (UINT i = 0; i < 2; i++) {
        reset_hazards(&c);
        D3dView *v = i ? &vz : &va;
        clear_attachment(&c, v, i ? &ds : &red, v->range.aspectMask, &right, 1);
        barriers = 0;
        D3dContextSyncTransfer(&c, cmd.buffer, v->resource, nullptr, 0, VK_PIPELINE_STAGE_2_COPY_BIT);
        assert(barriers == 1 && last.dstStageMask == VK_PIPELINE_STAGE_2_COPY_BIT);
        assert(last.srcAccessMask == (i ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
        assert(last.srcStageMask == (i ? VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT
                                      : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT));
    }
    assert(rects == 2 && begins == ends);
    puts("u3-d3d11-sync-host: PASS (RTV/DSV/UAV, unbind, ClearState, clear coalescing, color/depth barriers)");
}
