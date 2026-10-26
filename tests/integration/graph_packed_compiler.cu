#include <cuda_runtime.h>
#include <cuda.h>
#include <stdio.h>
#include <string.h>

extern "C" __global__ void packed_padding_kernel(unsigned char bias, int *out, int delta) {
    if (threadIdx.x == 0) *out = (int)bias + delta;
}
extern "C" __global__ void packed_empty_kernel() {}

#define CHECK(call) do { cudaError_t r=(call); printf("%s=%d\n",#call,(int)r); if(r)return 1; } while(0)
int main() {
    int *out=NULL, got=0, delta=30; unsigned char buffer[20],bias=7;
    CHECK(cudaMalloc((void **)&out,4));
    memset(buffer,0xa5,sizeof(buffer));
    memcpy(buffer,&bias,1); memcpy(buffer+8,&out,8); memcpy(buffer+16,&delta,4);
    size_t bytes=sizeof(buffer);
    void *extra[]={CU_LAUNCH_PARAM_BUFFER_POINTER,buffer,CU_LAUNCH_PARAM_BUFFER_SIZE,&bytes,CU_LAUNCH_PARAM_END};
    cudaGraph_t graph,clone; cudaGraphNode_t node,copied; cudaGraphExec_t exec;
    cudaKernelNodeParams p={}; p.func=(void *)packed_padding_kernel;
    p.gridDim=p.blockDim=dim3(1); p.extra=extra;
    CHECK(cudaGraphCreate(&graph,0)); CHECK(cudaGraphAddKernelNode(&node,graph,NULL,0,&p));
    CHECK(cudaGraphClone(&clone,graph)); CHECK(cudaGraphNodeFindInClone(&copied,node,clone));
    CHECK(cudaGraphDestroy(graph)); memset(buffer,0,sizeof(buffer));
    CHECK(cudaGraphKernelNodeGetParams(copied,&p));
    if(p.kernelParams || !p.extra || *(size_t *)p.extra[3]!=sizeof(buffer))return 1;
    unsigned char *saved=(unsigned char *)p.extra[1];
    if(saved[0]!=7 || saved[1]!=0xa5 || saved[7]!=0xa5 || saved[19]!=0)return 1;
    CHECK(cudaGraphInstantiateWithFlags(&exec,clone,0)); CHECK(cudaGraphDestroy(clone));
    CHECK(cudaGraphLaunch(exec,NULL)); CHECK(cudaDeviceSynchronize());
    CHECK(cudaMemcpy(&got,out,4,cudaMemcpyDeviceToHost)); if(got!=37)return 1;
    CHECK(cudaGraphExecDestroy(exec));
    CUresult (CUDAAPI *launch)(CUfunction,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,CUstream,void **,void **);
    CHECK(cudaGetDriverEntryPoint("cuLaunchKernel",(void **)&launch,cudaEnableDefault));
    bias=9;delta=40;memcpy(buffer,&bias,1);memcpy(buffer+8,&out,8);memcpy(buffer+16,&delta,4);
    if(launch((CUfunction)packed_padding_kernel,1,1,1,1,1,1,0,NULL,NULL,extra))return 1;
    memset(buffer,0,sizeof(buffer));CHECK(cudaDeviceSynchronize());
    CHECK(cudaMemcpy(&got,out,4,cudaMemcpyDeviceToHost));if(got!=49)return 1;
    /* Captured queried Driver launch uses the same graph/capture serializer. */
    cudaStream_t stream; CHECK(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
    bias=11;delta=50;memcpy(buffer,&bias,1);memcpy(buffer+8,&out,8);memcpy(buffer+16,&delta,4);
    CHECK(cudaStreamBeginCapture(stream,cudaStreamCaptureModeThreadLocal));
    if(launch((CUfunction)packed_padding_kernel,1,1,1,1,1,1,0,(CUstream)stream,NULL,extra))return 1;
    CHECK(cudaStreamEndCapture(stream,&graph)); memset(buffer,0,sizeof(buffer));
    CHECK(cudaGraphInstantiateWithFlags(&exec,graph,0));CHECK(cudaGraphDestroy(graph));
    CHECK(cudaGraphLaunch(exec,stream));CHECK(cudaStreamSynchronize(stream));
    CHECK(cudaMemcpy(&got,out,4,cudaMemcpyDeviceToHost));if(got!=61)return 1;
    CHECK(cudaGraphExecDestroy(exec));CHECK(cudaStreamDestroy(stream));
    void *empty[]={CU_LAUNCH_PARAM_END}; p={};p.func=(void *)packed_empty_kernel;
    p.gridDim=p.blockDim=dim3(1);p.extra=empty;
    CHECK(cudaGraphCreate(&graph,0));CHECK(cudaGraphAddKernelNode(&node,graph,NULL,0,&p));
    CHECK(cudaGraphKernelNodeGetParams(node,&p));
    if(p.kernelParams || !p.extra || *(size_t *)p.extra[3])return 1;
    CHECK(cudaGraphInstantiateWithFlags(&exec,graph,0));CHECK(cudaGraphDestroy(graph));
    CHECK(cudaGraphLaunch(exec,NULL));CHECK(cudaDeviceSynchronize());CHECK(cudaGraphExecDestroy(exec));
    CHECK(cudaFree(out));puts("COMPILER_PACKED_PADDING_EMPTY_CAPTURE=PASS");return 0;
}
