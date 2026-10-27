#include <cuda.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    CUdevice device;
    int pool_fd;
    CUmemPoolPtrExportData exported_pointer;
    pthread_barrier_t *contexts_live;
    CUresult import_pool_result;
    CUresult access_result;
    CUresult import_pointer_result;
    CUresult context_result;
    CUresult independent_memory_result;
    unsigned char imported_value;
    unsigned char independent_value;
} ImporterArgs;

static CUresult importer_run(ImporterArgs *args)
{
    CUcontext context = NULL;
    CUstream stream = NULL;
    CUmemoryPool imported_pool = NULL;
    CUdeviceptr imported_pointer = 0;
    CUdeviceptr independent_pointer = 0;
    CUresult result = cuCtxCreate(&context, 0, args->device);
    args->context_result = result;
    pthread_barrier_wait(args->contexts_live);
    if (result != CUDA_SUCCESS)
        return result;

    result = cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING);
    if (result != CUDA_SUCCESS)
        goto done;

    result = cuMemPoolImportFromShareableHandle(
        &imported_pool, (void *)(intptr_t)args->pool_fd,
        CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR, 0);
    args->import_pool_result = result;
    if (result == CUDA_SUCCESS) {
        CUmemAccessDesc access = {0};
        access.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
        access.location.id = args->device;
        access.flags = CU_MEM_ACCESS_FLAGS_PROT_READWRITE;
        result = cuMemPoolSetAccess(imported_pool, &access, 1);
        args->access_result = result;
        if (result == CUDA_SUCCESS) {
            args->import_pointer_result = cuMemPoolImportPointer(
                &imported_pointer, imported_pool, &args->exported_pointer);
            if (args->import_pointer_result == CUDA_SUCCESS) {
                result = cuMemcpyDtoH(&args->imported_value,
                                     imported_pointer, 1);
            }
        }
    }

    if (result == CUDA_SUCCESS || args->import_pool_result == CUDA_SUCCESS) {
        CUresult allocation = cuMemAlloc(&independent_pointer, 4096);
        if (allocation == CUDA_SUCCESS) {
            allocation = cuMemsetD8(independent_pointer, 0x7c, 4096);
            if (allocation == CUDA_SUCCESS)
                allocation = cuMemcpyDtoH(&args->independent_value,
                                          independent_pointer, 1);
            CUresult free_result = cuMemFree(independent_pointer);
            independent_pointer = 0;
            if (allocation == CUDA_SUCCESS)
                allocation = free_result;
        }
        args->independent_memory_result = allocation;
    }

done:
    if (independent_pointer)
        cuMemFree(independent_pointer);
    if (imported_pool)
        cuMemPoolDestroy(imported_pool);
    if (stream)
        cuStreamDestroy(stream);
    CUresult destroy = cuCtxDestroy(context);
    return result != CUDA_SUCCESS ? result : destroy;
}

static void *importer_thread(void *opaque)
{
    ImporterArgs *args = opaque;
    return (void *)(intptr_t)importer_run(args);
}

static CUresult report(const char *name, CUresult result)
{
    printf("%s=%d\n", name, (int)result);
    return result;
}

