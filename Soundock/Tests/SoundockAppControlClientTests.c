#include "SoundockAppRingClient.h"
#include "SoundockControlProtocol.h"
#include <assert.h>
#include <stdio.h>
#include <dispatch/dispatch.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xpc/xpc.h>
static xpc_endpoint_t endpoint;
static unsigned attempts;
static xpc_connection_t Create(const char *name,dispatch_queue_t queue,uint64_t flags) {
    (void)name;assert(flags==XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    if(!attempts++)return xpc_connection_create_mach_service("com.kskwtnk.soundock.tests.absent-app",queue,flags);
    xpc_connection_t c=xpc_connection_create_from_endpoint(endpoint);xpc_connection_set_target_queue(c,queue);return c;
}
#define xpc_connection_create_mach_service Create
#include "../Shared/SoundockAppRingClient.c"
#undef xpc_connection_create_mach_service
static void wait_state(SoundockAppRingClient *c,SoundockAppRingClientState expected) {
    for(unsigned i=0;i<5000;i++){if(SoundockAppRingClientGetState(c)==expected)return;usleep(1000);}
    assert(!"app state timeout");
}
int main(void) {
    dispatch_queue_t queue=dispatch_queue_create("soundock.app.control.test",DISPATCH_QUEUE_SERIAL);
    __block uint64_t generation=10;
    xpc_connection_t listener=xpc_connection_create(NULL,queue);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event){
        if(xpc_get_type(event)!=XPC_TYPE_CONNECTION)return;
        xpc_connection_t peer=(xpc_connection_t)event;xpc_connection_set_target_queue(peer,queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t m){
            if(xpc_get_type(m)!=XPC_TYPE_DICTIONARY)return;
            const char *cmd=xpc_dictionary_get_string(m,SOUNDOCK_CONTROL_KEY_COMMAND);
            if(!cmd||strcmp(cmd,SOUNDOCK_CONTROL_COMMAND_HELLO))return;
            SoundockConsumerSnapshot s={.revision=1,.generation=++generation,.count=2,.clients={{100,200,1},{101,200,2}}};
            size_t page=(size_t)sysconf(_SC_PAGESIZE),size=(SoundockRouteBankSize(2)+page-1)&~(page-1);
            void *memory=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_SHARED,-1,0);assert(memory!=MAP_FAILED);
            assert(SoundockRouteBankInitialize(memory,size,s));
            xpc_object_t config=xpc_dictionary_create(NULL,NULL,0),object=xpc_shmem_create(memory,size);
            xpc_dictionary_set_string(config,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_VERSION,3);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_GENERATION,s.generation);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_REVISION,1);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_MAPPED_SIZE,size);
            xpc_dictionary_set_value(config,SOUNDOCK_CONTROL_KEY_ROUTES,object);
            xpc_connection_send_message(peer,config);xpc_release(object);xpc_release(config);munmap(memory,size);
        });xpc_connection_activate(peer);
    });xpc_connection_activate(listener);endpoint=xpc_endpoint_create(listener);
    SoundockAppRingClient *app=SoundockAppRingClientCreate();assert(SoundockAppRingClientStart(app));
    wait_state(app,kSoundockAppRingClientFailed);
    assert(SoundockAppRingClientStart(app));wait_state(app,kSoundockAppRingClientConnected);
    SoundockConsumerSnapshot snapshot;assert(SoundockAppRingClientCopyConsumers(app,&snapshot)&&snapshot.count==2);
    float tone[2]={0.25f,0.5f},out[2];
    assert(SoundockAppRingClientWriteAll(app,snapshot.generation,tone,1)==1);
    SoundockAppClientRingStats client_stats[2];
    assert(SoundockAppRingClientCopyClientStats(app,client_stats,2)==2);
    assert(client_stats[0].client_id==100&&client_stats[0].pid==200&&client_stats[0].incarnation==1);
    assert(client_stats[1].client_id==101&&client_stats[1].pid==200&&client_stats[1].incarnation==2);
    assert(client_stats[0].ring.fill_frames==1&&client_stats[1].ring.fill_frames==1);
    assert(SoundockRouteRead(&app->routes,100,out,1)==1&&out[0]==tone[0]);
    assert(SoundockAppRingClientCopyClientStats(app,client_stats,2)==2);
    assert(client_stats[0].ring.fill_frames==0&&client_stats[0].ring.read_frame_index==1);
    assert(client_stats[1].ring.fill_frames==1&&client_stats[1].ring.read_frame_index==0);
    assert(SoundockRouteRead(&app->routes,101,out,1)==1&&out[0]==tone[0]);
    uint64_t old=snapshot.generation;
    SoundockAppRingClientStop(app);assert(SoundockAppRingClientWriteAll(app,old,tone,1)==0);
    assert(SoundockAppRingClientStart(app));wait_state(app,kSoundockAppRingClientConnected);
    assert(SoundockAppRingClientCopyConsumers(app,&snapshot)&&snapshot.generation!=old);
    assert(SoundockAppRingClientWriteAll(app,old,tone,1)==0);
    assert(SoundockRouteRead(&app->routes,100,out,1)==0&&out[0]==0);
    SoundockAppRingClientDestroy(app);xpc_connection_cancel(listener);xpc_release(listener);xpc_release(endpoint);
    puts("App initial failure, reconnect, real XPC mapping, fan-out, stale writer and cancellation drain passed");return 0;
}
