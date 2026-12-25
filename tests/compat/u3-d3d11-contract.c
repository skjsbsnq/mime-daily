/*
 * U3 D3D11 regression: queued whole-view clears, scoped hazards, CopyResource
 * multi-mip fast path and direct constant-buffer updates/sub-ranges.
 */
#define mainCRTStartup u3_d3d11_harness_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup
#include "u3-clear-cases.h"
#include <mime/win32/d3d12.h>

static UINT read_texture(ID3D11Texture2D *src, ID3D11Texture2D *stg)
{
    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)stg, (ID3D11Resource *)src);
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData, "map staging", hr);
    UINT px = *(const UINT *)m.pData;
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stg, 0);
    return px;
}

static ID3D11PixelShader *make_ps(const char *src)
{
    ID3DBlob *blob = compile(src, "ps_5_0");
    ID3D11PixelShader *ps = nullptr;
    CREATE(dev->lpVtbl->CreatePixelShader(dev, blob->lpVtbl->GetBufferPointer(blob),
                                          blob->lpVtbl->GetBufferSize(blob), nullptr, &ps), ps);
    blob->lpVtbl->Release(blob);
    return ps;
}

static void test_queued_clear(void)
{
    phase = "u3-d3d11-queued-clear";
    const FLOAT red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};

    /* Two queued clears of the same view coalesce to the last value. */
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, red);
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, blue);
    require(read_texture(target, staging) == 0xffff0000u, "coalesced queued clear", E_FAIL);

    /* A queued clear merges into the next draw as LOAD_OP_CLEAR; the draw wins. */
    ID3D11PixelShader *ps = make_ps("float4 main():SV_Target{return float4(0,1,0,1);}");
    ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, red);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    require(read_texture(target, staging) == 0xff00ff00u, "draw after queued clear", E_FAIL);

    /* The bound clear must replace a green draw, not merely reproduce its color. */
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, blue);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    require(read_texture(target, staging) == 0xffff0000u, "bound clear after draw", E_FAIL);

    /* A standalone attachment clear must preserve the other pixel and be visible to a copy. */
    ID3D11DeviceContext1 *ctx1 = nullptr;
    CREATE(ctx->lpVtbl->QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&ctx1), ctx1);
    const D3D11_RECT right = {1, 0, 2, 1};
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, red);
    ctx1->lpVtbl->ClearView(ctx1, (ID3D11View *)rtv, green, &right, 1);
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)target);
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData && m.RowPitch >= 8, "map rect clear", hr);
    const UINT *pixels = m.pData;
    require(pixels[0] == 0xff0000ffu && pixels[1] == 0xff00ff00u, "rect clear and untouched pixel", E_FAIL);
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)staging, 0);
    ctx1->lpVtbl->Release(ctx1);
    ps->lpVtbl->Release(ps);
}

static UINT check_solid(ID3D11Texture2D *stage, UINT w, UINT h)
{
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData && m.RowPitch >= w * 4, "map solid readback", hr);
    UINT pixel = *(UINT *)m.pData;
    for (UINT y = 0; y < h; y++) {
        const UINT *row = (const UINT *)((const BYTE *)m.pData + y * m.RowPitch);
        for (UINT x = 0; x < w; x++)
            require(row[x] == pixel, "whole readback uniform", E_FAIL);
    }
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stage, 0);
    return pixel;
}

