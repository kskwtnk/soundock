import SwiftUI

struct ContentView: View {
    @EnvironmentObject private var model: RouterViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: 22) {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Soundock")
                        .font(.largeTitle.bold())
                    Text("Global system audio and optional microphone → virtual input")
                        .foregroundStyle(.secondary)
                }
                Spacer()
                driverStatus
            }

            GroupBox("Physical devices") {
                Grid(alignment: .leading, horizontalSpacing: 20, verticalSpacing: 16) {
                    GridRow {
                        Label("Microphone", systemImage: "mic")
                        Picker("", selection: $model.selectedInputUID) {
                            Text("None").tag("")
                            if model.inputDevices.isEmpty {
                                Text("No physical microphone found")
                                    .tag("")
                            } else {
                                ForEach(model.inputDevices) { device in
                                    Text(device.inputLabel).tag(device.uid)
                                }
                            }
                        }
                        .labelsHidden()
                        .frame(minWidth: 390)
                    }
                }
                .padding(10)
            }

            GroupBox("Current implementation") {
                VStack(alignment: .leading, spacing: 8) {
                    Label("System audio is captured globally; no app selection is required.", systemImage: "checkmark.circle")
                    Label("Processes using Soundock Virtual Device are automatically excluded.", systemImage: "checkmark.circle")
                    Label("The driver publishes a 2-channel input stream only.", systemImage: "checkmark.circle")
                    Label(inputStatusText, systemImage: inputStatusIcon)
                    Text("Global system capture requires macOS 14.2 or later and the System Audio Recording permission.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Text("Microphone permission: \(model.microphonePermissionState.rawValue)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Text("Control: \(model.controlConnectionState) · Input route: \(String(describing: model.inputRouterState))")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Virtual input: Generation \(model.mixedRingGeneration) · Ring fill: \(model.mixedRingFillFrames) · Underrun: \(model.mixedUnderrunFrames) · Overrun: \(model.mixedOverrunFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Virtual input indices: Write \(model.mixedWriteFrameIndex) · Read \(model.mixedReadFrameIndex) · Discarded \(model.mixedDiscardedFrames) frames")
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Text("Global system tap: \(model.tapStateText) · Ring fill: \(model.tapRingFillFrames) · Overrun: \(model.tapRingOverrunFrames) frames")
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
                    model.refresh(forceInputReconfigure: true)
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

    private var inputStatusText: String {
        switch model.inputRouterState {
        case .stopped: return "Virtual input capture is stopped."
        case .waitingForPermission: return "Waiting for microphone permission."
        case .permissionDenied: return "Microphone permission is denied. Virtual input remains silent."
        case .connecting: return "Waiting for the driver control connection."
        case .disconnected: return "Driver control is disconnected. Virtual input remains silent."
        case .starting: return "Virtual input capture is starting."
        case .running:
            let microphoneText = model.selectedInputUID.isEmpty
                ? "no microphone" : "the selected microphone"
            if model.tapStateText == "Running" {
                return "Global system audio and \(microphoneText) supply the virtual input."
            }
            return "The virtual input is waiting for global system audio capture."
        case let .unavailable(reason): return "Virtual input source unavailable: \(reason)"
        case let .unsupportedFormat(reason): return "Physical microphone unsupported: \(reason)"
        case let .failed(reason): return "Physical microphone capture failed: \(reason)"
        }
    }

    private var inputStatusIcon: String {
        model.inputRouterState == .running ? "mic.circle.fill" : "mic.circle"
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
