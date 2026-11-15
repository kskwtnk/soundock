import Foundation
import AppKit
import CoreAudio
import Darwin

// Owner identities are resolved outside the audio callback. An unknown owner
// is never assumed to be unrelated to a consuming app.
struct SoundockProcessObservation: Equatable {
    let objectID: UInt32
    let pid: Int32
    let owner: String?
    let startToken: UInt64
    let outputActive: Bool
}

struct SoundockProcessConsumer: Equatable {
    let device: UInt64
    let pid: Int32
}

struct SoundockProcessSource: Equatable {
    let objectID: UInt32
    let pid: Int32
    let owner: String
    let startToken: UInt64
}

struct SoundockProcessRoutingPlan: Equatable {
    let sources: [SoundockProcessSource]
    // Row-major [active destination][source], copied into the capture graph.
    let selection: [Bool]
    let omittedUnknown: Bool
}

enum SoundockProcessRouting {
    static func plan(
        devices: [UInt64],
        consumers: [SoundockProcessConsumer],
        processes: [SoundockProcessObservation],
        captureAll: Bool
    ) -> SoundockProcessRoutingPlan? {
        guard !devices.isEmpty, devices.allSatisfy({ $0 != 0 }),
              Set(devices).count == devices.count,
              consumers.allSatisfy({ $0.pid > 0 && devices.contains($0.device) }),
              devices.allSatisfy({ device in consumers.contains { $0.device == device } }),
              processes.allSatisfy({ $0.pid > 0 && $0.objectID != 0 && $0.startToken != 0 }),
              Set(processes.map(\.objectID)).count == processes.count,
              Set(processes.map(\.pid)).count == processes.count else { return nil }

        let byPID = Dictionary(uniqueKeysWithValues: processes.map { ($0.pid, $0) })
        var ownersByDevice: [UInt64: Set<String>] = [:]
        var activeOwners = Set<String>()
        var unknownConsumer = false
        for consumer in consumers {
            guard let owner = byPID[consumer.pid]?.owner, !owner.isEmpty else {
                unknownConsumer = true
                continue
            }
            ownersByDevice[consumer.device, default: []].insert(owner)
            activeOwners.insert(owner)
        }
        // A source could be a helper of an unresolved consumer. Until its
        // owner is identified, no system stem is known safe for any input.
        if unknownConsumer {
            return SoundockProcessRoutingPlan(sources: [], selection: [], omittedUnknown: true)
        }

        let consumerPIDs = Set(consumers.map(\.pid))
        var omitted = false
        let candidates: [SoundockProcessSource] = processes.sorted {
            $0.pid == $1.pid ? $0.objectID < $1.objectID : $0.pid < $1.pid
        }.compactMap { process in
            guard process.outputActive || consumerPIDs.contains(process.pid) else { return nil }
            guard let owner = process.owner, !owner.isEmpty else {
                omitted = true
                return nil
            }
            guard captureAll || activeOwners.contains(owner) else { return nil }
            return SoundockProcessSource(
                objectID: process.objectID, pid: process.pid, owner: owner,
                startToken: process.startToken)
        }
        let (selectionCount, overflow) = devices.count.multipliedReportingOverflow(by: candidates.count)
        guard !overflow else { return nil }
        var selection: [Bool] = []
        selection.reserveCapacity(selectionCount)
        for device in devices {
            let own = ownersByDevice[device, default: []]
            for process in candidates {
                selection.append(!own.contains(process.owner))
            }
        }
        return SoundockProcessRoutingPlan(
            sources: candidates, selection: selection, omittedUnknown: omitted)
    }
}

enum SoundockProcessObservationError: Error {
    case unavailable(OSStatus)
    case malformed
}

