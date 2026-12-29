// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI

/// The speakers around the listener, seen from above. Dragging one moves its partner on the other side too. It shows
/// one HRTF for all its life, so that a movement cannot go on with the angles of another one.
struct SpeakersView: View {
    @ObservedObject var model: SettingsModel
    let hrtf: String
    let angles: Angles
    /// The pair under the pointer, being dragged, or with the keyboard focus.
    @Binding var active: SpeakerPair?
    @State private var drag: SpeakerDrag?
    // The channel of a speaker.
    @State private var hovered: Int?
    @FocusState private var focus: Int?
    @Environment(\.isEnabled) private var isEnabled

    private struct Speaker: Identifiable {
        var id: Int { channel }
        let channel: Int
        let pair: SpeakerPair
        let side: SpeakerSide
    }
    private static let speakers = [
        Speaker(channel: 0, pair: .front, side: .left), Speaker(channel: 1, pair: .front, side: .right),
        Speaker(channel: 4, pair: .side, side: .left), Speaker(channel: 5, pair: .side, side: .right),
        Speaker(channel: 6, pair: .rear, side: .left), Speaker(channel: 7, pair: .rear, side: .right),
    ]
    private static let center = 2, lowFrequencies = 3
    /// LFE has no direction. So it does not stand on the circle, nor straight in front, which would look like one.
    private static let low = (azimuth: 42.0, distance: 0.58)

