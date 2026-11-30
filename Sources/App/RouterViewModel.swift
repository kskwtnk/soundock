import AVFoundation
import Combine
import CoreAudio
import Foundation

struct AudioRouteSelection {
    let inputUID: String
    let captureAll: Bool
    let driverInstalled: Bool
    let permissionGranted: Bool
    let retryRevision: UInt64
}

struct AudioRouteStatus: Equatable {
    var state: AudioInputRouterState = .stopped
    var failureFlags: UInt32 = 0
    var lastError: OSStatus = noErr
    var inputDeviceID: AudioDeviceID = kAudioObjectUnknown
    var captureWarning: String?
}

// All lifecycle calls run on RouterViewModel's serial route queue. The UI never
// waits for HAL device creation, source teardown or the microphone worker.
final class AudioRouteController: @unchecked Sendable {
    // Sendable is unchecked because these resources are confined to routeQueue.
    private let queue: DispatchQueue
    private let resolveInput: (String) throws -> SoundockInputConfiguration?
    private let observeProcesses: () throws -> [SoundockProcessObservation]
    private let inputRouter = AudioInputRouter()
    private var ringClient = SoundockAppRingClientCreate()
    private var deviceClients: [UInt64: OpaquePointer] = [:]
    private var inputGraph: OpaquePointer?
    private struct Configuration: Equatable {
        let input: SoundockInputConfiguration?
        let captureAll: Bool
        let generation: UInt64
        let sources: [SoundockProcessSource]
        let selection: [Bool]
    }
    private var configuration: Configuration?
    private var retryAfter = 0.0
    private var retryRevision: UInt64 = 0
    private var failureGate = SoundockInputFailureGate()
    private var inputFailureMessage = ""
    private var status = AudioRouteStatus()

