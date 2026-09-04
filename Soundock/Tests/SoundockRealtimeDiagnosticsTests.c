#include "SoundockRealtimeDiagnostics.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if(!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while(0)

typedef struct ObserverStressContext {
    SoundockRealtimeObserver *observer;
    bool failed;
} ObserverStressContext;

static void *record_stress(void *raw_context)
{
    ObserverStressContext *context = raw_context;
    for(uint64_t index = 1u; index <= 100000u; ++index)
    {
        SoundockRealtimeObserverRecord(context->observer, index, (double)index, 64u, 3u);
    }
    return NULL;
}

static void *snapshot_stress(void *raw_context)
{
    ObserverStressContext *context = raw_context;
    for(uint32_t index = 0u; index < 100000u; ++index)
    {
        SoundockRealtimeSnapshot snapshot = { 0 };
        if(SoundockRealtimeObserverGetSnapshot(context->observer, &snapshot) &&
           (snapshot.frame_count != snapshot.callback_count * 64u ||
            (snapshot.callback_frames != 0u && snapshot.callback_frames != 64u)))
        {
            context->failed = true;
            break;
        }
    }
    return NULL;
}

int main(void)
{
    CHECK(!SoundockRealtimeObserverGetSnapshot(NULL, NULL));
    SoundockRealtimeObserver *observer = SoundockRealtimeObserverCreate();
    CHECK(observer != NULL);

    SoundockRealtimeSnapshot snapshot = { 0 };
    CHECK(SoundockRealtimeObserverGetSnapshot(observer, &snapshot));
    CHECK(snapshot.callback_count == 0u);
    CHECK(snapshot.frame_count == 0u);

    SoundockRealtimeObserverRecord(observer, 1234u, 48.5, 256u, 3u);
    SoundockRealtimeObserverRecord(observer, 2345u, 304.5, 512u, 1u);
    CHECK(SoundockRealtimeObserverGetSnapshot(observer, &snapshot));
    CHECK(snapshot.callback_count == 2u);
    CHECK(snapshot.frame_count == 768u);
    CHECK(snapshot.host_time == 2345u);
    CHECK(fabs(snapshot.sample_time - 304.5) < 0.000001);
    CHECK(snapshot.callback_frames == 512u);
    CHECK(snapshot.timestamp_flags == 1u);

    SoundockRealtimeObserverReset(observer);
    CHECK(SoundockRealtimeObserverGetSnapshot(observer, &snapshot));
    CHECK(snapshot.callback_count == 0u);
    CHECK(snapshot.frame_count == 0u);
    CHECK(snapshot.host_time == 0u);
    CHECK(snapshot.sample_time == 0.0);

    ObserverStressContext context = { .observer = observer, .failed = false };
    pthread_t writer;
    pthread_t reader;
    CHECK(pthread_create(&writer, NULL, record_stress, &context) == 0);
    CHECK(pthread_create(&reader, NULL, snapshot_stress, &context) == 0);
    CHECK(pthread_join(writer, NULL) == 0);
    CHECK(pthread_join(reader, NULL) == 0);
    CHECK(!context.failed);
    CHECK(SoundockRealtimeObserverGetSnapshot(observer, &snapshot));
    CHECK(snapshot.callback_count == 100000u);
    CHECK(snapshot.frame_count == 6400000u);

    SoundockRealtimeObserverDestroy(observer);
    puts("Soundock realtime diagnostics tests passed");
    return 0;
}
