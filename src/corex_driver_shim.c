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
#include <limits.h>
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
#undef cuMemsetD16
#undef cuMemsetD16Async
#undef cuMemsetD32
#undef cuMemsetD32Async
#undef cuMemsetD2D8
#undef cuMemsetD2D8Async
#undef cuMemsetD2D16
#undef cuMemsetD2D16Async
#undef cuMemsetD2D32
#undef cuMemsetD2D32Async
#undef cuStreamDestroy
#undef cuEventDestroy
#undef cuModuleGetGlobal
#undef cuFuncSetBlockShape
#undef cuFuncSetSharedSize
#undef cuParamSetSize
#undef cuParamSetf
#undef cuParamSeti
#undef cuParamSetv
#undef cuLaunch
#undef cuLaunchGrid
#undef cuLaunchGridAsync
#undef cuLaunchKernel
#undef cuLaunchKernelEx
#undef cuLaunchCooperativeKernel
#undef cuDeviceGetPCIBusId
#undef cuDeviceGetByPCIBusId
#undef cuDeviceComputeCapability
#undef cuOccupancyMaxActiveBlocksPerMultiprocessor
#undef cuOccupancyMaxActiveBlocksPerMultiprocessorWithFlags
#undef cuOccupancyMaxPotentialBlockSize
#undef cuOccupancyMaxPotentialBlockSizeWithFlags
#undef cuMemAllocAsync
#undef cuMemAllocFromPoolAsync
#undef cuMemFreeAsync
#undef cuMemcpy3D
#undef cuMemcpy3DAsync
#undef cuMemcpy3D_v2
#undef cuMemcpy3DAsync_v2
#undef cuGraphInstantiate
#undef cuGraphInstantiateWithFlags
#undef cuStreamBeginCapture
#undef cuMemcpyAsync
#undef cuLaunchHostFunc
#undef cuStreamAddCallback
#undef cuStreamCopyAttributes
#undef cuStreamGetAttribute
#undef cuStreamSetAttribute
#undef cuStreamGetCaptureInfo
#undef cuStreamGetCtx
#undef cuStreamGetCtx_v2

#define DRIVER_CONTEXT_MAGIC UINT64_C(0x4352584452564358)
#define DRIVER_CONTEXT_STACK 32u

struct CUctx_st {
    uint64_t magic;
    unsigned int flags;
    CUdevice device;
    int live;
    int primary;
    unsigned int api_refcount;
};

static _Thread_local CUcontext g_current_context;
static _Thread_local CUcontext g_context_stack[DRIVER_CONTEXT_STACK];
static _Thread_local unsigned int g_context_depth;
static pthread_mutex_t g_driver_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_driver_initialized;
static CUcontext g_primary_context;
static unsigned int g_primary_refcount;
static unsigned int g_primary_flags;

CUresult CUDAAPI cuStreamGetCtx_ptsz(CUstream stream, CUcontext *out);
CUresult CUDAAPI cuStreamGetCtx_v2_ptsz(CUstream stream, CUcontext *out,
                                         CUgreenCtx *green_context);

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

