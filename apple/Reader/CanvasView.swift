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
final class CanvasUIView: UIView {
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
        self.loop = loop
        setNeedsLayout()
    }

    func detach() {
        loop?.stop()
        loop = nil
        canvas?.onWake = {}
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
        loop?.resize(width: w, height: h)
    }

    // MARK: touches

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches {
            ids[ObjectIdentifier(t)] = nextId
            nextId &+= 1
            down.append(t)
        }
        send(touches, cancelled: false)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { send(touches, cancelled: false) }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        remove(touches)
        send(touches, cancelled: false)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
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

    func makeUIView(context: Context) -> CanvasUIView {
        let view = CanvasUIView()
        view.attach(canvas)
        return view
    }

    func updateUIView(_ view: CanvasUIView, context: Context) { view.attach(canvas) }

    static func dismantleUIView(_ view: CanvasUIView, coordinator: ()) { view.detach() }
}
