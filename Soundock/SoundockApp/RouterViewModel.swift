import AVFoundation
import Combine
import CoreAudio
import Foundation

#if DEBUG
private final class DebugDiagnosticsRecorder {
    private let handle: FileHandle?

    init(environment: [String: String] = ProcessInfo.processInfo.environment) {
        guard let path = environment["SOUNDOCK_DEBUG_DIAGNOSTICS_PATH"], !path.isEmpty else {
            handle = nil
            return
        }
        let url = URL(fileURLWithPath: path)
        if !FileManager.default.fileExists(atPath: path) {
            _ = FileManager.default.createFile(atPath: path, contents: nil)
        }
        handle = try? FileHandle(forWritingTo: url)
        _ = try? handle?.seekToEnd()
    }

    deinit {
        try? handle?.close()
    }

    func append(_ object: [String: Any]) {
        guard let handle,
              var data = try? JSONSerialization.data(withJSONObject: object) else { return }
        data.append(0x0a)
        try? handle.write(contentsOf: data)
    }
}
#endif

@MainActor
final class RouterViewModel: ObservableObject {
    enum CaptureMode: String, CaseIterable {
        case allSystemAudio
        case soundockUsers

        var title: String {
            switch self {
            case .soundockUsers: "Soundockを入力にしているものだけ"
            case .allSystemAudio: "すべてのシステム音"
            }
        }
    }

    enum MicrophonePermissionState: String {
        case notRequired = "Not required"
        case notDetermined = "Not determined"
        case authorized = "Authorized"
        case denied = "Denied"
        case restricted = "Restricted"
    }

    @Published private(set) var inputDevices: [AudioDevice] = []
    @Published private(set) var driverInstalled = false
    @Published private(set) var inputRouterState: AudioInputRouterState = .stopped
    @Published private(set) var microphonePermissionState: MicrophonePermissionState = .notDetermined
    @Published private(set) var systemAudioCaptureFailureFlags: UInt32 = 0
    @Published private(set) var systemAudioCaptureLastError: OSStatus = noErr
    @Published private(set) var errorMessage: String?

    @Published var selectedInputUID: String {
        didSet {
            defaults.set(selectedInputUID, forKey: Keys.inputUID)
            if !isRefreshingDevices { configureInputRouter() }
        }
    }
    @Published var captureMode: CaptureMode {
        didSet {
            defaults.set(captureMode.rawValue, forKey: Keys.captureMode)
            configureInputRouter()
        }
    }
    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
        static let captureMode = "captureMode"
    }

    private let defaults: UserDefaults
    private let service = AudioDeviceService()
    private let inputRouter = AudioInputRouter()
    private let ringClient: OpaquePointer?
    private let captureRoutes: OpaquePointer?
    private var deviceListListener: AudioObjectPropertyListenerBlock?
    private var inputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var microphonePermissionRequestInFlight = false
    private var refreshTimer: AnyCancellable?
    private var controlObservation = SoundockControlObservation(
        state: kSoundockAppRingClientStopped.rawValue
    )
    private var isRefreshingDevices = false
    private var activeInputUID = ""
    private var activeCaptureMode: CaptureMode = .allSystemAudio
    private var activeGeneration: UInt64 = 0
    private var hasConfiguredRoutes = false
#if DEBUG
    private let diagnosticsRecorder = DebugDiagnosticsRecorder()
