/*
 * U3 D3D11 regression: queued whole-view clears, scoped hazards, CopyResource
 * multi-mip fast path and direct constant-buffer updates/sub-ranges.
 */
#define mainCRTStartup u3_d3d11_harness_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup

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

void mainCRTStartup(void)
{
    setup();
    test_queued_clear();
    test_scoped_hazards();
    test_copy_resource();
    test_direct_cb();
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
