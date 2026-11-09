/* Runtime-backed Driver families added in M35. */

static CUresult driver_copy3d_to_runtime(const CUDA_MEMCPY3D *in,
                                         cudaMemcpy3DParms *out)
{
    if (!in || !out)
        return CUDA_ERROR_INVALID_VALUE;
    if (in->srcArray || in->dstArray || in->srcLOD || in->dstLOD)
        return CUDA_ERROR_NOT_SUPPORTED;
    if (in->reserved0 || in->reserved1)
        return CUDA_ERROR_INVALID_VALUE;
    if ((in->srcMemoryType != CU_MEMORYTYPE_HOST &&
         in->srcMemoryType != CU_MEMORYTYPE_DEVICE) ||
        (in->dstMemoryType != CU_MEMORYTYPE_HOST &&
         in->dstMemoryType != CU_MEMORYTYPE_DEVICE))
        return CUDA_ERROR_NOT_SUPPORTED;
    if ((in->srcMemoryType == CU_MEMORYTYPE_HOST && !in->srcHost) ||
        (in->srcMemoryType == CU_MEMORYTYPE_DEVICE && !in->srcDevice) ||
        (in->dstMemoryType == CU_MEMORYTYPE_HOST && !in->dstHost) ||
        (in->dstMemoryType == CU_MEMORYTYPE_DEVICE && !in->dstDevice))
        return CUDA_ERROR_INVALID_VALUE;
    if (in->srcY > SIZE_MAX - in->Height || in->dstY > SIZE_MAX - in->Height)
        return CUDA_ERROR_INVALID_VALUE;

    memset(out, 0, sizeof(*out));
    out->srcPtr.ptr = in->srcMemoryType == CU_MEMORYTYPE_HOST
        ? (void *)in->srcHost : (void *)(uintptr_t)in->srcDevice;
    out->srcPtr.pitch = in->srcPitch;
    out->srcPtr.xsize = in->srcPitch;
    out->srcPtr.ysize = in->srcHeight ? in->srcHeight : in->srcY + in->Height;
    out->srcPos = (cudaPos){in->srcXInBytes, in->srcY, in->srcZ};
    out->dstPtr.ptr = in->dstMemoryType == CU_MEMORYTYPE_HOST
        ? in->dstHost : (void *)(uintptr_t)in->dstDevice;
    out->dstPtr.pitch = in->dstPitch;
    out->dstPtr.xsize = in->dstPitch;
    out->dstPtr.ysize = in->dstHeight ? in->dstHeight : in->dstY + in->Height;
    out->dstPos = (cudaPos){in->dstXInBytes, in->dstY, in->dstZ};
    out->extent = (cudaExtent){in->WidthInBytes, in->Height, in->Depth};
    if (in->srcMemoryType == CU_MEMORYTYPE_HOST && in->dstMemoryType == CU_MEMORYTYPE_HOST)
        out->kind = cudaMemcpyHostToHost;
    else if (in->srcMemoryType == CU_MEMORYTYPE_HOST)
        out->kind = cudaMemcpyHostToDevice;
    else if (in->dstMemoryType == CU_MEMORYTYPE_HOST)
        out->kind = cudaMemcpyDeviceToHost;
    else
        out->kind = cudaMemcpyDeviceToDevice;
    return CUDA_SUCCESS;
}

static CUresult driver_copy3d_from_runtime(const cudaMemcpy3DParms *in,
                                           CUDA_MEMCPY3D *out)
{
    if (!in || !out || in->srcArray || in->dstArray)
        return CUDA_ERROR_NOT_SUPPORTED;
    memset(out, 0, sizeof(*out));
    out->srcXInBytes = in->srcPos.x;
    out->srcY = in->srcPos.y;
    out->srcZ = in->srcPos.z;
    out->srcMemoryType = (in->kind == cudaMemcpyHostToHost ||
                          in->kind == cudaMemcpyHostToDevice)
        ? CU_MEMORYTYPE_HOST : CU_MEMORYTYPE_DEVICE;
    if (out->srcMemoryType == CU_MEMORYTYPE_HOST)
        out->srcHost = in->srcPtr.ptr;
    else
        out->srcDevice = (CUdeviceptr)(uintptr_t)in->srcPtr.ptr;
    out->srcPitch = in->srcPtr.pitch;
    out->srcHeight = in->srcPtr.ysize;
    out->dstXInBytes = in->dstPos.x;
    out->dstY = in->dstPos.y;
    out->dstZ = in->dstPos.z;
    out->dstMemoryType = (in->kind == cudaMemcpyHostToHost ||
                          in->kind == cudaMemcpyDeviceToHost)
        ? CU_MEMORYTYPE_HOST : CU_MEMORYTYPE_DEVICE;
    if (out->dstMemoryType == CU_MEMORYTYPE_HOST)
        out->dstHost = in->dstPtr.ptr;
    else
        out->dstDevice = (CUdeviceptr)(uintptr_t)in->dstPtr.ptr;
    out->dstPitch = in->dstPtr.pitch;
    out->dstHeight = in->dstPtr.ysize;
    out->WidthInBytes = in->extent.width;
    out->Height = in->extent.height;
    out->Depth = in->extent.depth;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuDeviceGetPCIBusId(char *pci_bus_id, int length, CUdevice device)
{
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    return map_runtime(cudaDeviceGetPCIBusId(pci_bus_id, length, (int)device));
}

CUresult CUDAAPI cuDeviceGetByPCIBusId(CUdevice *device, const char *pci_bus_id)
{
    if (!device || !pci_bus_id)
        return CUDA_ERROR_INVALID_VALUE;
    int ordinal = -1;
    CUresult result = map_runtime(cudaDeviceGetByPCIBusId(&ordinal, pci_bus_id));
    if (result == CUDA_SUCCESS)
        *device = (CUdevice)ordinal;
    return result;
}

CUresult CUDAAPI cuOccupancyMaxActiveBlocksPerMultiprocessor(
    int *blocks, CUfunction function, int block_size, size_t dynamic_shared)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    return map_runtime(cudaOccupancyMaxActiveBlocksPerMultiprocessor(
        blocks, (const void *)function, block_size, dynamic_shared));
}

CUresult CUDAAPI cuOccupancyMaxActiveBlocksPerMultiprocessorWithFlags(
    int *blocks, CUfunction function, int block_size, size_t dynamic_shared,
    unsigned int flags)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    return map_runtime(cudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlags(
        blocks, (const void *)function, block_size, dynamic_shared, flags));
}

CUresult CUDAAPI cuOccupancyMaxPotentialBlockSize(
    int *grid, int *block, CUfunction function,
    CUoccupancyB2DSize block_to_dynamic_shared, size_t dynamic_shared,
    int block_limit)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    if (block_to_dynamic_shared)
        return CUDA_ERROR_NOT_SUPPORTED;
    return map_runtime(cudaOccupancyMaxPotentialBlockSize(
        grid, block, (const void *)function, dynamic_shared, block_limit));
}

CUresult CUDAAPI cuOccupancyMaxPotentialBlockSizeWithFlags(
    int *grid, int *block, CUfunction function,
    CUoccupancyB2DSize block_to_dynamic_shared, size_t dynamic_shared,
    int block_limit, unsigned int flags)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    if (block_to_dynamic_shared)
        return CUDA_ERROR_NOT_SUPPORTED;
    if (flags != 0)
        return CUDA_ERROR_NOT_SUPPORTED;
    return map_runtime(cudaOccupancyMaxPotentialBlockSize(
        grid, block, (const void *)function, dynamic_shared, block_limit));
}

CUresult CUDAAPI cuMemcpy3D_v2(const CUDA_MEMCPY3D *copy)
{
    cudaMemcpy3DParms runtime_copy;
    CUresult converted = driver_copy3d_to_runtime(copy, &runtime_copy);
    if (converted != CUDA_SUCCESS)
        return converted;
    return map_runtime(cudaMemcpy3D(&runtime_copy));
}
CUresult CUDAAPI cuMemcpy3D(const CUDA_MEMCPY3D *copy)
    __attribute__((alias("cuMemcpy3D_v2")));

