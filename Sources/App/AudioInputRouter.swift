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

private let maxMicrophoneCallbackFrames: UInt32 = 4096
private let microphoneRingFrames: UInt32 = 16384

// Plain storage only: the AUHAL callback never loads a Swift/ObjC reference.
private struct AudioInputCaptureState {
    let audioUnit: AudioUnit
    let ring: OpaquePointer
    let inputScratch: UnsafeMutablePointer<Float>
    let stereoScratch: UnsafeMutablePointer<Float>
    let inputChannels: UInt32
}

final class AudioInputRouter {
    private var captureState: UnsafeMutablePointer<AudioInputCaptureState>?
    private var isInitialized = false
    private var sampleConverter: MicrophoneSampleConverter?
#if DEBUG
    private var testSignal: TestMicrophoneSignal?
#endif

    deinit { stop() }

#if DEBUG
    // Feeds the synthetic test microphone through the same ring, conversion and
    // common-mix writer as a physical microphone, without AUHAL or permission.
    func prepareTestSignal(
        sampleRate: Double,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer? = nil
    ) throws {
        stop()
        let converter = try MicrophoneSampleConverter(
            sampleRate: sampleRate, writer: writer, writerContext: writerContext)
        sampleConverter = converter
        testSignal = TestMicrophoneSignal(ring: converter.ring, sampleRate: sampleRate)
    }
#endif

    // Validate AUHAL and conversion before creating any process tap.
    func prepare(
        deviceID: AudioDeviceID,
        inputChannels: UInt32,
        sampleRate: Double,
        writer: AudioInputFrameWriter,
        writerContext: UnsafeMutableRawPointer? = nil
    ) throws {
        stop()
        do {
            let converter = try MicrophoneSampleConverter(
                sampleRate: sampleRate, writer: writer, writerContext: writerContext)
            sampleConverter = converter
            var description = AudioComponentDescription(
                componentType: kAudioUnitType_Output,
                componentSubType: kAudioUnitSubType_HALOutput,
                componentManufacturer: kAudioUnitManufacturer_Apple,
                componentFlags: 0, componentFlagsMask: 0)
            guard let component = AudioComponentFindNext(nil, &description) else {
                throw AudioInputRouterError.componentUnavailable
            }
            var createdUnit: AudioUnit?
            try check(AudioComponentInstanceNew(component, &createdUnit), "Creating the AUHAL input unit")
            guard let unit = createdUnit else { throw AudioInputRouterError.componentUnavailable }
            let state = UnsafeMutablePointer<AudioInputCaptureState>.allocate(capacity: 1)
            state.initialize(to: AudioInputCaptureState(
                audioUnit: unit, ring: converter.ring,
                inputScratch: .allocate(capacity: Int(maxMicrophoneCallbackFrames * inputChannels)),
                stereoScratch: .allocate(capacity: Int(maxMicrophoneCallbackFrames * 2)),
                inputChannels: inputChannels))
            captureState = state
            try configure(unit: unit, deviceID: deviceID, inputChannels: inputChannels, sampleRate: sampleRate)
            var callback = AURenderCallbackStruct(
                inputProc: soundockInputCaptureCallback, inputProcRefCon: UnsafeMutableRawPointer(state))
            try check(AudioUnitSetProperty(
                unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0,
                &callback, UInt32(MemoryLayout<AURenderCallbackStruct>.size)
            ), "Installing the AUHAL input callback")
            try check(AudioUnitInitialize(unit), "Initializing the AUHAL input unit")
            isInitialized = true
        } catch {
            stop()
            throw error
        }
    }

