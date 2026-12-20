// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import LaminaReaderKit
import QuartzCore
import SwiftUI
import UIKit

/// Runs the compositor on its own thread, one call per display refresh while the canvas asks for frames,
/// and nothing at all while the screen is still.
final class RenderLoop: NSObject {
    private let canvas: NativeCanvas
    private let layer: CAMetalLayer
    private var thread: Thread?
    private var runLoop: CFRunLoop?
    private var link: CADisplayLink?
    private var attached = false
    private let ready = DispatchSemaphore(value: 0)

    init(canvas: NativeCanvas, layer: CAMetalLayer) {
        self.canvas = canvas
        self.layer = layer
        super.init()
        let thread = Thread { [unowned self] in self.main() }
        thread.name = "canvas-render"
        thread.qualityOfService = .userInteractive
        self.thread = thread
        thread.start()
        ready.wait()
    }

    private func main() {
        runLoop = CFRunLoopGetCurrent()
        let link = CADisplayLink(target: self, selector: #selector(tick(_:)))
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 60, maximum: 120, preferred: 120)
        link.isPaused = true
        link.add(to: .current, forMode: .common)
        self.link = link
        attached = lpr_canvas_gpu_attach_metal(canvas.handle, Unmanaged.passUnretained(layer).toOpaque()) == LPR_OK
        ready.signal()
        while !Thread.current.isCancelled {
            CFRunLoopRunInMode(.defaultMode, 3600, false)
        }
        lpr_canvas_gpu_detach(canvas.handle, 0)
        link.invalidate()
        ready.signal()
    }

    @objc private func tick(_ link: CADisplayLink) {
        guard attached else { link.isPaused = true; return }
        let bits = lpr_canvas_draw(canvas.handle, Int64(link.targetTimestamp * 1e9))
        if bits & UInt32(LPR_DRAW_AGAIN) == 0 { link.isPaused = true }
    }

    private func perform(_ block: @escaping () -> Void) {
        guard let runLoop else { return }
        CFRunLoopPerformBlock(runLoop, CFRunLoopMode.commonModes.rawValue, block)
        CFRunLoopWakeUp(runLoop)
    }

    /// Any thread.
    func wake() { perform { [weak self] in self?.link?.isPaused = false } }

    func resize(width: Int, height: Int) {
        perform { [weak self] in
            guard let self else { return }
            lpr_canvas_resize(self.canvas.handle, Int32(width), Int32(height))
            self.link?.isPaused = false
        }
    }

    /// Detaches the GPU and ends the thread; waits for it.
    func stop() {
        guard let thread else { return }
        perform {
            thread.cancel()
            CFRunLoopStop(CFRunLoopGetCurrent())
        }
        ready.wait()
        self.thread = nil
    }
}

/// The document surface: a CAMetalLayer that forwards every touch to the canvas as it is.
final class CanvasUIView: UIView, UIEditMenuInteractionDelegate {
    override class var layerClass: AnyClass { CAMetalLayer.self }
    private var metalLayer: CAMetalLayer { layer as! CAMetalLayer }
    private(set) var loop: RenderLoop?
    private var canvas: NativeCanvas?
    private var ids: [ObjectIdentifier: Int32] = [:]
    private var down: [UITouch] = []
    private var nextId: Int32 = 0

    func attach(_ canvas: NativeCanvas) {
        guard self.canvas !== canvas else { return }
        loop?.stop()
        self.canvas = canvas
        isMultipleTouchEnabled = true
        addPointerGestures()
        metalLayer.contentsScale = window?.screen.scale ?? UIScreen.main.scale
        metalLayer.isOpaque = true
        // Until the first frame, the colour around the pages rather than black.
        metalLayer.backgroundColor = UIColor { $0.userInterfaceStyle == .dark ? Palette.rgb(Palette.canvasDark)
                                                                              : Palette.rgb(Palette.canvasLight) }
            .resolvedColor(with: traitCollection).cgColor
        let loop = RenderLoop(canvas: canvas, layer: metalLayer)
        canvas.onWake = { [weak loop] in loop?.wake() }
        canvas.onSelection = { [weak self] in self?.selectionChanged() }
        self.loop = loop
        setNeedsLayout()
    }

