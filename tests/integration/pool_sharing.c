#include <cuda_runtime_api.h>

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { POOL_COUNT = 2 };
static const size_t pool_sizes[POOL_COUNT] = {4096, 4 * 1024 * 1024};
static const unsigned char pool_values[POOL_COUNT] = {0x3a, 0x6b};

typedef struct {
    size_t bytes[POOL_COUNT];
    struct cudaMemPoolPtrExportData pointers[POOL_COUNT];
} PoolHandoff;

static int read_all(int fd, void *buffer, size_t bytes)
{
    unsigned char *cursor = buffer;
    while (bytes) {
        ssize_t count = read(fd, cursor, bytes);
        if (count < 0 && errno == EINTR)
            continue;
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
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        cursor += count;
        bytes -= (size_t)count;
    }
    return 0;
}

static int send_handoff(int socket_fd, const PoolHandoff *handoff, int descriptor)
{
    struct iovec iov = {.iov_base = (void *)handoff, .iov_len = sizeof(*handoff)};
    char control[CMSG_SPACE(sizeof(descriptor))] = {0};
    struct msghdr message = {.msg_iov = &iov, .msg_iovlen = 1};
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(descriptor));
    memcpy(CMSG_DATA(header), &descriptor, sizeof(descriptor));
    return sendmsg(socket_fd, &message, 0) == (ssize_t)sizeof(*handoff) ? 0 : -1;
}

static int receive_handoff(int socket_fd, PoolHandoff *handoff, int *descriptor)
{
    struct iovec iov = {.iov_base = handoff, .iov_len = sizeof(*handoff)};
    char control[CMSG_SPACE(sizeof(*descriptor))] = {0};
    struct msghdr message = {
        .msg_iov = &iov,
        .msg_iovlen = 1,
        .msg_control = control,
        .msg_controllen = sizeof(control),
    };
    *descriptor = -1;
    if (recvmsg(socket_fd, &message, MSG_CMSG_CLOEXEC) != (ssize_t)sizeof(*handoff) ||
        (message.msg_flags & MSG_CTRUNC))
        return -1;
    for (struct cmsghdr *header = CMSG_FIRSTHDR(&message); header;
         header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS ||
            header->cmsg_len != CMSG_LEN(sizeof(*descriptor)) || *descriptor >= 0)
            return -1;
        memcpy(descriptor, CMSG_DATA(header), sizeof(*descriptor));
    }
    return *descriptor >= 0 ? 0 : -1;
}

static int exporter(int channel, int control)
{
    alarm(60);
    struct cudaMemPoolProps properties = {0};
    properties.allocType = cudaMemAllocationTypePinned;
    properties.handleTypes = cudaMemHandleTypePosixFileDescriptor;
    properties.location.type = cudaMemLocationTypeDevice;
    properties.location.id = 0;

    cudaMemPool_t pool = NULL;
    cudaStream_t stream = NULL;
    int shareable_handle = -1;
    void *pointers[POOL_COUNT] = {0};
    PoolHandoff handoff = {0};

    if (cudaMemPoolCreate(&pool, &properties) != cudaSuccess ||
        cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess ||
        cudaMemPoolExportToShareableHandle(&shareable_handle, pool,
            cudaMemHandleTypePosixFileDescriptor, 0) != cudaSuccess)
        return 1;

    for (size_t i = 0; i < POOL_COUNT; ++i) {
        handoff.bytes[i] = pool_sizes[i];
        if (cudaMallocFromPoolAsync(&pointers[i], pool_sizes[i], pool, stream) != cudaSuccess ||
            cudaMemsetAsync(pointers[i], pool_values[i], pool_sizes[i], stream) != cudaSuccess)
            return 1;
    }
    if (cudaStreamSynchronize(stream) != cudaSuccess)
        return 1;
    for (size_t i = 0; i < POOL_COUNT; ++i)
        if (cudaMemPoolExportPointer(&handoff.pointers[i], pointers[i]) != cudaSuccess)
            return 1;
    if (send_handoff(channel, &handoff, shareable_handle) != 0)
        return 1;

    char exit_owner = 0;
    if (read_all(control, &exit_owner, sizeof(exit_owner)) != 0 || exit_owner != 1)
        return 1;
    puts("POOL_EXPORTER_EXIT_WITH_IMPORTS=PASS");
    fflush(stdout);
    return 0;
}

static int check_pointer(const char *name, void *pointer, size_t bytes,
                         unsigned char expected)
{
    unsigned char first = 0, last = 0;
    if (!pointer || !bytes ||
        cudaMemcpy(&first, pointer, 1, cudaMemcpyDeviceToHost) != cudaSuccess ||
        cudaMemcpy(&last, (unsigned char *)pointer + bytes - 1, 1,
                   cudaMemcpyDeviceToHost) != cudaSuccess ||
        first != expected || last != expected) {
        fprintf(stderr, "%s data mismatch first=%u last=%u expected=%u\n",
                name, (unsigned)first, (unsigned)last, (unsigned)expected);
        return 1;
    }
    printf("%s=PASS first=%u last=%u bytes=%zu\n", name,
           (unsigned)first, (unsigned)last, bytes);
    return 0;
}

