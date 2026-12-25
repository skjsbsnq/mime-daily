/*
 * U3 D3D12 regression: command-list copy with resource barriers, deferred
 * queue submit batching plus fence/event completion, and typed buffer
 * descriptor cache creation/removal (hash table growth and deletion).
 */
#include "batch28-check.h"
#include <mime/win32/d3d12.h>
#include "u3-clear-cases.h"

int _fltused;

static void out(const char *text)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &written, nullptr);
}

static void require(BOOL ok, const char *what, HRESULT hr)
{
    if (!ok) {
        char code[] = " hr=00000000\r\n";
        for (UINT i = 0; i < 8; ++i)
            code[4 + i] = "0123456789abcdef"[((ULONG)hr >> (28 - 4 * i)) & 15];
        out("FAIL ");
        out(what);
        out(code);
        ExitProcess(1);
    }
}

#define CREATE(call, obj) do { HRESULT hr_ = (call); require(SUCCEEDED(hr_) && (obj), #obj, hr_); } while (0)

static ID3D12Resource *make_buffer(ID3D12Device *device, D3D12_HEAP_TYPE type, UINT64 size,
                                   D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_HEAP_PROPERTIES heap = {.Type = type};
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                .Alignment = 0,
                                .Width = size,
                                .Height = 1,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .Format = DXGI_FORMAT_UNKNOWN,
                                .SampleDesc = {.Count = 1, .Quality = 0},
                                .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                .Flags = flags};
    ID3D12Resource *res = nullptr;
    CREATE(device->lpVtbl->CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                   &IID_ID3D12Resource, (void **)&res), res);
    return res;
}

static void wait_fence(ID3D12Fence *fence, UINT64 value, HANDLE event)
{
    if (fence->lpVtbl->GetCompletedValue(fence) < value) {
        HRESULT hr = fence->lpVtbl->SetEventOnCompletion(fence, value, event);
        require(SUCCEEDED(hr), "SetEventOnCompletion", hr);
        DWORD r = WaitForSingleObject(event, 10000);
        require(r == WAIT_OBJECT_0, "WaitForSingleObject", E_FAIL);
    }
}

static void clear_buffer(const struct ClearFormat *f, ID3D12Device *device, ID3D12CommandQueue *queue,
                         ID3D12CommandAllocator *alloc, ID3D12GraphicsCommandList *list, ID3D12Fence *fence,
                         HANDLE event)
{
    UINT bytes = clear_count * f->words * 4;
    BOOL raw = f->format == DXGI_FORMAT_R32_TYPELESS;
    BOOL structured = f->format == DXGI_FORMAT_UNKNOWN;
    BOOL unorm = f->format == DXGI_FORMAT_R16G16B16A16_UNORM;
    ID3D12Resource *buf = make_buffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource *read = make_buffer(device, D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_FLAG_NONE);
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 1};
    ID3D12DescriptorHeap *cpu_heap = nullptr, *gpu_heap = nullptr;
    CREATE(device->lpVtbl->CreateDescriptorHeap(device, &hd, &IID_ID3D12DescriptorHeap, (void **)&cpu_heap), cpu_heap);
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CREATE(device->lpVtbl->CreateDescriptorHeap(device, &hd, &IID_ID3D12DescriptorHeap, (void **)&gpu_heap), gpu_heap);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu, dest;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    cpu_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(cpu_heap, &cpu);
    gpu_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(gpu_heap, &dest);
    gpu_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(gpu_heap, &gpu);
    UINT64 serial = fence->lpVtbl->GetCompletedValue(fence);
    UINT passes = unorm ? 1 + ARRAYSIZE(clear_floats) : ARRAYSIZE(clear_colors);
    for (UINT i = 0; i < passes; i++) {
        UINT first = i ? clear_guard : 0;
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {
            .Format = f->format,
            .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
            .Buffer = {.FirstElement = first, .NumElements = clear_count - 2 * first,
                       .Flags = raw ? D3D12_BUFFER_UAV_FLAG_RAW : 0}};
        ud.Buffer.StructureByteStride = structured ? 16 : 0;
        device->lpVtbl->CreateUnorderedAccessView(device, buf, nullptr, &ud, cpu);
        device->lpVtbl->CopyDescriptorsSimple(device, 1, dest, cpu, hd.Type);
        CREATE(alloc->lpVtbl->Reset(alloc), alloc);
        CREATE(list->lpVtbl->Reset(list, alloc, nullptr), list);
        list->lpVtbl->SetDescriptorHeaps(list, 1, &gpu_heap);
        if (unorm && i)
            list->lpVtbl->ClearUnorderedAccessViewFloat(list, gpu, cpu, buf, clear_floats[i - 1], 0, nullptr);
        else
            list->lpVtbl->ClearUnorderedAccessViewUint(list, gpu, cpu, buf, clear_colors[i], 0, nullptr);
        D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = buf, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                   .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                   .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
        list->lpVtbl->ResourceBarrier(list, 1, &b);
        list->lpVtbl->CopyBufferRegion(list, read, 0, buf, 0, bytes);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        list->lpVtbl->ResourceBarrier(list, 1, &b);
        CREATE(list->lpVtbl->Close(list), list);
        ID3D12CommandList *lists[] = {(ID3D12CommandList *)list};
        queue->lpVtbl->ExecuteCommandLists(queue, 1, lists);
        HRESULT hr = queue->lpVtbl->Signal(queue, fence, ++serial);
        require(SUCCEEDED(hr), "typed clear Signal", hr);
        wait_fence(fence, serial, event);
        void *data = nullptr;
        hr = read->lpVtbl->Map(read, 0, nullptr, &data);
        require(SUCCEEDED(hr) && data, "map typed clear", hr);
        for (UINT j = 0; j < bytes / 4; j++)
            require(((const UINT *)data)[j] == expected_clear(f, i, j), "typed clear data", E_FAIL);
        read->lpVtbl->Unmap(read, 0, nullptr);
    }
    gpu_heap->lpVtbl->Release(gpu_heap);
    cpu_heap->lpVtbl->Release(cpu_heap);
    read->lpVtbl->Release(read);
    buf->lpVtbl->Release(buf);
}

