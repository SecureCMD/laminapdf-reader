// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation
import LaminaReaderKit

/// The shared canvas through its C API. Commands and input run on the main thread, drawing on the render
/// thread (`RenderLoop`), memory trims on a background queue: the same split as the other shells.
final class NativeCanvas: @unchecked Sendable {
    private let core: OpaquePointer
    let handle: OpaquePointer
    private let callbacks = Callbacks()
    /// Asks for a frame; called from any thread.
    var onWake: () -> Void {
        get { callbacks.wake }
        set { callbacks.wake = newValue }
    }
    /// The page being read changed (main thread).
    var onPage: (Int) -> Void {
        get { callbacks.page }
        set { callbacks.page = newValue }
    }

    /// Lives as long as the canvas; the C callbacks reach it through an unretained pointer.
    private final class Callbacks {
        var wake: () -> Void = {}
        var page: (Int) -> Void = { _ in }
    }

    init?(density: Float, cacheBytes: Int64) {
        var core: OpaquePointer?
        guard lpr_core_create(&core) == LPR_OK, let core else { return nil }
        self.core = core
        var options = lpr_canvas_options()
        lpr_canvas_options_init(&options)
        options.density = density
        options.cache_bytes = cacheBytes
        options.fling_time_constant = 0.5  // the feel of a scroll view's normal deceleration
        let user = Unmanaged.passUnretained(callbacks).toOpaque()
        options.wake = { user in Unmanaged<Callbacks>.fromOpaque(user!).takeUnretainedValue().wake() }
        options.wake_user = user
        options.event = { user, event, value in
            if event == LPR_EVENT_PAGE { Unmanaged<Callbacks>.fromOpaque(user!).takeUnretainedValue().page(Int(value)) }
        }
        options.event_user = user
        var canvas: OpaquePointer?
        guard lpr_canvas_create(core, &options, &canvas) == LPR_OK, let canvas else {
            lpr_core_destroy(core)
            return nil
        }
        handle = canvas
    }

    deinit {
        lpr_canvas_destroy(handle)
        lpr_core_destroy(core)
    }

    func open(path: String) -> lpr_status { lpr_canvas_open_file(handle, path, nil) }
    var pageCount: Int { Int(lpr_canvas_page_count(handle)) }
    var currentPage: Int { Int(lpr_canvas_current_page(handle)) }
    func goTo(page: Int, y: Float) { lpr_canvas_go_to(handle, Int32(page), y) }
    func fit() { lpr_canvas_fit(handle) }
    func goTo(page: Int) { lpr_canvas_go_to_page(handle, Int32(page)) }
    /// Forward (positive) or back in reading order: a screen when continuous, a step or a page when paged.
    func turn(_ delta: Int) { lpr_canvas_turn(handle, Int32(delta)) }
    func zoom(by factor: Float) { lpr_canvas_zoom_by(handle, factor) }
    /// Pixels of the view.
    func zoom(by factor: Float, atX x: Float, y: Float) { lpr_canvas_zoom_at(handle, factor, x, y) }
    /// Pixels, positive towards the right and the bottom of the document.
    func scroll(dx: Float, dy: Float) { lpr_canvas_scroll(handle, dx, dy) }

    /// How pages are laid out; keeps the page being read.
    func setLayout(_ layout: PageLayout) {
        var l = lpr_canvas_layout()
        lpr_canvas_layout_init(&l)
        l.horizontal = layout.across ? 1 : 0
        l.spreads = layout.spreads == .single ? 0 : 1
        l.cover_alone = layout.spreads == .cover ? 1 : 0
        l.right_to_left = layout.rightToLeft ? 1 : 0
        lpr_canvas_set_layout(handle, &l)
    }

    /// The colour around the pages (0xRRGGBB).
    func setBackground(_ rgb: UInt32) {
        var d = lpr_canvas_display()
        lpr_canvas_display_init(&d)
        d.background = rgb
        lpr_canvas_set_display(handle, &d)
    }

    func touch(ids: [Int32], xy: [Float], timeNs: Int64, cancelled: Bool) {
        ids.withUnsafeBufferPointer { i in
            xy.withUnsafeBufferPointer { p in
                lpr_canvas_touch(handle, Int32(ids.count), i.baseAddress, p.baseAddress, timeNs, cancelled ? 1 : 0)
            }
        }
    }

    /// Memory pressure: 1 moderate or in the background, 2 critical. Not on the main thread.
    func trim(level: Int32) { lpr_canvas_trim(handle, level) }

    /// The outline as a copy; nil when the document has none.
    func outline() -> Outline? {
        var out: OpaquePointer?
        guard lpr_canvas_outline(handle, &out) == LPR_OK, let out else { return nil }
        let outline = Outline(handle: out)
        return outline.items.isEmpty ? nil : outline
    }

    func currentSection(_ outline: Outline) -> Int { Int(lpr_canvas_outline_current(handle, outline.handle)) }
}

struct PageLayout: Equatable {
    enum Spreads: String { case single, pairs, cover }
    var spreads: Spreads = .single
    var across = false
    var rightToLeft = false
}

struct OutlineItem: Identifiable {
    let id: Int
    let title: String
    let label: String
    let depth: Int
    let parent: Int
    let childCount: Int
    let open: Bool
    let page: Int
    let y: Float
}

final class Outline {
    fileprivate let handle: OpaquePointer
    let items: [OutlineItem]

    fileprivate init(handle: OpaquePointer) {
        self.handle = handle
        var items: [OutlineItem] = []
        let n = Int(lpr_outline_count(handle))
        items.reserveCapacity(n)
        for i in 0..<n {
            var it = lpr_outline_item()
            lpr_outline_item_init(&it)
            guard lpr_outline_get(handle, Int32(i), &it) == LPR_OK else { continue }
            items.append(OutlineItem(id: i, title: it.title.map { String(cString: $0) } ?? "",
                                     label: it.label.map { String(cString: $0) } ?? "", depth: Int(it.depth),
                                     parent: Int(it.parent), childCount: Int(it.child_count), open: it.open != 0,
                                     page: Int(it.page), y: it.y))
        }
        self.items = items
    }

    deinit { lpr_outline_close(handle) }
}
