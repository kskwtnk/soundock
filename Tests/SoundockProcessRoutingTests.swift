import Foundation

@main
struct SoundockProcessRoutingTests {
    static func main() {
        let devices: [UInt64] = [1, 2, 3]
        let consumers = [
            SoundockProcessConsumer(device: 1, pid: 10),
            SoundockProcessConsumer(device: 2, pid: 20),
            SoundockProcessConsumer(device: 3, pid: 30)
        ]
        let processes = [
            SoundockProcessObservation(objectID: 110, pid: 10, owner: "A", startToken: 1, outputActive: false),
            SoundockProcessObservation(objectID: 111, pid: 11, owner: "A", startToken: 2, outputActive: true),
            SoundockProcessObservation(objectID: 120, pid: 20, owner: "B", startToken: 3, outputActive: false),
            SoundockProcessObservation(objectID: 121, pid: 21, owner: "B", startToken: 4, outputActive: true),
            SoundockProcessObservation(objectID: 130, pid: 30, owner: "C", startToken: 5, outputActive: false),
            SoundockProcessObservation(objectID: 140, pid: 40, owner: "Music", startToken: 6, outputActive: true),
            SoundockProcessObservation(objectID: 199, pid: 99, owner: nil, startToken: 7, outputActive: true)
        ]
        let active = SoundockProcessRouting.plan(
            devices: devices, consumers: consumers, processes: processes, captureAll: false)!
        precondition(active.sources.map(\.pid) == [10, 11, 20, 21, 30])
        precondition(active.selection == [
            false, false, true, true, true,
            true, true, false, false, true,
            true, true, true, true, false
        ])
        precondition(active.omittedUnknown)
        let all = SoundockProcessRouting.plan(
            devices: devices, consumers: consumers, processes: processes, captureAll: true)!
        precondition(all.sources.map(\.pid) == [10, 11, 20, 21, 30, 40])
        precondition(all.selection == [
            false, false, true, true, true, true,
            true, true, false, false, true, true,
            true, true, true, true, false, true
        ])
        precondition(all.omittedUnknown)

        // Two apps selecting one input both have their outputs excluded from
        // that shared input and cannot hear each other there.
        let grouped = [
            SoundockProcessConsumer(device: 1, pid: 10),
            SoundockProcessConsumer(device: 1, pid: 20),
            SoundockProcessConsumer(device: 2, pid: 30)
        ]
        let groupPlan = SoundockProcessRouting.plan(
            devices: [1, 2], consumers: grouped, processes: processes, captureAll: false)!
        precondition(groupPlan.selection == [
            false, false, false, false, true,
            true, true, true, true, false
        ])

        // Missing/unknown input ownership blocks every system stem, not just
        // the process with an unresolved PID.
        let unknown = consumers + [SoundockProcessConsumer(device: 1, pid: 99)]
        let safe = SoundockProcessRouting.plan(
            devices: devices, consumers: unknown, processes: processes, captureAll: true)!
        precondition(safe.sources.isEmpty && safe.selection.isEmpty && safe.omittedUnknown)
        precondition(SoundockProcessRouting.plan(
            devices: [1, 1], consumers: consumers, processes: processes, captureAll: true) == nil)
        precondition(SoundockProcessRouting.plan(
            devices: [1, 2, 3, 4], consumers: consumers, processes: processes, captureAll: true) == nil)
        precondition(SoundockProcessRouting.plan(
            devices: devices, consumers: consumers, processes: processes + [processes[0]],
            captureAll: true) == nil)
        print("Process owner grouping, shared input, scope and unknown-owner safety passed")
    }
}
