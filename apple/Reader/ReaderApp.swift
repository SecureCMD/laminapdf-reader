// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import LaminaReaderKit
import SwiftUI
import UIKit

@main
struct ReaderApp: App {
    @StateObject private var model = ReaderModel()

    var body: some Scene {
        WindowGroup {
            RootView()
                .environmentObject(model)
                .onOpenURL { model.open($0) }
                .onAppear {
                    // Debug: `-open <path>` opens a file at launch (tests on simulators and devices); a
                    // relative path is taken from the app's Documents folder.
                    let args = ProcessInfo.processInfo.arguments
                    if let i = args.firstIndex(of: "-open"), i + 1 < args.count, model.document == nil {
                        let path = args[i + 1]
                        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
                        model.open(path.hasPrefix("/") ? URL(fileURLWithPath: path) : docs.appendingPathComponent(path))
                    }
                }
                .tint(Palette.accent)
        }
    }
}

/// Design tokens, light and dark.
enum Palette {
    static let accent = dynamic(0x1D5BD6, 0x77A5FF)
    static let accentWeak = dynamic(0xE6EEFC, 0x1B2A45)
    /// Around the pages; the canvas takes the same values.
    static let canvasLight: UInt32 = 0xE7EAEF
    static let canvasDark: UInt32 = 0x0C0F14

    private static func dynamic(_ light: UInt32, _ dark: UInt32) -> Color {
        Color(uiColor: UIColor { $0.userInterfaceStyle == .dark ? rgb(dark) : rgb(light) })
    }

    static func rgb(_ v: UInt32) -> UIColor {
        UIColor(red: CGFloat((v >> 16) & 0xFF) / 255, green: CGFloat((v >> 8) & 0xFF) / 255,
                blue: CGFloat(v & 0xFF) / 255, alpha: 1)
    }
}

struct RootView: View {
    @EnvironmentObject private var model: ReaderModel

    var body: some View {
        if let doc = model.document {
            ViewerView(doc: doc).id(ObjectIdentifier(doc))
        } else {
            LibraryView()
        }
    }
}

/// A document the user opened before, reopened through a bookmark to its file, and where reading stopped. It is
/// found again by its document's fingerprint, so a moved or renamed copy resumes.
struct Recent: Codable, Identifiable, Equatable {
    var id = UUID()
    var name: String
    var bookmark: Data
    var pages: Int
    var opened: Date
    var fingerprint = ""
    var page = 0
    var y: Float = 0
    var pinned = false

    init(id: UUID, name: String, bookmark: Data, pages: Int, opened: Date, fingerprint: String) {
        self.id = id
        self.name = name
        self.bookmark = bookmark
        self.pages = pages
        self.opened = opened
        self.fingerprint = fingerprint
    }

    // Entries saved by earlier versions lack the later fields.
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(UUID.self, forKey: .id)
        name = try c.decode(String.self, forKey: .name)
        bookmark = try c.decode(Data.self, forKey: .bookmark)
        pages = try c.decode(Int.self, forKey: .pages)
        opened = try c.decode(Date.self, forKey: .opened)
        fingerprint = try c.decodeIfPresent(String.self, forKey: .fingerprint) ?? ""
        page = try c.decodeIfPresent(Int.self, forKey: .page) ?? 0
        y = try c.decodeIfPresent(Float.self, forKey: .y) ?? 0
        pinned = try c.decodeIfPresent(Bool.self, forKey: .pinned) ?? false
    }
}

/// An open document: its canvas, its file access and what the viewer shows about it.
final class OpenDocument: ObservableObject, Identifiable {
    let canvas: NativeCanvas
    let name: String
    let pageCount: Int
    /// How the file asks to be shown, read when it opened.
    let prefs: DocumentPrefs?
    /// What the toolbar shows: the document's title when the file asks for it, else the file name.
    var title: String { prefs?.title ?? name }
    let url: URL
    private let scoped: Bool
    @Published var page: Int = 0
    @Published var outline: Outline?
    /// A tapped web link waiting for the reader's answer.
    @Published var link: URL?
    /// The identity of the document's bytes: the key of its recent entry.
    var fingerprint = ""
    /// Called when the page read changes, to remember it.
    var onRead: (() -> Void)?
    /// Called after the edits were written into the file: its fingerprint before and after.
    var onSaved: ((String, String) -> Void)?
    /// LPR_EDIT_* bits, refreshed with every edit.
    @Published var editState: UInt32 = 0
    /// Why the last edit could not be made, for an alert.
    @Published var inkProblem: String?
    /// The edits could not be written into the file.
    @Published var saveFailed = false

