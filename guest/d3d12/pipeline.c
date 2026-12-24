/*
 * pipeline states: shaders are compiled into Vulkan shader objects at creation, once the root signature is known.
 * the command list sets the fixed function state dynamically when the state is set.
 */
#include "d3d12_private.h"

static D12PipelineState *impl(ID3D12PipelineState *iface) { return CONTAINING_RECORD(iface, D12PipelineState, iface); }

D12PipelineState *D12PipelineFrom(ID3D12PipelineState *iface) { return iface ? impl(iface) : nullptr; }

static void pipeline_destroy(D12PipelineState *state)
{
    D12Device *device = state->child.device;
    if (state->pipeline)
        device->vk.vkDestroyPipeline(device->vk.device, state->pipeline, nullptr);
    if (state->root)
        state->root->iface.lpVtbl->Release(&state->root->iface);
}

static HRESULT STDMETHODCALLTYPE pipeline_query(ID3D12PipelineState *iface, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12PipelineState)) {
        iface->lpVtbl->AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE pipeline_add_ref(ID3D12PipelineState *iface)
{
    return InterlockedIncrement(&impl(iface)->child.refs);
}

static ULONG STDMETHODCALLTYPE pipeline_release(ID3D12PipelineState *iface)
{
    D12PipelineState *state = impl(iface);
    ULONG refs = InterlockedDecrement(&state->child.refs);
    if (!refs) {
        pipeline_destroy(state);
        D12ChildRelease(&state->child);
        HeapFree(GetProcessHeap(), 0, state);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE pipeline_get_private_data(ID3D12PipelineState *iface, REFGUID guid, UINT *size,
                                                           void *data)
{
    return MimePrivateGet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE pipeline_set_private_data(ID3D12PipelineState *iface, REFGUID guid, UINT size,
                                                           const void *data)
{
    return MimePrivateSet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE pipeline_set_private_data_interface(ID3D12PipelineState *iface, REFGUID guid,
                                                                     const IUnknown *data)
{
    return MimePrivateSetInterface(&impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE pipeline_set_name(ID3D12PipelineState *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE pipeline_get_device(ID3D12PipelineState *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&impl(iface)->child, riid, device);
}

/* the cached blob holds nothing: states given it back compile again, which shader objects make cheap. */
static HRESULT STDMETHODCALLTYPE pipeline_get_cached_blob(ID3D12PipelineState *iface, ID3DBlob **blob)
{
    if (!blob)
        return E_POINTER;
    static const char tag[] = "D12S";
    return D12CreateBlob(tag, sizeof(tag), blob);
}

static const struct ID3D12PipelineStateVtbl g_pipeline_vtbl = {
    pipeline_query,
    pipeline_add_ref,
    pipeline_release,
    pipeline_get_private_data,
    pipeline_set_private_data,
    pipeline_set_private_data_interface,
    pipeline_set_name,
    pipeline_get_device,
    pipeline_get_cached_blob,
};

/* ------------------------------------------------------------------ shaders */

/* each stage's program type as dxbc and dxil number them: 13 is mesh, 14 amplification. */
static constexpr int PROGRAMS[D12_STAGES] = {DXBC_VERTEX, DXBC_HULL,    DXBC_DOMAIN, DXBC_GEOMETRY,
                                         DXBC_PIXEL,  DXBC_COMPUTE, 14,          13};

/* read from the dxbc code or the dxil part's header. */
static int program_of(const void *bytecode, SIZE_T length)
{
    uint32_t size;
    const uint32_t *code = dxbc_find_chunk(bytecode, length, DXBC_FOURCC('S', 'H', 'E', 'X'), &size);
    if (!code)
        code = dxbc_find_chunk(bytecode, length, DXBC_FOURCC('S', 'H', 'D', 'R'), &size);
    if (!code)
        code = dxbc_find_chunk(bytecode, length, DXBC_FOURCC('D', 'X', 'I', 'L'), &size);
    return code && size >= 8 ? (int)(code[0] >> 16) : -1;
}

/* ------------------------------------------------------------------ compile arena & shader cache */

#define D12_ARENA_SIZE (4u << 20)
#define D12_ARENA_BUMP_MAGIC 0xD12A110C57AC4001ull
#define D12_ARENA_HEAP_MAGIC 0xD12A110C4EA90002ull

typedef struct D12CompileArena {
    BYTE *buf;
    SIZE_T used, cap;
} D12CompileArena;

static DWORD g_compile_tls = TLS_OUT_OF_INDEXES;

void D12CompileArenaInit(void)
{
    if (g_compile_tls == TLS_OUT_OF_INDEXES)
        g_compile_tls = TlsAlloc();
}

void D12CompileArenaDetach(void)
{
    if (g_compile_tls == TLS_OUT_OF_INDEXES)
        return;
    D12CompileArena *a = TlsGetValue(g_compile_tls);
    if (a) {
        if (a->buf)
            VirtualFree(a->buf, 0, MEM_RELEASE);
        HeapFree(GetProcessHeap(), 0, a);
        TlsSetValue(g_compile_tls, nullptr);
    }
}

void D12CompileArenaShutdown(void)
{
    D12CompileArenaDetach();
    if (g_compile_tls != TLS_OUT_OF_INDEXES) {
        TlsFree(g_compile_tls);
        g_compile_tls = TLS_OUT_OF_INDEXES;
    }
}

static D12CompileArena *compile_arena_get(void)
{
    if (g_compile_tls == TLS_OUT_OF_INDEXES)
        return nullptr;
    D12CompileArena *a = TlsGetValue(g_compile_tls);
    if (!a) {
        a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a));
        if (!a)
            return nullptr;
        a->buf = VirtualAlloc(nullptr, D12_ARENA_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (a->buf)
            a->cap = D12_ARENA_SIZE;
        TlsSetValue(g_compile_tls, a);
    }
    return a;
}

static void *arena_alloc(void *ctx, size_t size)
{
    D12CompileArena *a = ctx;
    SIZE_T aligned = (size + 15u) & ~(SIZE_T)15u;
    SIZE_T total = 16u + aligned;
    if (a && a->buf && total <= a->cap && a->used <= a->cap - total) {
        BYTE *p = a->buf + a->used;
        a->used += total;
        ((UINT64 *)p)[0] = D12_ARENA_BUMP_MAGIC;
        return p + 16;
    }
    BYTE *p = HeapAlloc(GetProcessHeap(), 0, total);
    if (!p)
        return nullptr;
    ((UINT64 *)p)[0] = D12_ARENA_HEAP_MAGIC;
    return p + 16;
}

static void arena_free(void *ctx, void *ptr)
{
    (void)ctx;
    if (!ptr)
        return;
    BYTE *p = (BYTE *)ptr - 16;
    if (((UINT64 *)p)[0] == D12_ARENA_HEAP_MAGIC)
        HeapFree(GetProcessHeap(), 0, p);
}

#define D12_SHADER_CACHE_MAGIC 0x56505344u /* "DSPV" */
#define D12_SHADER_CACHE_VERSION 2u
#define D12_SHADER_CACHE_MAX_RAM (96ull << 20)
#define D12_SHADER_CACHE_MAX_FILE (768ull << 20)
#define D12_SHADER_CHUNK_SIZE (2u << 20)
#define D12_SHADER_WRITE_BUF (128u << 10)

typedef struct D12ShaderDiskRecord {
    UINT magic;
    UINT version;
    UINT64 h0;
    UINT64 h1;
    UINT spirv_words;
    UINT wave_min;
    UINT wave_max;
    UINT wave_preferred;
} D12ShaderDiskRecord;

static void shader_cache_flush_locked(D12ShaderCache *c)
{
    if (!c->write_used || c->file == INVALID_HANDLE_VALUE || !c->file)
        return;
    LARGE_INTEGER end = {};
    SetFilePointerEx(c->file, end, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(c->file, c->write_buf, (DWORD)c->write_used, &written, nullptr);
    c->write_used = 0;
}

static UINT64 shader_cache_persist(D12ShaderCache *c, UINT64 h0, UINT64 h1, const UINT *spirv, UINT spirv_words,
                                   UINT wave_min, UINT wave_max, UINT wave_preferred)
{
    SIZE_T bytes = (SIZE_T)spirv_words * 4u;
    SIZE_T total = sizeof(D12ShaderDiskRecord) + bytes;
    UINT64 data_offset = 0;
    AcquireSRWLockExclusive(&c->file_lock);
    if (c->file != INVALID_HANDLE_VALUE && c->file && c->file_bytes + total <= D12_SHADER_CACHE_MAX_FILE) {
        D12ShaderDiskRecord rec = {D12_SHADER_CACHE_MAGIC, D12_SHADER_CACHE_VERSION, h0, h1,
                                   spirv_words, wave_min, wave_max, wave_preferred};
        UINT64 rec_start = c->file_bytes;
        if (c->write_buf && total <= D12_SHADER_WRITE_BUF) {
            if (c->write_used + total > D12_SHADER_WRITE_BUF)
                shader_cache_flush_locked(c);
            memcpy(c->write_buf + c->write_used, &rec, sizeof(rec));
            c->write_used += sizeof(rec);
            memcpy(c->write_buf + c->write_used, spirv, bytes);
            c->write_used += bytes;
            c->file_bytes += total;
            data_offset = rec_start + sizeof(rec);
        } else {
            shader_cache_flush_locked(c);
            LARGE_INTEGER end = {};
            SetFilePointerEx(c->file, end, nullptr, FILE_END);
            DWORD w1 = 0, w2 = 0;
            if (WriteFile(c->file, &rec, sizeof(rec), &w1, nullptr) && w1 == sizeof(rec) &&
                WriteFile(c->file, spirv, (DWORD)bytes, &w2, nullptr) && w2 == bytes) {
                c->file_bytes += total;
                data_offset = rec_start + sizeof(rec);
            }
        }
    }
    ReleaseSRWLockExclusive(&c->file_lock);
    return data_offset;
}

static UINT *shader_cache_read_disk(D12ShaderCache *c, UINT64 file_offset, UINT spirv_words)
{
    if (!file_offset || !spirv_words)
        return nullptr;
    SIZE_T bytes = (SIZE_T)spirv_words * 4u;
    UINT *out = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!out)
        return nullptr;
    BOOL ok = FALSE;
    AcquireSRWLockExclusive(&c->file_lock);
    if (c->file != INVALID_HANDLE_VALUE && c->file) {
        shader_cache_flush_locked(c);
        LARGE_INTEGER pos;
        pos.QuadPart = (LONGLONG)file_offset;
        DWORD got = 0;
        if (SetFilePointerEx(c->file, pos, nullptr, FILE_BEGIN) &&
            ReadFile(c->file, out, (DWORD)bytes, &got, nullptr) && got == bytes && out[0] == 0x07230203u)
            ok = TRUE;
    }
    ReleaseSRWLockExclusive(&c->file_lock);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, out);
        return nullptr;
    }
    return out;
}

static void hash_mix(UINT64 *h0, UINT64 *h1, const void *data, SIZE_T len)
{
    const BYTE *p = data;
    UINT64 a = *h0, b = *h1;
    while (len >= 8) {
        UINT64 v;
        memcpy(&v, p, 8);
        a ^= v;
        a *= 0x100000001b3ull;
        a ^= a >> 31;
        b ^= v + 0x9e3779b97f4a7c15ull;
        b *= 0xbf58476d1ce4e5b9ull;
        b ^= b >> 27;
        p += 8;
        len -= 8;
    }
    while (len--) {
        a ^= *p;
        a *= 0x100000001b3ull;
        b ^= (UINT64)*p + 0x9e3779b97f4a7c15ull;
        b *= 0xbf58476d1ce4e5b9ull;
        p++;
    }
    *h0 = a;
    *h1 = b;
}

static void hash_sig(UINT64 *h0, UINT64 *h1, const DxbcSignature *sig)
{
    UINT count = sig ? sig->count : 0;
    hash_mix(h0, h1, &count, sizeof(count));
    if (!sig)
        return;
    for (UINT i = 0; i < sig->count; i++) {
        const DxbcSignatureElement *e = &sig->elements[i];
        UINT fields[5] = {e->semantic_index, e->system_value, e->component_type, e->reg,
                          (UINT)e->mask | ((UINT)e->used_mask << 8) | (e->stream << 16)};
        hash_mix(h0, h1, fields, sizeof(fields));
        if (e->name)
            hash_mix(h0, h1, e->name, strlen(e->name) + 1);
    }
}

static void shader_cache_key(const D12Device *device, D12Stage stage, const void *bytecode, SIZE_T length,
                             const DxbcRootBinding *bindings, UINT count, const DxbcCompileOptions *options, UINT64 *o0,
                             UINT64 *o1)
{
    UINT64 h0 = 0xcbf29ce484222325ull, h1 = 0x84222325cbf29ce4ull;
    UINT meta[] = {
        D12_SHADER_CACHE_VERSION,
        (UINT)stage,
        (UINT)length,
        (UINT)((UINT64)length >> 32),
        count,
        options->sample_count,
        (UINT)options->dual_source,
        (UINT)options->nonconstant_offsets,
        (UINT)options->compute_derivatives,
        (UINT)options->mesh_derivatives,
        (UINT)options->residency,
        options->inf_nan_widths,
        (UINT)device->has_native16,
        (UINT)device->has_waves,
        (UINT)device->has_atomic64,
        (UINT)device->has_shared_atomic64,
        (UINT)device->has_barycentrics,
    };
    hash_mix(&h0, &h1, meta, sizeof(meta));
    if (stage == D12_CS) {
      UINT32 revision = DXIL_COMPUTE_REVISION;
      hash_mix(&h0, &h1, &revision, sizeof(revision));
    }
    if (count)
        hash_mix(&h0, &h1, bindings, count * sizeof(*bindings));
    if (options->linked_inputs || options->per_primitive) {
        hash_sig(&h0, &h1, options->linked_inputs);
        hash_sig(&h0, &h1, options->per_primitive);
    }
    hash_mix(&h0, &h1, bytecode, length);
    if (!h0)
        h0 = 1;
    *o0 = h0;
    *o1 = h1;
}

static BOOL shader_cache_grow(D12ShaderCache *c, UINT want)
{
    UINT cap = c->capacity ? c->capacity : 1024;
    while (cap < want)
        cap *= 2;
    D12ShaderEntry *entries = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof(*entries));
    if (!entries)
        return FALSE;
    UINT mask = cap - 1;
    for (UINT i = 0; i < c->capacity; i++) {
        if (!c->entries[i].h0)
            continue;
        UINT slot = (UINT)c->entries[i].h0 & mask;
        while (entries[slot].h0)
            slot = (slot + 1) & mask;
        entries[slot] = c->entries[i];
    }
    HeapFree(GetProcessHeap(), 0, c->entries);
    c->entries = entries;
    c->capacity = cap;
    return TRUE;
}

static const D12ShaderEntry *shader_cache_find_locked(const D12ShaderCache *c, UINT64 h0, UINT64 h1)
{
    if (!c->capacity)
        return nullptr;
    UINT mask = c->capacity - 1;
    for (UINT slot = (UINT)h0 & mask; c->entries[slot].h0; slot = (slot + 1) & mask)
        if (c->entries[slot].h0 == h0 && c->entries[slot].h1 == h1)
            return &c->entries[slot];
    return nullptr;
}

static UINT *shader_cache_alloc_spirv(D12ShaderCache *c, UINT words)
{
    SIZE_T bytes = (SIZE_T)words * 4u;
    SIZE_T aligned = (bytes + 15u) & ~(SIZE_T)15u;
    if (c->ram_bytes + aligned > D12_SHADER_CACHE_MAX_RAM)
        return nullptr;
    D12ShaderBlobChunk *ch = c->chunks;
    if (!ch || ch->used + aligned > ch->capacity) {
        SIZE_T cap = aligned > D12_SHADER_CHUNK_SIZE ? ((aligned + 65535u) & ~(SIZE_T)65535u) : D12_SHADER_CHUNK_SIZE;
        BYTE *mem = VirtualAlloc(nullptr, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem)
            return nullptr;
        ch = HeapAlloc(GetProcessHeap(), 0, sizeof(*ch));
        if (!ch) {
            VirtualFree(mem, 0, MEM_RELEASE);
            return nullptr;
        }
        ch->data = mem;
        ch->used = 0;
        ch->capacity = cap;
        ch->virt = TRUE;
        ch->next = c->chunks;
        c->chunks = ch;
    }
    UINT *out = (UINT *)(ch->data + ch->used);
    ch->used += aligned;
    c->ram_bytes += aligned;
    return out;
}

static void shader_cache_put_locked(D12ShaderCache *c, const D12ShaderEntry *e)
{
    if ((c->count + 1) * 2 > c->capacity && !shader_cache_grow(c, c->capacity ? c->capacity * 2 : 2048))
        return;
    UINT mask = c->capacity - 1;
    UINT slot = (UINT)e->h0 & mask;
    while (c->entries[slot].h0) {
        if (c->entries[slot].h0 == e->h0 && c->entries[slot].h1 == e->h1)
            return;
        slot = (slot + 1) & mask;
    }
    c->entries[slot] = *e;
    c->count++;
}

void D12ShaderCacheInit(D12Device *device)
{
    D12ShaderCache *c = &device->shader_cache;
    InitializeSRWLock(&c->lock);
    InitializeSRWLock(&c->file_lock);
    c->file = INVALID_HANDLE_VALUE;
    c->write_buf = HeapAlloc(GetProcessHeap(), 0, D12_SHADER_WRITE_BUF);
    WCHAR root[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, MAX_PATH - 48);
    if (!n || n >= MAX_PATH - 48)
        return;
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    _snwprintf(dir, MAX_PATH - 1, L"%ls\\Mime", root);
    dir[MAX_PATH - 1] = 0;
    CreateDirectoryW(dir, nullptr);
    _snwprintf(path, MAX_PATH - 1, L"%ls\\d3d12_spirv_v2.cache", dir);
    path[MAX_PATH - 1] = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    c->file = f;
    LARGE_INTEGER fsz = {};
    if (!GetFileSizeEx(f, &fsz) || fsz.QuadPart <= 0 || (UINT64)fsz.QuadPart > D12_SHADER_CACHE_MAX_FILE)
        return;
    UINT64 total = (UINT64)fsz.QuadPart;
    c->file_bytes = total;
    UINT64 off = 0;
    while (off + sizeof(D12ShaderDiskRecord) <= total) {
        D12ShaderDiskRecord rec;
        DWORD got = 0;
        LARGE_INTEGER pos;
        pos.QuadPart = (LONGLONG)off;
        if (!SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) ||
            !ReadFile(f, &rec, sizeof(rec), &got, nullptr) || got != sizeof(rec))
            break;
        UINT64 data_off = off + sizeof(rec);
        UINT64 bytes = (UINT64)rec.spirv_words * 4u;
        if (rec.magic != D12_SHADER_CACHE_MAGIC || rec.version != D12_SHADER_CACHE_VERSION || !rec.h0 ||
            !rec.spirv_words || bytes > total - data_off)
            break;
        UINT *in_ram = shader_cache_alloc_spirv(c, rec.spirv_words);
        if (in_ram) {
            DWORD sgot = 0;
            if (!ReadFile(f, in_ram, (DWORD)bytes, &sgot, nullptr) || sgot != bytes || in_ram[0] != 0x07230203u)
                break;
        }
        D12ShaderEntry e = {rec.h0, rec.h1, data_off, rec.spirv_words, rec.wave_min, rec.wave_max,
                            rec.wave_preferred, in_ram};
        shader_cache_put_locked(c, &e);
        off = data_off + bytes;
    }
    if (off < total) {
        LARGE_INTEGER pos;
        pos.QuadPart = (LONGLONG)off;
        if (SetFilePointerEx(f, pos, nullptr, FILE_BEGIN))
            SetEndOfFile(f);
        c->file_bytes = off;
    }
}

void D12ShaderCacheDestroy(D12Device *device)
{
    D12ShaderCache *c = &device->shader_cache;
    if (c->file != INVALID_HANDLE_VALUE && c->file) {
        shader_cache_flush_locked(c);
        CloseHandle(c->file);
        c->file = INVALID_HANDLE_VALUE;
    }
    HeapFree(GetProcessHeap(), 0, c->write_buf);
    c->write_buf = nullptr;
    c->write_used = 0;
    HeapFree(GetProcessHeap(), 0, c->entries);
    c->entries = nullptr;
    c->count = c->capacity = 0;
    HeapFree(GetProcessHeap(), 0, c->sent);
    c->sent = nullptr;
    c->sent_count = c->sent_capacity = 0;
    for (UINT i = 0; i < c->vssig_capacity; i++)
        HeapFree(GetProcessHeap(), 0, c->vssigs[i]);
    HeapFree(GetProcessHeap(), 0, c->vssigs);
    c->vssigs = nullptr;
    c->vssig_count = c->vssig_capacity = 0;
    for (D12ShaderBlobChunk *ch = c->chunks; ch;) {
        D12ShaderBlobChunk *next = ch->next;
        if (ch->virt)
            VirtualFree(ch->data, 0, MEM_RELEASE);
        else
            HeapFree(GetProcessHeap(), 0, ch->data);
        HeapFree(GetProcessHeap(), 0, ch);
        ch = next;
    }
    c->chunks = nullptr;
}

/*
 * with VK_KHR_maintenance5 the SPIR-V goes straight into the pipeline, so no shader module outlives the call while
 * the host compiles the pipeline aside. otherwise a shader module.
 */
typedef struct D12Shader {
    BOOL present;
    BOOL cached;
    VkShaderModule module;
    VkShaderModuleCreateInfo code;
    UINT *owned_spirv;
    /* the size a WaveSize attribute asks for, chained before the code. */
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo wave;
} D12Shader;

static VkPipelineShaderStageCreateInfo stage_info(const D12Shader *shader, VkShaderStageFlagBits stage)
{
    VkPipelineShaderStageCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.pNext = shader->module ? nullptr : &shader->code;
    if (shader->wave.requiredSubgroupSize) {
        ((D12Shader *)shader)->wave.pNext = (void *)info.pNext;
        info.pNext = &shader->wave;
    }
    info.stage = stage;
    info.module = shader->module;
    info.pName = "main";
    return info;
}

static void release_shader(D12Device *device, D12Shader *shader)
{
    if (shader->module)
        device->vk.vkDestroyShaderModule(device->vk.device, shader->module, nullptr);
    else if (shader->owned_spirv)
        HeapFree(GetProcessHeap(), 0, shader->owned_spirv);
    shader->owned_spirv = nullptr;
    shader->present = FALSE;
}

static HRESULT compile_stage(D12Device *device, D12PipelineState *state, D12Stage stage,
                             const D3D12_SHADER_BYTECODE *code, DxbcCompileOptions *options, D12Shader *shader)
{
    const void *bytecode = code->pShaderBytecode;
    SIZE_T length = code->BytecodeLength;
    if (dxbc_check(bytecode, length))
        return E_INVALIDARG;
    if (program_of(bytecode, length) != PROGRAMS[stage])
        return E_INVALIDARG;

    DxbcRootBinding stack_bindings[64];
    DxbcRootBinding *bindings = state->root->binding_count <= RTL_NUMBER_OF(stack_bindings)
                                    ? stack_bindings
                                    : HeapAlloc(GetProcessHeap(), 0, (state->root->binding_count + 1) * sizeof(*bindings));
    if (!bindings)
        return E_OUTOFMEMORY;
    UINT count = 0;
    for (UINT i = 0; i < state->root->binding_count; i++)
        if (state->root->binding_stages[i] & (1u << stage))
            bindings[count++] = state->root->bindings[i];

    options->root_signature = 1;
    options->root = bindings;
    options->root_count = count;
    options->nonconstant_offsets = device->has_maintenance8;
    options->compute_derivatives = device->has_compute_derivatives;
    options->mesh_derivatives = device->has_mesh_derivatives;
    options->residency = device->tiled_tier >= D3D12_TILED_RESOURCES_TIER_2;
    options->inf_nan_widths = device->inf_nan_widths;

    BOOL cacheable = !options->so_count;
    UINT64 h0 = 0, h1 = 0;
    const UINT *spirv = nullptr;
    UINT spirv_words = 0, wave_min = 0, wave_max = 0, wave_preferred = 0;
    BOOL from_cache = FALSE;

    if (cacheable) {
        shader_cache_key(device, stage, bytecode, length, bindings, count, options, &h0, &h1);
        UINT64 disk_off = 0;
        AcquireSRWLockShared(&device->shader_cache.lock);
        const D12ShaderEntry *hit = shader_cache_find_locked(&device->shader_cache, h0, h1);
        if (hit) {
            spirv = hit->spirv;
            disk_off = hit->file_offset;
            spirv_words = hit->spirv_words;
            wave_min = hit->wave_min;
            wave_max = hit->wave_max;
            wave_preferred = hit->wave_preferred;
            from_cache = hit->spirv != nullptr;
        }
        ReleaseSRWLockShared(&device->shader_cache.lock);
        if (!from_cache && disk_off && spirv_words) {
            UINT *loaded = shader_cache_read_disk(&device->shader_cache, disk_off, spirv_words);
            if (loaded) {
                shader->owned_spirv = loaded;
                spirv = loaded;
                from_cache = TRUE;
            }
        }
    }

    if (!from_cache) {
        D12CompileArena *arena = compile_arena_get();
        if (arena)
            arena->used = 0;
        MimeAllocator alloc = arena ? (MimeAllocator){arena_alloc, arena_free, arena} : g_d12_allocator;
        DxbcShaderInfo info;
        int failed = dxil_is(bytecode, length) ? dxil_compile(bytecode, length, options, &info, &alloc)
                                               : dxbc_compile(bytecode, length, options, &info, &alloc);
        if (failed) {
            static const char *const names[D12_STAGES] = {
              "vertex", "hull", "domain", "geometry", "pixel", "compute",
              "amplification", "mesh"
            };
            D12Log("d3d12: %s shader compilation failed, %llu bytes: %s",
                   names[stage], (ULONGLONG)length, info.error);
            dxbc_free(&info, &alloc);
            if (arena)
                arena->used = 0;
            if (bindings != stack_bindings)
                HeapFree(GetProcessHeap(), 0, bindings);
            return E_INVALIDARG;
        }
        spirv_words = (UINT)info.spirv_words;
        wave_min = info.wave_min;
        wave_max = info.wave_max;
        wave_preferred = info.wave_preferred;

        if (cacheable && spirv_words) {
            D12ShaderCache *c = &device->shader_cache;
            UINT64 disk_off = shader_cache_persist(c, h0, h1, info.spirv, spirv_words, wave_min, wave_max,
                                                   wave_preferred);
            AcquireSRWLockExclusive(&c->lock);
            const D12ShaderEntry *existing = shader_cache_find_locked(c, h0, h1);
            if (existing && existing->spirv) {
                spirv = existing->spirv;
                from_cache = TRUE;
            } else if (!existing) {
                UINT *stored = shader_cache_alloc_spirv(c, spirv_words);
                if (stored)
                    memcpy(stored, info.spirv, (SIZE_T)spirv_words * 4u);
                if (stored || disk_off) {
                    D12ShaderEntry e = {h0, h1, disk_off, spirv_words, wave_min, wave_max, wave_preferred, stored};
                    shader_cache_put_locked(c, &e);
                    if (stored) {
                        spirv = stored;
                        from_cache = TRUE;
                    }
                }
            }
            ReleaseSRWLockExclusive(&c->lock);
        }

        if (!from_cache && spirv_words) {
            UINT *copy = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)spirv_words * 4u);
            if (!copy) {
                dxbc_free(&info, &alloc);
                if (arena)
                    arena->used = 0;
                if (bindings != stack_bindings)
                    HeapFree(GetProcessHeap(), 0, bindings);
                return E_OUTOFMEMORY;
            }
            memcpy(copy, info.spirv, (SIZE_T)spirv_words * 4u);
            shader->owned_spirv = copy;
            spirv = copy;
        }

        dxbc_free(&info, &alloc);
        if (arena)
            arena->used = 0;
    }

    if (bindings != stack_bindings)
        HeapFree(GetProcessHeap(), 0, bindings);

    /* WaveSize: the preferred size, else the smallest in the range the gpu runs for the stage. */
    if (wave_min) {
        static const VkShaderStageFlags STAGES[D12_STAGES] = {
            [D12_CS] = VK_SHADER_STAGE_COMPUTE_BIT, [D12_AS] = VK_SHADER_STAGE_TASK_BIT_EXT,
            [D12_MS] = VK_SHADER_STAGE_MESH_BIT_EXT};
        BOOL control = (device->wave_stages & STAGES[stage]) != 0;
        UINT size = 0, candidates[8], n = 0;
        if (wave_preferred)
            candidates[n++] = wave_preferred;
        for (UINT want = wave_min; want && want <= wave_max && n < RTL_NUMBER_OF(candidates); want *= 2)
            candidates[n++] = want;
        for (UINT i = 0; i < n && !size; i++)
            if (candidates[i] == device->wave_size ||
                (control && candidates[i] >= device->wave_min && candidates[i] <= device->wave_max))
                size = candidates[i];
        if (!size) {
            D12Log("d3d12: a shader of waves of %u to %u lanes, which the gpu does not run", wave_min, wave_max);
            if (shader->owned_spirv) {
                HeapFree(GetProcessHeap(), 0, shader->owned_spirv);
                shader->owned_spirv = nullptr;
            }
            return E_INVALIDARG;
        }
        /* a gpu with one wave size runs it as is; one with several is told the size where the stage allows it. */
        if (device->wave_min != device->wave_max && control) {
            shader->wave.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
            shader->wave.requiredSubgroupSize = size;
        }
    }
    VkShaderModuleCreateInfo create = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    create.codeSize = (SIZE_T)spirv_words * 4u;
    create.pCode = spirv;
    if (device->has_maintenance5) {
        shader->code = create;
        shader->cached = from_cache;
    } else {
        VkResult vr = device->vk.vkCreateShaderModule(device->vk.device, &create, nullptr, &shader->module);
        if (shader->owned_spirv) {
            HeapFree(GetProcessHeap(), 0, shader->owned_spirv);
            shader->owned_spirv = nullptr;
        }
        if (vr != VK_SUCCESS)
            return E_OUTOFMEMORY;
    }
    shader->present = TRUE;
    state->stage_mask |= 1u << stage;
    return S_OK;
}

