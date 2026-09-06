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
    @Published private(set) var systemAudioCaptureUnavailable = false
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
        let currentPermission = selectedInputUID.isEmpty
            ? MicrophonePermissionState.notRequired
            : Self.microphonePermission()
        if currentPermission != microphonePermissionState {
            microphonePermissionState = currentPermission
            configureInputRouter()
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
        switch SoundockSystemTapGetState(systemTap) {
        case kSoundockSystemTapUnavailable, kSoundockSystemTapFailed:
            systemAudioCaptureUnavailable = true
        default:
            break
        }
        let consumerSignature = virtualInputConsumerSignature()
        if inputRouter.state == .running,
           activeGlobalTap && activeVirtualInputConsumerSignature != consumerSignature {
            configureInputRouter(force: true)
        }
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
                }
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