static void test_clear_readback(void)
{
    phase = "u3-d3d11-clear-readback";
    enum { w = 37, h = 19 };
    D3D11_TEXTURE2D_DESC td = {.Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1,
                               .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
                               .BindFlags = D3D11_BIND_RENDER_TARGET};
    ID3D11Texture2D *src = texture(td, nullptr), *other = texture(td, nullptr);
    ID3D11RenderTargetView *view = nullptr;
    CREATE(dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)src, nullptr, &view), view);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stage = texture(td, nullptr);
    ID3D11Resource *a = (ID3D11Resource *)src, *b = (ID3D11Resource *)other, *d = (ID3D11Resource *)stage;
    const FLOAT colors[][4] = {{1, 0, 1, 1}, {0, 1, 0, 1}, {0.1f, 0.2f, 0.3f, 0.5f}, {0.7f, 0.6f, 0.5f, 0}};
    UINT expected[ARRAYSIZE(colors)];
    for (UINT i = 0; i < ARRAYSIZE(colors); i++) {
        ctx->lpVtbl->ClearRenderTargetView(ctx, view, colors[i]);
        ctx->lpVtbl->Flush(ctx); /* Force a real image copy as the rounding reference. */
        ctx->lpVtbl->CopyResource(ctx, d, a);
        expected[i] = check_solid(stage, w, h);
    }
    require(expected[0] == 0xffff00ffu && expected[1] == 0xff00ff00u, "RGBA reference", E_FAIL);
    for (UINT j = 0; j < 12; j++) {
        UINT i = j % ARRAYSIZE(colors);
        ctx->lpVtbl->ClearRenderTargetView(ctx, view, colors[i]);
        ctx->lpVtbl->CopyResource(ctx, d, a);
        ctx->lpVtbl->ClearRenderTargetView(ctx, view, colors[(i + 1) % ARRAYSIZE(colors)]);
        require(check_solid(stage, w, h) == expected[i], "snapshot before next clear", E_FAIL);
    }
    /* A GPU read of staging and a later GPU image copy must both see the right color. */
    ctx->lpVtbl->CopyResource(ctx, b, d);
    ctx->lpVtbl->CopyResource(ctx, d, a);
    require(check_solid(stage, w, h) == expected[0], "pending source survives snapshot", E_FAIL);
    ctx->lpVtbl->CopyResource(ctx, d, b);
    require(check_solid(stage, w, h) == expected[3], "GPU consumes staging snapshot", E_FAIL);

    /* Do not associate an intervening overwrite with the earlier clear. */
    const FLOAT extra[4] = {0, 0, 1, 1};
    ctx->lpVtbl->ClearRenderTargetView(ctx, view, extra);
    ctx->lpVtbl->CopyResource(ctx, d, a);
    ctx->lpVtbl->CopyResource(ctx, d, b);
    require(check_solid(stage, w, h) == expected[3], "overwrite before Map", E_FAIL);
    for (UINT i = 0; i < 2; i++) {
        ctx->lpVtbl->ClearRenderTargetView(ctx, view, extra);
        ctx->lpVtbl->CopyResource(ctx, d, a);
        require(check_solid(stage, w, h) == 0xffff0000u, "readback after overwrite", E_FAIL);
    }
    view->lpVtbl->Release(view);
    stage->lpVtbl->Release(stage);
    other->lpVtbl->Release(other);
    src->lpVtbl->Release(src);
}

/* Signal from the CPU so that the wait can be released even on a single GPU queue. */
static void test_fenced_readback(void)
{
    phase = "u3-d3d11-fenced-readback";
    ID3D11Device5 *dev5 = nullptr;
    ID3D11DeviceContext4 *ctx4 = nullptr;
    ID3D11Fence *gate = nullptr;
    ID3D12Device *dev12 = nullptr;
    ID3D12Fence *cpu = nullptr;
    HANDLE handle = nullptr;
    CREATE(dev->lpVtbl->QueryInterface(dev, &IID_ID3D11Device5, (void **)&dev5), dev5);
    CREATE(ctx->lpVtbl->QueryInterface(ctx, &IID_ID3D11DeviceContext4, (void **)&ctx4), ctx4);
    CREATE(dev5->lpVtbl->CreateFence(dev5, 0, D3D11_FENCE_FLAG_SHARED, &IID_ID3D11Fence, (void **)&gate), gate);
    CREATE(gate->lpVtbl->CreateSharedHandle(gate, nullptr, GENERIC_ALL, nullptr, &handle), handle);
    CREATE(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev12), dev12);
    CREATE(dev12->lpVtbl->OpenSharedHandle(dev12, handle, &IID_ID3D12Fence, (void **)&cpu), cpu);
    CloseHandle(handle);

    const FLOAT color[4] = {1, 1, 0, 1};
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, color);
    require(read_texture(target, staging) == 0xff00ffffu, "prime clear readback", E_FAIL);
    for (UINT value = 1; value <= 2; value++) {
        HRESULT hr = ctx4->lpVtbl->Wait(ctx4, gate, value);
        require(SUCCEEDED(hr), "queue fence wait", hr);
        if (value == 2) {
            /* Submit the wait on unrelated work. The staging texture is still idle. */
            ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, color);
            ctx->lpVtbl->Flush(ctx);
        }
        ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, color);
        ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)target);
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT early = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ,
                                         D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        hr = cpu->lpVtbl->Signal(cpu, value);
        require(SUCCEEDED(hr), "release shared fence", hr);
        if (SUCCEEDED(early))
            ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)staging, 0);
        require(early == DXGI_ERROR_WAS_STILL_DRAWING, value == 1 ? "queued wait" : "submitted wait", early);
        require(check_solid(staging, 2, 1) == 0xff00ffffu, "readback after fence", E_FAIL);
    }
    cpu->lpVtbl->Release(cpu);
    dev12->lpVtbl->Release(dev12);
    gate->lpVtbl->Release(gate);
    ctx4->lpVtbl->Release(ctx4);
    dev5->lpVtbl->Release(dev5);
}