    func detach() {
        loop?.stop()
        loop = nil
        canvas?.onWake = {}
        canvas?.onSelection = {}
        canvas = nil
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if let scale = window?.screen.scale { metalLayer.contentsScale = scale }
        if window != nil { becomeFirstResponder() }
    }

    // MARK: keyboard

    override var canBecomeFirstResponder: Bool { true }

    private static let lineStep: Float = 48  // points per arrow press

    override var keyCommands: [UIKeyCommand]? {
        func key(_ input: String, _ flags: UIKeyModifierFlags = [], _ title: String? = nil) -> UIKeyCommand {
            let c = UIKeyCommand(title: title ?? "", action: #selector(keyPressed(_:)), input: input, modifierFlags: flags)
            c.wantsPriorityOverSystemBehavior = true
            if title == nil { c.attributes = .hidden }
            return c
        }
        return [
            key(UIKeyCommand.inputDownArrow), key(UIKeyCommand.inputUpArrow),
            key(UIKeyCommand.inputLeftArrow), key(UIKeyCommand.inputRightArrow),
            key(UIKeyCommand.inputPageDown), key(UIKeyCommand.inputPageUp), key(" "), key(" ", .shift),
            key(UIKeyCommand.inputHome), key(UIKeyCommand.inputEnd),
            key(UIKeyCommand.inputDownArrow, .command), key(UIKeyCommand.inputUpArrow, .command),
            key("+", .command, String(localized: "Zoom In")), key("=", .command),
            key("-", .command, String(localized: "Zoom Out")), key("0", .command, String(localized: "Fit")),
        ]
    }

    // MARK: selection

    private lazy var editMenu = UIEditMenuInteraction(delegate: self)

    /// A finger held still on text selects the word under it; it keeps extending the selection until it lifts.
    @objc private func longPressed(_ g: UILongPressGestureRecognizer) {
        guard g.state == .began, let canvas, stroke == nil else { return }
        let p = g.location(in: self), scale = metalLayer.contentsScale
        if canvas.select(atX: Float(p.x * scale), y: Float(p.y * scale)) {
            UISelectionFeedbackGenerator().selectionChanged()
        }
    }

    /// The actions appear once the finger is off the selection, and go while it is being changed.
    private func selectionChanged() {
        guard let canvas else { return }
        let s = canvas.selection()
        editMenu.dismissMenu()
        guard s.active, !s.dragging, let r = selectionRect(s) else { return }
        let config = UIEditMenuConfiguration(identifier: nil, sourcePoint: CGPoint(x: r.midX, y: r.minY))
        config.preferredArrowDirection = .down
        editMenu.presentEditMenu(with: config)
    }

    /// The selection in points, cut to the view; nil when it is off screen (the menu then waits).
    private func selectionRect(_ s: NativeCanvas.Selection) -> CGRect? {
        let scale = metalLayer.contentsScale
        let r = CGRect(x: s.bounds.minX / scale, y: s.bounds.minY / scale, width: s.bounds.width / scale,
                       height: s.bounds.height / scale).intersection(bounds)
        return r.isNull ? nil : r
    }

    func editMenuInteraction(_ interaction: UIEditMenuInteraction, targetRectFor configuration: UIEditMenuConfiguration)
        -> CGRect {
        guard let canvas else { return .null }
        return selectionRect(canvas.selection()) ?? .null
    }

    func editMenuInteraction(_ interaction: UIEditMenuInteraction, menuFor configuration: UIEditMenuConfiguration,
                             suggestedActions: [UIMenuElement]) -> UIMenu? {
        UIMenu(children: [
            UIAction(title: String(localized: "Copy"), image: UIImage(systemName: "doc.on.doc")) { [weak self] _ in
                self?.copy(nil)
            },
        ])
    }

    override func canPerformAction(_ action: Selector, withSender sender: Any?) -> Bool {
        if action == #selector(copy(_:)) { return canvas?.selection().active ?? false }
        return super.canPerformAction(action, withSender: sender)
    }

    override func copy(_ sender: Any?) {
        guard let canvas, let text = canvas.selectedText() else { return }
        UIPasteboard.general.string = text
        canvas.clearSelection()
    }

    @objc private func keyPressed(_ command: UIKeyCommand) {
        guard let canvas, let input = command.input else { return }
        let line = Self.lineStep * Float(metalLayer.contentsScale)
        let shift = command.modifierFlags.contains(.shift)
        let command = command.modifierFlags.contains(.command)
        switch input {
        case UIKeyCommand.inputDownArrow where command, UIKeyCommand.inputEnd: canvas.goTo(page: canvas.pageCount - 1)
        case UIKeyCommand.inputUpArrow where command, UIKeyCommand.inputHome: canvas.goTo(page: 0)
        case UIKeyCommand.inputDownArrow: canvas.scroll(dx: 0, dy: line)
        case UIKeyCommand.inputUpArrow: canvas.scroll(dx: 0, dy: -line)
        case UIKeyCommand.inputRightArrow: canvas.scroll(dx: line, dy: 0)
        case UIKeyCommand.inputLeftArrow: canvas.scroll(dx: -line, dy: 0)
        case UIKeyCommand.inputPageDown: canvas.turn(1)
        case UIKeyCommand.inputPageUp: canvas.turn(-1)
        case " ": canvas.turn(shift ? -1 : 1)
        case "+", "=": canvas.zoom(by: 1.25)
        case "-": canvas.zoom(by: 0.8)
        case "0": canvas.fit()
        default: break
        }
    }

    // MARK: trackpad and mouse

    private var lastScroll = CGPoint.zero
    private var lastPinch: CGFloat = 1

    /// Two-finger trackpad scrolling and mouse wheels (with Command: zoom around the pointer), and trackpad
    /// pinches. Finger touches never reach these: they go to the canvas as they are.
    private func addPointerGestures() {
        guard gestureRecognizers?.isEmpty ?? true else { return }
        let press = UILongPressGestureRecognizer(target: self, action: #selector(longPressed(_:)))
        press.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue),
                                   NSNumber(value: UITouch.TouchType.pencil.rawValue)]
        press.cancelsTouchesInView = false
        press.delaysTouchesBegan = false
        press.delaysTouchesEnded = false
        addGestureRecognizer(press)
        addInteraction(editMenu)
        let scroll = UIPanGestureRecognizer(target: self, action: #selector(scrolled(_:)))
        scroll.allowedScrollTypesMask = .all
        scroll.allowedTouchTypes = []
        scroll.cancelsTouchesInView = false
        addGestureRecognizer(scroll)
        let pinch = UIPinchGestureRecognizer(target: self, action: #selector(pinched(_:)))
        pinch.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.indirectPointer.rawValue)]
        pinch.cancelsTouchesInView = false
        addGestureRecognizer(pinch)
    }