    func start() throws {
#if DEBUG
        if let testSignal {
            sampleConverter?.start()
            testSignal.start()
            return
        }
#endif
        guard let unit = captureState?.pointee.audioUnit else {
            throw AudioInputRouterError.componentUnavailable
        }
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
#if DEBUG
        // The generator is the ring's sole producer; drain it before the converter.
        testSignal?.stop()
        testSignal = nil
#endif
        if let state = captureState {
            _ = AudioOutputUnitStop(state.pointee.audioUnit)
            if isInitialized { _ = AudioUnitUninitialize(state.pointee.audioUnit) }
            _ = AudioComponentInstanceDispose(state.pointee.audioUnit)
        }
        sampleConverter?.stop()
        sampleConverter = nil
        isInitialized = false
        if let state = captureState {
            state.pointee.inputScratch.deallocate()
            state.pointee.stereoScratch.deallocate()
            state.deinitialize(count: 1)
            state.deallocate()
        }
        captureState = nil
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
    let state = inRefCon.assumingMemoryBound(to: AudioInputCaptureState.self).pointee
    guard inNumberFrames <= maxMicrophoneCallbackFrames else { return noErr }
    let input = state.inputScratch
    let stereo = state.stereoScratch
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
        state.audioUnit, ioActionFlags, inTimeStamp, 1, inNumberFrames, &bufferList
    )
    guard status == noErr else {
        return noErr
    }

    SoundockMixerNormalizeMicrophone(input, state.inputChannels, stereo, inNumberFrames)
    _ = SoundockTapRingWriteFrames(UnsafeMutableRawPointer(state.ring), stereo, inNumberFrames)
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
              let ring = SoundockTapRingCreate(microphoneRingFrames) else {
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

#if DEBUG
let soundockTestMicrophoneUID = "com.kskwtnk.soundock.test-microphone"

// Debug-only synthetic microphone: a mono 1 kHz tone at a non-48 kHz rate,
// normalized to stereo and paced by the uptime clock on a non-realtime queue.
final class TestMicrophoneSignal {
    static let sampleRate = 24_000.0
    static let frequency = 1_000.0
    static let amplitude = 0.05
    private static let blockFrames: UInt32 = 1024

    private let ring: OpaquePointer
    private let sampleRate: Double
    private let queue = DispatchQueue(label: "com.kskwtnk.soundock.test-microphone", qos: .userInitiated)
    private let mono = UnsafeMutablePointer<Float>.allocate(capacity: Int(blockFrames))
    private let stereo = UnsafeMutablePointer<Float>.allocate(capacity: Int(blockFrames) * 2)
    private var timer: DispatchSourceTimer?
    private var startedAt: UInt64 = 0
    private var generatedFrames: UInt64 = 0
    private var phase = 0.0

    init(ring: OpaquePointer, sampleRate: Double) {
        self.ring = ring
        self.sampleRate = sampleRate
    }

    deinit {
        stop()
        mono.deallocate()
        stereo.deallocate()
    }

    func start() {
        stop()
        startedAt = DispatchTime.now().uptimeNanoseconds
        generatedFrames = 0
        let timer = DispatchSource.makeTimerSource(queue: queue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(5), leeway: .milliseconds(1))
        timer.setEventHandler { [weak self] in
            guard let self else { return }
            self.generate(elapsedNanoseconds: DispatchTime.now().uptimeNanoseconds &- self.startedAt)
        }
        self.timer = timer
        timer.resume()
    }

    func stop() {
        timer?.cancel()
        timer = nil
        queue.sync {}
    }

    // Also driven directly by the device-free regression check.
    func generate(elapsedNanoseconds: UInt64) {
        let due = UInt64(Double(elapsedNanoseconds) * sampleRate / 1_000_000_000)
        while generatedFrames < due {
            let fill = min(UInt64(microphoneRingFrames), SoundockTapRingGetStats(ring).fill_frames)
            let free = microphoneRingFrames - UInt32(fill)
            let count = UInt32(min(UInt64(min(Self.blockFrames, free)), due - generatedFrames))
            guard count > 0 else {
                // Keep real-time pacing when the consumer stalls; never burst.
                generatedFrames = due
                return
            }
            let step = 2 * Double.pi * Self.frequency / sampleRate
            for frame in 0..<Int(count) {
                mono[frame] = Float(Self.amplitude * sin(phase))
                phase += step
                if phase >= 2 * Double.pi { phase -= 2 * Double.pi }
            }
            SoundockMixerNormalizeMicrophone(mono, 1, stereo, count)
            let written = SoundockTapRingWriteFrames(UnsafeMutableRawPointer(ring), stereo, count)
            generatedFrames += UInt64(count)
            if written < count {
                generatedFrames = due
                return
            }
        }
    }
}
#endif
