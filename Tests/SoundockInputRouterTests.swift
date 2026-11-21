import AVFoundation
import Combine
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
    @MainActor
    static func main() async throws {
        checkRouteFailures()
        checkMultiRouting()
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
        checkMenuNotifications()
        try await checkMenuActionsAndSettings()
    }

    @MainActor
    static func checkMenuNotifications() {
        let suite = "soundock.menu-regression.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        defaults.set("", forKey: "selectedPhysicalInputUID")
        let model = RouterViewModel(defaults: defaults, readCatalog: { ([], 0, false) })
        model.refreshRouterStatus()
        var notifications = 0
        let subscription = model.objectWillChange.sink { notifications += 1 }
        var status = AudioRouteStatus()
        status.state = .running
        model.applyVisibleRouteStatus(status)
        precondition(notifications > 0, "state changes must still reach the menu")
        notifications = 0
        for _ in 0..<100 {
            model.refreshRouterStatus()
            model.applyVisibleRouteStatus(status)
        }
        precondition(notifications == 0, "unchanged polling must not rebuild the menu")
        status.state = .failed("test microphone failure")
        status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP
        status.lastError = kAudioHardwareNotReadyError
        model.applyVisibleRouteStatus(status)
        precondition(model.errorMessage == "test microphone failure")
        precondition(model.routeStatus.failureFlags == SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP)
        precondition(model.routeStatus.lastError == kAudioHardwareNotReadyError)
        precondition(notifications > 0)
        notifications = 0
        for _ in 0..<100 { model.applyVisibleRouteStatus(status) }
        precondition(notifications == 0, "unchanged failures must not rebuild the menu")
        status = AudioRouteStatus()
        status.state = .running
        model.applyVisibleRouteStatus(status)
        precondition(model.errorMessage == nil && model.routeStatus.failureFlags == 0)
        precondition(model.routeStatus.lastError == noErr && notifications > 0)
        withExtendedLifetime(subscription) {}
        print("Unchanged menu state/permission polling is silent; errors and recovery still publish")
    }
    @MainActor
    static func checkMenuActionsAndSettings() async throws {
        let suite = "soundock.settings-regression.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        defaults.set("saved-microphone", forKey: "selectedPhysicalInputUID")
        defaults.set("soundockUsers", forKey: "captureMode")
        // Skip enumeration during this load check so no microphone permission is requested.
        let saved = RouterViewModel(defaults: defaults, readCatalog: { throw CocoaError(.fileReadUnknown) })
        precondition(saved.selectedInputUID == "saved-microphone" && saved.captureMode == .soundockUsers)
        saved.selectedInputUID = ""
        saved.captureMode = .allSystemAudio
        precondition(defaults.string(forKey: "selectedPhysicalInputUID") == "")
        precondition(defaults.string(forKey: "captureMode") == "allSystemAudio")

        var count = 2
        let model = RouterViewModel(defaults: defaults, readCatalog: { ([], count, true) })
        let running = AudioRouteStatus(state: .running)
        model.changeInputs(adding: false)
        precondition(!model.removingInput)
        model.changeInputs(adding: true)
        precondition(model.addingInput && !model.removingInput)
        model.changeInputs(adding: false)
        precondition(model.addingInput)
        count = 3
        model.refresh()
        model.applyVisibleRouteStatus(running)
        precondition(!model.addingInput && model.addInputError == nil)
        model.changeInputs(adding: false)
        precondition(model.removingInput)
        count = 2
        model.refresh()
        model.applyVisibleRouteStatus(running)
        precondition(!model.removingInput && model.removeInputError == nil)

        model.changeInputs(adding: true)
        model.applyVisibleRouteStatus(running, now: .infinity)
        precondition(!model.addingInput)
        precondition(model.addInputError == "入力の追加を確認できません。接続状態と利用可能な資源を確認してください。")
        count = 3
        model.refresh()
        model.changeInputs(adding: false)
        model.applyVisibleRouteStatus(running, now: .infinity)
        precondition(!model.removingInput)
        precondition(model.removeInputError == "入力を削除できません。最後の入力を使うアプリを終了し、接続状態を確認してください。")

        SoundockTestFailInputRequests(true)
        model.changeInputs(adding: true)
        for _ in 0..<2000 where model.addingInput { try await Task.sleep(nanoseconds: 1_000_000) }
        precondition(!model.addingInput)
        precondition(model.addInputError == "入力の追加を要求できません。接続状態を確認してください。")
        model.changeInputs(adding: false)
        for _ in 0..<2000 where model.removingInput { try await Task.sleep(nanoseconds: 1_000_000) }
        precondition(!model.removingInput)
        precondition(model.removeInputError == "入力の削除を要求できません。接続状態を確認してください。")
        count = Int(SOUNDOCK_MAX_INPUTS)
        model.refresh()
        model.changeInputs(adding: true)
        precondition(!model.addingInput)
        print("Saved settings, input add/remove completion, bounds and error messages passed")
    }

    static func checkRouteFailures() {
        let queue = DispatchQueue(label: "soundock.route-regression")
        let input = SoundockInputConfiguration(uid: "unsupported", deviceID: 147, channels: 3, sampleRate: 24_000)
        let observations = [
            SoundockProcessObservation(objectID: 110, pid: 10, owner: "A", startToken: 1, outputActive: true),
            SoundockProcessObservation(objectID: 120, pid: 20, owner: "B", startToken: 2, outputActive: true),
            SoundockProcessObservation(objectID: 130, pid: 30, owner: "C", startToken: 3, outputActive: true)
        ]
        let controller = AudioRouteController(
            queue: queue, resolveInput: { _ in input }, observeProcesses: { observations })
        queue.sync {
            SoundockTestResetRoutes()
            controller.start()
            let systemOnly = AudioRouteSelection(inputUID: "", captureAll: true,
                driverInstalled: true, permissionGranted: true, retryRevision: 0)
            precondition(controller.update(systemOnly).state == .running)
            precondition(SoundockTestConfigureCount() == 1)
            let invalid = AudioRouteSelection(inputUID: input.uid, captureAll: true,
                driverInstalled: true, permissionGranted: true, retryRevision: 1)
            guard case .failed = controller.update(invalid).state else {
                preconditionFailure("invalid microphone did not fail immediately")
            }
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
            // The helper announces devices before publishing banks. Open each
            // endpoint and build one grouped capture graph after they agree.
            SoundockTestFailDeviceCreate(3)
            SoundockTestSetDeviceCount(3)
            precondition(controller.update(systemOnly).state == .connecting)
            for _ in 0..<3 { _ = controller.update(systemOnly) }
            SoundockTestFailDeviceCreate(0)
            precondition(controller.update(systemOnly).state == .running)
            SoundockTestFailDevice(2)
            precondition(controller.update(systemOnly).state == .running)
            for _ in 0..<100 { _ = controller.update(systemOnly) }
            precondition(SoundockTestConfigureCount() == 3)
            SoundockTestSetDeviceCount(1)
            precondition(controller.update(systemOnly).state == .running)
            precondition(SoundockTestConfigureCount() == 4)
            controller.shutdown()

            // A transient tap failure cannot be accelerated by internal device
            // notifications while its retry interval has not elapsed.
            SoundockTestResetRoutes()
            SoundockTestFailTap(true)
            let failing = AudioRouteController(queue: queue, observeProcesses: { observations })
            failing.start()
            for _ in 0..<100 { _ = failing.update(systemOnly) }
            precondition(SoundockTestConfigureCount() == 1)
            precondition(SoundockTestResetCount() == 0)
            failing.shutdown()
        }
        print("Route failure, generation change, source recovery and retry-loop checks passed")
    }

    static func checkMultiRouting() {
        let queue = DispatchQueue(label: "soundock.multi-route-regression")
        var observations = [
            SoundockProcessObservation(objectID: 110, pid: 10, owner: "A", startToken: 1, outputActive: true),
            SoundockProcessObservation(objectID: 120, pid: 20, owner: "B", startToken: 2, outputActive: true),
            SoundockProcessObservation(objectID: 130, pid: 30, owner: "C", startToken: 3, outputActive: true),
            SoundockProcessObservation(objectID: 140, pid: 40, owner: "Music", startToken: 4, outputActive: true),
            SoundockProcessObservation(objectID: 199, pid: 99, owner: nil, startToken: 5, outputActive: true)
        ]
        let controller = AudioRouteController(queue: queue, observeProcesses: { observations })
        queue.sync {
            SoundockTestResetRoutes()
            SoundockTestSetDeviceCount(3)
            controller.start()
            let active = AudioRouteSelection(inputUID: "", captureAll: false,
                driverInstalled: true, permissionGranted: true, retryRevision: 0)
            let initial = controller.update(active)
            precondition(initial.state == .running && initial.captureWarning != nil)
            precondition(SoundockTestLastDestinations() == 3 && SoundockTestLastSources() == 3)

            observations[1] = SoundockProcessObservation(
                objectID: 120, pid: 20, owner: nil, startToken: 2, outputActive: true)
            precondition(controller.update(active).state == .connecting)
            let unknown = controller.update(active)
            precondition(unknown.state == .running && unknown.captureWarning != nil)
            precondition(SoundockTestLastSources() == 0)

            observations[1] = SoundockProcessObservation(
                objectID: 120, pid: 20, owner: "B", startToken: 2, outputActive: true)
            let all = AudioRouteSelection(inputUID: "", captureAll: true,
                driverInstalled: true, permissionGranted: true, retryRevision: 0)
            precondition(controller.update(all).state == .connecting)
            let full = controller.update(all)
            precondition(full.state == .running && full.captureWarning != nil)
            precondition(SoundockTestLastSources() == 4)
            controller.shutdown()
        }
        print("Multi-input source selection, unknown-owner silence and mode changes passed")
    }

}