    @objc private func scrolled(_ g: UIPanGestureRecognizer) {
        guard let canvas else { return }
        let t = g.translation(in: self)
        if g.state == .began { lastScroll = .zero }
        let dx = t.x - lastScroll.x, dy = t.y - lastScroll.y
        lastScroll = t
        let scale = metalLayer.contentsScale
        if g.modifierFlags.contains(.command) || g.modifierFlags.contains(.control) {
            let p = g.location(in: self)
            canvas.zoom(by: Float(exp(dy / 200)), atX: Float(p.x * scale), y: Float(p.y * scale))
        } else {
            // The content follows the fingers, like a scroll view.
            canvas.scroll(dx: Float(-dx * scale), dy: Float(-dy * scale))
        }
    }

    @objc private func pinched(_ g: UIPinchGestureRecognizer) {
        guard let canvas else { return }
        if g.state == .began { lastPinch = 1 }
        guard g.state == .began || g.state == .changed, lastPinch > 0, g.scale > 0 else { return }
        let p = g.location(in: self), scale = metalLayer.contentsScale
        canvas.zoom(by: Float(g.scale / lastPinch), atX: Float(p.x * scale), y: Float(p.y * scale))
        lastPinch = g.scale
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let scale = metalLayer.contentsScale
        let w = Int((bounds.width * scale).rounded()), h = Int((bounds.height * scale).rounded())
        guard w > 0, h > 0 else { return }
        metalLayer.drawableSize = CGSize(width: w, height: h)
        canvas?.viewSize = (w, h)
        loop?.resize(width: w, height: h)
        if canvas?.selection().active == true {
            editMenu.dismissMenu()
            followSelection()
        }
    }

