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
#include "../Sources/App/SoundockAppRingClient.c"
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
            const uint64_t requested=xpc_dictionary_get_uint64(m,SOUNDOCK_CONTROL_KEY_DEVICE);
            (void)requested;
            SoundockConsumerSnapshot s={.revision=1,.generation=++generation,.count=2,.clients={{100,200,1},{101,200,2}}};
            size_t page=(size_t)sysconf(_SC_PAGESIZE),size=(SoundockRouteBankSize(2)+page-1)&~(page-1);
            void *memory=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_SHARED,-1,0);assert(memory!=MAP_FAILED);
            assert(SoundockRouteBankInitialize(memory,size,s));
            xpc_object_t config=xpc_dictionary_create(NULL,NULL,0),object=xpc_shmem_create(memory,size);
            xpc_dictionary_set_string(config,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
            xpc_dictionary_set_uint64(config,SOUNDOCK_CONTROL_KEY_DEVICE,
                                      xpc_dictionary_get_uint64(m,SOUNDOCK_CONTROL_KEY_DEVICE));
            uint64_t device=xpc_dictionary_get_uint64(m,SOUNDOCK_CONTROL_KEY_DEVICE);
            xpc_dictionary_set_data(config,SOUNDOCK_CONTROL_KEY_DEVICES,&device,sizeof(device));
            xpc_object_t topology=xpc_dictionary_create(NULL,NULL,0);
            xpc_dictionary_set_string(topology,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
            xpc_dictionary_set_uint64(topology,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
            xpc_dictionary_set_data(topology,SOUNDOCK_CONTROL_KEY_DEVICES,&device,sizeof(device));
            xpc_connection_send_message(peer,topology);xpc_release(topology);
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
    SoundockRouteCycleCache cache;SoundockRouteCycleCacheInit(&cache);
    assert(SoundockAppRingClientWriteCommon(app,snapshot.generation,tone,1)==1);
    assert(SoundockRouteReadCommonCycle(&app->routes,&cache,100,1,out,1)==1&&out[0]==tone[0]&&out[1]==tone[1]);
    SoundockAppClientRingStats client_stats[2];
    assert(SoundockAppRingClientCopyClientStats(app,client_stats,2)==2);
    for(unsigned i=0;i<2;i++) {
        assert(client_stats[i].pid==200);
        if(client_stats[i].client_id==100) {
            assert(client_stats[i].incarnation==1&&client_stats[i].ring.fill_frames==0);
        } else {
            assert(client_stats[i].client_id==101&&client_stats[i].incarnation==2);
            assert(client_stats[i].ring.fill_frames==0);
        }
    }
    assert(client_stats[0].client_id!=client_stats[1].client_id);
    uint64_t old=snapshot.generation;
    SoundockAppRingClientStop(app);assert(SoundockAppRingClientWriteCommon(app,old,tone,1)==0);
    assert(SoundockAppRingClientStart(app));wait_state(app,kSoundockAppRingClientConnected);
    assert(SoundockAppRingClientCopyConsumers(app,&snapshot)&&snapshot.generation!=old);
    assert(SoundockAppRingClientWriteCommon(app,old,tone,1)==0);
    assert(SoundockRouteReadCommonCycle(&app->routes,&cache,100,2,out,1)==0&&out[0]==0);
    assert(SoundockAppRingClientCreateForDevice(0u)==NULL);

    SoundockAppRingClient *pending=SoundockAppRingClientCreateForDevice(3u);assert(pending);
    assert(SoundockAppRingClientStart(pending));
    dispatch_sync(pending->control_queue, ^{
        const uint64_t manifest[]={1u,2u,3u};
        xpc_object_t topology=xpc_dictionary_create(NULL,NULL,0);
        xpc_dictionary_set_string(topology,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
        xpc_dictionary_set_uint64(topology,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_data(topology,SOUNDOCK_CONTROL_KEY_DEVICES,manifest,sizeof(manifest));
        SoundockAppRingClientHandleEvent(pending,topology);xpc_release(topology);
    });
    uint64_t devices[3]={0};size_t count=0;
    assert(SoundockAppRingClientCopyDeviceManifest(pending,devices,3u,&count));
    assert(count==3u&&devices[0]==1u&&devices[1]==2u&&devices[2]==3u);
    assert(SoundockAppRingClientGetState(pending)==kSoundockAppRingClientConnecting);
    size_t required=0;
    assert(!SoundockAppRingClientCopyDeviceManifest(pending,NULL,0u,&required)&&required==3u);
    dispatch_sync(pending->control_queue, ^{
        size_t page=(size_t)sysconf(_SC_PAGESIZE),size=(SoundockRouteBankSize(0)+page-1)&~(page-1);
        SoundockRouteBank *bank=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_ANON|MAP_SHARED,-1,0);
        SoundockConsumerSnapshot stale={.revision=1,.generation=999};
        assert(bank!=MAP_FAILED&&SoundockRouteBankInitialize(bank,size,stale));
        atomic_store(&bank->valid,0u);
        xpc_object_t message=xpc_dictionary_create(NULL,NULL,0),memory=xpc_shmem_create(bank,size);
        xpc_dictionary_set_string(message,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_DEVICE,3u);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_GENERATION,999u);
        xpc_dictionary_set_value(message,SOUNDOCK_CONTROL_KEY_ROUTES,memory);
        SoundockAppRingClientHandleEvent(pending,message);
        xpc_release(memory);xpc_release(message);munmap(bank,size);
    });
    assert(SoundockAppRingClientGetState(pending)==kSoundockAppRingClientConnecting);
    assert(SoundockAppRingClientCopyDeviceManifest(pending,devices,3u,&count)&&count==3u);
    dispatch_sync(pending->control_queue, ^{
        const uint64_t invalid[]={2u,1u};
        xpc_object_t message=xpc_dictionary_create(NULL,NULL,0);
        xpc_dictionary_set_string(message,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_DEVICE,3u);
        xpc_dictionary_set_data(message,SOUNDOCK_CONTROL_KEY_DEVICES,invalid,sizeof(invalid));
        SoundockAppRingClientHandleEvent(pending,message);xpc_release(message);
    });
    assert(SoundockAppRingClientGetState(pending)==kSoundockAppRingClientFailed);
    assert(!SoundockAppRingClientCopyDeviceManifest(pending,devices,3u,&count)&&count==0u);
    SoundockAppRingClientDestroy(pending);

    dispatch_sync(app->control_queue, ^{
        const uint64_t expanded[]={1u,2u};
        xpc_object_t message=xpc_dictionary_create(NULL,NULL,0);
        xpc_dictionary_set_string(message,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message,SOUNDOCK_CONTROL_KEY_DEVICE,1u);
        xpc_dictionary_set_data(message,SOUNDOCK_CONTROL_KEY_DEVICES,expanded,sizeof(expanded));
        SoundockAppRingClientHandleEvent(app,message);xpc_release(message);
    });
    assert(SoundockAppRingClientGetState(app)==kSoundockAppRingClientFailed);
    assert(SoundockAppRingClientWriteCommon(app,snapshot.generation,tone,1)==0u);
    assert(SoundockAppRingClientCopyDeviceManifest(app,devices,3u,&count)&&count==2u);
    SoundockAppRingClientDestroy(app);xpc_connection_cancel(listener);xpc_release(listener);xpc_release(endpoint);
    puts("App initial failure, reconnect, real XPC mapping, canonical writer, stale writer and cancellation drain passed");return 0;
}