#endif

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        ringClient = SoundockAppRingClientCreate()
        captureRoutes = SoundockCaptureRoutesCreate(ringClient)
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        captureMode = CaptureMode(rawValue: defaults.string(forKey: Keys.captureMode) ?? "")
            ?? .allSystemAudio
        if let ringClient {
            _ = SoundockAppRingClientStart(ringClient)
        }
        refresh()
        installDeviceListListener()
        refreshTimer = Timer.publish(every: 1, on: .main, in: .common)
            .autoconnect()
            .sink { [weak self] _ in self?.refreshRouterStatus() }
    }

    deinit {
        if let inputPropertyListener,
           monitoredInputDeviceID != AudioDeviceID(kAudioObjectUnknown) {
            var addresses = [
                AudioObjectPropertyAddress(
                    mSelector: kAudioDevicePropertyDeviceIsAlive,
                    mScope: kAudioObjectPropertyScopeGlobal,
                    mElement: kAudioObjectPropertyElementMain
                ),
                AudioObjectPropertyAddress(
                    mSelector: kAudioDevicePropertyNominalSampleRate,
                    mScope: kAudioObjectPropertyScopeGlobal,
                    mElement: kAudioObjectPropertyElementMain
                ),
                AudioObjectPropertyAddress(
                    mSelector: kAudioDevicePropertyStreamConfiguration,
                    mScope: kAudioObjectPropertyScopeInput,
                    mElement: kAudioObjectPropertyElementMain
                )
            ]
            for index in addresses.indices {
                AudioObjectRemovePropertyListenerBlock(
                    monitoredInputDeviceID,
                    &addresses[index],
                    .main,
                    inputPropertyListener
                )
            }
        }
        if let deviceListListener {
            var address = AudioObjectPropertyAddress(
                mSelector: kAudioHardwarePropertyDevices,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            AudioObjectRemovePropertyListenerBlock(
                AudioObjectID(kAudioObjectSystemObject),
                &address,
                .main,
                deviceListListener
            )
        }
        inputRouter.stop()
        SoundockCaptureRoutesDestroy(captureRoutes)
        if let ringClient {
            SoundockAppRingClientDestroy(ringClient)
        }
    }

    private func installDeviceListListener() {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        let listener: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
            Task { @MainActor in
                self?.refresh()
            }
        }
        let status = AudioObjectAddPropertyListenerBlock(
            AudioObjectID(kAudioObjectSystemObject),
            &address,
            .main,
            listener
        )
        if status == noErr {
            deviceListListener = listener
        } else {
            errorMessage = "オーディオデバイスの監視登録に失敗しました（ステータス \(status)）。"
        }
    }

    private static var inputPropertyAddresses: [AudioObjectPropertyAddress] {
        [
            AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyDeviceIsAlive,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            ),
            AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyNominalSampleRate,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            ),
            AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyStreamConfiguration,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: kAudioObjectPropertyElementMain
            )
        ]
    }

    private func removeInputPropertyListener() {
        guard let inputPropertyListener,
              monitoredInputDeviceID != AudioDeviceID(kAudioObjectUnknown) else { return }
        var addresses = Self.inputPropertyAddresses
        for index in addresses.indices {
            AudioObjectRemovePropertyListenerBlock(
                monitoredInputDeviceID,
                &addresses[index],
                .main,
                inputPropertyListener
            )
        }
        self.inputPropertyListener = nil
        monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    }

    private func installInputPropertyListener(deviceID: AudioDeviceID) {
        removeInputPropertyListener()
        let listener: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
            Task { @MainActor in
                self?.refresh(forceInputReconfigure: true)
            }
        }
        var addresses = Self.inputPropertyAddresses
        var installedCount = 0
        for index in addresses.indices {
            let status = AudioObjectAddPropertyListenerBlock(
                deviceID, &addresses[index], .main, listener
            )
            guard status == noErr else {
                for installedIndex in 0..<installedCount {
                    AudioObjectRemovePropertyListenerBlock(
                        deviceID, &addresses[installedIndex], .main, listener
                    )
                }
                return
            }
            installedCount += 1
        }
        monitoredInputDeviceID = deviceID
        inputPropertyListener = listener
    }

    func refresh(forceInputReconfigure: Bool = false) {
        do {
            let previousInputs = inputDevices
            let previousDriverInstalled = driverInstalled
            let all = try service.devices()
            inputDevices = all.filter { $0.inputChannels > 0 }
            driverInstalled = service.virtualDeviceIsInstalled()
            errorMessage = nil
            isRefreshingDevices = true
            selectFallbacksIfNeeded()
            isRefreshingDevices = false
            if forceInputReconfigure || previousInputs != inputDevices ||
                previousDriverInstalled != driverInstalled || activeInputUID != selectedInputUID {
                configureInputRouter(force: forceInputReconfigure)
            }
        } catch {
            isRefreshingDevices = false
            errorMessage = error.localizedDescription
        }
    }

    func refreshRouterStatus() {
        let currentPermission = selectedInputUID.isEmpty
            ? MicrophonePermissionState.notRequired
            : Self.microphonePermission()
        if currentPermission != microphonePermissionState {
            microphonePermissionState = currentPermission
            configureInputRouter(force: true)
        }
        if let ringClient {
            let mixedStats = SoundockAppRingClientGetMixedStats(ringClient)
            let clientState = SoundockAppRingClientGetState(ringClient)
            // A revoke/configure round trip can finish between timer ticks.
            // Connected -> Connected still needs a restart when the mapping changed.
            if controlObservation.update(
                state: clientState.rawValue, generation: mixedStats.generation
            ) {
                configureInputRouter()
            }
        }
        if SoundockCaptureRoutesChanged(captureRoutes) {
            configureInputRouter(force: true)
        }
        if let ringClient, SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientFailed {
            inputRouter.stop()
            SoundockCaptureRoutesStop(captureRoutes)
            _ = SoundockAppRingClientStart(ringClient)
        }
#if DEBUG
        recordDiagnostics()
#endif
    }

