#include <cuda.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

#define CHECK(call) do { \
    CUresult _r = (call); \
    if (_r != CUDA_SUCCESS) { \
        const char *_s = NULL; \
        cuGetErrorString(_r, &_s); \
        fprintf(stderr, "%s failed: %d %s\n", #call, (int)_r, _s ? _s : "?"); \
        return 1; \
    } \
} while (0)

static void CUDA_CB host_function(void *user_data)
{
    atomic_store((atomic_int *)user_data, 1);
}

static void CUDA_CB stream_callback(CUstream stream, CUresult status,
                                    void *user_data)
{
    (void)stream;
    atomic_store((atomic_int *)user_data, (int)status + 1);
}

#ifndef COREX_ENTRY_NATIVE_PROBE
static size_t CUDA_CB occupancy_dynamic_shared(int block_size)
{
    return (size_t)block_size;
}
#endif

static void trace_stage(const char *name)
{
    if (getenv("COREX_DRIVER_EXTENDED_TRACE"))
        fprintf(stderr, "DRIVER_EXTENDED_STAGE=%s\n", name);
}

static unsigned char *read_image(const char *path, size_t *size_out)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    unsigned char *image = (unsigned char *)malloc((size_t)size);
    if (!image || fread(image, 1, (size_t)size, file) != (size_t)size) {
        free(image);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size_out = (size_t)size;
    return image;
}

static int check_proc(const char *name, void *expected)
{
    void *actual = NULL;
    CUresult result = cuGetProcAddress(name, &actual, 12000, 0);
    if (result != CUDA_SUCCESS || actual != expected) {
        fprintf(stderr, "cuGetProcAddress(%s) result=%d match=%d\n",
                name, (int)result, actual == expected);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <driver-cubin>\n", argv[0]);
        return 2;
    }

    CHECK(cuInit(0));
    CUdevice device = -1;
    CHECK(cuDeviceGet(&device, 0));
    CUuuid device_uuid = {{0}};
    CUuuid second_uuid = {{0}};
    CHECK(cuDeviceGetUuid(&device_uuid, device));
    CHECK(cuDeviceGetUuid(&second_uuid, device));
    if (memcmp(&device_uuid, &second_uuid, sizeof(device_uuid)) != 0 ||
        memcmp(&device_uuid, &(CUuuid){{0}}, sizeof(device_uuid)) == 0) {
        fprintf(stderr, "device UUID is unstable or empty\n");
        return 1;
    }
    CUdevprop legacy_properties = {0};
    CHECK(cuDeviceGetProperties(&legacy_properties, device));
    int max_threads = 0;
    int warp_size = 0;
    CHECK(cuDeviceGetAttribute(&max_threads,
                               CU_DEVICE_ATTRIBUTE_MAX_THREADS_PER_BLOCK,
                               device));
    CHECK(cuDeviceGetAttribute(&warp_size, CU_DEVICE_ATTRIBUTE_WARP_SIZE,
                               device));
    if (legacy_properties.maxThreadsPerBlock != max_threads ||
        legacy_properties.SIMDWidth != warp_size) {
        fprintf(stderr, "legacy properties disagree with device attributes\n");
        return 1;
    }
    printf("DRIVER_DEVICE_IDENTITY uuid=");
    for (size_t i = 0; i < sizeof(device_uuid.bytes); ++i)
        printf("%02x", (unsigned char)device_uuid.bytes[i]);
    printf(" max_threads=%d warp=%d\n", max_threads, warp_size);
    CUdeviceptr managed_pointer = 0;
    CUresult managed_result = cuMemAllocManaged(
        &managed_pointer, 4096, CU_MEM_ATTACH_GLOBAL);
    if (managed_result != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cuMemAllocManaged returned %d, expected unsupported\n",
                (int)managed_result);
        return 1;
    }
    puts("DRIVER_MANAGED_ALLOCATION=BACKEND_UNSUPPORTED");
    int capability_major = 0, capability_minor = 0;
    CHECK(cuDeviceComputeCapability(&capability_major, &capability_minor, device));
    if (capability_major <= 0 || capability_minor < 0) {
        fprintf(stderr, "compute capability=%d.%d\n",
                capability_major, capability_minor);
        return 1;
    }
    int can_access_peer = -1;
    CHECK(cuDeviceCanAccessPeer(&can_access_peer, device, device));
    if (can_access_peer != 0) {
        fprintf(stderr, "single-device peer access=%d expected=0\n", can_access_peer);
        return 1;
    }
    cuuint64_t graph_mem_reserved = 0;
    CHECK(cuDeviceGetGraphMemAttribute(
        device, CU_GRAPH_MEM_ATTR_RESERVED_MEM_CURRENT, &graph_mem_reserved));
    cuuint64_t zero_graph_mem = 0;
    CHECK(cuDeviceSetGraphMemAttribute(device, CU_GRAPH_MEM_ATTR_USED_MEM_HIGH,
                                       &zero_graph_mem));
    CHECK(cuDeviceGraphMemTrim(device));
    trace_stage("graph-memory");
    char pci_bus_id[32] = {0};
    CHECK(cuDeviceGetPCIBusId(pci_bus_id, (int)sizeof(pci_bus_id), device));
    CUdevice by_pci = -1;
    CHECK(cuDeviceGetByPCIBusId(&by_pci, pci_bus_id));
    if (by_pci != device) {
        fprintf(stderr, "pci roundtrip device=%d returned=%d id=%s\n",
                (int)device, (int)by_pci, pci_bus_id);
        return 1;
    }
    trace_stage("device-pci");

