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

struct AudioRouteSelection {
    let inputUID: String
    let captureAll: Bool
    let driverInstalled: Bool
    let permissionGranted: Bool
    let retryRevision: UInt64
}

struct AudioRouteStatus {
    var state: AudioInputRouterState = .stopped
    var failureFlags: UInt32 = 0
    var lastError: OSStatus = noErr
    var inputDeviceID: AudioDeviceID = kAudioObjectUnknown
    var inputSampleRate = 0.0
#if DEBUG
    var capture = SoundockCaptureDiagnosticsSnapshot()
    var captureAvailable = false
    var microphone: SoundockRealtimeSnapshot?
#endif
}

// All lifecycle calls run on RouterViewModel's serial route queue. The UI never
// waits for HAL device creation, source teardown or the microphone worker.
final class AudioRouteController: @unchecked Sendable {
    // Sendable is unchecked because these resources are confined to routeQueue.
    private let queue: DispatchQueue
    private let resolveInput: (String) throws -> SoundockInputConfiguration?
    private let inputRouter = AudioInputRouter()
    private var ringClient = SoundockAppRingClientCreate()
    private var captureRoutes: OpaquePointer?
    private var activeInput: SoundockInputConfiguration?
    private var activeCaptureAll = true
    private var activeGeneration: UInt64 = 0
    private var activeRevision: UInt64 = 0
    private var configured = false
    private var retryAfter = 0.0
    private var retryRevision: UInt64 = 0
    private var failureGate = SoundockInputFailureGate()
    private var inputFailureMessage = ""
    private var status = AudioRouteStatus()

    init(queue: DispatchQueue,
         resolveInput: @escaping (String) throws -> SoundockInputConfiguration? = {
             try AudioDeviceService().inputConfiguration(forUID: $0)
         }) {
        self.queue = queue
        self.resolveInput = resolveInput
        captureRoutes = SoundockCaptureRoutesCreate(ringClient)
    }

    func shutdown() {
        dispatchPrecondition(condition: .onQueue(queue))
        inputRouter.stop()
        SoundockCaptureRoutesDestroy(captureRoutes)
        captureRoutes = nil
        SoundockAppRingClientDestroy(ringClient)
        ringClient = nil
    }

    func start() {
        dispatchPrecondition(condition: .onQueue(queue))
        _ = SoundockAppRingClientStart(ringClient)
    }

    private func stop(revoke: Bool) {
        if revoke && configured {
            // Invalidate once before draining the old producer, never in a
            // recurring failure handler. A new mapping arrives asynchronously.
            _ = SoundockAppRingClientRequestGenerationReset(ringClient)
        }
        inputRouter.stop()
        SoundockCaptureRoutesStop(captureRoutes)
        configured = false
    }

    func update(_ selection: AudioRouteSelection) -> AudioRouteStatus {
        dispatchPrecondition(condition: .onQueue(queue))
        if retryRevision != selection.retryRevision {
            retryRevision = selection.retryRevision
            failureGate.clear()
        }
        updateRoutes(selection)
#if DEBUG
        status.captureAvailable = SoundockCaptureRoutesGetDiagnostics(captureRoutes, &status.capture)
        status.microphone = inputRouter.diagnosticsSnapshot()
#endif
        return status
    }

