import AudioToolbox
import CoreAudio
import Foundation

typealias AudioInputFrameWriter = @convention(c) (
    UnsafeMutableRawPointer?,
    UnsafePointer<Float>?,
    UInt32
) -> UInt32

typealias AudioInputSystemReader = @convention(c) (
    UnsafeMutableRawPointer?,
    UnsafeMutablePointer<Float>?,
    UInt32
) -> UInt32

enum AudioInputRouterError: LocalizedError {
    case componentUnavailable
    case mixerUnavailable
    case deviceUnavailable(String)
    case unsupportedFormat(String)
    case coreAudio(OSStatus, String)

    var errorDescription: String? {
        switch self {
        case .componentUnavailable:
            return "オーディオ入力コンポーネントを利用できません。"
        case .mixerUnavailable:
            return "仮想入力ミキサーを利用できません。"
        case let .deviceUnavailable(uid):
            return "選択した物理マイクを利用できません（\(uid)）。"
        case let .unsupportedFormat(reason):
            return "選択した物理マイクは対応していません: \(reason)。"
        case let .coreAudio(status, _):
            return "オーディオ処理に失敗しました（ステータス \(status)）。"
        }
    }
}

enum AudioInputRouterState: Equatable {
    case stopped
    case waitingForPermission
    case permissionDenied
    case connecting
    case disconnected
    case starting
    case running
    case unavailable(String)
    case unsupportedFormat(String)
    case failed(String)
}

private struct AudioInputCaptureState {
    var audioUnit: AudioUnit?
    var writer: AudioInputFrameWriter?
    var writerContext: UnsafeMutableRawPointer?
    var systemReader: AudioInputSystemReader?
    var systemReaderContext: UnsafeMutableRawPointer?
    var inputScratch: UnsafeMutablePointer<Float>?
    var stereoScratch: UnsafeMutablePointer<Float>?
    var systemScratch: UnsafeMutablePointer<Float>?
    var mixedScratch: UnsafeMutablePointer<Float>?
    var mixerControl: OpaquePointer?
    var inputChannels: UInt32
    var scratchFrameCapacity: UInt32
    var observer: OpaquePointer?
}

final class AudioInputRouter {
    struct Configuration {
        var maxCallbackFrames: UInt32 = 4096
        var sampleRate: Double = 48_000.0
    }

    private(set) var state: AudioInputRouterState = .stopped

    private let configuration: Configuration
    private let mixerControl: OpaquePointer?
    private let realtimeObserver: OpaquePointer?
    private var audioUnit: AudioUnit?
    private var captureState: UnsafeMutablePointer<AudioInputCaptureState>?
    private var isInitialized = false

    init(configuration: Configuration = Configuration()) {
        self.configuration = configuration
        mixerControl = SoundockMixerControlCreate()
        realtimeObserver = SoundockRealtimeObserverCreate()
    }

    deinit {
        stop()
        SoundockMixerControlDestroy(mixerControl)
        SoundockRealtimeObserverDestroy(realtimeObserver)
    }

    func setSources(systemEnabled: Bool, microphoneEnabled: Bool) {
        // Source selection is an atomic mixer control read by the AUHAL
        // callback. The callback keeps its fixed buffers and simply omits a
        // disabled source from the next mixed block.
        SoundockMixerControlSetSources(mixerControl, systemEnabled, microphoneEnabled)
    }

    // With no physical microphone selected, the global system tap becomes the
    // single producer for the virtual-input ring. Keep the same mixer control
    // so system-only audio follows the normal source gain and safety rules.
    func startSystemOnly() throws {
        stop()
        SoundockRealtimeObserverReset(realtimeObserver)
        guard mixerControl != nil else {
            state = .failed(AudioInputRouterError.mixerUnavailable.localizedDescription)
            throw AudioInputRouterError.mixerUnavailable
        }
        state = .running
    }

    func systemOnlyMixerControl() -> OpaquePointer? {
        mixerControl
    }

    func diagnosticsSnapshot() -> SoundockRealtimeSnapshot? {
        var snapshot = SoundockRealtimeSnapshot()
        return SoundockRealtimeObserverGetSnapshot(realtimeObserver, &snapshot)
            ? snapshot : nil
    }

    func start(
        deviceUID: String,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer? = nil,
        systemReader: AudioInputSystemReader? = nil,
        systemReaderContext: UnsafeMutableRawPointer? = nil,
        deviceService: AudioDeviceService = AudioDeviceService()
    ) throws {
        stop()
        SoundockRealtimeObserverReset(realtimeObserver)
        state = .starting

        guard mixerControl != nil else {
            state = .failed(AudioInputRouterError.mixerUnavailable.localizedDescription)
            throw AudioInputRouterError.mixerUnavailable
        }

        guard let device = try deviceService.devices().first(where: { $0.uid == deviceUID }) else {
            let error = AudioInputRouterError.deviceUnavailable(deviceUID)
            state = .unavailable(error.localizedDescription)
            throw error
        }
        guard device.inputChannels == 1 || device.inputChannels == 2 else {
            let reason = "モノラルまたはステレオの入力が必要です"
            state = .unsupportedFormat(reason)
            throw AudioInputRouterError.unsupportedFormat(reason)
        }
        guard let deviceID = try deviceService.prepareMVPInput(device) else {
            let reason = "入力は48 kHzに対応している必要があります"
            state = .unsupportedFormat(reason)
            throw AudioInputRouterError.unsupportedFormat(reason)
        }
        try start(
            deviceID: deviceID,
            inputChannels: UInt32(device.inputChannels),
            writer: writer,
            writerContext: writerContext,
            systemReader: systemReader,
            systemReaderContext: systemReaderContext
        )
    }

