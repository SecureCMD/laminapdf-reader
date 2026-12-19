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

    /// A link to a web address or e-mail was tapped (main thread): take it with `takeLink()`.
    var onLink: () -> Void {
        get { callbacks.link }
        set { callbacks.link = newValue }
    }

    /// The text selection appeared, changed or went (main thread): read it with `selection()`.
    var onSelection: () -> Void {
        get { callbacks.selection }
        set { callbacks.selection = newValue }
    }

    /// A comment on a page was tapped (main thread): read it with `comment(NativeCanvas.tappedComment)`.
    var onComment: () -> Void {
        get { callbacks.comment }
        set { callbacks.comment = newValue }
    }

    /// Ink was added, removed, undone, redone or saved (main thread); the value is an LPR_EDIT_ERROR_* or 0.
    var onEdit: (Int32) -> Void {
        get { callbacks.edit }
        set { callbacks.edit = newValue }
    }

    /// Lives as long as the canvas; the C callbacks reach it through an unretained pointer.
    private final class Callbacks {
        var edit: (Int32) -> Void = { _ in }
        var wake: () -> Void = {}
        var page: (Int) -> Void = { _ in }
        var link: () -> Void = {}
        var selection: () -> Void = {}
        var comment: () -> Void = {}
    }

    /// cacheDir: where page images are kept between runs (a folder the system may clear).
    init?(density: Float, cacheBytes: Int64, cacheDir: String? = nil) {
        var core: OpaquePointer?
        var coreOptions = lpr_core_options()
        lpr_core_options_init(&coreOptions)
        coreOptions.cache_limit = 512 << 20
        let created = withOptionalCString(cacheDir) { cache in
            withOptionalCString(NativeCanvas.fontDir) { fonts in
                coreOptions.cache_dir = cache
                coreOptions.font_dir = fonts
                return lpr_core_create_with(&coreOptions, &core)
            }
        }
        guard created == LPR_OK, let core else { return nil }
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
            let callbacks = Unmanaged<Callbacks>.fromOpaque(user!).takeUnretainedValue()
            if event == LPR_EVENT_PAGE { callbacks.page(Int(value)) }
            if event == LPR_EVENT_LINK { callbacks.link() }
            if event == LPR_EVENT_SELECTION { callbacks.selection() }
            if event == LPR_EVENT_COMMENT { callbacks.comment() }
            if event == LPR_EVENT_EDIT { callbacks.edit(value) }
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

    // MARK: ink

    enum Tool: UInt32 { case none = 0, pen, highlighter, eraser }

    /// color 0xRRGGBB, width in points at zoom 1, opacity 0...1.
    func setTool(_ tool: Tool, color: UInt32 = 0, width: Float = 0, opacity: Float = 0) {
        var style = lpr_ink_style()
        lpr_ink_style_init(&style, lpr_tool(tool.rawValue))
        if tool == .pen || tool == .highlighter {
            style.color = color & 0xFFFFFF
            if width > 0 { style.width = width }
            if opacity > 0 { style.opacity = opacity }
        }
        lpr_canvas_set_tool(handle, lpr_tool(tool.rawValue), &style)
    }

    /// One stylus sample in pixels. pressure < 0: none. False: no tool, the touch goes to the camera.
    func stylus(_ phase: lpr_stylus_phase, x: Float, y: Float, pressure: Float, eraser: Bool, timeNs: Int64) -> Bool {
        lpr_canvas_stylus(handle, phase, x, y, pressure, eraser ? 1 : 0, timeNs) != 0
    }

    /// A stroke from (v[0], v[1]) to (v[2], v[3]) in pixels, pressure rising along it (debug launch argument).
    func testStroke(_ v: [Float]) {
        for k in 0...24 {
            let f = Float(k) / 24
            let phase = k == 0 ? LPR_STYLUS_DOWN : k == 24 ? LPR_STYLUS_UP : LPR_STYLUS_MOVE
            _ = stylus(phase, x: v[0] + (v[2] - v[0]) * f, y: v[1] + (v[3] - v[1]) * f, pressure: 0.3 + 0.7 * f,
                       eraser: false, timeNs: 0)
        }
    }

    /// Bits of `editState`.
    static let canUndo = UInt32(LPR_EDIT_CAN_UNDO), canRedo = UInt32(LPR_EDIT_CAN_REDO), dirty = UInt32(LPR_EDIT_DIRTY)
    var editState: UInt32 { UInt32(lpr_canvas_edit_state(handle)) }
    func undo() { lpr_canvas_undo(handle) }
    func redo() { lpr_canvas_redo(handle) }
    /// Appends the edits to the file (the one the document came from), or writes a whole copy to another path.
    func save(path: String) -> lpr_status { lpr_canvas_save(handle, path) }
    var pageCount: Int { Int(lpr_canvas_page_count(handle)) }
    var currentPage: Int { Int(lpr_canvas_current_page(handle)) }
    func goTo(page: Int, y: Float) { lpr_canvas_go_to(handle, Int32(page), y) }
    /// Where reading is: the page and the point of it at the top of the screen, for `goTo(page:y:)`.
    func readingPoint() -> (page: Int, y: Float) {
        var y: Float = 0
        let page = Int(lpr_canvas_reading_point(handle, &y))
        return (page, y)
    }

    /// Substitute fonts for text whose font the file does not carry, shipped in the app bundle.
    static let fontDir = Bundle.main.path(forResource: "fonts", ofType: nil)

    /// How the open document asks to be shown; nil with no document.
    func documentPrefs() -> DocumentPrefs? {
        var p = lpr_document_prefs()
        lpr_document_prefs_init(&p)
        guard lpr_canvas_document_prefs(handle, &p) != 0 else { return nil }
        let title = withUnsafeBytes(of: &p.title) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let spreads: PageLayout.Spreads? = switch p.spreads {
        case 0: .single
        case 1: .pairs
        case 2: .cover
        default: nil
        }
        return DocumentPrefs(rightToLeft: p.right_to_left != 0, spreads: spreads,
                             title: p.show_title != 0 && !title.trimmingCharacters(in: .whitespaces).isEmpty ? title : nil)
    }

    /// Whether the open document's file changed on disk since it was opened.
    func fileChanged() -> Bool { lpr_canvas_file_state(handle) == LPR_FILE_CHANGED }

    /// The identity of the open document's bytes (64 hexadecimal digits), or "" when none is open.
    func fingerprint() -> String {
        var id = [CChar](repeating: 0, count: 65)
        return lpr_canvas_fingerprint(handle, &id) != 0 ? String(cString: id) : ""
    }
    func fit() { lpr_canvas_fit(handle) }
    func goTo(page: Int) { lpr_canvas_go_to_page(handle, Int32(page)) }
    /// Forward (positive) or back in reading order: a screen when continuous, a step or a page when paged.
    func turn(_ delta: Int) { lpr_canvas_turn(handle, Int32(delta)) }
    func zoom(by factor: Float) { lpr_canvas_zoom_by(handle, factor) }
    /// Pixels of the view.
    func zoom(by factor: Float, atX x: Float, y: Float) { lpr_canvas_zoom_at(handle, factor, x, y) }
    /// The address of the last tapped link, once.
    func takeLink() -> String? {
        let need = lpr_canvas_take_link(handle, nil, 0)
        guard need > 0 else { return nil }
        var buf = [CChar](repeating: 0, count: need + 1)
        _ = lpr_canvas_take_link(handle, &buf, buf.count)
        return String(cString: buf)
    }

    // MARK: selection

    /// The view's size in pixels, as last laid out (main thread).
    var viewSize: (Int, Int) = (0, 0)

    struct Selection {
        var active = false, dragging = false
        var page = -1
        var bounds = CGRect.zero  // pixels of the view
    }

    /// A long press at a point of the view (pixels): selects the word there; the finger still down extends it.
    @discardableResult func select(atX x: Float, y: Float) -> Bool { lpr_canvas_select_at(handle, x, y) != 0 }
    func clearSelection() { lpr_canvas_select_clear(handle) }

    func selection() -> Selection {
        var s = lpr_selection()
        lpr_selection_init(&s)
        lpr_canvas_selection(handle, &s)
        return Selection(active: s.active != 0, dragging: s.dragging != 0, page: Int(s.page),
                         bounds: CGRect(x: CGFloat(s.x0), y: CGFloat(s.y0), width: CGFloat(s.x1 - s.x0),
                                        height: CGFloat(s.y1 - s.y0)))
    }

    func selectedText() -> String? {
        let need = lpr_canvas_selection_text(handle, nil, 0)
        guard need > 0 else { return nil }
        var buf = [CChar](repeating: 0, count: need + 1)
        _ = lpr_canvas_selection_text(handle, &buf, buf.count)
        return String(cString: buf)
    }

    // MARK: layers

    struct LayerRow: Identifiable, Hashable {
        let id: Int          // the row
        let layer: Int       // -1 for a label
        let depth: Int
        var visible: Bool
        let locked: Bool
        let name: String
    }

    /// The document's layer panel; empty when it has no layers.
    func layerRows() -> [LayerRow] {
        (0..<Int(lpr_canvas_layer_rows(handle))).compactMap { i in
            var r = lpr_layer_row()
            lpr_layer_row_init(&r)
            guard lpr_canvas_layer_row(handle, Int32(i), &r) != 0 else { return nil }
            let name = withUnsafeBytes(of: r.name) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
            return LayerRow(id: i, layer: Int(r.layer), depth: Int(r.depth), visible: r.visible != 0,
                            locked: r.locked != 0, name: name)
        }
    }

    func setLayer(_ layer: Int, visible: Bool) { lpr_canvas_set_layer_visible(handle, Int32(layer), visible ? 1 : 0) }
    func resetLayers() { lpr_canvas_reset_layers(handle) }

    // MARK: comments

    static let tappedComment = -1

    struct CommentsState: Equatable {
        var active = false, done = false
        var count = 0, pagesScanned = 0
    }

    struct Comment: Identifiable, Hashable {
        struct Reply: Hashable {
            let author, date, text: String
        }
        let id: Int
        let page: Int
        let type, author, subject, date, state, text: String
        let color: UInt32?  // 0xRRGGBB
        let replies: [Reply]
    }

    func loadComments() { lpr_canvas_comments_load(handle) }

    func commentsState() -> CommentsState {
        var s = lpr_comments_state()
        lpr_comments_state_init(&s)
        lpr_canvas_comments_state(handle, &s)
        return CommentsState(active: s.active != 0, done: s.done != 0, count: Int(s.count),
                             pagesScanned: Int(s.pages_scanned))
    }

    private static func string<T>(_ field: T) -> String {
        withUnsafeBytes(of: field) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
    }

    private func commentText(_ index: Int, reply: Int) -> String {
        let need = lpr_canvas_comment_text(handle, Int32(index), Int32(reply), nil, 0)
        guard need > 0 else { return "" }
        var buf = [CChar](repeating: 0, count: need + 1)
        _ = lpr_canvas_comment_text(handle, Int32(index), Int32(reply), &buf, buf.count)
        return String(cString: buf)
    }

    /// A comment of the list, or `tappedComment`: the last one tapped on a page.
    func comment(_ index: Int) -> Comment? {
        var c = lpr_comment()
        lpr_comment_init(&c)
        guard lpr_canvas_comment(handle, Int32(index), &c) != 0 else { return nil }
        let replies: [Comment.Reply] = (0..<Int(c.replies)).compactMap { i in
            var r = lpr_comment_reply()
            lpr_comment_reply_init(&r)
            guard lpr_canvas_comment_reply(handle, Int32(index), Int32(i), &r) != 0 else { return nil }
            return .init(author: Self.string(r.author), date: Self.string(r.date), text: commentText(index, reply: i))
        }
        return Comment(id: index, page: Int(c.page), type: Self.string(c.type), author: Self.string(c.author),
                       subject: Self.string(c.subject), date: Self.string(c.date), state: Self.string(c.state),
                       text: commentText(index, reply: -1), color: c.has_color != 0 ? c.color : nil,
                       replies: replies)
    }

    func showComment(_ index: Int) { lpr_canvas_comment_show(handle, Int32(index)) }
    func unmarkComment() { lpr_canvas_comment_unmark(handle) }

    // MARK: search

    struct SearchState: Equatable {
        var active = false, done = false
        var count = 0, pagesSearched = 0, current = -1
    }

    struct SearchMatch: Identifiable, Hashable {
        let id: Int
        let page: Int
        let before: String, match: String, after: String
    }

    func search(_ query: String, matchCase: Bool, wholeWords: Bool, ignoreAccents: Bool) {
        var o = lpr_search_options()
        lpr_search_options_init(&o)
        o.match_case = matchCase ? 1 : 0
        o.whole_word = wholeWords ? 1 : 0
        o.match_diacritics = ignoreAccents ? 0 : 1
        _ = lpr_canvas_search(handle, query, &o)
    }

    func clearSearch() { lpr_canvas_search_clear(handle) }

    func searchState() -> SearchState {
        var s = lpr_search_state()
        lpr_search_state_init(&s)
        lpr_canvas_search_state(handle, &s)
        return SearchState(active: s.active != 0, done: s.done != 0, count: Int(s.count),
                           pagesSearched: Int(s.pages_searched), current: Int(s.current))
    }

    func searchMatch(_ index: Int) -> SearchMatch? {
        var m = lpr_search_match()
        lpr_search_match_init(&m)
        guard lpr_canvas_search_get(handle, Int32(index), &m) == LPR_OK else { return nil }
        let bytes = withUnsafeBytes(of: &m.snippet) { Array($0.prefix { $0 != 0 }) }
        let a = Int(m.match_offset), b = Int(m.match_offset + m.match_length)
        func text(_ r: Range<Int>) -> String { String(decoding: bytes[r], as: UTF8.self) }
        return SearchMatch(id: index, page: Int(m.page), before: text(0..<a), match: text(a..<b),
                           after: text(b..<bytes.count))
    }

    func showMatch(_ index: Int) { lpr_canvas_search_show(handle, Int32(index)) }
    @discardableResult func stepMatch(_ direction: Int) -> Int { Int(lpr_canvas_search_step(handle, Int32(direction))) }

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

    /// The colour around the pages (0xRRGGBB) and how pages look.
    func setDisplay(background rgb: UInt32, look: PageLook) {
        var d = lpr_canvas_display()
        lpr_canvas_display_init(&d)
        d.background = rgb
        d.night = look == .night ? 1 : 0
        d.paper = look == .sepia ? PageLook.sepiaPaper : 0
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

/// The file's own wishes: right to left, spreads (nil: it says nothing), the title to show instead of the name.
struct DocumentPrefs {
    var rightToLeft: Bool
    var spreads: PageLayout.Spreads?
    var title: String?
}

/// Calls body with a C string for s, or NULL.
func withOptionalCString<R>(_ s: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
    guard let s else { return body(nil) }
    return s.withCString { body($0) }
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

/// How pages look: chosen by the reader, never taken from the theme.
enum PageLook: Int {
    case normal, sepia, night
    /// The sepia page's white (0xRRGGBB).
    static let sepiaPaper: UInt32 = 0xF4ECD8
}
