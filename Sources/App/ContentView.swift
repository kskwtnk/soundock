import AppKit
import SwiftUI

struct ContentView: View {
    @EnvironmentObject private var model: RouterViewModel

    var body: some View {
        Text(driverStatusText)

        if model.driverInstalled && model.deviceCount > 0 {
            Divider()
            Text(virtualInputCountText)
            Button(model.addingInput ? "+ 追加中…" : "+ 追加") {
                model.changeInputs(adding: true)
            }
            .disabled(!model.canAddInput)
            Button(model.removingInput ? "− 削除中…" : "− 削除") {
                model.changeInputs(adding: false)
            }
            .disabled(!model.canRemoveInput)
        }
        if let addInputError = model.addInputError {
            Text("⚠︎ \(addInputError)")
        }
        if let removeInputError = model.removeInputError {
            Text("⚠︎ \(removeInputError)")
        }

        Divider()

        Picker("マイク", selection: $model.selectedInputUID) {
            Text("なし").tag("")
            if !model.inputDevices.isEmpty {
                ForEach(model.inputDevices) { device in
                    Text(device.name).tag(device.uid)
                }
            }
        }

        Picker("再生音", selection: $model.captureMode) {
            ForEach(RouterViewModel.CaptureMode.allCases, id: \.self) { mode in
                Text(mode.title).tag(mode)
            }
        }

        if !actionableStatusMessages.isEmpty || model.errorMessage != nil {
            Divider()
            ForEach(actionableStatusMessages, id: \.self) { message in
                Text("⚠︎ \(message)")
            }
            if let error = model.errorMessage {
                Text("⚠︎ \(error)")
            }
        }

        Divider()

        Button("Quit") {
            NSApplication.shared.terminate(nil)
        }
        .keyboardShortcut("q")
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
        if let captureWarning = model.routeStatus.captureWarning {
            messages.append(captureWarning)
        }

        switch model.routeStatus.state {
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

    private var virtualInputCountText: String {
        model.inputLimitReached
            ? "仮想マイク：\(model.deviceCount)本（上限）"
            : "仮想マイク：\(model.deviceCount)本"
    }

    private var driverStatusText: String {
        model.driverInstalled ? "ドライバ使用可能" : "ドライバ未検出"
    }
}
