import AVFoundation
import AppKit
import Combine
import CoreAudio
import Foundation

@MainActor
final class RouterViewModel: ObservableObject {
    struct ConferenceApp: Identifiable, Hashable {
        let bundleID: String
        let name: String
        let pid: pid_t
        var id: String { bundleID }
    }
    enum MicrophonePermissionState: String {
        case notDetermined = "Not determined"
        case authorized = "Authorized"
        case denied = "Denied"
        case restricted = "Restricted"
    }

    @Published private(set) var inputDevices: [AudioDevice] = []
    @Published private(set) var outputDevices: [AudioDevice] = []
    @Published private(set) var driverInstalled = false
    @Published private(set) var outputRouterState: AudioOutputRouterState = .stopped
    @Published private(set) var inputRouterState: AudioInputRouterState = .stopped
    @Published private(set) var microphonePermissionState: MicrophonePermissionState = .notDetermined
    @Published private(set) var outputUnderrunFrames: UInt64 = 0
    @Published private(set) var outputOverrunFrames: UInt64 = 0
    @Published private(set) var outputRingFillFrames: UInt64 = 0
    @Published private(set) var outputRingGeneration: UInt64 = 0
    @Published private(set) var mixedUnderrunFrames: UInt64 = 0
    @Published private(set) var mixedOverrunFrames: UInt64 = 0
    @Published private(set) var mixedRingFillFrames: UInt64 = 0
    @Published private(set) var mixedRingGeneration: UInt64 = 0
    @Published private(set) var mixedWriteFrameIndex: UInt64 = 0
    @Published private(set) var mixedReadFrameIndex: UInt64 = 0
    @Published private(set) var mixedDiscardedFrames: UInt64 = 0
    @Published private(set) var systemFanoutUnderrunFrames: UInt64 = 0
    @Published private(set) var systemFanoutOverrunFrames: UInt64 = 0
    @Published private(set) var systemFanoutFillFrames: UInt64 = 0
    @Published private(set) var tapApps: [ConferenceApp] = []
    @Published private(set) var tapStateText = "Stopped"
    @Published private(set) var tapRingFillFrames: UInt64 = 0
    @Published private(set) var tapRingOverrunFrames: UInt64 = 0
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
    @Published var selectedOutputUID: String {
        didSet {
            defaults.set(selectedOutputUID, forKey: Keys.outputUID)
            if !isRefreshingDevices { configureOutputRouter() }
        }
    }
    @Published var systemAudioEnabled: Bool {
        didSet {
            defaults.set(systemAudioEnabled, forKey: Keys.systemAudioEnabled)
            updateMixerSources()
        }
    }
    @Published var microphoneEnabled: Bool {
        didSet {
            defaults.set(microphoneEnabled, forKey: Keys.microphoneEnabled)
            updateMixerSources()
        }
    }
    @Published var conferenceTapEnabled: Bool {
        didSet {
            defaults.set(conferenceTapEnabled, forKey: Keys.conferenceTapEnabled)
            configureInputRouter(force: true)
        }
    }
    @Published var selectedConferenceBundleID: String {
        didSet {
            defaults.set(selectedConferenceBundleID, forKey: Keys.conferenceBundleID)
            if conferenceTapEnabled { configureInputRouter(force: true) }
        }
    }

    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
        static let outputUID = "selectedPhysicalOutputUID"
        static let systemAudioEnabled = "systemAudioEnabled"
        static let microphoneEnabled = "microphoneEnabled"
        static let conferenceTapEnabled = "conferenceTapEnabled"
        static let conferenceBundleID = "conferenceBundleID"
    }

    private let defaults: UserDefaults
    private let service = AudioDeviceService()
    private let outputRouter = AudioOutputRouter()
    private let inputRouter = AudioInputRouter()
    private let ringClient: OpaquePointer?
    private let tapRing: OpaquePointer?
    private let systemTap: OpaquePointer?
    private let diagnosticsRecorder = SoundockDiagnosticsRecorder()
    private var deviceListListener: AudioObjectPropertyListenerBlock?
    private var outputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredOutputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var inputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var microphonePermissionRequestInFlight = false
    private var lastControlClientState = kSoundockAppRingClientStopped
    private var isRefreshingDevices = false
    private var activeInputUID = ""
    private var activeOutputUID = ""
    private var activeConferenceBundleID = ""
    private var activeConferencePID: pid_t = 0
    private var activeConferenceTapEnabled = false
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
        selectedOutputUID = defaults.string(forKey: Keys.outputUID) ?? ""
        systemAudioEnabled = defaults.object(forKey: Keys.systemAudioEnabled) as? Bool ?? true
        microphoneEnabled = defaults.object(forKey: Keys.microphoneEnabled) as? Bool ?? true
        conferenceTapEnabled = defaults.object(forKey: Keys.conferenceTapEnabled) as? Bool ?? false
        selectedConferenceBundleID = defaults.string(forKey: Keys.conferenceBundleID) ?? ""
        updateMixerSources()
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
        if let outputPropertyListener,
           monitoredOutputDeviceID != AudioDeviceID(kAudioObjectUnknown) {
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
                    mScope: kAudioObjectPropertyScopeOutput,
                    mElement: kAudioObjectPropertyElementMain
                )
            ]
            for index in addresses.indices {
                AudioObjectRemovePropertyListenerBlock(
                    monitoredOutputDeviceID,
                    &addresses[index],
                    .main,
                    outputPropertyListener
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
        outputRouter.stop()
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
            errorMessage = "Registering the audio device listener failed (Core Audio status \(status))."
        }
    }

    private static var outputPropertyAddresses: [AudioObjectPropertyAddress] {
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
                mScope: kAudioObjectPropertyScopeOutput,
                mElement: kAudioObjectPropertyElementMain
            )
        ]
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

    private func removeOutputPropertyListener() {
        guard let outputPropertyListener,
              monitoredOutputDeviceID != AudioDeviceID(kAudioObjectUnknown) else { return }
        var addresses = Self.outputPropertyAddresses
        for index in addresses.indices {
            AudioObjectRemovePropertyListenerBlock(
                monitoredOutputDeviceID,
                &addresses[index],
                .main,
                outputPropertyListener
            )
        }
        self.outputPropertyListener = nil
        monitoredOutputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    }

    private func installOutputPropertyListener(deviceID: AudioDeviceID) {
        removeOutputPropertyListener()
        let listener: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
            Task { @MainActor in
                self?.refresh(forceOutputReconfigure: true)
            }
        }
        var addresses = Self.outputPropertyAddresses
        var installedCount = 0
        for index in addresses.indices {
            let status = AudioObjectAddPropertyListenerBlock(
                deviceID,
                &addresses[index],
                .main,
                listener
            )
            guard status == noErr else {
                for installedIndex in 0..<installedCount {
                    AudioObjectRemovePropertyListenerBlock(
                        deviceID,
                        &addresses[installedIndex],
                        .main,
                        listener
                    )
                }
                return
            }
            installedCount += 1
        }
        monitoredOutputDeviceID = deviceID
        outputPropertyListener = listener
    }

    func refresh(
        forceInputReconfigure: Bool = false,
        forceOutputReconfigure: Bool = false
    ) {
        do {
            let previousInputs = inputDevices
            let previousOutputs = outputDevices
            let previousDriverInstalled = driverInstalled
            let all = try service.devices()
            refreshTapApps()
            inputDevices = all.filter { $0.inputChannels > 0 }
            outputDevices = all.filter { $0.outputChannels > 0 }
            driverInstalled = service.virtualDeviceIsInstalled()
            errorMessage = nil
            isRefreshingDevices = true
            selectFallbacksIfNeeded()
            isRefreshingDevices = false
            if forceOutputReconfigure || previousOutputs != outputDevices ||
                previousDriverInstalled != driverInstalled || activeOutputUID != selectedOutputUID {
                configureOutputRouter(force: forceOutputReconfigure)
            }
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
        var systemStats = SoundockAppRingStats()
        var mixedStats = SoundockAppRingStats()
        var fanoutStats = SoundockAppRingStats()
        var tapStats = SoundockAppRingStats()
        let currentPermission = Self.microphonePermission()
        if currentPermission != microphonePermissionState {
            microphonePermissionState = currentPermission
            configureInputRouter()
        }
        // Preserve a preflight error until the next explicit reconfiguration.
        // AudioOutputRouter remains stopped when the selected device is rejected
        // before an AUHAL instance is started.
        switch outputRouterState {
        case .unavailable, .failed:
            break
        default:
            outputRouterState = outputRouter.state
        }
        if let ringClient {
            systemStats = SoundockAppRingClientGetStats(ringClient)
            outputUnderrunFrames = systemStats.underrun_frames
            outputOverrunFrames = systemStats.overrun_frames
            outputRingFillFrames = systemStats.fill_frames
            outputRingGeneration = systemStats.generation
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
            fanoutStats = SoundockAppRingClientGetSystemFanoutStats(ringClient)
            systemFanoutUnderrunFrames = fanoutStats.underrun_frames
            systemFanoutOverrunFrames = fanoutStats.overrun_frames
            systemFanoutFillFrames = fanoutStats.fill_frames
            if let tapRing {
                tapStats = SoundockTapRingGetStats(tapRing)
                tapRingFillFrames = tapStats.fill_frames
                tapRingOverrunFrames = tapStats.overrun_frames
            }
            let clientState = SoundockAppRingClientGetState(ringClient)
            switch clientState {
            case kSoundockAppRingClientStopped: controlConnectionState = "Stopped"
            case kSoundockAppRingClientConnecting: controlConnectionState = "Connecting"
            case kSoundockAppRingClientConnected: controlConnectionState = "Connected"
            default: controlConnectionState = "Failed"
            }
            if clientState != lastControlClientState {
                lastControlClientState = clientState
                configureInputRouter()
            }
        } else {
            outputUnderrunFrames = 0
            outputOverrunFrames = 0
            outputRingFillFrames = 0
            outputRingGeneration = 0
            mixedUnderrunFrames = 0
            mixedOverrunFrames = 0
            mixedRingFillFrames = 0
            mixedRingGeneration = 0
            systemFanoutUnderrunFrames = 0
            systemFanoutOverrunFrames = 0
            systemFanoutFillFrames = 0
            controlConnectionState = "Failed"
            mixedConsumerActive = false
            previousMixedGeneration = 0
            previousMixedReadIndex = 0
        }
        switch SoundockSystemTapGetState(systemTap) {
        case kSoundockSystemTapRunning: tapStateText = "Running"
        case kSoundockSystemTapUnavailable: tapStateText = "Unavailable"
        case kSoundockSystemTapFailed:
            tapStateText = "Failed (Core Audio \(SoundockSystemTapGetLastError(systemTap)))"
        default: tapStateText = "Stopped"
        }
        if conferenceTapEnabled {
            refreshTapApps()
            let currentPID = tapApps.first(where: {
                $0.bundleID == selectedConferenceBundleID
            })?.pid ?? 0
            if activeConferenceTapEnabled && inputRouter.state == .running,
               currentPID != activeConferencePID {
                configureInputRouter(force: true)
            }
        }
        updateDiagnosticsConnectionState()
        appendDiagnosticSample(
            system: systemStats,
            mixed: mixedStats,
            fanout: fanoutStats,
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
        } catch {
            diagnosticsRecording = false
            errorMessage = "Starting diagnostics failed: \(error.localizedDescription)"
        }
    }

    func stopDiagnostics() {
        diagnosticsRecorder.stop()
        diagnosticsRecording = false
    }

    private func appendDiagnosticSample(
        system: SoundockAppRingStats,
        mixed: SoundockAppRingStats,
        fanout: SoundockAppRingStats,
        tap: SoundockAppRingStats
    ) {
        guard diagnosticsRecorder.isRecording else { return }

        let outputClock = outputRouter.realtimeSnapshot()
        let inputClock = inputRouter.realtimeSnapshot()
        var tapClockValue = SoundockRealtimeSnapshot()
        let tapClock = SoundockSystemTapGetRealtimeSnapshot(systemTap, &tapClockValue)
            ? tapClockValue : nil
        let inputTiming = diagnosticTiming(uid: selectedInputUID, scope: kAudioObjectPropertyScopeInput)
        let outputTiming = diagnosticTiming(uid: selectedOutputUID, scope: kAudioObjectPropertyScopeOutput)

        var fields = [
            "1",
            diagnosticsRecorder.sessionID,
            ISO8601DateFormatter().string(from: Date()),
            String(DispatchTime.now().uptimeNanoseconds),
            controlConnectionState,
            String(describing: outputRouterState),
            String(describing: inputRouterState),
            tapStateText,
            selectedInputUID,
            selectedOutputUID,
            systemAudioEnabled ? "1" : "0",
            microphoneEnabled ? "1" : "0",
            conferenceTapEnabled ? "1" : "0",
            mixedConsumerActive ? "1" : "0",
            String(diagnosticsReconnectCount),
            diagnosticsLastDisconnectReason,
            String(diagnosticsSilenceStartedNs),
            String(diagnosticsLastRecoveryNs)
        ]
        fields += timingFields(inputTiming)
        fields += timingFields(outputTiming)
        fields += ringFields(system, capacity: 16_384, valid: system.generation != 0)
        fields += ringFields(mixed, capacity: 16_384, valid: mixed.generation != 0)
        fields += ringFields(fanout, capacity: 16_384, valid: fanout.generation != 0)
        fields += ringFields(tap, capacity: 16_384, valid: tap.generation != 0)
        fields += realtimeFields(outputClock)
        fields += realtimeFields(inputClock)
        fields += realtimeFields(tapClock)

        do {
            try diagnosticsRecorder.append(fields)
        } catch {
            diagnosticsRecorder.stop()
            diagnosticsRecording = false
            errorMessage = "Writing diagnostics failed: \(error.localizedDescription)"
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
        let tapHealthy = !conferenceTapEnabled || tapStateText == "Running"
        let healthy = controlConnectionState == "Connected" &&
            outputRouterState == .running && inputRouterState == .running && tapHealthy
        let now = DispatchTime.now().uptimeNanoseconds
        if let previous = diagnosticsLastHealthy, previous != healthy {
            if healthy {
                diagnosticsReconnectCount += 1
                diagnosticsLastRecoveryNs = now
            } else {
                diagnosticsSilenceStartedNs = now
                diagnosticsLastDisconnectReason =
                    "control=\(controlConnectionState);output=\(outputRouterState);input=\(inputRouterState)"
            }
        } else if diagnosticsLastHealthy == nil && !healthy {
            diagnosticsSilenceStartedNs = now
            diagnosticsLastDisconnectReason =
                "control=\(controlConnectionState);output=\(outputRouterState);input=\(inputRouterState)"
        }
        diagnosticsLastHealthy = healthy
    }

    private func refreshTapApps() {
        tapApps = NSWorkspace.shared.runningApplications.compactMap { app in
            guard app.processIdentifier != ProcessInfo.processInfo.processIdentifier,
                  app.activationPolicy != .prohibited,
                  let bundleID = app.bundleIdentifier else { return nil }
            return ConferenceApp(
                bundleID: bundleID,
                name: app.localizedName ?? bundleID,
                pid: app.processIdentifier
            )
        }
        .reduce(into: [String: ConferenceApp]()) { result, app in
            result[app.bundleID] = app
        }
        .values
        .sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }

    private func configureOutputRouter(force: Bool = false) {
        if !force, activeOutputUID == selectedOutputUID, outputRouter.state == .running {
            outputRouterState = .running
            return
        }
        removeOutputPropertyListener()
        outputRouter.stop()
        activeOutputUID = ""
        outputRouterState = .stopped

        guard driverInstalled, !selectedOutputUID.isEmpty, let ringClient else {
            return
        }
        do {
            guard let device = outputDevices.first(where: { $0.uid == selectedOutputUID }),
                  let deviceID = try service.prepareMVPOutput(device) else {
                outputRouterState = .unavailable(
                    "The selected output must provide at least two channels and support 48 kHz."
                )
                return
            }
            try outputRouter.start(
                deviceID: deviceID,
                reader: SoundockAppRingClientReadFrames,
                readerContext: UnsafeMutableRawPointer(ringClient)
            )
            installOutputPropertyListener(deviceID: deviceID)
            activeOutputUID = selectedOutputUID
            outputRouterState = outputRouter.state
        } catch {
            outputRouterState = .failed(error.localizedDescription)
            errorMessage = error.localizedDescription
        }
    }

    private func configureInputRouter(force: Bool = false) {
        if !force, activeInputUID == selectedInputUID, inputRouter.state == .running,
           activeConferenceTapEnabled == conferenceTapEnabled,
           activeConferenceBundleID == selectedConferenceBundleID,
           microphonePermissionState == .authorized,
           let ringClient,
           SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientConnected {
            inputRouterState = .running
            return
        }
        removeInputPropertyListener()
        inputRouter.stop()
        SoundockSystemTapStop(systemTap)
        activeInputUID = ""
        activeConferenceBundleID = ""
        activeConferencePID = 0
        activeConferenceTapEnabled = false
        inputRouterState = .stopped
        microphonePermissionState = Self.microphonePermission()

        guard driverInstalled, !selectedInputUID.isEmpty, let ringClient else { return }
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
        switch microphonePermissionState {
        case .notDetermined:
            inputRouterState = .waitingForPermission
            guard !microphonePermissionRequestInFlight else { return }
            microphonePermissionRequestInFlight = true
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] _ in
                Task { @MainActor in
                    self?.microphonePermissionRequestInFlight = false
                    self?.configureInputRouter()
                }
            }
        case .denied, .restricted:
            inputRouterState = .permissionDenied
            return
        case .authorized:
            do {
                guard let device = inputDevices.first(where: { $0.uid == selectedInputUID }),
                      let deviceID = try service.prepareMVPInput(device) else {
                    inputRouterState = .unsupportedFormat(
                        "A 48 kHz mono or stereo input is required."
                    )
                    return
                }
                var systemReader: AudioInputSystemReader =
                    SoundockAppRingClientReadSystemForMix
                var systemReaderContext = UnsafeMutableRawPointer(ringClient)
                if conferenceTapEnabled {
                    guard #available(macOS 14.2, *) else {
                        inputRouterState = .unavailable(
                            "Conference exclusion requires macOS 14.2 or later."
                        )
                        return
                    }
                    guard let selectedApp = tapApps.first(where: {
                        $0.bundleID == selectedConferenceBundleID
                    }), let tapRing, let systemTap else {
                        inputRouterState = .unavailable(
                            "Select a running conference app to exclude."
                        )
                        return
                    }
                    guard selectedApp.bundleID.withCString({ bundleID in
                        SoundockSystemTapStartExcludingBundleID(systemTap, bundleID)
                    }) else {
                        inputRouterState = .failed(
                            "Starting the conference exclusion tap failed " +
                            "(Core Audio \(SoundockSystemTapGetLastError(systemTap)))."
                        )
                        return
                    }
                    systemReader = SoundockTapRingReadFrames
                    systemReaderContext = UnsafeMutableRawPointer(tapRing)
                }
                try inputRouter.start(
                    deviceUID: selectedInputUID,
                    writer: SoundockAppRingClientWriteFrames,
                    writerContext: UnsafeMutableRawPointer(ringClient),
                    systemReader: systemReader,
                    systemReaderContext: systemReaderContext,
                    deviceService: service
                )
                updateMixerSources()
                installInputPropertyListener(deviceID: deviceID)
                activeInputUID = selectedInputUID
                activeConferenceBundleID = selectedConferenceBundleID
                activeConferencePID = conferenceTapEnabled
                    ? (tapApps.first(where: {
                        $0.bundleID == selectedConferenceBundleID
                    })?.pid ?? 0)
                    : 0
                activeConferenceTapEnabled = conferenceTapEnabled
                inputRouterState = inputRouter.state
            } catch {
                SoundockSystemTapStop(systemTap)
                inputRouterState = inputRouter.state
                errorMessage = error.localizedDescription
            }
        }
    }

    private func updateMixerSources() {
        inputRouter.setSources(
            systemEnabled: systemAudioEnabled,
            microphoneEnabled: microphoneEnabled
        )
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
        if !inputDevices.contains(where: { $0.uid == selectedInputUID }) {
            selectedInputUID = inputDevices.first?.uid ?? ""
        }
        if !outputDevices.contains(where: { $0.uid == selectedOutputUID }) {
            selectedOutputUID = outputDevices.first?.uid ?? ""
        }
    }
}
