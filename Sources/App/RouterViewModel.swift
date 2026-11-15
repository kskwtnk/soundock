import AVFoundation
import Combine
import CoreAudio
import Darwin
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
    var captureWarning: String?
#if DEBUG
    var capture = SoundockCaptureDiagnosticsSnapshot()
    var captureAvailable = false
    var microphone: SoundockRealtimeSnapshot?
#endif
}

// The timer is a non-RT producer. It drains host-timestamped tap rings once per
// window and writes the resulting blocks to each active virtual input.
private final class SoundockTimedGraphRunner: @unchecked Sendable {
    private let graph: OpaquePointer
    private let ticksPerFrame: Double
    private let queue = DispatchQueue(label: "com.kskwtnk.soundock.timed-mix", qos: .userInitiated)
    private var timer: DispatchSourceTimer?
    private var nextHostTime: UInt64 = 0
    private var fractionalTicks = 0.0
    private static let frames: UInt32 = 256

    init(graph: OpaquePointer, ticksPerFrame: Double) {
        self.graph = graph
        self.ticksPerFrame = ticksPerFrame
    }

    func start() {
        queue.sync {
            let timer = DispatchSource.makeTimerSource(queue: queue)
            timer.schedule(deadline: .now(), repeating: .nanoseconds(5_333_333),
                           leeway: .microseconds(500))
            timer.setEventHandler { [weak self] in self?.render() }
            self.timer = timer
            timer.resume()
        }
    }

    func stop() {
        queue.sync {
            timer?.cancel()
            timer = nil
        }
    }