static void test_scoped_hazards(void)
{
    phase = "u3-d3d11-hazards";
    D3D11_TEXTURE2D_DESC desc = {.Width = 2, .Height = 1, .MipLevels = 1, .ArraySize = 1,
                                 .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
                                 .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
    ID3D11Texture2D *a = texture(desc, nullptr);
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *b = texture(desc, nullptr);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stg = texture(desc, nullptr);
    ID3D11RenderTargetView *ra = nullptr, *rb = nullptr;
    ID3D11ShaderResourceView *sa = nullptr;
    CREATE(dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)a, nullptr, &ra), ra);
    CREATE(dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)b, nullptr, &rb), rb);
    CREATE(dev->lpVtbl->CreateShaderResourceView(dev, (ID3D11Resource *)a, nullptr, &sa), sa);

    ID3D11PixelShader *red = make_ps("float4 main():SV_Target{return float4(1,0,0,1);}");
    ID3D11PixelShader *sample = make_ps(
        "Texture2D<float4> t:register(t0);float4 main():SV_Target{return t.Load(int3(0,0,0));}");
    ctx->lpVtbl->PSSetShader(ctx, red, nullptr, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &ra, nullptr);
    ctx->lpVtbl->Draw(ctx, 3, 0);

    /* Render target write in A, then sample A as an SRV while drawing into B. */
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rb, nullptr);
    ctx->lpVtbl->PSSetShader(ctx, sample, nullptr, 0);
    ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &sa);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_texture(b, stg) == 0xff0000ffu, "rt write to srv read hazard", E_FAIL);

    /* Transfer write (UpdateSubresource) after an SRV read, then sample again. */
    const UINT green[2] = {0xff00ff00u, 0xff00ff00u};
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)a, 0, nullptr, green, 8, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rb, nullptr);
    ctx->lpVtbl->PSSetShader(ctx, sample, nullptr, 0);
    ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &sa);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_texture(b, stg) == 0xff00ff00u, "update to srv read hazard", E_FAIL);

    ID3D11ShaderResourceView *none = nullptr;
    ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    red->lpVtbl->Release(red);
    sample->lpVtbl->Release(sample);
    sa->lpVtbl->Release(sa);
    rb->lpVtbl->Release(rb);
    ra->lpVtbl->Release(ra);
    stg->lpVtbl->Release(stg);
    b->lpVtbl->Release(b);
    a->lpVtbl->Release(a);
}

static void test_copy_resource(void)
{
    phase = "u3-d3d11-copy";
    D3D11_TEXTURE2D_DESC desc = {.Width = 4, .Height = 2, .MipLevels = 2, .ArraySize = 1,
                                 .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
                                 .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    ID3D11Texture2D *src = texture(desc, nullptr);
    ID3D11Texture2D *dst = texture(desc, nullptr);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stg = texture(desc, nullptr);

    UINT mip0[8] = {0xff112233u, 0xff445566u, 0xff778899u, 0xffaabbccu,
                    0xffddeeffu, 0xff010203u, 0xff040506u, 0xff070809u};
    UINT mip1[2] = {0xff102030u, 0xff405060u};
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)src, 0, nullptr, mip0, 16, 0);
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)src, 1, nullptr, mip1, 8, 0);
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)dst, (ID3D11Resource *)src);
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)stg, (ID3D11Resource *)dst);

    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData && m.RowPitch >= 16, "map copy mip0", hr);
    const UINT *row0 = (const UINT *)m.pData;
    const UINT *row1 = (const UINT *)((const BYTE *)m.pData + m.RowPitch);
    require(row0[0] == 0xff112233u && row0[3] == 0xffaabbccu && row1[3] == 0xff070809u,
            "mip0 pixels", E_FAIL);
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stg, 0);
    m = (D3D11_MAPPED_SUBRESOURCE){};
    hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stg, 1, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData && m.RowPitch >= 8, "map copy mip1", hr);
    require(*(const UINT *)((const BYTE *)m.pData) == 0xff102030u, "mip1 first pixel", E_FAIL);
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stg, 1);

    stg->lpVtbl->Release(stg);
    dst->lpVtbl->Release(dst);
    src->lpVtbl->Release(src);
}