    var dirty: Bool { canvas.editState & UInt32(LPR_EDIT_DIRTY) != 0 }

    /// Appends the edits to the file, coordinated with other writers (iCloud, the Files app). False when the file
    /// cannot be written; the reader is told.
    @discardableResult
    func saveInk() -> Bool {
        guard dirty else { return true }
        var status = LPR_ERR_IO
        var coordinationError: NSError?
        NSFileCoordinator().coordinate(writingItemAt: url, options: .forMerging, error: &coordinationError) { u in
            status = canvas.save(path: u.path)
        }
        if status != LPR_OK {
            saveFailed = true
            return false
        }
        // Other bytes, another fingerprint: the recent entry follows, or the next opening would not know the file.
        let before = fingerprint
        fingerprint = canvas.fingerprint()
        onSaved?(before, fingerprint)
        return true
    }

    /// The whole document with its edits, written to a temporary file to be moved where the reader chooses.
    func saveCopy() -> URL? {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        let file = dir.appendingPathComponent(url.lastPathComponent)
        do {
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        } catch {
            return nil
        }
        guard canvas.save(path: file.path) == LPR_OK else {
            try? FileManager.default.removeItem(at: dir)
            inkProblem = "The copy could not be written."
            return nil
        }
        return file
    }

    init(canvas: NativeCanvas, url: URL, scoped: Bool) {
        self.canvas = canvas
        self.url = url
        self.scoped = scoped
        name = url.deletingPathExtension().lastPathComponent
        pageCount = canvas.pageCount
        prefs = canvas.documentPrefs()
        canvas.onPage = { [weak self] p in
            self?.page = p
            self?.onRead?()
        }
        canvas.onLink = { [weak self] in
            guard let self, let s = self.canvas.takeLink(), let url = URL(string: s) else { return }
            self.link = url
        }
        canvas.onEdit = { [weak self] error in
            guard let self else { return }
            self.editState = self.canvas.editState
            if error == Int32(LPR_EDIT_ERROR_READ_ONLY) {
                self.inkProblem = "This document is protected or damaged: ink cannot be added to it."
            } else if error != 0 {
                self.inkProblem = "The ink could not be added."
            }
        }
    }

    deinit {
        if scoped { url.stopAccessingSecurityScopedResource() }
    }
}

@MainActor
final class ReaderModel: ObservableObject {
    @Published private(set) var recents: [Recent] = []
    /// Entries whose file could not be reached at the last check.
    @Published private(set) var unavailable: Set<UUID> = []
    @Published var document: OpenDocument?
    @Published var error: String?
    @Published var opening = false
    /// A short message over the page (the document was opened again, for example).
    @Published var notice: String?
    private let recentsKey = "recents"
    private var observers: [NSObjectProtocol] = []

