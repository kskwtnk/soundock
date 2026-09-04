import SwiftUI

@main
struct SoundockApp: App {
    @StateObject private var model = RouterViewModel()

    var body: some Scene {
        WindowGroup {
            ContentView()
                .environmentObject(model)
                .frame(minWidth: 620, minHeight: 680)
        }
        .windowResizability(.contentSize)
    }
}
