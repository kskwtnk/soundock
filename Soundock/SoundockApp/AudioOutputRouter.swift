import AudioToolbox
import CoreAudio
import Foundation

/// A C-compatible source used by the AUHAL render callback.
///
/// The source must write at most `frameCount * 2` Float32 values to `destination`
/// and return the number of frames written. It is called from the realtime audio
/// thread. The context and callback must remain valid until `stop()` returns.
typealias AudioOutputFrameReader = @convention(c) (
    UnsafeMutableRawPointer?,
    UnsafeMutablePointer<Float>?,
    UInt32
) -> UInt32

enum AudioOutputRouterError: LocalizedError {
    case componentUnavailable
    case deviceUnavailable(String)
    case unsupportedFormat(String)
    case coreAudio(OSStatus, String)
    case callbackFrameLimitExceeded(UInt32)

    var errorDescription: String? {
        switch self {
        case .componentUnavailable:
            return "The AUHAL output component is unavailable."
        case let .deviceUnavailable(uid):
            return "The selected physical output is unavailable (\(uid))."
        case let .unsupportedFormat(reason):
            return "The selected physical output is not supported: \(reason)."
        case let .coreAudio(status, operation):
            return "\(operation) failed (\(coreAudioStatusName(status)); Core Audio status \(status))."
        case let .callbackFrameLimitExceeded(frames):
            return "The physical output requested an unsupported callback size (\(frames) frames)."
        }
    }
}

private func coreAudioStatusName(_ status: OSStatus) -> String {
    switch status {
    case kAudioUnitErr_InvalidProperty: return "invalid property"
    case kAudioUnitErr_InvalidParameter: return "invalid parameter"
    case kAudioUnitErr_InvalidElement: return "invalid element"
    case kAudioUnitErr_FailedInitialization: return "failed initialization"
    case kAudioUnitErr_FormatNotSupported: return "format not supported"
    case kAudioUnitErr_InvalidScope: return "invalid scope"
    case kAudioUnitErr_PropertyNotWritable: return "property not writable"
    default: return "Core Audio error"
    }
}

enum AudioOutputRouterState: Equatable {
    case stopped
    case starting
    case running
    case unavailable(String)
    case failed(String)
}

private struct AudioOutputRenderState {
    var reader: AudioOutputFrameReader?
    var readerContext: UnsafeMutableRawPointer?
    var scratch: UnsafeMutablePointer<Float>?
    var scratchFrameCapacity: UInt32
    var observer: OpaquePointer?
}

/// AUHAL output-only engine for a selected physical device.
///
/// Lifecycle methods are intended for the app's control thread. `renderCallback`
/// only touches the preallocated C-compatible state and the caller-provided
/// AudioBufferList. The source callback must obey the same realtime contract.
final class AudioOutputRouter {
    struct Configuration {
        /// The MVP accepts the normal Core Audio callback range and safely emits
        /// silence if a device ever asks for more frames than this limit.
        var maxCallbackFrames: UInt32 = 4096
        var sampleRate: Double = 48_000.0
    }

    private(set) var state: AudioOutputRouterState = .stopped

    private let configuration: Configuration
    private let realtimeObserver: OpaquePointer?
    private var audioUnit: AudioUnit?
    private var renderState: UnsafeMutablePointer<AudioOutputRenderState>?
    private var isInitialized = false

    init(configuration: Configuration = Configuration()) {
        self.configuration = configuration
        realtimeObserver = SoundockRealtimeObserverCreate()
    }

    deinit {
        stop()
        SoundockRealtimeObserverDestroy(realtimeObserver)
    }

    func realtimeSnapshot() -> SoundockRealtimeSnapshot? {
        var snapshot = SoundockRealtimeSnapshot()
        return SoundockRealtimeObserverGetSnapshot(realtimeObserver, &snapshot)
            ? snapshot : nil
    }

