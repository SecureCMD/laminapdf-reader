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
            ViewerView(doc: doc)
        } else {
            LibraryView()
        }
    }
}

/// A document the user opened before, reopened through a bookmark to its file.
struct Recent: Codable, Identifiable, Equatable {
    var id = UUID()
    var name: String
    var bookmark: Data
    var pages: Int
    var opened: Date
}

/// An open document: its canvas, its file access and what the viewer shows about it.
final class OpenDocument: ObservableObject, Identifiable {
    let canvas: NativeCanvas
    let name: String
    let pageCount: Int
    private let url: URL
    private let scoped: Bool
    @Published var page: Int = 0
    @Published var outline: Outline?
    /// A tapped web link waiting for the reader's answer.
    @Published var link: URL?

    init(canvas: NativeCanvas, url: URL, scoped: Bool) {
        self.canvas = canvas
        self.url = url
        self.scoped = scoped
        name = url.deletingPathExtension().lastPathComponent
        pageCount = canvas.pageCount
        canvas.onPage = { [weak self] p in self?.page = p }
        canvas.onLink = { [weak self] in
            guard let self, let s = self.canvas.takeLink(), let url = URL(string: s) else { return }
            self.link = url
        }
    }

    deinit {
        if scoped { url.stopAccessingSecurityScopedResource() }
    }
}

@MainActor
final class ReaderModel: ObservableObject {
    @Published private(set) var recents: [Recent] = []
    @Published var document: OpenDocument?
    @Published var error: String?
    @Published var opening = false
    private let recentsKey = "recents"
    private var observers: [NSObjectProtocol] = []

    init() {
        if let data = UserDefaults.standard.data(forKey: recentsKey),
           let list = try? JSONDecoder().decode([Recent].self, from: data) {
            recents = list
        }
        let center = NotificationCenter.default
        observers.append(center.addObserver(forName: UIApplication.didReceiveMemoryWarningNotification, object: nil,
                                            queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.trim(level: 2) }
        })
        observers.append(center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil,
                                            queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.trim(level: 1) }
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

    func open(_ url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        guard let canvas = NativeCanvas(density: Self.density, cacheBytes: Self.tileCacheBytes) else {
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
                self.document = doc
                self.remember(url, pages: doc.pageCount)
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
            error = "This file is no longer available."
            return
        }
        open(url)
    }

    func close() { document = nil }

    func forget(_ recent: Recent) {
        recents.removeAll { $0.id == recent.id }
        Thumbnails.shared.forget(recent.id)
        save()
    }

    private func remember(_ url: URL, pages: Int) {
        guard let bookmark = try? url.bookmarkData() else { return }
        let name = url.deletingPathExtension().lastPathComponent
        // The same document keeps its entry (and its picture), moved to the front.
        let previous = recents.first { $0.name == name && $0.pages == pages }
        recents.removeAll { $0.name == name && $0.pages == pages }
        let recent = Recent(id: previous?.id ?? UUID(), name: name, bookmark: bookmark, pages: pages, opened: Date())
        recents.insert(recent, at: 0)
        if previous == nil { Thumbnails.shared.make(recent.id, url: url) }
        while recents.count > 60 { Thumbnails.shared.forget(recents.removeLast().id) }
        save()
    }

    private func save() {
        if let data = try? JSONEncoder().encode(recents) { UserDefaults.standard.set(data, forKey: recentsKey) }
    }
}
