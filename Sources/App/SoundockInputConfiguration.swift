// Device IDs and formats can change while a persistent UID stays the same.
struct SoundockInputConfiguration: Equatable {
    let uid: String
    let deviceID: UInt32
    let channels: Int
    let sampleRate: Double
    var isAlive: Bool = true
}

struct SoundockInputFailureGate {
    private var failedInput: SoundockInputConfiguration?
    private var attempts = 0
    private var retryAfter = 0.0

    func allows(_ input: SoundockInputConfiguration, now: Double = 0) -> Bool {
        failedInput != input || (attempts < 3 && now >= retryAfter)
    }

    mutating func record(_ input: SoundockInputConfiguration, permanent: Bool = true, now: Double = 0) {
        if failedInput != input { attempts = 0 }
        failedInput = input
        attempts = permanent ? 3 : attempts + 1
        retryAfter = now + 2
    }

    mutating func clear() {
        failedInput = nil
        attempts = 0
    }
}
