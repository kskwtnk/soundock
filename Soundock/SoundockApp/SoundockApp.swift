import SwiftUI

@main
struct SoundockApp: App {
    @StateObject private var model = RouterViewModel()

    var body: some Scene {
        WindowGroup {
            ContentView()
                .environmentObject(model)
        }
        .windowStyle(.hiddenTitleBar)
        .windowResizability(.contentSize)
    }
}