    var body: some View {
        GeometryReader { space in
            let circle = SpeakerCircle(size: min(space.size.width, space.size.height))
            ZStack {
                Group {
                    ranges(circle)
                    Listener().frame(width: circle.radius * 0.62, height: circle.radius * 0.62)
                        .position(circle.center)
                    if let pair = active {
                        // Beside the speakers there would be no room at the ends of the ranges.
                        Text("\(NumberText.text(angles[pair]))°").font(.title3.weight(.semibold).monospacedDigit())
                            .lineLimit(1).minimumScaleFactor(0.5).frame(width: circle.radius * 0.42)
                            .position(circle.center)
                    }
                    Glow(levels: model.levels, places: places(circle))
                    fixed(circle)
                }
                .accessibilityHidden(true)
                ForEach(Self.speakers) { speaker($0, circle) }
            }
            .frame(width: circle.size, height: circle.size)
            .coordinateSpace(name: "circle")
            .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
        .aspectRatio(1, contentMode: .fit)
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Speakers around you, seen from above")
        .onChange(of: current) { active = $0 }
        .onChange(of: isEnabled) { if !$0 { (drag, hovered, focus) = (nil, nil, nil) } }
    }

    private var current: SpeakerPair? {
        drag?.pair ?? Self.speakers.first { $0.channel == hovered }?.pair
            ?? Self.speakers.first { $0.channel == focus }?.pair
    }

    private func azimuth(_ speaker: Speaker) -> Double { angles[speaker.pair] * speaker.side.sign }

    private func places(_ circle: SpeakerCircle) -> [Int: CGPoint] {
        var all = [Self.center: circle.point(0),
                   Self.lowFrequencies: circle.point(Self.low.azimuth, distance: Self.low.distance)]
        for speaker in Self.speakers { all[speaker.channel] = circle.point(azimuth(speaker)) }
        return all
    }

    private func ranges(_ circle: SpeakerCircle) -> some View {
        ZStack {
            Circle().stroke(Color(nsColor: .separatorColor))
                .frame(width: circle.radius * 2, height: circle.radius * 2).position(circle.center)
            ForEach(SpeakerPair.allCases, id: \.self) { pair in
                let isActive = pair == active
                ForEach(SpeakerSide.allCases, id: \.self) { side in
                    Path { path in
                        // A gap between neighbors, which share an end.
                        let ends = [pair.range.lowerBound + 1.5, pair.range.upperBound - 1.5]
                            .map { -90 - side.sign * $0 }.sorted()
                        path.addArc(center: circle.center, radius: circle.radius, startAngle: .degrees(ends[0]),
                                    endAngle: .degrees(ends[1]), clockwise: false)
                    }
                    .stroke(Color.accentColor.opacity(isActive ? 0.55 : 0.16), lineWidth: isActive ? 10 : 7)
                }
            }
        }
    }

    /// What cannot be moved: C and LFE.
    private func fixed(_ circle: SpeakerCircle) -> some View {
        let low = circle.point(Self.low.azimuth, distance: Self.low.distance)
        return ZStack {
            name(Self.center, 0, circle)
            Box(active: false).position(circle.point(0))
            RoundedRectangle(cornerRadius: 2).fill(Color(nsColor: .controlBackgroundColor))
                .frame(width: 17, height: 15).position(low)
            RoundedRectangle(cornerRadius: 2).fill(Color.secondary).frame(width: 17, height: 15).position(low)
            Text(Texts.channels[Self.lowFrequencies].short).font(.caption).position(x: low.x, y: low.y + 17)
        }
    }

    private func name(_ channel: Int, _ azimuth: Double, _ circle: SpeakerCircle) -> some View {
        Text(Texts.channels[channel].short).font(.caption).position(circle.point(azimuth, distance: 1.18))
            .accessibilityHidden(true)
    }

    @ViewBuilder
    private func speaker(_ speaker: Speaker, _ circle: SpeakerCircle) -> some View {
        let pair = speaker.pair, azimuth = azimuth(speaker)
        name(speaker.channel, azimuth, circle)
        let handle = Box(active: isEnabled && pair == active)
            .rotationEffect(.degrees(-azimuth))
            .frame(width: 40, height: 40).contentShape(Circle())
            .overlay { if isEnabled { Hand(closed: drag?.pair == pair && drag?.side == speaker.side) } }
            .help(Texts.channels[speaker.channel].long)
            .onHover { inside in
                // A neighbor may have been entered before this one is left.
                if inside { hovered = speaker.channel } else if hovered == speaker.channel { hovered = nil }
            }
            .gesture(moving(speaker, circle))
            .focusable(isEnabled)
            .focused($focus, equals: speaker.channel)
            .onMoveCommand { model.stepAngle(pair, ArrowKey($0)?.direction(pair, speaker.side) ?? 0, of: hrtf) }
        if speaker.side == .left {
            // One of the two is enough for VoiceOver.
            handle
                .accessibilityRepresentation {
                    Slider(value: Binding(get: { angles[pair] }, set: { model.setAngle(pair, $0, of: hrtf) }),
                           in: pair.range) { Text(Texts.angle(pair)) }
                        .accessibilityValue("\(NumberText.text(angles[pair])) degrees")
                        // By itself it moves by a tenth of the range.
                        .accessibilityAdjustableAction { model.stepAngle(pair, $0 == .increment ? 1 : -1, of: hrtf) }
                }
                .position(circle.point(azimuth))
        } else {
            handle.accessibilityHidden(true).position(circle.point(azimuth))
        }
    }

    private func moving(_ speaker: Speaker, _ circle: SpeakerCircle) -> some Gesture {
        DragGesture(minimumDistance: 0, coordinateSpace: .named("circle"))
            .onChanged { value in
                // One that was cut off, as by a change to plain stereo, is not told of its end.
                var held = drag
                if held?.start != value.startLocation || held?.pair != speaker.pair || held?.side != speaker.side {
                    held = SpeakerDrag(speaker.pair, speaker.side, at: angles[speaker.pair],
                                       start: value.startLocation, in: circle)
                    drag = held
                    focus = speaker.channel
                }
                if let held = held, value.translation != .zero {
                    model.setAngle(held.pair, held.degrees(value.location, in: circle), of: hrtf)
                }
            }
            .onEnded { _ in drag = nil }
    }
}

private extension ArrowKey {
    init?(_ direction: MoveCommandDirection) {
        switch direction {
        case .up: self = .up
        case .down: self = .down
        case .left: self = .left
        case .right: self = .right
        @unknown default: return nil
        }
    }
}

/// The pointer over what can be dragged: an open hand, and a closed one while it is held. It is set at every movement.
/// A cursor rectangle of the window is not enough: over speakers that had not been clicked, and during a drag, the
/// arrow showed (F-183). It needs `WindowContent` around it.
struct Hand: NSViewRepresentable {
    let closed: Bool

    final class Area: NSView {
        /// The one whose hand is shown. A neighbor may be entered before the last one is left.
        private static weak var shown: Area?
        private weak var heldIn: NSWindow?

        var closed = false {
            didSet {
                if closed {
                    if heldIn == nil {
                        // Else the text fields' rectangles, or the lack of one, would bring back the arrow.
                        window?.disableCursorRects()
                        heldIn = window
                    }
                    show()
                } else if oldValue {
                    release()
                    if isUnderPointer { show() } else { hide() }
                }
            }
        }