    private func updateRoutes(_ selection: AudioRouteSelection) {
        guard let ringClient else {
            status.state = .unavailable("音声の共有メモリを作成できません。")
            return
        }
        guard selection.driverInstalled else {
            stop(revoke: true)
            status = AudioRouteStatus()
            return
        }
        guard selection.permissionGranted else {
            stop(revoke: true)
            failureGate.clear()
            status.state = .permissionDenied
            return
        }
        var consumers = SoundockConsumerSnapshot()
        guard SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientConnected,
              SoundockAppRingClientCopyConsumers(ringClient, &consumers) else {
            stop(revoke: false)
            if SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientFailed {
                _ = SoundockAppRingClientStart(ringClient)
            }
            status.state = .connecting
            return
        }

        var input: SoundockInputConfiguration?
        do {
            if !selection.inputUID.isEmpty {
                input = try resolveInput(selection.inputUID)
                guard input != nil else {
                    throw AudioInputRouterError.unsupportedFormat("マイクが接続されていません")
                }
            }
        } catch {
            stop(revoke: true)
            status.state = .failed(error.localizedDescription)
            return
        }
        status.inputDeviceID = input?.deviceID ?? kAudioObjectUnknown
        status.inputSampleRate = input?.sampleRate ?? 0
        if let input, !failureGate.allows(input, now: ProcessInfo.processInfo.systemUptime) {
            status.state = .failed(inputFailureMessage)
            return
        }
        if let error = inputRouter.conversionError, let activeInput {
            failureGate.record(activeInput)
            inputFailureMessage = error
            stop(revoke: true)
            status.state = .failed(error)
            return
        }
        let sameSource = activeInput == input && activeCaptureAll == selection.captureAll
        if configured && sameSource && activeGeneration == consumers.generation {
            // A transient tap failure may retry, but device-list notifications
            // caused by our own aggregate must not accelerate that retry.
            if ProcessInfo.processInfo.systemUptime < retryAfter && activeRevision == consumers.revision { return }
            if !SoundockCaptureRoutesChanged(captureRoutes) { return }
        }
        if configured && status.state == .running && activeGeneration == consumers.generation {
            stop(revoke: true)
            status.state = .connecting
            return
        }
        stop(revoke: false)
        status.failureFlags = 0
        status.lastError = noErr
        do {
            if let input {
                guard input.isAlive else {
                    throw AudioInputRouterError.unsupportedFormat("マイクが接続されていません")
                }
                guard input.sampleRate.isFinite && input.sampleRate > 0 else {
                    throw AudioInputRouterError.unsupportedFormat("入力のサンプルレートを取得できません")
                }
                guard input.channels == 1 || input.channels == 2 else {
                    throw AudioInputRouterError.unsupportedFormat("1または2チャンネルの入力が必要です")
                }
                if consumers.count > 0 {
                    try inputRouter.prepare(
                        deviceID: input.deviceID, inputChannels: UInt32(input.channels),
                        sampleRate: input.sampleRate, writer: SoundockCaptureRoutesWriteMicrophone,
                        writerContext: UnsafeMutableRawPointer(captureRoutes))
                }
            }
            let ready = SoundockCaptureRoutesConfigure(
                captureRoutes, input != nil, selection.captureAll)
            status.failureFlags = SoundockCaptureRoutesGetFailureFlags(captureRoutes)
            status.lastError = SoundockCaptureRoutesGetLastError(captureRoutes)
            if ready && consumers.count > 0 && input != nil {
                try inputRouter.start()
            } else {
                inputRouter.stop()
            }
            activeInput = input
            activeCaptureAll = selection.captureAll
            activeGeneration = consumers.generation
            activeRevision = consumers.revision
            configured = true
            failureGate.clear()
            retryAfter = ready ? 0 : ProcessInfo.processInfo.systemUptime + 5
            status.state = ready ? .running : .unavailable("システム音声または入力processを利用できません。")
        } catch {
            if let input {
                let permanent: Bool
                if case AudioInputRouterError.coreAudio = error { permanent = false }
                else { permanent = true }
                failureGate.record(input, permanent: permanent, now: ProcessInfo.processInfo.systemUptime)
            }
            inputFailureMessage = error.localizedDescription
            stop(revoke: false)
            status.state = .failed(error.localizedDescription)
            NSLog("Soundock microphone configuration failed: %@ (%@)",
                error.localizedDescription, String(describing: error))
        }
    }
}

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
            selectionRevision &+= 1
            defaults.set(selectedInputUID, forKey: Keys.inputUID)
            if !isRefreshingDevices { configureInputRouter() }
        }
    }
    @Published var captureMode: CaptureMode {
        didSet {
            selectionRevision &+= 1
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
    private let routeController: AudioRouteController
    private let routeQueue = DispatchQueue(label: "com.kskwtnk.soundock.routes", qos: .userInitiated)
    private var configurationInFlight = false
    private var configurationPending = false
    private var selectionRevision: UInt64 = 0
    private var deviceListListener: AudioObjectPropertyListenerBlock?
    private var inputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var microphonePermissionRequestInFlight = false
    private var refreshTimer: AnyCancellable?
    private var isRefreshingDevices = false
#if DEBUG
    private let diagnosticsRecorder = DebugDiagnosticsRecorder()
#endif

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        routeController = AudioRouteController(queue: routeQueue)
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        captureMode = CaptureMode(rawValue: defaults.string(forKey: Keys.captureMode) ?? "")
            ?? .allSystemAudio
        let controller = routeController
        routeQueue.async { controller.start() }
        refresh()
        installDeviceListListener()
        refreshTimer = Timer.publish(every: 1, on: .main, in: .common)
            .autoconnect()
            .sink { [weak self] _ in self?.refreshRouterStatus() }
    }

    deinit {
        let controller = routeController
        routeQueue.async { controller.shutdown() }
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
            let inputs = all.filter { $0.inputChannels > 0 }
            let installed = service.virtualDeviceIsInstalled()
            if inputDevices != inputs { inputDevices = inputs }
            if driverInstalled != installed { driverInstalled = installed }
            isRefreshingDevices = true
            selectFallbacksIfNeeded()
            isRefreshingDevices = false
            if forceInputReconfigure || previousInputs != inputDevices ||
                previousDriverInstalled != driverInstalled {
                configureInputRouter()
            }
        } catch {
            isRefreshingDevices = false
            let message = error.localizedDescription
            if errorMessage != message { errorMessage = message }
        }
    }

    func refreshRouterStatus() {
        configureInputRouter()
    }

