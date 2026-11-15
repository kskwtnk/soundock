#ifndef SOUNDOCK_ROUTING_PLAN_H
#define SOUNDOCK_ROUTING_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// These opaque identities are assigned by the non-RT process/app resolver.
// They are not PIDs, HAL object IDs, or stable device UIDs. In particular, the
// caller must not identify a helper's owner merely by assuming PID equality.
typedef struct SoundockRoutingConsumer {
    uint64_t device;
    uint64_t owner;
} SoundockRoutingConsumer;

typedef struct SoundockRoutingSource {
    const uint64_t *possible_owners;
    size_t owner_count;
    // True only when all possible owners are known. An empty complete set
    // represents a source proven unrelated to every input consumer.
    bool owners_complete;
} SoundockRoutingSource;

typedef enum SoundockRoutingScope {
    SoundockRoutingAllSystem,
    SoundockRoutingActiveConsumers
} SoundockRoutingScope;

// Non-RT. Builds a selection for one input from an entire active-consumer
// roster. Every source that may belong to any consumer of that input is
// excluded. Unknown ownership is excluded and counted for a user warning,
// including in all-system mode. Active-consumer mode additionally requires at
// least one possible owner to be active on some input.
//
// `selected` has source_count elements and must not overlap the input arrays.
// On malformed input it is cleared and false is returned. These decisions
// must be rebuilt when consumers, source ownership, or scope changes, and old
// PCM must be revoked before a new plan is used.
static inline bool SoundockRoutingSelect(
    uint64_t device,
    SoundockRoutingScope scope,
    const SoundockRoutingConsumer *consumers,
    size_t consumer_count,
    const SoundockRoutingSource *sources,
    size_t source_count,
    bool *selected,
    size_t *unknown_count)
{
    if(unknown_count != NULL)
        *unknown_count = 0u;
    if(selected != NULL)
        memset(selected, 0, source_count * sizeof(*selected));
    if(device == 0u ||
       (scope != SoundockRoutingAllSystem && scope != SoundockRoutingActiveConsumers) ||
       (consumer_count != 0u && consumers == NULL) ||
       (source_count != 0u && (sources == NULL || selected == NULL)))
        return false;

    // Validate all inputs before publishing any selection.
    bool target_active = false;
    for(size_t i = 0u; i < consumer_count; ++i)
    {
        if(consumers[i].device == 0u || consumers[i].owner == 0u)
            return false;
        if(consumers[i].device == device)
            target_active = true;
    }
    for(size_t i = 0u; i < source_count; ++i)
    {
        if(sources[i].owner_count != 0u && sources[i].possible_owners == NULL)
            return false;
        for(size_t j = 0u; j < sources[i].owner_count; ++j)
            if(sources[i].possible_owners[j] == 0u)
                return false;
    }
    if(!target_active)
        return true;

    size_t unknown = 0u;
    for(size_t i = 0u; i < source_count; ++i)
    {
        if(!sources[i].owners_complete)
        {
            ++unknown;
            continue;
        }
        bool belongs_to_target = false;
        bool belongs_to_active = false;
        for(size_t j = 0u; j < sources[i].owner_count; ++j)
            for(size_t k = 0u; k < consumer_count; ++k)
                if(sources[i].possible_owners[j] == consumers[k].owner)
                {
                    belongs_to_active = true;
                    if(consumers[k].device == device)
                        belongs_to_target = true;
                }
        selected[i] = !belongs_to_target &&
            (scope == SoundockRoutingAllSystem || belongs_to_active);
    }
    if(unknown_count != NULL)
        *unknown_count = unknown;
    return true;
}

#endif
