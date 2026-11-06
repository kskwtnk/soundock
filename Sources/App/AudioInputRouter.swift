import AVFoundation
import AudioToolbox
import CoreAudio
import Foundation

typealias AudioInputFrameWriter = @convention(c) (
    UnsafeMutableRawPointer?,
    UnsafePointer<Float>?,
    UInt32
) -> UInt32

enum AudioInputRouterError: LocalizedError {
    case componentUnavailable
    case unsupportedFormat(String)
    case coreAudio(OSStatus, String)

    var errorDescription: String? {
        switch self {
        case .componentUnavailable:
            return "オーディオ入力コンポーネントを利用できません。"
        case let .unsupportedFormat(reason):
            return "選択した物理マイクは対応していません: \(reason)。"
        case let .coreAudio(status, _):
            return "オーディオ処理に失敗しました（ステータス \(status)）。"
        }
    }
}

enum AudioInputRouterState: Equatable {
    case stopped
    case permissionDenied
    case connecting
    case running
    case unavailable(String)
    case failed(String)
}

private struct AudioInputCaptureState {
    var audioUnit: AudioUnit?
    var writer: AudioInputFrameWriter?
    var writerContext: UnsafeMutableRawPointer?
    var inputScratch: UnsafeMutablePointer<Float>?
    var stereoScratch: UnsafeMutablePointer<Float>?
    var inputChannels: UInt32
    var scratchFrameCapacity: UInt32
    var observer: OpaquePointer?
}

final class AudioInputRouter {
    private static let maxCallbackFrames: UInt32 = 4096
    private let realtimeObserver: OpaquePointer?
    private var audioUnit: AudioUnit?
    private var captureState: UnsafeMutablePointer<AudioInputCaptureState>?
    private var isInitialized = false
    private var sampleConverter: MicrophoneSampleConverter?

    init() {
#if DEBUG
        realtimeObserver = SoundockRealtimeObserverCreate()
#else
        realtimeObserver = nil
#endif
    }

    deinit {
        stop()
        SoundockRealtimeObserverDestroy(realtimeObserver)
    }

#if DEBUG
    func diagnosticsSnapshot() -> SoundockRealtimeSnapshot? {
        var snapshot = SoundockRealtimeSnapshot()
        return SoundockRealtimeObserverGetSnapshot(realtimeObserver, &snapshot)
            ? snapshot : nil
    }
#endif

    // Preparation validates AUHAL and conversion before creating a process tap.
    func prepare(
        deviceID: AudioDeviceID,
        inputChannels: UInt32,
        sampleRate: Double,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer? = nil
    ) throws {
        stop()
#if DEBUG
        SoundockRealtimeObserverReset(realtimeObserver)
#endif
        let converter = try MicrophoneSampleConverter(
            sampleRate: sampleRate, writer: writer, writerContext: writerContext)
        sampleConverter = converter
        try startPrepared(
            deviceID: deviceID,
            inputChannels: inputChannels,
            sampleRate: sampleRate,
            writer: SoundockTapRingWriteFrames,
            writerContext: UnsafeMutableRawPointer(converter.ring)
        )
    }

    func start() throws {
        guard let unit = audioUnit else { throw AudioInputRouterError.componentUnavailable }
        sampleConverter?.start()
        do {
            try check(AudioOutputUnitStart(unit), "Starting the AUHAL input unit")
        } catch {
            stop()
            throw error
        }
    }

    var conversionError: String? { sampleConverter?.errorMessage }

    func stop() {
        if let unit = audioUnit {
            _ = AudioOutputUnitStop(unit)
            if isInitialized {
                _ = AudioUnitUninitialize(unit)
            }
            _ = AudioComponentInstanceDispose(unit)
        }
        sampleConverter?.stop()
        sampleConverter = nil
        isInitialized = false
        audioUnit = nil

        if let captureState {
            captureState.pointee.inputScratch?.deallocate()
            captureState.pointee.stereoScratch?.deallocate()
            captureState.deinitialize(count: 1)
            captureState.deallocate()
        }
        captureState = nil
    }