// Non-RT snapshot. Only processes inside a currently running app bundle are
// attributed to that app. Shared services, unresolvable paths and processes
// whose start time cannot be verified remain unknown and are omitted by the
// planner rather than guessed.
@available(macOS 14.2, *)
struct SoundockProcessObservationProvider {
    func observe() throws -> [SoundockProcessObservation] {
        let appRoots = Set(NSWorkspace.shared.runningApplications.compactMap { app -> String? in
            guard app.activationPolicy != .prohibited, let url = app.bundleURL else { return nil }
            return url.standardizedFileURL.resolvingSymlinksInPath().path
        })
        let ownRoot = Bundle.main.bundleURL.standardizedFileURL.resolvingSymlinksInPath().path
        let objects = try processObjects()
        var result: [SoundockProcessObservation] = []
        for object in objects {
            guard let rawPID = propertyWord(object, kAudioProcessPropertyPID) else { continue }
            let pid = Int32(bitPattern: rawPID)
            guard pid > 0, pid != getpid() else { continue }
            let before = processStartToken(pid)
            let root = appRoot(pid)
            if root == ownRoot { continue }
            let after = processStartToken(pid)
            let confirmedPID = propertyWord(object, kAudioProcessPropertyPID)
            let stable = before != nil && before == after && confirmedPID == rawPID
            let owner = stable && root.map(appRoots.contains) == true ? root : nil
            // A failed running-state query is treated as potentially active.
            let running = propertyWord(object, kAudioProcessPropertyIsRunningOutput)
            result.append(SoundockProcessObservation(
                objectID: object, pid: pid, owner: owner, startToken: stable ? (before ?? 1) : 1,
                outputActive: running.map { $0 != 0 } ?? true))
        }
        return result
    }

    private func processObjects() throws -> [AudioObjectID] {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyProcessObjectList,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain)
        for _ in 0..<3 {
            var bytes: UInt32 = 0
            let sizeStatus = AudioObjectGetPropertyDataSize(
                AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &bytes)
            guard sizeStatus == noErr else { throw SoundockProcessObservationError.unavailable(sizeStatus) }
            guard bytes % UInt32(MemoryLayout<AudioObjectID>.size) == 0 else {
                throw SoundockProcessObservationError.malformed
            }
            if bytes == 0 { return [] }
            var objects = [AudioObjectID](
                repeating: AudioObjectID(kAudioObjectUnknown),
                count: Int(bytes) / MemoryLayout<AudioObjectID>.size)
            let status = objects.withUnsafeMutableBytes { buffer in
                AudioObjectGetPropertyData(
                    AudioObjectID(kAudioObjectSystemObject), &address, 0, nil,
                    &bytes, buffer.baseAddress!)
            }
            if status == kAudioHardwareBadPropertySizeError { continue }
            guard status == noErr else { throw SoundockProcessObservationError.unavailable(status) }
            guard bytes % UInt32(MemoryLayout<AudioObjectID>.size) == 0,
                  Int(bytes) <= objects.count * MemoryLayout<AudioObjectID>.size else {
                throw SoundockProcessObservationError.malformed
            }
            return Array(objects.prefix(Int(bytes) / MemoryLayout<AudioObjectID>.size))
        }
        throw SoundockProcessObservationError.unavailable(kAudioHardwareBadPropertySizeError)
    }

    private func propertyWord(
        _ object: AudioObjectID, _ selector: AudioObjectPropertySelector
    ) -> UInt32? {
        var address = AudioObjectPropertyAddress(
            mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain)
        var value: UInt32 = 0
        var bytes = UInt32(MemoryLayout<UInt32>.size)
        guard AudioObjectGetPropertyData(object, &address, 0, nil, &bytes, &value) == noErr,
              bytes == MemoryLayout<UInt32>.size else { return nil }
        return value
    }

    private func processStartToken(_ pid: Int32) -> UInt64? {
        var info = proc_bsdinfo()
        let size = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, Int32(MemoryLayout<proc_bsdinfo>.size))
        guard size == MemoryLayout<proc_bsdinfo>.size, info.pbi_pid == UInt32(pid) else { return nil }
        let (seconds, overflow) = UInt64(info.pbi_start_tvsec).multipliedReportingOverflow(by: 1_000_000)
        guard !overflow else { return nil }
        let (token, overflow2) = seconds.addingReportingOverflow(UInt64(info.pbi_start_tvusec))
        return overflow2 || token == 0 ? nil : token
    }

    private func appRoot(_ pid: Int32) -> String? {
        var path = [CChar](repeating: 0, count: 4 * Int(MAXPATHLEN))
        let length = path.withUnsafeMutableBytes { bytes in
            proc_pidpath(pid, bytes.baseAddress, UInt32(bytes.count))
        }
        guard length > 0, Int(length) < path.count, path[Int(length)] == 0 else { return nil }
        let url = URL(fileURLWithPath: String(cString: path)).standardizedFileURL.resolvingSymlinksInPath()
        var current = URL(fileURLWithPath: "/", isDirectory: true)
        for component in url.pathComponents.dropFirst() {
            current.appendPathComponent(component)
            if current.pathExtension.lowercased() == "app" {
                return current.standardizedFileURL.resolvingSymlinksInPath().path
            }
        }
        return nil
    }
}