#if DEBUG
    private func recordDiagnostics() {
        var capture = SoundockCaptureDiagnosticsSnapshot()
        let captureAvailable = SoundockCaptureRoutesGetDiagnostics(captureRoutes, &capture)
        let clients: [[String: Any]] = withUnsafeBytes(of: capture.consumers.clients) { raw in
            Array(raw.bindMemory(to: SoundockConsumer.self).prefix(Int(capture.consumers.count))).map {
                ["client_id": $0.client_id, "pid": $0.pid, "incarnation": $0.incarnation]
            }
        }
        let processPIDs: [Int32] = withUnsafeBytes(of: capture.process_pids) { raw in
            Array(raw.bindMemory(to: Int32.self).prefix(Int(capture.process_count)))
        }
        let processObjects: [UInt32] = withUnsafeBytes(of: capture.process_object_ids) { raw in
            Array(raw.bindMemory(to: UInt32.self).prefix(Int(capture.process_count)))
        }
        let clientRings: [[String: Any]] = withUnsafeBytes(
            of: capture.app_to_driver_client_rings
        ) { raw in
            Array(
                raw.bindMemory(to: SoundockAppClientRingStats.self).prefix(
                    Int(capture.app_to_driver_client_ring_count)
                )
            ).map {
                [
                    "client_id": $0.client_id,
                    "pid": $0.pid,
                    "incarnation": $0.incarnation,
                    "ring": Self.ringMetrics($0.ring)
                ]
            }
        }
        var record: [String: Any] = [
            "source": "soundock-app",
            "unix_time": Date().timeIntervalSince1970,
            "capture_available": captureAvailable,
            "router_state": String(describing: inputRouterState),
            "generation": capture.consumers.generation,
            "revision": capture.consumers.revision,
            "clients": clients,
            "process_pids": processPIDs,
            "process_object_ids": processObjects,
            "process_tap": Self.metrics(capture.process_tap),
            "common_mix": Self.metrics(capture.common_mix),
            "tap_to_microphone_ring": Self.ringMetrics(capture.tap_to_microphone_ring),
            "app_to_driver_rings": Self.ringMetrics(capture.app_to_driver_rings),
            "app_to_driver_client_rings": clientRings
        ]
        if !selectedInputUID.isEmpty, let microphone = inputRouter.diagnosticsSnapshot() {
            record["physical_microphone"] = Self.metrics(microphone)
        }
        diagnosticsRecorder.append(record)
    }

    private static func metrics(_ value: SoundockRealtimeSnapshot) -> [String: Any] {
        let rms = value.analyzed_sample_count > 0
            ? sqrt(value.square_sum / Double(value.analyzed_sample_count)) : 0
        return [
            "callbacks": value.callback_count,
            "frames": value.frame_count,
            "host_time": value.host_time,
            "sample_time": value.sample_time,
            "callback_frames": value.callback_frames,
            "min_callback_frames": value.minimum_callback_frames,
            "max_callback_frames": value.maximum_callback_frames,
            "timestamp_flags": value.timestamp_flags,
            "peak": value.peak,
            "rms": rms,
            "analyzed_samples": value.analyzed_sample_count,
            "square_sum": value.square_sum,
            "last_callback_peak": value.callback_peak,
            "last_callback_rms": value.callback_rms,
            "clipped_samples": value.clipped_sample_count,
            "nonfinite_samples": value.nonfinite_sample_count,
            "silent_frames": value.silent_frame_count,
            "max_silent_run_frames": value.maximum_silent_run_frames,
            "large_sample_deltas": value.large_sample_delta_count,
            "max_sample_delta": value.maximum_sample_delta,
            "timestamp_discontinuities": value.sample_time_discontinuity_count,
            "max_timestamp_error_frames": value.maximum_sample_time_error,
            "host_time_regressions": value.host_time_regression_count
        ]
    }

    private static func ringMetrics(_ value: SoundockAppRingStats) -> [String: Any] {
        [
            "generation": value.generation,
            "fill_frames": value.fill_frames,
            "underrun_frames": value.underrun_frames,
            "overrun_frames": value.overrun_frames,
            "discarded_frames": value.discarded_frames,
            "write_frame_index": value.write_frame_index,
            "read_frame_index": value.read_frame_index
        ]
    }
