import AVFoundation
import Combine
import CoreAudio
import Foundation

@MainActor
final class RouterViewModel: ObservableObject {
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
    @Published private(set) var controlConnectionState = "Stopped"
    @Published private(set) var errorMessage: String?

    @Published var selectedInputUID: String {
        didSet {
            defaults.set(selectedInputUID, forKey: Keys.inputUID)
            configureInputRouter()
        }
    }
    @Published var selectedOutputUID: String {
        didSet {
            defaults.set(selectedOutputUID, forKey: Keys.outputUID)
            configureOutputRouter()
        }
    }

    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
        static let outputUID = "selectedPhysicalOutputUID"
    }

    private let defaults: UserDefaults
    private let service = AudioDeviceService()
    private let outputRouter = AudioOutputRouter()
    private let inputRouter = AudioInputRouter()
    private let ringClient: OpaquePointer?
    private var deviceListListener: AudioObjectPropertyListenerBlock?
    private var outputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredOutputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var inputPropertyListener: AudioObjectPropertyListenerBlock?
    private var monitoredInputDeviceID = AudioDeviceID(kAudioObjectUnknown)
    private var microphonePermissionRequestInFlight = false

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        ringClient = SoundockAppRingClientCreate()
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        selectedOutputUID = defaults.string(forKey: Keys.outputUID) ?? ""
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
                self?.refresh()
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
                self?.refresh()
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

    func refresh() {
        do {
            let all = try service.devices()
            inputDevices = all.filter { $0.inputChannels > 0 }
            outputDevices = all.filter { $0.outputChannels > 0 }
            driverInstalled = service.virtualDeviceIsInstalled()
            errorMessage = nil
            selectFallbacksIfNeeded()
            configureOutputRouter()
            configureInputRouter()
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    func refreshRouterStatus() {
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
            let stats = SoundockAppRingClientGetStats(ringClient)
            outputUnderrunFrames = stats.underrun_frames
            outputOverrunFrames = stats.overrun_frames
            outputRingFillFrames = stats.fill_frames
            outputRingGeneration = stats.generation
            switch SoundockAppRingClientGetState(ringClient) {
            case kSoundockAppRingClientStopped: controlConnectionState = "Stopped"
            case kSoundockAppRingClientConnecting: controlConnectionState = "Connecting"
            case kSoundockAppRingClientConnected: controlConnectionState = "Connected"
            default: controlConnectionState = "Failed"
            }
        } else {
            outputUnderrunFrames = 0
            outputOverrunFrames = 0
            outputRingFillFrames = 0
            outputRingGeneration = 0
            controlConnectionState = "Failed"
        }
    }

    private func configureOutputRouter() {
        removeOutputPropertyListener()
        outputRouter.stop()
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
            outputRouterState = outputRouter.state
        } catch {
            outputRouterState = .failed(error.localizedDescription)
            errorMessage = error.localizedDescription
        }
    }

    private func configureInputRouter() {
        removeInputPropertyListener()
        inputRouter.stop()
        inputRouterState = .stopped
        microphonePermissionState = Self.microphonePermission()

        guard driverInstalled, !selectedInputUID.isEmpty, let ringClient else { return }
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
                try inputRouter.start(
                    deviceUID: selectedInputUID,
                    writer: SoundockAppRingClientWriteFrames,
                    writerContext: UnsafeMutableRawPointer(ringClient),
                    systemReader: SoundockAppRingClientReadSystemForMix,
                    systemReaderContext: UnsafeMutableRawPointer(ringClient),
                    deviceService: service
                )
                installInputPropertyListener(deviceID: deviceID)
                inputRouterState = inputRouter.state
            } catch {
                inputRouterState = inputRouter.state
                errorMessage = error.localizedDescription
            }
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
        if !inputDevices.contains(where: { $0.uid == selectedInputUID }) {
            selectedInputUID = inputDevices.first?.uid ?? ""
        }
        if !outputDevices.contains(where: { $0.uid == selectedOutputUID }) {
            selectedOutputUID = outputDevices.first?.uid ?? ""
        }
    }
}
