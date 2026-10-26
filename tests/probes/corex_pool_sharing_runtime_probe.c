#include <cuda_runtime_api.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static cudaError_t report(const char *name,cudaError_t r) {
    printf("%s=%d\n",name,(int)r); return r;
}
#define R(call) report(#call,(call))
#define CHECK(call) do { if(R(call))return 1; } while(0)
struct packet { int stop; size_t bytes; struct cudaMemPoolPtrExportData data; };
static int send_packet(int socket,const struct packet *packet,int fd) {
    struct iovec iov={.iov_base=(void *)packet,.iov_len=sizeof(*packet)};
    char control[CMSG_SPACE(sizeof(fd))]={0};
    struct msghdr message={.msg_iov=&iov,.msg_iovlen=1};
    if(fd>=0) {
        message.msg_control=control;message.msg_controllen=sizeof(control);
        struct cmsghdr *c=CMSG_FIRSTHDR(&message);
        c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(fd));
        memcpy(CMSG_DATA(c),&fd,sizeof(fd));
    }
    return sendmsg(socket,&message,0)!=(ssize_t)sizeof(*packet);
}
static int importer(int socket) {
    alarm(30);
    for(;;) {
        struct packet packet={0};int fd=-1;
        struct iovec iov={.iov_base=&packet,.iov_len=sizeof(packet)};
        char control[CMSG_SPACE(sizeof(fd))]={0};
        struct msghdr message={.msg_iov=&iov,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof(control)};
        if(recvmsg(socket,&message,0)!=(ssize_t)sizeof(packet))return 1;
        if(packet.stop)return 0;
        struct cmsghdr *c=CMSG_FIRSTHDR(&message);
        if(!c || c->cmsg_level!=SOL_SOCKET || c->cmsg_type!=SCM_RIGHTS)return 1;
        memcpy(&fd,CMSG_DATA(c),sizeof(fd));
        cudaMemPool_t imported=NULL;void *alias=NULL;
        cudaError_t result=R(cudaMemPoolImportFromShareableHandle(&imported,(void *)(intptr_t)fd,cudaMemHandleTypePosixFileDescriptor,0));
        if(!result) {
            result=R(cudaMemPoolImportPointer(&alias,imported,&packet.data));
            if(!result) {
                unsigned char value=0;CHECK(cudaMemcpy(&value,alias,1,cudaMemcpyDeviceToHost));
                printf("RUNTIME_POOL_CROSS_PROCESS_DATA=%u\n",value);if(value!=0x5a)return 1;
                CHECK(cudaFree(alias));
            }
            CHECK(cudaMemPoolDestroy(imported));
        }
        close(fd);
        printf("RUNTIME_POOL_CROSS_PROCESS_IMPORT bytes=%zu result=%d\n",packet.bytes,(int)result);
        if(send(socket,&result,sizeof(result),0)!=sizeof(result))return 1;
    }
}
int main(void) {
    setvbuf(stdout,NULL,_IOLBF,0);
    int channel[2];if(socketpair(AF_UNIX,SOCK_SEQPACKET,0,channel))return 1;
    pid_t child=fork();if(child<0)return 1;
    if(!child){close(channel[0]);int result=importer(channel[1]);close(channel[1]);return result;}
    close(channel[1]);alarm(40);
    printf("POOL_EXPORTER_PID=%ld IMPORTER_PID=%ld\n",(long)getpid(),(long)child);
    struct cudaMemPoolProps props={0}; props.allocType=cudaMemAllocationTypePinned;
    props.handleTypes=cudaMemHandleTypePosixFileDescriptor;
    props.location.type=cudaMemLocationTypeDevice; props.location.id=0;
    cudaMemPool_t pool=NULL; cudaStream_t stream; int fd=-1;
    CHECK(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
    cudaError_t create=R(cudaMemPoolCreate(&pool,&props));
    if(!create) {
        CHECK(cudaMemPoolExportToShareableHandle(&fd,pool,cudaMemHandleTypePosixFileDescriptor,0));
        const size_t sizes[]={4096,4194304};
        for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);++i) {
            void *pointer=NULL;struct packet packet={.bytes=sizes[i]};
            CHECK(cudaMallocFromPoolAsync(&pointer,sizes[i],pool,stream));
            CHECK(cudaMemsetAsync(pointer,0x5a,sizes[i],stream));
            CHECK(cudaStreamSynchronize(stream));
            cudaError_t exported=R(cudaMemPoolExportPointer(&packet.data,pointer));
            printf("RUNTIME_POOL_POINTER_EXPORT bytes=%zu result=%d\n",sizes[i],(int)exported);
            if(!exported) {
                cudaError_t result;
                if(send_packet(channel[0],&packet,fd) || recv(channel[0],&result,sizeof(result),0)!=sizeof(result))return 1;
            }
            CHECK(cudaFree(pointer));
        }
        close(fd); CHECK(cudaMemPoolDestroy(pool));
    } else printf("RUNTIME_POOL_SHARING=BLOCKED_BY_CREATE result=%d\n",(int)create);
    struct packet stop={.stop=1};if(send_packet(channel[0],&stop,-1))return 1;
    close(channel[0]);int status=0;if(waitpid(child,&status,0)!=child || !WIFEXITED(status) || WEXITSTATUS(status))return 1;
    CHECK(cudaStreamDestroy(stream)); puts("RUNTIME_POOL_SHARING_PROBE=COMPLETE"); return 0;
}
