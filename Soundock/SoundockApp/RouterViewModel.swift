import AVFoundation
import Combine
import CoreAudio
import Foundation

@MainActor
final class RouterViewModel: ObservableObject {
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
    @Published private(set) var mixedUnderrunFrames: UInt64 = 0
    @Published private(set) var mixedOverrunFrames: UInt64 = 0
    @Published private(set) var mixedRingFillFrames: UInt64 = 0
    @Published private(set) var mixedRingGeneration: UInt64 = 0
    @Published private(set) var mixedWriteFrameIndex: UInt64 = 0
    @Published private(set) var mixedReadFrameIndex: UInt64 = 0
    @Published private(set) var mixedDiscardedFrames: UInt64 = 0
    @Published private(set) var tapStateText = "Stopped"
    @Published private(set) var systemAudioCaptureUnavailable = false
    @Published private(set) var tapRingFillFrames: UInt64 = 0
    @Published private(set) var tapRingOverrunFrames: UInt64 = 0
    @Published private(set) var inputCallbackCount: UInt64 = 0
    @Published private(set) var inputCallbackFrames: UInt64 = 0
    @Published private(set) var tapCallbackCount: UInt64 = 0
    @Published private(set) var tapCallbackFrames: UInt64 = 0
    @Published private(set) var driverConnectionDescription = "未確認"
    private var driverReadyGeneration: UInt64 = .max
    @Published private(set) var controlConnectionState = "Stopped"
    @Published private(set) var diagnosticsRecording = false
    @Published private(set) var diagnosticsFilePath = ""
    @Published private(set) var errorMessage: String?