#endif

    private func configureInputRouter(force: Bool = false) {
        guard let ringClient else { return }
        // Reconfiguration needs a coherent non-RT snapshot, not a best-effort
        // statistics read that can miss the callback gate under contention.
        var consumers = SoundockConsumerSnapshot()
        let generation = SoundockAppRingClientCopyConsumers(ringClient, &consumers)
            ? consumers.generation : 0
        if !force, driverInstalled, activeInputUID == selectedInputUID,
           activeCaptureMode == captureMode, hasConfiguredRoutes,
           activeGeneration == generation { return }
        let sourceChanged = hasConfiguredRoutes &&
            (force || activeInputUID != selectedInputUID || activeCaptureMode != captureMode)
        if sourceChanged && activeGeneration == generation {
            // Revoke delivery before draining/stopping sources.
            _ = SoundockAppRingClientRequestGenerationReset(ringClient)
        }
        removeInputPropertyListener()
        inputRouter.stop()
        SoundockCaptureRoutesStop(captureRoutes)
        hasConfiguredRoutes = false
        systemAudioCaptureFailureFlags = 0
        systemAudioCaptureLastError = noErr
        inputRouterState = .stopped
        guard driverInstalled else { return }
        guard SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientConnected else {
            inputRouterState = .connecting
            return
        }
        let wantsMicrophone = !selectedInputUID.isEmpty
        microphonePermissionState = wantsMicrophone ? Self.microphonePermission() : .notRequired
        if wantsMicrophone && microphonePermissionState != .authorized {
            // Selected but unavailable microphone is a failed route, not a silent fallback.
            if microphonePermissionState == .notDetermined && !microphonePermissionRequestInFlight {
                microphonePermissionRequestInFlight = true
                AVCaptureDevice.requestAccess(for: .audio) { [weak self] _ in
                    Task { @MainActor in
                        self?.microphonePermissionRequestInFlight = false
                        self?.configureInputRouter(force: true)
                    }
                }
            }
            inputRouterState = .permissionDenied
            return
        }
        do {
            let ready = SoundockCaptureRoutesConfigure(
                captureRoutes, wantsMicrophone, captureMode == .allSystemAudio)
            systemAudioCaptureFailureFlags = SoundockCaptureRoutesGetFailureFlags(captureRoutes)
            systemAudioCaptureLastError = SoundockCaptureRoutesGetLastError(captureRoutes)
            if ready && consumers.count > 0 && wantsMicrophone {
                guard let device = inputDevices.first(where: { $0.uid == selectedInputUID }),
                      let deviceID = try service.prepareMVPInput(device) else {
                    throw AudioInputRouterError.unsupportedFormat("48 kHz入力が必要です。")
                }
                // AUHAL emits normalized microphone PCM. C adds the common
                // active-consumer mix and fans identical PCM out to all clients.
                try inputRouter.start(deviceID: deviceID,
                    inputChannels: UInt32(device.inputChannels),
                    writer: SoundockCaptureRoutesWriteMicrophone,
                    writerContext: UnsafeMutableRawPointer(captureRoutes))
                installInputPropertyListener(deviceID: deviceID)
            } else {
                inputRouter.stop()
            }
            activeInputUID = selectedInputUID
            activeCaptureMode = captureMode
            activeGeneration = generation
            hasConfiguredRoutes = true
            inputRouterState = ready ? .running : .unavailable("システム音声または入力processを利用できません。")
        } catch {
            inputRouter.stop()
            SoundockCaptureRoutesStop(captureRoutes)
            _ = SoundockAppRingClientRequestGenerationReset(ringClient)
            inputRouterState = .failed(error.localizedDescription)
            errorMessage = error.localizedDescription
        }
    }

    private static func microphonePermission() -> MicrophonePermissionState {
        switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized: return .authorized
        case .denied: return .denied
        case .restricted: return .restricted
        case .notDetermined: return .notDetermined
        @unknown default: return .restricted
        }
    }

    var systemAudioCaptureFailureMessage: String? {
        let flags = systemAudioCaptureFailureFlags
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS != 0 {
            return "システム音声の入力processを解決できない登録があります。古いHAL登録は自動的に掃除されます。残る場合は対象アプリとSoundockアプリを再起動してください。"
        }
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP != 0 {
            // There is no public preflight API for kTCCServiceAudioCapture.
            // Do not use CGPreflightScreenCaptureAccess here: Screen Recording
            // is a different TCC service and would produce a false warning.
            return "システム音声tapを開始できません（OSStatus \(systemAudioCaptureLastError)）。システム設定のシステムオーディオ録音許可も確認してください。"
        }
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION != 0 {
            return "システム音声用のrouteを作成できません。Soundockアプリを再起動してください。"
        }
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_MAPPING != 0 {
            return "音声routeの共有メモリを準備できません。Soundockアプリを再起動してください。"
        }
        return nil
    }

    private func selectFallbacksIfNeeded() {
        if !selectedInputUID.isEmpty,
           !inputDevices.contains(where: { $0.uid == selectedInputUID }) {
            selectedInputUID = ""
        }
    }
}