CUresult CUDAAPI cuMemcpy3DAsync_v2(const CUDA_MEMCPY3D *copy, CUstream stream)
{
    cudaMemcpy3DParms runtime_copy;
    CUresult converted = driver_copy3d_to_runtime(copy, &runtime_copy);
    if (converted != CUDA_SUCCESS)
        return converted;
    return map_runtime(cudaMemcpy3DAsync(&runtime_copy, (cudaStream_t)stream));
}
CUresult CUDAAPI cuMemcpy3DAsync(const CUDA_MEMCPY3D *copy, CUstream stream)
    __attribute__((alias("cuMemcpy3DAsync_v2")));

static CUresult driver_pool_props_to_runtime(const CUmemPoolProps *in,
                                             struct cudaMemPoolProps *out)
{
    if (!in || !out)
        return CUDA_ERROR_INVALID_VALUE;
    if (in->win32SecurityAttributes)
        return CUDA_ERROR_NOT_SUPPORTED;
    memset(out, 0, sizeof(*out));
    out->allocType = (enum cudaMemAllocationType)in->allocType;
    out->handleTypes = (enum cudaMemAllocationHandleType)in->handleTypes;
    out->location.type = (enum cudaMemLocationType)in->location.type;
    out->location.id = in->location.id;
    memcpy(out->reserved, in->reserved, sizeof(out->reserved));
    return CUDA_SUCCESS;
}

static void driver_pool_props_from_runtime(const struct cudaMemPoolProps *in,
                                           CUmemPoolProps *out)
{
    memset(out, 0, sizeof(*out));
    out->allocType = (CUmemAllocationType)in->allocType;
    out->handleTypes = (CUmemAllocationHandleType)in->handleTypes;
    out->location.type = (CUmemLocationType)in->location.type;
    out->location.id = in->location.id;
    out->win32SecurityAttributes = in->win32SecurityAttributes;
    memcpy(out->reserved, in->reserved, sizeof(out->reserved));
}

CUresult CUDAAPI cuDeviceGetDefaultMemPool(CUmemoryPool *pool, CUdevice device)
{
    if (!pool)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    cudaMemPool_t runtime_pool = NULL;
    CUresult result = map_runtime(cudaDeviceGetDefaultMemPool(&runtime_pool, (int)device));
    if (result == CUDA_SUCCESS)
        *pool = (CUmemoryPool)runtime_pool;
    return result;
}

CUresult CUDAAPI cuDeviceGetMemPool(CUmemoryPool *pool, CUdevice device)
{
    if (!pool)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    cudaMemPool_t runtime_pool = NULL;
    CUresult result = map_runtime(cudaDeviceGetMemPool(&runtime_pool, (int)device));
    if (result == CUDA_SUCCESS)
        *pool = (CUmemoryPool)runtime_pool;
    return result;
}

CUresult CUDAAPI cuDeviceSetMemPool(CUdevice device, CUmemoryPool pool)
{
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    return map_runtime(cudaDeviceSetMemPool((int)device, (cudaMemPool_t)pool));
}

CUresult CUDAAPI cuMemPoolCreate(CUmemoryPool *pool, const CUmemPoolProps *props)
{
    if (!pool)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemPoolProps runtime_props;
    CUresult converted = driver_pool_props_to_runtime(props, &runtime_props);
    if (converted != CUDA_SUCCESS)
        return converted;
    cudaMemPool_t runtime_pool = NULL;
    CUresult result = map_runtime(cudaMemPoolCreate(&runtime_pool, &runtime_props));
    if (result == CUDA_SUCCESS)
        *pool = (CUmemoryPool)runtime_pool;
    return result;
}

CUresult CUDAAPI cuMemPoolDestroy(CUmemoryPool pool)
{ return map_runtime(cudaMemPoolDestroy((cudaMemPool_t)pool)); }
CUresult CUDAAPI cuMemPoolTrimTo(CUmemoryPool pool, size_t bytes)
{ return map_runtime(cudaMemPoolTrimTo((cudaMemPool_t)pool, bytes)); }
CUresult CUDAAPI cuMemPoolGetAttribute(CUmemoryPool pool, CUmemPool_attribute attr,
                                       void *value)
{ return map_runtime(cudaMemPoolGetAttribute((cudaMemPool_t)pool,
                                             (enum cudaMemPoolAttr)attr, value)); }
CUresult CUDAAPI cuMemPoolSetAttribute(CUmemoryPool pool, CUmemPool_attribute attr,
                                       void *value)
{ return map_runtime(cudaMemPoolSetAttribute((cudaMemPool_t)pool,
                                             (enum cudaMemPoolAttr)attr, value)); }

CUresult CUDAAPI cuMemPoolGetAccess(CUmemAccess_flags *flags, CUmemoryPool pool,
                                    CUmemLocation *location)
{
    if (!flags || !location)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemLocation runtime_location = {
        (enum cudaMemLocationType)location->type, location->id
    };
    enum cudaMemAccessFlags runtime_flags = cudaMemAccessFlagsProtNone;
    CUresult result = map_runtime(cudaMemPoolGetAccess(&runtime_flags,
        (cudaMemPool_t)pool, &runtime_location));
    if (result == CUDA_SUCCESS)
        *flags = (CUmemAccess_flags)runtime_flags;
    return result;
}

CUresult CUDAAPI cuMemPoolSetAccess(CUmemoryPool pool, const CUmemAccessDesc *access,
                                    size_t count)
{
    if (count && !access)
        return CUDA_ERROR_INVALID_VALUE;
    if (count > SIZE_MAX / sizeof(struct cudaMemAccessDesc))
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemAccessDesc *converted = count
        ? (struct cudaMemAccessDesc *)malloc(count * sizeof(*converted)) : NULL;
    if (count && !converted)
        return CUDA_ERROR_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; ++i) {
        converted[i].location.type = (enum cudaMemLocationType)access[i].location.type;
        converted[i].location.id = access[i].location.id;
        converted[i].flags = (enum cudaMemAccessFlags)access[i].flags;
    }
    CUresult result = map_runtime(cudaMemPoolSetAccess((cudaMemPool_t)pool,
                                                       converted, count));
    free(converted);
    return result;
}

CUresult CUDAAPI cuMemPoolExportToShareableHandle(void *handle, CUmemoryPool pool,
    CUmemAllocationHandleType type, unsigned long long flags)
{
    return map_runtime(cudaMemPoolExportToShareableHandle(handle,
        (cudaMemPool_t)pool, (enum cudaMemAllocationHandleType)type,
        (unsigned int)flags));
}

CUresult CUDAAPI cuMemPoolImportFromShareableHandle(CUmemoryPool *pool, void *handle,
    CUmemAllocationHandleType type, unsigned long long flags)
{
    if (!pool)
        return CUDA_ERROR_INVALID_VALUE;
    cudaMemPool_t runtime_pool = NULL;
    CUresult result = map_runtime(cudaMemPoolImportFromShareableHandle(&runtime_pool,
        handle, (enum cudaMemAllocationHandleType)type, (unsigned int)flags));
    if (result == CUDA_SUCCESS)
        *pool = (CUmemoryPool)runtime_pool;
    return result;
}

CUresult CUDAAPI cuMemPoolExportPointer(CUmemPoolPtrExportData *data, CUdeviceptr ptr)
{
    return map_runtime(cudaMemPoolExportPointer(
        (struct cudaMemPoolPtrExportData *)data, (void *)(uintptr_t)ptr));
}

CUresult CUDAAPI cuMemPoolImportPointer(CUdeviceptr *ptr, CUmemoryPool pool,
                                        CUmemPoolPtrExportData *data)
{
    if (!ptr)
        return CUDA_ERROR_INVALID_VALUE;
    void *runtime_ptr = NULL;
    CUresult result = map_runtime(cudaMemPoolImportPointer(&runtime_ptr,
        (cudaMemPool_t)pool, (struct cudaMemPoolPtrExportData *)data));
    if (result == CUDA_SUCCESS)
        *ptr = (CUdeviceptr)(uintptr_t)runtime_ptr;
    return result;
}

CUresult CUDAAPI cuMemAllocAsync(CUdeviceptr *ptr, size_t bytes, CUstream stream)
{
    if (!ptr)
        return CUDA_ERROR_INVALID_VALUE;
    void *runtime_ptr = NULL;
    CUresult result = map_runtime(cudaMallocAsync(&runtime_ptr, bytes,
                                                  (cudaStream_t)stream));
    if (result == CUDA_SUCCESS)
        *ptr = (CUdeviceptr)(uintptr_t)runtime_ptr;
    return result;
}