static void test_copy_queue(void)
{
    ID3D12Device *device = nullptr;
    CREATE(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device), device);
    D3D12_COMMAND_QUEUE_DESC qd = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    ID3D12CommandQueue *queue = nullptr;
    CREATE(device->lpVtbl->CreateCommandQueue(device, &qd, &IID_ID3D12CommandQueue, (void **)&queue), queue);
    ID3D12CommandAllocator *alloc = nullptr;
    CREATE(device->lpVtbl->CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  &IID_ID3D12CommandAllocator, (void **)&alloc), alloc);
    ID3D12GraphicsCommandList *list = nullptr;
    CREATE(device->lpVtbl->CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr,
                                             &IID_ID3D12GraphicsCommandList, (void **)&list), list);
    ID3D12Fence *fence = nullptr;
    CREATE(device->lpVtbl->CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence), fence);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(event != nullptr, "CreateEventW", E_FAIL);

    enum { size = 256, words = size / 4 };
    ID3D12Resource *upload = make_buffer(device, D3D12_HEAP_TYPE_UPLOAD, size, D3D12_RESOURCE_STATE_GENERIC_READ,
                                         D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource *middle = make_buffer(device, D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_STATE_COMMON,
                                         D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource *readback = make_buffer(device, D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_STATE_COPY_DEST,
                                           D3D12_RESOURCE_FLAG_NONE);

    for (UINT iter = 0; iter < 24; ++iter) {
        if (iter) {
            CREATE(alloc->lpVtbl->Reset(alloc), alloc);
            CREATE(list->lpVtbl->Reset(list, alloc, nullptr), list);
        }
        void *mapped = nullptr;
        HRESULT hr = upload->lpVtbl->Map(upload, 0, nullptr, &mapped);
        require(SUCCEEDED(hr) && mapped, "map upload", hr);
        UINT *w = (UINT *)mapped;
        for (UINT i = 0; i < words; ++i)
            w[i] = (iter << 24) ^ (i * 0x01010101u + 0x5a5a5a5au);
        upload->lpVtbl->Unmap(upload, 0, nullptr);

        D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
                                    .Transition = {.pResource = middle,
                                                   .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                   .StateBefore = D3D12_RESOURCE_STATE_COMMON,
                                                   .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
        list->lpVtbl->ResourceBarrier(list, 1, &b);
        list->lpVtbl->CopyBufferRegion(list, middle, 0, upload, 0, size);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->lpVtbl->ResourceBarrier(list, 1, &b);
        list->lpVtbl->CopyBufferRegion(list, readback, 0, middle, 0, size);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
        list->lpVtbl->ResourceBarrier(list, 1, &b);
        CREATE(list->lpVtbl->Close(list), list);

        ID3D12CommandList *lists[1] = {(ID3D12CommandList *)list};
        queue->lpVtbl->ExecuteCommandLists(queue, 1, lists);
        /* A separate Signal lets the queue batch the pending worker send. */
        hr = queue->lpVtbl->Signal(queue, fence, iter + 1);
        require(SUCCEEDED(hr), "queue Signal", hr);
        wait_fence(fence, iter + 1, event);

        D3D12_RANGE range = {0, size};
        mapped = nullptr;
        hr = readback->lpVtbl->Map(readback, 0, &range, &mapped);
        require(SUCCEEDED(hr) && mapped, "map readback", hr);
        const UINT *r = (const UINT *)mapped;
        for (UINT i = 0; i < words; ++i) {
            UINT expect = (iter << 24) ^ (i * 0x01010101u + 0x5a5a5a5au);
            require(r[i] == expect, "copy back data", E_FAIL);
        }
        readback->lpVtbl->Unmap(readback, 0, nullptr);
    }

    for (UINT i = 0; i < ARRAYSIZE(clear_formats); i++)
        clear_buffer(&clear_formats[i], device, queue, alloc, list, fence, event);
    upload->lpVtbl->Release(upload);
    middle->lpVtbl->Release(middle);
    readback->lpVtbl->Release(readback);
    CloseHandle(event);
    fence->lpVtbl->Release(fence);
    list->lpVtbl->Release(list);
    alloc->lpVtbl->Release(alloc);
    queue->lpVtbl->Release(queue);
    device->lpVtbl->Release(device);
}

static void test_typed_descriptor_cache(void)
{
    ID3D12Device *device = nullptr;
    CREATE(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device), device);
    enum { resources = 160, views_per = 4, descriptors = resources * views_per };
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                     .NumDescriptors = descriptors,
                                     .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE};
    ID3D12DescriptorHeap *heap = nullptr;
    CREATE(device->lpVtbl->CreateDescriptorHeap(device, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap), heap);
    UINT inc = device->lpVtbl->GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE base = {0};
    heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &base);

    static const DXGI_FORMAT formats[2] = {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R16G16_UINT};
    ID3D12Resource *res[resources];
    for (UINT i = 0; i < resources; ++i) {
        res[i] = make_buffer(device, D3D12_HEAP_TYPE_DEFAULT, 1024, D3D12_RESOURCE_STATE_COMMON,
                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        for (UINT f = 0; f < 2; ++f) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sd = {.Format = formats[f],
                                                  .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                                  .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
            sd.Buffer.FirstElement = 0;
            sd.Buffer.NumElements = 256;
            sd.Buffer.StructureByteStride = 0;
            sd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
            D3D12_CPU_DESCRIPTOR_HANDLE h = base;
            h.ptr += (i * views_per + 2 * f) * inc;
            device->lpVtbl->CreateShaderResourceView(device, res[i], &sd, h);

            D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {.Format = formats[f],
                                                   .ViewDimension = D3D12_UAV_DIMENSION_BUFFER};
            ud.Buffer.FirstElement = 0;
            ud.Buffer.NumElements = 256;
            ud.Buffer.StructureByteStride = 0;
            ud.Buffer.CounterOffsetInBytes = 0;
            ud.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
            h.ptr += inc;
            device->lpVtbl->CreateUnorderedAccessView(device, res[i], nullptr, &ud, h);
        }
    }

    /* Release in a non-sequential order and recreate to exercise hash-table erase/insert. */
    for (UINT i = 0; i < resources; i += 2)
        res[i]->lpVtbl->Release(res[i]);
    for (UINT i = 0; i < 16; ++i) {
        ID3D12Resource *r = make_buffer(device, D3D12_HEAP_TYPE_DEFAULT, 1024, D3D12_RESOURCE_STATE_COMMON,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        D3D12_SHADER_RESOURCE_VIEW_DESC sd = {.Format = DXGI_FORMAT_R32_UINT,
                                              .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                              .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
        sd.Buffer.NumElements = 256;
        D3D12_CPU_DESCRIPTOR_HANDLE h = base;
        h.ptr += (i * views_per) * inc;
        device->lpVtbl->CreateShaderResourceView(device, r, &sd, h);
        r->lpVtbl->Release(r);
    }
    for (UINT i = 1; i < resources; i += 2)
        res[i]->lpVtbl->Release(res[i]);

    heap->lpVtbl->Release(heap);
    device->lpVtbl->Release(device);
}

void mainCRTStartup(void)
{
    test_copy_queue();
    out("PASS u3-d3d12 copy/barrier/fence/queue batching\r\n");
    test_typed_descriptor_cache();
    out("PASS u3-d3d12 typed descriptor cache growth/erase\r\n");
    out("REGRESSION PASS u3-d3d12-contract\r\n");
    ExitProcess(0);
}