/* the given root signature, or the one a shader carries. */
static HRESULT pick_root(D12Device *device, D12PipelineState *state, ID3D12RootSignature *given,
                         const D3D12_SHADER_BYTECODE *const *codes, UINT count)
{
    if (given) {
        state->root = D12RootSignatureFrom(given);
        given->lpVtbl->AddRef(given);
        return S_OK;
    }
    for (UINT i = 0; i < count; i++) {
        uint32_t size;
        if (codes[i]->pShaderBytecode && codes[i]->BytecodeLength &&
            dxbc_find_chunk(codes[i]->pShaderBytecode, codes[i]->BytecodeLength, DXBC_FOURCC('R', 'T', 'S', '0'),
                            &size))
            return D12CreateRootSignature(device, codes[i]->pShaderBytecode, codes[i]->BytecodeLength, &state->root);
    }
    return E_INVALIDARG;
}

static D12PipelineState *new_pipeline(D12Device *device)
{
    D12PipelineState *state = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state)
        return nullptr;
    state->iface.lpVtbl = &g_pipeline_vtbl;
    state->child.refs = 1;
    state->child.device = device;
    return state;
}

static HRESULT finish(D12Device *device, D12PipelineState *state, HRESULT hr, D12PipelineState **out)
{
    if (FAILED(hr)) {
        pipeline_destroy(state);
        HeapFree(GetProcessHeap(), 0, state);
        return hr;
    }
    D12ChildInit(&state->child, device);
    *out = state;
    return S_OK;
}

