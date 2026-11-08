#include <cuda.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(call) do { CUresult _r=(call); if (_r!=CUDA_SUCCESS) { fprintf(stderr,"%s=%d\n",#call,(int)_r); return 1; } } while(0)

static unsigned char *image_bytes(const char *path, size_t *size)
{
    FILE *f=fopen(path,"rb"); if(!f)return NULL; fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    if(n<=0){fclose(f);return NULL;} unsigned char *p=(unsigned char*)malloc((size_t)n);
    if(!p||fread(p,1,(size_t)n,f)!=(size_t)n){free(p);fclose(f);return NULL;} fclose(f);*size=(size_t)n;return p;
}

int main(int argc,char **argv)
{
    if (argc != 2) return 2;
    unsigned long launches = 100000;
    const char *env=getenv("DRIVER_SCALE_LAUNCHES"); if(env&&*env)launches=strtoul(env,NULL,10);
    CHECK(cuInit(0)); CUdevice d; CHECK(cuDeviceGet(&d,0)); CUcontext ctx=NULL; CHECK(cuCtxCreate(&ctx,0,d));
    size_t image_size=0; unsigned char *image=image_bytes(argv[1],&image_size); if(!image)return 1;
    CUmodule module=NULL; CUfunction fn=NULL; CHECK(cuModuleLoadData(&module,image)); CHECK(cuModuleGetFunction(&fn,module,"driver_add"));
    CUdeviceptr ptr=0; CHECK(cuMemAlloc(&ptr,256)); unsigned char host[256]={0}; CHECK(cuMemcpyHtoD(ptr,host,sizeof(host))); unsigned n=256; void *args[]={&ptr,&n};
    CUstream streams[16]={0}; CUevent events[64]={0};
    for(unsigned i=0;i<16;++i)CHECK(cuStreamCreate(&streams[i],CU_STREAM_NON_BLOCKING));
    for(unsigned i=0;i<64;++i)CHECK(cuEventCreate(&events[i],CU_EVENT_DISABLE_TIMING));
    for(unsigned i=0;i<64;++i){CHECK(cuEventRecord(events[i],streams[i%16])); if(i)CHECK(cuStreamWaitEvent(streams[i%16],events[i-1],0));}
    for(unsigned long i=0;i<launches;++i)CHECK(cuLaunchKernel(fn,1,1,1,256,1,1,0,streams[i%16],args,NULL));
    for(unsigned i=0;i<16;++i)CHECK(cuStreamSynchronize(streams[i]));
    for(unsigned i=0;i<1000;++i){CUdeviceptr temp=0;CHECK(cuMemAlloc(&temp,64));CHECK(cuMemFree(temp));}
    for(unsigned i=0;i<64;++i) CHECK(cuEventDestroy(events[i]));
    for(unsigned i=0;i<16;++i) CHECK(cuStreamDestroy(streams[i]));
    CHECK(cuMemFree(ptr)); CHECK(cuModuleUnload(module)); free(image); CHECK(cuCtxDestroy(ctx));
    printf("DRIVER_SCALE_PASS streams=16 events=64 allocations=1000 launches=%lu\n",launches); return 0;
}
