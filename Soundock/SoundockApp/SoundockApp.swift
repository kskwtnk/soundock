import SwiftUI

@main
struct SoundockApp: App {
    @StateObject private var model = RouterViewModel()

    var body: some Scene {
        MenuBarExtra("Soundock", systemImage: "waveform") {
            ContentView()
                .environmentObject(model)
        }
        .menuBarExtraStyle(.window)
    }
}
