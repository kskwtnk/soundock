// Polling must observe mapping identity, not just the connection enum:
// Connecting can begin and end entirely between two UI updates.
struct SoundockControlObservation {
    private var state: UInt32
    private var generation: UInt64 = 0

    init(state: UInt32) {
        self.state = state
    }

    mutating func update(state: UInt32, generation: UInt64) -> Bool {
        let changed = self.state != state ||
            (generation != 0 && self.generation != generation)
        self.state = state
        // A temporarily unavailable stats snapshot is not a new mapping.
        if generation != 0 {
            self.generation = generation
        }
        return changed
    }
}
