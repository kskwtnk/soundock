import CoreAudio
import Foundation

struct AudioDevice: Identifiable, Hashable {
    let id: AudioDeviceID
    let uid: String
    let name: String
    let inputChannels: Int

}

enum AudioDeviceError: LocalizedError {
    case coreAudio(OSStatus, String)
    case malformedProperty(String)

    var errorDescription: String? {
        switch self {
        case let .coreAudio(status, _):
            return "オーディオ処理に失敗しました（ステータス \(status)）。"
        case .malformedProperty:
            return "オーディオデバイスから不正なデータを受信しました。"
        }
    }
}

struct AudioDeviceService {
    static let virtualDeviceUID =
        Bundle.main.object(forInfoDictionaryKey: "SoundockVirtualDeviceUID") as? String
        ?? "com.kskwtnk.soundock.device"

    /// Resolves a persistent UID again immediately before configuring an AUHAL.
    /// AudioDeviceID values are not persistent across device re-enumeration.
    func deviceID(forUID uid: String) throws -> AudioDeviceID? {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyTranslateUIDToDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var qualifier = uid as CFString
        var deviceID = AudioDeviceID(kAudioObjectUnknown)
        var byteCount = UInt32(MemoryLayout<AudioDeviceID>.size)
        let status = withUnsafePointer(to: &qualifier) {
            AudioObjectGetPropertyData(
                AudioObjectID(kAudioObjectSystemObject),
                &address,
                UInt32(MemoryLayout<CFString>.size),
                $0,
                &byteCount,
                &deviceID
            )
        }
        try check(status, "Translating audio device UID")
        return deviceID == AudioDeviceID(kAudioObjectUnknown) ? nil : deviceID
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

    func inputConfiguration(forUID uid: String) throws -> SoundockInputConfiguration? {
        guard let id = try deviceID(forUID: uid) else { return nil }
        return SoundockInputConfiguration(
            uid: uid, deviceID: id,
            channels: try channelCount(id, scope: kAudioObjectPropertyScopeInput),
            sampleRate: try nominalSampleRate(for: id),
            isAlive: try uint32Property(id, kAudioDevicePropertyDeviceIsAlive) != 0
        )
    }

    func devices() throws -> [AudioDevice] {
        let ids = try deviceIDs()
        return ids.compactMap { id in
            guard let uid = try? stringProperty(id, kAudioDevicePropertyDeviceUID) else {
                return nil
            }
            guard uid != Self.virtualDeviceUID else { return nil }
            guard let transportType = try? uint32Property(
                id, kAudioDevicePropertyTransportType
            ) else { return nil }
            guard transportType != kAudioDeviceTransportTypeVirtual,
                  transportType != kAudioDeviceTransportTypeAggregate else {
                return nil
            }
            guard let name = try? stringProperty(id, kAudioObjectPropertyName),
                  let inputChannels = try? channelCount(
                    id, scope: kAudioObjectPropertyScopeInput
                  ) else { return nil }
            return AudioDevice(id: id, uid: uid, name: name, inputChannels: inputChannels)
        }
        .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    // Count actual HAL devices, not a manifest announced before publication.
    func virtualDeviceCount() throws -> Int {
        try deviceIDs().reduce(into: 0) { count, id in
            guard let uid = try? stringProperty(id, kAudioDevicePropertyDeviceUID) else { return }
            if uid == Self.virtualDeviceUID {
                count += 1
                return
            }
            let prefix = Self.virtualDeviceUID + "."
            guard uid.hasPrefix(prefix) else { return }
            let suffix = String(uid.dropFirst(prefix.count))
            guard let number = UInt64(suffix), number >= 2, String(number) == suffix else { return }
            count += 1
        }
    }

    private func deviceIDs() throws -> [AudioDeviceID] {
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

        guard byteCount % UInt32(MemoryLayout<AudioDeviceID>.size) == 0,
              Int(byteCount) <= ids.count * MemoryLayout<AudioDeviceID>.size else {
            throw AudioDeviceError.malformedProperty("device list")
        }
        return Array(ids.prefix(Int(byteCount) / MemoryLayout<AudioDeviceID>.size))
    }

    func virtualDeviceIsInstalled() -> Bool {
        (try? deviceID(forUID: Self.virtualDeviceUID)) != nil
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

    private func uint32Property(
        _ id: AudioObjectID,
        _ selector: AudioObjectPropertySelector,
        scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal
    ) throws -> UInt32 {
        var address = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: scope,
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
