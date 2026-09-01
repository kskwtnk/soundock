import Combine
import Foundation

@MainActor
final class RouterViewModel: ObservableObject {
    @Published private(set) var inputDevices: [AudioDevice] = []
    @Published private(set) var outputDevices: [AudioDevice] = []
    @Published private(set) var driverInstalled = false
    @Published private(set) var errorMessage: String?

    @Published var selectedInputUID: String {
        didSet { defaults.set(selectedInputUID, forKey: Keys.inputUID) }
    }
    @Published var selectedOutputUID: String {
        didSet { defaults.set(selectedOutputUID, forKey: Keys.outputUID) }
    }

    private enum Keys {
        static let inputUID = "selectedPhysicalInputUID"
        static let outputUID = "selectedPhysicalOutputUID"
    }

    private let defaults: UserDefaults
    private let service = AudioDeviceService()

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        selectedInputUID = defaults.string(forKey: Keys.inputUID) ?? ""
        selectedOutputUID = defaults.string(forKey: Keys.outputUID) ?? ""
        refresh()
    }

    func refresh() {
        do {
            let all = try service.devices()
            inputDevices = all.filter { $0.inputChannels > 0 }
            outputDevices = all.filter { $0.outputChannels > 0 }
            driverInstalled = service.virtualDeviceIsInstalled()
            selectFallbacksIfNeeded()
            errorMessage = nil
        } catch {
            errorMessage = error.localizedDescription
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