    func stop() {
        if let unit = audioUnit {
            _ = AudioOutputUnitStop(unit)
            if isInitialized {
                _ = AudioUnitUninitialize(unit)
            }
            _ = AudioComponentInstanceDispose(unit)
        }
        isInitialized = false
        audioUnit = nil

        if let captureState {
            captureState.pointee.inputScratch?.deallocate()
            captureState.pointee.stereoScratch?.deallocate()
            captureState.pointee.systemScratch?.deallocate()
            captureState.pointee.mixedScratch?.deallocate()
            captureState.deinitialize(count: 1)
            captureState.deallocate()
        }
        captureState = nil
        state = .stopped
    }

    private func start(
        deviceID: AudioDeviceID,
        inputChannels: UInt32,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer?,
        systemReader: AudioInputSystemReader?,
        systemReaderContext: UnsafeMutableRawPointer?
    ) throws {
        guard configuration.maxCallbackFrames > 0 else {
            throw AudioInputRouterError.unsupportedFormat("コールバック用バッファの容量が0です")
        }
        var description = AudioComponentDescription(
            componentType: kAudioUnitType_Output,
            componentSubType: kAudioUnitSubType_HALOutput,
            componentManufacturer: kAudioUnitManufacturer_Apple,
            componentFlags: 0,
            componentFlagsMask: 0
        )
        guard let component = AudioComponentFindNext(nil, &description) else {
            throw AudioInputRouterError.componentUnavailable
        }
        var createdUnit: AudioUnit?
        try check(AudioComponentInstanceNew(component, &createdUnit), "Creating the AUHAL input unit")
        guard let unit = createdUnit else { throw AudioInputRouterError.componentUnavailable }

        do {
            audioUnit = unit
            try configure(unit: unit, deviceID: deviceID, inputChannels: inputChannels)
            try installInputCallback(
                unit: unit,
                inputChannels: inputChannels,
                writer: writer,
                writerContext: writerContext,
                systemReader: systemReader,
                systemReaderContext: systemReaderContext
            )
            try check(AudioUnitInitialize(unit), "Initializing the AUHAL input unit")
            isInitialized = true
            try check(AudioOutputUnitStart(unit), "Starting the AUHAL input unit")
            state = .running
        } catch {
            stop()
            state = .failed(error.localizedDescription)
            throw error
        }
    }

    private func configure(unit: AudioUnit, deviceID: AudioDeviceID, inputChannels: UInt32) throws {
        var enableInput: UInt32 = 1
        try check(AudioUnitSetProperty(
            unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1,
            &enableInput, UInt32(MemoryLayout<UInt32>.size)
        ), "Enabling AUHAL input")

        var disableOutput: UInt32 = 0
        try check(AudioUnitSetProperty(
            unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0,
            &disableOutput, UInt32(MemoryLayout<UInt32>.size)
        ), "Disabling AUHAL output")

        var selectedDevice = deviceID
        try check(AudioUnitSetProperty(
            unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
            &selectedDevice, UInt32(MemoryLayout<AudioDeviceID>.size)
        ), "Selecting the physical microphone")

        var format = AudioStreamBasicDescription(
            mSampleRate: configuration.sampleRate,
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kAudioFormatFlagsNativeFloatPacked,
            mBytesPerPacket: inputChannels * UInt32(MemoryLayout<Float>.size),
            mFramesPerPacket: 1,
            mBytesPerFrame: inputChannels * UInt32(MemoryLayout<Float>.size),
            mChannelsPerFrame: inputChannels,
            mBitsPerChannel: 8 * UInt32(MemoryLayout<Float>.size),
            mReserved: 0
        )
        try check(AudioUnitSetProperty(
            unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1,
            &format, UInt32(MemoryLayout<AudioStreamBasicDescription>.size)
        ), "Setting the AUHAL input client format")
    }

