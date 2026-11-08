#define _GNU_SOURCE

/*
 * libcuda.so.1 compatibility surface.
 *
 * This file intentionally contains no native CUDA/CoreX Driver calls.  Every
 * operation delegates to the already qualified RuntimeContext through the
 * remote Runtime shared object.  CUstream/CUevent/CUdeviceptr identities are
 * therefore the same fake-VA and object identities used by Runtime clients;
 * CUmodule/CUfunction are opaque views of the existing ModuleID/KernelID
 * registry entries.
 */
#include <cuda.h>
#include "corex_cuda_runtime.h"
#include "corex_device_info.h"

#include <pthread.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* cuda.h maps the source-level names to ABI-suffixed symbols.  Define both
 * modern and legacy spellings below for applications built with either set of
 * headers. */
#undef cuCtxCreate
#undef cuCtxDestroy
#undef cuCtxPushCurrent
#undef cuCtxPopCurrent
#undef cuDeviceTotalMem
#undef cuMemAlloc
#undef cuMemFree
#undef cuMemGetInfo
#undef cuMemGetAddressRange
#undef cuMemAllocPitch
#undef cuMemHostGetDevicePointer
#undef cuMemHostRegister
#undef cuMemAllocHost
#undef cuMemFreeHost
#undef cuMemHostAlloc
#undef cuMemHostGetFlags
#undef cuMemcpy2D
#undef cuMemcpy2DAsync
#undef cuMemcpy2DUnaligned
#undef cuFuncGetAttribute
#undef cuGetProcAddress
#undef cuMemcpyHtoD
#undef cuMemcpyDtoH
#undef cuMemcpyDtoD
#undef cuMemcpyHtoDAsync
#undef cuMemcpyDtoHAsync
#undef cuMemcpyDtoDAsync
#undef cuMemsetD8
#undef cuMemsetD8Async
#undef cuStreamDestroy
#undef cuEventDestroy
#undef cuModuleGetGlobal
#undef cuLaunchKernel

#define DRIVER_CONTEXT_MAGIC UINT64_C(0x4352584452564358)
#define DRIVER_CONTEXT_STACK 32u

struct CUctx_st {
    uint64_t magic;
    unsigned int flags;
    CUdevice device;
    int live;
};

static _Thread_local CUcontext g_current_context;
static _Thread_local CUcontext g_context_stack[DRIVER_CONTEXT_STACK];
static _Thread_local unsigned int g_context_depth;
static pthread_mutex_t g_driver_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_driver_initialized;
static CUcontext g_primary_context;
static unsigned int g_primary_refcount;
static unsigned int g_primary_flags;

static CUresult map_runtime(cudaError_t error)
{
    switch (error) {
    case cudaSuccess: return CUDA_SUCCESS;
    case cudaErrorInvalidValue: return CUDA_ERROR_INVALID_VALUE;
    case cudaErrorMemoryAllocation: return CUDA_ERROR_OUT_OF_MEMORY;
    case cudaErrorInitializationError: return CUDA_ERROR_NOT_INITIALIZED;
    case cudaErrorInvalidDevice: return CUDA_ERROR_INVALID_DEVICE;
    case cudaErrorInvalidDevicePointer: return CUDA_ERROR_INVALID_VALUE;
    case cudaErrorInvalidMemcpyDirection: return CUDA_ERROR_INVALID_VALUE;
    case cudaErrorInvalidResourceHandle: return CUDA_ERROR_INVALID_HANDLE;
    case cudaErrorNotReady: return CUDA_ERROR_NOT_READY;
    case cudaErrorNotSupported: return CUDA_ERROR_NOT_SUPPORTED;
    case cudaErrorInvalidSymbol: return CUDA_ERROR_NOT_FOUND;
    case cudaErrorSymbolNotFound: return CUDA_ERROR_NOT_FOUND;
    default: return CUDA_ERROR_UNKNOWN;
    }
}

static CUresult require_init(void)
{
    pthread_mutex_lock(&g_driver_init_lock);
    int initialized = g_driver_initialized;
    pthread_mutex_unlock(&g_driver_init_lock);
    return initialized ? CUDA_SUCCESS : CUDA_ERROR_NOT_INITIALIZED;
}

static int valid_context(CUcontext context)
{
    return context && context->magic == DRIVER_CONTEXT_MAGIC && context->live;
}

static CUresult check_device(CUdevice device)
{
    if (device != 0)
        return CUDA_ERROR_INVALID_DEVICE;
    return require_init();
}

