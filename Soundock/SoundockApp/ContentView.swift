import SwiftUI

struct ContentView: View {
    @EnvironmentObject private var model: RouterViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: 22) {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Soundock")
                        .font(.largeTitle.bold())
                    Text("Virtual audio router — Phase 3 routing prototype")
                        .foregroundStyle(.secondary)
                }
                Spacer()
                driverStatus
            }

            GroupBox("Physical devices") {
                Grid(alignment: .leading, horizontalSpacing: 20, verticalSpacing: 16) {
                    GridRow {
                        Label("Microphone", systemImage: "mic")
                        if model.inputDevices.isEmpty {
                            Text("No physical microphone found")
                                .foregroundStyle(.secondary)
                        } else {
                            Picker("", selection: $model.selectedInputUID) {
                                ForEach(model.inputDevices) { device in
                                    Text(device.inputLabel).tag(device.uid)
                                }
                            }
                            .labelsHidden()
                            .frame(minWidth: 390)
                        }
                    }
                    GridRow {
                        Label("Monitor output", systemImage: "headphones")
                        if model.outputDevices.isEmpty {
                            Text("No physical output found")
                                .foregroundStyle(.secondary)
                        } else {
                            Picker("", selection: $model.selectedOutputUID) {
                                ForEach(model.outputDevices) { device in
                                    Text(device.outputLabel).tag(device.uid)
                                }
                            }
                            .labelsHidden()
                            .frame(minWidth: 390)
                        }
                    }
                }
                .padding(10)
            }

            GroupBox("Virtual input sources") {
                VStack(spacing: 10) {
                    HStack(spacing: 24) {
                        Toggle("System audio", isOn: $model.systemAudioEnabled)
                        Toggle("Microphone", isOn: $model.microphoneEnabled)
                        Spacer()
                        Text(sourceCombinationText)
                            .font(.caption.weight(.medium))
                            .foregroundStyle(.secondary)
                    }
                    HStack {
                        Toggle("Exclude meeting app", isOn: $model.conferenceTapEnabled)
                            .disabled(!tapIsAvailable)
                        Picker("Meeting app", selection: $model.selectedConferenceBundleID) {
                            Text("Select a running app").tag("")
                            ForEach(model.tapApps) { app in
                                Text(app.name).tag(app.bundleID)
                            }
                        }
                        .disabled(!model.conferenceTapEnabled)
                        Spacer()
                        Text(model.tapStateText)
                            .font(.caption.weight(.medium))
                            .foregroundStyle(.secondary)
                    }
                }
                .padding(10)
            }

            GroupBox("Current implementation") {
                VStack(alignment: .leading, spacing: 8) {
                    Label("Device selection is persisted in UserDefaults.", systemImage: "checkmark.circle")
                    Label("The driver publishes 2-channel input and output streams.", systemImage: "checkmark.circle")
                    Label(outputStatusText, systemImage: outputStatusIcon)
                    Label(inputStatusText, systemImage: inputStatusIcon)
                    Text("Microphone permission: \(model.microphonePermissionState.rawValue)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Text("Control: \(model.controlConnectionState) · Generation: \(model.outputRingGeneration) · Ring fill: \(model.outputRingFillFrames) · Underrun: \(model.outputUnderrunFrames) · Overrun: \(model.outputOverrunFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Virtual input: Generation \(model.mixedRingGeneration) · Ring fill: \(model.mixedRingFillFrames) · Underrun: \(model.mixedUnderrunFrames) · Overrun: \(model.mixedOverrunFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Virtual input indices: Write \(model.mixedWriteFrameIndex) · Read \(model.mixedReadFrameIndex) · Discarded \(model.mixedDiscardedFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("System fan-out: Ring fill \(model.systemFanoutFillFrames) · Underrun: \(model.systemFanoutUnderrunFrames) · Overrun: \(model.systemFanoutOverrunFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Conference tap: \(model.tapStateText) · Ring fill: \(model.tapRingFillFrames) · Overrun: \(model.tapRingOverrunFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Divider()
                    HStack {
                        Button(model.diagnosticsRecording ? "Stop diagnostics" : "Start diagnostics") {
                            if model.diagnosticsRecording {
                                model.stopDiagnostics()
                            } else {
                                model.startDiagnostics()
                            }
                        }
                        Text(model.diagnosticsRecording ? "Recording one sample per second" : "Developer diagnostics are off")
                            .font(.caption.weight(.medium))
                            .foregroundStyle(model.diagnosticsRecording ? .orange : .secondary)
                    }
                    if !model.diagnosticsFilePath.isEmpty {
                        Text("Diagnostics file: \(model.diagnosticsFilePath)")
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                            .textSelection(.enabled)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(10)
            }

            if let error = model.errorMessage {
                Text(error)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
            }

            HStack {
                Button("Refresh devices") {
                    model.refresh(forceInputReconfigure: true, forceOutputReconfigure: true)
                }
                Spacer()
                Text("Install the driver manually; this app never runs sudo.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        .padding(26)
        .onReceive(Timer.publish(every: 1, on: .main, in: .common).autoconnect()) { _ in
            model.refreshRouterStatus()
        }
    }

    private var tapIsAvailable: Bool {
        if #available(macOS 14.2, *) { return true }
        return false
    }

    private var outputStatusText: String {
        switch model.outputRouterState {
        case .stopped: return "Physical output routing is stopped."
        case .starting: return "Physical output routing is starting."
        case .running: return "System audio is routing to the selected physical output."
        case let .unavailable(reason): return "Physical output unavailable: \(reason)"
        case let .failed(reason): return "Physical output routing failed: \(reason)"
        }
    }

    private var outputStatusIcon: String {
        model.outputRouterState == .running ? "waveform.circle.fill" : "waveform.circle"
    }

    private var inputStatusText: String {
        switch model.inputRouterState {
        case .stopped: return "Physical microphone capture is stopped."
        case .waitingForPermission: return "Waiting for microphone permission."
        case .permissionDenied: return "Microphone permission is denied. Virtual input remains silent."
        case .connecting: return "Waiting for the driver control connection."
        case .disconnected: return "Driver control is disconnected. Virtual input remains silent."
        case .starting: return "Physical microphone capture is starting."
        case .running: return "Physical microphone is supplying the virtual input."
        case let .unavailable(reason): return "Physical microphone unavailable: \(reason)"
        case let .unsupportedFormat(reason): return "Physical microphone unsupported: \(reason)"
        case let .failed(reason): return "Physical microphone capture failed: \(reason)"
        }
    }

    private var inputStatusIcon: String {
        model.inputRouterState == .running ? "mic.circle.fill" : "mic.circle"
    }

    private var sourceCombinationText: String {
        switch (model.systemAudioEnabled, model.microphoneEnabled) {
        case (true, true): return "System + microphone"
        case (true, false): return "System only"
        case (false, true): return "Microphone only"
        case (false, false): return "Muted"
        }
    }

    private var driverStatus: some View {
        HStack(spacing: 7) {
            Circle()
                .fill(model.driverInstalled ? Color.green : Color.orange)
                .frame(width: 10, height: 10)
            Text(model.driverInstalled ? "Driver detected" : "Driver not detected")
                .font(.callout.weight(.medium))
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(.quaternary, in: Capsule())
    }
}
