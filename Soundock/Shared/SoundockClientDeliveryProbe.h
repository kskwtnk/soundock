#ifndef SOUNDOCK_CLIENT_DELIVERY_PROBE_H
#define SOUNDOCK_CLIENT_DELIVERY_PROBE_H

// Debug-driver-only property. The probe controller sets this while device IO
// is stopped; release drivers do not publish or handle the selector.
#define SOUNDOCK_CLIENT_DELIVERY_PROBE_PROPERTY 'SdDP'

enum
{
    kSoundockClientDeliveryProbeOff = 0u,
    kSoundockClientDeliveryProbeReadInput = 1u,
    kSoundockClientDeliveryProbeProcessInputInPlace = 2u,
    kSoundockClientDeliveryProbeProcessInputOutOfPlace = 3u,
    kSoundockClientDeliveryProbeModeCount = 4u
};

#endif