    init() {
        if let data = UserDefaults.standard.data(forKey: recentsKey),
           let list = try? JSONDecoder().decode([Recent].self, from: data) {
            recents = list
        }
        // Page images saved before the substitute fonts shipped lack such text: start the cache afresh, once.
        if UserDefaults.standard.integer(forKey: "pageCacheFonts") != 1 {
            let pages = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
                .appendingPathComponent("pages", isDirectory: true)
            try? FileManager.default.removeItem(at: pages)
            UserDefaults.standard.set(1, forKey: "pageCacheFonts")
        }
        let center = NotificationCenter.default
        observers.append(center.addObserver(forName: UIApplication.didReceiveMemoryWarningNotification, object: nil,
                                            queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.trim(level: 2) }
        })
        observers.append(center.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil,
                                            queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.reloadIfChanged() }
        })
        observers.append(center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil,
                                            queue: .main) { [weak self] _ in
            MainActor.assumeIsolated {
                self?.saveReading()
                self?.document?.saveInk()
                self?.trim(level: 1)
            }
        })
    }

    private func trim(level: Int32) {
        guard let canvas = document?.canvas else { return }
        DispatchQueue.global(qos: .utility).async { canvas.trim(level: level) }
    }

    /// Device pixels per density-independent pixel (1/160 inch), from the point size of the idiom.
    private static var density: Float {
        let pointsPerInch: Float = UIDevice.current.userInterfaceIdiom == .pad ? 132 : 163
        return Float(UIScreen.main.scale) * pointsPerInch / 160
    }

    /// GPU memory for tiles: less on devices with little memory.
    private static var tileCacheBytes: Int64 {
        ProcessInfo.processInfo.physicalMemory <= UInt64(4.5 * 1024 * 1024 * 1024) ? 48 << 20 : 192 << 20
    }

    /// Back in the app: if the open document's file changed meanwhile, show the new version where reading was.
    private func reloadIfChanged() {
        // Edits not saved stay: a newer file does not replace them.
        guard let doc = document, !doc.dirty, doc.canvas.fileChanged() else { return }
        let point = doc.canvas.readingPoint()
        saveReading()
        open(doc.url, at: point, replacing: doc.fingerprint) { [weak self] in
            self?.notice = "The document changed and was opened again"
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.5) { self?.notice = nil }
        }
    }

    /// replacing: the fingerprint of the version this one replaces, whose recent entry it takes over.
    func open(_ url: URL, at point: (page: Int, y: Float)? = nil, replacing: String? = nil,
              then: (() -> Void)? = nil) {
        let scoped = url.startAccessingSecurityScopedResource()
        let pages = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("pages", isDirectory: true).path
        guard let canvas = NativeCanvas(density: Self.density, cacheBytes: Self.tileCacheBytes, cacheDir: pages) else {
            if scoped { url.stopAccessingSecurityScopedResource() }
            return
        }
        opening = true
        let path = url.path
        Task.detached(priority: .userInitiated) {
            let status = canvas.open(path: path)
            await MainActor.run {
                self.opening = false
                guard status == LPR_OK else {
                    if scoped { url.stopAccessingSecurityScopedResource() }
                    self.error = status == LPR_ERR_PASSWORD ? "This document is protected with a password."
                                                            : "This file cannot be opened."
                    return
                }
                let doc = OpenDocument(canvas: canvas, url: url, scoped: scoped)
                doc.fingerprint = canvas.fingerprint()
                if let replacing { self.moved(from: replacing, to: doc.fingerprint, url: url) }
                // Back where reading stopped.
                let entry = self.remember(url, pages: doc.pageCount, fingerprint: doc.fingerprint)
                if let point {
                    canvas.goTo(page: point.page, y: point.y)
                    doc.page = canvas.currentPage
                } else if let entry, entry.page > 0 || entry.y > 0 {
                    canvas.goTo(page: entry.page, y: entry.y)
                    doc.page = canvas.currentPage
                }
                doc.onRead = { [weak self] in self?.saveReading() }
                doc.onSaved = { [weak self] old, new in self?.moved(from: old, to: new, url: url) }
                self.document = doc
                then?()
                Task.detached(priority: .utility) {
                    let outline = canvas.outline()
                    await MainActor.run { doc.outline = outline }
                }
            }
        }
    }

    func open(_ recent: Recent) {
        var stale = false
        guard let url = try? URL(resolvingBookmarkData: recent.bookmark, bookmarkDataIsStale: &stale) else {
            unavailable.insert(recent.id)
            error = "This file is no longer available."
            return
        }
        open(url)
    }

    func close() {
        saveReading()
        guard document?.saveInk() ?? true else { return }  // the alert says why; closing again discards
        document = nil
    }

    /// The document's bytes changed under its entry (its ink was saved, or a newer version was opened in place):
    /// the entry follows the new fingerprint and keeps its place; its picture is drawn again.
    private func moved(from old: String, to new: String, url: URL) {
        guard !old.isEmpty, !new.isEmpty, old != new,
              let id = recents.first(where: { $0.fingerprint == old })?.id else { return }
        recents.removeAll { $0.fingerprint == new && $0.id != id }
        if let i = recents.firstIndex(where: { $0.id == id }) { recents[i].fingerprint = new }
        Thumbnails.shared.make(id, url: url)
        save()
    }

    /// The copy saved with the edits replaces the open document, at the same place.
    func replace(with url: URL) {
        let point = document?.canvas.readingPoint()
        saveReading()
        document = nil
        open(url, at: point)
    }

    /// Closes without the edits that could not be saved.
    func discardAndClose() {
        saveReading()
        document = nil
    }

    /// Pinned first, then the most recently opened.
    var shownRecents: [Recent] {
        recents.sorted { $0.pinned != $1.pinned ? $0.pinned : $0.opened > $1.opened }
    }

    func forget(_ recent: Recent) {
        recents.removeAll { $0.id == recent.id }
        unavailable.remove(recent.id)
        Thumbnails.shared.forget(recent.id)
        save()
    }

    func pin(_ recent: Recent, _ on: Bool) {
        guard let i = recents.firstIndex(where: { $0.id == recent.id }) else { return }
        recents[i].pinned = on
        save()
    }

    /// Looks for every entry's file (off the main thread) and marks the ones that cannot be reached.
    func check() {
        let entries = recents
        Task.detached(priority: .utility) {
            var missing: Set<UUID> = []
            for r in entries {
                var stale = false
                guard let url = try? URL(resolvingBookmarkData: r.bookmark, bookmarkDataIsStale: &stale) else {
                    missing.insert(r.id)
                    continue
                }
                let scoped = url.startAccessingSecurityScopedResource()
                if !FileManager.default.isReadableFile(atPath: url.path) { missing.insert(r.id) }
                if scoped { url.stopAccessingSecurityScopedResource() }
            }
            await MainActor.run { self.unavailable = missing }
        }
    }

    /// Remembers where reading is in the open document.
    func saveReading() {
        guard let doc = document, !doc.fingerprint.isEmpty,
              let i = recents.firstIndex(where: { $0.fingerprint == doc.fingerprint }) else { return }
        let (page, y) = doc.canvas.readingPoint()
        guard recents[i].page != page || recents[i].y != y else { return }
        recents[i].page = page
        recents[i].y = y
        save()
    }

    /// The document's entry moves to the front (made the first time); returns it as it was, with the place to
    /// resume, or nil for a document not seen before.
    private func remember(_ url: URL, pages: Int, fingerprint: String) -> Recent? {
        guard let bookmark = try? url.bookmarkData() else { return nil }
        let name = url.deletingPathExtension().lastPathComponent
        // The same document keeps its entry (and its picture): found by its bytes; else the entry of the same file
        // whose bytes changed (rewritten by another app or a sync), as on Android; else, for entries saved before
        // fingerprints, by name and page count.
        let path = url.standardizedFileURL.path
        let index = recents.firstIndex { !fingerprint.isEmpty && $0.fingerprint == fingerprint }
            ?? recents.firstIndex { r in
                var stale = false
                return (try? URL(resolvingBookmarkData: r.bookmark, bookmarkDataIsStale: &stale))?
                    .standardizedFileURL.path == path
            }
            ?? recents.firstIndex { $0.fingerprint.isEmpty && $0.name == name && $0.pages == pages }
        let previous = index.map { recents.remove(at: $0) }
        let sameBytes = previous?.fingerprint == fingerprint || previous?.fingerprint.isEmpty == true
        var recent = Recent(id: previous?.id ?? UUID(), name: name, bookmark: bookmark, pages: pages, opened: Date(),
                            fingerprint: fingerprint)
        recent.page = sameBytes ? previous?.page ?? 0 : 0
        recent.y = sameBytes ? previous?.y ?? 0 : 0
        recent.pinned = previous?.pinned ?? false
        recents.insert(recent, at: 0)
        unavailable.remove(recent.id)
        if previous == nil || !sameBytes { Thumbnails.shared.make(recent.id, url: url) }
        // Unpinned entries beyond the limit go, the oldest first.
        let extra = recents.filter { !$0.pinned }.sorted { $0.opened > $1.opened }.dropFirst(60)
        for r in extra {
            recents.removeAll { $0.id == r.id }
            Thumbnails.shared.forget(r.id)
        }
        save()
        return previous
    }

    private func save() {
        if let data = try? JSONEncoder().encode(recents) { UserDefaults.standard.set(data, forKey: recentsKey) }
    }
}