#if DEBUG
    private func recordDiagnostics(_ status: AudioRouteStatus) {
        let capture = status.capture
        let captureAvailable = status.captureAvailable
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
            "input_uid": selectedInputUID,
            "input_sample_rate": status.inputSampleRate,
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
        if !selectedInputUID.isEmpty, let microphone = status.microphone {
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

    private func configureInputRouter() {
        let permission = selectedInputUID.isEmpty ? MicrophonePermissionState.notRequired : Self.microphonePermission()
        if microphonePermissionState != permission { microphonePermissionState = permission }
        if microphonePermissionState == .notDetermined && !microphonePermissionRequestInFlight {
            microphonePermissionRequestInFlight = true
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] _ in
                Task { @MainActor in
                    self?.microphonePermissionRequestInFlight = false
                    self?.configureInputRouter()
                }
            }
        }
        let selection = AudioRouteSelection(
            inputUID: selectedInputUID, captureAll: captureMode == .allSystemAudio,
            driverInstalled: driverInstalled,
            permissionGranted: selectedInputUID.isEmpty || microphonePermissionState == .authorized,
            retryRevision: selectionRevision)
        guard !configurationInFlight else {
            configurationPending = true
            return
        }
        configurationInFlight = true
        configurationPending = false
        let controller = routeController
        routeQueue.async { [weak self] in
            let status = controller.update(selection)
            Task { @MainActor [weak self] in
                guard let self else { return }
                self.configurationInFlight = false
                if self.configurationPending {
                    self.configureInputRouter()
                    return
                }
                self.applyVisibleRouteStatus(status)
                if self.monitoredInputDeviceID != status.inputDeviceID {
                    self.removeInputPropertyListener()
                    if status.inputDeviceID != kAudioObjectUnknown {
                        self.installInputPropertyListener(deviceID: status.inputDeviceID)
                    }
                }
#if DEBUG
                self.recordDiagnostics(status)
#endif
            }
        }
    }

    // Menu tracking must not be interrupted by unchanged polling results.
    func applyVisibleRouteStatus(_ status: AudioRouteStatus) {
        if inputRouterState != status.state { inputRouterState = status.state }
        if systemAudioCaptureFailureFlags != status.failureFlags {
            systemAudioCaptureFailureFlags = status.failureFlags
        }
        if systemAudioCaptureLastError != status.lastError {
            systemAudioCaptureLastError = status.lastError
        }
        let message: String?
        if case let .failed(reason) = status.state { message = reason }
        else { message = nil }
        if errorMessage != message { errorMessage = message }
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
