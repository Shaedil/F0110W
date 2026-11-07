import Foundation

/// Guesses whether the keyboard is charging. The firmware does not report USB power, but its
/// battery reading only goes up while on USB, about 1% every 5 to 6 minutes. The low battery
/// pause also only lifts on USB. So either of those recently means it is plugged in.
struct ChargeTrend {
    /// How long one rise counts for. Longer than the usual gap between rises on USB.
    static let window: TimeInterval = 15 * 60
    /// A bigger jump is the reading settling after a reboot, not charging.
    static let maxStep = 3

    private var last: Int?
    /// When the last sign of charging came in.
    private(set) var seenAt: Date?

    mutating func battery(_ level: Int, at now: Date) {
        defer { last = level }
        guard let last else { return }
        if level < last {
            seenAt = nil
        } else if level > last, level - last <= Self.maxStep {
            seenAt = now
        }
    }

    mutating func keysResumed(at now: Date) { seenAt = now }

    /// A reading from a new link is not compared with one from before the drop.
    mutating func disconnected() { last = nil }

    func isCharging(at now: Date) -> Bool {
        guard let seenAt else { return false }
        return now.timeIntervalSince(seenAt) < Self.window
    }

    /// When `isCharging` turns false if nothing new comes in.
    var expiresAt: Date? { seenAt?.addingTimeInterval(Self.window) }
}