CUresult CUDAAPI cuMemAllocFromPoolAsync(CUdeviceptr *ptr, size_t bytes,
                                        CUmemoryPool pool, CUstream stream)
{
    if (!ptr)
        return CUDA_ERROR_INVALID_VALUE;
    void *runtime_ptr = NULL;
    CUresult result = map_runtime(cudaMallocFromPoolAsync(&runtime_ptr, bytes,
        (cudaMemPool_t)pool, (cudaStream_t)stream));
    if (result == CUDA_SUCCESS)
        *ptr = (CUdeviceptr)(uintptr_t)runtime_ptr;
    return result;
}

CUresult CUDAAPI cuMemFreeAsync(CUdeviceptr ptr, CUstream stream)
{ return map_runtime(cudaFreeAsync((void *)(uintptr_t)ptr, (cudaStream_t)stream)); }

static CUresult driver_graph_context(CUcontext context)
{
    if (!context)
        return CUDA_SUCCESS;
    return valid_context(context) ? CUDA_SUCCESS : CUDA_ERROR_INVALID_CONTEXT;
}

static void driver_kernel_params_to_runtime(const CUDA_KERNEL_NODE_PARAMS *in,
                                             struct cudaKernelNodeParams *out)
{
    out->func = (void *)in->func;
    out->gridDim = (dim3){in->gridDimX, in->gridDimY, in->gridDimZ};
    out->blockDim = (dim3){in->blockDimX, in->blockDimY, in->blockDimZ};
    out->sharedMemBytes = in->sharedMemBytes;
    out->kernelParams = in->kernelParams;
    out->extra = in->extra;
}

static void driver_kernel_params_from_runtime(const struct cudaKernelNodeParams *in,
                                               CUDA_KERNEL_NODE_PARAMS *out)
{
    memset(out, 0, sizeof(*out));
    out->func = (CUfunction)in->func;
    out->gridDimX = in->gridDim.x; out->gridDimY = in->gridDim.y;
    out->gridDimZ = in->gridDim.z;
    out->blockDimX = in->blockDim.x; out->blockDimY = in->blockDim.y;
    out->blockDimZ = in->blockDim.z;
    out->sharedMemBytes = in->sharedMemBytes;
    out->kernelParams = in->kernelParams;
    out->extra = in->extra;
}

static void driver_memset_params_to_runtime(const CUDA_MEMSET_NODE_PARAMS *in,
                                             struct cudaMemsetParams *out)
{
    out->dst = (void *)(uintptr_t)in->dst;
    out->pitch = in->pitch;
    out->value = in->value;
    out->elementSize = in->elementSize;
    out->width = in->width;
    out->height = in->height;
}

static void driver_memset_params_from_runtime(const struct cudaMemsetParams *in,
                                               CUDA_MEMSET_NODE_PARAMS *out)
{
    out->dst = (CUdeviceptr)(uintptr_t)in->dst;
    out->pitch = in->pitch;
    out->value = in->value;
    out->elementSize = in->elementSize;
    out->width = in->width;
    out->height = in->height;
}

CUresult CUDAAPI cuGraphCreate(CUgraph *graph, unsigned int flags)
{
    if (!graph)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraph_t runtime_graph = NULL;
    CUresult result = map_runtime(cudaGraphCreate(&runtime_graph, flags));
    if (result == CUDA_SUCCESS)
        *graph = (CUgraph)runtime_graph;
    return result;
}
CUresult CUDAAPI cuGraphDestroy(CUgraph graph)
{ return map_runtime(cudaGraphDestroy((cudaGraph_t)graph)); }
CUresult CUDAAPI cuGraphAddEmptyNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddEmptyNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphAddKernelNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, const CUDA_KERNEL_NODE_PARAMS *params)
{
    if (!node || !params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaKernelNodeParams runtime_params;
    driver_kernel_params_to_runtime(params, &runtime_params);
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddKernelNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count, &runtime_params));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphKernelNodeGetParams(CUgraphNode node,
                                             CUDA_KERNEL_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaKernelNodeParams runtime_params;
    CUresult result = map_runtime(cudaGraphKernelNodeGetParams(
        (cudaGraphNode_t)node, &runtime_params));
    if (result == CUDA_SUCCESS)
        driver_kernel_params_from_runtime(&runtime_params, params);
    return result;
}
CUresult CUDAAPI cuGraphKernelNodeSetParams(CUgraphNode node,
    const CUDA_KERNEL_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaKernelNodeParams runtime_params;
    driver_kernel_params_to_runtime(params, &runtime_params);
    return map_runtime(cudaGraphKernelNodeSetParams((cudaGraphNode_t)node,
                                                    &runtime_params));
}
CUresult CUDAAPI cuGraphExecKernelNodeSetParams(CUgraphExec exec, CUgraphNode node,
    const CUDA_KERNEL_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaKernelNodeParams runtime_params;
    driver_kernel_params_to_runtime(params, &runtime_params);
    return map_runtime(cudaGraphExecKernelNodeSetParams((cudaGraphExec_t)exec,
        (cudaGraphNode_t)node, &runtime_params));
}
CUresult CUDAAPI cuGraphAddMemcpyNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, const CUDA_MEMCPY3D *params,
    CUcontext context)
{
    if (!node || !params)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult context_result = driver_graph_context(context);
    if (context_result != CUDA_SUCCESS)
        return context_result;
    cudaMemcpy3DParms runtime_params;
    CUresult converted = driver_copy3d_to_runtime(params, &runtime_params);
    if (converted != CUDA_SUCCESS)
        return converted;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddMemcpyNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count, &runtime_params));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphMemcpyNodeGetParams(CUgraphNode node, CUDA_MEMCPY3D *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    cudaMemcpy3DParms runtime_params;
    CUresult result = map_runtime(cudaGraphMemcpyNodeGetParams(
        (cudaGraphNode_t)node, &runtime_params));
    if (result == CUDA_SUCCESS)
        result = driver_copy3d_from_runtime(&runtime_params, params);
    return result;
}
CUresult CUDAAPI cuGraphMemcpyNodeSetParams(CUgraphNode node,
    const CUDA_MEMCPY3D *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    cudaMemcpy3DParms runtime_params;
    CUresult converted = driver_copy3d_to_runtime(params, &runtime_params);
    if (converted != CUDA_SUCCESS)
        return converted;
    return map_runtime(cudaGraphMemcpyNodeSetParams((cudaGraphNode_t)node,
                                                    &runtime_params));
}
CUresult CUDAAPI cuGraphExecMemcpyNodeSetParams(CUgraphExec exec, CUgraphNode node,
    const CUDA_MEMCPY3D *params, CUcontext context)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult context_result = driver_graph_context(context);
    if (context_result != CUDA_SUCCESS)
        return context_result;
    cudaMemcpy3DParms runtime_params;
    CUresult converted = driver_copy3d_to_runtime(params, &runtime_params);
    if (converted != CUDA_SUCCESS)
        return converted;
    return map_runtime(cudaGraphExecMemcpyNodeSetParams((cudaGraphExec_t)exec,
        (cudaGraphNode_t)node, &runtime_params));
}
CUresult CUDAAPI cuGraphAddMemsetNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, const CUDA_MEMSET_NODE_PARAMS *params,
    CUcontext context)
{
    if (!node || !params)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult context_result = driver_graph_context(context);
    if (context_result != CUDA_SUCCESS)
        return context_result;
    struct cudaMemsetParams runtime_params;
    driver_memset_params_to_runtime(params, &runtime_params);
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddMemsetNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count, &runtime_params));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphMemsetNodeGetParams(CUgraphNode node,
    CUDA_MEMSET_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemsetParams runtime_params;
    CUresult result = map_runtime(cudaGraphMemsetNodeGetParams(
        (cudaGraphNode_t)node, &runtime_params));
    if (result == CUDA_SUCCESS)
        driver_memset_params_from_runtime(&runtime_params, params);
    return result;
}
CUresult CUDAAPI cuGraphMemsetNodeSetParams(CUgraphNode node,
    const CUDA_MEMSET_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemsetParams runtime_params;
    driver_memset_params_to_runtime(params, &runtime_params);
    return map_runtime(cudaGraphMemsetNodeSetParams((cudaGraphNode_t)node,
                                                    &runtime_params));
}
CUresult CUDAAPI cuGraphExecMemsetNodeSetParams(CUgraphExec exec,
    CUgraphNode node, const CUDA_MEMSET_NODE_PARAMS *params, CUcontext context)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult context_result = driver_graph_context(context);
    if (context_result != CUDA_SUCCESS)
        return context_result;
    struct cudaMemsetParams runtime_params;
    driver_memset_params_to_runtime(params, &runtime_params);
    return map_runtime(cudaGraphExecMemsetNodeSetParams((cudaGraphExec_t)exec,
        (cudaGraphNode_t)node, &runtime_params));
}

