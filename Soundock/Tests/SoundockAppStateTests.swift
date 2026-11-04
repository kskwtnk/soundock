@main
struct SoundockAppStateTests {
    static func main() {
        let airPods = SoundockInputConfiguration(uid: "airpods", deviceID: 147, channels: 1, sampleRate: 24_000)
        var failureGate = SoundockInputFailureGate()
        precondition(failureGate.allows(airPods))
        failureGate.record(airPods)
        // Mapping changes and unrelated device notifications do not unblock a
        // permanently failing microphone; only its identity/format or a user retry.
        for _ in 0..<100 { precondition(!failureGate.allows(airPods)) }
        precondition(failureGate.allows(SoundockInputConfiguration(
            uid: "airpods", deviceID: 147, channels: 1, sampleRate: 16_000)))
        precondition(failureGate.allows(SoundockInputConfiguration(
            uid: "airpods", deviceID: 148, channels: 1, sampleRate: 24_000)))
        failureGate.clear()
        precondition(failureGate.allows(airPods))
        // Temporary HAL errors get three attempts, never a notification-driven loop.
        failureGate.record(airPods, permanent: false, now: 10)
        precondition(!failureGate.allows(airPods, now: 11))
        precondition(failureGate.allows(airPods, now: 12))
        failureGate.record(airPods, permanent: false, now: 12)
        precondition(failureGate.allows(airPods, now: 14))
        failureGate.record(airPods, permanent: false, now: 14)
        precondition(!failureGate.allows(airPods, now: 1000))
        print("App state regression tests passed")
    }
}
