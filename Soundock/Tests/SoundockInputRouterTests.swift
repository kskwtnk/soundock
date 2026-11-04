import AVFoundation
import Foundation

private final class CapturedAudio {
    var samples: [Float] = []
}

private func collectAudio(_ context: UnsafeMutableRawPointer?, _ samples: UnsafePointer<Float>?, _ frames: UInt32) -> UInt32 {
    let capture = Unmanaged<CapturedAudio>.fromOpaque(context!).takeUnretainedValue()
    capture.samples.append(contentsOf: UnsafeBufferPointer(start: samples!, count: Int(frames) * 2))
    return frames
}

@main
struct SoundockInputRouterTests {
    static func main() throws {
        checkRouteFailures()
        for rate in [16_000.0, 24_000.0, 44_100.0, 48_000.0, 96_000.0] {
            let captured = CapturedAudio()
            let converter = try MicrophoneSampleConverter(sampleRate: rate,
                writer: collectAudio,
                writerContext: Unmanaged.passUnretained(captured).toOpaque())
            let frames = Int(rate / 4)
            var offset = 0
            // Irregular input blocks expose dropped/repeated data across converter calls.
            while offset < frames {
                let count = min([127, 256, 511][offset % 3], frames - offset)
                var pcm = [Float](repeating: 0, count: count * 2)
                for frame in 0..<count {
                    let sample = Float(0.25 * sin(2 * Double.pi * 1000 * Double(offset + frame) / rate))
                    pcm[frame * 2] = sample
                    pcm[frame * 2 + 1] = sample
                }
                pcm.withUnsafeBufferPointer {
                    precondition(SoundockTapRingWriteFrames(UnsafeMutableRawPointer(converter.ring), $0.baseAddress, UInt32(count)) == count)
                }
                converter.drain()
                offset += count
            }
            converter.drain()
            precondition(converter.errorMessage == nil)
            let output = captured.samples
            let outputFrames = output.count / 2
            // Streaming conversion retains its filter tail until more input arrives.
            precondition(abs(outputFrames - 12_000) < 256, "wrong duration at \(rate): \(outputFrames)")
            var squaredError = 0.0
            var energy = 0.0
            for frame in 256..<outputFrames {
                let left = output[frame * 2]
                let right = output[frame * 2 + 1]
                precondition(left.isFinite && left == right)
                let expected = 0.25 * sin(2 * Double.pi * 1000 * Double(frame) / 48_000)
                squaredError += pow(Double(left) - expected, 2)
                energy += Double(left * left)
            }
            precondition(sqrt(squaredError / Double(outputFrames - 256)) < 0.01,
                "tone discontinuity at \(rate)")
            precondition(sqrt(energy / Double(outputFrames - 256)) > 0.15)
            let countBeforeEmptyRead = output.count
            converter.drain()
            precondition(captured.samples.count == countBeforeEmptyRead)
            print("Native microphone \(Int(rate)) -> 48000 Hz duration, tone and stereo passed")
        }
        do {
            _ = try MicrophoneSampleConverter(sampleRate: 0, writer: collectAudio, writerContext: nil)
            preconditionFailure("invalid sample rate accepted")
        } catch AudioInputRouterError.unsupportedFormat { }
    }

    static func checkRouteFailures() {
        let queue = DispatchQueue(label: "soundock.route-regression")
        let input = SoundockInputConfiguration(uid: "unsupported", deviceID: 147, channels: 3, sampleRate: 24_000)
        let controller = AudioRouteController(queue: queue, resolveInput: { _ in input })
        queue.sync {
            SoundockTestResetRoutes()
            controller.start()
            let systemOnly = AudioRouteSelection(inputUID: "", captureAll: true,
                driverInstalled: true, permissionGranted: true, retryRevision: 0)
            precondition(controller.update(systemOnly).state == .running)
            precondition(SoundockTestConfigureCount() == 1)
            let invalid = AudioRouteSelection(inputUID: input.uid, captureAll: true,
                driverInstalled: true, permissionGranted: true, retryRevision: 1)
            precondition(controller.update(invalid).state == .connecting)
            precondition(SoundockTestResetCount() == 1)
            for _ in 0..<100 {
                guard case .failed = controller.update(invalid).state else {
                    preconditionFailure("invalid microphone did not fail")
                }
            }
            // The input was rejected BEFORE creating a tap and did not reset
            // the bank repeatedly. Mapping changes must not reopen this failure.
            SoundockTestChangeGeneration()
            for _ in 0..<100 { _ = controller.update(invalid) }
            precondition(SoundockTestConfigureCount() == 1)
            precondition(SoundockTestResetCount() == 1)
            precondition(controller.update(systemOnly).state == .running)
            precondition(SoundockTestConfigureCount() == 2)
            controller.shutdown()

            // A transient tap failure cannot be accelerated by internal device
            // notifications while its retry interval has not elapsed.
            SoundockTestResetRoutes()
            SoundockTestFailTap(true)
            let failing = AudioRouteController(queue: queue)
            failing.start()
            for _ in 0..<100 { _ = failing.update(systemOnly) }
            precondition(SoundockTestConfigureCount() == 1)
            precondition(SoundockTestResetCount() == 0)
            failing.shutdown()
        }
        print("Route failure, generation change, source recovery and retry-loop checks passed")
    }

}