static const VkShaderStageFlagBits VK_STAGE_BITS[D12_STAGES] = {
    [D12_VS] = VK_SHADER_STAGE_VERTEX_BIT,
    [D12_HS] = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
    [D12_DS] = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
    [D12_GS] = VK_SHADER_STAGE_GEOMETRY_BIT,
    [D12_PS] = VK_SHADER_STAGE_FRAGMENT_BIT,
    [D12_CS] = VK_SHADER_STAGE_COMPUTE_BIT,
    [D12_AS] = VK_SHADER_STAGE_TASK_BIT_EXT,
    [D12_MS] = VK_SHADER_STAGE_MESH_BIT_EXT,
};

static BOOL stage_can_offload(const D3D12_SHADER_BYTECODE *code, D12Stage stage)
{
    if (!code->pShaderBytecode || !code->BytecodeLength || code->BytecodeLength > (4u << 20))
        return FALSE;
    if (dxbc_check(code->pShaderBytecode, code->BytecodeLength))
        return FALSE;
    if (program_of(code->pShaderBytecode, code->BytecodeLength) != PROGRAMS[stage])
        return FALSE;
    return dxil_is(code->pShaderBytecode, code->BytecodeLength) != 0;
}

static BOOL dxbc_digest(const void *bytecode, SIZE_T length, UINT64 *d0, UINT64 *d1)
{
    if (!bytecode || length < 32)
        return FALSE;
    const BYTE *b = bytecode;
    if (b[0] != 'D' || b[1] != 'X' || b[2] != 'B' || b[3] != 'C')
        return FALSE;
    UINT64 a, c;
    memcpy(&a, b + 4, 8);
    memcpy(&c, b + 12, 8);
    if (!a && !c)
        return FALSE;
    *d0 = a;
    *d1 = c;
    return TRUE;
}