static void test_direct_cb(void)
{
    phase = "u3-d3d11-direct-cb";
    ID3D11DeviceContext1 *ctx1 = nullptr;
    CREATE(ctx->lpVtbl->QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&ctx1), ctx1);

    ID3D11PixelShader *ps = make_ps(
        "cbuffer A:register(b0){float4 a;};float4 main():SV_Target{return a;}");
    D3D11_BUFFER_DESC bd = {.ByteWidth = 512, .Usage = D3D11_USAGE_DEFAULT,
                            .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer *cb = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &bd, nullptr, &cb), cb);
    BYTE data[512] = {};
    float *lo = (float *)data;
    float *hi = (float *)(data + 256);
    lo[0] = 1; lo[1] = 0; lo[2] = 0; lo[3] = 1;
    hi[0] = 0; hi[1] = 0; hi[2] = 1; hi[3] = 1;
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, nullptr, data, 0, 0);

    ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    UINT first = 16, num = 4; /* second 256-byte half of the 512-byte buffer */
    ctx1->lpVtbl->PSSetConstantBuffers1(ctx1, 0, 1, &cb, &first, &num);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_texture(target, staging) == 0xffff0000u, "cbv subrange offset", E_FAIL);

    first = 0;
    ctx1->lpVtbl->PSSetConstantBuffers1(ctx1, 0, 1, &cb, &first, &num);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_texture(target, staging) == 0xff0000ffu, "first cbv half", E_FAIL);

    /* In-place update of the direct cbuffer must be visible without rebinding. */
    lo[1] = 1;
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, nullptr, data, 0, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_texture(target, staging) == 0xff00ffffu, "direct cbv update", E_FAIL);

    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    ctx1->lpVtbl->Release(ctx1);
    cb->lpVtbl->Release(cb);
    ps->lpVtbl->Release(ps);
}

static void clear_buffer(const struct ClearFormat *f)
{
    phase = "u3-d3d11-typed-clear";
    UINT bytes = clear_count * f->words * 4;
    BOOL raw = f->format == DXGI_FORMAT_R32_TYPELESS;
    BOOL structured = f->format == DXGI_FORMAT_UNKNOWN;
    BOOL unorm = f->format == DXGI_FORMAT_R16G16B16A16_UNORM;
    D3D11_BUFFER_DESC bd = {.ByteWidth = bytes, .BindFlags = D3D11_BIND_UNORDERED_ACCESS};
    if (raw)
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (structured) {
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = 16;
    }
    ID3D11Buffer *buf = nullptr, *read = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &bd, nullptr, &buf), buf);
    bd.BindFlags = bd.MiscFlags = bd.StructureByteStride = 0;
    bd.Usage = D3D11_USAGE_STAGING;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &bd, nullptr, &read), read);
    UINT passes = unorm ? 1 + ARRAYSIZE(clear_floats) : ARRAYSIZE(clear_colors);
    for (UINT i = 0; i < passes; i++) {
        UINT first = i ? clear_guard : 0;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {
            .Format = f->format,
            .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
            .Buffer = {.FirstElement = first, .NumElements = clear_count - 2 * first,
                       .Flags = raw ? D3D11_BUFFER_UAV_FLAG_RAW : 0}};
        ID3D11UnorderedAccessView *view = nullptr;
        CREATE(dev->lpVtbl->CreateUnorderedAccessView(dev, (ID3D11Resource *)buf, &ud, &view), view);
        if (unorm && i)
            ctx->lpVtbl->ClearUnorderedAccessViewFloat(ctx, view, clear_floats[i - 1]);
        else
            ctx->lpVtbl->ClearUnorderedAccessViewUint(ctx, view, clear_colors[i]);
        ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)read, (ID3D11Resource *)buf);
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)read, 0, D3D11_MAP_READ, 0, &m);
        require(SUCCEEDED(hr) && m.pData, "map typed clear", hr);
        for (UINT j = 0; j < bytes / 4; j++)
            require(((const UINT *)m.pData)[j] == expected_clear(f, i, j), "typed clear data", E_FAIL);
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)read, 0);
        view->lpVtbl->Release(view);
    }
    read->lpVtbl->Release(read);
    buf->lpVtbl->Release(buf);
}

