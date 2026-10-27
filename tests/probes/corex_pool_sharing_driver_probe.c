#include <cuda.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    size_t bytes;
    CUmemPoolPtrExportData pointer;
    int stop;
} PoolPacket;

static int send_packet(int socket_fd, const PoolPacket *packet, int descriptor)
{
    struct iovec iov = {.iov_base = (void *)packet, .iov_len = sizeof(*packet)};
    char control[CMSG_SPACE(sizeof(descriptor))] = {0};
    struct msghdr message = {.msg_iov = &iov, .msg_iovlen = 1};
    if (descriptor >= 0) {
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        struct cmsghdr *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(descriptor));
        memcpy(CMSG_DATA(header), &descriptor, sizeof(descriptor));
    }
    return sendmsg(socket_fd, &message, 0) == (ssize_t)sizeof(*packet) ? 0 : -1;
}

static int receive_packet(int socket_fd, PoolPacket *packet, int *descriptor)
{
    struct iovec iov = {.iov_base = packet, .iov_len = sizeof(*packet)};
    char control[CMSG_SPACE(sizeof(*descriptor))] = {0};
    struct msghdr message = {
        .msg_iov = &iov,
        .msg_iovlen = 1,
        .msg_control = control,
        .msg_controllen = sizeof(control),
    };
    *descriptor = -1;
    if (recvmsg(socket_fd, &message, 0) != (ssize_t)sizeof(*packet))
        return -1;
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (!packet->stop && (!header || header->cmsg_level != SOL_SOCKET ||
                          header->cmsg_type != SCM_RIGHTS ||
                          header->cmsg_len != CMSG_LEN(sizeof(*descriptor))))
        return -1;
    if (header)
        memcpy(descriptor, CMSG_DATA(header), sizeof(*descriptor));
    return 0;
}