static void host_stage_hash(const MvkD12Stage *s, UINT64 *o0, UINT64 *o1)
{
    UINT64 h0 = 0xcbf29ce484222325ull, h1 = 0x84222325cbf29ce4ull;
    UINT32 meta[6] = {s->stage, s->dxil_size, s->binding_count, s->sample_count, s->flags, s->inf_nan_widths};
    hash_mix(&h0, &h1, meta, sizeof(meta));
    if (s->stage == D12_CS) {
      UINT32 revision = DXIL_COMPUTE_REVISION;
      hash_mix(&h0, &h1, &revision, sizeof(revision));
    }
    if (s->binding_count && s->bindings)
        hash_mix(&h0, &h1, s->bindings, (SIZE_T)s->binding_count * sizeof(DxbcRootBinding));
    if (s->dxil_size && s->dxil) {
        UINT64 d[2];
        if (dxbc_digest(s->dxil, s->dxil_size, &d[0], &d[1]))
            hash_mix(&h0, &h1, d, sizeof(d));
        else
            hash_mix(&h0, &h1, s->dxil, s->dxil_size);
    }
    if (!h0)
        h0 = 1;
    *o0 = h0;
    *o1 = h1;
}

static BOOL sent_stage_has(D12Device *device, UINT64 h0, UINT64 h1)
{
    D12ShaderCache *c = &device->shader_cache;
    BOOL found = FALSE;
    AcquireSRWLockShared(&c->sent_lock);
    if (c->sent_capacity) {
        UINT mask = c->sent_capacity - 1;
        for (UINT idx = (UINT)h0 & mask;; idx = (idx + 1) & mask) {
            UINT64 k0 = c->sent[idx].h0;
            if (!k0)
                break;
            if (k0 == h0 && c->sent[idx].h1 == h1) {
                found = TRUE;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&c->sent_lock);
    return found;
}

static void sent_stage_add(D12Device *device, UINT64 h0, UINT64 h1)
{
    D12ShaderCache *c = &device->shader_cache;
    AcquireSRWLockExclusive(&c->sent_lock);
    if ((c->sent_count + 1) * 2 > c->sent_capacity) {
        UINT ncap = c->sent_capacity ? c->sent_capacity * 2 : 2048;
        D12SentStage *ntab = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ncap * sizeof(*ntab));
        if (!ntab) {
            ReleaseSRWLockExclusive(&c->sent_lock);
            return;
        }
        UINT nmask = ncap - 1;
        for (UINT i = 0; i < c->sent_capacity; i++) {
            if (!c->sent[i].h0)
                continue;
            UINT idx = (UINT)c->sent[i].h0 & nmask;
            while (ntab[idx].h0)
                idx = (idx + 1) & nmask;
            ntab[idx] = c->sent[i];
        }
        HeapFree(GetProcessHeap(), 0, c->sent);
        c->sent = ntab;
        c->sent_capacity = ncap;
    }
    UINT mask = c->sent_capacity - 1;
    UINT idx = (UINT)h0 & mask;
    for (;; idx = (idx + 1) & mask) {
        if (!c->sent[idx].h0) {
            c->sent[idx] = (D12SentStage){h0, h1};
            c->sent_count++;
            break;
        }
        if (c->sent[idx].h0 == h0 && c->sent[idx].h1 == h1)
            break;
    }
    ReleaseSRWLockExclusive(&c->sent_lock);
}

static HRESULT fill_host_stage(D12Device *device, D12PipelineState *state, D12Stage stage,
                               const D3D12_SHADER_BYTECODE *code, UINT sample_count, BOOL dual_source_blend,
                               BOOL dedup, DxbcRootBinding *stack_buf, UINT stack_cap, DxbcRootBinding **heap_out,
                               MvkD12Stage *out)
{
    *heap_out = nullptr;
    DxbcRootBinding *bindings = state->root->binding_count <= stack_cap
                                    ? stack_buf
                                    : HeapAlloc(GetProcessHeap(), 0, (state->root->binding_count + 1) * sizeof(*bindings));
    if (!bindings)
        return E_OUTOFMEMORY;
    if (bindings != stack_buf)
        *heap_out = bindings;
    UINT count = 0;
    for (UINT i = 0; i < state->root->binding_count; i++)
        if (state->root->binding_stages[i] & (1u << stage))
            bindings[count++] = state->root->bindings[i];
    UINT flags = 0;
    if (dual_source_blend)
        flags |= 1u;
    if (device->has_maintenance8)
        flags |= 2u;
    if (device->has_compute_derivatives)
        flags |= 4u;
    if (device->tiled_tier >= D3D12_TILED_RESOURCES_TIER_2)
        flags |= 8u;
    if (device->has_mesh_derivatives)
        flags |= 16u;
    *out = (MvkD12Stage){
        .h0 = 0,
        .h1 = 0,
        .stage = (uint32_t)stage,
        .vk_stage = (uint32_t)VK_STAGE_BITS[stage],
        .dxil = code->pShaderBytecode,
        .dxil_size = (uint32_t)code->BytecodeLength,
        .bindings = bindings,
        .binding_count = count,
        .binding_stride = (uint32_t)sizeof(DxbcRootBinding),
        .sample_count = sample_count,
        .flags = flags,
        .inf_nan_widths = device->inf_nan_widths,
        .wave_size = device->wave_size,
        .wave_min = device->wave_min,
        .wave_max = device->wave_max,
        .wave_stages = device->wave_stages,
    };
    if (dedup) {
        host_stage_hash(out, &out->h0, &out->h1);
        if (sent_stage_has(device, out->h0, out->h1)) {
            out->dxil = nullptr;
            out->dxil_size = 0;
            out->bindings = nullptr;
            out->binding_count = 0;
        }
    }
    state->stage_mask |= 1u << stage;
    return S_OK;
}

HRESULT D12CreateComputePipeline(D12Device *device, const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc,
                                 D12PipelineState **out)
{
    if (!desc->CS.pShaderBytecode)
        return E_INVALIDARG;
    D12PipelineState *state = new_pipeline(device);
    if (!state)
        return E_OUTOFMEMORY;
    state->compute = TRUE;
    const D3D12_SHADER_BYTECODE *codes[] = {&desc->CS};
    HRESULT hr = pick_root(device, state, desc->pRootSignature, codes, 1);
    if (SUCCEEDED(hr) && device->vk.vkMxCreateD12ComputePipeline && device->has_maintenance5 &&
        stage_can_offload(&desc->CS, D12_CS)) {
        DxbcRootBinding stack_bindings[64];
        DxbcRootBinding *heap_bindings = nullptr;
        MvkD12Stage hs = {};
        hr = fill_host_stage(device, state, D12_CS, &desc->CS, 0, FALSE, TRUE, stack_bindings,
                             RTL_NUMBER_OF(stack_bindings), &heap_bindings, &hs);
        if (SUCCEEDED(hr)) {
            VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
            info.layout = state->root->layout;
            VkResult vr = device->vk.vkMxCreateD12ComputePipeline(
              device->vk.device, device->pipeline_cache, &info, &hs,
              &state->pipeline);
            if (vr != VK_SUCCESS) {
              D12Log("d3d12: host compute pipeline creation failed: %d", vr);
              hr = E_INVALIDARG;
            }
            else if (hs.dxil_size)
                sent_stage_add(device, hs.h0, hs.h1);
        }
        if (heap_bindings)
            HeapFree(GetProcessHeap(), 0, heap_bindings);
        return finish(device, state, hr, out);
    }
    if (SUCCEEDED(hr)) {
        DxbcCompileOptions options = {};
        D12Shader shader = {};
        hr = compile_stage(device, state, D12_CS, &desc->CS, &options, &shader);
        if (SUCCEEDED(hr)) {
            VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
            info.stage = stage_info(&shader, VK_SHADER_STAGE_COMPUTE_BIT);
            info.layout = state->root->layout;
            VkResult vr = device->vk.vkCreateComputePipelines(
              device->vk.device, device->pipeline_cache, 1, &info, nullptr,
              &state->pipeline);
            if (vr != VK_SUCCESS) {
              D12Log("d3d12: compute pipeline creation failed: %d", vr);
              hr = E_INVALIDARG;
            }
        }
        release_shader(device, &shader);
    }
    return finish(device, state, hr, out);
}

/* ------------------------------------------------------------------ graphics */

static const D12VsSigEntry *vssig_find(D12Device *device, UINT64 h0, UINT64 h1)
{
    D12ShaderCache *c = &device->shader_cache;
    const D12VsSigEntry *res = nullptr;
    AcquireSRWLockShared(&c->vssig_lock);
    if (c->vssig_capacity) {
        UINT mask = c->vssig_capacity - 1;
        for (UINT idx = (UINT)h0 & mask;; idx = (idx + 1) & mask) {
            D12VsSigEntry *e = c->vssigs[idx];
            if (!e)
                break;
            if (e->h0 == h0 && e->h1 == h1) {
                res = e;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&c->vssig_lock);
    return res;
}

static const D12VsSigEntry *vssig_put(D12Device *device, D12VsSigEntry *entry)
{
    D12ShaderCache *c = &device->shader_cache;
    AcquireSRWLockExclusive(&c->vssig_lock);
    if ((c->vssig_count + 1) * 2 > c->vssig_capacity) {
        UINT ncap = c->vssig_capacity ? c->vssig_capacity * 2 : 1024;
        D12VsSigEntry **ntab = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ncap * sizeof(*ntab));
        if (!ntab) {
            ReleaseSRWLockExclusive(&c->vssig_lock);
            HeapFree(GetProcessHeap(), 0, entry);
            return nullptr;
        }
        UINT nmask = ncap - 1;
        for (UINT i = 0; i < c->vssig_capacity; i++) {
            D12VsSigEntry *old = c->vssigs[i];
            if (!old)
                continue;
            UINT idx = (UINT)old->h0 & nmask;
            while (ntab[idx])
                idx = (idx + 1) & nmask;
            ntab[idx] = old;
        }
        HeapFree(GetProcessHeap(), 0, c->vssigs);
        c->vssigs = ntab;
        c->vssig_capacity = ncap;
    }
    UINT mask = c->vssig_capacity - 1;
    UINT idx = (UINT)entry->h0 & mask;
    for (;; idx = (idx + 1) & mask) {
        D12VsSigEntry *cur = c->vssigs[idx];
        if (!cur) {
            c->vssigs[idx] = entry;
            c->vssig_count++;
            ReleaseSRWLockExclusive(&c->vssig_lock);
            return entry;
        }
        if (cur->h0 == entry->h0 && cur->h1 == entry->h1) {
            ReleaseSRWLockExclusive(&c->vssig_lock);
            HeapFree(GetProcessHeap(), 0, entry);
            return cur;
        }
    }
}

/* maps the input layout onto the vertex shader's inputs. */
static HRESULT input_layout(D12Device *device, D12PipelineState *state, const D3D12_INPUT_LAYOUT_DESC *layout,
                            const D3D12_SHADER_BYTECODE *vs)
{
    if (!layout->NumElements)
        return S_OK;
    if (layout->NumElements > 32 || !layout->pInputElementDescs)
        return E_INVALIDARG;
    UINT64 d0 = 0, d1 = 0;
    BOOL has_digest = dxbc_digest(vs->pShaderBytecode, vs->BytecodeLength, &d0, &d1);
    if (has_digest && !d0)
        d0 = 1;
    const D12VsSigEntry *cached = has_digest ? vssig_find(device, d0, d1) : nullptr;
    D12VsSigEntry stack_sig;
    if (!cached) {
        D12CompileArena *arena = compile_arena_get();
        if (arena)
            arena->used = 0;
        MimeAllocator alloc = arena ? (MimeAllocator){arena_alloc, arena_free, arena} : g_d12_allocator;
        DxbcSignature inputs = {};
        if (dxbc_parse_io(vs->pShaderBytecode, vs->BytecodeLength, 0, &inputs, &alloc)) {
            if (arena)
                arena->used = 0;
            return E_INVALIDARG;
        }
        BOOL cacheable = has_digest && inputs.count <= 32;
        for (UINT k = 0; k < inputs.count && cacheable; k++)
            if (!inputs.elements[k].name || strlen(inputs.elements[k].name) >= 32)
                cacheable = FALSE;
        D12VsSigEntry *dst = cacheable ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*dst)) : nullptr;
        if (!dst) {
            memset(&stack_sig, 0, sizeof(stack_sig));
            dst = &stack_sig;
            cacheable = FALSE;
        }
        dst->h0 = d0;
        dst->h1 = d1;
        dst->count = D12_MIN(inputs.count, 32u);
        for (UINT k = 0; k < dst->count; k++) {
            lstrcpynA(dst->elems[k].name, inputs.elements[k].name ? inputs.elements[k].name : "", 32);
            dst->elems[k].semantic_index = inputs.elements[k].semantic_index;
            dst->elems[k].reg = inputs.elements[k].reg;
        }
        alloc.free(alloc.ctx, inputs.elements);
        if (arena)
            arena->used = 0;
        cached = cacheable ? vssig_put(device, dst) : dst;
        if (!cached)
            return E_OUTOFMEMORY;
    }
    UINT offsets[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
    HRESULT hr = S_OK;
    for (UINT i = 0; i < layout->NumElements; i++) {
        const D3D12_INPUT_ELEMENT_DESC *e = &layout->pInputElementDescs[i];
        const D3dFormat *f = D3dGetFormat(e->Format);
        if (e->InputSlot >= D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT || f->vk == VK_FORMAT_UNDEFINED ||
            f->block != 1 || !e->SemanticName) {
            hr = E_INVALIDARG;
            break;
        }
        UINT offset = e->AlignedByteOffset == D3D12_APPEND_ALIGNED_ELEMENT ? offsets[e->InputSlot]
                                                                           : e->AlignedByteOffset;
        offsets[e->InputSlot] = offset + f->block_bytes;
        state->slot_mask |= 1u << e->InputSlot;
        state->instanced[e->InputSlot] = e->InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
        state->step_rate[e->InputSlot] =
            e->InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA ? e->InstanceDataStepRate : 1;
        const D12VsSigElem *input = nullptr;
        for (UINT k = 0; k < cached->count && !input; k++)
            if (!_stricmp(cached->elems[k].name, e->SemanticName) &&
                cached->elems[k].semantic_index == e->SemanticIndex)
                input = &cached->elems[k];
        if (!input)
            continue;
        VkVertexInputAttributeDescription2EXT *a = &state->attributes[state->attribute_count++];
        a->sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT;
        a->location = input->reg;
        a->binding = e->InputSlot;
        a->format = f->vk;
        a->offset = offset;
    }
    return hr;
}

/* converts to the compiler's declaration, with the names copied into the same block. */
static DxbcStreamOutput *stream_output(const D3D12_STREAM_OUTPUT_DESC *so)
{
    DxbcStreamOutput *out = HeapAlloc(GetProcessHeap(), 0, so->NumEntries * sizeof(*out) + 1);
    if (!out)
        return nullptr;
    for (UINT i = 0; i < so->NumEntries; i++) {
        const D3D12_SO_DECLARATION_ENTRY *e = &so->pSODeclaration[i];
        out[i] = (DxbcStreamOutput){e->Stream,         e->SemanticName,   e->SemanticIndex,
                                    e->StartComponent, e->ComponentCount, e->OutputSlot};
    }
    return out;
}

/* the gs input primitive of a topology type, numbered as dcl_inputprimitive. */
static UINT input_primitive(D3D12_PRIMITIVE_TOPOLOGY_TYPE type)
{
    switch (type) {
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:
        return 1;
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:
        return 2;
    default:
        return 3;
    }
}

/* the widest graphics description, filled from either the stream or the plain description. */
typedef struct GraphicsDesc {
    ID3D12RootSignature *root;
    D3D12_SHADER_BYTECODE shaders[D12_STAGES];
    D3D12_STREAM_OUTPUT_DESC so;
    D3D12_BLEND_DESC blend;
    UINT sample_mask;
    D3D12_RASTERIZER_DESC2 rasterizer;
    D3D12_DEPTH_STENCIL_DESC2 depth_stencil;
    D3D12_INPUT_LAYOUT_DESC input;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
    D3D12_RT_FORMAT_ARRAY rtv;
    DXGI_FORMAT dsv;
    DXGI_SAMPLE_DESC sample;
    D3D12_PIPELINE_STATE_FLAGS flags;
} GraphicsDesc;

static void default_graphics(GraphicsDesc *g)
{
    memset(g, 0, sizeof(*g));
    g->sample_mask = ~0u;
    g->sample.Count = 1;
    g->rasterizer.FillMode = D3D12_FILL_MODE_SOLID;
    g->rasterizer.CullMode = D3D12_CULL_MODE_BACK;
    g->rasterizer.DepthClipEnable = TRUE;
    g->depth_stencil.DepthEnable = TRUE;
    g->depth_stencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    g->depth_stencil.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    D3D12_DEPTH_STENCILOP_DESC1 op = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                      D3D12_COMPARISON_FUNC_ALWAYS, 0xFF, 0xFF};
    g->depth_stencil.FrontFace = g->depth_stencil.BackFace = op;
    for (UINT i = 0; i < 8; i++) {
        D3D12_RENDER_TARGET_BLEND_DESC *b = &g->blend.RenderTarget[i];
        b->SrcBlend = b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlend = b->DestBlendAlpha = D3D12_BLEND_ZERO;
        b->BlendOp = b->BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b->LogicOp = D3D12_LOGIC_OP_NOOP;
        b->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
}

static void rasterizer_from(D3D12_RASTERIZER_DESC2 *out, const D3D12_RASTERIZER_DESC *r)
{
    out->FillMode = r->FillMode;
    out->CullMode = r->CullMode;
    out->FrontCounterClockwise = r->FrontCounterClockwise;
    out->DepthBias = (FLOAT)r->DepthBias;
    out->DepthBiasClamp = r->DepthBiasClamp;
    out->SlopeScaledDepthBias = r->SlopeScaledDepthBias;
    out->DepthClipEnable = r->DepthClipEnable;
    out->LineRasterizationMode = r->MultisampleEnable       ? D3D12_LINE_RASTERIZATION_MODE_QUADRILATERAL_WIDE
                                 : r->AntialiasedLineEnable ? D3D12_LINE_RASTERIZATION_MODE_ALPHA_ANTIALIASED
                                                            : D3D12_LINE_RASTERIZATION_MODE_ALIASED;
    out->ForcedSampleCount = r->ForcedSampleCount;
    out->ConservativeRaster = r->ConservativeRaster;
}

static void depth_stencil_from(D3D12_DEPTH_STENCIL_DESC2 *out, const D3D12_DEPTH_STENCIL_DESC *d, BOOL bounds)
{
    out->DepthEnable = d->DepthEnable;
    out->DepthWriteMask = d->DepthWriteMask;
    out->DepthFunc = d->DepthFunc;
    out->StencilEnable = d->StencilEnable;
    out->FrontFace = (D3D12_DEPTH_STENCILOP_DESC1){d->FrontFace.StencilFailOp, d->FrontFace.StencilDepthFailOp,
                                                   d->FrontFace.StencilPassOp, d->FrontFace.StencilFunc,
                                                   d->StencilReadMask, d->StencilWriteMask};
    out->BackFace = (D3D12_DEPTH_STENCILOP_DESC1){d->BackFace.StencilFailOp, d->BackFace.StencilDepthFailOp,
                                                  d->BackFace.StencilPassOp, d->BackFace.StencilFunc,
                                                  d->StencilReadMask, d->StencilWriteMask};
    out->DepthBoundsTestEnable = bounds;
}

static BOOL second_source(D3D12_BLEND b) { return b >= D3D12_BLEND_SRC1_COLOR && b <= D3D12_BLEND_INV_SRC1_ALPHA; }

/* the first target blends with the pixel shader's second output, which vulkan takes at location 0 and index 1. */
static BOOL dual_source(const D3D12_RENDER_TARGET_BLEND_DESC *b)
{
    return b->BlendEnable && (second_source(b->SrcBlend) || second_source(b->DestBlend) ||
                              second_source(b->SrcBlendAlpha) || second_source(b->DestBlendAlpha));
}

static VkBlendFactor blend_factor(D3D12_BLEND b, BOOL alpha)
{
    switch (b) {
    case D3D12_BLEND_ZERO:
        return VK_BLEND_FACTOR_ZERO;
    case D3D12_BLEND_ONE:
        return VK_BLEND_FACTOR_ONE;
    case D3D12_BLEND_SRC_COLOR:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D12_BLEND_INV_SRC_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D12_BLEND_SRC_ALPHA:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D12_BLEND_INV_SRC_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D12_BLEND_DEST_ALPHA:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D12_BLEND_INV_DEST_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D12_BLEND_DEST_COLOR:
        return VK_BLEND_FACTOR_DST_COLOR;
    case D3D12_BLEND_INV_DEST_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D12_BLEND_SRC_ALPHA_SAT:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D12_BLEND_BLEND_FACTOR:
        return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D12_BLEND_INV_BLEND_FACTOR:
        return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D12_BLEND_SRC1_COLOR:
        return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D12_BLEND_INV_SRC1_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D12_BLEND_SRC1_ALPHA:
        return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D12_BLEND_INV_SRC1_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case D3D12_BLEND_ALPHA_FACTOR:
        return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case D3D12_BLEND_INV_ALPHA_FACTOR:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

static VkStencilOp stencil_op(D3D12_STENCIL_OP op)
{
    static const VkStencilOp OPS[] = {VK_STENCIL_OP_KEEP,
                                      VK_STENCIL_OP_KEEP,
                                      VK_STENCIL_OP_ZERO,
                                      VK_STENCIL_OP_REPLACE,
                                      VK_STENCIL_OP_INCREMENT_AND_CLAMP,
                                      VK_STENCIL_OP_DECREMENT_AND_CLAMP,
                                      VK_STENCIL_OP_INVERT,
                                      VK_STENCIL_OP_INCREMENT_AND_WRAP,
                                      VK_STENCIL_OP_DECREMENT_AND_WRAP};
    return (UINT)op < RTL_NUMBER_OF(OPS) ? OPS[op] : VK_STENCIL_OP_KEEP;
}

static VkCompareOp compare_op(D3D12_COMPARISON_FUNC f)
{
    return f >= D3D12_COMPARISON_FUNC_NEVER && f <= D3D12_COMPARISON_FUNC_ALWAYS ? (VkCompareOp)(f - 1)
                                                                                 : VK_COMPARE_OP_ALWAYS;
}

static VkStencilOpState stencil_state(const D3D12_DEPTH_STENCILOP_DESC1 *d)
{
    return (VkStencilOpState){stencil_op(d->StencilFailOp), stencil_op(d->StencilPassOp),
                              stencil_op(d->StencilDepthFailOp), compare_op(d->StencilFunc), d->StencilReadMask,
                              d->StencilWriteMask, 0};
}

/* only what Direct3D 12 fixes goes into the pipeline, the rest is dynamic. */
static HRESULT build_graphics(D12Device *device, D12PipelineState *state, const GraphicsDesc *g,
                              const D12Shader *shaders, const MvkD12Stage *host_stages, UINT host_stage_count)
{
    VkPipelineShaderStageCreateInfo stages[D12_STAGES];
    UINT stage_count = 0;
    if (!host_stages) {
        for (UINT i = 0; i < D12_STAGES; i++)
            if (shaders[i].present && i != D12_CS)
                stages[stage_count++] = stage_info(&shaders[i], VK_STAGE_BITS[i]);
    }
    BOOL has_hs = (state->stage_mask & (1u << D12_HS)) != 0;

    VkVertexInputBindingDescription bindings[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    VkVertexInputBindingDivisorDescriptionKHR divisors[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    VkVertexInputAttributeDescription attributes[32];
    UINT binding_count = 0, divisor_count = 0;
    for (UINT i = 0; i < D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; i++) {
        if (!(state->slot_mask & (1u << i)))
            continue;
        bindings[binding_count++] = (VkVertexInputBindingDescription){
            i, 0, state->instanced[i] ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
        UINT step = state->step_rate[i];
        if (state->instanced[i] && step != 1 &&
            ((step > 1 && device->has_divisor) || (!step && device->has_zero_divisor)))
            divisors[divisor_count++] = (VkVertexInputBindingDivisorDescriptionKHR){i, step};
    }
    for (UINT i = 0; i < state->attribute_count; i++)
        attributes[i] = (VkVertexInputAttributeDescription){state->attributes[i].location, state->attributes[i].binding,
                                                            state->attributes[i].format, state->attributes[i].offset};
    VkPipelineVertexInputDivisorStateCreateInfoKHR divisor_info = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR};
    divisor_info.vertexBindingDivisorCount = divisor_count;
    divisor_info.pVertexBindingDivisors = divisors;
    VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                   divisor_count ? &divisor_info : nullptr};
    vertex.vertexBindingDescriptionCount = binding_count;
    vertex.pVertexBindingDescriptions = bindings;
    vertex.vertexAttributeDescriptionCount = state->attribute_count;
    vertex.pVertexAttributeDescriptions = attributes;

    static const VkPrimitiveTopology CLASSES[] = {
        [D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        [D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT] = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
        [D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE] = VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
        [D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        [D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH] = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = CLASSES[g->topology <= D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH ? g->topology : 0];
    if (has_hs)
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    VkPipelineTessellationStateCreateInfo tessellation = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};
    tessellation.patchControlPoints = 3;
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};

    const D3D12_RASTERIZER_DESC2 *rs = &g->rasterizer;
    static const VkCullModeFlags CULL[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT,
                                           VK_CULL_MODE_BACK_BIT};
    VkPipelineRasterizationDepthClipStateCreateInfoEXT clip = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT};
    clip.depthClipEnable = rs->DepthClipEnable;
    VkPipelineRasterizationStateStreamCreateInfoEXT stream = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT};
    UINT rasterized = state->stream_output ? state->rasterized_stream : 0;
    stream.rasterizationStream = rasterized < 4 ? rasterized : 0;
    VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    /* Direct3D always clamps depth to the viewport; turning clipping off leaves only the clamp. */
    if (device->has_depth_clip) {
        raster.depthClampEnable = TRUE;
        clip.pNext = raster.pNext;
        raster.pNext = &clip;
    } else {
        raster.depthClampEnable = !rs->DepthClipEnable;
    }
    if (device->has_transform_feedback && state->stream_output) {
        stream.pNext = (void *)raster.pNext;
        raster.pNext = &stream;
    }
    VkPipelineRasterizationConservativeStateCreateInfoEXT conservative = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT};
    if (rs->ConservativeRaster && device->conservative_tier) {
        conservative.conservativeRasterizationMode = VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT;
        conservative.pNext = raster.pNext;
        raster.pNext = &conservative;
    }
    raster.rasterizerDiscardEnable = state->stream_output && rasterized == D3D12_SO_NO_RASTERIZED_STREAM;
    raster.polygonMode = rs->FillMode == D3D12_FILL_MODE_WIREFRAME ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    raster.cullMode = CULL[rs->CullMode & 3];
    raster.frontFace = rs->FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    UINT samples = state->samples;
    if (!state->rt_count && g->dsv == DXGI_FORMAT_UNKNOWN && rs->ForcedSampleCount)
        samples = rs->ForcedSampleCount;
    multisample.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkSampleMask mask = g->sample_mask;
    multisample.pSampleMask = &mask;
    multisample.alphaToCoverageEnable = g->blend.AlphaToCoverageEnable;

    const D3D12_DEPTH_STENCIL_DESC2 *ds = &g->depth_stencil;
    VkPipelineDepthStencilStateCreateInfo depth = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthCompareOp = compare_op(ds->DepthFunc);
    depth.depthBoundsTestEnable = state->depth_bounds;
    depth.front = stencil_state(&ds->FrontFace);
    depth.back = stencil_state(&ds->BackFace);
    depth.maxDepthBounds = 1.0f;

    VkPipelineColorBlendAttachmentState blends[8];
    for (UINT i = 0; i < state->rt_count; i++) {
        const D3D12_RENDER_TARGET_BLEND_DESC *t = &g->blend.RenderTarget[g->blend.IndependentBlendEnable ? i : 0];
        blends[i] = (VkPipelineColorBlendAttachmentState){
            t->BlendEnable,
            blend_factor(t->SrcBlend, FALSE),
            blend_factor(t->DestBlend, FALSE),
            t->BlendOp ? (VkBlendOp)(t->BlendOp - 1) : VK_BLEND_OP_ADD,
            blend_factor(t->SrcBlendAlpha, TRUE),
            blend_factor(t->DestBlendAlpha, TRUE),
            t->BlendOpAlpha ? (VkBlendOp)(t->BlendOpAlpha - 1) : VK_BLEND_OP_ADD,
            t->RenderTargetWriteMask & 0xF};
    }
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = state->rt_count;
    blend.pAttachments = blends;
    if (g->blend.RenderTarget[0].LogicOpEnable && device->has_logic_op) {
        static const VkLogicOp LOGIC[] = {
            VK_LOGIC_OP_CLEAR,       VK_LOGIC_OP_SET,          VK_LOGIC_OP_COPY,       VK_LOGIC_OP_COPY_INVERTED,
            VK_LOGIC_OP_NO_OP,       VK_LOGIC_OP_INVERT,       VK_LOGIC_OP_AND,        VK_LOGIC_OP_NAND,
            VK_LOGIC_OP_OR,          VK_LOGIC_OP_NOR,          VK_LOGIC_OP_XOR,        VK_LOGIC_OP_EQUIVALENT,
            VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_OR_INVERTED};
        blend.logicOpEnable = TRUE;
        blend.logicOp = LOGIC[g->blend.RenderTarget[0].LogicOp & 15];
    }

    VkDynamicState dynamic[24];
    UINT dyn_count = 0;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_CULL_MODE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_FRONT_FACE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BIAS;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_OP;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
    dynamic[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
    if (device->has_depth_bounds) {
        dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE;
        dynamic[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    }
    /* mesh pipelines have no vertex input: no topology, restart, strides or patches. */
    if (!state->mesh) {
        dynamic[dyn_count++] = VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY;
        dynamic[dyn_count++] = VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE;
        if (binding_count)
          dynamic[dyn_count++] = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
        if (device->has_patch_points)
            dynamic[dyn_count++] = VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT;
    }
    if (device->vrs_tier)
        dynamic[dyn_count++] = VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;
    VkPipelineDynamicStateCreateInfo dynamic_info = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic_info.dynamicStateCount = dyn_count;
    dynamic_info.pDynamicStates = dynamic;

    VkFormat colors[8];
    for (UINT i = 0; i < state->rt_count; i++)
        colors[i] = D3dGetFormat(g->rtv.RTFormats[i])->vk;
    VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = state->rt_count;
    rendering.pColorAttachmentFormats = colors;
    if (g->dsv != DXGI_FORMAT_UNKNOWN) {
        const D3dFormat *f = D3dGetFormat(g->dsv);
        VkFormat format = f->depth ? f->depth : f->vk;
        if (format != VK_FORMAT_S8_UINT)
            rendering.depthAttachmentFormat = format;
        if (format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_S8_UINT)
            rendering.stencilAttachmentFormat = format;
    }
    state->depth_format = rendering.depthAttachmentFormat;
    state->stencil_format = rendering.stencilAttachmentFormat;

    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    info.flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    if (device->vrs_tier >= D3D12_VARIABLE_SHADING_RATE_TIER_2)
        info.flags |= VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    info.stageCount = host_stages ? 0 : stage_count;
    info.pStages = host_stages ? nullptr : stages;
    info.pVertexInputState = state->mesh ? nullptr : &vertex;
    info.pInputAssemblyState = state->mesh ? nullptr : &assembly;
    info.pTessellationState = has_hs ? &tessellation : nullptr;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic_info;
    info.layout = state->root->layout;
    VkResult vr = host_stages
                      ? device->vk.vkMxCreateD12GraphicsPipeline(device->vk.device, device->pipeline_cache, &info,
                                                                 host_stage_count, host_stages, &state->pipeline)
                      : device->vk.vkCreateGraphicsPipelines(device->vk.device, device->pipeline_cache, 1, &info,
                                                             nullptr, &state->pipeline);
    if (vr != VK_SUCCESS) {
        D12Log("d3d12: graphics pipeline creation failed with Vulkan error %d",
               vr);
        return E_INVALIDARG;
    }
    return S_OK;
}

/*
 * mesh stages link by semantic: the pixel shader reads where the mesh shader writes, and learns which inputs come
 * per primitive.
 */
static HRESULT link_mesh(const GraphicsDesc *g, DxbcSignature *ps_inputs, DxbcSignature *primitives)
{
    const D3D12_SHADER_BYTECODE *ms = &g->shaders[D12_MS], *ps = &g->shaders[D12_PS];
    if (ps->pShaderBytecode && dxbc_parse_io(ps->pShaderBytecode, ps->BytecodeLength, 0, ps_inputs, &g_d12_allocator))
        return E_INVALIDARG;
    dxbc_parse_signature(ms->pShaderBytecode, ms->BytecodeLength, DXBC_FOURCC('P', 'S', 'G', '1'), primitives,
                         &g_d12_allocator);
    return S_OK;
}

static HRESULT create_graphics(D12Device *device, const GraphicsDesc *g, D12PipelineState **out)
{
    BOOL mesh = g->shaders[D12_MS].pShaderBytecode != nullptr;
    if (mesh ? !device->has_mesh || g->shaders[D12_VS].pShaderBytecode || g->shaders[D12_HS].pShaderBytecode ||
                   g->shaders[D12_DS].pShaderBytecode || g->shaders[D12_GS].pShaderBytecode
             : !g->shaders[D12_VS].pShaderBytecode || g->shaders[D12_AS].pShaderBytecode)
        return E_INVALIDARG;
    if ((g->shaders[D12_HS].pShaderBytecode || g->shaders[D12_DS].pShaderBytecode) && !device->has_tessellation)
        return E_INVALIDARG;
    D12PipelineState *state = new_pipeline(device);
    if (!state)
        return E_OUTOFMEMORY;
    state->mesh = mesh;
    const D3D12_SHADER_BYTECODE *codes[D12_STAGES];
    for (UINT i = 0; i < D12_STAGES; i++)
        codes[i] = &g->shaders[i];
    HRESULT hr = pick_root(device, state, g->root, codes, D12_STAGES);
    state->blend = g->blend;
    state->sample_mask = g->sample_mask;
    state->rasterizer = g->rasterizer;
    state->depth_stencil = g->depth_stencil;
    state->strip_cut = g->strip_cut;
    state->topology_type = g->topology;
    state->rt_count = D12_MIN(g->rtv.NumRenderTargets, 8u);
    /* Dual-source blending allows only one color attachment. */
    if (dual_source(&g->blend.RenderTarget[0]))
        state->rt_count = D12_MIN(state->rt_count, 1u);
    memcpy(state->rtv_formats, g->rtv.RTFormats, sizeof(state->rtv_formats));
    state->dsv_format = g->dsv;
    state->samples = g->sample.Count ? g->sample.Count : 1;
    state->depth_bounds = g->depth_stencil.DepthBoundsTestEnable && device->has_depth_bounds;
    if (SUCCEEDED(hr) && !mesh)
        hr = input_layout(device, state, &g->input, &g->shaders[D12_VS]);
    DxbcSignature ps_inputs = {}, primitives = {};
    if (SUCCEEDED(hr) && mesh)
        hr = link_mesh(g, &ps_inputs, &primitives);

    /* stream output comes from the geometry shader, or from a passthrough of the last stage before it. */
    DxbcStreamOutput *so = nullptr;
    UINT strides[4] = {};
    BOOL with_so = g->so.NumEntries && g->so.pSODeclaration;
    if (with_so && mesh)
        hr = E_INVALIDARG;
    if (SUCCEEDED(hr) && with_so) {
        if (!device->has_transform_feedback || !(so = stream_output(&g->so)))
            hr = E_INVALIDARG;
        for (UINT i = 0; i < D12_MIN(g->so.NumStrides, 4u) && g->so.pBufferStrides; i++)
            strides[i] = g->so.pBufferStrides[i];
        state->stream_output = TRUE;
        memcpy(state->so_strides, strides, sizeof(strides));
        state->rasterized_stream = g->so.RasterizedStream;
    }
    BOOL offload = SUCCEEDED(hr) && !mesh && !with_so && device->vk.vkMxCreateD12GraphicsPipeline &&
                   device->has_maintenance5;
    if (offload) {
        UINT present_count = 0;
        for (UINT stage = 0; stage < D12_STAGES; stage++) {
            if (!g->shaders[stage].pShaderBytecode || stage == D12_CS)
                continue;
            present_count++;
            if (!stage_can_offload(&g->shaders[stage], (D12Stage)stage)) {
                offload = FALSE;
                break;
            }
        }
        if (!present_count)
            offload = FALSE;
    }

    D12Shader shaders[D12_STAGES] = {};
    if (offload) {
        MvkD12Stage host_stages[D12_STAGES];
        DxbcRootBinding stack_bindings[D12_STAGES][64];
        DxbcRootBinding *heap_bindings[D12_STAGES] = {};
        UINT host_count = 0;
        for (UINT stage = 0; stage < D12_STAGES && SUCCEEDED(hr); stage++) {
            if (!g->shaders[stage].pShaderBytecode || stage == D12_CS)
                continue;
            BOOL ds_blend = stage == D12_PS && dual_source(&g->blend.RenderTarget[0]);
            hr = fill_host_stage(device, state, (D12Stage)stage, &g->shaders[stage], state->samples, ds_blend, TRUE,
                                 stack_bindings[stage], RTL_NUMBER_OF(stack_bindings[stage]), &heap_bindings[stage],
                                 &host_stages[host_count]);
            if (SUCCEEDED(hr))
                host_count++;
        }
        if (SUCCEEDED(hr)) {
            hr = build_graphics(device, state, g, shaders, host_stages, host_count);
            if (SUCCEEDED(hr)) {
                for (UINT i = 0; i < host_count; i++)
                    if (host_stages[i].dxil_size)
                        sent_stage_add(device, host_stages[i].h0, host_stages[i].h1);
            }
        }
        for (UINT stage = 0; stage < D12_STAGES; stage++)
            if (heap_bindings[stage])
                HeapFree(GetProcessHeap(), 0, heap_bindings[stage]);
        HeapFree(GetProcessHeap(), 0, so);
        g_d12_allocator.free(nullptr, ps_inputs.elements);
        g_d12_allocator.free(nullptr, primitives.elements);
        return finish(device, state, hr, out);
    }

    for (UINT stage = 0; stage < D12_STAGES && SUCCEEDED(hr); stage++) {
        if (!g->shaders[stage].pShaderBytecode || stage == D12_CS)
            continue;
        DxbcCompileOptions options = {};
        options.sample_count = state->samples;
        options.dual_source = stage == D12_PS && dual_source(&g->blend.RenderTarget[0]);
        if (mesh) {
            options.linked_inputs = &ps_inputs;
            options.per_primitive = &primitives;
        }
        if (with_so && stage == D12_GS) {
            options.so = so;
            options.so_count = g->so.NumEntries;
            options.so_strides = strides;
            options.so_stride_count = 4;
            options.rasterized_stream = g->so.RasterizedStream;
        }
        hr = compile_stage(device, state, (D12Stage)stage, &g->shaders[stage], &options, &shaders[stage]);
    }
    if (SUCCEEDED(hr) && with_so && !g->shaders[D12_GS].pShaderBytecode) {
        const D3D12_SHADER_BYTECODE *last = g->shaders[D12_DS].pShaderBytecode ? &g->shaders[D12_DS] : &g->shaders[D12_VS];
        SIZE_T length;
        void *gs = dxbc_passthrough_gs(last->pShaderBytecode, last->BytecodeLength, input_primitive(g->topology),
                                       &g_d12_allocator, &length);
        if (!gs) {
            hr = E_INVALIDARG;
        } else {
            D3D12_SHADER_BYTECODE code = {gs, length};
            DxbcCompileOptions options = {};
            options.so = so;
            options.so_count = g->so.NumEntries;
            options.so_strides = strides;
            options.so_stride_count = 4;
            options.rasterized_stream = g->so.RasterizedStream;
            hr = compile_stage(device, state, D12_GS, &code, &options, &shaders[D12_GS]);
            g_d12_allocator.free(nullptr, gs);
        }
    }
    HeapFree(GetProcessHeap(), 0, so);
    g_d12_allocator.free(nullptr, ps_inputs.elements);
    g_d12_allocator.free(nullptr, primitives.elements);
    if (SUCCEEDED(hr))
        hr = build_graphics(device, state, g, shaders, nullptr, 0);
    for (UINT i = 0; i < D12_STAGES; i++)
        release_shader(device, &shaders[i]);
    return finish(device, state, hr, out);
}

HRESULT D12CreateGraphicsPipeline(D12Device *device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc,
                                  D12PipelineState **out)
{
    GraphicsDesc g;
    default_graphics(&g);
    g.root = desc->pRootSignature;
    g.shaders[D12_VS] = desc->VS;
    g.shaders[D12_HS] = desc->HS;
    g.shaders[D12_DS] = desc->DS;
    g.shaders[D12_GS] = desc->GS;
    g.shaders[D12_PS] = desc->PS;
    g.so = desc->StreamOutput;
    g.blend = desc->BlendState;
    g.sample_mask = desc->SampleMask;
    rasterizer_from(&g.rasterizer, &desc->RasterizerState);
    depth_stencil_from(&g.depth_stencil, &desc->DepthStencilState, FALSE);
    g.input = desc->InputLayout;
    g.strip_cut = desc->IBStripCutValue;
    g.topology = desc->PrimitiveTopologyType;
    g.rtv.NumRenderTargets = desc->NumRenderTargets;
    memcpy(g.rtv.RTFormats, desc->RTVFormats, sizeof(g.rtv.RTFormats));
    g.dsv = desc->DSVFormat;
    g.sample = desc->SampleDesc;
    g.flags = desc->Flags;
    return create_graphics(device, &g, out);
}

/* ------------------------------------------------------------------ pipeline state streams */

/* each subobject is a type then its structure at the structure's alignment, padded to pointer size. */
#define SUBOBJECT(type) {sizeof(type), alignof(type)}
static const struct {
    UINT size, align;
} g_subobjects[] = {
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE] = SUBOBJECT(ID3D12RootSignature *),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT] = SUBOBJECT(D3D12_STREAM_OUTPUT_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND] = SUBOBJECT(D3D12_BLEND_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK] = SUBOBJECT(UINT),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER] = SUBOBJECT(D3D12_RASTERIZER_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL] = SUBOBJECT(D3D12_DEPTH_STENCIL_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT] = SUBOBJECT(D3D12_INPUT_LAYOUT_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE] = SUBOBJECT(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY] = SUBOBJECT(D3D12_PRIMITIVE_TOPOLOGY_TYPE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS] = SUBOBJECT(D3D12_RT_FORMAT_ARRAY),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT] = SUBOBJECT(DXGI_FORMAT),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC] = SUBOBJECT(DXGI_SAMPLE_DESC),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK] = SUBOBJECT(UINT),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO] = SUBOBJECT(D3D12_CACHED_PIPELINE_STATE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS] = SUBOBJECT(D3D12_PIPELINE_STATE_FLAGS),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1] = SUBOBJECT(D3D12_DEPTH_STENCIL_DESC1),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING] = SUBOBJECT(D3D12_VIEW_INSTANCING_DESC),
    [23] = {0, 0},
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS] = SUBOBJECT(D3D12_SHADER_BYTECODE),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2] = SUBOBJECT(D3D12_DEPTH_STENCIL_DESC2),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1] = SUBOBJECT(D3D12_RASTERIZER_DESC1),
    [D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2] = SUBOBJECT(D3D12_RASTERIZER_DESC2),
};