CUresult CUDAAPI cuGetErrorName(CUresult error, const char **name)
{
    if (!name)
        return CUDA_ERROR_INVALID_VALUE;
    switch (error) {
    case CUDA_SUCCESS: *name = "CUDA_SUCCESS"; break;
    case CUDA_ERROR_INVALID_VALUE: *name = "CUDA_ERROR_INVALID_VALUE"; break;
    case CUDA_ERROR_OUT_OF_MEMORY: *name = "CUDA_ERROR_OUT_OF_MEMORY"; break;
    case CUDA_ERROR_NOT_INITIALIZED: *name = "CUDA_ERROR_NOT_INITIALIZED"; break;
    case CUDA_ERROR_INVALID_DEVICE: *name = "CUDA_ERROR_INVALID_DEVICE"; break;
    case CUDA_ERROR_INVALID_CONTEXT: *name = "CUDA_ERROR_INVALID_CONTEXT"; break;
    case CUDA_ERROR_INVALID_HANDLE: *name = "CUDA_ERROR_INVALID_HANDLE"; break;
    case CUDA_ERROR_NOT_READY: *name = "CUDA_ERROR_NOT_READY"; break;
    case CUDA_ERROR_NOT_SUPPORTED: *name = "CUDA_ERROR_NOT_SUPPORTED"; break;
    case CUDA_ERROR_NOT_FOUND: *name = "CUDA_ERROR_NOT_FOUND"; break;
    default: *name = "CUDA_ERROR_UNKNOWN"; break;
    }
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuGetErrorString(CUresult error, const char **string)
{
    if (!string)
        return CUDA_ERROR_INVALID_VALUE;
    switch (error) {
    case CUDA_SUCCESS: *string = "no error"; break;
    case CUDA_ERROR_INVALID_VALUE: *string = "invalid value"; break;
    case CUDA_ERROR_OUT_OF_MEMORY: *string = "out of memory"; break;
    case CUDA_ERROR_NOT_INITIALIZED: *string = "driver not initialized"; break;
    case CUDA_ERROR_INVALID_DEVICE: *string = "invalid device"; break;
    case CUDA_ERROR_INVALID_CONTEXT: *string = "invalid context"; break;
    case CUDA_ERROR_INVALID_HANDLE: *string = "invalid resource handle"; break;
    case CUDA_ERROR_NOT_READY: *string = "not ready"; break;
    case CUDA_ERROR_NOT_SUPPORTED: *string = "not supported"; break;
    case CUDA_ERROR_NOT_FOUND: *string = "not found"; break;
    default: *string = "unknown error"; break;
    }
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuInit(unsigned int flags)
{
    if (flags != 0)
        return CUDA_ERROR_INVALID_VALUE;
    int count = 0;
    CUresult result = map_runtime(cudaGetDeviceCount(&count));
    if (result != CUDA_SUCCESS)
        return result;
    pthread_mutex_lock(&g_driver_init_lock);
    g_driver_initialized = 1;
    pthread_mutex_unlock(&g_driver_init_lock);
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDriverGetVersion(int *driver_version)
{
    if (!driver_version)
        return CUDA_ERROR_INVALID_VALUE;
    int initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    return map_runtime(cudaDriverGetVersion(driver_version));
}

CUresult CUDAAPI cuDeviceGetCount(int *count)
{
    if (!count)
        return CUDA_ERROR_INVALID_VALUE;
    int initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    return map_runtime(cudaGetDeviceCount(count));
}

CUresult CUDAAPI cuDeviceGet(CUdevice *device, int ordinal)
{
    if (!device)
        return CUDA_ERROR_INVALID_VALUE;
    if (ordinal != 0)
        return CUDA_ERROR_INVALID_DEVICE;
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    *device = (CUdevice)ordinal;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDeviceGetName(char *name, int len, CUdevice device)
{
    if (!name || len <= 0)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    CorexRemoteDeviceInfo properties;
    int runtime_result = corexRemoteGetDeviceInfo((uint32_t)device, &properties);
    CUresult result = map_runtime((cudaError_t)runtime_result);
    if (result != CUDA_SUCCESS)
        return result;
    size_t copy = strlen(properties.name);
    if (copy >= (size_t)len)
        copy = (size_t)len - 1u;
    memcpy(name, properties.name, copy);
    name[copy] = '\0';
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDeviceTotalMem_v2(size_t *bytes, CUdevice device)
{
    if (!bytes)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    CorexRemoteDeviceInfo properties;
    int runtime_result = corexRemoteGetDeviceInfo((uint32_t)device, &properties);
    CUresult result = map_runtime((cudaError_t)runtime_result);
    if (result == CUDA_SUCCESS)
        *bytes = (size_t)properties.total_global_mem;
    return result;
}
CUresult CUDAAPI cuDeviceTotalMem(size_t *bytes, CUdevice device)
    __attribute__((alias("cuDeviceTotalMem_v2")));

CUresult CUDAAPI cuDeviceGetAttribute(int *value, CUdevice_attribute attribute,
                                      CUdevice device)
{
    if (!value)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    return map_runtime(cudaDeviceGetAttribute(value, (cudaDeviceAttr)attribute,
                                              (int)device));
}

CUresult CUDAAPI cuDevicePrimaryCtxRetain(CUcontext *out, CUdevice device)
{
    if (!out) return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS) return checked;
    pthread_mutex_lock(&g_driver_init_lock);
    if (!valid_context(g_primary_context)) {
        pthread_mutex_unlock(&g_driver_init_lock);
        CUcontext created = NULL;
        CUresult result = cuCtxCreate_v2(&created, g_primary_flags, device);
        if (result != CUDA_SUCCESS) return result;
        pthread_mutex_lock(&g_driver_init_lock);
        g_primary_context = created;
        g_primary_refcount = 0;
    }
    g_primary_refcount++;
    *out = g_primary_context;
    CUcontext current = g_primary_context;
    pthread_mutex_unlock(&g_driver_init_lock);
    return cuCtxSetCurrent(current);
}

CUresult CUDAAPI cuDevicePrimaryCtxRelease(CUdevice device)
{
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS) return checked;
    pthread_mutex_lock(&g_driver_init_lock);
    if (!valid_context(g_primary_context) || g_primary_refcount == 0) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_ERROR_INVALID_CONTEXT;
    }
    if (--g_primary_refcount != 0) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_SUCCESS;
    }
    CUcontext context = g_primary_context;
    g_primary_context = NULL;
    pthread_mutex_unlock(&g_driver_init_lock);
    return cuCtxDestroy_v2(context);
}

CUresult CUDAAPI cuDevicePrimaryCtxSetFlags(CUdevice device, unsigned int flags)
{
    if ((flags & ~CU_CTX_FLAGS_MASK) != 0) return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS) return checked;
    pthread_mutex_lock(&g_driver_init_lock);
    if (valid_context(g_primary_context) && g_primary_refcount != 0) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_ERROR_INVALID_VALUE;
    }
    g_primary_flags = flags;
    pthread_mutex_unlock(&g_driver_init_lock);
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDevicePrimaryCtxGetState(CUdevice device, unsigned int *flags, int *active)
{
    if (!flags || !active) return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS) return checked;
    pthread_mutex_lock(&g_driver_init_lock);
    *flags = valid_context(g_primary_context) ? g_primary_context->flags : g_primary_flags;
    *active = valid_context(g_primary_context) && g_primary_refcount != 0;
    pthread_mutex_unlock(&g_driver_init_lock);
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDevicePrimaryCtxReset(CUdevice device)
{
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS) return checked;
    pthread_mutex_lock(&g_driver_init_lock);
    CUcontext context = g_primary_context;
    g_primary_context = NULL;
    g_primary_refcount = 0;
    pthread_mutex_unlock(&g_driver_init_lock);
    if (context && valid_context(context)) {
        context->live = 0;
        context->magic = 0;
        free(context);
    }
    return map_runtime(cudaDeviceReset());
}

