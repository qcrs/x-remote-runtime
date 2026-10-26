#include <cuda.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(call) do { CUresult r=(call); printf("%s=%d\n",#call,r); fflush(stdout); if(r)return 1; } while(0)
static int launch(CUgraphExec exec, CUstream stream, CUdeviceptr ptr, int want) {
    int got=0; CHECK(cuMemsetD32(ptr,0,1)); CHECK(cuGraphLaunch(exec,stream));
    CHECK(cuStreamSynchronize(stream)); CHECK(cuMemcpyDtoH(&got,ptr,sizeof(got)));
    printf("PACKED_DATA=%d expected=%d\n",got,want); return got!=want;
}
int main(int argc,char **argv) {
    if(argc<2 || argc>3)return 2;
    int canonical=argc==3;
    CUdevice device; CUcontext context; CUmodule module; CUfunction fn;
    CUdeviceptr ptr; CUstream stream; CUgraph graph,clone; CUgraphNode node,copy; CUgraphExec first,second;
    CHECK(cuInit(0)); CHECK(cuDeviceGet(&device,0)); CHECK(cuCtxCreate(&context,0,device));
    CHECK(cuModuleLoad(&module,argv[1])); CHECK(cuModuleGetFunction(&fn,module,"library_mixed_kernel"));
    CHECK(cuMemAlloc(&ptr,4)); CHECK(cuStreamCreate(&stream,CU_STREAM_NON_BLOCKING));
    unsigned char buffer[16]={0}; int delta=3; float scale=2; size_t size=sizeof(buffer);
    memcpy(buffer,&ptr,8); memcpy(buffer+8,&delta,4); memcpy(buffer+12,&scale,4);
    void *extra[]={CU_LAUNCH_PARAM_BUFFER_POINTER,buffer,CU_LAUNCH_PARAM_BUFFER_SIZE,&size,CU_LAUNCH_PARAM_END};
    CUDA_KERNEL_NODE_PARAMS params={.func=fn,.gridDimX=1,.gridDimY=1,.gridDimZ=1,
        .blockDimX=1,.blockDimY=1,.blockDimZ=1,.extra=extra};
    void *args[]={buffer,buffer+8,buffer+12};
    if(canonical){params.extra=NULL;params.kernelParams=args;}
    CHECK(cuGraphCreate(&graph,0));
    printf("PACKED_ADD_BEGIN form=%s\n",canonical?"kernelParams":"extra"); fflush(stdout);
    CHECK(cuGraphAddKernelNode(&node,graph,NULL,0,&params));
    memset(buffer,0,sizeof(buffer));
    CUDA_KERNEL_NODE_PARAMS got={0}; CHECK(cuGraphKernelNodeGetParams(node,&got));
    printf("PACKED_QUERY kernelParams=%d extra=%d\n",got.kernelParams!=NULL,got.extra!=NULL);
    if(canonical ? (!got.kernelParams || got.extra) : (got.kernelParams || !got.extra))return 1;
    CHECK(cuGraphClone(&clone,graph)); CHECK(cuGraphNodeFindInClone(&copy,node,clone));
    CHECK(cuGraphInstantiate(&first,graph,NULL,NULL,0));
    if(launch(first,stream,ptr,6))return 1;
    delta=5; memcpy(buffer,&ptr,8); memcpy(buffer+8,&delta,4); memcpy(buffer+12,&scale,4);
    CHECK(cuGraphKernelNodeSetParams(node,&params));
    CHECK(cuGraphExecKernelNodeSetParams(first,node,&params));
    memset(buffer,0,sizeof(buffer));
    if(launch(first,stream,ptr,10))return 1;
    CHECK(cuGraphInstantiate(&second,clone,NULL,NULL,0));
    CHECK(cuGraphDestroy(graph)); CHECK(cuGraphDestroy(clone));
    if(launch(first,stream,ptr,10) || launch(second,stream,ptr,6))return 1;
    CHECK(cuGraphExecDestroy(first)); CHECK(cuGraphExecDestroy(second));
    CHECK(cuStreamDestroy(stream)); CHECK(cuMemFree(ptr)); CHECK(cuModuleUnload(module)); CHECK(cuCtxDestroy(context));
    puts("NATIVE_GRAPH_PACKED=PASS"); return 0;
}
