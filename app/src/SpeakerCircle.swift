// SPDX-License-Identifier: BSL-1.0
import CoreGraphics
import Foundation

/// The arithmetic of the speakers around the listener, seen from above. Azimuths are in degrees: 0 is ahead, at the
/// top, and 90 is left. y grows downward.
struct SpeakerCircle: Equatable {
    /// Of the square that holds the circle and the names around it.
    let size: CGFloat

    var radius: CGFloat { size * 0.4 }
    var center: CGPoint { CGPoint(x: size / 2, y: size / 2) }

    /// `distance` is a part of the radius.
    func point(_ azimuth: Double, distance: CGFloat = 1) -> CGPoint {
        let a = azimuth * .pi / 180
        return CGPoint(x: center.x - radius * distance * sin(a), y: center.y - radius * distance * cos(a))
    }

    /// -180 to 180
    func azimuth(_ point: CGPoint) -> Double {
        atan2(center.x - point.x, center.y - point.y) * 180 / .pi
    }
}

enum SpeakerSide: CaseIterable {
    case left, right
    /// Of the azimuths on this side.
    var sign: Double { self == .left ? 1 : -1 }
}

/// A speaker that is held with the pointer.
struct SpeakerDrag: Equatable {
    let pair: SpeakerPair
    let side: SpeakerSide
    let start: CGPoint
    /// The pointer is hardly ever at the speaker's exact place, which must not make it jump.
    private let offset: Double

    init(_ pair: SpeakerPair, _ side: SpeakerSide, at degrees: Double, start: CGPoint, in circle: SpeakerCircle) {
        self.pair = pair
        self.side = side
        self.start = start
        offset = degrees - Self.angle(start, pair, side, circle)
    }

    /// What the pair is set to when the pointer is there: whole degrees, and beyond an end that end.
    func degrees(_ pointer: CGPoint, in circle: SpeakerCircle) -> Double {
        let degrees = (Self.angle(pointer, pair, side, circle) + offset).rounded()
        return min(max(degrees, pair.range.lowerBound), pair.range.upperBound)
    }

    /// As far as possible from the middle of the range it goes over to the other end, and not at 0 or 180°. So a
    /// pointer that passes these is still beyond the same end.
    private static func angle(_ point: CGPoint, _ pair: SpeakerPair, _ side: SpeakerSide,
                              _ circle: SpeakerCircle) -> Double {
        let middle = (pair.range.lowerBound + pair.range.upperBound) / 2
        return middle + remainder(circle.azimuth(point) * side.sign - middle, 360)
    }
}

enum ArrowKey: CaseIterable {
    case up, down, left, right

    /// Whether the angle grows (1) or shrinks (-1), so that the speaker goes where the arrow points on the screen. 0: it
    /// does not move. Those at the side go up and down only, since left and right would turn around at 90°.
    func direction(_ pair: SpeakerPair, _ side: SpeakerSide) -> Int {
        let outward = (self == .left) == (side == .left) ? 1 : -1
        switch (self, pair) {
        case (.down, _): return 1
        case (.up, _): return -1
        case (_, .front): return outward
        case (_, .side): return 0
        case (_, .rear): return -outward
        }
    }
}