        private var isUnderPointer: Bool {
            guard let window = window else { return false }
            return bounds.contains(convert(window.mouseLocationOutsideOfEventStream, from: nil))
        }

        /// Whether there is one to show.
        static func showAgain() -> Bool {
            shown?.show()
            return shown != nil
        }

        private func show() {
            Self.shown = self
            (closed ? NSCursor.closedHand : NSCursor.openHand).set()
        }

        private func hide() {
            guard Self.shown === self else { return }
            Self.shown = nil
            NSCursor.arrow.set()
        }

        private func release() {
            heldIn?.enableCursorRects()
            heldIn = nil
        }

        override func updateTrackingAreas() {
            super.updateTrackingAreas()
            trackingAreas.forEach(removeTrackingArea)
            addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseEnteredAndExited, .mouseMoved, .cursorUpdate,
                                                                  .activeInKeyWindow, .inVisibleRect], owner: self))
        }
        override func mouseEntered(with event: NSEvent) { show() }
        override func mouseMoved(with event: NSEvent) { show() }
        override func cursorUpdate(with event: NSEvent) { show() }
        override func mouseExited(with event: NSEvent) { if !closed { hide() } }

        /// The hand goes with the view, also if that goes before the pointer does.
        override func viewWillMove(toWindow new: NSWindow?) {
            super.viewWillMove(toWindow: new)
            guard new !== window else { return }
            release()
            hide()
        }
        /// Clicks are for the speaker below.
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
    }
    func makeNSView(context: Context) -> Area { Area() }
    func updateNSView(_ area: Area, context: Context) { area.closed = closed }
}

/// The content of a window with speakers. A view that has no pointer of its own passes `cursorUpdate` on to the one around it,
/// and at the end AppKit sets the arrow. SwiftUI's views do so, also when they move along with a speaker that is held.
final class WindowContent<Content: View>: NSHostingView<Content> {
    override func cursorUpdate(with event: NSEvent) {
        if !Hand.Area.showAgain() { super.cursorUpdate(with: event) }
    }
}

/// Alone, so that the levels draw nothing else again.
private struct Glow: View {
    @ObservedObject var levels: LevelsModel
    let places: [Int: CGPoint]

    var body: some View {
        ZStack {
            ForEach(places.keys.sorted(), id: \.self) { channel in
                let decibels = levels.shown[channel]
                let part = LevelsModel.part(decibels)
                Circle().fill(decibels > 0 ? Color.red : Color.accentColor).opacity(part * 0.5)
                    .frame(width: 24 + 26 * part, height: 24 + 26 * part)
                    .position(places[channel]!)
            }
        }
        .allowsHitTesting(false)
    }
}

/// A speaker that faces down, as the one straight ahead does.
private struct Box: View {
    let active: Bool

    var body: some View {
        let shape = RoundedRectangle(cornerRadius: 3.5)
        ZStack {
            // The gray lets things through, and the glow is behind.
            shape.fill(Color(nsColor: .controlBackgroundColor))
            shape.fill(active ? Color.accentColor : Color.secondary)
            shape.strokeBorder(Color(nsColor: .controlBackgroundColor), lineWidth: 1)
            Circle().fill(Color(nsColor: .controlBackgroundColor)).frame(width: 8, height: 8).offset(y: 1.5)
        }
        .frame(width: 24, height: 18)
    }
}

/// A head with nose and ears, looking up.
private struct Listener: View {
    var body: some View {
        GeometryReader { space in
            let s = min(space.size.width, space.size.height)
            let middle = CGPoint(x: space.size.width / 2, y: space.size.height / 2)
            ZStack {
                ForEach([-1.0, 1.0], id: \.self) { side in
                    Capsule().fill(Color.secondary).frame(width: s * 0.11, height: s * 0.3)
                        .position(x: middle.x + side * s * 0.4, y: middle.y)
                }
                Path { path in
                    path.move(to: CGPoint(x: middle.x - s * 0.11, y: middle.y - s * 0.34))
                    path.addLine(to: CGPoint(x: middle.x, y: middle.y - s * 0.49))
                    path.addLine(to: CGPoint(x: middle.x + s * 0.11, y: middle.y - s * 0.34))
                }
                .fill(Color.secondary)
                Circle().fill(Color(nsColor: .controlBackgroundColor)).frame(width: s * 0.74, height: s * 0.74)
                    .position(middle)
                Circle().stroke(Color.secondary, lineWidth: 1.5).frame(width: s * 0.74, height: s * 0.74)
                    .position(middle)
            }
        }
    }
}