    @Published var selectedInputUID: String {
        didSet {
            defaults.set(selectedInputUID, forKey: Keys.inputUID)
            if !isRefreshingDevices { configureInputRouter() }
        }
    }
    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
    }

    private let defaults: UserDefaults
    private let service = AudioDeviceService()
    private let inputRouter = AudioInputRouter()
    private let ringClient: OpaquePointer?
    private let tapRing: OpaquePointer?
    private let systemTap: OpaquePointer?
    private let diagnosticsRecorder = SoundockDiagnosticsRecorder()
    private var deviceListListener: AudioObjectPropertyListenerBlock?
    private var inputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var microphonePermissionRequestInFlight = false
    private var controlObservation = SoundockControlObservation(
        state: kSoundockAppRingClientStopped.rawValue
    )
    private var isRefreshingDevices = false
    private var activeInputUID = ""
    private var activeVirtualInputConsumerSignature: UInt64 = 0
    private var activeGlobalTap = false
    private var generationResetPending = false
    private var previousMixedGeneration: UInt64 = 0
    private var previousMixedReadIndex: UInt64 = 0
    private var mixedConsumerActive = false
    private var diagnosticsLastHealthy: Bool?
    private var diagnosticsReconnectCount: UInt64 = 0
    private var diagnosticsLastDisconnectReason = ""
    private var diagnosticsSilenceStartedNs: UInt64 = 0
    private var diagnosticsLastRecoveryNs: UInt64 = 0

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        ringClient = SoundockAppRingClientCreate()
        let createdTapRing = SoundockTapRingCreate(16_384)
        tapRing = createdTapRing
        systemTap = SoundockSystemTapCreate(createdTapRing, 4096)
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        updateMixerSources(systemEnabled: false, microphoneEnabled: false)
        if let ringClient {
            _ = SoundockAppRingClientStart(ringClient)
        }
        refresh()
        installDeviceListListener()
    }

    deinit {
        diagnosticsRecorder.stop()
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
        SoundockSystemTapDestroy(systemTap)
        SoundockTapRingDestroy(tapRing)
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
        var mixedStats = SoundockAppRingStats()
        var tapStats = SoundockAppRingStats()
        let currentPermission = selectedInputUID.isEmpty
            ? MicrophonePermissionState.notRequired
            : Self.microphonePermission()
        if currentPermission != microphonePermissionState {
            microphonePermissionState = currentPermission
            configureInputRouter()
        }
        if let ringClient {
            mixedStats = SoundockAppRingClientGetMixedStats(ringClient)
            mixedUnderrunFrames = mixedStats.underrun_frames
            mixedOverrunFrames = mixedStats.overrun_frames
            mixedRingFillFrames = mixedStats.fill_frames
            mixedRingGeneration = mixedStats.generation
            mixedWriteFrameIndex = mixedStats.write_frame_index
            mixedReadFrameIndex = mixedStats.read_frame_index
            mixedDiscardedFrames = mixedStats.discarded_frames
            mixedConsumerActive = mixedStats.generation != 0 &&
                mixedStats.generation == previousMixedGeneration &&
                mixedStats.read_frame_index > previousMixedReadIndex
            previousMixedGeneration = mixedStats.generation
            previousMixedReadIndex = mixedStats.read_frame_index
            if let tapRing {
                tapStats = SoundockTapRingGetStats(tapRing)
                tapRingFillFrames = tapStats.fill_frames
                tapRingOverrunFrames = tapStats.overrun_frames
            }
            if let inputClock = inputRouter.realtimeSnapshot() {
                inputCallbackCount = inputClock.callback_count
                inputCallbackFrames = inputClock.frame_count
            } else {
                inputCallbackCount = 0
                inputCallbackFrames = 0
            }
            var tapClock = SoundockRealtimeSnapshot()
            if SoundockSystemTapGetRealtimeSnapshot(systemTap, &tapClock) {
                tapCallbackCount = tapClock.callback_count
                tapCallbackFrames = tapClock.frame_count
            } else {
                tapCallbackCount = 0
                tapCallbackFrames = 0
            }
            driverReadyGeneration = SoundockAppRingClientGetDriverReadyGeneration(ringClient)
            if driverReadyGeneration == .max {
                driverConnectionDescription = "未確認（接続待ち、または旧helper）"
            } else if driverReadyGeneration == 0 {
                driverConnectionDescription = "共有メモリの接続待ち"
            } else if driverReadyGeneration == mixedStats.generation {
                driverConnectionDescription = "共有メモリ接続済み（世代 \(driverReadyGeneration)）"
            } else {
                driverConnectionDescription = "共有メモリの更新待ち"
            }
            let clientState = SoundockAppRingClientGetState(ringClient)
            switch clientState {
            case kSoundockAppRingClientStopped: controlConnectionState = "Stopped"
            case kSoundockAppRingClientConnecting: controlConnectionState = "Connecting"
            case kSoundockAppRingClientConnected: controlConnectionState = "Connected"
            default: controlConnectionState = "Failed"
            }
            // A revoke/configure round trip can finish between timer ticks.
            // Connected -> Connected still needs a restart when the mapping changed.
            if controlObservation.update(
                state: clientState.rawValue, generation: mixedStats.generation
            ) {
                configureInputRouter()
            }
        } else {
            mixedUnderrunFrames = 0
            mixedOverrunFrames = 0
            mixedRingFillFrames = 0
            mixedRingGeneration = 0
            controlConnectionState = "Failed"
            driverReadyGeneration = .max
            driverConnectionDescription = "未確認"
            mixedConsumerActive = false
            previousMixedGeneration = 0
            previousMixedReadIndex = 0
            inputCallbackCount = 0
            inputCallbackFrames = 0
            tapCallbackCount = 0
            tapCallbackFrames = 0
        }
        switch SoundockSystemTapGetState(systemTap) {
        case kSoundockSystemTapRunning:
            tapStateText = "Running"
        case kSoundockSystemTapUnavailable:
            tapStateText = "Unavailable"
            systemAudioCaptureUnavailable = true
        case kSoundockSystemTapFailed:
            tapStateText = "Failed (Core Audio \(SoundockSystemTapGetLastError(systemTap)))"
            systemAudioCaptureUnavailable = true
        default: tapStateText = "Stopped"
        }
        let consumerSignature = virtualInputConsumerSignature()
        if inputRouter.state == .running,
           activeGlobalTap && activeVirtualInputConsumerSignature != consumerSignature {
            configureInputRouter(force: true)
        }
        updateDiagnosticsConnectionState()
        appendDiagnosticSample(
            mixed: mixedStats,
            tap: tapStats
        )
    }

    func startDiagnostics() {
        do {
            let url = try diagnosticsRecorder.start()
            diagnosticsFilePath = url.path
            diagnosticsRecording = true
            diagnosticsLastHealthy = nil
            diagnosticsReconnectCount = 0
            diagnosticsLastDisconnectReason = ""
            diagnosticsSilenceStartedNs = 0
            diagnosticsLastRecoveryNs = 0
            refreshRouterStatus()
        } catch {
            diagnosticsRecording = false
            errorMessage = "診断の開始に失敗しました: \(error.localizedDescription)"
        }
    }

    func stopDiagnostics() {
        diagnosticsRecorder.stop()
        diagnosticsRecording = false
    }

    private func appendDiagnosticSample(
        mixed: SoundockAppRingStats,
        tap: SoundockAppRingStats
    ) {
        guard diagnosticsRecorder.isRecording else { return }

        let inputClock = inputRouter.realtimeSnapshot()
        var tapClockValue = SoundockRealtimeSnapshot()
        let tapClock = SoundockSystemTapGetRealtimeSnapshot(systemTap, &tapClockValue)
            ? tapClockValue : nil
        let inputTiming = diagnosticTiming(uid: selectedInputUID, scope: kAudioObjectPropertyScopeInput)

        var fields = [
            "5",
            diagnosticsRecorder.sessionID,
            ISO8601DateFormatter().string(from: Date()),
            String(DispatchTime.now().uptimeNanoseconds),
            controlConnectionState,
            String(describing: inputRouterState),
            tapStateText,
            selectedInputUID,
            "global",
            String(virtualInputConsumerCountDescription()),
            selectedInputUID.isEmpty ? "0" : "1",
            activeGlobalTap ? "1" : "0",
            mixedConsumerActive ? "1" : "0",
            String(diagnosticsReconnectCount),
            diagnosticsLastDisconnectReason,
            String(diagnosticsSilenceStartedNs),
            String(diagnosticsLastRecoveryNs)
        ]
        fields += timingFields(inputTiming)
        fields += ringFields(mixed, capacity: 16_384, valid: mixed.generation != 0)
        fields += ringFields(tap, capacity: 16_384, valid: tapStateText == "Running")
        fields += realtimeFields(inputClock)
        fields += realtimeFields(tapClock)
        fields += [driverReadyGeneration == .max ? "" : String(driverReadyGeneration)]

        do {
            try diagnosticsRecorder.append(fields)
        } catch {
            diagnosticsRecorder.stop()
            diagnosticsRecording = false
            errorMessage = "診断の書込みに失敗しました: \(error.localizedDescription)"
        }
    }

    private func diagnosticTiming(
        uid: String,
        scope: AudioObjectPropertyScope
    ) -> AudioDeviceTiming? {
        guard !uid.isEmpty,
              let deviceID = try? service.deviceID(forUID: uid) else { return nil }
        return try? service.diagnosticTiming(for: deviceID, scope: scope)
    }

    private func timingFields(_ timing: AudioDeviceTiming?) -> [String] {
        guard let timing else { return ["", "", "", ""] }
        return [
            String(format: "%.6f", timing.sampleRate),
            String(timing.bufferFrames),
            String(timing.latencyFrames),
            String(timing.safetyOffsetFrames)
        ]
    }

    private func ringFields(
        _ stats: SoundockAppRingStats,
        capacity: UInt64,
        valid: Bool
    ) -> [String] {
        [
            valid ? "1" : "0", String(stats.generation), String(capacity), String(stats.fill_frames),
            String(stats.underrun_frames), String(stats.overrun_frames),
            String(stats.write_frame_index), String(stats.read_frame_index),
            String(stats.discarded_frames)
        ]
    }

    private func realtimeFields(_ snapshot: SoundockRealtimeSnapshot?) -> [String] {
        guard let snapshot else { return ["0", "", "", "", "", "", ""] }
        return [
            "1", String(snapshot.callback_count), String(snapshot.frame_count),
            String(snapshot.host_time), String(format: "%.6f", snapshot.sample_time),
            String(snapshot.callback_frames), String(snapshot.timestamp_flags)
        ]
    }

    private func updateDiagnosticsConnectionState() {
        guard diagnosticsRecorder.isRecording else { return }
        let tapHealthy = activeGlobalTap
        let healthy = controlConnectionState == "Connected" &&
            driverReadyGeneration != 0 && driverReadyGeneration != .max &&
            driverReadyGeneration == mixedRingGeneration &&
            inputRouterState == .running && tapHealthy
        let now = DispatchTime.now().uptimeNanoseconds
        if let previous = diagnosticsLastHealthy, previous != healthy {
            if healthy {
                diagnosticsReconnectCount += 1
                diagnosticsLastRecoveryNs = now
            } else {
                diagnosticsSilenceStartedNs = now
                diagnosticsLastDisconnectReason =
                    "control=\(controlConnectionState);driver=\(driverConnectionDescription);input=\(inputRouterState)"
            }
        } else if diagnosticsLastHealthy == nil && !healthy {
            diagnosticsSilenceStartedNs = now
            diagnosticsLastDisconnectReason =
                "control=\(controlConnectionState);driver=\(driverConnectionDescription);input=\(inputRouterState)"
        }
        diagnosticsLastHealthy = healthy
    }

    private func configureInputRouter(force: Bool = false) {
        let consumerSignature = virtualInputConsumerSignature()
        if !force, activeInputUID == selectedInputUID, inputRouter.state == .running,
           activeGlobalTap,
           activeVirtualInputConsumerSignature == consumerSignature,
           let ringClient,
           SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientConnected {
            inputRouterState = .running
            return
        }
        let requiresFreshGeneration = activeGlobalTap || inputRouter.state == .running
        removeInputPropertyListener()
        // Disable the optional tap source before stopping the AUHAL. If a
        // final callback is already in flight, it can only contribute the
        // required microphone source during this transition.
        updateMixerSources(systemEnabled: false, microphoneEnabled: false)
        inputRouter.stop()
        SoundockSystemTapSetSystemOnlyWriter(systemTap, nil, nil, nil)
        SoundockSystemTapStop(systemTap)
        tapStateText = "Stopped"
        activeInputUID = ""
        activeVirtualInputConsumerSignature = 0
        activeGlobalTap = false
        inputRouterState = .stopped

        guard driverInstalled, let ringClient else { return }
        switch SoundockAppRingClientGetState(ringClient) {
        case kSoundockAppRingClientConnecting:
            inputRouterState = .connecting
            return
        case kSoundockAppRingClientConnected:
            break
        default:
            inputRouterState = .disconnected
            return
        }
        if requiresFreshGeneration && !generationResetPending {
            guard SoundockAppRingClientRequestGenerationReset(ringClient) else {
                inputRouterState = .disconnected
                errorMessage = "仮想入力の世代更新に失敗しました。"
                return
            }
            generationResetPending = true
            inputRouterState = .connecting
            return
        }
        if generationResetPending {
            generationResetPending = false
        }
        let wantsMicrophone = !selectedInputUID.isEmpty
        microphonePermissionState = wantsMicrophone ? Self.microphonePermission() : .notRequired
        if wantsMicrophone, microphonePermissionState == .notDetermined,
           !microphonePermissionRequestInFlight {
            microphonePermissionRequestInFlight = true
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] _ in
                Task { @MainActor in
                    self?.microphonePermissionRequestInFlight = false
                    self?.configureInputRouter()
                }
            }
        }
        let microphoneAvailable = wantsMicrophone && microphonePermissionState == .authorized
        let useSystemOnlyWriter = !microphoneAvailable

        do {
            if useSystemOnlyWriter {
                try inputRouter.startSystemOnly()
                SoundockSystemTapSetSystemOnlyWriter(
                    systemTap,
                    SoundockAppRingClientWriteFrames,
                    UnsafeMutableRawPointer(ringClient),
                    inputRouter.systemOnlyMixerControl()
                )
            }

            var globalTapIsRunning = false
            if #available(macOS 14.2, *) {
                if SoundockSystemTapStartGlobalExcludingVirtualInputConsumers(
                    systemTap, AudioDeviceService.virtualDeviceUID
                ) {
                    globalTapIsRunning = SoundockSystemTapGetState(systemTap) ==
                        kSoundockSystemTapRunning
                    tapStateText = globalTapIsRunning ? "Running" : "Stopped"
                }
            } else {
                tapStateText = "Unavailable"
            }

            guard globalTapIsRunning else {
                systemAudioCaptureUnavailable = true
                SoundockSystemTapSetSystemOnlyWriter(systemTap, nil, nil, nil)
                if microphoneAvailable {
                    try startMicrophoneOnly(ringClient)
                } else {
                    inputRouter.stop()
                    inputRouterState = .unavailable(
                        "macOS 14.2以降とシステムオーディオ録音のアクセス許可が必要です。"
                    )
                }
                if #available(macOS 14.2, *) {
                    errorMessage = "システム音声の取得にはシステムオーディオ録音のアクセス許可が必要です。"
                }
                return
            }

            updateMixerSources(systemEnabled: true, microphoneEnabled: microphoneAvailable)
            systemAudioCaptureUnavailable = false
            if microphoneAvailable {
                try startMicrophone(ringClient)
            }
            activeInputUID = microphoneAvailable ? selectedInputUID : ""
            activeVirtualInputConsumerSignature = consumerSignature
            activeGlobalTap = true
            inputRouterState = inputRouter.state
        } catch {
            SoundockSystemTapSetSystemOnlyWriter(systemTap, nil, nil, nil)
            SoundockSystemTapStop(systemTap)
            updateMixerSources(systemEnabled: false, microphoneEnabled: false)
            inputRouter.stop()
            inputRouterState = inputRouter.state
            errorMessage = error.localizedDescription
        }
    }

    private func updateMixerSources(systemEnabled: Bool, microphoneEnabled: Bool) {
        inputRouter.setSources(
            systemEnabled: systemEnabled,
            microphoneEnabled: microphoneEnabled
        )
    }

    private func startMicrophone(_ ringClient: OpaquePointer) throws {
        guard let device = inputDevices.first(where: { $0.uid == selectedInputUID }),
              let deviceID = try service.prepareMVPInput(device), let tapRing else {
            throw AudioInputRouterError.unsupportedFormat(
                "48 kHzのモノラルまたはステレオ入力が必要です。"
            )
        }
        try inputRouter.start(
            deviceUID: selectedInputUID,
            writer: SoundockAppRingClientWriteFrames,
            writerContext: UnsafeMutableRawPointer(ringClient),
            systemReader: SoundockTapRingReadFrames,
            systemReaderContext: UnsafeMutableRawPointer(tapRing),
            deviceService: service
        )
        installInputPropertyListener(deviceID: deviceID)
    }

    private func startMicrophoneOnly(_ ringClient: OpaquePointer) throws {
        updateMixerSources(systemEnabled: false, microphoneEnabled: true)
        try startMicrophone(ringClient)
        activeInputUID = selectedInputUID
    }

    private func virtualInputConsumerSignature() -> UInt64 {
        AudioDeviceService.virtualDeviceUID.withCString {
            SoundockSystemTapVirtualInputConsumerSignature($0)
        }
    }

    private func virtualInputConsumerCountDescription() -> String {
        activeGlobalTap ? "auto" : ""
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

    private func selectFallbacksIfNeeded() {
        if !selectedInputUID.isEmpty,
           !inputDevices.contains(where: { $0.uid == selectedInputUID }) {
            selectedInputUID = ""
        }
    }
}