#ifndef COREX_ENTRY_NATIVE_PROBE
    if (!check_proc("cuDeviceGetPCIBusId", (void *)cuDeviceGetPCIBusId) ||
        !check_proc("cuDeviceGetUuid", (void *)cuDeviceGetUuid) ||
        !check_proc("cuDeviceGetProperties", (void *)cuDeviceGetProperties) ||
        !check_proc("cuMemAllocManaged", (void *)cuMemAllocManaged) ||
        !check_proc("cuDeviceComputeCapability", (void *)cuDeviceComputeCapability) ||
        !check_proc("cuCtxCreate_v2", (void *)cuCtxCreate) ||
        !check_proc("cuCtxDestroy_v2", (void *)cuCtxDestroy) ||
        !check_proc("cuCtxPushCurrent_v2", (void *)cuCtxPushCurrent) ||
        !check_proc("cuCtxPopCurrent_v2", (void *)cuCtxPopCurrent) ||
        !check_proc("cuCtxGetApiVersion", (void *)cuCtxGetApiVersion) ||
        !check_proc("cuDeviceTotalMem_v2", (void *)cuDeviceTotalMem) ||
        !check_proc("cuCtxGetCacheConfig", (void *)cuCtxGetCacheConfig) ||
        !check_proc("cuCtxGetDevice", (void *)cuCtxGetDevice) ||
        !check_proc("cuCtxGetFlags", (void *)cuCtxGetFlags) ||
        !check_proc("cuCtxGetLimit", (void *)cuCtxGetLimit) ||
        !check_proc("cuCtxGetSharedMemConfig", (void *)cuCtxGetSharedMemConfig) ||
        !check_proc("cuCtxGetStreamPriorityRange", (void *)cuCtxGetStreamPriorityRange) ||
        !check_proc("cuCtxSetCacheConfig", (void *)cuCtxSetCacheConfig) ||
        !check_proc("cuCtxSetLimit", (void *)cuCtxSetLimit) ||
        !check_proc("cuCtxSetSharedMemConfig", (void *)cuCtxSetSharedMemConfig) ||
        !check_proc("cuDevicePrimaryCtxGetState", (void *)cuDevicePrimaryCtxGetState) ||
        !check_proc("cuDevicePrimaryCtxReset", (void *)cuDevicePrimaryCtxReset) ||
        !check_proc("cuDevicePrimaryCtxSetFlags", (void *)cuDevicePrimaryCtxSetFlags) ||
        !check_proc("cuMemGetAddressRange_v2", (void *)cuMemGetAddressRange_v2) ||
        !check_proc("cuMemAlloc_v2", (void *)cuMemAlloc) ||
        !check_proc("cuMemFree_v2", (void *)cuMemFree) ||
        !check_proc("cuMemGetInfo_v2", (void *)cuMemGetInfo) ||
        !check_proc("cuMemAllocPitch_v2", (void *)cuMemAllocPitch) ||
        !check_proc("cuMemAllocHost_v2", (void *)cuMemAllocHost) ||
        !check_proc("cuMemHostRegister_v2", (void *)cuMemHostRegister) ||
        !check_proc("cuMemHostGetDevicePointer_v2", (void *)cuMemHostGetDevicePointer) ||
        !check_proc("cuMemcpyHtoD_v2", (void *)cuMemcpyHtoD_v2) ||
        !check_proc("cuMemcpyDtoH_v2", (void *)cuMemcpyDtoH_v2) ||
        !check_proc("cuMemcpyDtoD_v2", (void *)cuMemcpyDtoD_v2) ||
        !check_proc("cuMemcpyHtoDAsync_v2", (void *)cuMemcpyHtoDAsync_v2) ||
        !check_proc("cuMemcpyDtoHAsync_v2", (void *)cuMemcpyDtoHAsync_v2) ||
        !check_proc("cuMemcpyDtoDAsync_v2", (void *)cuMemcpyDtoDAsync_v2) ||
        !check_proc("cuMemcpy2D_v2", (void *)cuMemcpy2D_v2) ||
        !check_proc("cuMemcpy2DUnaligned", (void *)cuMemcpy2DUnaligned) ||
        !check_proc("cuMemcpy2DUnaligned_v2", (void *)cuMemcpy2DUnaligned_v2) ||
        !check_proc("cuMemcpy2DAsync_v2", (void *)cuMemcpy2DAsync_v2) ||
        !check_proc("cuMemsetD8", (void *)cuMemsetD8) ||
        !check_proc("cuMemsetD8_v2", (void *)cuMemsetD8_v2) ||
        !check_proc("cuMemsetD8Async", (void *)cuMemsetD8Async) ||
        !check_proc("cuMemsetD8Async_v2", (void *)cuMemsetD8Async) ||
        !check_proc("cuMemsetD8Async_v2_ptsz", (void *)cuMemsetD8Async) ||
        !check_proc("cuMemsetD8_v2_ptds", (void *)cuMemsetD8) ||
        !check_proc("cuStreamGetFlags", (void *)cuStreamGetFlags) ||
        !check_proc("cuStreamGetPriority", (void *)cuStreamGetPriority) ||
        !check_proc("cuStreamCreateWithFlags", (void *)cuStreamCreate) ||
        !check_proc("cuStreamDestroy_v2", (void *)cuStreamDestroy) ||
        !check_proc("cuStreamSynchronize_ptsz", (void *)cuStreamSynchronize) ||
        !check_proc("cuStreamQuery_ptsz", (void *)cuStreamQuery) ||
        !check_proc("cuStreamWaitEvent_ptsz", (void *)cuStreamWaitEvent) ||
        !check_proc("cuEventRecord_ptsz", (void *)cuEventRecord) ||
        !check_proc("cuEventDestroy_v2", (void *)cuEventDestroy) ||
        !check_proc("cuModuleGetGlobal_v2", (void *)cuModuleGetGlobal) ||
        !check_proc("cuLaunchKernel_ptsz", (void *)cuLaunchKernel) ||
        !check_proc("cuLaunchKernelEx", (void *)cuLaunchKernelEx) ||
        !check_proc("cuLaunchCooperativeKernel", (void *)cuLaunchCooperativeKernel) ||
        !check_proc("cuGetProcAddress", (void *)cuGetProcAddress) ||
        !check_proc("cuOccupancyMaxPotentialBlockSize", (void *)cuOccupancyMaxPotentialBlockSize) ||
        !check_proc("cuMemcpy3D", (void *)cuMemcpy3D) ||
        !check_proc("cuMemcpy3D_v2", (void *)cuMemcpy3D_v2) ||
        !check_proc("cuMemcpy3DAsync", (void *)cuMemcpy3DAsync) ||
        !check_proc("cuMemcpy3DAsync_v2", (void *)cuMemcpy3DAsync_v2) ||
        !check_proc("cuMemAllocAsync", (void *)cuMemAllocAsync) ||
        !check_proc("cuGraphCreate", (void *)cuGraphCreate) ||
        !check_proc("cuDeviceCanAccessPeer", (void *)cuDeviceCanAccessPeer) ||
        !check_proc("cuDeviceGraphMemTrim", (void *)cuDeviceGraphMemTrim) ||
        !check_proc("cuDeviceGetGraphMemAttribute", (void *)cuDeviceGetGraphMemAttribute) ||
        !check_proc("cuDeviceSetGraphMemAttribute", (void *)cuDeviceSetGraphMemAttribute) ||
        !check_proc("cuFuncSetAttribute", (void *)cuFuncSetAttribute) ||
        !check_proc("cuFuncSetCacheConfig", (void *)cuFuncSetCacheConfig) ||
        !check_proc("cuFuncSetSharedMemConfig", (void *)cuFuncSetSharedMemConfig) ||
        !check_proc("cuIpcGetMemHandle", (void *)cuIpcGetMemHandle) ||
        !check_proc("cuIpcOpenMemHandle", (void *)cuIpcOpenMemHandle) ||
        !check_proc("cuIpcCloseMemHandle", (void *)cuIpcCloseMemHandle) ||
        !check_proc("cuLibraryLoadData", (void *)cuLibraryLoadData) ||
        !check_proc("cuLibraryLoadFromFile", (void *)cuLibraryLoadFromFile) ||
        !check_proc("cuLibraryUnload", (void *)cuLibraryUnload) ||
        !check_proc("cuLibraryGetKernel", (void *)cuLibraryGetKernel) ||
        !check_proc("cuLibraryGetKernelCount", (void *)cuLibraryGetKernelCount) ||
        !check_proc("cuLibraryEnumerateKernels", (void *)cuLibraryEnumerateKernels) ||
        !check_proc("cuMemcpyAsync", (void *)cuMemcpyAsync) ||
        !check_proc("cuLaunchHostFunc", (void *)cuLaunchHostFunc) ||
        !check_proc("cuStreamAddCallback", (void *)cuStreamAddCallback) ||
        !check_proc("cuStreamCopyAttributes", (void *)cuStreamCopyAttributes) ||
        !check_proc("cuStreamGetAttribute", (void *)cuStreamGetAttribute) ||
        !check_proc("cuStreamSetAttribute", (void *)cuStreamSetAttribute) ||
        !check_proc("cuStreamGetCaptureInfo", (void *)cuStreamGetCaptureInfo) ||
        !check_proc("cuStreamGetCaptureInfo_v2", (void *)cuStreamGetCaptureInfo_v2))
        return 1;