static int importer(int channel, int control)
{
    alarm(60);
    PoolHandoff handoff = {0};
    int shareable_handle = -1;
    if (receive_handoff(channel, &handoff, &shareable_handle) != 0)
        return 1;

    cudaMemPool_t pools[POOL_COUNT] = {0};
    void *pointers[POOL_COUNT] = {0};
    cudaError_t result = cudaSuccess;
    for (size_t i = 0; i < POOL_COUNT; ++i) {
        int duplicate = dup(shareable_handle);
        if (duplicate < 0)
            return 1;
        result = cudaMemPoolImportFromShareableHandle(&pools[i], &duplicate,
            cudaMemHandleTypePosixFileDescriptor, 0);
        close(duplicate);
        if (result != cudaSuccess) {
            fprintf(stderr, "POOL_IMPORT_%zu=%d\n", i, (int)result);
            return 1;
        }
        struct cudaMemAccessDesc access = {
            .location = {cudaMemLocationTypeDevice, 0},
            .flags = cudaMemAccessFlagsProtReadWrite,
        };
        result = cudaMemPoolSetAccess(pools[i], &access, 1);
        if (result != cudaSuccess || handoff.bytes[i] != pool_sizes[i] ||
            cudaMemPoolImportPointer(&pointers[i], pools[i], &handoff.pointers[i]) != cudaSuccess)
            return 1;
    }
    close(shareable_handle);

    for (size_t i = 0; i < POOL_COUNT; ++i) {
        char name[48];
        snprintf(name, sizeof(name), "POOL_INITIAL_DATA_%zu", i);
        if (check_pointer(name, pointers[i], handoff.bytes[i], pool_values[i]))
            return 1;
    }
    char ready = 'R';
    if (write_all(channel, &ready, sizeof(ready)) != 0 ||
        read_all(control, &ready, sizeof(ready)) != 0 || ready != 'D')
        return 1;

    for (size_t i = 0; i < POOL_COUNT; ++i) {
        char name[48];
        snprintf(name, sizeof(name), "POOL_DATA_AFTER_EXPORTER_EXIT_%zu", i);
        if (check_pointer(name, pointers[i], handoff.bytes[i], pool_values[i]))
            return 1;
    }

    if (cudaMemPoolDestroy(pools[0]) != cudaSuccess)
        return 1;
    if (check_pointer("POOL_DATA_AFTER_IMPORTED_POOL_DESTROY", pointers[0],
                      handoff.bytes[0], pool_values[0]))
        return 1;
    if (cudaFree(pointers[0]) != cudaSuccess)
        return 1;
    if (cudaFree(pointers[1]) != cudaSuccess || cudaMemPoolDestroy(pools[1]) != cudaSuccess)
        return 1;
    puts("POOL_IMPORTER_LIFETIME=PASS");
    ready = 'C';
    return write_all(channel, &ready, sizeof(ready)) == 0 ? 0 : 1;
}

static int stale_importer(int shareable_handle)
{
    alarm(30);
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        cudaMemPool_t pool = NULL;
        cudaError_t result = cudaMemPoolImportFromShareableHandle(
            &pool, &shareable_handle, cudaMemHandleTypePosixFileDescriptor, 0);
        if (result == cudaErrorInvalidResourceHandle) {
            puts("POOL_STALE_HANDLE=PASS");
            return 0;
        }
        if (result != cudaSuccess || cudaMemPoolDestroy(pool) != cudaSuccess) {
            fprintf(stderr, "POOL_STALE_HANDLE_ATTEMPT=%u result=%d\n",
                    attempt, (int)result);
            return 1;
        }
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 20000000};
        nanosleep(&delay, NULL);
    }
    fprintf(stderr, "POOL_STALE_HANDLE did not retire\n");
    return 1;
}

