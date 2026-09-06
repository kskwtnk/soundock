import Foundation

@main
struct SoundockAppStateTests {
    static func main() throws {
        let stopped: UInt32 = 0
        let connecting: UInt32 = 1
        let connected: UInt32 = 2
        var observation = SoundockControlObservation(state: stopped)
        precondition(!observation.update(state: stopped, generation: 0))
        precondition(observation.update(state: connecting, generation: 0))
        precondition(observation.update(state: connected, generation: 1))
        precondition(!observation.update(state: connected, generation: 1))
        // Reproduce a reset that completes before the next one-second poll.
        precondition(observation.update(state: connected, generation: 2))
        precondition(!observation.update(state: connected, generation: 2))
        // Missing stats must not cause repeated stop/start or forget the mapping.
        precondition(!observation.update(state: connected, generation: 0))
        precondition(!observation.update(state: connected, generation: 2))
        // A slower reset is still observed normally.
        precondition(observation.update(state: connecting, generation: 2))
        precondition(observation.update(state: connected, generation: 3))
        // Service restarts can reset the counter rather than increment it.
        precondition(observation.update(state: connected, generation: 1))

        let recorder = SoundockDiagnosticsRecorder()
        let directory = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
        let url = try recorder.start(directory: directory)
        // v5 serializer layout: driver acknowledgement appended to connection + timing + two rings + two clocks.
        let fields = (0..<(17 + 4 + 9 + 9 + 7 + 7 + 1)).map(String.init)
        precondition(SoundockDiagnosticsRecorder.header.count == fields.count)
        precondition(SoundockDiagnosticsRecorder.header[20] == "input_safety_offset_frames")
        try recorder.append(fields)
        recorder.stop()
        let rows = try String(contentsOf: url, encoding: .utf8).split(separator: "\n")
        precondition(rows.count == 2)
        precondition(rows[1].split(separator: ",").count == 54)
        precondition(!recorder.isRecording)
        print("App state and CSV writer regression tests passed: \(url.path)")
    }
}
