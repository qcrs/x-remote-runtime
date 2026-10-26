#include <cuda.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

static CUresult report(const char *name, CUresult r) {
    printf("%s=%d\n",name,(int)r);
    return r;
}
#define R(call) report(#call,(call))
#define CHECK(call) do { if(R(call))return 1; } while(0)

/* Recheck only the prerequisites that gate whole compatibility families.
 * A same-process pool import is a backend check, not cross-client support. */
int main(void) {
    setvbuf(stdout,NULL,_IOLBF,0);
    CUdevice device; CUcontext context; CUstream stream; int count=0,types=-1;
    CHECK(cuInit(0)); CHECK(cuDeviceGetCount(&count));
    CHECK(cuDeviceGet(&device,0)); CHECK(cuCtxCreate(&context,0,device));
    CHECK(cuStreamCreate(&stream,CU_STREAM_NON_BLOCKING));
    printf("NATIVE_DEVICE_COUNT=%d\n",count);
    R(cuDeviceGetAttribute(&types,CU_DEVICE_ATTRIBUTE_MEMPOOL_SUPPORTED_HANDLE_TYPES,device));
    printf("POOL_SUPPORTED_HANDLE_TYPES=%d\n",types);
    CUmemPoolProps props={0}; props.allocType=CU_MEM_ALLOCATION_TYPE_PINNED;
    props.handleTypes=CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR;
    props.location.type=CU_MEM_LOCATION_TYPE_DEVICE; props.location.id=device;
    CUmemoryPool pool=NULL,imported=NULL; CUdeviceptr pointer=0,alias=0; int fd=-1;
    CUresult create=R(cuMemPoolCreate(&pool,&props));
    if(!create) {
        CHECK(cuMemAllocFromPoolAsync(&pointer,4096,pool,stream));
        CHECK(cuMemsetD32Async(pointer,0x12345678,1,stream));
        CHECK(cuStreamSynchronize(stream));
        CUmemPoolPtrExportData data={0};
        CUresult export_pointer=R(cuMemPoolExportPointer(&data,pointer));
        CUresult export_pool=R(cuMemPoolExportToShareableHandle(&fd,pool,CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR,0));
        if(!export_pool) {
            export_pointer=report("POOL_EXPORT_POINTER_AFTER_HANDLE",cuMemPoolExportPointer(&data,pointer));
            CUresult import_pool=R(cuMemPoolImportFromShareableHandle(&imported,(void *)(intptr_t)fd,CU_MEM_HANDLE_TYPE_POSIX_FILE_DESCRIPTOR,0));
            if(!import_pool) {
                CUmemAccessDesc access={0}; access.location=props.location;
                access.flags=CU_MEM_ACCESS_FLAGS_PROT_READWRITE;
                R(cuMemPoolSetAccess(imported,&access,1));
                if(!export_pointer && !R(cuMemPoolImportPointer(&alias,imported,&data))) {
                    unsigned value=0; CHECK(cuMemcpyDtoH(&value,alias,sizeof(value)));
                    printf("POOL_SAME_PROCESS_ALIAS_DATA=%u\n",value);
                    if(value!=0x12345678)return 1;
                    CHECK(cuMemFree(alias));
                }
                CHECK(cuMemPoolDestroy(imported));
            }
            close(fd);
        } else puts("POOL_IMPORT_DEPENDENTS=BLOCKED_BY_EXPORT");
        CHECK(cuMemFree(pointer)); CHECK(cuMemPoolDestroy(pool));
    } else printf("POOL_SHARING_DEPENDENTS=BLOCKED_BY_CREATE result=%d\n",(int)create);

    CUarray array=NULL; CUmipmappedArray mip=NULL;
    CUDA_ARRAY_DESCRIPTOR d={.Width=16,.Height=4,.Format=CU_AD_FORMAT_UNSIGNED_INT8,.NumChannels=1};
    CUresult ar=R(cuArrayCreate(&array,&d));
    if(!ar)CHECK(cuArrayDestroy(array));
    CUDA_ARRAY3D_DESCRIPTOR d3={.Width=16,.Height=4,.Depth=2,.Format=CU_AD_FORMAT_UNSIGNED_INT8,.NumChannels=1};
    ar=R(cuArray3DCreate(&array,&d3)); if(!ar)CHECK(cuArrayDestroy(array));
    d3.Depth=0; d3.Flags=CUDA_ARRAY3D_SURFACE_LDST;
    ar=R(cuArray3DCreate(&array,&d3)); if(!ar)CHECK(cuArrayDestroy(array));
    d3.Flags=0;
    ar=R(cuMipmappedArrayCreate(&mip,&d3,3)); if(!ar)CHECK(cuMipmappedArrayDestroy(mip));
    CUdeviceptr managed=0;
    ar=R(cuMemAllocManaged(&managed,4096,CU_MEM_ATTACH_GLOBAL));
    if(!ar)CHECK(cuMemFree(managed));
    CHECK(cuStreamDestroy(stream)); CHECK(cuCtxDestroy(context));
    puts("PREREQUISITES_PROBE=COMPLETE"); return 0;
}