static int disconnecting_importer(int channel)
{
    alarm(30);
    setvbuf(stdout, NULL, _IOLBF, 0);
    PoolHandoff handoff = {0};
    int shareable_handle = -1;
    if (receive_handoff(channel, &handoff, &shareable_handle) != 0) {
        fprintf(stderr, "POOL_ABRUPT_HANDOFF=FAIL\n");
        return 1;
    }
    cudaMemPool_t pool = NULL;
    void *pointer = NULL;
    cudaError_t result = cudaMemPoolImportFromShareableHandle(
        &pool, &shareable_handle, cudaMemHandleTypePosixFileDescriptor, 0);
    close(shareable_handle);
    if (result != cudaSuccess) {
        fprintf(stderr, "POOL_ABRUPT_IMPORT=%d\n", (int)result);
        return 1;
    }
    struct cudaMemAccessDesc access = {
        .location = {cudaMemLocationTypeDevice, 0},
        .flags = cudaMemAccessFlagsProtReadWrite,
    };
    if (cudaMemPoolSetAccess(pool, &access, 1) != cudaSuccess ||
        cudaMemPoolImportPointer(&pointer, pool, &handoff.pointers[0]) != cudaSuccess ||
        check_pointer("POOL_ABRUPT_IMPORT_DATA", pointer, handoff.bytes[0], pool_values[0])) {
        fprintf(stderr, "POOL_ABRUPT_MAPPING=FAIL\n");
        return 1;
    }
    puts("POOL_IMPORTER_DISCONNECT_WITH_LIVE_MAPPING=PASS");
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    int abrupt_exporter = argc == 2 && strcmp(argv[1], "--abrupt-exporter") == 0;
    if (argc > 2 || (argc == 2 && !abrupt_exporter))
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int exporter_channel[2], exporter_control[2], importer_channel[2], importer_control[2];
    int cleanup_channel[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, exporter_channel) != 0 ||
        pipe(exporter_control) != 0 ||
        socketpair(AF_UNIX, SOCK_SEQPACKET, 0, importer_channel) != 0 ||
        pipe(importer_control) != 0 ||
        socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cleanup_channel) != 0)
        return 1;

    pid_t exporter_pid = fork();
    if (exporter_pid < 0)
        return 1;
    if (exporter_pid == 0) {
        close(exporter_channel[0]);
        close(exporter_control[1]);
        close(importer_channel[0]);
        close(importer_channel[1]);
        close(importer_control[0]);
        close(importer_control[1]);
        close(cleanup_channel[0]);
        close(cleanup_channel[1]);
        _exit(exporter(exporter_channel[1], exporter_control[0]));
    }

    pid_t importer_pid = fork();
    if (importer_pid < 0)
        return 1;
    if (importer_pid == 0) {
        close(importer_channel[0]);
        close(importer_control[1]);
        close(exporter_channel[0]);
        close(exporter_channel[1]);
        close(exporter_control[0]);
        close(exporter_control[1]);
        close(cleanup_channel[0]);
        close(cleanup_channel[1]);
        _exit(importer(importer_channel[1], importer_control[0]));
    }

    close(exporter_channel[1]);
    close(exporter_control[0]);
    close(importer_channel[1]);
    close(importer_control[0]);
    alarm(90);

    PoolHandoff handoff = {0};
    int shareable_handle = -1;
    if (receive_handoff(exporter_channel[0], &handoff, &shareable_handle) != 0 ||
        send_handoff(importer_channel[0], &handoff, shareable_handle) != 0)
        return 1;
    char phase = 0;
    if (read_all(importer_channel[0], &phase, sizeof(phase)) != 0 || phase != 'R')
        return 1;

    pid_t cleanup_pid = fork();
    if (cleanup_pid < 0)
        return 1;
    if (cleanup_pid == 0) {
        close(cleanup_channel[0]);
        close(shareable_handle);
        close(exporter_channel[0]);
        close(exporter_control[1]);
        close(importer_channel[0]);
        close(importer_control[1]);
        _exit(disconnecting_importer(cleanup_channel[1]));
    }
    close(cleanup_channel[1]);
    if (send_handoff(cleanup_channel[0], &handoff, shareable_handle) != 0)
        return 1;
    close(cleanup_channel[0]);
    int cleanup_status = 0;
    if (waitpid(cleanup_pid, &cleanup_status, 0) != cleanup_pid ||
        !WIFEXITED(cleanup_status) || WEXITSTATUS(cleanup_status))
        return 1;
    puts("POOL_IMPORTER_DISCONNECT_CLEANUP=PASS");

    if (abrupt_exporter) {
        if (kill(exporter_pid, SIGKILL) != 0)
            return 1;
    } else {
        char exit_owner = 1;
        if (write_all(exporter_control[1], &exit_owner, sizeof(exit_owner)) != 0)
            return 1;
    }
    close(exporter_control[1]);
    int exporter_status = 0;
    if (waitpid(exporter_pid, &exporter_status, 0) != exporter_pid ||
        (abrupt_exporter
             ? (!WIFSIGNALED(exporter_status) || WTERMSIG(exporter_status) != SIGKILL)
             : (!WIFEXITED(exporter_status) || WEXITSTATUS(exporter_status))))
        return 1;
    if (abrupt_exporter)
        puts("POOL_EXPORTER_ABRUPT_DISCONNECT=PASS");

    phase = 'D';
    if (write_all(importer_control[1], &phase, sizeof(phase)) != 0 ||
        read_all(importer_channel[0], &phase, sizeof(phase)) != 0 || phase != 'C')
        return 1;
    close(importer_control[1]);
    close(importer_channel[0]);
    int importer_status = 0;
    if (waitpid(importer_pid, &importer_status, 0) != importer_pid ||
        !WIFEXITED(importer_status) || WEXITSTATUS(importer_status))
        return 1;

    pid_t stale_pid = fork();
    if (stale_pid < 0)
        return 1;
    if (stale_pid == 0)
        _exit(stale_importer(shareable_handle));
    int stale_status = 0;
    if (waitpid(stale_pid, &stale_status, 0) != stale_pid ||
        !WIFEXITED(stale_status) || WEXITSTATUS(stale_status))
        return 1;

    close(shareable_handle);
    close(exporter_channel[0]);
    puts("POOL_SHARING_INDEPENDENT_CLIENTS=PASS");
    return 0;
}