    func start(
        deviceID: AudioDeviceID,
        reader: AudioOutputFrameReader,
        readerContext: UnsafeMutableRawPointer? = nil
    ) throws {
        stop()
        SoundockRealtimeObserverReset(realtimeObserver)
        state = .starting

        guard configuration.maxCallbackFrames > 0 else {
            state = .failed("The callback frame capacity must be positive.")
            throw AudioOutputRouterError.unsupportedFormat("zero callback capacity")
        }

        var componentDescription = AudioComponentDescription(
            componentType: kAudioUnitType_Output,
            componentSubType: kAudioUnitSubType_HALOutput,
            componentManufacturer: kAudioUnitManufacturer_Apple,
            componentFlags: 0,
            componentFlagsMask: 0
        )
        guard let component = AudioComponentFindNext(nil, &componentDescription) else {
            state = .failed(AudioOutputRouterError.componentUnavailable.localizedDescription)
            throw AudioOutputRouterError.componentUnavailable
        }

        var unit: AudioUnit?
        try check(
            AudioComponentInstanceNew(component, &unit),
            "Creating the AUHAL output unit"
        )
        guard let unit else {
            state = .failed("Creating the AUHAL output unit returned no instance.")
            throw AudioOutputRouterError.componentUnavailable
        }

        do {
            self.audioUnit = unit
            try configure(unit: unit, deviceID: deviceID)
            try installRenderCallback(unit: unit, reader: reader, readerContext: readerContext)
            try check(AudioUnitInitialize(unit), "Initializing the AUHAL output unit")
            isInitialized = true
            try check(AudioOutputUnitStart(unit), "Starting the AUHAL output unit")
            state = .running
        } catch {
            stop()
            state = .failed(error.localizedDescription)
            throw error
        }
    }

    /// Resolves the UID on the control thread and refuses devices outside the
    /// Phase 2 MVP contract before creating an AUHAL instance.
    func start(
        deviceUID: String,
        reader: AudioOutputFrameReader,
        readerContext: UnsafeMutableRawPointer? = nil,
        deviceService: AudioDeviceService = AudioDeviceService()
    ) throws {
        guard let device = try deviceService.devices().first(where: { $0.uid == deviceUID }) else {
            let error = AudioOutputRouterError.deviceUnavailable(deviceUID)
            state = .unavailable(error.localizedDescription)
            throw error
        }
        guard let deviceID = try deviceService.prepareMVPOutput(device) else {
            let error = AudioOutputRouterError.unsupportedFormat(
                "48 kHz output with at least two channels is required"
            )
            state = .failed(error.localizedDescription)
            throw error
        }
        try start(deviceID: deviceID, reader: reader, readerContext: readerContext)
    }

    func stop() {
        guard audioUnit != nil || renderState != nil else {
            state = .stopped
            return
        }

        if let unit = audioUnit {
            // Stop first so no callback can retain the render state while it is
            // being released below.
            _ = AudioOutputUnitStop(unit)
            if isInitialized {
                _ = AudioUnitUninitialize(unit)
            }
            _ = AudioComponentInstanceDispose(unit)
        }
        isInitialized = false
        audioUnit = nil

        if let renderState {
            renderState.pointee.scratch?.deallocate()
            renderState.deinitialize(count: 1)
            renderState.deallocate()
        }
        renderState = nil
        state = .stopped
    }

    private func configure(unit: AudioUnit, deviceID: AudioDeviceID) throws {
        var enableOutput: UInt32 = 1
        try check(
            AudioUnitSetProperty(
                unit,
                kAudioOutputUnitProperty_EnableIO,
                kAudioUnitScope_Output,
                0,
                &enableOutput,
                UInt32(MemoryLayout<UInt32>.size)
            ),
            "Enabling AUHAL output"
        )

        var disableInput: UInt32 = 0
        try check(
            AudioUnitSetProperty(
                unit,
                kAudioOutputUnitProperty_EnableIO,
                kAudioUnitScope_Input,
                1,
                &disableInput,
                UInt32(MemoryLayout<UInt32>.size)
            ),
            "Disabling AUHAL input"
        )

        var selectedDevice = deviceID
        try check(
            AudioUnitSetProperty(
                unit,
                kAudioOutputUnitProperty_CurrentDevice,
                kAudioUnitScope_Global,
                0,
                &selectedDevice,
                UInt32(MemoryLayout<AudioDeviceID>.size)
            ),
            "Selecting the physical output device"
        )

        var format = AudioStreamBasicDescription(
            mSampleRate: configuration.sampleRate,
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagsNativeFloatPacked,
            mBytesPerPacket: 2 * UInt32(MemoryLayout<Float>.size),
            mFramesPerPacket: 1,
            mBytesPerFrame: 2 * UInt32(MemoryLayout<Float>.size),
            mChannelsPerFrame: 2,
            mBitsPerChannel: 8 * UInt32(MemoryLayout<Float>.size),
            mReserved: 0
        )
        try check(
            AudioUnitSetProperty(
                unit,
                kAudioUnitProperty_StreamFormat,
                kAudioUnitScope_Input,
                0,
                &format,
                UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
            ),
            "Setting the AUHAL output format"
        )
    }