    private func render() {
        let now = mach_absolute_time()
        let delay = ticksPerFrame * 4_800.0 // 100 ms of timestamped source history
        guard delay.isFinite, delay > 0, delay < Double(UInt64.max),
              now > UInt64(delay) else { return }
        let latest = now - UInt64(delay)
        if nextHostTime == 0 { nextHostTime = latest }
        let maxBacklog = ticksPerFrame * Double(Self.frames) * 4.0
        if latest > nextHostTime && Double(latest - nextHostTime) > maxBacklog {
            nextHostTime = latest
            fractionalTicks = 0
        }
        for _ in 0..<4 {
            guard nextHostTime <= latest else { break }
            _ = SoundockTimedCaptureGraphRender(graph, nextHostTime)
            let exact = ticksPerFrame * Double(Self.frames) + fractionalTicks
            guard exact.isFinite, exact >= 1, exact < Double(UInt64.max) else { return }
            let whole = exact.rounded(.down)
            fractionalTicks = exact - whole
            let (next, overflow) = nextHostTime.addingReportingOverflow(UInt64(whole))
            guard !overflow else { return }
            nextHostTime = next
        }
    }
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
    private var captureRoutes: OpaquePointer?
    private var timedGraph: OpaquePointer?
    private var timedRunner: SoundockTimedGraphRunner?
    private var activeProcessPlan: SoundockProcessRoutingPlan?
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
        captureRoutes = SoundockCaptureRoutesCreate(ringClient)
    }

    func shutdown() {
        dispatchPrecondition(condition: .onQueue(queue))
        stop(revoke: false)
        SoundockCaptureRoutesDestroy(captureRoutes)
        captureRoutes = nil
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

    func requestAdditionalInput() -> Bool {
        dispatchPrecondition(condition: .onQueue(queue))
        return SoundockAppRingClientRequestAddDevice(ringClient)
    }

    private func stop(revoke: Bool) {
        // Close the sole multi-device producer before requesting a generation
        // reset; the primary input may be idle while other inputs are active.
        timedRunner?.stop()
        timedRunner = nil
        if revoke && configured {
            // Invalidate once before draining the old producer, never in a
            // recurring failure handler. A new mapping arrives asynchronously.
            _ = SoundockAppRingClientRequestGenerationReset(ringClient)
        }
        inputRouter.stop()
        SoundockTimedCaptureGraphDestroy(timedGraph)
        timedGraph = nil
        activeProcessPlan = nil
        SoundockCaptureRoutesStop(captureRoutes)
        configured = false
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
        guard topologyReady,
              devices.contains(SoundockAppRingClientGetDeviceKey(ringClient)) else {
            stop(revoke: false)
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
        updateTimedRoutes(selection, devices: devices, clients: clients, snapshots: snapshots,
                          generation: topologyGeneration, input: input)
    }

    private func updateTimedRoutes(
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
            if timedGraph != nil { stop(revoke: false) }
            activeInput = input
            activeCaptureAll = selection.captureAll
            activeGeneration = generation
            activeProcessPlan = nil
            configured = true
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
        let warning = timedCaptureWarning(plan: plan, captureAll: selection.captureAll)
        let samePlan = activeProcessPlan?.sources == plan.sources &&
            activeProcessPlan?.selection == plan.selection
        let sameSource = activeInput == input && activeCaptureAll == selection.captureAll
        if configured && sameSource && samePlan && activeGeneration == generation {
            status.captureWarning = warning
            if timedGraph != nil || ProcessInfo.processInfo.systemUptime < retryAfter { return }
        }
        if configured && status.state == .running && activeGeneration == generation {
            stop(revoke: true)
            status.state = .connecting
            return
        }
        stop(revoke: false)
        status.failureFlags = 0
        status.lastError = noErr
        do {
            var timebase = mach_timebase_info_data_t()
            guard mach_timebase_info(&timebase) == 0, timebase.numer != 0,
                  let destinationCount = UInt32(exactly: activeClients.count),
                  let sourceCount = UInt32(exactly: plan.sources.count) else {
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION
                status.state = .unavailable("音声の時間基準を準備できません。")
                return
            }
            let ticksPerFrame = 1_000_000_000.0 * Double(timebase.denom) /
                Double(timebase.numer) / 48_000.0
            let processIDs = plan.sources.map(\.objectID)
            let graph = activeClients.withUnsafeBufferPointer { clientBuffer in
                processIDs.withUnsafeBufferPointer { processBuffer in
                    plan.selection.withUnsafeBufferPointer { maskBuffer in
                        SoundockTimedCaptureGraphCreate(
                            clientBuffer.baseAddress, destinationCount, generation,
                            processBuffer.baseAddress, sourceCount, maskBuffer.baseAddress,
                            input != nil, 256, ticksPerFrame)
                    }
                }
            }
            guard let graph else {
                activeInput = input
                activeCaptureAll = selection.captureAll
                activeGeneration = generation
                activeProcessPlan = plan
                configured = true
                retryAfter = ProcessInfo.processInfo.systemUptime + 5
                status.failureFlags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION
                status.state = .unavailable("音声routeを準備できません。")
                return
            }
            timedGraph = graph
            if let input {
                try inputRouter.prepare(
                    deviceID: input.deviceID, inputChannels: UInt32(input.channels),
                    sampleRate: input.sampleRate, writer: SoundockTimedCaptureGraphWriteMicrophone,
                    writerContext: UnsafeMutableRawPointer(graph))
            }
            guard SoundockTimedCaptureGraphStartTaps(graph) else {
                stop(revoke: false)
                activeInput = input
                activeCaptureAll = selection.captureAll
                activeGeneration = generation
                activeProcessPlan = plan
                configured = true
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
            if input != nil { try inputRouter.start() }
            let runner = SoundockTimedGraphRunner(graph: graph, ticksPerFrame: ticksPerFrame)
            timedRunner = runner
            runner.start()
            activeInput = input
            activeCaptureAll = selection.captureAll
            activeGeneration = generation
            activeProcessPlan = plan
            configured = true
            failureGate.clear()
            retryAfter = 0
            status.captureWarning = timedCaptureWarning(plan: plan, captureAll: selection.captureAll)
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

    private func timedCaptureWarning(plan: SoundockProcessRoutingPlan, captureAll: Bool) -> String? {
        var messages: [String] = []
        if plan.omittedUnknown || captureAll {
            messages.append("関連付けを確認できない再生音は、安全のため入力に含めません。")
        }
        let flags = SoundockTimedCaptureGraphGetWarnings(timedGraph)
        if flags & SOUNDOCK_TIMED_GRAPH_WARNING_TIMESTAMP != 0 {
            messages.append("時刻を取得できない再生音を無音にしています。")
        }
        if flags & SOUNDOCK_TIMED_GRAPH_WARNING_DROPPED != 0 {
            messages.append("再生音の一部が欠落しました。")
        }
        return messages.isEmpty ? nil : messages.joined(separator: " ")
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
    @Published private(set) var captureWarning: String?
    @Published private(set) var deviceCount = 0
    @Published private(set) var addingInput = false
    @Published private(set) var addInputError: String?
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
    private var pendingAddBaseline = 0
    private var pendingAddDeadline = 0.0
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
            let publishedDeviceCount = try service.virtualDeviceCount()
            let installed = service.virtualDeviceIsInstalled()
            if inputDevices != inputs { inputDevices = inputs }
            if deviceCount != publishedDeviceCount { deviceCount = publishedDeviceCount }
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

    func addInput() {
        guard driverInstalled, deviceCount > 0, !addingInput else { return }
        addingInput = true
        addInputError = nil
        pendingAddBaseline = deviceCount
        pendingAddDeadline = ProcessInfo.processInfo.systemUptime + 30
        let controller = routeController
        routeQueue.async { [weak self] in
            let sent = controller.requestAdditionalInput()
            Task { @MainActor [weak self] in
                guard let self else { return }
                if !sent {
                    self.addingInput = false
                    self.addInputError = "入力の追加を要求できません。接続状態を確認してください。"
                } else if self.deviceCount > self.pendingAddBaseline {
                    self.addingInput = false
                }
            }
        }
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
        if captureWarning != status.captureWarning { captureWarning = status.captureWarning }
        if addingInput {
            if deviceCount > pendingAddBaseline {
                addingInput = false
            } else if ProcessInfo.processInfo.systemUptime >= pendingAddDeadline {
                addingInput = false
                addInputError = "入力の追加を確認できません。接続状態と利用可能な資源を確認してください。"
            }
        }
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
