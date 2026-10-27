#include <cuda_runtime_api.h>

#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

#define CHECK(call) do { \
    cudaError_t result_ = (call); \
    if (result_ != cudaSuccess) { \
        fprintf(stderr, "%s=%d\n", #call, (int)result_); \
        return 1; \
    } \
} while (0)

static int exporter(int handle_fd, int finish_fd)
{
    void *pointer = NULL;
    cudaIpcMemHandle_t handle;
    CHECK(cudaMalloc(&pointer, 8192));
    CHECK(cudaMemset(pointer, 0x5a, 8192));
    CHECK(cudaDeviceSynchronize());
    CHECK(cudaIpcGetMemHandle(&handle, pointer));
    if (write_all(handle_fd, &handle, sizeof(handle)) != 0)
        return 1;

    char done = 0;
    if (read_all(finish_fd, &done, sizeof(done)) != 0 || done != 1)
        return 1;
    puts("IPC_EXPORTER_EXIT_WITH_IMPORT=PASS");
    return 0;
}

static int disconnected_importer(const cudaIpcMemHandle_t *handle)
{
    void *imported = NULL;
    cudaError_t result = cudaIpcOpenMemHandle(
        &imported, *handle, cudaIpcMemLazyEnablePeerAccess);
    if (result != cudaSuccess || !imported) {
        fprintf(stderr, "IPC_DISCONNECTED_IMPORT=%d\n", (int)result);
        return 1;
    }
    puts("IPC_IMPORTER_ABRUPT_DISCONNECT=PASS");
    return 0;
}

static int stale_importer(const cudaIpcMemHandle_t *handle, int trigger_fd)
{
    char trigger = 0;
    if (read_all(trigger_fd, &trigger, sizeof(trigger)) != 0 || trigger != 1)
        return 1;
    close(trigger_fd);
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        void *late_import = NULL;
        cudaError_t result = cudaIpcOpenMemHandle(
            &late_import, *handle, cudaIpcMemLazyEnablePeerAccess);
        if (result == cudaErrorInvalidResourceHandle && !late_import) {
            puts("IPC_OWNER_RELEASED_HANDLE_REJECTED=PASS");
            return 0;
        }
        if (result != cudaSuccess || !late_import) {
            fprintf(stderr, "IPC_STALE_HANDLE_ATTEMPT=%u result=%d\n",
                    attempt, (int)result);
            return 1;
        }
        if (cudaIpcCloseMemHandle(late_import) != cudaSuccess)
            return 1;
        struct timespec delay = {.tv_sec = 0, .tv_nsec = 20000000};
        nanosleep(&delay, NULL);
    }
    fprintf(stderr, "IPC_STALE_HANDLE did not retire\n");
    return 1;
}

