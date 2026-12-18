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