#endif
    void *capture_entry = NULL;
    void *capture_ptsz_entry = NULL;
    CHECK(cuGetProcAddress("cuStreamBeginCapture", &capture_entry, 12000, 0));
    if (!capture_entry ||
        !check_proc("cuStreamBeginCapture_v2", (void *)cuStreamBeginCapture_v2))
        return 1;
    trace_stage("proc-lookup");
#ifdef COREX_ENTRY_NATIVE_PROBE
    if (!check_proc("cuStreamBeginCapture", capture_entry))
        return 1;
    CUresult ptsz_result = cuGetProcAddress("cuStreamBeginCapture_ptsz",
                                            &capture_ptsz_entry, 12000, 0);
    if (ptsz_result != CUDA_SUCCESS && ptsz_result != CUDA_ERROR_NOT_FOUND) {
        fprintf(stderr, "cuGetProcAddress(cuStreamBeginCapture_ptsz) result=%d\n",
                (int)ptsz_result);
        return 1;
    }
#else
    if (capture_entry != (void *)cuStreamBeginCapture)
        return 1;
    CHECK(cuGetProcAddress("cuStreamBeginCapture_ptsz", &capture_ptsz_entry,
                           12000, 0));
    if (!capture_ptsz_entry)
        return 1;
#endif

    CUcontext context = NULL;
    CHECK(cuCtxCreate(&context, 0, device));
    CUcontext current_context = NULL;
    CHECK(cuCtxGetCurrent(&current_context));
    unsigned int context_api_version = 0;
    CHECK(cuCtxGetApiVersion(context, &context_api_version));
    CUdevice context_device = -1;
    CHECK(cuCtxGetDevice(&context_device));
    unsigned int context_flags = ~0u;
    CHECK(cuCtxGetFlags(&context_flags));
    size_t context_limit = 0;
    CUresult context_limit_result = cuCtxGetLimit(&context_limit, CU_LIMIT_STACK_SIZE);
    if (context_limit_result == CUDA_SUCCESS) {
        CHECK(cuCtxSetLimit(CU_LIMIT_STACK_SIZE, context_limit));
    } else if (context_limit_result != CUDA_ERROR_UNSUPPORTED_LIMIT &&
               context_limit_result != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cuCtxGetLimit(stack size) result=%d\n",
                (int)context_limit_result);
        return 1;
    }
    CUfunc_cache context_cache;
    CHECK(cuCtxGetCacheConfig(&context_cache));
    CHECK(cuCtxSetCacheConfig(context_cache));
    CUsharedconfig context_shared_config;
    CHECK(cuCtxGetSharedMemConfig(&context_shared_config));
    CHECK(cuCtxSetSharedMemConfig(context_shared_config));
    int least_priority = 0, greatest_priority = 0;
    CHECK(cuCtxGetStreamPriorityRange(&least_priority, &greatest_priority));
    if (current_context != context || context_device != device || context_flags != 0 ||
        context_api_version == 0) {
        fprintf(stderr, "context queries inconsistent current=%p expected=%p device=%d expected_device=%d flags=%u api=%u priority=%d..%d\n",
                (void *)current_context, (void *)context, (int)context_device,
                (int)device, context_flags, context_api_version,
                least_priority, greatest_priority);
        return 1;
    }
    trace_stage("context-queries");
    size_t image_size = 0;
    unsigned char *image = read_image(argv[1], &image_size);
    if (!image || !image_size)
        return 1;
    CUmodule module = NULL;
    CUfunction function = NULL;
    CHECK(cuModuleLoadData(&module, image));
    CHECK(cuModuleGetFunction(&function, module, "driver_add"));
    CHECK(cuFuncSetAttribute(function,
        CU_FUNC_ATTRIBUTE_MAX_DYNAMIC_SHARED_SIZE_BYTES, 0));
    CHECK(cuFuncSetCacheConfig(function, CU_FUNC_CACHE_PREFER_NONE));
    CHECK(cuFuncSetSharedMemConfig(function, CU_SHARED_MEM_CONFIG_DEFAULT_BANK_SIZE));
    trace_stage("module-function");

    int active_blocks = 0;
    CHECK(cuOccupancyMaxActiveBlocksPerMultiprocessor(
        &active_blocks, function, 128, 0));
    if (active_blocks <= 0) {
        fprintf(stderr, "occupancy active_blocks=%d\n", active_blocks);
        return 1;
    }
    int grid_size = 0, block_size = 0;
    CHECK(cuOccupancyMaxPotentialBlockSize(
        &grid_size, &block_size, function, NULL, 0, 0));
    if (grid_size <= 0 || block_size <= 0) {
        fprintf(stderr, "occupancy potential grid=%d block=%d\n",
                grid_size, block_size);
        return 1;
    }
    trace_stage("occupancy");
    CHECK(cuOccupancyMaxPotentialBlockSizeWithFlags(
        &grid_size, &block_size, function, NULL, 0, 0, 0));