CUresult CUDAAPI cuGraphGetNodes(CUgraph graph, CUgraphNode *nodes, size_t *count)
{ return map_runtime(cudaGraphGetNodes((cudaGraph_t)graph,
    (cudaGraphNode_t *)nodes, count)); }
CUresult CUDAAPI cuGraphGetRootNodes(CUgraph graph, CUgraphNode *nodes, size_t *count)
{ return map_runtime(cudaGraphGetRootNodes((cudaGraph_t)graph,
    (cudaGraphNode_t *)nodes, count)); }
CUresult CUDAAPI cuGraphGetEdges(CUgraph graph, CUgraphNode *from,
    CUgraphNode *to, size_t *count)
{ return map_runtime(cudaGraphGetEdges((cudaGraph_t)graph,
    (cudaGraphNode_t *)from, (cudaGraphNode_t *)to, count)); }
CUresult CUDAAPI cuGraphNodeGetType(CUgraphNode node, CUgraphNodeType *type)
{
    if (!type)
        return CUDA_ERROR_INVALID_VALUE;
    enum cudaGraphNodeType runtime_type;
    CUresult result = map_runtime(cudaGraphNodeGetType((cudaGraphNode_t)node,
                                                        &runtime_type));
    if (result == CUDA_SUCCESS)
        *type = (CUgraphNodeType)runtime_type;
    return result;
}
CUresult CUDAAPI cuGraphNodeGetDependencies(CUgraphNode node,
    CUgraphNode *deps, size_t *count)
{ return map_runtime(cudaGraphNodeGetDependencies((cudaGraphNode_t)node,
    (cudaGraphNode_t *)deps, count)); }
CUresult CUDAAPI cuGraphNodeGetDependentNodes(CUgraphNode node,
    CUgraphNode *deps, size_t *count)
{ return map_runtime(cudaGraphNodeGetDependentNodes((cudaGraphNode_t)node,
    (cudaGraphNode_t *)deps, count)); }
CUresult CUDAAPI cuGraphAddDependencies(CUgraph graph, const CUgraphNode *from,
    const CUgraphNode *to, size_t count)
{ return map_runtime(cudaGraphAddDependencies((cudaGraph_t)graph,
    (const cudaGraphNode_t *)from, (const cudaGraphNode_t *)to, count)); }
CUresult CUDAAPI cuGraphRemoveDependencies(CUgraph graph, const CUgraphNode *from,
    const CUgraphNode *to, size_t count)
{ return map_runtime(cudaGraphRemoveDependencies((cudaGraph_t)graph,
    (const cudaGraphNode_t *)from, (const cudaGraphNode_t *)to, count)); }
CUresult CUDAAPI cuGraphDestroyNode(CUgraphNode node)
{ return map_runtime(cudaGraphDestroyNode((cudaGraphNode_t)node)); }
CUresult CUDAAPI cuGraphInstantiate(CUgraphExec *exec, CUgraph graph,
    CUgraphNode *error_node, char *log_buffer, size_t buffer_size)
{
    if (!exec)
        return CUDA_ERROR_INVALID_VALUE;
    if (error_node)
        *error_node = NULL;
    if (log_buffer && buffer_size)
        log_buffer[0] = '\0';
    cudaGraphExec_t runtime_exec = NULL;
    CUresult result = map_runtime(cudaGraphInstantiate(&runtime_exec,
        (cudaGraph_t)graph, NULL, NULL, 0));
    if (result == CUDA_SUCCESS)
        *exec = (CUgraphExec)runtime_exec;
    return result;
}
CUresult CUDAAPI cuGraphInstantiateWithFlags(CUgraphExec *exec, CUgraph graph,
    unsigned long long flags)
{
    if (!exec)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphExec_t runtime_exec = NULL;
    CUresult result = map_runtime(cudaGraphInstantiateWithFlags(&runtime_exec,
        (cudaGraph_t)graph, flags));
    if (result == CUDA_SUCCESS)
        *exec = (CUgraphExec)runtime_exec;
    return result;
}
CUresult CUDAAPI cuGraphExecDestroy(CUgraphExec exec)
{ return map_runtime(cudaGraphExecDestroy((cudaGraphExec_t)exec)); }
CUresult CUDAAPI cuGraphLaunch(CUgraphExec exec, CUstream stream)
{ return map_runtime(cudaGraphLaunch((cudaGraphExec_t)exec, (cudaStream_t)stream)); }
CUresult CUDAAPI cuGraphNodeSetEnabled(CUgraphExec exec, CUgraphNode node,
                                       unsigned int enabled)
{ return map_runtime(cudaGraphNodeSetEnabled((cudaGraphExec_t)exec,
    (cudaGraphNode_t)node, enabled)); }
CUresult CUDAAPI cuGraphNodeGetEnabled(CUgraphExec exec, CUgraphNode node,
                                       unsigned int *enabled)
{ return map_runtime(cudaGraphNodeGetEnabled((cudaGraphExec_t)exec,
    (cudaGraphNode_t)node, enabled)); }
CUresult CUDAAPI cuGraphClone(CUgraph *clone, CUgraph graph)
{
    if (!clone)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraph_t runtime_clone = NULL;
    CUresult result = map_runtime(cudaGraphClone(&runtime_clone, (cudaGraph_t)graph));
    if (result == CUDA_SUCCESS)
        *clone = (CUgraph)runtime_clone;
    return result;
}
CUresult CUDAAPI cuGraphNodeFindInClone(CUgraphNode *node,
    CUgraphNode original, CUgraph clone)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphNodeFindInClone(&runtime_node,
        (cudaGraphNode_t)original, (cudaGraph_t)clone));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphExecUpdate(CUgraphExec exec, CUgraph graph,
    CUgraphNode *error_node, CUgraphExecUpdateResult *update_result)
{
    if (!update_result)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_error = NULL;
    enum cudaGraphExecUpdateResult runtime_result;
    CUresult result = map_runtime(cudaGraphExecUpdate((cudaGraphExec_t)exec,
        (cudaGraph_t)graph, error_node ? &runtime_error : NULL, &runtime_result));
    if (error_node)
        *error_node = (CUgraphNode)runtime_error;
    if (result == CUDA_SUCCESS)
        *update_result = (CUgraphExecUpdateResult)runtime_result;
    return result;
}

CUresult CUDAAPI cuGraphAddEventRecordNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, CUevent event)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddEventRecordNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count,
        (cudaEvent_t)event));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphAddEventWaitNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, CUevent event)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddEventWaitNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count,
        (cudaEvent_t)event));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphEventRecordNodeGetEvent(CUgraphNode node, CUevent *event)
{ return map_runtime(cudaGraphEventRecordNodeGetEvent((cudaGraphNode_t)node,
    (cudaEvent_t *)event)); }
CUresult CUDAAPI cuGraphEventWaitNodeGetEvent(CUgraphNode node, CUevent *event)
{ return map_runtime(cudaGraphEventWaitNodeGetEvent((cudaGraphNode_t)node,
    (cudaEvent_t *)event)); }
CUresult CUDAAPI cuGraphEventRecordNodeSetEvent(CUgraphNode node, CUevent event)
{ return map_runtime(cudaGraphEventRecordNodeSetEvent((cudaGraphNode_t)node,
    (cudaEvent_t)event)); }
CUresult CUDAAPI cuGraphEventWaitNodeSetEvent(CUgraphNode node, CUevent event)
{ return map_runtime(cudaGraphEventWaitNodeSetEvent((cudaGraphNode_t)node,
    (cudaEvent_t)event)); }
CUresult CUDAAPI cuGraphExecEventRecordNodeSetEvent(CUgraphExec exec,
    CUgraphNode node, CUevent event)
{ return map_runtime(cudaGraphExecEventRecordNodeSetEvent((cudaGraphExec_t)exec,
    (cudaGraphNode_t)node, (cudaEvent_t)event)); }
CUresult CUDAAPI cuGraphExecEventWaitNodeSetEvent(CUgraphExec exec,
    CUgraphNode node, CUevent event)
{ return map_runtime(cudaGraphExecEventWaitNodeSetEvent((cudaGraphExec_t)exec,
    (cudaGraphNode_t)node, (cudaEvent_t)event)); }