    private func installInputCallback(
        unit: AudioUnit,
        inputChannels: UInt32,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer?,
        systemReader: AudioInputSystemReader?,
        systemReaderContext: UnsafeMutableRawPointer?
    ) throws {
        let inputScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(configuration.maxCallbackFrames * inputChannels)
        )
        let stereoScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(configuration.maxCallbackFrames * 2)
        )
        let systemScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(configuration.maxCallbackFrames * 2)
        )
        let mixedScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(configuration.maxCallbackFrames * 2)
        )
        let state = UnsafeMutablePointer<AudioInputCaptureState>.allocate(capacity: 1)
        state.initialize(to: AudioInputCaptureState(
            audioUnit: unit,
            writer: writer,
            writerContext: writerContext,
            systemReader: systemReader,
            systemReaderContext: systemReaderContext,
            inputScratch: inputScratch,
            stereoScratch: stereoScratch,
            systemScratch: systemScratch,
            mixedScratch: mixedScratch,
            mixerControl: mixerControl,
            inputChannels: inputChannels,
            scratchFrameCapacity: configuration.maxCallbackFrames,
            observer: realtimeObserver
        ))
        captureState = state

        var callback = AURenderCallbackStruct(
            inputProc: soundockInputCaptureCallback,
            inputProcRefCon: UnsafeMutableRawPointer(state)
        )
        do {
            try check(AudioUnitSetProperty(
                unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0,
                &callback, UInt32(MemoryLayout<AURenderCallbackStruct>.size)
            ), "Installing the AUHAL input callback")
        } catch {
            captureState = nil
            inputScratch.deallocate()
            stereoScratch.deallocate()
            systemScratch.deallocate()
            mixedScratch.deallocate()
            state.deinitialize(count: 1)
            state.deallocate()
            throw error
        }
    }

    private func check(_ status: OSStatus, _ operation: String) throws {
        guard status == noErr else { throw AudioInputRouterError.coreAudio(status, operation) }
    }
}

private func soundockInputCaptureCallback(
    _ inRefCon: UnsafeMutableRawPointer,
    _ ioActionFlags: UnsafeMutablePointer<AudioUnitRenderActionFlags>,
    _ inTimeStamp: UnsafePointer<AudioTimeStamp>,
    _ inBusNumber: UInt32,
    _ inNumberFrames: UInt32,
    _ ioData: UnsafeMutablePointer<AudioBufferList>?
) -> OSStatus {
    _ = inBusNumber
    _ = ioData
    let state = inRefCon.assumingMemoryBound(to: AudioInputCaptureState.self).pointee
    let timestamp = inTimeStamp.pointee
    let hostTime = timestamp.mFlags.contains(.hostTimeValid)
        ? timestamp.mHostTime : 0
    let sampleTime = timestamp.mFlags.contains(.sampleTimeValid)
        ? timestamp.mSampleTime : 0
    guard inNumberFrames <= state.scratchFrameCapacity,
          let unit = state.audioUnit,
          let input = state.inputScratch,
          let stereo = state.stereoScratch,
          let system = state.systemScratch,
          let mixed = state.mixedScratch else {
        SoundockRealtimeObserverRecord(
            state.observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
        )
        return noErr
    }

    let inputSampleCount = Int(inNumberFrames * state.inputChannels)
    memset(input, 0, inputSampleCount * MemoryLayout<Float>.size)
    memset(stereo, 0, Int(inNumberFrames * 2) * MemoryLayout<Float>.size)
    memset(system, 0, Int(inNumberFrames * 2) * MemoryLayout<Float>.size)
    memset(mixed, 0, Int(inNumberFrames * 2) * MemoryLayout<Float>.size)
    var bufferList = AudioBufferList(
        mNumberBuffers: 1,
        mBuffers: AudioBuffer(
            mNumberChannels: state.inputChannels,
            mDataByteSize: UInt32(inputSampleCount * MemoryLayout<Float>.size),
            mData: UnsafeMutableRawPointer(input)
        )
    )
    let status = AudioUnitRender(
        unit, ioActionFlags, inTimeStamp, 1, inNumberFrames, &bufferList
    )
    guard status == noErr else {
        SoundockRealtimeObserverRecord(
            state.observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
        )
        return noErr
    }

    SoundockMixerNormalizeMicrophone(input, state.inputChannels, stereo, inNumberFrames)
#if DEBUG
    SoundockRealtimeObserverRecordPCM(
        state.observer,
        hostTime,
        sampleTime,
        inNumberFrames,
        timestamp.mFlags.rawValue,
        stereo,
        2
    )
#else
    SoundockRealtimeObserverRecord(
        state.observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
    )
#endif
    if state.systemReader == nil {
        // The per-process mixer applies gain exactly once after mic fan-out.
        _ = state.writer?(state.writerContext, stereo, inNumberFrames)
        return noErr
    }
    let systemFrames = state.systemReader?(
        state.systemReaderContext, system, inNumberFrames
    ) ?? 0
    var mixerConfiguration = SoundockMixerControlGetConfiguration(state.mixerControl)
    SoundockMixerProcess(
        &mixerConfiguration,
        system,
        systemFrames,
        stereo,
        inNumberFrames,
        mixed,
        inNumberFrames
    )
    _ = state.writer?(state.writerContext, mixed, inNumberFrames)
    return noErr
}