#ifndef COREX_ENTRY_NATIVE_PROBE
    if (cuOccupancyMaxPotentialBlockSizeWithFlags(
            &grid_size, &block_size, function, occupancy_dynamic_shared,
            0, 0, 0) != CUDA_ERROR_NOT_SUPPORTED ||
        cuOccupancyMaxPotentialBlockSizeWithFlags(
            &grid_size, &block_size, function, NULL, 0, 0, 1) !=
            CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "occupancy callback/flags should be unsupported\n");
        return 1;
    }
#endif

    const size_t pitch = 16;
    const size_t height = 4;
    const size_t depth = 2;
    const size_t volume_bytes = pitch * height * depth;
    unsigned char volume[16 * 4 * 2];
    unsigned char volume_out[sizeof(volume)];
    for (size_t i = 0; i < sizeof(volume); ++i)
        volume[i] = (unsigned char)(i + 7);
    memset(volume_out, 0, sizeof(volume_out));
    CUdeviceptr volume_device = 0;
    CHECK(cuMemAlloc(&volume_device, volume_bytes));
    CUDA_MEMCPY3D copy;
    memset(&copy, 0, sizeof(copy));
    copy.srcMemoryType = CU_MEMORYTYPE_HOST;
    copy.srcHost = volume;
    copy.srcPitch = pitch;
    copy.srcHeight = height;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.dstDevice = volume_device;
    copy.dstPitch = pitch;
    copy.dstHeight = height;
    copy.WidthInBytes = pitch;
    copy.Height = height;
    copy.Depth = depth;
    CHECK(cuMemcpy3D(&copy));
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcDevice = volume_device;
    copy.dstMemoryType = CU_MEMORYTYPE_HOST;
    copy.dstHost = volume_out;
    CHECK(cuMemcpy3D_v2(&copy));
    if (memcmp(volume, volume_out, sizeof(volume)) != 0) {
        fprintf(stderr, "memcpy3d roundtrip mismatch\n");
        return 1;
    }
    copy.srcMemoryType = CU_MEMORYTYPE_HOST;
    copy.srcHost = volume;
    copy.srcDevice = 0;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.dstDevice = volume_device;
    copy.dstHost = NULL;
    CHECK(cuMemcpy3DAsync(&copy, NULL));
    CHECK(cuStreamSynchronize(NULL));
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcHost = NULL;
    copy.srcDevice = volume_device;
    copy.dstMemoryType = CU_MEMORYTYPE_HOST;
    copy.dstDevice = 0;
    copy.dstHost = volume_out;
    CHECK(cuMemcpy3DAsync_v2(&copy, NULL));
    CHECK(cuStreamSynchronize(NULL));
    if (memcmp(volume, volume_out, sizeof(volume)) != 0) {
        fprintf(stderr, "async memcpy3d roundtrip mismatch\n");
        return 1;
    }
    trace_stage("memcpy3d");

    CUmemoryPool default_pool = NULL;
    CHECK(cuDeviceGetDefaultMemPool(&default_pool, device));
    CUmemPoolProps pool_props = {0};
    pool_props.allocType = CU_MEM_ALLOCATION_TYPE_PINNED;
    pool_props.handleTypes = CU_MEM_HANDLE_TYPE_NONE;
    pool_props.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
    pool_props.location.id = device;
    CUmemoryPool created_pool = NULL;
    CHECK(cuMemPoolCreate(&created_pool, &pool_props));
    CHECK(cuMemPoolDestroy(created_pool));
    CUmemLocation location = {CU_MEM_LOCATION_TYPE_DEVICE, device};
    CUmemAccess_flags access = CU_MEM_ACCESS_FLAGS_PROT_NONE;
    CHECK(cuMemPoolGetAccess(&access, default_pool, &location));
    if (access != CU_MEM_ACCESS_FLAGS_PROT_READWRITE) {
        fprintf(stderr, "default pool access=%u expected=%u\n",
                (unsigned)access, (unsigned)CU_MEM_ACCESS_FLAGS_PROT_READWRITE);
        return 1;
    }
    trace_stage("pool-access");
    CUstream stream = NULL;
    CHECK(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING));
    unsigned int stream_flags = 0;
    int stream_priority = 0;
    CHECK(cuStreamGetFlags(stream, &stream_flags));
    CHECK(cuStreamGetPriority(stream, &stream_priority));
    int min_priority = least_priority < greatest_priority ? least_priority : greatest_priority;
    int max_priority = least_priority > greatest_priority ? least_priority : greatest_priority;
    if (stream_flags != CU_STREAM_NON_BLOCKING ||
        stream_priority < min_priority || stream_priority > max_priority) {
        fprintf(stderr, "stream query flags=%u priority=%d range=[%d,%d]\n",
                stream_flags, stream_priority, least_priority, greatest_priority);
        return 1;
    }
    trace_stage("stream-queries");
    CUstream attribute_stream = NULL;
    CHECK(cuStreamCreate(&attribute_stream, CU_STREAM_NON_BLOCKING));
    CUstreamAttrValue access_policy = {0};
    access_policy.accessPolicyWindow.hitProp = CU_ACCESS_PROPERTY_NORMAL;
    access_policy.accessPolicyWindow.missProp = CU_ACCESS_PROPERTY_NORMAL;
    CHECK(cuStreamSetAttribute(stream, CU_STREAM_ATTRIBUTE_ACCESS_POLICY_WINDOW,
                               &access_policy));
    CUstreamAttrValue access_policy_readback = {0};
    CHECK(cuStreamGetAttribute(stream, CU_STREAM_ATTRIBUTE_ACCESS_POLICY_WINDOW,
                               &access_policy_readback));
    CHECK(cuStreamCopyAttributes(attribute_stream, stream));
    trace_stage("stream-attributes");
    CUstreamAttrValue sync_policy = {0};
    CUresult sync_policy_result = cuStreamGetAttribute(
        stream, CU_STREAM_ATTRIBUTE_SYNCHRONIZATION_POLICY, &sync_policy);