    private func installRenderCallback(
        unit: AudioUnit,
        reader: AudioOutputFrameReader,
        readerContext: UnsafeMutableRawPointer?
    ) throws {
        let scratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(configuration.maxCallbackFrames) * 2
        )
        scratch.initialize(repeating: 0, count: Int(configuration.maxCallbackFrames) * 2)

        let state = UnsafeMutablePointer<AudioOutputRenderState>.allocate(capacity: 1)
        state.initialize(
            to: AudioOutputRenderState(
                reader: reader,
                readerContext: readerContext,
                scratch: scratch,
                scratchFrameCapacity: configuration.maxCallbackFrames,
                observer: realtimeObserver
            )
        )
        renderState = state

        var callback = AURenderCallbackStruct(
            inputProc: soundockOutputRenderCallback,
            inputProcRefCon: UnsafeMutableRawPointer(state)
        )
        do {
            try check(
                AudioUnitSetProperty(
                    unit,
                    kAudioUnitProperty_SetRenderCallback,
                    kAudioUnitScope_Input,
                    0,
                    &callback,
                    UInt32(MemoryLayout<AURenderCallbackStruct>.size)
                ),
                "Installing the AUHAL render callback"
            )
        } catch {
            renderState = nil
            scratch.deallocate()
            state.deinitialize(count: 1)
            state.deallocate()
            throw error
        }
    }

    private func check(_ status: OSStatus, _ operation: String) throws {
        guard status == noErr else {
            throw AudioOutputRouterError.coreAudio(status, operation)
        }
    }
}

private func soundockOutputRenderCallback(
    _ inRefCon: UnsafeMutableRawPointer,
    _ ioActionFlags: UnsafeMutablePointer<AudioUnitRenderActionFlags>,
    _ inTimeStamp: UnsafePointer<AudioTimeStamp>,
    _ inBusNumber: UInt32,
    _ inNumberFrames: UInt32,
    _ ioData: UnsafeMutablePointer<AudioBufferList>?
) -> OSStatus {
    _ = ioActionFlags
    _ = inBusNumber

    let timestamp = inTimeStamp.pointee
    let hostTime = timestamp.mFlags.contains(.hostTimeValid)
        ? timestamp.mHostTime : 0
    let sampleTime = timestamp.mFlags.contains(.sampleTimeValid)
        ? timestamp.mSampleTime : 0
    let observer = inRefCon.assumingMemoryBound(to: AudioOutputRenderState.self)
        .pointee.observer
    SoundockRealtimeObserverRecord(
        observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
    )

    guard let ioData else { return noErr }
    let state = inRefCon.assumingMemoryBound(to: AudioOutputRenderState.self).pointee
    let buffers = UnsafeMutableAudioBufferListPointer(ioData)
    let requestedFrames = inNumberFrames

    // Always clear the device-provided buffers first. This makes a missing
    // reader, underrun, unsupported layout, or oversized callback safe.
    for buffer in buffers {
        guard let data = buffer.mData else { continue }
        memset(data, 0, Int(buffer.mDataByteSize))
    }

    guard requestedFrames <= state.scratchFrameCapacity,
          let scratch = state.scratch,
          let reader = state.reader else {
        return noErr
    }

    let sampleCount = Int(requestedFrames) * 2
    memset(scratch, 0, sampleCount * MemoryLayout<Float>.size)
    _ = reader(state.readerContext, scratch, requestedFrames)

    for (bufferIndex, buffer) in buffers.enumerated() {
        guard let data = buffer.mData else { continue }
        let channels = Int(buffer.mNumberChannels)
        guard channels > 0 else { continue }
        let capacityFrames = min(
            Int(requestedFrames),
            Int(buffer.mDataByteSize) / (channels * MemoryLayout<Float>.size)
        )
        guard capacityFrames > 0 else { continue }

        let destination = data.assumingMemoryBound(to: Float.self)
        if channels == 2 {
            memcpy(destination, scratch, capacityFrames * 2 * MemoryLayout<Float>.size)
        } else if channels == 1 {
            let sourceChannel = bufferIndex == 0 ? 0 : 1
            for frame in 0..<capacityFrames {
                destination[frame] = scratch[frame * 2 + sourceChannel]
            }
        }
    }
    return noErr
}
