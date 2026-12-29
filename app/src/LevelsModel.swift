// SPDX-License-Identifier: BSL-1.0
import Combine
import Foundation

/// The meters: they rise at once and fall slowly, so that short sounds can be seen.
@MainActor
final class LevelsModel: ObservableObject {
    nonisolated static let channelCount = 8
    nonisolated static let floor = -60.0            // dB; the lower end of the meters
    static let fall = 40.0              // dB per second
    static let interval = 0.04
    static let patience = 0.5           // seconds without news after which nothing sounds any more

    /// dB; `floor` = silent. Above 0 is possible.
    @Published private(set) var shown = [Double](repeating: floor, count: channelCount)

    private var latest = [Double](repeating: floor, count: channelCount)
    private var arrived = 0.0
    private var stepped = 0.0
    private var timer: Timer?

    var isAtRest: Bool { shown.allSatisfy { $0 <= Self.floor } && latest.allSatisfy { $0 <= Self.floor } }

    func receive(_ linear: [Float], at now: Double = ProcessInfo.processInfo.systemUptime) {
        latest = (0..<Self.channelCount).map { $0 < linear.count ? Self.decibels(linear[$0]) : Self.floor }
        arrived = now
        guard timer == nil, !isAtRest else { return }
        stepped = now
        step(at: now)
        let timer = Timer(timeInterval: Self.interval, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.step(at: ProcessInfo.processInfo.systemUptime) }
        }
        // Also while a menu is open or the window is resized.
        RunLoop.main.add(timer, forMode: .common)
        self.timer = timer
    }

    func step(at now: Double) {
        if now - arrived > Self.patience { latest = latest.map { _ in Self.floor } }
        let drop = max(now - stepped, 0) * Self.fall
        stepped = now
        let next = zip(shown, latest).map { max($1, $0 - drop, Self.floor) }
        if next != shown { shown = next }
        if isAtRest { stop() }
    }

    func reset() {
        latest = latest.map { _ in Self.floor }
        if shown != latest { shown = latest }
        stop()
    }

    private func stop() {
        timer?.invalidate()
        timer = nil
    }

    /// How much of a meter is filled, 0 to 1.
    nonisolated static func part(_ decibels: Double) -> Double { min(max(1 - decibels / floor, 0), 1) }

    static func decibels(_ linear: Float) -> Double {
        guard linear.isFinite, linear > 0 else { return floor }
        return max(20 * log10(Double(linear)), floor)
    }
}
