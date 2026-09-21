import SwiftUI

struct ContentView: View {
    @EnvironmentObject private var model: RouterViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: 24) {
            HStack(spacing: 16) {
                Text("Soundock")
                    .font(.largeTitle.bold())
                driverStatus
            }

            Picker("マイク", selection: $model.selectedInputUID) {
                Text("なし").tag("")
                if !model.inputDevices.isEmpty {
                    ForEach(model.inputDevices) { device in
                        Text(device.name).tag(device.uid)
                    }
                }
            }

            if !actionableStatusMessages.isEmpty {
                VStack(alignment: .leading, spacing: 8) {
                    ForEach(actionableStatusMessages, id: \.self) { message in
                        HStack(alignment: .firstTextBaseline, spacing: 8) {
                            Image(systemName: "exclamationmark.triangle.fill")
                            Text(message)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .font(.callout)
                .foregroundStyle(.orange)
            }

            if let error = model.errorMessage {
                Text(error)
                    .font(.callout)
                    .foregroundStyle(.orange)
                    .textSelection(.enabled)
            }
        }
        .padding(.top, 16)
        .padding(.bottom, 32)
        .padding(.horizontal, 24)
        .onReceive(Timer.publish(every: 1, on: .main, in: .common).autoconnect()) { _ in
            model.refreshRouterStatus()
        }
    }

    private var microphonePermissionMessage: String? {
        guard !model.selectedInputUID.isEmpty else { return nil }
        switch model.microphonePermissionState {
        case .denied:
            return "マイクのアクセス許可をシステム設定で許可してください。"
        case .restricted:
            return "このMacではマイクへのアクセスが制限されています。"
        case .notRequired, .notDetermined, .authorized:
            return nil
        }
    }

    private var actionableStatusMessages: [String] {
        guard model.driverInstalled else {
            return ["Soundockのドライバをインストールしてください。"]
        }
        var messages: [String] = []
        if let microphonePermissionMessage {
            messages.append(microphonePermissionMessage)
        }
        if let systemAudioCaptureFailureMessage = model.systemAudioCaptureFailureMessage {
            messages.append(systemAudioCaptureFailureMessage)
        }

        switch model.inputRouterState {
        case .permissionDenied:
            if microphonePermissionMessage == nil {
                messages.append("マイクのアクセス許可をシステム設定で許可してください。")
            }
        case .unavailable:
            if model.systemAudioCaptureFailureMessage == nil {
                messages.append("オーディオ入力を準備できません。アプリを再起動してください。")
            }
        case .running:
            break
        case .failed:
            messages.append("選択したマイクを利用できません。別のマイクを選択してください。")
        case .stopped, .connecting:
            break
        }
        return messages
    }

    private var driverStatusText: String {
        model.driverInstalled ? "ドライバを検出" : "要設定"
    }

    private var driverStatusColor: Color {
        model.driverInstalled ? .green : .orange
    }

    private var driverStatus: some View {
        HStack(spacing: 6){
            Circle()
                .fill(driverStatusColor)
                .frame(width: 8, height: 8)
            Text(driverStatusText)
                .font(.callout.weight(.medium))
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 4)
        .background(.quaternary, in: Capsule())
    }
}