CUresult CUDAAPI cuCtxCreate_v2(CUcontext *out, unsigned int flags, CUdevice device)
{
    if (!out)
        return CUDA_ERROR_INVALID_VALUE;
    if ((flags & ~CU_CTX_FLAGS_MASK) != 0)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    struct CUctx_st *context = (struct CUctx_st *)calloc(1, sizeof(*context));
    if (!context)
        return CUDA_ERROR_OUT_OF_MEMORY;
    context->magic = DRIVER_CONTEXT_MAGIC;
    context->flags = flags;
    context->device = device;
    context->live = 1;
    cudaError_t runtime_result = cudaSetDevice((int)device);
    if (runtime_result != cudaSuccess) {
        free(context);
        return map_runtime(runtime_result);
    }
    g_current_context = context;
    g_context_depth = 0;
    *out = context;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuCtxCreate(CUcontext *out, unsigned int flags, CUdevice device)
    __attribute__((alias("cuCtxCreate_v2")));

CUresult CUDAAPI cuCtxDestroy_v2(CUcontext context)
{
    if (!valid_context(context))
        return CUDA_ERROR_INVALID_CONTEXT;
    if (g_current_context == context)
        g_current_context = g_context_depth ? g_context_stack[--g_context_depth] : NULL;
    for (unsigned int i = 0; i < g_context_depth; ++i)
        if (g_context_stack[i] == context)
            g_context_stack[i] = NULL;
    context->live = 0;
    context->magic = 0;
    pthread_mutex_lock(&g_driver_init_lock);
    if (g_primary_context == context) {
        g_primary_context = NULL;
        g_primary_refcount = 0;
    }
    pthread_mutex_unlock(&g_driver_init_lock);
    free(context);
    /* The Runtime's reset is the ownership boundary for the implicit remote
     * session.  It also invalidates stale Module/Stream/Event identities. */
    return map_runtime(cudaDeviceReset());
}
CUresult CUDAAPI cuCtxDestroy(CUcontext context)
    __attribute__((alias("cuCtxDestroy_v2")));

CUresult CUDAAPI cuCtxSetCurrent(CUcontext context)
{
    if (context && !valid_context(context))
        return CUDA_ERROR_INVALID_CONTEXT;
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    g_current_context = context;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxGetCurrent(CUcontext *out)
{
    if (!out)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    *out = g_current_context;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxPushCurrent_v2(CUcontext context)
{
    if (!valid_context(context))
        return CUDA_ERROR_INVALID_CONTEXT;
    if (g_context_depth >= DRIVER_CONTEXT_STACK)
        return CUDA_ERROR_OUT_OF_MEMORY;
    g_context_stack[g_context_depth++] = g_current_context;
    g_current_context = context;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuCtxPushCurrent(CUcontext context)
    __attribute__((alias("cuCtxPushCurrent_v2")));

CUresult CUDAAPI cuCtxPopCurrent_v2(CUcontext *out)
{
    if (!out)
        return CUDA_ERROR_INVALID_VALUE;
    if (!g_current_context)
        return CUDA_ERROR_INVALID_CONTEXT;
    *out = g_current_context;
    g_current_context = g_context_depth ? g_context_stack[--g_context_depth] : NULL;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuCtxPopCurrent(CUcontext *out)
    __attribute__((alias("cuCtxPopCurrent_v2")));

CUresult CUDAAPI cuCtxGetDevice(CUdevice *device)
{
    if (!device)
        return CUDA_ERROR_INVALID_VALUE;
    if (!valid_context(g_current_context))
        return CUDA_ERROR_INVALID_CONTEXT;
    *device = g_current_context->device;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxGetFlags(unsigned int *flags)
{
    if (!flags)
        return CUDA_ERROR_INVALID_VALUE;
    if (!valid_context(g_current_context))
        return CUDA_ERROR_INVALID_CONTEXT;
    *flags = g_current_context->flags;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxSynchronize(void)
{
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    return map_runtime(cudaDeviceSynchronize());
}

CUresult CUDAAPI cuCtxGetApiVersion(CUcontext context, unsigned int *version)
{
    if (!version) return CUDA_ERROR_INVALID_VALUE;
    if (context && !valid_context(context)) return CUDA_ERROR_INVALID_CONTEXT;
    if (require_init() != CUDA_SUCCESS) return CUDA_ERROR_NOT_INITIALIZED;
    *version = 10020;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxGetLimit(size_t *value, CUlimit limit)
{
    if (!value) return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(cudaDeviceGetLimit(value, (cudaLimit)limit));
}
CUresult CUDAAPI cuCtxSetLimit(CUlimit limit, size_t value)
{ return map_runtime(cudaDeviceSetLimit((cudaLimit)limit, value)); }
CUresult CUDAAPI cuCtxGetCacheConfig(CUfunc_cache *config)
{ return map_runtime(cudaDeviceGetCacheConfig((cudaFuncCache *)config)); }
CUresult CUDAAPI cuCtxSetCacheConfig(CUfunc_cache config)
{ return map_runtime(cudaDeviceSetCacheConfig((cudaFuncCache)config)); }
CUresult CUDAAPI cuCtxGetSharedMemConfig(CUsharedconfig *config)
{ return map_runtime(cudaDeviceGetSharedMemConfig((cudaSharedMemConfig *)config)); }
CUresult CUDAAPI cuCtxSetSharedMemConfig(CUsharedconfig config)
{ return map_runtime(cudaDeviceSetSharedMemConfig((cudaSharedMemConfig)config)); }
CUresult CUDAAPI cuCtxGetStreamPriorityRange(int *least, int *greatest)
{ return map_runtime(cudaDeviceGetStreamPriorityRange(least, greatest)); }

CUresult CUDAAPI cuMemAlloc_v2(CUdeviceptr *device_pointer, size_t bytes)
{
    if (!device_pointer || bytes == 0)
        return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(cudaMalloc((void **)device_pointer, bytes));
}
CUresult CUDAAPI cuMemAlloc(CUdeviceptr *device_pointer, size_t bytes)
    __attribute__((alias("cuMemAlloc_v2")));

CUresult CUDAAPI cuMemFree_v2(CUdeviceptr device_pointer)
{
    if (!device_pointer)
        return CUDA_SUCCESS;
    return map_runtime(cudaFree((void *)(uintptr_t)device_pointer));
}
CUresult CUDAAPI cuMemFree(CUdeviceptr device_pointer)
    __attribute__((alias("cuMemFree_v2")));

CUresult CUDAAPI cuMemGetInfo_v2(size_t *free_bytes, size_t *total_bytes)
{
    if (!free_bytes || !total_bytes)
        return CUDA_ERROR_INVALID_VALUE;
    CorexRemoteDeviceInfo info;
    int runtime_result = corexRemoteGetDeviceInfo(0, &info);
    if (runtime_result == (int)cudaSuccess) {
        *free_bytes = (size_t)info.free_mem;
        *total_bytes = (size_t)info.total_global_mem;
    }
    return map_runtime((cudaError_t)runtime_result);
}
CUresult CUDAAPI cuMemGetInfo(size_t *free_bytes, size_t *total_bytes)
    __attribute__((alias("cuMemGetInfo_v2")));

CUresult CUDAAPI cuMemAllocHost_v2(void **ptr, size_t bytes)
{ return map_runtime(cudaMallocHost(ptr, bytes)); }
CUresult CUDAAPI cuMemAllocHost(void **ptr, size_t bytes)
    __attribute__((alias("cuMemAllocHost_v2")));
CUresult CUDAAPI cuMemHostAlloc(void **ptr, size_t bytes, unsigned int flags)
{ return map_runtime(cudaHostAlloc(ptr, bytes, flags)); }
CUresult CUDAAPI cuMemFreeHost(void *ptr)
{ return map_runtime(cudaFreeHost(ptr)); }
CUresult CUDAAPI cuMemHostRegister_v2(void *ptr, size_t bytes, unsigned int flags)
{ return map_runtime(cudaHostRegister(ptr, bytes, flags)); }
CUresult CUDAAPI cuMemHostRegister(void *ptr, size_t bytes, unsigned int flags)
    __attribute__((alias("cuMemHostRegister_v2")));
CUresult CUDAAPI cuMemHostUnregister(void *ptr)
{ return map_runtime(cudaHostUnregister(ptr)); }
CUresult CUDAAPI cuMemHostGetFlags(unsigned int *flags, void *ptr)
{ return map_runtime(cudaHostGetFlags(flags, ptr)); }
CUresult CUDAAPI cuMemHostGetDevicePointer_v2(CUdeviceptr *device, void *host, unsigned int flags)
{ return map_runtime(cudaHostGetDevicePointer((void **)device, host, flags)); }
CUresult CUDAAPI cuMemHostGetDevicePointer(CUdeviceptr *device, void *host, unsigned int flags)
    __attribute__((alias("cuMemHostGetDevicePointer_v2")));

static CUresult pointer_attribute_one(void *data, CUpointer_attribute attribute, CUdeviceptr ptr)
{
    if (!data || !ptr) return CUDA_ERROR_INVALID_VALUE;
    cudaPointerAttributes attributes;
    cudaError_t runtime_result = cudaPointerGetAttributes(&attributes, (const void *)(uintptr_t)ptr);
    if (runtime_result != cudaSuccess) return map_runtime(runtime_result);
    void *base = NULL; size_t bytes = 0;
    switch (attribute) {
    case CU_POINTER_ATTRIBUTE_CONTEXT:
        *(CUcontext *)data = g_current_context; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_MEMORY_TYPE:
        *(CUmemorytype *)data = attributes.memoryType == cudaMemoryTypeHost ? CU_MEMORYTYPE_HOST : CU_MEMORYTYPE_DEVICE;
        return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_DEVICE_POINTER:
        *(CUdeviceptr *)data = (CUdeviceptr)(uintptr_t)attributes.devicePointer;
        return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_HOST_POINTER:
        *(void **)data = attributes.hostPointer; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_DEVICE_ORDINAL:
        *(int *)data = attributes.device; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_IS_MANAGED:
        *(int *)data = attributes.isManaged; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_RANGE_START_ADDR:
        runtime_result = corexRemotePointerGetRange((const void *)(uintptr_t)ptr, &base, &bytes);
        if (runtime_result != cudaSuccess) return map_runtime(runtime_result);
        *(CUdeviceptr *)data = (CUdeviceptr)(uintptr_t)base; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_RANGE_SIZE:
        runtime_result = corexRemotePointerGetRange((const void *)(uintptr_t)ptr, &base, &bytes);
        if (runtime_result != cudaSuccess) return map_runtime(runtime_result);
        *(size_t *)data = bytes; return CUDA_SUCCESS;
    case CU_POINTER_ATTRIBUTE_SYNC_MEMOPS:
        *(unsigned int *)data = 0; return CUDA_SUCCESS;
    default:
        return CUDA_ERROR_NOT_SUPPORTED;
    }
}

CUresult CUDAAPI cuPointerGetAttribute(void *data, CUpointer_attribute attribute, CUdeviceptr ptr)
{ return pointer_attribute_one(data, attribute, ptr); }
CUresult CUDAAPI cuPointerGetAttributes(unsigned int count, CUpointer_attribute *attributes,
                                         void **data, CUdeviceptr ptr)
{
    if (!attributes || !data || !count) return CUDA_ERROR_INVALID_VALUE;
    for (unsigned int i = 0; i < count; ++i) {
        CUresult result = pointer_attribute_one(data[i], attributes[i], ptr);
        if (result != CUDA_SUCCESS) return result;
    }
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuFuncGetAttribute(int *value, CUfunction_attribute attribute, CUfunction function)
{
    if (!value || !function) return CUDA_ERROR_INVALID_VALUE;
    cudaFuncAttributes attributes;
    cudaError_t result = cudaFuncGetAttributes(&attributes, (const void *)function);
    if (result != cudaSuccess) return map_runtime(result);
    switch (attribute) {
    case CU_FUNC_ATTRIBUTE_MAX_THREADS_PER_BLOCK: *value = attributes.maxThreadsPerBlock; break;
    case CU_FUNC_ATTRIBUTE_SHARED_SIZE_BYTES: *value = (int)attributes.sharedSizeBytes; break;
    case CU_FUNC_ATTRIBUTE_CONST_SIZE_BYTES: *value = (int)attributes.constSizeBytes; break;
    case CU_FUNC_ATTRIBUTE_LOCAL_SIZE_BYTES: *value = (int)attributes.localSizeBytes; break;
    case CU_FUNC_ATTRIBUTE_NUM_REGS: *value = attributes.numRegs; break;
    case CU_FUNC_ATTRIBUTE_PTX_VERSION: *value = attributes.ptxVersion; break;
    case CU_FUNC_ATTRIBUTE_BINARY_VERSION: *value = attributes.binaryVersion; break;
    case CU_FUNC_ATTRIBUTE_CACHE_MODE_CA: *value = attributes.cacheModeCA; break;
    case CU_FUNC_ATTRIBUTE_MAX_DYNAMIC_SHARED_SIZE_BYTES: *value = attributes.maxDynamicSharedSizeBytes; break;
    case CU_FUNC_ATTRIBUTE_PREFERRED_SHARED_MEMORY_CARVEOUT: *value = attributes.preferredShmemCarveout; break;
    default: return CUDA_ERROR_INVALID_VALUE;
    }
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuMemAllocPitch_v2(CUdeviceptr *device_pointer, size_t *pitch,
                                    size_t width, size_t height, unsigned int element_size)
{
    (void)element_size;
    if (!device_pointer || !pitch || !width || !height) return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(cudaMallocPitch((void **)device_pointer, pitch, width, height));
}
CUresult CUDAAPI cuMemAllocPitch(CUdeviceptr *device_pointer, size_t *pitch,
                                 size_t width, size_t height, unsigned int element_size)
    __attribute__((alias("cuMemAllocPitch_v2")));

CUresult CUDAAPI cuMemGetAddressRange_v2(CUdeviceptr *base, size_t *bytes, CUdeviceptr ptr)
{
    if (!base || !bytes || !ptr) return CUDA_ERROR_INVALID_VALUE;
    void *range_base = NULL; size_t range_bytes = 0;
    cudaError_t result = corexRemotePointerGetRange((const void *)(uintptr_t)ptr,
                                                     &range_base, &range_bytes);
    if (result != cudaSuccess) return map_runtime(result);
    *base = (CUdeviceptr)(uintptr_t)range_base; *bytes = range_bytes;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuMemGetAddressRange(CUdeviceptr *base, size_t *bytes, CUdeviceptr ptr)
    __attribute__((alias("cuMemGetAddressRange_v2")));

static int memcpy2d_view(const CUDA_MEMCPY2D *copy, int source, void **host_pointer,
                         CUdeviceptr *device_pointer, size_t *pitch)
{
    CUmemorytype type = source ? copy->srcMemoryType : copy->dstMemoryType;
    unsigned int x = source ? copy->srcXInBytes : copy->dstXInBytes;
    unsigned int y = source ? copy->srcY : copy->dstY;
    unsigned int p = source ? copy->srcPitch : copy->dstPitch;
    if (type == CU_MEMORYTYPE_ARRAY) return -1;
    *pitch = p;
    if (type == CU_MEMORYTYPE_HOST) {
        const unsigned char *base = source ? (const unsigned char *)copy->srcHost
                                           : (const unsigned char *)copy->dstHost;
        if (!base) return -1;
        *host_pointer = (void *)(base + (size_t)y * p + x);
        *device_pointer = 0;
    } else {
        CUdeviceptr base = source ? copy->srcDevice : copy->dstDevice;
        if (!base) return -1;
        *device_pointer = base + (size_t)y * p + x;
        *host_pointer = NULL;
    }
    return 0;
}

static cudaMemcpyKind memcpy2d_kind(const CUDA_MEMCPY2D *copy)
{
    CUmemorytype src = copy->srcMemoryType, dst = copy->dstMemoryType;
    if (src == CU_MEMORYTYPE_HOST && dst == CU_MEMORYTYPE_HOST) return cudaMemcpyHostToHost;
    if (src == CU_MEMORYTYPE_HOST) return cudaMemcpyHostToDevice;
    if (dst == CU_MEMORYTYPE_HOST) return cudaMemcpyDeviceToHost;
    return cudaMemcpyDeviceToDevice;
}

static CUresult memcpy2d_common(const CUDA_MEMCPY2D *copy, CUstream stream, int async)
{
    if (!copy || !copy->WidthInBytes || !copy->Height ||
        copy->srcMemoryType == CU_MEMORYTYPE_ARRAY || copy->dstMemoryType == CU_MEMORYTYPE_ARRAY)
        return CUDA_ERROR_INVALID_VALUE;
    void *src_host = NULL, *dst_host = NULL; CUdeviceptr src_device = 0, dst_device = 0;
    size_t src_pitch = 0, dst_pitch = 0;
    if (memcpy2d_view(copy, 1, &src_host, &src_device, &src_pitch) != 0 ||
        memcpy2d_view(copy, 0, &dst_host, &dst_device, &dst_pitch) != 0 ||
        src_pitch < copy->WidthInBytes || dst_pitch < copy->WidthInBytes)
        return CUDA_ERROR_INVALID_VALUE;
    const void *src = src_host ? src_host : (const void *)(uintptr_t)src_device;
    void *dst = dst_host ? dst_host : (void *)(uintptr_t)dst_device;
    cudaMemcpyKind kind = memcpy2d_kind(copy);
    cudaError_t result = async
        ? cudaMemcpy2DAsync(dst, dst_pitch, src, src_pitch, copy->WidthInBytes,
                            copy->Height, kind, (cudaStream_t)stream)
        : cudaMemcpy2D(dst, dst_pitch, src, src_pitch, copy->WidthInBytes,
                       copy->Height, kind);
    return map_runtime(result);
}

CUresult CUDAAPI cuMemcpy2D(const CUDA_MEMCPY2D *copy)
{ return memcpy2d_common(copy, NULL, 0); }
CUresult CUDAAPI cuMemcpy2D_v2(const CUDA_MEMCPY2D *copy)
    __attribute__((alias("cuMemcpy2D")));
CUresult CUDAAPI cuMemcpy2DUnaligned(const CUDA_MEMCPY2D *copy)
    __attribute__((alias("cuMemcpy2D")));
CUresult CUDAAPI cuMemcpy2DUnaligned_v2(const CUDA_MEMCPY2D *copy)
    __attribute__((alias("cuMemcpy2D")));
CUresult CUDAAPI cuMemcpy2DAsync_v2(const CUDA_MEMCPY2D *copy, CUstream stream)
{ return memcpy2d_common(copy, stream, 1); }
CUresult CUDAAPI cuMemcpy2DAsync(const CUDA_MEMCPY2D *copy, CUstream stream)
    __attribute__((alias("cuMemcpy2DAsync_v2")));
CUresult CUDAAPI cuMemcpy2DAsync_v2_ptsz(const CUDA_MEMCPY2D *copy, CUstream stream)
    __attribute__((alias("cuMemcpy2DAsync_v2")));

CUresult CUDAAPI cuMemcpy(CUdeviceptr dst, CUdeviceptr src, size_t bytes)
{ return cuMemcpyDtoD_v2(dst, src, bytes); }

CUresult CUDAAPI cuModuleLoadFatBinary(CUmodule *module, const void *fatbin)
{ return cuModuleLoadData(module, fatbin); }

CUresult CUDAAPI cuModuleLoad(CUmodule *module, const char *path)
{
    if (!module || !path) return CUDA_ERROR_INVALID_VALUE;
    FILE *file = fopen(path, "rb");
    if (!file) return CUDA_ERROR_FILE_NOT_FOUND;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return CUDA_ERROR_FILE_NOT_FOUND; }
    long length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return CUDA_ERROR_INVALID_VALUE; }
    unsigned char *image = (unsigned char *)malloc((size_t)length);
    if (!image || fread(image, 1, (size_t)length, file) != (size_t)length) {
        free(image); fclose(file); return CUDA_ERROR_FILE_NOT_FOUND;
    }
    fclose(file);
    CUresult result = cuModuleLoadData(module, image);
    free(image);
    return result;
}

CUresult CUDAAPI cuGetProcAddress(const char *symbol, void **function, int cuda_version,
                                  cuuint64_t flags)
{
    (void)cuda_version;
    if (!symbol || !function || flags > CU_GET_PROC_ADDRESS_PER_THREAD_DEFAULT_STREAM)
        return CUDA_ERROR_INVALID_VALUE;
    *function = NULL;
#define PROC(name, fn) if (strcmp(symbol, name) == 0) { *function = (void *)(fn); return CUDA_SUCCESS; }
    PROC("cuInit", cuInit); PROC("cuDriverGetVersion", cuDriverGetVersion);
    PROC("cuDeviceGetCount", cuDeviceGetCount); PROC("cuDeviceGet", cuDeviceGet);
    PROC("cuDeviceGetName", cuDeviceGetName); PROC("cuDeviceTotalMem", cuDeviceTotalMem_v2);
    PROC("cuDeviceGetAttribute", cuDeviceGetAttribute);
    PROC("cuDevicePrimaryCtxRetain", cuDevicePrimaryCtxRetain);
    PROC("cuDevicePrimaryCtxRelease", cuDevicePrimaryCtxRelease);
    PROC("cuCtxCreate", cuCtxCreate_v2); PROC("cuCtxDestroy", cuCtxDestroy_v2);
    PROC("cuCtxSetCurrent", cuCtxSetCurrent); PROC("cuCtxGetCurrent", cuCtxGetCurrent);
    PROC("cuCtxPushCurrent", cuCtxPushCurrent_v2); PROC("cuCtxPopCurrent", cuCtxPopCurrent_v2);
    PROC("cuCtxSynchronize", cuCtxSynchronize);
    PROC("cuMemAlloc", cuMemAlloc_v2); PROC("cuMemFree", cuMemFree_v2);
    PROC("cuMemAllocPitch", cuMemAllocPitch_v2); PROC("cuMemGetInfo", cuMemGetInfo_v2);
    PROC("cuMemGetAddressRange", cuMemGetAddressRange_v2);
    PROC("cuMemcpy", cuMemcpy); PROC("cuMemcpyHtoD", cuMemcpyHtoD_v2);
    PROC("cuMemcpyDtoH", cuMemcpyDtoH_v2); PROC("cuMemcpyDtoD", cuMemcpyDtoD_v2);
    PROC("cuMemcpyHtoDAsync", cuMemcpyHtoDAsync_v2);
    PROC("cuMemcpyDtoHAsync", cuMemcpyDtoHAsync_v2);
    PROC("cuMemcpyDtoDAsync", cuMemcpyDtoDAsync_v2);
    PROC("cuMemcpy2D", cuMemcpy2D); PROC("cuMemcpy2DAsync", cuMemcpy2DAsync_v2);
    PROC("cuMemHostAlloc", cuMemHostAlloc); PROC("cuMemAllocHost", cuMemAllocHost_v2);
    PROC("cuMemFreeHost", cuMemFreeHost); PROC("cuMemHostRegister", cuMemHostRegister_v2);
    PROC("cuMemHostUnregister", cuMemHostUnregister);
    PROC("cuMemHostGetDevicePointer", cuMemHostGetDevicePointer_v2);
    PROC("cuMemHostGetFlags", cuMemHostGetFlags);
    PROC("cuPointerGetAttribute", cuPointerGetAttribute);
    PROC("cuPointerGetAttributes", cuPointerGetAttributes);
    PROC("cuStreamCreate", cuStreamCreate); PROC("cuStreamCreateWithPriority", cuStreamCreateWithPriority);
    PROC("cuStreamDestroy", cuStreamDestroy_v2); PROC("cuStreamSynchronize", cuStreamSynchronize);
    PROC("cuStreamQuery", cuStreamQuery); PROC("cuStreamWaitEvent", cuStreamWaitEvent);
    PROC("cuEventCreate", cuEventCreate); PROC("cuEventRecord", cuEventRecord);
    PROC("cuEventQuery", cuEventQuery); PROC("cuEventSynchronize", cuEventSynchronize);
    PROC("cuEventElapsedTime", cuEventElapsedTime); PROC("cuEventDestroy", cuEventDestroy_v2);
    PROC("cuModuleLoad", cuModuleLoad); PROC("cuModuleLoadData", cuModuleLoadData);
    PROC("cuModuleLoadDataEx", cuModuleLoadDataEx); PROC("cuModuleLoadFatBinary", cuModuleLoadFatBinary);
    PROC("cuModuleUnload", cuModuleUnload); PROC("cuModuleGetFunction", cuModuleGetFunction);
    PROC("cuModuleGetGlobal", cuModuleGetGlobal_v2); PROC("cuFuncGetAttribute", cuFuncGetAttribute);
    PROC("cuLaunchKernel", cuLaunchKernel);
    PROC("cuGetErrorName", cuGetErrorName); PROC("cuGetErrorString", cuGetErrorString);
#undef PROC
    return CUDA_ERROR_NOT_FOUND;
}

CUresult CUDAAPI cuMemcpyHtoD_v2(CUdeviceptr dst, const void *src, size_t bytes)
{ return map_runtime(cudaMemcpy((void *)(uintptr_t)dst, src, bytes, cudaMemcpyHostToDevice)); }
CUresult CUDAAPI cuMemcpyHtoD(CUdeviceptr dst, const void *src, size_t bytes)
    __attribute__((alias("cuMemcpyHtoD_v2")));
CUresult CUDAAPI cuMemcpyDtoH_v2(void *dst, CUdeviceptr src, size_t bytes)
{ return map_runtime(cudaMemcpy(dst, (const void *)(uintptr_t)src, bytes, cudaMemcpyDeviceToHost)); }
CUresult CUDAAPI cuMemcpyDtoH(void *dst, CUdeviceptr src, size_t bytes)
    __attribute__((alias("cuMemcpyDtoH_v2")));
CUresult CUDAAPI cuMemcpyDtoD_v2(CUdeviceptr dst, CUdeviceptr src, size_t bytes)
{ return map_runtime(cudaMemcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, bytes, cudaMemcpyDeviceToDevice)); }
CUresult CUDAAPI cuMemcpyDtoD(CUdeviceptr dst, CUdeviceptr src, size_t bytes)
    __attribute__((alias("cuMemcpyDtoD_v2")));

CUresult CUDAAPI cuMemcpyHtoDAsync_v2(CUdeviceptr dst, const void *src, size_t bytes,
                                      CUstream stream)
{ return map_runtime(cudaMemcpyAsync((void *)(uintptr_t)dst, src, bytes, cudaMemcpyHostToDevice, (cudaStream_t)stream)); }
CUresult CUDAAPI cuMemcpyHtoDAsync_v2_ptsz(CUdeviceptr dst, const void *src, size_t bytes,
                                           CUstream stream)
    __attribute__((alias("cuMemcpyHtoDAsync_v2")));
CUresult CUDAAPI cuMemcpyHtoDAsync(CUdeviceptr dst, const void *src, size_t bytes,
                                   CUstream stream)
    __attribute__((alias("cuMemcpyHtoDAsync_v2")));
CUresult CUDAAPI cuMemcpyDtoHAsync_v2(void *dst, CUdeviceptr src, size_t bytes, CUstream stream)
{ return map_runtime(cudaMemcpyAsync(dst, (const void *)(uintptr_t)src, bytes, cudaMemcpyDeviceToHost, (cudaStream_t)stream)); }
CUresult CUDAAPI cuMemcpyDtoHAsync_v2_ptsz(void *dst, CUdeviceptr src, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemcpyDtoHAsync_v2")));
CUresult CUDAAPI cuMemcpyDtoHAsync(void *dst, CUdeviceptr src, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemcpyDtoHAsync_v2")));
CUresult CUDAAPI cuMemcpyDtoDAsync_v2(CUdeviceptr dst, CUdeviceptr src, size_t bytes, CUstream stream)
{ return map_runtime(cudaMemcpyAsync((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, bytes, cudaMemcpyDeviceToDevice, (cudaStream_t)stream)); }
CUresult CUDAAPI cuMemcpyDtoDAsync_v2_ptsz(CUdeviceptr dst, CUdeviceptr src, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemcpyDtoDAsync_v2")));
CUresult CUDAAPI cuMemcpyDtoDAsync(CUdeviceptr dst, CUdeviceptr src, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemcpyDtoDAsync_v2")));

CUresult CUDAAPI cuMemsetD8_v2(CUdeviceptr dst, unsigned char value, size_t bytes)
{ return map_runtime(cudaMemset((void *)(uintptr_t)dst, (int)value, bytes)); }
CUresult CUDAAPI cuMemsetD8(CUdeviceptr dst, unsigned char value, size_t bytes)
    __attribute__((alias("cuMemsetD8_v2")));
CUresult CUDAAPI cuMemsetD8_v2_ptds(CUdeviceptr dst, unsigned char value, size_t bytes)
    __attribute__((alias("cuMemsetD8_v2")));
CUresult CUDAAPI cuMemsetD8Async_v2(CUdeviceptr dst, unsigned char value, size_t bytes, CUstream stream)
{ return map_runtime(cudaMemsetAsync((void *)(uintptr_t)dst, (int)value, bytes, (cudaStream_t)stream)); }
CUresult CUDAAPI cuMemsetD8Async_v2_ptsz(CUdeviceptr dst, unsigned char value, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemsetD8Async_v2")));
CUresult CUDAAPI cuMemsetD8Async(CUdeviceptr dst, unsigned char value, size_t bytes, CUstream stream)
    __attribute__((alias("cuMemsetD8Async_v2")));

CUresult CUDAAPI cuStreamCreate(CUstream *stream, unsigned int flags)
{ return map_runtime(cudaStreamCreateWithFlags((cudaStream_t *)stream, flags)); }
CUresult CUDAAPI cuStreamCreateWithFlags(CUstream *stream, unsigned int flags)
{ return cuStreamCreate(stream, flags); }
CUresult CUDAAPI cuStreamCreateWithPriority(CUstream *stream, unsigned int flags, int priority)
{ return map_runtime(cudaStreamCreateWithPriority((cudaStream_t *)stream, flags, priority)); }
CUresult CUDAAPI cuStreamGetFlags(CUstream stream, unsigned int *flags)
{ return map_runtime(cudaStreamGetFlags((cudaStream_t)stream, flags)); }
CUresult CUDAAPI cuStreamGetPriority(CUstream stream, int *priority)
{ return map_runtime(cudaStreamGetPriority((cudaStream_t)stream, priority)); }
CUresult CUDAAPI cuStreamDestroy_v2(CUstream stream)
{ return map_runtime(cudaStreamDestroy((cudaStream_t)stream)); }
CUresult CUDAAPI cuStreamDestroy(CUstream stream)
    __attribute__((alias("cuStreamDestroy_v2")));
CUresult CUDAAPI cuStreamSynchronize(CUstream stream)
{ return map_runtime(cudaStreamSynchronize((cudaStream_t)stream)); }
CUresult CUDAAPI cuStreamSynchronize_ptsz(CUstream stream)
    __attribute__((alias("cuStreamSynchronize")));
CUresult CUDAAPI cuStreamQuery(CUstream stream)
{ return map_runtime(cudaStreamQuery((cudaStream_t)stream)); }
CUresult CUDAAPI cuStreamQuery_ptsz(CUstream stream)
    __attribute__((alias("cuStreamQuery")));
CUresult CUDAAPI cuStreamWaitEvent(CUstream stream, CUevent event, unsigned int flags)
{ return map_runtime(cudaStreamWaitEvent((cudaStream_t)stream, (cudaEvent_t)event, flags)); }
CUresult CUDAAPI cuStreamWaitEvent_ptsz(CUstream stream, CUevent event, unsigned int flags)
    __attribute__((alias("cuStreamWaitEvent")));

CUresult CUDAAPI cuEventCreate(CUevent *event, unsigned int flags)
{ return map_runtime(cudaEventCreateWithFlags((cudaEvent_t *)event, flags)); }
CUresult CUDAAPI cuEventRecord(CUevent event, CUstream stream)
{ return map_runtime(cudaEventRecord((cudaEvent_t)event, (cudaStream_t)stream)); }
CUresult CUDAAPI cuEventRecord_ptsz(CUevent event, CUstream stream)
    __attribute__((alias("cuEventRecord")));
CUresult CUDAAPI cuEventQuery(CUevent event)
{ return map_runtime(cudaEventQuery((cudaEvent_t)event)); }
CUresult CUDAAPI cuEventSynchronize(CUevent event)
{ return map_runtime(cudaEventSynchronize((cudaEvent_t)event)); }
CUresult CUDAAPI cuEventDestroy_v2(CUevent event)
{ return map_runtime(cudaEventDestroy((cudaEvent_t)event)); }
CUresult CUDAAPI cuEventDestroy(CUevent event)
    __attribute__((alias("cuEventDestroy_v2")));
CUresult CUDAAPI cuEventElapsedTime(float *milliseconds, CUevent start, CUevent end)
{ return map_runtime(cudaEventElapsedTime(milliseconds, (cudaEvent_t)start, (cudaEvent_t)end)); }

CUresult CUDAAPI cuModuleLoadData(CUmodule *module, const void *image)
{
    if (!module || !image)
        return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(corexRemoteModuleLoadData(image, (corexRemoteModule_t *)module));
}
CUresult CUDAAPI cuModuleLoadDataEx(CUmodule *module, const void *image,
                                    unsigned int count, CUjit_option *options,
                                    void **values)
{
    (void)options; (void)values;
    if (count != 0)
        return CUDA_ERROR_NOT_SUPPORTED;
    return cuModuleLoadData(module, image);
}
CUresult CUDAAPI cuModuleUnload(CUmodule module)
{ return map_runtime(corexRemoteModuleUnload((corexRemoteModule_t)module)); }
CUresult CUDAAPI cuModuleGetFunction(CUfunction *function, CUmodule module, const char *name)
{
    if (!function || !module || !name)
        return CUDA_ERROR_INVALID_VALUE;
    cudaKernel_t kernel = NULL;
    cudaError_t result = cudaLibraryGetKernel(&kernel, (cudaLibrary_t)module, name);
    *function = (CUfunction)kernel;
    return map_runtime(result);
}
CUresult CUDAAPI cuModuleGetGlobal_v2(CUdeviceptr *device_pointer, size_t *bytes,
                                      CUmodule module, const char *name)
{
    if (!device_pointer || !bytes || !module || !name)
        return CUDA_ERROR_INVALID_VALUE;
    void *pointer = NULL;
    cudaError_t result = corexRemoteModuleGetGlobal((corexRemoteModule_t)module,
                                                    name, &pointer, bytes);
    *device_pointer = (CUdeviceptr)(uintptr_t)pointer;
    return map_runtime(result);
}
CUresult CUDAAPI cuModuleGetGlobal(CUdeviceptr *device_pointer, size_t *bytes,
                                   CUmodule module, const char *name)
    __attribute__((alias("cuModuleGetGlobal_v2")));

CUresult CUDAAPI cuLaunchKernel(CUfunction function,
                                unsigned int grid_x, unsigned int grid_y, unsigned int grid_z,
                                unsigned int block_x, unsigned int block_y, unsigned int block_z,
                                unsigned int shared_bytes, CUstream stream,
                                void **kernel_params, void **extra)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    cudaError_t result;
    if (extra)
        result = corexRemoteLaunchKernelExtra((const void *)function,
            (dim3){grid_x, grid_y, grid_z}, (dim3){block_x, block_y, block_z},
            shared_bytes, (cudaStream_t)stream, kernel_params, extra);
    else
        result = cudaLaunchKernel((const void *)function,
            (dim3){grid_x, grid_y, grid_z}, (dim3){block_x, block_y, block_z},
            kernel_params, shared_bytes, (cudaStream_t)stream);
    return map_runtime(result);
}
CUresult CUDAAPI cuLaunchKernel_ptsz(CUfunction function,
                                     unsigned int grid_x, unsigned int grid_y, unsigned int grid_z,
                                     unsigned int block_x, unsigned int block_y, unsigned int block_z,
                                     unsigned int shared_bytes, CUstream stream,
                                     void **kernel_params, void **extra)
    __attribute__((alias("cuLaunchKernel")));

