import CoreAudio
import Foundation

struct AudioDevice: Identifiable, Hashable {
    let id: AudioDeviceID
    let uid: String
    let name: String
    let inputChannels: Int
    let outputChannels: Int

    var inputLabel: String { "\(name) — \(inputChannels) ch" }
    var outputLabel: String { "\(name) — \(outputChannels) ch" }
}

enum AudioDeviceError: LocalizedError {
    case coreAudio(OSStatus, String)
    case malformedProperty(String)

    var errorDescription: String? {
        switch self {
        case let .coreAudio(status, operation):
            return "\(operation) failed (Core Audio status \(status))."
        case let .malformedProperty(property):
            return "Core Audio returned malformed \(property) data."
        }
    }
}

struct AudioDeviceService {
    static let virtualDeviceUID = "com.kskwtnk.soundock.device"

    /// Resolves a persistent UID again immediately before configuring an AUHAL.
    /// AudioDeviceID values are not persistent across device re-enumeration.
    func deviceID(forUID uid: String) throws -> AudioDeviceID? {
        try devicesIncludingVirtual().first(where: { $0.uid == uid })?.id
    }

    func nominalSampleRate(for deviceID: AudioDeviceID) throws -> Double {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyNominalSampleRate,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount = UInt32(MemoryLayout<Double>.size)
        var value = 0.0
        try check(
            AudioObjectGetPropertyData(deviceID, &address, 0, nil, &byteCount, &value),
            "Reading nominal sample rate"
        )
        return value
    }

    func supportsMVPOutput(_ device: AudioDevice) throws -> Bool {
        guard device.outputChannels == 2 else { return false }
        guard let id = try deviceID(forUID: device.uid) else { return false }
        return abs(try nominalSampleRate(for: id) - 48_000.0) < 0.5
    }

    func devices() throws -> [AudioDevice] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount: UInt32 = 0
        try check(
            AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &byteCount),
            "Reading the audio device list size"
        )

        let count = Int(byteCount) / MemoryLayout<AudioDeviceID>.size
        var ids = Array(repeating: AudioDeviceID(kAudioObjectUnknown), count: count)
        try check(
            AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &byteCount, &ids),
            "Reading the audio device list"
        )

        return try ids.compactMap { id in
            let uid = try stringProperty(id, kAudioDevicePropertyDeviceUID)
            guard uid != Self.virtualDeviceUID else { return nil }
            let transportType = try uint32Property(id, kAudioDevicePropertyTransportType)
            guard transportType != kAudioDeviceTransportTypeVirtual,
                  transportType != kAudioDeviceTransportTypeAggregate else {
                return nil
            }
            return AudioDevice(
                id: id,
                uid: uid,
                name: try stringProperty(id, kAudioObjectPropertyName),
                inputChannels: try channelCount(id, scope: kAudioObjectPropertyScopeInput),
                outputChannels: try channelCount(id, scope: kAudioObjectPropertyScopeOutput)
            )
        }
        .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    func virtualDeviceIsInstalled() -> Bool {
        guard let devices = try? devicesIncludingVirtual() else { return false }
        return devices.contains { $0.uid == Self.virtualDeviceUID }
    }

    private func devicesIncludingVirtual() throws -> [(id: AudioDeviceID, uid: String)] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount: UInt32 = 0
        try check(AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &byteCount), "Reading device list size")
        var ids = Array(repeating: AudioDeviceID(kAudioObjectUnknown), count: Int(byteCount) / MemoryLayout<AudioDeviceID>.size)
        try check(AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &byteCount, &ids), "Reading device list")
        return try ids.map { ($0, try stringProperty($0, kAudioDevicePropertyDeviceUID)) }
    }

    private func stringProperty(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector) throws -> String {
        var address = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount = UInt32(MemoryLayout<CFString?>.size)
        var value: CFString?
        let status = withUnsafeMutablePointer(to: &value) {
            AudioObjectGetPropertyData(id, &address, 0, nil, &byteCount, $0)
        }
        try check(status, "Reading string property \(selector)")
        guard let value else { throw AudioDeviceError.malformedProperty("string") }
        return value as String
    }

    private func channelCount(_ id: AudioObjectID, scope: AudioObjectPropertyScope) throws -> Int {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: scope,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount: UInt32 = 0
        try check(AudioObjectGetPropertyDataSize(id, &address, 0, nil, &byteCount), "Reading stream configuration size")
        guard byteCount >= MemoryLayout<AudioBufferList>.size else { return 0 }

        let storage = UnsafeMutableRawPointer.allocate(byteCount: Int(byteCount), alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { storage.deallocate() }
        let list = storage.bindMemory(to: AudioBufferList.self, capacity: 1)
        try check(AudioObjectGetPropertyData(id, &address, 0, nil, &byteCount, list), "Reading stream configuration")
        return UnsafeMutableAudioBufferListPointer(list).reduce(0) { $0 + Int($1.mNumberChannels) }
    }

    private func uint32Property(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector) throws -> UInt32 {
        var address = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var byteCount = UInt32(MemoryLayout<UInt32>.size)
        var value: UInt32 = 0
        try check(
            AudioObjectGetPropertyData(id, &address, 0, nil, &byteCount, &value),
            "Reading UInt32 property \(selector)"
        )
        return value
    }

    private func check(_ status: OSStatus, _ operation: String) throws {
        guard status == noErr else { throw AudioDeviceError.coreAudio(status, operation) }
    }
}