    private func startPrepared(
        deviceID: AudioDeviceID,
        inputChannels: UInt32,
        sampleRate: Double,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer?
    ) throws {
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
            try configure(unit: unit, deviceID: deviceID, inputChannels: inputChannels, sampleRate: sampleRate)
            try installInputCallback(
                unit: unit,
                inputChannels: inputChannels,
                writer: writer,
                writerContext: writerContext
            )
            try check(AudioUnitInitialize(unit), "Initializing the AUHAL input unit")
            isInitialized = true
        } catch {
            stop()
            throw error
        }
    }

    private func configure(unit: AudioUnit, deviceID: AudioDeviceID, inputChannels: UInt32, sampleRate: Double) throws {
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
            mSampleRate: sampleRate,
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
        writerContext: UnsafeMutableRawPointer?
    ) throws {
        let inputScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(Self.maxCallbackFrames * inputChannels)
        )
        let stereoScratch = UnsafeMutablePointer<Float>.allocate(
            capacity: Int(Self.maxCallbackFrames * 2)
        )
        let state = UnsafeMutablePointer<AudioInputCaptureState>.allocate(capacity: 1)
        state.initialize(to: AudioInputCaptureState(
            audioUnit: unit,
            writer: writer,
            writerContext: writerContext,
            inputScratch: inputScratch,
            stereoScratch: stereoScratch,
            inputChannels: inputChannels,
            scratchFrameCapacity: Self.maxCallbackFrames,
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
#if DEBUG
    let timestamp = inTimeStamp.pointee
    let hostTime = timestamp.mFlags.contains(.hostTimeValid)
        ? timestamp.mHostTime : 0
    let sampleTime = timestamp.mFlags.contains(.sampleTimeValid)
        ? timestamp.mSampleTime : 0
#endif
    guard inNumberFrames <= state.scratchFrameCapacity,
          let unit = state.audioUnit,
          let input = state.inputScratch,
          let stereo = state.stereoScratch else {
#if DEBUG
        SoundockRealtimeObserverRecord(
            state.observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
        )
#endif
        return noErr
    }

    let inputSampleCount = Int(inNumberFrames * state.inputChannels)
    memset(input, 0, inputSampleCount * MemoryLayout<Float>.size)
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
#if DEBUG
        SoundockRealtimeObserverRecord(
            state.observer, hostTime, sampleTime, inNumberFrames, timestamp.mFlags.rawValue
        )
#endif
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
#endif
    _ = state.writer?(state.writerContext, stereo, inNumberFrames)
    return noErr
}

// The AUHAL callback only copies native-rate PCM to the existing SPSC ring.
// Conversion and the single common-mix writer run on this non-realtime queue.
final class MicrophoneSampleConverter {
    let ring: OpaquePointer
    private let queue = DispatchQueue(label: "com.kskwtnk.soundock.microphone-conversion", qos: .userInitiated)
    private let converter: AVAudioConverter
    private let input: AVAudioPCMBuffer
    private let output: AVAudioPCMBuffer
    private let writer: AudioInputFrameWriter
    private let writerContext: UnsafeMutableRawPointer?
    private var timer: DispatchSourceTimer?
    private var failure: String?

    init(sampleRate: Double, writer: @escaping AudioInputFrameWriter,
         writerContext: UnsafeMutableRawPointer?) throws {
        guard sampleRate.isFinite, sampleRate > 0,
              let source = AVAudioFormat(commonFormat: .pcmFormatFloat32,
                  sampleRate: sampleRate, channels: 2, interleaved: true),
              let target = AVAudioFormat(commonFormat: .pcmFormatFloat32,
                  sampleRate: 48_000, channels: 2, interleaved: true),
              let converter = AVAudioConverter(from: source, to: target),
              let input = AVAudioPCMBuffer(pcmFormat: source, frameCapacity: 4096),
              let output = AVAudioPCMBuffer(pcmFormat: target, frameCapacity: 4096),
              let ring = SoundockTapRingCreate(16384) else {
            throw AudioInputRouterError.unsupportedFormat("入力形式を48 kHzへ変換できません")
        }
        self.ring = ring
        self.converter = converter
        self.input = input
        self.output = output
        self.writer = writer
        self.writerContext = writerContext
    }

    deinit {
        stop()
        SoundockTapRingDestroy(ring)
    }

    var errorMessage: String? { queue.sync { failure } }

    func start() {
        let timer = DispatchSource.makeTimerSource(queue: queue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(3), leeway: .milliseconds(1))
        timer.setEventHandler { [weak self] in self?.drain() }
        self.timer = timer
        timer.resume()
    }

    func stop() {
        timer?.cancel()
        timer = nil
        queue.sync {} // Drain the sole writer before the route/context is freed.
    }

    // Also used by the device-free conversion regression check, without a timer.
    func drain() {
        guard failure == nil else { return }
        // Bound each pass so stop/reconfiguration cannot wait for an endless producer.
        for _ in 0..<16 {
            var error: NSError?
            output.frameLength = 0
            let status = converter.convert(to: output, error: &error) { [self] requested, inputStatus in
                let available = SoundockTapRingGetStats(ring).fill_frames
                let frames = min(UInt32(available), min(requested, input.frameCapacity))
                guard frames > 0, let samples = input.floatChannelData?[0] else {
                    inputStatus.pointee = .noDataNow
                    return nil
                }
                input.frameLength = SoundockTapRingReadFrames(UnsafeMutableRawPointer(ring), samples, frames)
                inputStatus.pointee = input.frameLength > 0 ? .haveData : .noDataNow
                return input.frameLength > 0 ? input : nil
            }
            if status == .error {
                failure = error?.localizedDescription ?? "マイク音声の形式変換に失敗しました。"
                return
            }
            if output.frameLength > 0, let samples = output.floatChannelData?[0] {
                _ = writer(writerContext, samples, output.frameLength)
            }
            if status != .haveData { return }
        }
    }
}
