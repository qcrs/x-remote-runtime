#include <cuda.h>

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>

typedef struct {
    CUipcMemHandle handle;
    CUresult export_result;
} Handoff;

static int read_all(int fd, void *buffer, size_t bytes)
{
    unsigned char *cursor = buffer;
    while (bytes) {
        ssize_t count = read(fd, cursor, bytes);
        if (count <= 0)
            return -1;
        cursor += count;
        bytes -= (size_t)count;
    }
    return 0;
}

static int write_all(int fd, const void *buffer, size_t bytes)
{
    const unsigned char *cursor = buffer;
    while (bytes) {
        ssize_t count = write(fd, cursor, bytes);
        if (count <= 0)
            return -1;
        cursor += count;
        bytes -= (size_t)count;
    }
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int handoff[2];
    if (pipe(handoff) != 0)
        return 1;
    pid_t child = fork();
    if (child < 0)
        return 1;
    if (child == 0) {
        close(handoff[1]);
        Handoff received = {0};
        if (read_all(handoff[0], &received, sizeof(received)) != 0)
            _exit(1);
        CUdevice device;
        CUcontext context;
        CUresult result = cuInit(0);
        if (result == CUDA_SUCCESS)
            result = cuDeviceGet(&device, 0);
        if (result == CUDA_SUCCESS)
            result = cuCtxCreate(&context, 0, device);
        printf("IMPORT_CONTEXT_CREATE=%d\n", (int)result);
        if (result != CUDA_SUCCESS)
            _exit(1);

        CUdeviceptr imported = 0;
        result = cuIpcOpenMemHandle(&imported, received.handle,
                                    CU_IPC_MEM_LAZY_ENABLE_PEER_ACCESS);
        printf("IPC_OPEN=%d\n", (int)result);
        CUdeviceptr base = 0;
        size_t size = 0;
        CUresult range_result = result == CUDA_SUCCESS
            ? cuMemGetAddressRange(&base, &size, imported)
            : result;
        printf("IMPORTED_RANGE_QUERY=%d\n", (int)range_result);
        printf("IMPORTED_RANGE_SIZE=%zu\n", size);
        if (result == CUDA_SUCCESS)
            cuIpcCloseMemHandle(imported);
        cuCtxDestroy(context);
        _exit(range_result == CUDA_SUCCESS && size == 8192 ? 0 : 1);
    }

    close(handoff[0]);
    CUdevice device;
    CUcontext context;
    CUresult result = cuInit(0);
    if (result == CUDA_SUCCESS)
        result = cuDeviceGet(&device, 0);
    if (result == CUDA_SUCCESS)
        result = cuCtxCreate(&context, 0, device);
    printf("EXPORT_CONTEXT_CREATE=%d\n", (int)result);
    if (result != CUDA_SUCCESS)
        return 1;

    CUdeviceptr pointer = 0;
    result = cuMemAlloc(&pointer, 8192);
    printf("EXPORT_ALLOC=%d\n", (int)result);
    Handoff sent = {0};
    if (result == CUDA_SUCCESS) {
        result = cuIpcGetMemHandle(&sent.handle, pointer);
        sent.export_result = result;
    }
    printf("IPC_EXPORT=%d\n", (int)result);
    if (result != CUDA_SUCCESS || write_all(handoff[1], &sent, sizeof(sent)) != 0)
        return 1;
    close(handoff[1]);

    int status = 0;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
        return 1;
    cuMemFree(pointer);
    cuCtxDestroy(context);
    puts("IPC_RANGE_PROBE=COMPLETE");
    return 0;
}
