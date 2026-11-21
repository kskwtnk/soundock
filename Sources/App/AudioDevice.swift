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
    case monitoring(OSStatus)
    case malformedProperty(String)

    var errorDescription: String? {
        switch self {
        case let .coreAudio(status, _):
            return "オーディオ処理に失敗しました（ステータス \(status)）。"
        case let .monitoring(status):
            return "オーディオデバイスの監視登録に失敗しました（ステータス \(status)）。"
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

    func inputConfiguration(forUID uid: String) throws -> SoundockInputConfiguration? {
        guard let id = try deviceID(forUID: uid) else { return nil }
        return SoundockInputConfiguration(
            uid: uid, deviceID: id,
            channels: try channelCount(id, scope: kAudioObjectPropertyScopeInput),
            sampleRate: try scalarProperty(id, kAudioDevicePropertyNominalSampleRate, initial: 0.0),
            isAlive: try scalarProperty(id, kAudioDevicePropertyDeviceIsAlive, initial: UInt32(0)) != 0
        )
    }

    typealias Catalog = (inputs: [AudioDevice], virtualCount: Int, installed: Bool)

    // Enumerate once, counting actual HAL devices rather than an unpublished manifest.
    func catalog() throws -> Catalog {
        var inputs: [AudioDevice] = []
        var virtualCount = 0
        let prefix = Self.virtualDeviceUID + "."
        for id in try deviceIDs() {
            guard let uid = try? stringProperty(id, kAudioDevicePropertyDeviceUID) else { continue }
            if uid == Self.virtualDeviceUID {
                virtualCount += 1
                continue
            }
            if uid.hasPrefix(prefix) {
                let suffix = String(uid.dropFirst(prefix.count))
                if let number = UInt64(suffix), number >= 2, String(number) == suffix {
                    virtualCount += 1
                }
            }
            guard let transport = try? scalarProperty(id, kAudioDevicePropertyTransportType, initial: UInt32(0)),
                  transport != kAudioDeviceTransportTypeVirtual,
                  transport != kAudioDeviceTransportTypeAggregate,
                  let name = try? stringProperty(id, kAudioObjectPropertyName),
                  let channels = try? channelCount(id, scope: kAudioObjectPropertyScopeInput),
                  channels > 0 else { continue }
            inputs.append(AudioDevice(id: id, uid: uid, name: name, inputChannels: channels))
        }
        inputs.sort { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
        return (inputs, virtualCount, (try? deviceID(forUID: Self.virtualDeviceUID)) != nil)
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

    private func scalarProperty<T>(
        _ id: AudioObjectID, _ selector: AudioObjectPropertySelector, initial: T
    ) throws -> T {
        var address = AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain)
        var byteCount = UInt32(MemoryLayout<T>.size)
        var value = initial
        let status = withUnsafeMutableBytes(of: &value) {
            AudioObjectGetPropertyData(id, &address, 0, nil, &byteCount, $0.baseAddress!)
        }
        try check(status, "Reading numeric property \(selector)")
        return value
    }

    private func check(_ status: OSStatus, _ operation: String) throws {
        guard status == noErr else { throw AudioDeviceError.coreAudio(status, operation) }
    }
}

// Owns registration and partial-install cleanup for both HAL notification sets.
final class AudioPropertyListener {
    let id: AudioObjectID
    private var addresses: [AudioObjectPropertyAddress] = []
    private let listener: AudioObjectPropertyListenerBlock

    init(id: AudioObjectID,
         properties: [(AudioObjectPropertySelector, AudioObjectPropertyScope)],
         onChange: @escaping @MainActor () -> Void) throws {
        self.id = id
        listener = { _, _ in Task { @MainActor in onChange() } }
        for (selector, scope) in properties {
            var address = AudioObjectPropertyAddress(
                mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
            let status = AudioObjectAddPropertyListenerBlock(id, &address, .main, listener)
            guard status == noErr else {
                throw AudioDeviceError.monitoring(status)
            }
            addresses.append(address)
        }
    }

    deinit {
        for index in addresses.indices {
            AudioObjectRemovePropertyListenerBlock(id, &addresses[index], .main, listener)
        }
    }
}