CUresult CUDAAPI cuGraphAddChildGraphNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, CUgraph child)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddChildGraphNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count,
        (cudaGraph_t)child));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphChildGraphNodeGetGraph(CUgraphNode node, CUgraph *graph)
{ return map_runtime(cudaGraphChildGraphNodeGetGraph((cudaGraphNode_t)node,
    (cudaGraph_t *)graph)); }
CUresult CUDAAPI cuGraphExecChildGraphNodeSetParams(CUgraphExec exec,
    CUgraphNode node, CUgraph child)
{ return map_runtime(cudaGraphExecChildGraphNodeSetParams((cudaGraphExec_t)exec,
    (cudaGraphNode_t)node, (cudaGraph_t)child)); }

CUresult CUDAAPI cuGraphAddHostNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, const CUDA_HOST_NODE_PARAMS *params)
{
    if (!node || !params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaHostNodeParams runtime_params = {
        (cudaHostFn_t)params->fn, params->userData
    };
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddHostNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count, &runtime_params));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphHostNodeGetParams(CUgraphNode node,
    CUDA_HOST_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaHostNodeParams runtime_params;
    CUresult result = map_runtime(cudaGraphHostNodeGetParams(
        (cudaGraphNode_t)node, &runtime_params));
    if (result == CUDA_SUCCESS) {
        params->fn = (CUhostFn)runtime_params.fn;
        params->userData = runtime_params.userData;
    }
    return result;
}
CUresult CUDAAPI cuGraphHostNodeSetParams(CUgraphNode node,
    const CUDA_HOST_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaHostNodeParams runtime_params = {
        (cudaHostFn_t)params->fn, params->userData
    };
    return map_runtime(cudaGraphHostNodeSetParams((cudaGraphNode_t)node,
                                                   &runtime_params));
}
CUresult CUDAAPI cuGraphExecHostNodeSetParams(CUgraphExec exec,
    CUgraphNode node, const CUDA_HOST_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaHostNodeParams runtime_params = {
        (cudaHostFn_t)params->fn, params->userData
    };
    return map_runtime(cudaGraphExecHostNodeSetParams((cudaGraphExec_t)exec,
        (cudaGraphNode_t)node, &runtime_params));
}

CUresult CUDAAPI cuGraphAddMemAllocNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, CUDA_MEM_ALLOC_NODE_PARAMS *params)
{
    if (!node || !params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemPoolProps runtime_props;
    CUresult converted = driver_pool_props_to_runtime(&params->poolProps,
                                                       &runtime_props);
    if (converted != CUDA_SUCCESS)
        return converted;
    if (params->accessDescCount > SIZE_MAX / sizeof(struct cudaMemAccessDesc))
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemAccessDesc *runtime_access = params->accessDescCount
        ? (struct cudaMemAccessDesc *)malloc(params->accessDescCount * sizeof(*runtime_access))
        : NULL;
    if (params->accessDescCount && (!params->accessDescs || !runtime_access)) {
        free(runtime_access);
        return params->accessDescs ? CUDA_ERROR_OUT_OF_MEMORY : CUDA_ERROR_INVALID_VALUE;
    }
    for (size_t i = 0; i < params->accessDescCount; ++i) {
        runtime_access[i].location.type = (enum cudaMemLocationType)params->accessDescs[i].location.type;
        runtime_access[i].location.id = params->accessDescs[i].location.id;
        runtime_access[i].flags = (enum cudaMemAccessFlags)params->accessDescs[i].flags;
    }
    struct cudaMemAllocNodeParams runtime_params = {
        .poolProps = runtime_props,
        .accessDescs = runtime_access,
        .accessDescCount = params->accessDescCount,
        .bytesize = params->bytesize,
        .dptr = NULL
    };
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddMemAllocNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count, &runtime_params));
    free(runtime_access);
    if (result == CUDA_SUCCESS) {
        *node = (CUgraphNode)runtime_node;
        params->dptr = (CUdeviceptr)(uintptr_t)runtime_params.dptr;
    }
    return result;
}
CUresult CUDAAPI cuGraphAddMemFreeNode(CUgraphNode *node, CUgraph graph,
    const CUgraphNode *deps, size_t count, CUdeviceptr ptr)
{
    if (!node)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraphNode_t runtime_node = NULL;
    CUresult result = map_runtime(cudaGraphAddMemFreeNode(&runtime_node,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, count,
        (void *)(uintptr_t)ptr));
    if (result == CUDA_SUCCESS)
        *node = (CUgraphNode)runtime_node;
    return result;
}
CUresult CUDAAPI cuGraphMemAllocNodeGetParams(CUgraphNode node,
    CUDA_MEM_ALLOC_NODE_PARAMS *params)
{
    if (!params)
        return CUDA_ERROR_INVALID_VALUE;
    struct cudaMemAllocNodeParams runtime_params;
    CUresult result = map_runtime(cudaGraphMemAllocNodeGetParams(
        (cudaGraphNode_t)node, &runtime_params));
    if (result != CUDA_SUCCESS)
        return result;
    if (runtime_params.accessDescCount)
        return CUDA_ERROR_NOT_SUPPORTED;
    driver_pool_props_from_runtime(&runtime_params.poolProps, &params->poolProps);
    params->accessDescs = NULL;
    params->accessDescCount = 0;
    params->bytesize = runtime_params.bytesize;
    params->dptr = (CUdeviceptr)(uintptr_t)runtime_params.dptr;
    return CUDA_SUCCESS;
}
CUresult CUDAAPI cuGraphMemFreeNodeGetParams(CUgraphNode node, CUdeviceptr *ptr)
{
    if (!ptr)
        return CUDA_ERROR_INVALID_VALUE;
    void *runtime_ptr = NULL;
    CUresult result = map_runtime(cudaGraphMemFreeNodeGetParams(
        (cudaGraphNode_t)node, &runtime_ptr));
    if (result == CUDA_SUCCESS)
        *ptr = (CUdeviceptr)(uintptr_t)runtime_ptr;
    return result;
}
CUresult CUDAAPI cuGraphUpload(CUgraphExec exec, CUstream stream)
{ return map_runtime(cudaGraphUpload((cudaGraphExec_t)exec, (cudaStream_t)stream)); }

CUresult CUDAAPI cuStreamBeginCapture(CUstream stream, CUstreamCaptureMode mode)
{ return map_runtime(cudaStreamBeginCapture((cudaStream_t)stream,
    (enum cudaStreamCaptureMode)mode)); }
CUresult CUDAAPI cuStreamBeginCapture_v2(CUstream stream, CUstreamCaptureMode mode)
    __attribute__((alias("cuStreamBeginCapture")));
CUresult CUDAAPI cuStreamBeginCapture_ptsz(CUstream stream,
                                           CUstreamCaptureMode mode)
{ return map_runtime(cudaStreamBeginCapture((cudaStream_t)stream,
    (enum cudaStreamCaptureMode)mode)); }
CUresult CUDAAPI cuStreamEndCapture(CUstream stream, CUgraph *graph)
{
    if (!graph)
        return CUDA_ERROR_INVALID_VALUE;
    cudaGraph_t runtime_graph = NULL;
    CUresult result = map_runtime(cudaStreamEndCapture((cudaStream_t)stream,
                                                        &runtime_graph));
    if (result == CUDA_SUCCESS)
        *graph = (CUgraph)runtime_graph;
    return result;
}
CUresult CUDAAPI cuStreamIsCapturing(CUstream stream,
                                     CUstreamCaptureStatus *status)
{
    if (!status)
        return CUDA_ERROR_INVALID_VALUE;
    enum cudaStreamCaptureStatus runtime_status;
    CUresult result = map_runtime(cudaStreamIsCapturing((cudaStream_t)stream,
                                                         &runtime_status));
    if (result == CUDA_SUCCESS)
        *status = (CUstreamCaptureStatus)runtime_status;
    return result;
}
CUresult CUDAAPI cuStreamBeginCaptureToGraph(CUstream stream, CUgraph graph,
    const CUgraphNode *deps, const CUGraphEdgeData *edge_data, size_t count,
    CUstreamCaptureMode mode)
{
    if (edge_data)
        return CUDA_ERROR_NOT_SUPPORTED;
    return map_runtime(cudaStreamBeginCaptureToGraph((cudaStream_t)stream,
        (cudaGraph_t)graph, (const cudaGraphNode_t *)deps, NULL, count,
        (enum cudaStreamCaptureMode)mode));
}
CUresult CUDAAPI cuStreamUpdateCaptureDependencies(CUstream stream,
    CUgraphNode *deps, size_t count, unsigned int flags)
{ return map_runtime(cudaStreamUpdateCaptureDependencies((cudaStream_t)stream,
    (cudaGraphNode_t *)deps, count, flags)); }
