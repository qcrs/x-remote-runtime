#include <cuda_runtime_api.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(call) do { cudaError_t r=(call); printf("%s=%d\n",#call,r); fflush(stdout); if(r)return 1; } while(0)
#define EXPECT(call,want) do { cudaError_t r=(call); printf("%s=%d expected=%d\n",#call,r,want); fflush(stdout); if(r!=(want))return 1; } while(0)
static void pack(unsigned char *buffer,void *ptr,int delta,float scale) {
    memcpy(buffer,&ptr,8); memcpy(buffer+8,&delta,4); memcpy(buffer+12,&scale,4);
}
static int launch(cudaGraphExec_t exec,cudaStream_t stream,void *ptr,int want) {
    int got=0; CHECK(cudaMemset(ptr,0,4)); CHECK(cudaGraphLaunch(exec,stream));
    CHECK(cudaStreamSynchronize(stream)); CHECK(cudaMemcpy(&got,ptr,4,cudaMemcpyDeviceToHost));
    printf("REMOTE_PACKED_DATA=%d expected=%d\n",got,want); return got!=want;
}
static int query(cudaGraphNode_t node,void *ptr,int want) {
    struct cudaKernelNodeParams got={0}; CHECK(cudaGraphKernelNodeGetParams(node,&got));
    if(got.kernelParams || !got.extra || got.extra[0]!=(void *)1 || got.extra[2]!=(void *)2 || got.extra[4])return 1;
    void *saved=NULL; int delta=0; float scale=0; size_t size=0;
    memcpy(&size,got.extra[3],sizeof(size)); if(size!=16)return 1;
    memcpy(&saved,got.extra[1],8); memcpy(&delta,(char *)got.extra[1]+8,4); memcpy(&scale,(char *)got.extra[1]+12,4);
    printf("REMOTE_PACKED_QUERY delta=%d scale=%g\n",delta,(double)scale);
    return saved!=ptr || delta!=want || scale!=2;
}
int main(int argc,char **argv) {
    if(argc!=2)return 2;
    cudaLibrary_t library; cudaKernel_t kernel; void *ptr; cudaStream_t stream;
    CHECK(cudaLibraryLoadFromFile(&library,argv[1],NULL,NULL,0,NULL,NULL,0));
    CHECK(cudaLibraryGetKernel(&kernel,library,"library_mixed_kernel"));
    CHECK(cudaMalloc(&ptr,64)); CHECK(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
    unsigned char buffer[16]; size_t size=sizeof(buffer); pack(buffer,ptr,3,2);
    void *extra[]={(void *)1,buffer,(void *)2,&size,NULL};
    struct cudaKernelNodeParams p={.func=(void *)kernel,.gridDim={1,1,1},.blockDim={1,1,1},.extra=extra};
    cudaGraph_t graph,clone,parent; cudaGraphNode_t node,copied,child; cudaGraphExec_t first,second,third;
    CHECK(cudaGraphCreate(&graph,0)); CHECK(cudaGraphAddKernelNode(&node,graph,NULL,0,&p));
    memset(buffer,0,sizeof(buffer)); if(query(node,ptr,3))return 1;
    CHECK(cudaGraphClone(&clone,graph)); CHECK(cudaGraphNodeFindInClone(&copied,node,clone));
    CHECK(cudaGraphInstantiateWithFlags(&first,graph,0));
    CHECK(cudaGraphInstantiateWithFlags(&second,clone,0));
    CHECK(cudaGraphCreate(&parent,0)); CHECK(cudaGraphAddChildGraphNode(&child,parent,NULL,0,graph));
    CHECK(cudaGraphInstantiateWithFlags(&third,parent,0));
    if(launch(first,stream,ptr,6))return 1;
    pack(buffer,ptr,5,2); CHECK(cudaGraphKernelNodeSetParams(node,&p));
    CHECK(cudaGraphExecKernelNodeSetParams(first,node,&p));
    memset(buffer,0,sizeof(buffer)); if(query(node,ptr,5) || query(copied,ptr,3))return 1;
    if(launch(first,stream,ptr,10) || launch(second,stream,ptr,6) || launch(third,stream,ptr,6))return 1;
    /* Switching representation must discard the old packed snapshot. */
    int delta=7; float scale=2; void *args[]={&ptr,&delta,&scale};
    p.extra=NULL; p.kernelParams=args; CHECK(cudaGraphKernelNodeSetParams(node,&p));
    struct cudaKernelNodeParams got; CHECK(cudaGraphKernelNodeGetParams(node,&got));
    if(got.extra || !got.kernelParams || *(int *)got.kernelParams[1]!=7)return 1;
    p.kernelParams=NULL; p.extra=extra; pack(buffer,ptr,9,2);
    CHECK(cudaGraphKernelNodeSetParams(node,&p));
    enum cudaGraphExecUpdateResult update; cudaGraphNode_t error=NULL;
    CHECK(cudaGraphExecUpdate(first,graph,&error,&update));
    if(update!=cudaGraphExecUpdateSuccess || error || launch(first,stream,ptr,18))return 1;
    /* Failed updates preserve graph and executable snapshots. */
    p.kernelParams=args; EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorInvalidValue); p.kernelParams=NULL;
    size=12; EXPECT(cudaGraphExecKernelNodeSetParams(first,node,&p),cudaErrorInvalidValue); size=16;
    size=4097; EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorNotSupported); size=16;
    extra[0]=(void *)99; EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorInvalidValue); extra[0]=(void *)1;
    extra[2]=(void *)1; EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorInvalidValue); extra[2]=(void *)2;
    extra[3]=NULL; EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorInvalidValue); extra[3]=&size;
    pack(buffer,(char *)ptr+64,9,2); EXPECT(cudaGraphKernelNodeSetParams(node,&p),cudaErrorInvalidValue);
    if(query(node,ptr,9) || launch(first,stream,ptr,18))return 1;
    /* Reverse option order and an interior device pointer use the same codec. */
    extra[0]=(void *)2; extra[1]=&size; extra[2]=(void *)1; extra[3]=buffer;
    pack(buffer,(char *)ptr+4,11,2); CHECK(cudaGraphKernelNodeSetParams(node,&p));
    CHECK(cudaGraphExecKernelNodeSetParams(first,node,&p));
    memset(buffer,0,sizeof(buffer));
    CHECK(cudaGraphDestroy(graph)); CHECK(cudaGraphDestroy(clone)); CHECK(cudaGraphDestroy(parent));
    if(launch(first,stream,(char *)ptr+4,22) || launch(second,stream,ptr,6))return 1;
    CHECK(cudaLibraryUnload(library));
    EXPECT(cudaGraphLaunch(first,stream),cudaErrorInvalidResourceHandle);
    CHECK(cudaGraphExecDestroy(first)); CHECK(cudaGraphExecDestroy(second)); CHECK(cudaGraphExecDestroy(third));
    CHECK(cudaFree(ptr)); CHECK(cudaStreamDestroy(stream));
    puts("REMOTE_GRAPH_PACKED=PASS"); return 0;
}