#ifdef COREX_ENTRY_NATIVE_PROBE
    if (sync_policy_result != CUDA_SUCCESS &&
        sync_policy_result != CUDA_ERROR_NOT_SUPPORTED) {
#else
    if (sync_policy_result != CUDA_ERROR_NOT_SUPPORTED) {
#endif
        fprintf(stderr, "stream synchronization policy result=%d\n",
                (int)sync_policy_result);
        return 1;
    }
    atomic_int host_function_called = 0;
    atomic_int callback_result = 0;
    CHECK(cuLaunchHostFunc(stream, host_function, &host_function_called));
    CHECK(cuStreamAddCallback(stream, stream_callback, &callback_result, 0));
    CHECK(cuStreamSynchronize(stream));
    if (atomic_load(&host_function_called) != 1 ||
        atomic_load(&callback_result) != (int)CUDA_SUCCESS + 1) {
        fprintf(stderr, "callback results host=%d stream=%d\n",
                atomic_load(&host_function_called), atomic_load(&callback_result));
        return 1;
    }
    trace_stage("callbacks");
    CUdeviceptr async_ptr = 0;
    CHECK(cuMemAllocAsync(&async_ptr, 128, stream));
    CHECK(cuMemFreeAsync(async_ptr, stream));
    CHECK(cuMemAllocFromPoolAsync(&async_ptr, 128, default_pool, stream));
    CHECK(cuMemFreeAsync(async_ptr, stream));
    CHECK(cuStreamSynchronize(stream));
    trace_stage("pool-async");

    CUdeviceptr kernel_data = 0;
    CHECK(cuMemAlloc(&kernel_data, 256));
    CUipcMemHandle ipc_handle;
    CHECK(cuIpcGetMemHandle(&ipc_handle, kernel_data));
    trace_stage("ipc-export");
    unsigned char input[256], output[256];
    for (unsigned i = 0; i < sizeof(input); ++i)
        input[i] = (unsigned char)i;
    memset(output, 0, sizeof(output));
    CHECK(cuMemcpyHtoD(kernel_data, input, sizeof(input)));
    unsigned int n = sizeof(input);
    void *direct_args[] = {&kernel_data, &n};
    CHECK(cuLaunchKernel(function, 1, 1, 1, 256, 1, 1, 0, stream,
                         direct_args, NULL));
    CHECK(cuStreamSynchronize(stream));
    trace_stage("driver-kernel");
    CHECK(cuMemcpyDtoH(output, kernel_data, sizeof(output)));
    for (unsigned i = 0; i < sizeof(output); ++i)
        if (output[i] != (unsigned char)(input[i] + 1u)) {
            fprintf(stderr, "direct kernel mismatch index=%u got=%u expected=%u\n",
                    i, output[i], (unsigned char)(input[i] + 1u));
            return 1;
        }
    CUlaunchConfig launch_config = {0};
    launch_config.gridDimX = launch_config.gridDimY = launch_config.gridDimZ = 1;
    launch_config.blockDimX = 256;
    launch_config.blockDimY = launch_config.blockDimZ = 1;
    launch_config.hStream = stream;
    CHECK(cuLaunchKernelEx(&launch_config, function, direct_args, NULL));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuMemcpyDtoH(output, kernel_data, sizeof(output)));
    for (unsigned i = 0; i < sizeof(output); ++i)
        if (output[i] != (unsigned char)(input[i] + 2u)) {
            fprintf(stderr, "extended launch mismatch index=%u got=%u expected=%u\n",
                    i, output[i], (unsigned char)(input[i] + 2u));
            return 1;
        }
    CUlaunchAttribute ignored_attribute = {0};
    ignored_attribute.id = CU_LAUNCH_ATTRIBUTE_IGNORE;
    launch_config.attrs = &ignored_attribute;
    launch_config.numAttrs = 1;
    CHECK(cuLaunchKernelEx(&launch_config, function, direct_args, NULL));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuMemcpyDtoH(output, kernel_data, sizeof(output)));
    for (unsigned i = 0; i < sizeof(output); ++i)
        if (output[i] != (unsigned char)(input[i] + 3u)) {
            fprintf(stderr, "ignored launch attribute mismatch index=%u got=%u expected=%u\n",
                    i, output[i], (unsigned char)(input[i] + 3u));
            return 1;
        }
    unsigned char packed_arguments[16] = {0};
    size_t packed_size = sizeof(packed_arguments);
    memcpy(packed_arguments, &kernel_data, sizeof(kernel_data));
    memcpy(packed_arguments + 8, &n, sizeof(n));
    void *packed_extra[] = {
        CU_LAUNCH_PARAM_BUFFER_POINTER, packed_arguments,
        CU_LAUNCH_PARAM_BUFFER_SIZE, &packed_size,
        CU_LAUNCH_PARAM_END
    };
    launch_config.attrs = NULL;
    launch_config.numAttrs = 0;
    CHECK(cuLaunchKernelEx(&launch_config, function, NULL, packed_extra));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuMemcpyDtoH(output, kernel_data, sizeof(output)));
    for (unsigned i = 0; i < sizeof(output); ++i)
        if (output[i] != (unsigned char)(input[i] + 4u)) {
            fprintf(stderr, "packed extended launch mismatch index=%u got=%u expected=%u\n",
                    i, output[i], (unsigned char)(input[i] + 4u));
            return 1;
        }