CUresult CUDAAPI cuThreadExchangeStreamCaptureMode(CUstreamCaptureMode *mode)
{
    if (!mode)
        return CUDA_ERROR_INVALID_VALUE;
    enum cudaStreamCaptureMode runtime_mode = (enum cudaStreamCaptureMode)*mode;
    CUresult result = map_runtime(cudaThreadExchangeStreamCaptureMode(&runtime_mode));
    if (result == CUDA_SUCCESS)
        *mode = (CUstreamCaptureMode)runtime_mode;
    return result;
}
CUresult CUDAAPI cuGraphDebugDotPrint(CUgraph graph, const char *path,
                                      unsigned int flags)
{ return map_runtime(cudaGraphDebugDotPrint((cudaGraph_t)graph, path, flags)); }

CUresult CUDAAPI cuDeviceCanAccessPeer(int *can_access, CUdevice device,
                                       CUdevice peer_device)
{ return map_runtime(cudaDeviceCanAccessPeer(can_access, (int)device, (int)peer_device)); }

CUresult CUDAAPI cuDeviceGraphMemTrim(CUdevice device)
{ return map_runtime(cudaDeviceGraphMemTrim((int)device)); }

CUresult CUDAAPI cuDeviceGetGraphMemAttribute(CUdevice device,
    CUgraphMem_attribute attribute, void *value)
{ return map_runtime(cudaDeviceGetGraphMemAttribute((int)device,
    (enum cudaGraphMemAttributeType)attribute, value)); }

CUresult CUDAAPI cuDeviceSetGraphMemAttribute(CUdevice device,
    CUgraphMem_attribute attribute, void *value)
{ return map_runtime(cudaDeviceSetGraphMemAttribute((int)device,
    (enum cudaGraphMemAttributeType)attribute, value)); }

CUresult CUDAAPI cuFuncSetAttribute(CUfunction function,
    CUfunction_attribute attribute, int value)
{ return map_runtime(cudaFuncSetAttribute((const void *)function,
    (enum cudaFuncAttribute)attribute, value)); }

CUresult CUDAAPI cuFuncSetCacheConfig(CUfunction function, CUfunc_cache config)
{ return map_runtime(cudaFuncSetCacheConfig((const void *)function,
    (enum cudaFuncCache)config)); }

CUresult CUDAAPI cuFuncSetSharedMemConfig(CUfunction function,
    CUsharedconfig config)
{ return map_runtime(cudaFuncSetSharedMemConfig((const void *)function,
    (enum cudaSharedMemConfig)config)); }

_Static_assert(sizeof(CUipcMemHandle) == sizeof(cudaIpcMemHandle_t),
               "Driver and Runtime IPC handles must have matching layouts");

CUresult CUDAAPI cuIpcGetMemHandle(CUipcMemHandle *handle, CUdeviceptr ptr)
{
    if (!handle)
        return CUDA_ERROR_INVALID_VALUE;
    cudaIpcMemHandle_t runtime_handle;
    CUresult result = map_runtime(cudaIpcGetMemHandle(&runtime_handle,
        (void *)(uintptr_t)ptr));
    if (result == CUDA_SUCCESS)
        memcpy(handle, &runtime_handle, sizeof(*handle));
    return result;
}

CUresult CUDAAPI cuIpcOpenMemHandle(CUdeviceptr *ptr, CUipcMemHandle handle,
                                    unsigned int flags)
{
    if (!ptr)
        return CUDA_ERROR_INVALID_VALUE;
    cudaIpcMemHandle_t runtime_handle;
    memcpy(&runtime_handle, &handle, sizeof(runtime_handle));
    void *runtime_ptr = NULL;
    CUresult result = map_runtime(cudaIpcOpenMemHandle(&runtime_ptr,
        runtime_handle, flags));
    if (result == CUDA_SUCCESS)
        *ptr = (CUdeviceptr)(uintptr_t)runtime_ptr;
    return result;
}

CUresult CUDAAPI cuIpcCloseMemHandle(CUdeviceptr ptr)
{ return map_runtime(cudaIpcCloseMemHandle((void *)(uintptr_t)ptr)); }

CUresult CUDAAPI cuLibraryLoadData(CUlibrary *library, const void *code,
    CUjit_option *jit_options, void **jit_values, unsigned int jit_count,
    CUlibraryOption *library_options, void **library_values,
    unsigned int library_count)
{
    return map_runtime(cudaLibraryLoadData((cudaLibrary_t *)library, code,
        (int *)jit_options, jit_values, jit_count, (int *)library_options,
        library_values, library_count));
}

CUresult CUDAAPI cuLibraryLoadFromFile(CUlibrary *library, const char *file,
    CUjit_option *jit_options, void **jit_values, unsigned int jit_count,
    CUlibraryOption *library_options, void **library_values,
    unsigned int library_count)
{
    return map_runtime(cudaLibraryLoadFromFile((cudaLibrary_t *)library, file,
        (int *)jit_options, jit_values, jit_count, (int *)library_options,
        library_values, library_count));
}

CUresult CUDAAPI cuLibraryUnload(CUlibrary library)
{ return map_runtime(cudaLibraryUnload((cudaLibrary_t)library)); }

CUresult CUDAAPI cuLibraryGetKernel(CUkernel *kernel, CUlibrary library,
                                    const char *name)
{ return map_runtime(cudaLibraryGetKernel((cudaKernel_t *)kernel,
    (cudaLibrary_t)library, name)); }

CUresult CUDAAPI cuLibraryGetKernelCount(unsigned int *count, CUlibrary library)
{ return map_runtime(cudaLibraryGetKernelCount(count, (cudaLibrary_t)library)); }

CUresult CUDAAPI cuLibraryEnumerateKernels(CUkernel *kernels,
    unsigned int count, CUlibrary library)
{ return map_runtime(cudaLibraryEnumerateKernels((cudaKernel_t *)kernels,
    count, (cudaLibrary_t)library)); }

CUresult CUDAAPI cuLibraryGetModule(CUmodule *module, CUlibrary library)
{
    if (!module || !library)
        return CUDA_ERROR_INVALID_VALUE;
    corexRemoteModule_t runtime_module = NULL;
    CUresult result = map_runtime(corexRemoteLibraryGetModule(
        &runtime_module, (cudaLibrary_t)library));
    if (result == CUDA_SUCCESS)
        *module = (CUmodule)runtime_module;
    return result;
}

CUresult CUDAAPI cuKernelGetFunction(CUfunction *function, CUkernel kernel)
{
    if (!function || !kernel)
        return CUDA_ERROR_INVALID_VALUE;
    CUresult result = map_runtime(corexRemoteKernelGetInfo(
        (cudaKernel_t)kernel, NULL, NULL, 0, NULL, NULL, NULL));
    if (result == CUDA_SUCCESS)
        *function = (CUfunction)kernel;
    return result;
}

CUresult CUDAAPI cuKernelGetLibrary(CUlibrary *library, CUkernel kernel)
{
    if (!library || !kernel)
        return CUDA_ERROR_INVALID_VALUE;
    corexRemoteModule_t module = NULL;
    CUresult result = map_runtime(corexRemoteKernelGetInfo(
        (cudaKernel_t)kernel, &module, NULL, 0, NULL, NULL, NULL));
    if (result == CUDA_SUCCESS)
        *library = (CUlibrary)module;
    return result;
}

CUresult CUDAAPI cuKernelGetName(const char **name, CUkernel kernel)
{
    if (!name || !kernel)
        return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(corexRemoteKernelGetInfo(
        (cudaKernel_t)kernel, NULL, name, 0, NULL, NULL, NULL));
}

CUresult CUDAAPI cuKernelGetParamInfo(CUkernel kernel, size_t param_index,
    size_t *param_offset, size_t *param_size)
{
    if (!kernel || !param_offset)
        return CUDA_ERROR_INVALID_VALUE;
    return map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)kernel, NULL,
        NULL, param_index, param_offset, param_size, NULL));
}