static int importer(int socket_fd)
{
    alarm(40);
    CUdevice device = 0;
    CUcontext context = NULL;
    CUresult setup = cuInit(0);
    if (setup == CUDA_SUCCESS)
        setup = cuDeviceGet(&device, 0);
    if (setup == CUDA_SUCCESS)
        setup = cuCtxCreate(&context, 0, device);
    printf("DRIVER_IMPORT_CONTEXT=%d\n", (int)setup);
    if (setup != CUDA_SUCCESS)
        return 1;
    for (;;) {
        PoolPacket packet = {0};
        int descriptor = -1;
        if (receive_packet(socket_fd, &packet, &descriptor) != 0)
            break;
        if (packet.stop) {
            cuCtxDestroy(context);
            return 0;
        }

        CUmemoryPool pool = NULL;
        CUdeviceptr pointer = 0;
        CUresult result = cuMemPoolImportFromShareableHandle(
            &pool, (void *)(intptr_t)descriptor,
            CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR, 0);
        printf("DRIVER_POOL_IMPORT bytes=%zu result=%d\n", packet.bytes, (int)result);
        if (result == CUDA_SUCCESS) {
            CUmemAccessDesc access = {0};
            access.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
            access.location.id = device;
            access.flags = CU_MEM_ACCESS_FLAGS_PROT_READWRITE;
            result = cuMemPoolSetAccess(pool, &access, 1);
            printf("DRIVER_POOL_ACCESS bytes=%zu result=%d\n", packet.bytes, (int)result);
        }
        if (result == CUDA_SUCCESS) {
            result = cuMemPoolImportPointer(&pointer, pool, &packet.pointer);
            printf("DRIVER_POINTER_IMPORT bytes=%zu result=%d\n", packet.bytes, (int)result);
        }
        if (result == CUDA_SUCCESS) {
            CUdeviceptr base = 0;
            size_t imported_bytes = 0;
            result = cuMemGetAddressRange(&base, &imported_bytes, pointer);
            printf("DRIVER_IMPORTED_RANGE bytes=%zu result=%d size=%zu\n",
                   packet.bytes, (int)result, imported_bytes);
            if (result == CUDA_SUCCESS && imported_bytes < packet.bytes)
                result = CUDA_ERROR_UNKNOWN;
        }
        if (result == CUDA_SUCCESS) {
            unsigned char value = 0;
            result = cuMemcpyDtoH(&value, pointer, 1);
            printf("DRIVER_SHARED_DATA bytes=%zu result=%d value=%u\n",
                   packet.bytes, (int)result, (unsigned)value);
            if (result == CUDA_SUCCESS && value != 0x5a)
                result = CUDA_ERROR_UNKNOWN;
        }
        if (pool) {
            CUresult destroy_result = cuMemPoolDestroy(pool);
            printf("DRIVER_IMPORTED_POOL_DESTROY bytes=%zu result=%d\n",
                   packet.bytes, (int)destroy_result);
            if (result == CUDA_SUCCESS && destroy_result == CUDA_SUCCESS) {
                unsigned char value = 0;
                CUresult data_result = cuMemcpyDtoH(&value, pointer, 1);
                printf("DRIVER_DATA_AFTER_POOL_DESTROY bytes=%zu result=%d value=%u\n",
                       packet.bytes, (int)data_result, (unsigned)value);
                if (data_result == CUDA_SUCCESS && value != 0x5a)
                    result = CUDA_ERROR_UNKNOWN;
            } else if (result == CUDA_SUCCESS) {
                result = destroy_result;
            }
            if (destroy_result == CUDA_SUCCESS)
                pool = NULL;
        }
        if (pointer) {
            CUresult free_result = cuMemFree(pointer);
            printf("DRIVER_IMPORTED_FREE bytes=%zu result=%d\n",
                   packet.bytes, (int)free_result);
            if (result == CUDA_SUCCESS)
                result = free_result;
        }
        close(descriptor);
        if (write(socket_fd, &result, sizeof(result)) != sizeof(result))
            return 1;
        if (result != CUDA_SUCCESS)
            break;
    }
    cuCtxDestroy(context);
    return 1;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int channel[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, channel) != 0)
        return 1;
    pid_t child = fork();
    if (child < 0)
        return 1;
    if (child == 0) {
        close(channel[0]);
        int result = importer(channel[1]);
        close(channel[1]);
        _exit(result);
    }
    close(channel[1]);
    alarm(50);

    CUresult result = cuInit(0);
    CUdevice device = 0;
    CUcontext context = NULL;
    CUstream stream = NULL;
    CUmemoryPool pool = NULL;
    int pool_fd = -1;
    if (result == CUDA_SUCCESS)
        result = cuDeviceGet(&device, 0);
    if (result == CUDA_SUCCESS)
        result = cuCtxCreate(&context, 0, device);
    printf("DRIVER_EXPORT_CONTEXT=%d\n", (int)result);
    if (result != CUDA_SUCCESS)
        goto cleanup;

    CUmemPoolProps properties = {0};
    properties.allocType = CU_MEM_ALLOCATION_TYPE_PINNED;
    properties.handleTypes = CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR;
    properties.location.type = CU_MEM_LOCATION_TYPE_DEVICE;
    properties.location.id = device;
    result = cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING);
    if (result == CUDA_SUCCESS)
        result = cuMemPoolCreate(&pool, &properties);
    printf("DRIVER_EXPORT_POOL_CREATE=%d\n", (int)result);
    if (result != CUDA_SUCCESS)
        goto cleanup;

    result = cuMemPoolExportToShareableHandle(
        &pool_fd, pool, CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR, 0);
    printf("DRIVER_POOL_EXPORT=%d\n", (int)result);
    if (result != CUDA_SUCCESS)
        goto cleanup;

    const size_t sizes[] = {4096, 4 * 1024 * 1024};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        CUdeviceptr pointer = 0;
        PoolPacket packet = {.bytes = sizes[i]};
        result = cuMemAllocFromPoolAsync(&pointer, sizes[i], pool, stream);
        if (result == CUDA_SUCCESS)
            result = cuMemsetD8Async(pointer, 0x5a, sizes[i], stream);
        if (result == CUDA_SUCCESS)
            result = cuStreamSynchronize(stream);
        if (result == CUDA_SUCCESS)
            result = cuMemPoolExportPointer(&packet.pointer, pointer);
        printf("DRIVER_POINTER_EXPORT bytes=%zu result=%d\n", sizes[i], (int)result);
        if (result != CUDA_SUCCESS)
            break;
        if (send_packet(channel[0], &packet, pool_fd) != 0 ||
            read(channel[0], &result, sizeof(result)) != sizeof(result)) {
            result = CUDA_ERROR_UNKNOWN;
            break;
        }
        printf("DRIVER_IMPORTER_RESULT bytes=%zu result=%d\n", sizes[i], (int)result);
        CUresult free_result = cuMemFreeAsync(pointer, stream);
        if (result == CUDA_SUCCESS)
            result = free_result;
        if (result == CUDA_SUCCESS)
            result = cuStreamSynchronize(stream);
        if (result != CUDA_SUCCESS)
            break;
    }

cleanup:
    {
        PoolPacket stop = {.stop = 1};
        (void)send_packet(channel[0], &stop, -1);
    }
    close(channel[0]);
    int status = 0;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
        result = CUDA_ERROR_UNKNOWN;
    if (pool_fd >= 0)
        close(pool_fd);
    if (pool)
        cuMemPoolDestroy(pool);
    if (stream)
        cuStreamDestroy(stream);
    if (context)
        cuCtxDestroy(context);
    printf("DRIVER_POOL_SHARING_PROBE=%s result=%d\n",
           result == CUDA_SUCCESS ? "PASS" : "FAIL", (int)result);
    return result == CUDA_SUCCESS ? 0 : 1;
}