    // MARK: touches

    /// Shows the menu again over the selection once the page has stopped moving (a fling, a layout change).
    private func followSelection() {
        followTimer?.invalidate()
        var last = CGRect.null
        followTimer = Timer.scheduledTimer(withTimeInterval: 0.12, repeats: true) { [weak self] timer in
            guard let self, let canvas = self.canvas, self.down.isEmpty else { return timer.invalidate() }
            let s = canvas.selection()
            guard s.active, !s.dragging else { return timer.invalidate() }
            if s.bounds != last {
                last = s.bounds
                return
            }
            timer.invalidate()
            self.selectionChanged()
        }
    }

    private var followTimer: Timer?

    // MARK: ink: with a tool chosen, the Pencil draws and fingers move the pages (or one finger draws too)

    /// A tool is chosen: the Pencil (and a finger, with `fingerDraws`) goes to the ink.
    var inking = false
    /// One finger draws while inking; a second finger drops the stroke and moves the pages.
    var fingerDraws = false
    private var stroke: UITouch?
    /// Touches of a hand resting on the screen while the Pencil draws: ignored until they lift.
    private var resting: Set<UITouch> = []

    private func strokeSamples(_ t: UITouch, _ phase: lpr_stylus_phase, event: UIEvent?) {
        guard let canvas else { return }
        let scale = Float(metalLayer.contentsScale)
        let samples = phase == LPR_STYLUS_MOVE ? (event?.coalescedTouches(for: t) ?? [t]) : [t]
        for s in samples {
            let p = s.preciseLocation(in: self)
            let pressure = s.type == .pencil && s.maximumPossibleForce > 0 ? Float(s.force / s.maximumPossibleForce) : -1
            _ = canvas.stylus(phase, x: Float(p.x) * scale, y: Float(p.y) * scale, pressure: pressure, eraser: false,
                              timeNs: Int64(s.timestamp * 1e9))
        }
    }