CUresult CUDAAPI cuKernelGetAttribute(int *value,
    CUfunction_attribute attribute, CUkernel kernel, CUdevice device)
{
    if (!value || !kernel)
        return CUDA_ERROR_INVALID_VALUE;
    (void)attribute;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    checked = map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)kernel,
        NULL, NULL, 0, NULL, NULL, NULL));
    return checked == CUDA_SUCCESS ? CUDA_ERROR_NOT_SUPPORTED : checked;
}

CUresult CUDAAPI cuKernelSetAttribute(CUfunction_attribute attribute, int value,
                                      CUkernel kernel, CUdevice device)
{
    if (!kernel)
        return CUDA_ERROR_INVALID_VALUE;
    (void)attribute;
    (void)value;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    checked = map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)kernel,
        NULL, NULL, 0, NULL, NULL, NULL));
    return checked == CUDA_SUCCESS ? CUDA_ERROR_NOT_SUPPORTED : checked;
}

CUresult CUDAAPI cuKernelSetCacheConfig(CUkernel kernel, CUfunc_cache config,
                                        CUdevice device)
{
    if (!kernel)
        return CUDA_ERROR_INVALID_VALUE;
    (void)config;
    CUresult checked = check_device(device);
    if (checked != CUDA_SUCCESS)
        return checked;
    checked = map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)kernel,
        NULL, NULL, 0, NULL, NULL, NULL));
    return checked == CUDA_SUCCESS ? CUDA_ERROR_NOT_SUPPORTED : checked;
}

CUresult CUDAAPI cuMemcpyAsync(CUdeviceptr dst, CUdeviceptr src,
                               size_t bytes, CUstream stream)
{
    return map_runtime(cudaMemcpyAsync((void *)(uintptr_t)dst,
        (const void *)(uintptr_t)src, bytes, cudaMemcpyDefault,
        (cudaStream_t)stream));
}

CUresult CUDAAPI cuLaunchHostFunc(CUstream stream, CUhostFn function,
                                  void *user_data)
{ return map_runtime(cudaLaunchHostFunc((cudaStream_t)stream,
    (cudaHostFn_t)function, user_data)); }

typedef struct {
    CUstreamCallback callback;
    void *user_data;
} DriverStreamCallback;

static void CUDA_CB driver_stream_callback(cudaStream_t stream,
                                             cudaError_t status,
                                             void *user_data)
{
    DriverStreamCallback *callback = (DriverStreamCallback *)user_data;
    callback->callback((CUstream)stream, map_runtime(status), callback->user_data);
    free(callback);
}

CUresult CUDAAPI cuStreamAddCallback(CUstream stream,
    CUstreamCallback callback, void *user_data, unsigned int flags)
{
    if (!callback)
        return CUDA_ERROR_INVALID_VALUE;
    DriverStreamCallback *state = (DriverStreamCallback *)malloc(sizeof(*state));
    if (!state)
        return CUDA_ERROR_OUT_OF_MEMORY;
    state->callback = callback;
    state->user_data = user_data;
    CUresult result = map_runtime(cudaStreamAddCallback((cudaStream_t)stream,
        driver_stream_callback, state, flags));
    if (result != CUDA_SUCCESS)
        free(state);
    return result;
}

CUresult CUDAAPI cuStreamCopyAttributes(CUstream dst, CUstream src)
{ return map_runtime(cudaStreamCopyAttributes((cudaStream_t)dst,
    (cudaStream_t)src)); }

static cudaStreamAttrValue driver_stream_attr_to_runtime(
    CUstreamAttrID attribute, const CUstreamAttrValue *value)
{
    cudaStreamAttrValue runtime_value = {0};
    if (attribute == CU_STREAM_ATTRIBUTE_ACCESS_POLICY_WINDOW) {
        runtime_value.accessPolicyWindow.base_ptr = value->accessPolicyWindow.base_ptr;
        runtime_value.accessPolicyWindow.num_bytes = value->accessPolicyWindow.num_bytes;
        runtime_value.accessPolicyWindow.hitRatio = value->accessPolicyWindow.hitRatio;
        runtime_value.accessPolicyWindow.hitProp =
            (enum cudaAccessProperty)value->accessPolicyWindow.hitProp;
        runtime_value.accessPolicyWindow.missProp =
            (enum cudaAccessProperty)value->accessPolicyWindow.missProp;
    } else if (attribute == CU_STREAM_ATTRIBUTE_SYNCHRONIZATION_POLICY) {
        runtime_value.syncPolicy = (int)value->syncPolicy;
    }
    return runtime_value;
}

static void driver_stream_attr_from_runtime(CUstreamAttrID attribute,
    const cudaStreamAttrValue *runtime_value, CUstreamAttrValue *value)
{
    if (attribute == CU_STREAM_ATTRIBUTE_ACCESS_POLICY_WINDOW) {
        value->accessPolicyWindow.base_ptr = runtime_value->accessPolicyWindow.base_ptr;
        value->accessPolicyWindow.num_bytes = runtime_value->accessPolicyWindow.num_bytes;
        value->accessPolicyWindow.hitRatio = runtime_value->accessPolicyWindow.hitRatio;
        value->accessPolicyWindow.hitProp =
            (CUaccessProperty)runtime_value->accessPolicyWindow.hitProp;
        value->accessPolicyWindow.missProp =
            (CUaccessProperty)runtime_value->accessPolicyWindow.missProp;
    } else if (attribute == CU_STREAM_ATTRIBUTE_SYNCHRONIZATION_POLICY) {
        value->syncPolicy = (CUsynchronizationPolicy)runtime_value->syncPolicy;
    }
}

CUresult CUDAAPI cuStreamGetAttribute(CUstream stream, CUstreamAttrID attribute,
                                      CUstreamAttrValue *value)
{
    if (!value)
        return CUDA_ERROR_INVALID_VALUE;
    cudaStreamAttrValue runtime_value = {0};
    CUresult result = map_runtime(cudaStreamGetAttribute((cudaStream_t)stream,
        (enum cudaStreamAttrID)attribute, &runtime_value));
    if (result == CUDA_SUCCESS)
        driver_stream_attr_from_runtime(attribute, &runtime_value, value);
    return result;
}

CUresult CUDAAPI cuStreamSetAttribute(CUstream stream, CUstreamAttrID attribute,
                                     const CUstreamAttrValue *value)
{
    if (!value)
        return CUDA_ERROR_INVALID_VALUE;
    cudaStreamAttrValue runtime_value =
        driver_stream_attr_to_runtime(attribute, value);
    return map_runtime(cudaStreamSetAttribute((cudaStream_t)stream,
        (enum cudaStreamAttrID)attribute, &runtime_value));
}

CUresult CUDAAPI cuStreamGetCaptureInfo(CUstream stream,
    CUstreamCaptureStatus *status, cuuint64_t *id)
{
    if (!status || !id)
        return CUDA_ERROR_INVALID_VALUE;
    enum cudaStreamCaptureStatus runtime_status;
    unsigned long long runtime_id = 0;
    CUresult result = map_runtime(cudaStreamGetCaptureInfo((cudaStream_t)stream,
        &runtime_status, &runtime_id));
    if (result == CUDA_SUCCESS) {
        *status = (CUstreamCaptureStatus)runtime_status;
        *id = (cuuint64_t)runtime_id;
    }
    return result;
}

CUresult CUDAAPI cuStreamGetCaptureInfo_v2(CUstream stream,
    CUstreamCaptureStatus *status, cuuint64_t *id, CUgraph *graph,
    const CUgraphNode **dependencies, size_t *dependency_count)
{
    if (!status || !id)
        return CUDA_ERROR_INVALID_VALUE;
    enum cudaStreamCaptureStatus runtime_status;
    unsigned long long runtime_id = 0;
    cudaGraph_t runtime_graph = NULL;
    const cudaGraphNode_t *runtime_dependencies = NULL;
    size_t runtime_dependency_count = 0;
    CUresult result = map_runtime(cudaStreamGetCaptureInfo_v2(
        (cudaStream_t)stream, &runtime_status, &runtime_id,
        graph ? &runtime_graph : NULL,
        dependencies ? &runtime_dependencies : NULL,
        dependency_count ? &runtime_dependency_count : NULL));
    if (result == CUDA_SUCCESS) {
        *status = (CUstreamCaptureStatus)runtime_status;
        *id = (cuuint64_t)runtime_id;
        if (graph)
            *graph = (CUgraph)runtime_graph;
        if (dependencies)
            *dependencies = (const CUgraphNode *)runtime_dependencies;
        if (dependency_count)
            *dependency_count = runtime_dependency_count;
    }
    return result;
}

