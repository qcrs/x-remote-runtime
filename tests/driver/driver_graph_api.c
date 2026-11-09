#define _GNU_SOURCE

#include <cuda.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(call) do { \
    CUresult _r = (call); \
    if (_r != CUDA_SUCCESS) { \
        const char *_s = NULL; \
        cuGetErrorString(_r, &_s); \
        fprintf(stderr, "%s failed: %d %s\n", #call, (int)_r, _s ? _s : "?"); \
        return 1; \
    } \
} while (0)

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

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <cubin>\n", argv[0]);
        return 2;
    }

    CHECK(cuInit(0));
    CUdevice device = -1;
    CHECK(cuDeviceGet(&device, 0));
    CUcontext context = NULL;
    CHECK(cuCtxCreate(&context, 0, device));
    CUstream stream = NULL;
    CHECK(cuStreamCreate(&stream, CU_STREAM_NON_BLOCKING));

    size_t image_size = 0;
    unsigned char *image = read_image(argv[1], &image_size);
    if (!image || !image_size)
        return 1;
    CUmodule module = NULL;
    CUfunction function = NULL;
    CHECK(cuModuleLoadData(&module, image));
    CHECK(cuModuleGetFunction(&function, module, "m1s2_lifecycle_kernel"));

    CUdeviceptr data = 0;
    CHECK(cuMemAlloc(&data, sizeof(int)));
    CUgraph graph = NULL;
    CHECK(cuGraphCreate(&graph, 0));
    CUDA_MEMSET_NODE_PARAMS fill_params = {0};
    fill_params.dst = data;
    fill_params.elementSize = sizeof(int);
    fill_params.value = 41;
    fill_params.width = 1;
    fill_params.height = 1;
    CUgraphNode fill = NULL;
    CHECK(cuGraphAddMemsetNode(&fill, graph, NULL, 0, &fill_params, context));
    void *args[] = {&data};
    CUDA_KERNEL_NODE_PARAMS kernel_params = {0};
    kernel_params.func = function;
    kernel_params.gridDimX = kernel_params.gridDimY = kernel_params.gridDimZ = 1;
    kernel_params.blockDimX = kernel_params.blockDimY = kernel_params.blockDimZ = 1;
    kernel_params.kernelParams = args;
    CUgraphNode kernel = NULL;
    CHECK(cuGraphAddKernelNode(&kernel, graph, &fill, 1, &kernel_params));
    CUDA_KERNEL_NODE_PARAMS queried_params;
    CHECK(cuGraphKernelNodeGetParams(kernel, &queried_params));
    if (queried_params.func != function || queried_params.blockDimX != 1) {
        fprintf(stderr, "graph params func=%d block=%u\n",
                queried_params.func == function, queried_params.blockDimX);
        return 1;
    }
    CUgraphExec exec = NULL;
    CHECK(cuGraphInstantiate(&exec, graph, NULL, NULL, 0));
    CHECK(cuGraphLaunch(exec, stream));
    CHECK(cuStreamSynchronize(stream));
    int value = 0;
    CHECK(cuMemcpyDtoH(&value, data, sizeof(value)));
    if (value != 42) {
        fprintf(stderr, "graph kernel value=%d expected=42\n", value);
        return 1;
    }
    CHECK(cuGraphExecDestroy(exec));
    CHECK(cuGraphDestroy(graph));

    CHECK(cuMemsetD8(data, 10, sizeof(int)));
    CHECK(cuStreamBeginCapture(stream, CU_STREAM_CAPTURE_MODE_THREAD_LOCAL));
    CUstreamCaptureStatus status = CU_STREAM_CAPTURE_STATUS_NONE;
    cuuint64_t capture_id = 0;
    CHECK(cuStreamGetCaptureInfo(stream, &status, &capture_id));
    if (status != CU_STREAM_CAPTURE_STATUS_ACTIVE || capture_id == 0) {
        fprintf(stderr, "capture info status=%d id=%llu\n",
                (int)status, (unsigned long long)capture_id);
        return 1;
    }
    CUgraph active_graph = NULL;
    const CUgraphNode *dependencies = NULL;
    size_t dependency_count = 0;
    cuuint64_t capture_id_v2 = 0;
    CHECK(cuStreamGetCaptureInfo_v2(stream, &status, &capture_id_v2,
                                    &active_graph, &dependencies,
                                    &dependency_count));
    if (status != CU_STREAM_CAPTURE_STATUS_ACTIVE ||
        capture_id_v2 != capture_id || !active_graph || dependency_count != 0) {
        fprintf(stderr, "capture info v2 status=%d id=%llu graph=%p deps=%zu\n",
                (int)status, (unsigned long long)capture_id_v2,
                (void *)active_graph, dependency_count);
        return 1;
    }
    CHECK(cuMemsetD8Async(data, 0x2a, sizeof(int), stream));
    CHECK(cuStreamGetCaptureInfo_v2(stream, &status, &capture_id_v2,
                                    &active_graph, &dependencies,
                                    &dependency_count));
    if (status != CU_STREAM_CAPTURE_STATUS_ACTIVE ||
        capture_id_v2 != capture_id || dependency_count != 1 || !dependencies) {
        fprintf(stderr, "capture dependency count=%zu\n", dependency_count);
        return 1;
    }
    CUgraph captured = NULL;
    CHECK(cuStreamEndCapture(stream, &captured));
    status = CU_STREAM_CAPTURE_STATUS_NONE;
    CHECK(cuStreamIsCapturing(stream, &status));
    if (status != CU_STREAM_CAPTURE_STATUS_NONE) {
        fprintf(stderr, "capture status after end=%d\n", (int)status);
        return 1;
    }
    CUgraphExec captured_exec = NULL;
    CHECK(cuGraphInstantiateWithFlags(&captured_exec, captured, 0));
    CHECK(cuGraphLaunch(captured_exec, stream));
    CHECK(cuStreamSynchronize(stream));
    unsigned char bytes[sizeof(int)] = {0};
    CHECK(cuMemcpyDtoH(bytes, data, sizeof(bytes)));
    for (size_t i = 0; i < sizeof(bytes); ++i)
        if (bytes[i] != 0x2a) {
            fprintf(stderr, "capture replay mismatch index=%zu got=%u\n",
                    i, (unsigned)bytes[i]);
            return 1;
        }
    CHECK(cuGraphExecDestroy(captured_exec));
    CHECK(cuGraphDestroy(captured));

    typedef CUresult (CUDAAPI *begin_capture_ptsz_fn)(
        CUstream, CUstreamCaptureMode);
    void *capture_ptsz_entry = NULL;
    CUresult capture_ptsz_lookup = cuGetProcAddress(
        "cuStreamBeginCapture_ptsz", &capture_ptsz_entry, 12000, 0);
    if (capture_ptsz_lookup != CUDA_SUCCESS || !capture_ptsz_entry)
        capture_ptsz_entry = dlsym(RTLD_DEFAULT, "cuStreamBeginCapture_ptsz");
    if (!capture_ptsz_entry) {
        fprintf(stderr, "cuStreamBeginCapture_ptsz entry unavailable: %d\n",
                (int)capture_ptsz_lookup);
        return 1;
    }
    begin_capture_ptsz_fn begin_capture_ptsz =
        (begin_capture_ptsz_fn)capture_ptsz_entry;
    CHECK(begin_capture_ptsz(stream, CU_STREAM_CAPTURE_MODE_THREAD_LOCAL));
    CHECK(cuMemsetD8Async(data, 0x5b, sizeof(int), stream));
    CUgraph ptsz_graph = NULL;
    CHECK(cuStreamEndCapture(stream, &ptsz_graph));
    CUgraphExec ptsz_exec = NULL;
    CHECK(cuGraphInstantiateWithFlags(&ptsz_exec, ptsz_graph, 0));
    CHECK(cuGraphLaunch(ptsz_exec, stream));
    CHECK(cuStreamSynchronize(stream));
    CHECK(cuMemcpyDtoH(bytes, data, sizeof(bytes)));
    for (size_t i = 0; i < sizeof(bytes); ++i)
        if (bytes[i] != 0x5b) {
            fprintf(stderr, "ptsz capture replay mismatch index=%zu got=%u\n",
                    i, (unsigned)bytes[i]);
            return 1;
        }
    CHECK(cuGraphExecDestroy(ptsz_exec));
    CHECK(cuGraphDestroy(ptsz_graph));
    CHECK(cuMemFree(data));
    CHECK(cuModuleUnload(module));
    CHECK(cuStreamDestroy(stream));
    free(image);
    CHECK(cuCtxDestroy(context));
    puts("DRIVER_GRAPH_API_PASS graph=1 capture=1 capture_info=1 ptsz_capture=1");
    return 0;
}