static CUresult runtime_primary_context_identity(CUcontext *out)
{
    if (!out)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;

    pthread_mutex_lock(&g_driver_init_lock);
    if (valid_context(g_primary_context)) {
        *out = g_primary_context;
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_SUCCESS;
    }
    unsigned int flags = g_primary_flags;
    pthread_mutex_unlock(&g_driver_init_lock);

    CUcontext created = (CUcontext)calloc(1, sizeof(*created));
    if (!created)
        return CUDA_ERROR_OUT_OF_MEMORY;
    created->magic = DRIVER_CONTEXT_MAGIC;
    created->flags = flags;
    created->device = 0;
    created->live = 1;
    created->primary = 1;
    created->api_refcount = 0;

    pthread_mutex_lock(&g_driver_init_lock);
    if (!valid_context(g_primary_context))
        g_primary_context = created;
    else {
        free(created);
        created = g_primary_context;
    }
    *out = created;
    pthread_mutex_unlock(&g_driver_init_lock);
    return CUDA_SUCCESS;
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

CUresult CUDAAPI cuDeviceGetUuid(CUuuid *uuid, CUdevice device)
{
    if (!uuid)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    CorexRemoteDeviceInfo properties;
    int runtime_result = corexRemoteGetDeviceInfo((uint32_t)device, &properties);
    CUresult result = map_runtime((cudaError_t)runtime_result);
    if (result == CUDA_SUCCESS)
        memcpy(uuid->bytes, properties.uuid, sizeof(uuid->bytes));
    return result;
}

CUresult CUDAAPI cuDeviceGetProperties(CUdevprop *prop, CUdevice device)
{
    if (!prop)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    CorexRemoteDeviceInfo properties;
    int runtime_result = corexRemoteGetDeviceInfo((uint32_t)device, &properties);
    CUresult result = map_runtime((cudaError_t)runtime_result);
    if (result != CUDA_SUCCESS)
        return result;
    prop->maxThreadsPerBlock = (int)properties.max_threads_per_block;
    for (size_t i = 0; i < 3; ++i)
        prop->maxThreadsDim[i] = (int)properties.max_threads_dim[i];
    for (size_t i = 0; i < 3; ++i)
        prop->maxGridSize[i] = (int)properties.max_grid_size[i];
    prop->sharedMemPerBlock = (int)properties.shared_mem_per_block;
    prop->totalConstantMemory = (int)properties.total_const_mem;
    prop->SIMDWidth = (int)properties.warp_size;
    prop->memPitch = (int)properties.mem_pitch;
    prop->regsPerBlock = (int)properties.regs_per_block;
    prop->clockRate = (int)properties.clock_rate;
    prop->textureAlign = (int)properties.texture_alignment;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuMemAllocManaged(CUdeviceptr *dptr, size_t bytesize,
                                   unsigned int flags)
{
    (void)bytesize;
    (void)flags;
    if (!dptr)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult initialized = require_init();
    if (initialized != CUDA_SUCCESS)
        return initialized;
    return CUDA_ERROR_NOT_SUPPORTED;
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

CUresult CUDAAPI cuDeviceComputeCapability(int *major, int *minor, CUdevice device)
{
    if (!major || !minor)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    int major_value = 0;
    int minor_value = 0;
    cudaError_t result = cudaDeviceGetAttribute(
        &major_value, cudaDevAttrComputeCapabilityMajor, (int)device);
    if (result != cudaSuccess)
        return map_runtime(result);
    result = cudaDeviceGetAttribute(
        &minor_value, cudaDevAttrComputeCapabilityMinor, (int)device);
    if (result != cudaSuccess)
        return map_runtime(result);
    *major = major_value;
    *minor = minor_value;
    return CUDA_SUCCESS;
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
        created->primary = 1;
        created->api_refcount = 0;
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
    CUcontext context = g_primary_context;
    if (--g_primary_refcount != 0 || context->api_refcount != 0) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_SUCCESS;
    }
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
    *active = valid_context(g_primary_context) &&
              (g_primary_refcount != 0 || g_primary_context->api_refcount != 0);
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
    context->api_refcount = 1;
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

CUresult CUDAAPI cuCtxAttach(CUcontext *out, unsigned int flags)
{
    if (!out || flags != 0)
        return CUDA_ERROR_INVALID_VALUE;
    if (!valid_context(g_current_context))
        return CUDA_ERROR_INVALID_CONTEXT;
    pthread_mutex_lock(&g_driver_init_lock);
    if (!valid_context(g_current_context)) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_ERROR_INVALID_CONTEXT;
    }
    if (g_current_context->api_refcount == UINT_MAX) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_ERROR_OUT_OF_MEMORY;
    }
    g_current_context->api_refcount++;
    *out = g_current_context;
    pthread_mutex_unlock(&g_driver_init_lock);
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuCtxDetach(CUcontext context)
{
    if (!valid_context(context) || g_current_context != context)
        return CUDA_ERROR_INVALID_CONTEXT;
    pthread_mutex_lock(&g_driver_init_lock);
    if (!valid_context(context) || context->api_refcount == 0 ||
        g_current_context != context) {
        pthread_mutex_unlock(&g_driver_init_lock);
        return CUDA_ERROR_INVALID_CONTEXT;
    }
    context->api_refcount--;
    int destroy = context->api_refcount == 0 &&
                  (!context->primary || g_primary_refcount == 0);
    if (destroy && context->primary && g_primary_context == context)
        g_primary_context = NULL;
    pthread_mutex_unlock(&g_driver_init_lock);
    return destroy ? cuCtxDestroy_v2(context) : CUDA_SUCCESS;
}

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
        runtime_result = corexRemotePointerGetSyncMemops(
            (const void *)(uintptr_t)ptr, (unsigned int *)data);
        return map_runtime(runtime_result);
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

CUresult CUDAAPI cuPointerSetAttribute(const void *value,
                                        CUpointer_attribute attribute,
                                        CUdeviceptr ptr)
{
    if (!value || !ptr)
        return CUDA_ERROR_INVALID_VALUE;
    if (attribute != CU_POINTER_ATTRIBUTE_SYNC_MEMOPS)
        return CUDA_ERROR_INVALID_VALUE;
    unsigned int sync_memops = *(const unsigned int *)value;
    if (sync_memops > 1)
        return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(corexRemotePointerSetSyncMemops(
        (const void *)(uintptr_t)ptr, sync_memops));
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

#include "corex_driver_extended.inc"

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
    PROC("cuDeviceGetName", cuDeviceGetName);
    PROC("cuDeviceGetUuid", cuDeviceGetUuid);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    PROC("cuDeviceGetProperties", cuDeviceGetProperties);
#pragma GCC diagnostic pop
    PROC("cuMemAllocManaged", cuMemAllocManaged);
    PROC("cuDeviceTotalMem", cuDeviceTotalMem_v2);
    PROC("cuDeviceTotalMem_v2", cuDeviceTotalMem_v2);
    PROC("cuDeviceGetAttribute", cuDeviceGetAttribute);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    PROC("cuDeviceComputeCapability", cuDeviceComputeCapability);
#pragma GCC diagnostic pop
    PROC("cuDevicePrimaryCtxRetain", cuDevicePrimaryCtxRetain);
    PROC("cuDevicePrimaryCtxRelease", cuDevicePrimaryCtxRelease);
    PROC("cuDevicePrimaryCtxGetState", cuDevicePrimaryCtxGetState);
    PROC("cuDevicePrimaryCtxReset", cuDevicePrimaryCtxReset);
    PROC("cuDevicePrimaryCtxSetFlags", cuDevicePrimaryCtxSetFlags);
    PROC("cuCtxCreate", cuCtxCreate_v2); PROC("cuCtxDestroy", cuCtxDestroy_v2);
    PROC("cuCtxCreate_v2", cuCtxCreate_v2); PROC("cuCtxDestroy_v2", cuCtxDestroy_v2);
    PROC("cuCtxSetCurrent", cuCtxSetCurrent); PROC("cuCtxGetCurrent", cuCtxGetCurrent);
    PROC("cuCtxPushCurrent", cuCtxPushCurrent_v2); PROC("cuCtxPopCurrent", cuCtxPopCurrent_v2);
    PROC("cuCtxPushCurrent_v2", cuCtxPushCurrent_v2);
    PROC("cuCtxPopCurrent_v2", cuCtxPopCurrent_v2);
    PROC("cuCtxSynchronize", cuCtxSynchronize);
    PROC("cuCtxGetApiVersion", cuCtxGetApiVersion);
    PROC("cuCtxGetCacheConfig", cuCtxGetCacheConfig);
    PROC("cuCtxGetDevice", cuCtxGetDevice); PROC("cuCtxGetFlags", cuCtxGetFlags);
    PROC("cuCtxGetLimit", cuCtxGetLimit);
    PROC("cuCtxGetSharedMemConfig", cuCtxGetSharedMemConfig);
    PROC("cuCtxGetStreamPriorityRange", cuCtxGetStreamPriorityRange);
    PROC("cuCtxSetCacheConfig", cuCtxSetCacheConfig);
    PROC("cuCtxSetLimit", cuCtxSetLimit);
    PROC("cuCtxSetSharedMemConfig", cuCtxSetSharedMemConfig);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    PROC("cuCtxAttach", cuCtxAttach); PROC("cuCtxDetach", cuCtxDetach);
#pragma GCC diagnostic pop
    PROC("cuMemAlloc", cuMemAlloc_v2); PROC("cuMemAlloc_v2", cuMemAlloc_v2);
    PROC("cuMemFree", cuMemFree_v2); PROC("cuMemFree_v2", cuMemFree_v2);
    PROC("cuMemAllocPitch", cuMemAllocPitch_v2);
    PROC("cuMemAllocPitch_v2", cuMemAllocPitch_v2);
    PROC("cuMemGetInfo", cuMemGetInfo_v2); PROC("cuMemGetInfo_v2", cuMemGetInfo_v2);
    PROC("cuMemGetAddressRange", cuMemGetAddressRange_v2);
    PROC("cuMemGetAddressRange_v2", cuMemGetAddressRange_v2);
    PROC("cuMemcpy", cuMemcpy); PROC("cuMemcpyHtoD", cuMemcpyHtoD_v2);
    PROC("cuMemcpyHtoD_v2", cuMemcpyHtoD_v2);
    PROC("cuMemcpyDtoH", cuMemcpyDtoH_v2); PROC("cuMemcpyDtoH_v2", cuMemcpyDtoH_v2);
    PROC("cuMemcpyDtoD", cuMemcpyDtoD_v2); PROC("cuMemcpyDtoD_v2", cuMemcpyDtoD_v2);
    PROC("cuMemcpyHtoDAsync", cuMemcpyHtoDAsync_v2);
    PROC("cuMemcpyHtoDAsync_v2", cuMemcpyHtoDAsync_v2);
    PROC("cuMemcpyDtoHAsync", cuMemcpyDtoHAsync_v2);
    PROC("cuMemcpyDtoHAsync_v2", cuMemcpyDtoHAsync_v2);
    PROC("cuMemcpyDtoDAsync", cuMemcpyDtoDAsync_v2);
    PROC("cuMemcpyDtoDAsync_v2", cuMemcpyDtoDAsync_v2);
    PROC("cuMemcpy2D", cuMemcpy2D); PROC("cuMemcpy2D_v2", cuMemcpy2D_v2);
    PROC("cuMemcpy2DUnaligned", cuMemcpy2DUnaligned);
    PROC("cuMemcpy2DUnaligned_v2", cuMemcpy2DUnaligned_v2);
    PROC("cuMemcpy2DAsync", cuMemcpy2DAsync_v2);
    PROC("cuMemcpy2DAsync_v2", cuMemcpy2DAsync_v2);
    PROC("cuMemsetD8", cuMemsetD8_v2);
    PROC("cuMemsetD8_v2", cuMemsetD8_v2);
    PROC("cuMemsetD8Async", cuMemsetD8Async);
    PROC("cuMemsetD8Async_v2", cuMemsetD8Async);
    PROC("cuMemsetD8Async_v2_ptsz", cuMemsetD8Async);
    PROC("cuMemsetD8_v2_ptds", cuMemsetD8_v2);
    PROC("cuMemsetD16", cuMemsetD16_v2);
    PROC("cuMemsetD16_v2", cuMemsetD16_v2);
    PROC("cuMemsetD16_v2_ptds", cuMemsetD16_v2);
    PROC("cuMemsetD16Async", cuMemsetD16Async);
    PROC("cuMemsetD16Async_ptsz", cuMemsetD16Async);
    PROC("cuMemsetD32", cuMemsetD32_v2);
    PROC("cuMemsetD32_v2", cuMemsetD32_v2);
    PROC("cuMemsetD32_v2_ptds", cuMemsetD32_v2);
    PROC("cuMemsetD32Async", cuMemsetD32Async);
    PROC("cuMemsetD32Async_ptsz", cuMemsetD32Async);
    PROC("cuMemsetD2D8", cuMemsetD2D8_v2);
    PROC("cuMemsetD2D8_v2", cuMemsetD2D8_v2);
    PROC("cuMemsetD2D8_v2_ptds", cuMemsetD2D8_v2);
    PROC("cuMemsetD2D8Async", cuMemsetD2D8Async);
    PROC("cuMemsetD2D8Async_ptsz", cuMemsetD2D8Async);
    PROC("cuMemsetD2D16", cuMemsetD2D16_v2);
    PROC("cuMemsetD2D16_v2", cuMemsetD2D16_v2);
    PROC("cuMemsetD2D16_v2_ptds", cuMemsetD2D16_v2);
    PROC("cuMemsetD2D16Async", cuMemsetD2D16Async);
    PROC("cuMemsetD2D16Async_ptsz", cuMemsetD2D16Async);
    PROC("cuMemsetD2D32", cuMemsetD2D32_v2);
    PROC("cuMemsetD2D32_v2", cuMemsetD2D32_v2);
    PROC("cuMemsetD2D32_v2_ptds", cuMemsetD2D32_v2);
    PROC("cuMemsetD2D32Async", cuMemsetD2D32Async);
    PROC("cuMemsetD2D32Async_ptsz", cuMemsetD2D32Async);
    PROC("cuMemHostAlloc", cuMemHostAlloc); PROC("cuMemAllocHost", cuMemAllocHost_v2);
    PROC("cuMemAllocHost_v2", cuMemAllocHost_v2);
    PROC("cuMemFreeHost", cuMemFreeHost); PROC("cuMemHostRegister", cuMemHostRegister_v2);
    PROC("cuMemHostRegister_v2", cuMemHostRegister_v2);
    PROC("cuMemHostUnregister", cuMemHostUnregister);
    PROC("cuMemHostGetDevicePointer", cuMemHostGetDevicePointer_v2);
    PROC("cuMemHostGetDevicePointer_v2", cuMemHostGetDevicePointer_v2);
    PROC("cuMemHostGetFlags", cuMemHostGetFlags);
    PROC("cuPointerGetAttribute", cuPointerGetAttribute);
    PROC("cuPointerGetAttributes", cuPointerGetAttributes);
    PROC("cuPointerSetAttribute", cuPointerSetAttribute);
    PROC("cuStreamCreate", cuStreamCreate); PROC("cuStreamCreateWithFlags", cuStreamCreate);
    PROC("cuStreamCreateWithPriority", cuStreamCreateWithPriority);
    PROC("cuStreamGetFlags", cuStreamGetFlags);
    PROC("cuStreamGetPriority", cuStreamGetPriority);
    PROC("cuStreamGetCtx", cuStreamGetCtx);
    PROC("cuStreamGetCtx_ptsz", cuStreamGetCtx_ptsz);
    PROC("cuStreamGetCtx_v2", cuStreamGetCtx_v2);
    PROC("cuStreamGetCtx_v2_ptsz", cuStreamGetCtx_v2_ptsz);
    PROC("cuStreamDestroy", cuStreamDestroy_v2); PROC("cuStreamDestroy_v2", cuStreamDestroy_v2);
    PROC("cuStreamSynchronize", cuStreamSynchronize);
    PROC("cuStreamSynchronize_ptsz", cuStreamSynchronize);
    PROC("cuStreamQuery", cuStreamQuery); PROC("cuStreamQuery_ptsz", cuStreamQuery);
    PROC("cuStreamWaitEvent", cuStreamWaitEvent);
    PROC("cuStreamWaitEvent_ptsz", cuStreamWaitEvent);
    PROC("cuEventCreate", cuEventCreate); PROC("cuEventRecord", cuEventRecord);
    PROC("cuEventRecord_ptsz", cuEventRecord);
    PROC("cuEventQuery", cuEventQuery); PROC("cuEventSynchronize", cuEventSynchronize);
    PROC("cuEventElapsedTime", cuEventElapsedTime); PROC("cuEventDestroy", cuEventDestroy_v2);
    PROC("cuEventDestroy_v2", cuEventDestroy_v2);
    PROC("cuModuleLoad", cuModuleLoad); PROC("cuModuleLoadData", cuModuleLoadData);
    PROC("cuModuleLoadDataEx", cuModuleLoadDataEx); PROC("cuModuleLoadFatBinary", cuModuleLoadFatBinary);
    PROC("cuModuleUnload", cuModuleUnload); PROC("cuModuleGetFunction", cuModuleGetFunction);
    PROC("cuModuleGetGlobal", cuModuleGetGlobal_v2);
    PROC("cuModuleGetGlobal_v2", cuModuleGetGlobal_v2);
    PROC("cuFuncGetAttribute", cuFuncGetAttribute);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    PROC("cuFuncSetBlockShape", cuFuncSetBlockShape);
    PROC("cuFuncSetSharedSize", cuFuncSetSharedSize);
    PROC("cuParamSetSize", cuParamSetSize);
    PROC("cuParamSetf", cuParamSetf);
    PROC("cuParamSeti", cuParamSeti);
    PROC("cuParamSetv", cuParamSetv);
    PROC("cuLaunch", cuLaunch);
    PROC("cuLaunchGrid", cuLaunchGrid);
    PROC("cuLaunchGridAsync", cuLaunchGridAsync);
#pragma GCC diagnostic pop
    PROC("cuLaunchKernel", cuLaunchKernel); PROC("cuLaunchKernel_ptsz", cuLaunchKernel);
    PROC("cuLaunchKernelEx", cuLaunchKernelEx);
    PROC("cuLaunchCooperativeKernel", cuLaunchCooperativeKernel);
    PROC("cuDeviceGetByPCIBusId", cuDeviceGetByPCIBusId);
    PROC("cuDeviceGetPCIBusId", cuDeviceGetPCIBusId);
    PROC("cuOccupancyMaxActiveBlocksPerMultiprocessor", cuOccupancyMaxActiveBlocksPerMultiprocessor);
    PROC("cuOccupancyMaxActiveBlocksPerMultiprocessorWithFlags", cuOccupancyMaxActiveBlocksPerMultiprocessorWithFlags);
    PROC("cuOccupancyMaxPotentialBlockSize", cuOccupancyMaxPotentialBlockSize);
    PROC("cuOccupancyMaxPotentialBlockSizeWithFlags", cuOccupancyMaxPotentialBlockSizeWithFlags);
    PROC("cuMemcpy3D", cuMemcpy3D_v2); PROC("cuMemcpy3D_v2", cuMemcpy3D_v2);
    PROC("cuMemcpy3DAsync", cuMemcpy3DAsync_v2);
    PROC("cuMemcpy3DAsync_v2", cuMemcpy3DAsync_v2);
    PROC("cuMemcpy2DAsync_v2_ptsz", cuMemcpy2DAsync_v2);
    PROC("cuMemcpyHtoDAsync_v2_ptsz", cuMemcpyHtoDAsync_v2);
    PROC("cuMemcpyDtoHAsync_v2_ptsz", cuMemcpyDtoHAsync_v2);
    PROC("cuMemcpyDtoDAsync_v2_ptsz", cuMemcpyDtoDAsync_v2);
    PROC("cuDeviceGetDefaultMemPool", cuDeviceGetDefaultMemPool);
    PROC("cuDeviceGetMemPool", cuDeviceGetMemPool);
    PROC("cuDeviceSetMemPool", cuDeviceSetMemPool);
    PROC("cuMemPoolCreate", cuMemPoolCreate); PROC("cuMemPoolDestroy", cuMemPoolDestroy);
    PROC("cuMemPoolTrimTo", cuMemPoolTrimTo);
    PROC("cuMemPoolGetAttribute", cuMemPoolGetAttribute);
    PROC("cuMemPoolSetAttribute", cuMemPoolSetAttribute);
    PROC("cuMemPoolGetAccess", cuMemPoolGetAccess);
    PROC("cuMemPoolSetAccess", cuMemPoolSetAccess);
    PROC("cuMemPoolExportToShareableHandle", cuMemPoolExportToShareableHandle);
    PROC("cuMemPoolImportFromShareableHandle", cuMemPoolImportFromShareableHandle);
    PROC("cuMemPoolExportPointer", cuMemPoolExportPointer);
    PROC("cuMemPoolImportPointer", cuMemPoolImportPointer);
    PROC("cuMemAllocAsync", cuMemAllocAsync);
    PROC("cuMemAllocFromPoolAsync", cuMemAllocFromPoolAsync);
    PROC("cuMemFreeAsync", cuMemFreeAsync);
    PROC("cuGraphCreate", cuGraphCreate); PROC("cuGraphDestroy", cuGraphDestroy);
    PROC("cuGraphAddEmptyNode", cuGraphAddEmptyNode);
    PROC("cuGraphAddKernelNode", cuGraphAddKernelNode);
    PROC("cuGraphKernelNodeGetParams", cuGraphKernelNodeGetParams);
    PROC("cuGraphKernelNodeSetParams", cuGraphKernelNodeSetParams);
    PROC("cuGraphExecKernelNodeSetParams", cuGraphExecKernelNodeSetParams);
    PROC("cuGraphAddMemcpyNode", cuGraphAddMemcpyNode);
    PROC("cuGraphMemcpyNodeGetParams", cuGraphMemcpyNodeGetParams);
    PROC("cuGraphMemcpyNodeSetParams", cuGraphMemcpyNodeSetParams);
    PROC("cuGraphExecMemcpyNodeSetParams", cuGraphExecMemcpyNodeSetParams);
    PROC("cuGraphAddMemsetNode", cuGraphAddMemsetNode);
    PROC("cuGraphMemsetNodeGetParams", cuGraphMemsetNodeGetParams);
    PROC("cuGraphMemsetNodeSetParams", cuGraphMemsetNodeSetParams);
    PROC("cuGraphExecMemsetNodeSetParams", cuGraphExecMemsetNodeSetParams);
    PROC("cuGraphGetNodes", cuGraphGetNodes); PROC("cuGraphGetRootNodes", cuGraphGetRootNodes);
    PROC("cuGraphGetEdges", cuGraphGetEdges); PROC("cuGraphNodeGetType", cuGraphNodeGetType);
    PROC("cuGraphNodeGetDependencies", cuGraphNodeGetDependencies);
    PROC("cuGraphNodeGetDependentNodes", cuGraphNodeGetDependentNodes);
    PROC("cuGraphAddDependencies", cuGraphAddDependencies);
    PROC("cuGraphRemoveDependencies", cuGraphRemoveDependencies);
    PROC("cuGraphDestroyNode", cuGraphDestroyNode);
    PROC("cuGraphInstantiate", cuGraphInstantiate);
    PROC("cuGraphInstantiateWithFlags", cuGraphInstantiateWithFlags);
    PROC("cuGraphExecDestroy", cuGraphExecDestroy); PROC("cuGraphLaunch", cuGraphLaunch);
    PROC("cuGraphNodeSetEnabled", cuGraphNodeSetEnabled);
    PROC("cuGraphNodeGetEnabled", cuGraphNodeGetEnabled);
    PROC("cuGraphClone", cuGraphClone); PROC("cuGraphNodeFindInClone", cuGraphNodeFindInClone);
    PROC("cuGraphExecUpdate", cuGraphExecUpdate);
    PROC("cuGraphAddEventRecordNode", cuGraphAddEventRecordNode);
    PROC("cuGraphAddEventWaitNode", cuGraphAddEventWaitNode);
    PROC("cuGraphEventRecordNodeGetEvent", cuGraphEventRecordNodeGetEvent);
    PROC("cuGraphEventWaitNodeGetEvent", cuGraphEventWaitNodeGetEvent);
    PROC("cuGraphEventRecordNodeSetEvent", cuGraphEventRecordNodeSetEvent);
    PROC("cuGraphEventWaitNodeSetEvent", cuGraphEventWaitNodeSetEvent);
    PROC("cuGraphExecEventRecordNodeSetEvent", cuGraphExecEventRecordNodeSetEvent);
    PROC("cuGraphExecEventWaitNodeSetEvent", cuGraphExecEventWaitNodeSetEvent);
    PROC("cuGraphAddChildGraphNode", cuGraphAddChildGraphNode);
    PROC("cuGraphChildGraphNodeGetGraph", cuGraphChildGraphNodeGetGraph);
    PROC("cuGraphExecChildGraphNodeSetParams", cuGraphExecChildGraphNodeSetParams);
    PROC("cuGraphAddHostNode", cuGraphAddHostNode);
    PROC("cuGraphHostNodeGetParams", cuGraphHostNodeGetParams);
    PROC("cuGraphHostNodeSetParams", cuGraphHostNodeSetParams);
    PROC("cuGraphExecHostNodeSetParams", cuGraphExecHostNodeSetParams);
    PROC("cuGraphAddMemAllocNode", cuGraphAddMemAllocNode);
    PROC("cuGraphAddMemFreeNode", cuGraphAddMemFreeNode);
    PROC("cuGraphMemAllocNodeGetParams", cuGraphMemAllocNodeGetParams);
    PROC("cuGraphMemFreeNodeGetParams", cuGraphMemFreeNodeGetParams);
    PROC("cuGraphUpload", cuGraphUpload); PROC("cuGraphDebugDotPrint", cuGraphDebugDotPrint);
    PROC("cuStreamBeginCapture", cuStreamBeginCapture);
    PROC("cuStreamBeginCapture_v2", cuStreamBeginCapture_v2);
    PROC("cuStreamBeginCapture_ptsz", cuStreamBeginCapture_ptsz);
    PROC("cuStreamEndCapture", cuStreamEndCapture);
    PROC("cuStreamIsCapturing", cuStreamIsCapturing);
    PROC("cuStreamBeginCaptureToGraph", cuStreamBeginCaptureToGraph);
    PROC("cuStreamUpdateCaptureDependencies", cuStreamUpdateCaptureDependencies);
    PROC("cuThreadExchangeStreamCaptureMode", cuThreadExchangeStreamCaptureMode);
    PROC("cuDeviceCanAccessPeer", cuDeviceCanAccessPeer);
    PROC("cuDeviceGraphMemTrim", cuDeviceGraphMemTrim);
    PROC("cuDeviceGetGraphMemAttribute", cuDeviceGetGraphMemAttribute);
    PROC("cuDeviceSetGraphMemAttribute", cuDeviceSetGraphMemAttribute);
    PROC("cuFuncSetAttribute", cuFuncSetAttribute);
    PROC("cuFuncSetCacheConfig", cuFuncSetCacheConfig);
    PROC("cuFuncSetSharedMemConfig", cuFuncSetSharedMemConfig);
    PROC("cuIpcGetMemHandle", cuIpcGetMemHandle);
    PROC("cuIpcOpenMemHandle", cuIpcOpenMemHandle);
    PROC("cuIpcCloseMemHandle", cuIpcCloseMemHandle);
    PROC("cuLibraryLoadData", cuLibraryLoadData);
    PROC("cuLibraryLoadFromFile", cuLibraryLoadFromFile);
    PROC("cuLibraryUnload", cuLibraryUnload);
    PROC("cuLibraryGetKernel", cuLibraryGetKernel);
    PROC("cuLibraryGetKernelCount", cuLibraryGetKernelCount);
    PROC("cuLibraryEnumerateKernels", cuLibraryEnumerateKernels);
    PROC("cuLibraryGetModule", cuLibraryGetModule);
    PROC("cuKernelGetFunction", cuKernelGetFunction);
    PROC("cuKernelGetLibrary", cuKernelGetLibrary);
    PROC("cuKernelGetAttribute", cuKernelGetAttribute);
    PROC("cuKernelSetAttribute", cuKernelSetAttribute);
    PROC("cuKernelSetCacheConfig", cuKernelSetCacheConfig);
    PROC("cuKernelGetName", cuKernelGetName);
    PROC("cuKernelGetParamInfo", cuKernelGetParamInfo);
    PROC("cuMemcpyAsync", cuMemcpyAsync);
    PROC("cuLaunchHostFunc", cuLaunchHostFunc);
    PROC("cuStreamAddCallback", cuStreamAddCallback);
    PROC("cuStreamCopyAttributes", cuStreamCopyAttributes);
    PROC("cuStreamGetAttribute", cuStreamGetAttribute);
    PROC("cuStreamSetAttribute", cuStreamSetAttribute);
    PROC("cuStreamGetCaptureInfo", cuStreamGetCaptureInfo);
    PROC("cuStreamGetCaptureInfo_v2", cuStreamGetCaptureInfo_v2);
    PROC("cuGetErrorName", cuGetErrorName); PROC("cuGetErrorString", cuGetErrorString);
    PROC("cuGetProcAddress", cuGetProcAddress);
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

CUresult CUDAAPI cuMemsetD16_v2(CUdeviceptr dst, unsigned short value, size_t count)
{ return map_runtime(corexRemoteMemsetElements((void *)(uintptr_t)dst, 2, value, count, NULL, 0)); }
CUresult CUDAAPI cuMemsetD16(CUdeviceptr dst, unsigned short value, unsigned int count)
{ return cuMemsetD16_v2(dst, value, count); }
CUresult CUDAAPI cuMemsetD16_v2_ptds(CUdeviceptr dst, unsigned short value, size_t count)
    __attribute__((alias("cuMemsetD16_v2")));
CUresult CUDAAPI cuMemsetD16Async(CUdeviceptr dst, unsigned short value,
                                  size_t count, CUstream stream)
{ return map_runtime(corexRemoteMemsetElements((void *)(uintptr_t)dst, 2, value, count, (cudaStream_t)stream, 1)); }
CUresult CUDAAPI cuMemsetD16Async_ptsz(CUdeviceptr dst, unsigned short value,
                                       size_t count, CUstream stream)
    __attribute__((alias("cuMemsetD16Async")));

CUresult CUDAAPI cuMemsetD32_v2(CUdeviceptr dst, unsigned int value, size_t count)
{ return map_runtime(corexRemoteMemsetElements((void *)(uintptr_t)dst, 4, value, count, NULL, 0)); }
CUresult CUDAAPI cuMemsetD32(CUdeviceptr dst, unsigned int value, unsigned int count)
{ return cuMemsetD32_v2(dst, value, count); }
CUresult CUDAAPI cuMemsetD32_v2_ptds(CUdeviceptr dst, unsigned int value, size_t count)
    __attribute__((alias("cuMemsetD32_v2")));
CUresult CUDAAPI cuMemsetD32Async(CUdeviceptr dst, unsigned int value,
                                  size_t count, CUstream stream)
{ return map_runtime(corexRemoteMemsetElements((void *)(uintptr_t)dst, 4, value, count, (cudaStream_t)stream, 1)); }
CUresult CUDAAPI cuMemsetD32Async_ptsz(CUdeviceptr dst, unsigned int value,
                                       size_t count, CUstream stream)
    __attribute__((alias("cuMemsetD32Async")));

CUresult CUDAAPI cuMemsetD2D8_v2(CUdeviceptr dst, size_t pitch, unsigned char value,
                                size_t width, size_t height)
{ return map_runtime(cudaMemset2D((void *)(uintptr_t)dst, pitch, value, width, height)); }
CUresult CUDAAPI cuMemsetD2D8(CUdeviceptr dst, unsigned int pitch, unsigned char value,
                             unsigned int width, unsigned int height)
{ return cuMemsetD2D8_v2(dst, pitch, value, width, height); }
CUresult CUDAAPI cuMemsetD2D8_v2_ptds(CUdeviceptr dst, size_t pitch,
                                      unsigned char value, size_t width, size_t height)
    __attribute__((alias("cuMemsetD2D8_v2")));
CUresult CUDAAPI cuMemsetD2D8Async(CUdeviceptr dst, size_t pitch, unsigned char value,
                                   size_t width, size_t height, CUstream stream)
{ return map_runtime(cudaMemset2DAsync((void *)(uintptr_t)dst, pitch, value, width, height, (cudaStream_t)stream)); }
CUresult CUDAAPI cuMemsetD2D8Async_ptsz(CUdeviceptr dst, size_t pitch,
                                        unsigned char value, size_t width,
                                        size_t height, CUstream stream)
    __attribute__((alias("cuMemsetD2D8Async")));

CUresult CUDAAPI cuMemsetD2D16_v2(CUdeviceptr dst, size_t pitch, unsigned short value,
                                 size_t width, size_t height)
{ return map_runtime(corexRemoteMemset2DElements((void *)(uintptr_t)dst, pitch, 2, value, width, height, NULL, 0)); }
CUresult CUDAAPI cuMemsetD2D16(CUdeviceptr dst, unsigned int pitch, unsigned short value,
                              unsigned int width, unsigned int height)
{ return cuMemsetD2D16_v2(dst, pitch, value, width, height); }
CUresult CUDAAPI cuMemsetD2D16_v2_ptds(CUdeviceptr dst, size_t pitch,
                                       unsigned short value, size_t width, size_t height)
    __attribute__((alias("cuMemsetD2D16_v2")));
CUresult CUDAAPI cuMemsetD2D16Async(CUdeviceptr dst, size_t pitch,
                                    unsigned short value, size_t width,
                                    size_t height, CUstream stream)
{ return map_runtime(corexRemoteMemset2DElements((void *)(uintptr_t)dst, pitch, 2, value, width, height, (cudaStream_t)stream, 1)); }
CUresult CUDAAPI cuMemsetD2D16Async_ptsz(CUdeviceptr dst, size_t pitch,
                                         unsigned short value, size_t width,
                                         size_t height, CUstream stream)
    __attribute__((alias("cuMemsetD2D16Async")));

CUresult CUDAAPI cuMemsetD2D32_v2(CUdeviceptr dst, size_t pitch, unsigned int value,
                                 size_t width, size_t height)
{ return map_runtime(corexRemoteMemset2DElements((void *)(uintptr_t)dst, pitch, 4, value, width, height, NULL, 0)); }
CUresult CUDAAPI cuMemsetD2D32(CUdeviceptr dst, unsigned int pitch, unsigned int value,
                              unsigned int width, unsigned int height)
{ return cuMemsetD2D32_v2(dst, pitch, value, width, height); }
CUresult CUDAAPI cuMemsetD2D32_v2_ptds(CUdeviceptr dst, size_t pitch,
                                       unsigned int value, size_t width, size_t height)
    __attribute__((alias("cuMemsetD2D32_v2")));
CUresult CUDAAPI cuMemsetD2D32Async(CUdeviceptr dst, size_t pitch,
                                    unsigned int value, size_t width,
                                    size_t height, CUstream stream)
{ return map_runtime(corexRemoteMemset2DElements((void *)(uintptr_t)dst, pitch, 4, value, width, height, (cudaStream_t)stream, 1)); }
CUresult CUDAAPI cuMemsetD2D32Async_ptsz(CUdeviceptr dst, size_t pitch,
                                         unsigned int value, size_t width,
                                         size_t height, CUstream stream)
    __attribute__((alias("cuMemsetD2D32Async")));

CUresult CUDAAPI cuStreamCreate(CUstream *stream, unsigned int flags)
{
    if (!stream)
        return CUDA_ERROR_INVALID_VALUE;
    cudaStream_t created = NULL;
    cudaError_t result = cudaStreamCreateWithFlags(&created, flags);
    if (result != cudaSuccess)
        return map_runtime(result);
    if (valid_context(g_current_context)) {
        result = corexRemoteStreamSetDriverContext(created, g_current_context);
        if (result != cudaSuccess) {
            (void)cudaStreamDestroy(created);
            return map_runtime(result);
        }
    }
    *stream = (CUstream)created;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuStreamCreateWithFlags(CUstream *stream, unsigned int flags)
{ return cuStreamCreate(stream, flags); }
CUresult CUDAAPI cuStreamCreateWithPriority(CUstream *stream, unsigned int flags, int priority)
{
    if (!stream)
        return CUDA_ERROR_INVALID_VALUE;
    cudaStream_t created = NULL;
    cudaError_t result = cudaStreamCreateWithPriority(&created, flags, priority);
    if (result != cudaSuccess)
        return map_runtime(result);
    if (valid_context(g_current_context)) {
        result = corexRemoteStreamSetDriverContext(created, g_current_context);
        if (result != cudaSuccess) {
            (void)cudaStreamDestroy(created);
            return map_runtime(result);
        }
    }
    *stream = (CUstream)created;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuStreamGetFlags(CUstream stream, unsigned int *flags)
{ return map_runtime(cudaStreamGetFlags((cudaStream_t)stream, flags)); }
CUresult CUDAAPI cuStreamGetPriority(CUstream stream, int *priority)
{ return map_runtime(cudaStreamGetPriority((cudaStream_t)stream, priority)); }
CUresult CUDAAPI cuStreamGetCtx(CUstream stream, CUcontext *out)
{
    if (!out)
        return CUDA_ERROR_INVALID_VALUE;
    if (stream == NULL || stream == CU_STREAM_LEGACY ||
        stream == CU_STREAM_PER_THREAD) {
        if (!valid_context(g_current_context))
            return CUDA_ERROR_INVALID_CONTEXT;
        *out = g_current_context;
        return CUDA_SUCCESS;
    }
    void *owner = NULL;
    cudaError_t result = corexRemoteStreamGetDriverContext(
        (cudaStream_t)stream, &owner);
    if (result != cudaSuccess)
        return map_runtime(result);
    if (owner) {
        if (!valid_context((CUcontext)owner))
            return CUDA_ERROR_INVALID_CONTEXT;
        *out = (CUcontext)owner;
        return CUDA_SUCCESS;
    }
    return runtime_primary_context_identity(out);
}
CUresult CUDAAPI cuStreamGetCtx_v2(CUstream stream, CUcontext *out,
                                    CUgreenCtx *green_context)
{
    if (!out || !green_context)
        return CUDA_ERROR_INVALID_VALUE;
    CUcontext context = NULL;
    CUresult result = cuStreamGetCtx(stream, &context);
    if (result != CUDA_SUCCESS)
        return result;
    *out = context;
    *green_context = NULL;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuStreamGetCtx_ptsz(CUstream stream, CUcontext *out)
    __attribute__((alias("cuStreamGetCtx")));
CUresult CUDAAPI cuStreamGetCtx_v2_ptsz(CUstream stream, CUcontext *out,
                                        CUgreenCtx *green_context)
    __attribute__((alias("cuStreamGetCtx_v2")));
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

CUresult CUDAAPI cuLaunchKernelEx(const CUlaunchConfig *config, CUfunction function,
                                  void **kernel_params, void **extra)
{
    if (!config || (config->numAttrs && !config->attrs))
        return CUDA_ERROR_INVALID_VALUE;
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    for (unsigned int i = 0; i < config->numAttrs; ++i)
        if (config->attrs[i].id != CU_LAUNCH_ATTRIBUTE_IGNORE)
            return CUDA_ERROR_NOT_SUPPORTED;

    cudaError_t result;
    if (extra)
        result = corexRemoteLaunchKernelExtra((const void *)function,
            (dim3){config->gridDimX, config->gridDimY, config->gridDimZ},
            (dim3){config->blockDimX, config->blockDimY, config->blockDimZ},
            config->sharedMemBytes, (cudaStream_t)config->hStream,
            kernel_params, extra);
    else
        result = cudaLaunchKernel((const void *)function,
            (dim3){config->gridDimX, config->gridDimY, config->gridDimZ},
            (dim3){config->blockDimX, config->blockDimY, config->blockDimZ},
            kernel_params, config->sharedMemBytes,
            (cudaStream_t)config->hStream);
    return map_runtime(result);
}

CUresult CUDAAPI cuLaunchCooperativeKernel(CUfunction function,
                                           unsigned int grid_x, unsigned int grid_y,
                                           unsigned int grid_z,
                                           unsigned int block_x, unsigned int block_y,
                                           unsigned int block_z,
                                           unsigned int shared_bytes, CUstream stream,
                                           void **kernel_params)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    (void)grid_x;
    (void)grid_y;
    (void)grid_z;
    (void)block_x;
    (void)block_y;
    (void)block_z;
    (void)shared_bytes;
    (void)stream;
    (void)kernel_params;
    return CUDA_ERROR_NOT_SUPPORTED;
}

