#include <mime/win32/d3dcompiler.h>
#include <mime/win32/d3d11shader.h>

static BOOL binding(ID3D11ShaderReflection *reflection, const char *name, UINT slot)
{
    D3D11_SHADER_INPUT_BIND_DESC desc;
    return SUCCEEDED(reflection->lpVtbl->GetResourceBindingDescByName(reflection, name, &desc)) &&
           desc.BindPoint == slot && desc.BindCount == 1;
}

static BOOL check(const char *source, BOOL valid)
{
    ID3DBlob *code = nullptr;
    ID3DBlob *errors = nullptr;
    HRESULT result = D3DCompile(source, lstrlenA(source), "resources", nullptr, nullptr, "main", "ps_5_0",
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    BOOL ok = !valid && FAILED(result) && !code && errors;
    if (valid && SUCCEEDED(result) && code) {
        ID3D11ShaderReflection *reflection = nullptr;
        result = D3DReflect(code->lpVtbl->GetBufferPointer(code), code->lpVtbl->GetBufferSize(code),
                            &IID_ID3D11ShaderReflection, (void **)&reflection);
        if (SUCCEEDED(result) && reflection) {
            ok = binding(reflection, "image", 5) && binding(reflection, "filterState", 2) &&
                 binding(reflection, "params", 3);
            reflection->lpVtbl->Release(reflection);
        }
    }
    if (errors) {
        DWORD written;
        if (!ok)
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), errors->lpVtbl->GetBufferPointer(errors),
                      (DWORD)errors->lpVtbl->GetBufferSize(errors), &written, nullptr);
        errors->lpVtbl->Release(errors);
    }
    if (code)
        code->lpVtbl->Release(code);
    return ok;
}

void mainCRTStartup(void)
{
    BOOL ok = check("struct Pair {Texture2D tex; SamplerState state;};"
                    "Pair makePair(Texture2D Texture, SamplerState filter) {Pair pair = {Texture, filter}; return pair;}"
                    "Texture2D image : register(t5); SamplerState filterState : register(s2);"
                    "cbuffer params : register(b3) {float4 unused;}"
                    "cbuffer params : register(b3) {float4 tint;}"
                    "float4 fetch(Pair pair, float2 uv) {return pair.tex.Sample(pair.state, uv);}"
                    "float4 main(float2 uv:TEXCOORD):SV_TARGET {return fetch(makePair(image,filterState),uv)*tint;}",
                    TRUE);
    ok &= check("cbuffer params : register(b3) {float4 left;}"
                "cbuffer params : register(b3) {float4 right;}"
                "float4 main():SV_TARGET {return left+right;}", FALSE);
    ok &= check("struct Pair {Texture2D tex; SamplerState state;};"
                "Texture2D image; SamplerState filterState;"
                "float4 main():SV_TARGET {Pair pair = {filterState,image}; return 0;}", FALSE);
    const char *status = ok ? "REGRESSION PASS hlsl-resource-fields\r\n" : "REGRESSION FAIL hlsl-resource-fields\r\n";
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), status, lstrlenA(status), &written, nullptr);
    ExitProcess(!ok);
}