int main(int argc, char **argv)
{
    int abrupt_exporter = argc == 2 && strcmp(argv[1], "--abrupt-exporter") == 0;
    if (argc > 2 || (argc == 2 && !abrupt_exporter))
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int handle_pipe[2], finish_pipe[2];
    if (pipe(handle_pipe) != 0 || pipe(finish_pipe) != 0)
        return 1;
    pid_t child = fork();
    if (child < 0)
        return 1;
    if (child == 0) {
        close(handle_pipe[0]);
        close(finish_pipe[1]);
        alarm(30);
        int result = exporter(handle_pipe[1], finish_pipe[0]);
        close(handle_pipe[1]);
        close(finish_pipe[0]);
        _exit(result);
    }

    close(handle_pipe[1]);
    close(finish_pipe[0]);
    alarm(30);
    cudaIpcMemHandle_t handle;
    if (read_all(handle_pipe[0], &handle, sizeof(handle)) != 0)
        return 1;
    close(handle_pipe[0]);

    pid_t disconnected_pid = fork();
    if (disconnected_pid < 0)
        return 1;
    if (disconnected_pid == 0)
        _exit(disconnected_importer(&handle));
    int disconnected_status = 0;
    if (waitpid(disconnected_pid, &disconnected_status, 0) != disconnected_pid ||
        !WIFEXITED(disconnected_status) || WEXITSTATUS(disconnected_status))
        return 1;

    int stale_trigger[2];
    if (pipe(stale_trigger) != 0)
        return 1;
    pid_t stale_pid = fork();
    if (stale_pid < 0)
        return 1;
    if (stale_pid == 0) {
        close(stale_trigger[1]);
        _exit(stale_importer(&handle, stale_trigger[0]));
    }
    close(stale_trigger[0]);

    void *imported = NULL;
    cudaError_t result = cudaIpcOpenMemHandle(&imported, handle, 0);
    if (result != cudaErrorInvalidValue || imported != NULL) {
        fprintf(stderr, "IPC_BAD_FLAGS=%d\n", (int)result);
        return 1;
    }
    CHECK(cudaIpcOpenMemHandle(&imported, handle, cudaIpcMemLazyEnablePeerAccess));
    if (!imported)
        return 1;
    void *same_import = NULL;
    CHECK(cudaIpcOpenMemHandle(&same_import, handle, cudaIpcMemLazyEnablePeerAccess));
    if (same_import != imported)
        return 1;
    unsigned char last = 0;
    CHECK(cudaMemcpy(&last, (unsigned char *)imported + 8191, 1, cudaMemcpyDeviceToHost));
    if (last != 0x5a)
        return 1;
    result = cudaFree(imported);
    if (result != cudaErrorInvalidDevicePointer)
        return 1;
    result = cudaFreeAsync(imported, NULL);
    if (result != cudaErrorInvalidDevicePointer)
        return 1;
    result = cudaIpcGetMemHandle(&handle, imported);
    if (result != cudaErrorInvalidDevicePointer)
        return 1;
    last = 0xa5;
    result = cudaMemcpy(&last, (unsigned char *)imported + 8192, 1, cudaMemcpyDeviceToHost);
    if (result == cudaSuccess || last != 0xa5)
        return 1;
    result = cudaIpcCloseMemHandle((unsigned char *)imported + 1);
    if (result != cudaErrorInvalidValue)
        return 1;
    if (abrupt_exporter) {
        if (kill(child, SIGKILL) != 0)
            return 1;
    } else {
        char done = 1;
        if (write_all(finish_pipe[1], &done, sizeof(done)) != 0)
            return 1;
    }
    close(finish_pipe[1]);
    int status = 0;
    if (waitpid(child, &status, 0) != child ||
        (abrupt_exporter ? (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)
                         : (!WIFEXITED(status) || WEXITSTATUS(status))))
        return 1;
    if (abrupt_exporter)
        puts("IPC_EXPORTER_ABRUPT_DISCONNECT=PASS");
    char trigger = 1;
    if (write_all(stale_trigger[1], &trigger, sizeof(trigger)) != 0)
        return 1;
    close(stale_trigger[1]);
    int stale_status = 0;
    if (waitpid(stale_pid, &stale_status, 0) != stale_pid ||
        !WIFEXITED(stale_status) || WEXITSTATUS(stale_status))
        return 1;
    last = 0;
    CHECK(cudaMemcpy(&last, (unsigned char *)imported + 8191, 1, cudaMemcpyDeviceToHost));
    if (last != 0x5a)
        return 1;
    last = 0;
    CHECK(cudaMemcpy(&last, (unsigned char *)same_import + 8191, 1, cudaMemcpyDeviceToHost));
    if (last != 0x5a)
        return 1;
    puts("IPC_IMPORT_REMAINS_VALID_AFTER_EXPORTER_EXIT=PASS");
    CHECK(cudaIpcCloseMemHandle(imported));
    last = 0;
    CHECK(cudaMemcpy(&last, (unsigned char *)same_import + 8191, 1, cudaMemcpyDeviceToHost));
    if (last != 0x5a)
        return 1;
    CHECK(cudaIpcCloseMemHandle(imported));
    result = cudaIpcCloseMemHandle(imported);
    if (result != cudaErrorInvalidValue)
        return 1;
    void *retired_import = NULL;
    result = cudaIpcOpenMemHandle(&retired_import, handle,
                                 cudaIpcMemLazyEnablePeerAccess);
    if (result != cudaErrorInvalidResourceHandle || retired_import)
        return 1;
    puts("IPC_HANDLE_RETIRED_AFTER_LAST_CLOSE=PASS");
    puts("IPC_EXPORTER=PASS");
    puts("IPC_IMPORTER=PASS");
    puts("IPC_MEMORY_INDEPENDENT_CLIENTS=PASS");
    return 0;
}
