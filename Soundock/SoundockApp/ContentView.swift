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
                if model.inputDevices.isEmpty {
                    Text("使用可能なマイクがありません")
                        .tag("")
                } else {
                    ForEach(model.inputDevices) { device in
                        Text(device.inputLabel).tag(device.uid)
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
        if model.systemAudioCaptureUnavailable {
            if #available(macOS 14.2, *) {
                messages.append("システムオーディオ録音をシステム設定で許可してください。")
            } else {
                messages.append("システム音声の取り込みにはmacOS 14.2以降が必要です。")
            }
        }

        switch model.inputRouterState {
        case .waitingForPermission, .permissionDenied:
            if microphonePermissionMessage == nil {
                messages.append("マイクのアクセス許可をシステム設定で許可してください。")
            }
        case .unavailable:
            if !model.systemAudioCaptureUnavailable {
                messages.append("オーディオ入力を準備できません。アプリを再起動してください。")
            }
        case .running:
            break
        case .unsupportedFormat, .failed:
            messages.append("選択したマイクを利用できません。別のマイクを選択してください。")
        case .disconnected:
            messages.append("Soundockのドライバへ接続できません。アプリを再起動してください。")
        case .stopped, .connecting, .starting:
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
