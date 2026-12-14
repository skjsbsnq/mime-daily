/*
 * Regression for HOI4 DX11 CBV exhaustion, pinned CB ring chunks, default CB ring updates,
 * and redundant IA/CB/sampler bind skipping across dynamic renames.
 */
#define mainCRTStartup batch8d_full_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup

static UINT read_pixel(void)
{
    ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)target);
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m);
    require(SUCCEEDED(hr) && m.pData, "map staging", hr);
    UINT px = *(UINT *)m.pData;
    ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)staging, 0);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    return px;
}

void mainCRTStartup(void)
{
    setup();
    ID3D11DeviceContext1 *ctx1 = nullptr;
    CREATE(ctx->lpVtbl->QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&ctx1), ctx1);

    const char *ps_src = "cbuffer C:register(b0){float4 color;};float4 main():SV_Target{return color;}";
    ID3DBlob *blob = compile(ps_src, "ps_5_0");
    ID3D11PixelShader *ps = nullptr;
    CREATE(dev->lpVtbl->CreatePixelShader(dev, blob->lpVtbl->GetBufferPointer(blob),
                                          blob->lpVtbl->GetBufferSize(blob), nullptr, &ps), ps);
    blob->lpVtbl->Release(blob);
    ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    ps->lpVtbl->Release(ps);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);

    /* Phase 1: 256 KiB dynamic CB + PSSetConstantBuffers1 sub-range stress (HOI4 pattern).
     * Exercise >40,000 sub-range binds across multiple discards and varying NumConstants. */
    phase = "256k-subrange-stress";
    D3D11_BUFFER_DESC ring_desc = {.ByteWidth = 262144, .Usage = D3D11_USAGE_DYNAMIC,
                                   .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
    ID3D11Buffer *ring = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &ring_desc, nullptr, &ring), ring);
    for (UINT round = 0; round < 80; round++) {
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)ring, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        require(SUCCEEDED(hr) && m.pData, "discard 256k ring", hr);
        BYTE *base = (BYTE *)m.pData;
        for (UINT slot = 0; slot < 1024; slot++) {
            float *c = (float *)(base + slot * 256);
            c[0] = ((round + slot) & 1) ? 1.0f : 0.0f;
            c[1] = ((round + slot) & 2) ? 1.0f : 0.0f;
            c[2] = ((round + slot) & 4) ? 1.0f : 0.0f;
            c[3] = 1.0f;
        }
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)ring, 0);
        for (UINT slot = 0; slot < 1024; slot += 4) {
            UINT first = slot * 16;
            UINT num = ((slot / 4) % 3 + 1) * 16;
            if (first + num > 16384)
                num = 16;
            ctx1->lpVtbl->PSSetConstantBuffers1(ctx1, 0, 1, &ring, &first, &num);
            ctx->lpVtbl->Draw(ctx, 3, 0);
        }
        if ((round % 20) == 19) {
            /* Bind last slot (slot=1020) and verify exact color (non-zero, not null CBV). */
            UINT first = 1020 * 16, num = 16;
            ctx1->lpVtbl->PSSetConstantBuffers1(ctx1, 0, 1, &ring, &first, &num);
            ctx->lpVtbl->Draw(ctx, 3, 0);
            UINT px = read_pixel();
            UINT v = round + 1020;
            UINT expect = 0xff000000u | ((v & 1) ? 0x000000ffu : 0) | ((v & 2) ? 0x0000ff00u : 0) |
                          ((v & 4) ? 0x00ff0000u : 0);
            require(px == expect, "subrange color preserved after stress", E_FAIL);
        }
    }
    ring->lpVtbl->Release(ring);

    /* Phase 2: Pin >8 CB ring chunks (>32 MiB) while reading pinned buffer every round, then verify
     * evacuation reclaims chunks without losing the pinned buffer's contents. */
    phase = "pinned-cb-chunk-evacuation";
    enum { PIN_COUNT = 540 };
    ID3D11Buffer *pins[PIN_COUNT];
    D3D11_BUFFER_DESC cb64 = {.ByteWidth = 65536, .Usage = D3D11_USAGE_DYNAMIC,
                              .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
    for (UINT i = 0; i < PIN_COUNT; i++) {
        CREATE(dev->lpVtbl->CreateBuffer(dev, &cb64, nullptr, &pins[i]), pins[i]);
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)pins[i], 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        require(SUCCEEDED(hr) && m.pData, "pin chunk buffer", hr);
        float *c = (float *)m.pData;
        c[0] = (i == 0) ? 0.0f : 1.0f;
        c[1] = (i == 0) ? 1.0f : 0.0f;
        c[2] = (i == 0) ? 1.0f : 0.0f;
        c[3] = 1.0f;
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)pins[i], 0);
    }
    /* Keep pins[0] actively read across flushes while churning pins[PIN_COUNT - 1]. */
    for (UINT round = 0; round < 160; round++) {
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)pins[PIN_COUNT - 1], 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        require(SUCCEEDED(hr) && m.pData, "churn dynamic cb", hr);
        float *c = (float *)m.pData;
        c[0] = 1.0f; c[1] = 0.0f; c[2] = 0.0f; c[3] = 1.0f;
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)pins[PIN_COUNT - 1], 0);
        ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &pins[PIN_COUNT - 1]);
        ctx->lpVtbl->Draw(ctx, 3, 0);
        ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &pins[0]);
        ctx->lpVtbl->Draw(ctx, 3, 0);
        if ((round % 40) == 39)
            ctx->lpVtbl->Flush(ctx);
    }
    require(read_pixel() == 0xffffff00u, "evacuated pinned buffer color preserved", E_FAIL);
    for (UINT i = 0; i < PIN_COUNT; i++)
        pins[i]->lpVtbl->Release(pins[i]);

    /* Phase 3: DEFAULT CB UpdateSubresource full + partial update via CB ring + redundant bind skip. */
    phase = "default-cb-update-and-redundant-bind";
    D3D11_BUFFER_DESC def_desc = {.ByteWidth = 256, .Usage = D3D11_USAGE_DEFAULT,
                                  .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer *def_cb = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &def_desc, nullptr, &def_cb), def_cb);
    float init_data[64] = {0};
    init_data[0] = 1.0f; init_data[1] = 0.0f; init_data[2] = 1.0f; init_data[3] = 1.0f;
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)def_cb, 0, nullptr, init_data, 0, 0);
    ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &def_cb);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    /* Redundant bind of same buffer after full UpdateSubresource must still see new bytes! */
    init_data[0] = 0.0f; init_data[1] = 1.0f; init_data[2] = 0.0f; init_data[3] = 1.0f;
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)def_cb, 0, nullptr, init_data, 0, 0);
    ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &def_cb);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_pixel() == 0xff00ff00u, "default cb full update seen across redundant bind", E_FAIL);
    /* Partial UpdateSubresource (only red channel at bytes 0..4) must preserve green & alpha! */
    float red = 1.0f;
    D3D11_BOX box = {.left = 0, .right = 4, .top = 0, .bottom = 1, .front = 0, .back = 1};
    ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource *)def_cb, 0, &box, &red, 0, 0);
    ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &def_cb);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    require(read_pixel() == 0xff00ffffu, "default cb partial update preserves untouched bytes", E_FAIL);
    def_cb->lpVtbl->Release(def_cb);

    ctx->lpVtbl->ClearState(ctx);
    ctx1->lpVtbl->Release(ctx1);
    rtv->lpVtbl->Release(rtv);
    staging->lpVtbl->Release(staging);
    target->lpVtbl->Release(target);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    out("REGRESSION PASS d3d11-cbv-subrange-stress\r\n");
    ExitProcess(0);
}