    /// Takes the touches that belong to a stroke, or to a hand resting while the Pencil draws; returns the others.
    private func inkTouches(_ touches: Set<UITouch>, _ phase: lpr_stylus_phase, event: UIEvent?) -> Set<UITouch> {
        var rest = touches
        if !resting.isEmpty {
            rest.subtract(resting)
            if phase == LPR_STYLUS_UP || phase == LPR_STYLUS_CANCEL { resting.subtract(touches) }
        }
        if phase == LPR_STYLUS_DOWN, stroke == nil, inking, let canvas {
            if let t = rest.first(where: { $0.type == .pencil }) ?? (fingerDraws && down.isEmpty && rest.count == 1 ? rest.first : nil) {
                let p = t.preciseLocation(in: self), scale = Float(metalLayer.contentsScale)
                let pressure = t.type == .pencil && t.maximumPossibleForce > 0 ? Float(t.force / t.maximumPossibleForce) : -1
                if canvas.stylus(LPR_STYLUS_DOWN, x: Float(p.x) * scale, y: Float(p.y) * scale, pressure: pressure,
                                 eraser: false, timeNs: Int64(t.timestamp * 1e9)) {
                    stroke = t
                    rest.remove(t)
                    if t.type == .pencil {
                        // The Pencil comes down on a hand already resting: the hand's gesture ends and moves nothing
                        // more; fingers coming down with the Pencil are the hand too.
                        if !down.isEmpty {
                            let hand = Set(down)
                            remove(hand)
                            resting.formUnion(hand)
                            send(touches, cancelled: true)
                        }
                        resting.formUnion(rest)
                        return []
                    }
                }
            }
            return rest
        }
        guard let s = stroke else { return rest }
        if phase == LPR_STYLUS_DOWN {
            // While the Pencil draws, a resting hand is ignored (until it lifts); a second finger takes a finger
            // stroke over.
            if s.type == .pencil {
                resting.formUnion(rest)
                return []
            }
            strokeSamples(s, LPR_STYLUS_CANCEL, event: event)
            stroke = nil
            ids[ObjectIdentifier(s)] = nextId
            nextId &+= 1
            down.append(s)
            return rest
        }
        if touches.contains(s) {
            strokeSamples(s, phase, event: event)
            rest.remove(s)
            if phase == LPR_STYLUS_UP || phase == LPR_STYLUS_CANCEL { stroke = nil }
        }
        return rest
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        followTimer?.invalidate()
        editMenu.dismissMenu()
        let touches = inkTouches(touches, LPR_STYLUS_DOWN, event: event)
        guard !touches.isEmpty else { return }
        for t in touches {
            ids[ObjectIdentifier(t)] = nextId
            nextId &+= 1
            down.append(t)
        }
        send(touches, cancelled: false)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        let touches = inkTouches(touches, LPR_STYLUS_MOVE, event: event)
        guard !touches.isEmpty, !down.isEmpty else { return }
        send(touches, cancelled: false)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        let touches = inkTouches(touches, LPR_STYLUS_UP, event: event)
        guard !touches.isEmpty else { return }
        remove(touches)
        send(touches, cancelled: false)
        if down.isEmpty { followSelection() }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        let touches = inkTouches(touches, LPR_STYLUS_CANCEL, event: event)
        guard !touches.isEmpty else { return }
        remove(touches)
        send(touches, cancelled: true)
    }

    private func remove(_ touches: Set<UITouch>) {
        down.removeAll { touches.contains($0) }
        for t in touches { ids[ObjectIdentifier(t)] = nil }
    }

    private func send(_ touches: Set<UITouch>, cancelled: Bool) {
        guard let canvas else { return }
        let scale = Float(metalLayer.contentsScale)
        var idList: [Int32] = []
        var xy: [Float] = []
        for t in down {
            let p = t.location(in: self)
            idList.append(ids[ObjectIdentifier(t)] ?? 0)
            xy.append(Float(p.x) * scale)
            xy.append(Float(p.y) * scale)
        }
        // Touch timestamps and display link times share the same clock (seconds since boot).
        let time = touches.map(\.timestamp).max() ?? CACurrentMediaTime()
        canvas.touch(ids: idList, xy: xy, timeNs: Int64(time * 1e9), cancelled: cancelled)
    }
}

/// SwiftUI host of the canvas surface.
struct CanvasSurface: UIViewRepresentable {
    let canvas: NativeCanvas
    var inking = false
    var fingerDraws = false

    func makeUIView(context: Context) -> CanvasUIView {
        let view = CanvasUIView()
        view.attach(canvas)
        view.inking = inking
        view.fingerDraws = fingerDraws
        return view
    }

    func updateUIView(_ view: CanvasUIView, context: Context) {
        view.attach(canvas)
        view.inking = inking
        view.fingerDraws = fingerDraws
    }

    static func dismantleUIView(_ view: CanvasUIView, coordinator: ()) { view.detach() }
}
