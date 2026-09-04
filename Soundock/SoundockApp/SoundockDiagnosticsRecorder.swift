import Foundation

final class SoundockDiagnosticsRecorder {
    static let header = [
        "schema_version", "session_id", "wall_time", "monotonic_ns",
        "control_state", "output_state", "input_state", "tap_state",
        "input_uid", "output_uid", "selected_app_count", "selected_running_app_count",
        "microphone_included", "inclusive_tap_enabled", "mixed_consumer_active", "reconnect_count",
        "last_disconnect_reason", "silence_started_monotonic_ns",
        "last_recovery_monotonic_ns",
        "input_sample_rate", "input_buffer_frames", "input_latency_frames",
        "input_safety_offset_frames", "output_sample_rate", "output_buffer_frames",
        "output_latency_frames", "output_safety_offset_frames",
        "system_valid", "system_generation", "system_capacity", "system_fill", "system_underrun",
        "system_overrun", "system_write_index", "system_read_index", "system_discarded",
        "mixed_valid", "mixed_generation", "mixed_capacity", "mixed_fill", "mixed_underrun",
        "mixed_overrun", "mixed_write_index", "mixed_read_index", "mixed_discarded",
        "fanout_valid", "fanout_generation", "fanout_capacity", "fanout_fill", "fanout_underrun",
        "fanout_overrun", "fanout_write_index", "fanout_read_index", "fanout_discarded",
        "tap_valid", "tap_generation", "tap_capacity", "tap_fill", "tap_underrun", "tap_overrun",
        "tap_write_index", "tap_read_index", "tap_discarded",
        "output_callback_valid", "output_callback_count", "output_callback_frames", "output_host_time",
        "output_sample_time", "output_last_frames", "output_timestamp_flags",
        "input_callback_valid", "input_callback_count", "input_callback_frames", "input_host_time",
        "input_sample_time", "input_last_frames", "input_timestamp_flags",
        "tap_callback_valid", "tap_callback_count", "tap_callback_frames", "tap_host_time",
        "tap_sample_time", "tap_last_frames", "tap_timestamp_flags"
    ]

    private(set) var fileURL: URL?
    private(set) var sessionID = ""
    private var fileHandle: FileHandle?
    var isRecording: Bool { fileHandle != nil }

    func start() throws -> URL {
        stop()
        let manager = FileManager.default
        let base = try manager.url(
            for: .applicationSupportDirectory,
            in: .userDomainMask,
            appropriateFor: nil,
            create: true
        )
        let directory = base
            .appendingPathComponent("Soundock", isDirectory: true)
            .appendingPathComponent("Diagnostics", isDirectory: true)
        try manager.createDirectory(at: directory, withIntermediateDirectories: true)

        sessionID = UUID().uuidString.lowercased()
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyyMMdd-HHmmss"
        let name = "soundock-diagnostics-\(formatter.string(from: Date()))-\(sessionID.prefix(8)).csv"
        let url = directory.appendingPathComponent(name)
        guard manager.createFile(atPath: url.path, contents: nil) else {
            throw CocoaError(.fileWriteUnknown)
        }
        let handle = try FileHandle(forWritingTo: url)
        fileURL = url
        fileHandle = handle
        do {
            try write(Self.header)
        } catch {
            self.fileHandle = nil
            try? handle.close()
            throw error
        }
        return url
    }

    func append(_ fields: [String]) throws {
        guard fields.count == Self.header.count else {
            throw CocoaError(.fileWriteInapplicableStringEncoding)
        }
        try write(fields)
    }

    func stop() {
        guard let fileHandle else { return }
        try? fileHandle.synchronize()
        try? fileHandle.close()
        self.fileHandle = nil
    }

    private func write(_ fields: [String]) throws {
        guard let fileHandle else { throw CocoaError(.fileNoSuchFile) }
        let row = fields.map(Self.escape).joined(separator: ",") + "\n"
        guard let data = row.data(using: .utf8) else {
            throw CocoaError(.fileWriteInapplicableStringEncoding)
        }
        try fileHandle.write(contentsOf: data)
    }

    private static func escape(_ value: String) -> String {
        guard value.contains(",") || value.contains("\"") || value.contains("\n") else {
            return value
        }
        return "\"\(value.replacingOccurrences(of: "\"", with: "\"\""))\""
    }
}