#ifndef COREX_ENTRY_NATIVE_PROBE
    if (cuLaunchKernelEx(NULL, function, direct_args, NULL) != CUDA_ERROR_INVALID_VALUE)
        return 1;
    launch_config.attrs = NULL;
    launch_config.numAttrs = 1;
    if (cuLaunchKernelEx(&launch_config, function, direct_args, NULL) !=
        CUDA_ERROR_INVALID_VALUE)
        return 1;
    launch_config.attrs = &ignored_attribute;
    launch_config.numAttrs = 1;
    ignored_attribute.id = CU_LAUNCH_ATTRIBUTE_COOPERATIVE;
    if (cuLaunchKernelEx(&launch_config, function, direct_args, NULL) !=
        CUDA_ERROR_NOT_SUPPORTED)
        return 1;
#endif
    CUresult cooperative_result = cuLaunchCooperativeKernel(
        function, 1, 1, 1, 256, 1, 1, 0, stream, direct_args);
    if (cooperative_result != CUDA_ERROR_NOT_SUPPORTED) {
        fprintf(stderr, "cooperative launch result=%d expected NOT_SUPPORTED\n",
                (int)cooperative_result);
        return 1;
    }
    CUdeviceptr async_copy = 0;
    CHECK(cuMemAlloc(&async_copy, sizeof(output)));
    CHECK(cuMemcpyAsync(async_copy, kernel_data, sizeof(output), stream));
    CHECK(cuStreamSynchronize(stream));
    trace_stage("async-copy");
    memset(output, 0, sizeof(output));
    CHECK(cuMemcpyDtoH(output, async_copy, sizeof(output)));
    for (unsigned i = 0; i < sizeof(output); ++i)
        if (output[i] != (unsigned char)(input[i] + 4u)) {
            fprintf(stderr, "async memcpy mismatch index=%u got=%u expected=%u\n",
                    i, output[i], (unsigned char)(input[i] + 4u));
            return 1;
        }
    CHECK(cuMemFree(async_copy));
    CHECK(cuMemFree(kernel_data));
    CHECK(cuMemFree(volume_device));
    CHECK(cuStreamDestroy(attribute_stream));
    CHECK(cuStreamDestroy(stream));
    CHECK(cuModuleUnload(module));
    free(image);
    CHECK(cuCtxDestroy(context));
    trace_stage("cleanup");
    printf("DRIVER_EXTENDED_API_PASS pci=1 occupancy=1 memcpy3d=1 pool_async=1 driver_more=1 kernel_ex=1 ignore=1 packed=1\n");
    return 0;
}