HRESULT D12CreatePipelineFromStream(D12Device *device, const D3D12_PIPELINE_STATE_STREAM_DESC *desc,
                                    D12PipelineState **out)
{
    GraphicsDesc g;
    default_graphics(&g);
    D3D12_SHADER_BYTECODE cs = {};
    const BYTE *p = desc->pPipelineStateSubobjectStream, *end = p + desc->SizeInBytes;
    UINT seen = 0;
    while (p + sizeof(UINT) <= end) {
        UINT type;
        memcpy(&type, p, sizeof(type));
        if (type >= RTL_NUMBER_OF(g_subobjects) || !g_subobjects[type].size || (seen & (1u << type)))
            return E_INVALIDARG;
        seen |= 1u << type;
        const BYTE *data = p + D12_ALIGN(sizeof(UINT), g_subobjects[type].align);
        if (data + g_subobjects[type].size > end)
            return E_INVALIDARG;
        switch (type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
            memcpy(&g.root, data, sizeof(g.root));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
            memcpy(&g.shaders[D12_VS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
            memcpy(&g.shaders[D12_PS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
            memcpy(&g.shaders[D12_DS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
            memcpy(&g.shaders[D12_HS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
            memcpy(&g.shaders[D12_GS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
            memcpy(&cs, data, sizeof(cs));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
            memcpy(&g.so, data, sizeof(g.so));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
            memcpy(&g.blend, data, sizeof(g.blend));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
            memcpy(&g.sample_mask, data, sizeof(UINT));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: {
            D3D12_RASTERIZER_DESC r;
            memcpy(&r, data, sizeof(r));
            rasterizer_from(&g.rasterizer, &r);
            break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1: {
            D3D12_RASTERIZER_DESC1 r;
            memcpy(&r, data, sizeof(r));
            D3D12_RASTERIZER_DESC r0;
            memcpy(&r0, &r, sizeof(r0));
            rasterizer_from(&g.rasterizer, &r0);
            g.rasterizer.DepthBias = r.DepthBias;
            break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:
            memcpy(&g.rasterizer, data, sizeof(g.rasterizer));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: {
            D3D12_DEPTH_STENCIL_DESC d;
            memcpy(&d, data, sizeof(d));
            depth_stencil_from(&g.depth_stencil, &d, FALSE);
            break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: {
            D3D12_DEPTH_STENCIL_DESC1 d;
            memcpy(&d, data, sizeof(d));
            depth_stencil_from(&g.depth_stencil, (const D3D12_DEPTH_STENCIL_DESC *)&d, d.DepthBoundsTestEnable);
            break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:
            memcpy(&g.depth_stencil, data, sizeof(g.depth_stencil));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
            memcpy(&g.input, data, sizeof(g.input));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
            memcpy(&g.strip_cut, data, sizeof(UINT));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
            memcpy(&g.topology, data, sizeof(UINT));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
            memcpy(&g.rtv, data, sizeof(g.rtv));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
            memcpy(&g.dsv, data, sizeof(UINT));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
            memcpy(&g.sample, data, sizeof(g.sample));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
            memcpy(&g.flags, data, sizeof(UINT));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
            memcpy(&g.shaders[D12_AS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
            memcpy(&g.shaders[D12_MS], data, sizeof(D3D12_SHADER_BYTECODE));
            break;
        default:
            break;
        }
        p = data + g_subobjects[type].size;
        p = (const BYTE *)desc->pPipelineStateSubobjectStream +
            D12_ALIGN(p - (const BYTE *)desc->pPipelineStateSubobjectStream, sizeof(void *));
    }
    if (cs.pShaderBytecode) {
        if (g.shaders[D12_VS].pShaderBytecode || g.shaders[D12_MS].pShaderBytecode)
            return E_INVALIDARG;
        D3D12_COMPUTE_PIPELINE_STATE_DESC compute = {g.root, cs};
        return D12CreateComputePipeline(device, &compute, out);
    }
    return create_graphics(device, &g, out);
}
