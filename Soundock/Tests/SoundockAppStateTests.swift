@main
struct SoundockAppStateTests {
    static func main() {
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

        print("App state regression tests passed")
    }
}