    init(queue: DispatchQueue,
         resolveInput: @escaping (String) throws -> SoundockInputConfiguration? = {
             try AudioDeviceService().inputConfiguration(forUID: $0)
         },
         observeProcesses: @escaping () throws -> [SoundockProcessObservation] = {
             guard #available(macOS 14.2, *) else {
                 throw SoundockProcessObservationError.unavailable(kAudioHardwareUnsupportedOperationError)
             }
             return try SoundockProcessObservationProvider().observe()
         }) {
        self.queue = queue
        self.resolveInput = resolveInput
        self.observeProcesses = observeProcesses
        if let ringClient {
            deviceClients[SoundockAppRingClientGetDeviceKey(ringClient)] = ringClient
        }
    }

    func shutdown() {
        dispatchPrecondition(condition: .onQueue(queue))
        stop(revoke: false)
        for client in deviceClients.values {
            SoundockAppRingClientDestroy(client)
        }
        deviceClients.removeAll()
        ringClient = nil
    }

    func start() {
        dispatchPrecondition(condition: .onQueue(queue))
        _ = SoundockAppRingClientStart(ringClient)
    }

    func requestInputChange(adding: Bool) -> Bool {
        dispatchPrecondition(condition: .onQueue(queue))
        return adding ? SoundockAppRingClientRequestAddDevice(ringClient)
            : SoundockAppRingClientRequestRemoveLastDevice(ringClient)
    }

    private func stop(revoke: Bool) {
        // Close the sole multi-device producer before requesting a generation
        // reset; the primary input may be idle while other inputs are active.
        if revoke && configuration != nil {
            // Invalidate once before draining the old producer, never in a
            // recurring failure handler. A new mapping arrives asynchronously.
            _ = SoundockAppRingClientRequestGenerationReset(ringClient)
        }
        inputRouter.stop()
        SoundockInputCaptureGraphDestroy(inputGraph)
        inputGraph = nil
        configuration = nil
        status.captureWarning = nil
    }

    // The helper announces its full device manifest before it can publish any
    // bank. Open the corresponding app endpoints first; waiting for a bank
    // before opening them would deadlock multi-device startup.
    private func reconcileDeviceClients(_ primary: OpaquePointer) -> [UInt64]? {
        var required = 0
        _ = SoundockAppRingClientCopyDeviceManifest(primary, nil, 0, &required)
        guard required > 0 else { return nil }
        var devices = [UInt64](repeating: 0, count: required)
        var copied = 0
        let copiedManifest = devices.withUnsafeMutableBufferPointer { buffer in
            SoundockAppRingClientCopyDeviceManifest(
                primary, buffer.baseAddress, buffer.count, &copied)
        }
        guard copiedManifest, copied == devices.count,
              devices.contains(SoundockAppRingClientGetDeviceKey(primary)) else {
            return nil
        }
        let desired = Set(devices)
        if desired != Set(deviceClients.keys) {
            // Helper revocation precedes topology announcements. Stop and
            // drain callbacks before destroying any client they could hold.
            stop(revoke: false)
            for key in deviceClients.keys.filter({ !desired.contains($0) }) {
                if let old = deviceClients.removeValue(forKey: key) {
                    SoundockAppRingClientDestroy(old)
                }
            }
            for key in devices where deviceClients[key] == nil {
                guard let client = SoundockAppRingClientCreateForDevice(key) else {
                    return nil
                }
                deviceClients[key] = client
                _ = SoundockAppRingClientStart(client)
            }
        }
        for client in deviceClients.values
            where SoundockAppRingClientGetState(client) == kSoundockAppRingClientFailed {
            _ = SoundockAppRingClientStart(client)
        }
        return devices
    }

    func update(_ selection: AudioRouteSelection) -> AudioRouteStatus {
        dispatchPrecondition(condition: .onQueue(queue))
        if retryRevision != selection.retryRevision {
            retryRevision = selection.retryRevision
            failureGate.clear()
        }
        updateRoutes(selection)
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
        guard let devices = reconcileDeviceClients(ringClient) else {
            stop(revoke: false)
            if SoundockAppRingClientGetState(ringClient) == kSoundockAppRingClientFailed {
                _ = SoundockAppRingClientStart(ringClient)
            }
            status.state = .connecting
            return
        }
        guard selection.permissionGranted else {
            stop(revoke: true)
            failureGate.clear()
            status.state = .permissionDenied
            return
        }
        let clients: [OpaquePointer?] = devices.map { deviceClients[$0] }
        var snapshots = [SoundockConsumerSnapshot](
            repeating: SoundockConsumerSnapshot(), count: devices.count)
        var topologyGeneration: UInt64 = 0
        let topologyReady = clients.withUnsafeBufferPointer { clientBuffer in
            snapshots.withUnsafeMutableBufferPointer { snapshotBuffer in
                SoundockAppRingClientCopyTopology(
                    clientBuffer.baseAddress, clientBuffer.count,
                    snapshotBuffer.baseAddress, &topologyGeneration)
            }
        }
        guard topologyReady else {
            stop(revoke: false)
            status.state = .connecting
            return
        }

        var input: SoundockInputConfiguration?
        do {
            if !selection.inputUID.isEmpty {
                input = try resolveInputConfiguration(selection.inputUID)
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
        if let input, !failureGate.allows(input, now: ProcessInfo.processInfo.systemUptime) {
            status.state = .failed(inputFailureMessage)
            return
        }
        if let error = inputRouter.conversionError, let input = configuration?.input {
            failureGate.record(input)
            inputFailureMessage = error
            stop(revoke: true)
            status.state = .failed(error)
            return
        }
        updateInputRoutes(selection, devices: devices, clients: clients, snapshots: snapshots,
                          generation: topologyGeneration, input: input)
    }

    private func resolveInputConfiguration(_ uid: String) throws -> SoundockInputConfiguration? {
#if DEBUG
        if uid == soundockTestMicrophoneUID {
            return SoundockInputConfiguration(uid: uid, deviceID: kAudioObjectUnknown,
                channels: 1, sampleRate: TestMicrophoneSignal.sampleRate)
        }
#endif
        return try resolveInput(uid)
    }

    private func prepareMicrophone(_ input: SoundockInputConfiguration, graph: OpaquePointer) throws {
#if DEBUG
        if input.uid == soundockTestMicrophoneUID {
            try inputRouter.prepareTestSignal(
                sampleRate: input.sampleRate, writer: SoundockInputCaptureGraphWriteMicrophone,
                writerContext: UnsafeMutableRawPointer(graph))
            return
        }
#endif
        try inputRouter.prepare(
            deviceID: input.deviceID, inputChannels: UInt32(input.channels),
            sampleRate: input.sampleRate, writer: SoundockInputCaptureGraphWriteMicrophone,
            writerContext: UnsafeMutableRawPointer(graph))
    }

    private func updateInputRoutes(
        _ selection: AudioRouteSelection, devices: [UInt64], clients: [OpaquePointer?],
        snapshots: [SoundockConsumerSnapshot], generation: UInt64,
        input: SoundockInputConfiguration?
    ) {
        if let input {
            let reason: String?
            if !input.isAlive { reason = "マイクが接続されていません" }
            else if !input.sampleRate.isFinite || input.sampleRate <= 0 {
                reason = "入力のサンプルレートを取得できません"
            } else if input.channels != 1 && input.channels != 2 {
                reason = "1または2チャンネルの入力が必要です"
            } else { reason = nil }
            if let reason {
                let error = AudioInputRouterError.unsupportedFormat(reason)
                failureGate.record(input)
                inputFailureMessage = error.localizedDescription
                stop(revoke: true)
                status.state = .failed(inputFailureMessage)
                return
            }
        }
        let activeIndices = snapshots.indices.filter { snapshots[$0].count > 0 }
        if activeIndices.isEmpty {
            if inputGraph != nil { stop(revoke: false) }
            configuration = Configuration(input: input, captureAll: selection.captureAll,
                generation: generation, sources: [], selection: [])
            status.failureFlags = 0
            status.lastError = noErr
            status.captureWarning = nil
            status.state = .running
            return
        }
        let activeDevices = activeIndices.map { devices[$0] }
        let activeClients = activeIndices.map { clients[$0] }
        var consumers: [SoundockProcessConsumer] = []
        for index in activeIndices {
            let snapshot = snapshots[index]
            let entries = withUnsafeBytes(of: snapshot.clients) {
                Array($0.bindMemory(to: SoundockConsumer.self).prefix(Int(snapshot.count)))
            }
            consumers.append(contentsOf: entries.map {
                SoundockProcessConsumer(device: devices[index], pid: $0.pid)
            })
        }
        let observations: [SoundockProcessObservation]
        do {
            observations = try observeProcesses()
        } catch {
            stop(revoke: true)
            status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS
            status.state = .unavailable("再生processを確認できません。")
            return
        }
        guard let plan = SoundockProcessRouting.plan(
            devices: activeDevices, consumers: consumers, processes: observations,
            captureAll: selection.captureAll) else {
            stop(revoke: true)
            status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS
            status.state = .unavailable("再生processの情報を確認できません。")
            return
        }
        let warning = captureWarning(plan: plan, captureAll: selection.captureAll)
        let proposed = Configuration(input: input, captureAll: selection.captureAll,
            generation: generation, sources: plan.sources, selection: plan.selection)
        if configuration == proposed {
            status.captureWarning = warning
            if inputGraph != nil || ProcessInfo.processInfo.systemUptime < retryAfter { return }
        }
        if configuration != nil && status.state == .running && configuration?.generation == generation {
            stop(revoke: true)
            status.state = .connecting
            return
        }
        stop(revoke: false)
        status.failureFlags = 0
        status.lastError = noErr
        do {
            guard let destinationCount = UInt32(exactly: activeClients.count),
                  let sourceCount = UInt32(exactly: plan.sources.count) else {
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION
                status.state = .unavailable("音声routeを準備できません。")
                return
            }
            let processIDs = plan.sources.map(\.objectID)
            let graph = activeClients.withUnsafeBufferPointer { clientBuffer in
                processIDs.withUnsafeBufferPointer { processBuffer in
                    plan.selection.withUnsafeBufferPointer { maskBuffer in
                        SoundockInputCaptureGraphCreate(
                            clientBuffer.baseAddress, destinationCount, generation,
                            processBuffer.baseAddress, sourceCount, maskBuffer.baseAddress,
                            input != nil)
                    }
                }
            }
            guard let graph else {
                configuration = proposed
                retryAfter = ProcessInfo.processInfo.systemUptime + 5
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION
                status.state = .unavailable("音声routeを準備できません。")
                return
            }
            inputGraph = graph
            if let input { try prepareMicrophone(input, graph: graph) }
            guard SoundockInputCaptureGraphStart(graph) else {
                stop(revoke: false)
                configuration = proposed
                retryAfter = ProcessInfo.processInfo.systemUptime + 5
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP
                status.lastError = kAudioHardwareUnspecifiedError
                status.state = .unavailable("再生音tapを開始できません。")
                return
            }
            // Process objects can change during slow tap creation. No graph
            // writes until a second identity snapshot agrees with the plan.
            let confirmed: [SoundockProcessObservation]
            do {
                confirmed = try observeProcesses()
            } catch {
                stop(revoke: false)
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS
                status.state = .unavailable("再生processを再確認できません。")
                return
            }
            guard let confirmedPlan = SoundockProcessRouting.plan(
                devices: activeDevices, consumers: consumers, processes: confirmed,
                captureAll: selection.captureAll),
                confirmedPlan.sources == plan.sources,
                confirmedPlan.selection == plan.selection else {
                stop(revoke: false)
                status.state = .connecting
                return
            }
            SoundockInputCaptureGraphActivate(graph)
            if input != nil { try inputRouter.start() }
            configuration = proposed
            failureGate.clear()
            retryAfter = 0
            status.captureWarning = warning
            status.state = .running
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

    private func captureWarning(plan: SoundockProcessRoutingPlan, captureAll: Bool) -> String? {
        plan.omittedUnknown || captureAll
            ? "関連付けを確認できない再生音は、安全のため入力に含めません。" : nil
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

    enum MicrophonePermissionState {
        case notRequired, notDetermined, authorized, denied, restricted
    }

    @Published private(set) var inputDevices: [AudioDevice] = []
    @Published private(set) var driverInstalled = false
    @Published private(set) var routeStatus = AudioRouteStatus()
    @Published private(set) var microphonePermissionState: MicrophonePermissionState = .notDetermined
    @Published private(set) var deviceCount = 0
    @Published private var pendingInputChange: PendingInputChange?
    @Published private(set) var addInputError: String?
    @Published private(set) var removeInputError: String?
    @Published private(set) var errorMessage: String?

    private struct PendingInputChange: Equatable {
        let adding: Bool
        let baseline: Int
        let deadline: Double

        func completed(deviceCount: Int) -> Bool {
            adding ? deviceCount > baseline : deviceCount < baseline
        }
    }

    var addingInput: Bool { pendingInputChange?.adding == true }
    var removingInput: Bool { pendingInputChange?.adding == false }
    var inputLimitReached: Bool { deviceCount >= Int(SOUNDOCK_MAX_INPUTS) }
    var canAddInput: Bool {
        driverInstalled && pendingInputChange == nil && deviceCount > 0 && !inputLimitReached
    }
    var canRemoveInput: Bool {
        driverInstalled && pendingInputChange == nil && deviceCount > 1
    }

    @Published var selectedInputUID: String {
        didSet {
            selectionRevision &+= 1
            if persistsSelection { defaults.set(selectedInputUID, forKey: Keys.inputUID) }
            if !isRefreshingDevices { configureInputRouter() }
        }
    }
    @Published var captureMode: CaptureMode {
        didSet {
            selectionRevision &+= 1
            if persistsSelection { defaults.set(captureMode.rawValue, forKey: Keys.captureMode) }
            configureInputRouter()
        }
    }
    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
        static let captureMode = "captureMode"
    }

    private let defaults: UserDefaults
#if DEBUG
    private let testOptions: SoundockTestLaunchOptions
    private var persistsSelection: Bool { !testOptions.isActive }
#else
    private let persistsSelection = true
#endif
    private let readCatalog: () throws -> AudioDeviceService.Catalog
    private let routeController: AudioRouteController
    private let routeQueue = DispatchQueue(label: "com.kskwtnk.soundock.routes", qos: .userInitiated)
    private var configurationInFlight = false
    private var configurationPending = false
    private var selectionRevision: UInt64 = 0
    private var deviceListListener: AudioPropertyListener?
    private var inputPropertyListener: AudioPropertyListener?
    private var microphonePermissionRequestInFlight = false
    private var refreshTimer: AnyCancellable?
    private var isRefreshingDevices = false

    init(defaults: UserDefaults = .standard,
         readCatalog: @escaping () throws -> AudioDeviceService.Catalog = { try AudioDeviceService().catalog() },
         arguments: [String] = ProcessInfo.processInfo.arguments) {
        self.defaults = defaults
        self.readCatalog = readCatalog
        routeController = AudioRouteController(queue: routeQueue)
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        let storedCaptureMode = CaptureMode(rawValue: defaults.string(forKey: Keys.captureMode) ?? "")
            ?? .allSystemAudio
#if DEBUG
        testOptions = SoundockTestLaunchOptions(arguments: arguments)
        captureMode = testOptions.captureMode ?? storedCaptureMode
#else
        captureMode = storedCaptureMode
#endif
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
    }

    private func installDeviceListListener() {
        do {
            deviceListListener = try AudioPropertyListener(
                id: AudioObjectID(kAudioObjectSystemObject),
                properties: [(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal)]
            ) { [weak self] in self?.refresh() }
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    private func monitorInput(_ deviceID: AudioDeviceID) {
        guard inputPropertyListener?.id != deviceID else { return }
        inputPropertyListener = nil
        guard deviceID != kAudioObjectUnknown else { return }
        inputPropertyListener = try? AudioPropertyListener(id: deviceID, properties: [
            (kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal),
            (kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal),
            (kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput)
        ]) { [weak self] in self?.refresh(forceInputReconfigure: true) }
    }

    func refresh(forceInputReconfigure: Bool = false) {
        do {
            let previousInputs = inputDevices
            let previousDriverInstalled = driverInstalled
            let (inputs, publishedDeviceCount, installed) = try readCatalog()
            if inputDevices != inputs { inputDevices = inputs }
            if deviceCount != publishedDeviceCount { deviceCount = publishedDeviceCount }
            if driverInstalled != installed { driverInstalled = installed }
            isRefreshingDevices = true
            if !selectedInputUID.isEmpty, !inputDevices.contains(where: { $0.uid == selectedInputUID }) {
                selectedInputUID = ""
            }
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

    func changeInputs(adding: Bool) {
        guard adding ? canAddInput : canRemoveInput else { return }
        let pending = PendingInputChange(adding: adding, baseline: deviceCount,
            deadline: ProcessInfo.processInfo.systemUptime + 30)
        pendingInputChange = pending
        if adding { addInputError = nil } else { removeInputError = nil }
        let controller = routeController
        routeQueue.async { [weak self] in
            let sent = controller.requestInputChange(adding: adding)
            Task { @MainActor [weak self] in
                guard let self, self.pendingInputChange == pending else { return }
                if !sent {
                    self.pendingInputChange = nil
                    if adding {
                        self.addInputError = "仮想マイクの追加を要求できません。接続状態を確認してください。"
                    } else {
                        self.removeInputError = "仮想マイクの削除を要求できません。接続状態を確認してください。"
                    }
                } else if self.pendingInputChange?.completed(deviceCount: self.deviceCount) == true {
                    self.pendingInputChange = nil
                }
            }
        }
    }

    private func configureInputRouter() {
        var inputUID = selectedInputUID
        var usesPhysicalMicrophone = !selectedInputUID.isEmpty
#if DEBUG
        // The test microphone replaces any saved physical microphone and never
        // requests microphone permission.
        if testOptions.testMicrophone {
            inputUID = soundockTestMicrophoneUID
            usesPhysicalMicrophone = false
        }
#endif
        let permission = usesPhysicalMicrophone ? Self.microphonePermission() : MicrophonePermissionState.notRequired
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
            inputUID: inputUID, captureAll: captureMode == .allSystemAudio,
            driverInstalled: driverInstalled,
            permissionGranted: !usesPhysicalMicrophone || microphonePermissionState == .authorized,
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
                self.monitorInput(status.inputDeviceID)
            }
        }
    }

    // Menu tracking must not be interrupted by unchanged polling results.
    func applyVisibleRouteStatus(_ status: AudioRouteStatus, now: Double = ProcessInfo.processInfo.systemUptime) {
        if routeStatus != status { routeStatus = status }
        if let pending = pendingInputChange {
            if pending.completed(deviceCount: deviceCount) {
                pendingInputChange = nil
            } else if now >= pending.deadline {
                pendingInputChange = nil
                if pending.adding {
                    addInputError = "仮想マイクの追加を確認できません。接続状態と利用可能な資源を確認してください。"
                } else {
                    removeInputError = "仮想マイクを削除できません。番号が最大の仮想マイクを使うアプリを終了し、接続状態を確認してください。"
                }
            }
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
        let flags = routeStatus.failureFlags
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS != 0 {
            return "システム音声の入力processを解決できない登録があります。古いHAL登録は自動的に掃除されます。残る場合は対象アプリとSoundockアプリを再起動してください。"
        }
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP != 0 {
            // There is no public preflight API for kTCCServiceAudioCapture.
            // Do not use CGPreflightScreenCaptureAccess here: Screen Recording
            // is a different TCC service and would produce a false warning.
            return "システム音声tapを開始できません（OSStatus \(routeStatus.lastError)）。システム設定のシステムオーディオ録音許可も確認してください。"
        }
        if flags & SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION != 0 {
            return "システム音声用のrouteを作成できません。Soundockアプリを再起動してください。"
        }
        return nil
    }
}

#if DEBUG
// Debug-only launch arguments for the automated audio path scenario. They
// override the saved selection for this process without writing it back.
struct SoundockTestLaunchOptions: Equatable {
    static let testMicrophoneArgument = "--soundock-test-microphone"
    static let captureModePrefix = "--soundock-test-capture-mode="

    var testMicrophone = false
    var captureMode: RouterViewModel.CaptureMode?

    var isActive: Bool { testMicrophone || captureMode != nil }

    init(arguments: [String]) {
        for argument in arguments.dropFirst() {
            if argument == Self.testMicrophoneArgument {
                testMicrophone = true
            } else if argument.hasPrefix(Self.captureModePrefix) {
                let value = String(argument.dropFirst(Self.captureModePrefix.count))
                if let mode = RouterViewModel.CaptureMode(rawValue: value) {
                    captureMode = mode
                } else {
                    NSLog("Soundock ignored unknown test capture mode: %@", value)
                }
            }
        }
    }
}
#endif