static void test_staging_regions(void)
{
    phase = "staging regions";
    enum { w = 73, h = 41 };
    D3D11_TEXTURE2D_DESC td = {.Width = w, .Height = h, .MipLevels = 2, .ArraySize = 2, .Format = format,
                               .SampleDesc.Count = 1, .Usage = D3D11_USAGE_STAGING,
                               .CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE};
    ID3D11Texture2D *a = texture(td, nullptr), *b = texture(td, nullptr);
    ID3D11Resource *src = (ID3D11Resource *)a, *dst = (ID3D11Resource *)b;
    D3D11_MAPPED_SUBRESOURCE m;
    for (UINT sub = 0; sub < 4; sub++) {
        HRESULT hr = ctx->lpVtbl->Map(ctx, src, sub, D3D11_MAP_WRITE, 0, &m);
        require(SUCCEEDED(hr), "stage write", hr);
        for (UINT y = 0; y < (h >> (sub & 1)); y++)
            for (UINT x = 0; x < (w >> (sub & 1)); x++)
                ((UINT *)((BYTE *)m.pData + y * m.RowPitch))[x] = (sub << 28) | (y << 12) | x;
        ctx->lpVtbl->Unmap(ctx, src, sub);
    }
    ctx->lpVtbl->CopyResource(ctx, dst, src);
    /* 33 partial rows cross the batch boundary. Also test a full-width vertical band. */
    D3D11_BOX box = {3, 4, 0, 48, 37, 1};
    ctx->lpVtbl->CopySubresourceRegion(ctx, dst, 2, 7, 2, 0, src, 0, &box);
    D3D11_BOX band = {0, 1, 0, w >> 1, 11, 1};
    ctx->lpVtbl->CopySubresourceRegion(ctx, dst, 1, 0, 5, 0, src, 3, &band);
    for (UINT sub = 0; sub < 4; sub++) {
        HRESULT hr = ctx->lpVtbl->Map(ctx, dst, sub, D3D11_MAP_READ, 0, &m);
        require(SUCCEEDED(hr), "stage read", hr);
        for (UINT y = 0; y < (h >> (sub & 1)); y++) {
            for (UINT x = 0; x < (w >> (sub & 1)); x++) {
                UINT value = (sub << 28) | (y << 12) | x;
                if (sub == 2 && x >= 7 && x < 52 && y >= 2 && y < 35)
                    value = ((y + 2) << 12) | (x - 4);
                if (sub == 1 && y >= 5 && y < 15)
                    value = (3u << 28) | ((y - 4) << 12) | x;
                require(((UINT *)((BYTE *)m.pData + y * m.RowPitch))[x] == value, "stage contents", E_FAIL);
            }
        }
        ctx->lpVtbl->Unmap(ctx, dst, sub);
    }
    b->lpVtbl->Release(b);
    a->lpVtbl->Release(a);
}

void mainCRTStartup(void)
{
    setup();
    test_queued_clear();
    test_clear_readback();
    test_fenced_readback();
    test_scoped_hazards();
    test_copy_resource();
    test_staging_regions();
    test_direct_cb();
    for (UINT i = 0; i < ARRAYSIZE(clear_formats); i++)
        clear_buffer(&clear_formats[i]);
    ctx->lpVtbl->ClearState(ctx);
    ctx->lpVtbl->Flush(ctx);
    rtv->lpVtbl->Release(rtv);
    staging->lpVtbl->Release(staging);
    target->lpVtbl->Release(target);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    out("REGRESSION PASS u3-d3d11-contract\r\n");
    ExitProcess(0);
}
