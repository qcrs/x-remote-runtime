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

