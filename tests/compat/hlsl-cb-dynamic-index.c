/*
 * Regression for HLSL dynamic indexing of vectors and matrices inside cbuffers
 * (HOI4 pdxmap.shader `vSnap[int(VertexIn.position.z - 1.0f)]`, chained `arr[i][j]`,
 * column-major and row-major `mat[r][c]`, and swizzle of dynamically-indexed rows).
 */
#define mainCRTStartup batch8d_full_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup

typedef struct TestCb {
    float vSnap[4];
    float poison0[4];
    float poison1[4];
    float poison2[4];
    float arr[4][4];
    float colMat[16]; /* stored column-major in cbuffer */
    float rowMat[16]; /* stored row-major in cbuffer */
} TestCb;

typedef struct IdxCb {
    int z;
    int arr_i;
    int mat_r;
    int mat_c;
} IdxCb;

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

static void check_channel(UINT got, UINT expect, const char *label)
{
    int diff = (int)got - (int)expect;
    if (diff < -2 || diff > 2)
        require(FALSE, label, E_FAIL);
}

void mainCRTStartup(void)
{
    setup();

    const char *ps_src =
        "cbuffer Data : register(b0) {"
        "  float4 vSnap;"
        "  float4 poison0;"
        "  float4 poison1;"
        "  float4 poison2;"
        "  float4 arr[4];"
        "  float4x4 colMat;"
        "  row_major float4x4 rowMat;"
        "};"
        "cbuffer Idx : register(b1) {"
        "  int4 idx;"
        "};"
        "float4 main() : SV_Target {"
        "  float satZ = saturate((float)idx.x);"
        "  float r = satZ * vSnap[int(idx.x - 1.0f)];"
        "  int comp = max(idx.x - 1, 0);"
        "  float g = arr[idx.y][comp];"
        "  float b = colMat[idx.z][idx.w];"
        "  float a = rowMat[idx.z][idx.w];"
        "  float2 sw = colMat[idx.z].xy;"
        "  if (idx.w == 0) b = sw.x; else if (idx.w == 1) b = sw.y;"
        "  return float4(r, g, b, a);"
        "}";

    phase = "compile-cb-dynamic-index";
    ID3DBlob *blob = compile(ps_src, "ps_5_0");
    ID3D11PixelShader *ps = nullptr;
    CREATE(dev->lpVtbl->CreatePixelShader(dev, blob->lpVtbl->GetBufferPointer(blob),
                                          blob->lpVtbl->GetBufferSize(blob), nullptr, &ps), ps);
    blob->lpVtbl->Release(blob);
    ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    ps->lpVtbl->Release(ps);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);

    TestCb data = {};
    /* vSnap components: 0.2, 0.4, 0.6, 0.8 */
    data.vSnap[0] = 0.2f;
    data.vSnap[1] = 0.4f;
    data.vSnap[2] = 0.6f;
    data.vSnap[3] = 0.8f;
    /* Poison values immediately following vSnap: would be read by buggy register-strided cb0[rX + 0].x! */
    for (UINT i = 0; i < 4; i++) {
        data.poison0[i] = 1.0f;
        data.poison1[i] = 0.0f;
        data.poison2[i] = 1.0f;
    }
    for (UINT i = 0; i < 4; i++)
        for (UINT j = 0; j < 4; j++)
            data.arr[i][j] = (float)(i * 4 + j + 1) / 20.0f;
    /* colMat[r][c] = (r * 4 + c + 1) / 20.0f, stored column-major: element (r, c) at index c * 4 + r */
    for (UINT r = 0; r < 4; r++)
        for (UINT c = 0; c < 4; c++)
            data.colMat[c * 4 + r] = (float)(r * 4 + c + 1) / 20.0f;
    /* rowMat[r][c] = (16 - (r * 4 + c)) / 20.0f, stored row-major: element (r, c) at index r * 4 + c */
    for (UINT r = 0; r < 4; r++)
        for (UINT c = 0; c < 4; c++)
            data.rowMat[r * 4 + c] = (float)(16 - (r * 4 + c)) / 20.0f;

    D3D11_BUFFER_DESC data_desc = {.ByteWidth = sizeof(TestCb), .Usage = D3D11_USAGE_DEFAULT,
                                   .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    D3D11_SUBRESOURCE_DATA init = {.pSysMem = &data};
    ID3D11Buffer *cb0 = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &data_desc, &init, &cb0), cb0);

    D3D11_BUFFER_DESC idx_desc = {.ByteWidth = sizeof(IdxCb), .Usage = D3D11_USAGE_DYNAMIC,
                                  .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
    ID3D11Buffer *cb1 = nullptr;
    CREATE(dev->lpVtbl->CreateBuffer(dev, &idx_desc, nullptr, &cb1), cb1);

    ID3D11Buffer *cbs[2] = {cb0, cb1};
    ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 2, cbs);

    static const IdxCb cases[] = {
        {0, 0, 0, 0}, /* z=0 -> idx=-1, satZ=0 -> r=0.0 (no OOB NaN/garbage!) */
        {1, 1, 1, 2}, /* z=1 -> vSnap[0]=0.2, arr[1][0], colMat[1][2], rowMat[1][2] */
        {2, 2, 2, 1}, /* z=2 -> vSnap[1]=0.4, arr[2][1], colMat[2][1] via sw.y, rowMat[2][1] */
        {3, 3, 3, 0}, /* z=3 -> vSnap[2]=0.6, arr[3][2], colMat[3][0] via sw.x, rowMat[3][0] */
        {4, 2, 3, 3}, /* z=4 -> vSnap[3]=0.8, arr[2][3], colMat[3][3], rowMat[3][3] */
    };

    phase = "verify-cb-dynamic-index-gpu";
    for (UINT t = 0; t < ARRAYSIZE(cases); t++) {
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)cb1, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        require(SUCCEEDED(hr) && m.pData, "map idx cb", hr);
        *(IdxCb *)m.pData = cases[t];
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)cb1, 0);
        ctx->lpVtbl->Draw(ctx, 3, 0);
        UINT px = read_pixel();

        int z = cases[t].z;
        int comp = z > 1 ? z - 1 : 0;
        float exp_r = z > 0 ? data.vSnap[z - 1] : 0.0f;
        float exp_g = data.arr[cases[t].arr_i][comp];
        float exp_b = (float)(cases[t].mat_r * 4 + cases[t].mat_c + 1) / 20.0f;
        float exp_a = (float)(16 - (cases[t].mat_r * 4 + cases[t].mat_c)) / 20.0f;

        check_channel(px & 0xffu, (UINT)(exp_r * 255.0f + 0.5f), "vSnap[z-1] R mismatch");
        check_channel((px >> 8) & 0xffu, (UINT)(exp_g * 255.0f + 0.5f), "arr[i][j] G mismatch");
        check_channel((px >> 16) & 0xffu, (UINT)(exp_b * 255.0f + 0.5f), "colMat[r][c] B mismatch");
        check_channel((px >> 24) & 0xffu, (UINT)(exp_a * 255.0f + 0.5f), "rowMat[r][c] A mismatch");
    }

    ctx->lpVtbl->ClearState(ctx);
    cb1->lpVtbl->Release(cb1);
    cb0->lpVtbl->Release(cb0);
    rtv->lpVtbl->Release(rtv);
    staging->lpVtbl->Release(staging);
    target->lpVtbl->Release(target);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    out("REGRESSION PASS hlsl-cb-dynamic-index\r\n");
    ExitProcess(0);
}