#define REPORT(name, call) report(name, (call))

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    CUdevice device = 0;
    CUcontext exporter_context = NULL;
    CUstream stream = NULL;
    CUmemoryPool pool = NULL;
    CUdeviceptr pointer = 0;
    int pool_fd = -1;
    pthread_t thread;
    int thread_started = 0;
    CUresult result;
    ImporterArgs args = {0};

    if (REPORT("cuInit", cuInit(0)) != CUDA_SUCCESS)
        return 1;
    int device_count = 0;
    if (REPORT("cuDeviceGetCount", cuDeviceGetCount(&device_count)) != CUDA_SUCCESS ||
        device_count < 1)
        return 1;
    if (REPORT("cuDeviceGet", cuDeviceGet(&device, 0)) != CUDA_SUCCESS)
        return 1;

    result = cuCtxCreate(&exporter_context, 0, device);
    if (REPORT("EXPORTER_CONTEXT_CREATE", result) != CUDA_SUCCESS)
        return 1;

    CUmemPoolProps properties = {0};
    properties.allocType = CU_MEM_ALLOCATION_TYPE_PINNED;
    properties.handleTypes = CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR;
    properties.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
    properties.location.id = device;
    result = cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING);
    if (REPORT("EXPORTER_STREAM_CREATE", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuMemPoolCreate(&pool, &properties);
    if (REPORT("EXPORTABLE_POOL_CREATE", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuMemPoolExportToShareableHandle(
        &pool_fd, pool, CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR, 0);
    if (REPORT("POOL_EXPORT", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuMemAllocFromPoolAsync(&pointer, 4096, pool, stream);
    if (REPORT("EXPORTER_POOL_ALLOC", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuMemsetD8Async(pointer, 0x5a, 4096, stream);
    if (REPORT("EXPORTER_POOL_FILL", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuStreamSynchronize(stream);
    if (REPORT("EXPORTER_STREAM_SYNC", result) != CUDA_SUCCESS)
        goto cleanup;
    result = cuMemPoolExportPointer(&args.exported_pointer, pointer);
    if (REPORT("POINTER_EXPORT", result) != CUDA_SUCCESS)
        goto cleanup;

    args.device = device;
    args.pool_fd = pool_fd;
    pthread_barrier_t contexts_live;
    result = pthread_barrier_init(&contexts_live, NULL, 2);
    if (result != 0) {
        fprintf(stderr, "pthread_barrier_init=%d\n", result);
        goto cleanup;
    }
    args.contexts_live = &contexts_live;
    args.import_pool_result = CUDA_ERROR_UNKNOWN;
    args.access_result = CUDA_ERROR_UNKNOWN;
    args.import_pointer_result = CUDA_ERROR_UNKNOWN;
    args.independent_memory_result = CUDA_ERROR_UNKNOWN;
    result = pthread_create(&thread, NULL, importer_thread, &args);
    if (result != 0) {
        fprintf(stderr, "pthread_create=%d\n", result);
        goto cleanup;
    }
    thread_started = 1;
    pthread_barrier_wait(&contexts_live);

    unsigned char exporter_value = 0;
    result = cuMemcpyDtoH(&exporter_value, pointer, 1);
    REPORT("EXPORTER_DATA_READ", result);
    printf("EXPORTER_DATA=%u\n", exporter_value);

    void *thread_result = NULL;
    result = pthread_join(thread, &thread_result);
    if (result != 0) {
        fprintf(stderr, "pthread_join=%d\n", result);
        goto cleanup;
    }
    thread_started = 0;
    pthread_barrier_destroy(&contexts_live);
    REPORT("IMPORTER_CONTEXT_CREATE", args.context_result);
    REPORT("IMPORTER_POOL_IMPORT", args.import_pool_result);
    REPORT("IMPORTER_POOL_SET_ACCESS", args.access_result);
    REPORT("IMPORTER_POINTER_IMPORT", args.import_pointer_result);
    printf("IMPORTER_SHARED_DATA=%u\n", args.imported_value);
    REPORT("IMPORTER_INDEPENDENT_MEMORY", args.independent_memory_result);
    printf("IMPORTER_INDEPENDENT_DATA=%u\n", args.independent_value);
    printf("IMPORTER_THREAD_RESULT=%d\n", (int)(intptr_t)thread_result);

    if (args.context_result != CUDA_SUCCESS ||
        args.import_pool_result != CUDA_SUCCESS ||
        args.access_result != CUDA_SUCCESS ||
        (args.import_pointer_result != CUDA_SUCCESS &&
         args.import_pointer_result != CUDA_ERROR_NOT_SUPPORTED) ||
        args.independent_memory_result != CUDA_SUCCESS ||
        args.independent_value != 0x7c || exporter_value != 0x5a ||
        (args.import_pointer_result == CUDA_SUCCESS && args.imported_value != 0x5a))
        goto cleanup;

    result = CUDA_SUCCESS;
cleanup:
    if (thread_started)
        pthread_join(thread, NULL);
    if (pointer)
        cuMemFreeAsync(pointer, stream);
    if (stream)
        cuStreamSynchronize(stream);
    if (pool)
        cuMemPoolDestroy(pool);
    if (stream)
        cuStreamDestroy(stream);
    if (pool_fd >= 0)
        close(pool_fd);
    if (exporter_context)
        cuCtxDestroy(exporter_context);
    if (result == CUDA_SUCCESS)
        puts("MULTICONTEXT_POOL_PROBE=COMPLETE");
    else
        printf("MULTICONTEXT_POOL_PROBE=FAILED result=%d\n", (int)result);
    return result == CUDA_SUCCESS ? 0 : 1;
}