typedef struct DriverLegacyLaunchState {
    CUfunction function;
    unsigned int block_x;
    unsigned int block_y;
    unsigned int block_z;
    unsigned int shared_bytes;
    unsigned char *parameters;
    size_t parameter_bytes;
    int block_shape_set;
    int parameter_size_set;
    struct DriverLegacyLaunchState *next;
} DriverLegacyLaunchState;

static pthread_key_t g_driver_legacy_state_key;
static pthread_once_t g_driver_legacy_state_key_once = PTHREAD_ONCE_INIT;
static int g_driver_legacy_state_key_status;

static void driver_legacy_state_destroy(void *opaque)
{
    DriverLegacyLaunchState *state = (DriverLegacyLaunchState *)opaque;
    while (state) {
        DriverLegacyLaunchState *next = state->next;
        free(state->parameters);
        free(state);
        state = next;
    }
}

static void driver_legacy_state_key_init(void)
{
    g_driver_legacy_state_key_status = pthread_key_create(
        &g_driver_legacy_state_key, driver_legacy_state_destroy);
}

static DriverLegacyLaunchState *driver_legacy_state(CUfunction function,
                                                     int create)
{
    if (pthread_once(&g_driver_legacy_state_key_once,
                     driver_legacy_state_key_init) != 0 ||
        g_driver_legacy_state_key_status != 0)
        return NULL;
    DriverLegacyLaunchState *head = (DriverLegacyLaunchState *)
        pthread_getspecific(g_driver_legacy_state_key);
    for (DriverLegacyLaunchState *state = head; state; state = state->next)
        if (state->function == function)
            return state;
    if (!create)
        return NULL;
    DriverLegacyLaunchState *state = (DriverLegacyLaunchState *)calloc(
        1, sizeof(*state));
    if (!state)
        return NULL;
    state->function = function;
    state->next = head;
    if (pthread_setspecific(g_driver_legacy_state_key, state) != 0) {
        free(state);
        return NULL;
    }
    return state;
}

static CUresult driver_legacy_check_function(CUfunction function)
{
    if (!function)
        return CUDA_ERROR_INVALID_HANDLE;
    return map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)function,
        NULL, NULL, 0, NULL, NULL, NULL));
}

CUresult CUDAAPI cuFuncSetBlockShape(CUfunction function, int x, int y, int z)
{
    CUresult result = driver_legacy_check_function(function);
    if (result != CUDA_SUCCESS)
        return result;
    if (x <= 0 || y <= 0 || z <= 0)
        return CUDA_ERROR_INVALID_VALUE;
    DriverLegacyLaunchState *state = driver_legacy_state(function, 1);
    if (!state)
        return CUDA_ERROR_OUT_OF_MEMORY;
    state->block_x = (unsigned int)x;
    state->block_y = (unsigned int)y;
    state->block_z = (unsigned int)z;
    state->block_shape_set = 1;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuFuncSetSharedSize(CUfunction function, unsigned int bytes)
{
    CUresult result = driver_legacy_check_function(function);
    if (result != CUDA_SUCCESS)
        return result;
    DriverLegacyLaunchState *state = driver_legacy_state(function, 1);
    if (!state)
        return CUDA_ERROR_OUT_OF_MEMORY;
    state->shared_bytes = bytes;
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuParamSetSize(CUfunction function, unsigned int numbytes)
{
    CUresult result = driver_legacy_check_function(function);
    if (result != CUDA_SUCCESS)
        return result;
    DriverLegacyLaunchState *state = driver_legacy_state(function, 1);
    if (!state)
        return CUDA_ERROR_OUT_OF_MEMORY;
    unsigned char *parameters = numbytes
        ? (unsigned char *)calloc((size_t)numbytes, 1) : NULL;
    if (numbytes && !parameters)
        return CUDA_ERROR_OUT_OF_MEMORY;
    free(state->parameters);
    state->parameters = parameters;
    state->parameter_bytes = (size_t)numbytes;
    state->parameter_size_set = 1;
    return CUDA_SUCCESS;
}

static CUresult driver_legacy_store_parameter(CUfunction function, int offset,
    const void *ptr, unsigned int numbytes)
{
    CUresult result = driver_legacy_check_function(function);
    if (result != CUDA_SUCCESS)
        return result;
    if (offset < 0 || (numbytes && !ptr))
        return CUDA_ERROR_INVALID_VALUE;
    DriverLegacyLaunchState *state = driver_legacy_state(function, 0);
    if (!state || !state->parameter_size_set ||
        (size_t)offset > state->parameter_bytes ||
        (size_t)numbytes > state->parameter_bytes - (size_t)offset)
        return CUDA_ERROR_INVALID_VALUE;
    if (numbytes)
        memcpy(state->parameters + (size_t)offset, ptr, numbytes);
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuParamSetv(CUfunction function, int offset, void *ptr,
                             unsigned int numbytes)
{
    return driver_legacy_store_parameter(function, offset, ptr, numbytes);
}

CUresult CUDAAPI cuParamSeti(CUfunction function, int offset,
                             unsigned int value)
{
    return driver_legacy_store_parameter(function, offset, &value,
                                         sizeof(value));
}

CUresult CUDAAPI cuParamSetf(CUfunction function, int offset, float value)
{
    return driver_legacy_store_parameter(function, offset, &value,
                                         sizeof(value));
}

static CUresult driver_legacy_launch(CUfunction function,
    unsigned int grid_x, unsigned int grid_y, unsigned int grid_z,
    CUstream stream)
{
    CUresult result = driver_legacy_check_function(function);
    if (result != CUDA_SUCCESS)
        return result;
    DriverLegacyLaunchState *state = driver_legacy_state(function, 0);
    if (!state || !state->block_shape_set)
        return CUDA_ERROR_INVALID_VALUE;

    size_t parameter_count = 0;
    result = map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)function,
        NULL, NULL, 0, NULL, NULL, &parameter_count));
    if (result != CUDA_SUCCESS)
        return result;
    if (parameter_count && !state->parameter_size_set)
        return CUDA_ERROR_INVALID_VALUE;
    if (parameter_count > SIZE_MAX / sizeof(void *))
        return CUDA_ERROR_INVALID_VALUE;
    void **kernel_params = parameter_count
        ? (void **)malloc(parameter_count * sizeof(*kernel_params)) : NULL;
    if (parameter_count && !kernel_params)
        return CUDA_ERROR_OUT_OF_MEMORY;
    for (size_t i = 0; i < parameter_count; ++i) {
        size_t offset = 0, size = 0;
        result = map_runtime(corexRemoteKernelGetInfo((cudaKernel_t)function,
            NULL, NULL, i, &offset, &size, NULL));
        if (result != CUDA_SUCCESS)
            break;
        if (!size || offset > state->parameter_bytes ||
            size > state->parameter_bytes - offset || !state->parameters) {
            result = CUDA_ERROR_INVALID_VALUE;
            break;
        }
        kernel_params[i] = state->parameters + offset;
    }
    if (result == CUDA_SUCCESS)
        result = cuLaunchKernel(function, grid_x, grid_y, grid_z,
            state->block_x, state->block_y, state->block_z,
            state->shared_bytes, stream, kernel_params, NULL);
    free(kernel_params);
    return result;
}

CUresult CUDAAPI cuLaunch(CUfunction function)
{
    return driver_legacy_launch(function, 1, 1, 1, NULL);
}

CUresult CUDAAPI cuLaunchGrid(CUfunction function,
                              int grid_width, int grid_height)
{
    if (grid_width <= 0 || grid_height <= 0)
        return CUDA_ERROR_INVALID_VALUE;
    return driver_legacy_launch(function, (unsigned int)grid_width,
        (unsigned int)grid_height, 1, NULL);
}

CUresult CUDAAPI cuLaunchGridAsync(CUfunction function,
    int grid_width, int grid_height, CUstream stream)
{
    if (grid_width <= 0 || grid_height <= 0)
        return CUDA_ERROR_INVALID_VALUE;
    return driver_legacy_launch(function, (unsigned int)grid_width,
        (unsigned int)grid_height, 1, stream);
}
