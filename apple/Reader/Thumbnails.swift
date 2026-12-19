// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import LaminaReaderKit
import UIKit

/// First-page pictures of recent documents, drawn by the core on a background queue and kept as files in
/// the caches folder (the system may delete them; they are drawn again when needed).
@MainActor
final class Thumbnails: ObservableObject {
    static let shared = Thumbnails()
    static let widthPoints: CGFloat = 170

    @Published private(set) var images: [UUID: UIImage] = [:]
    private var pending: Set<UUID> = []
    private let worker = Worker()
    private let folder: URL = {
        let caches = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
        let dir = caches.appendingPathComponent("thumbnails", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }()

    private func file(_ id: UUID) -> URL { folder.appendingPathComponent(id.uuidString + ".jpg") }

    /// The picture if it is ready; otherwise starts drawing it (from the file, or from the document through
    /// its bookmark) and publishes it when done.
    func image(for recent: Recent) -> UIImage? {
        if let image = images[recent.id] { return image }
        load(recent.id, url: nil, bookmark: recent.bookmark)
        return nil
    }

    /// Draws the picture of a document just opened, whose file is reachable now.
    func make(_ id: UUID, url: URL) {
        try? FileManager.default.removeItem(at: file(id))
        images[id] = nil
        load(id, url: url, bookmark: nil)
    }

    func forget(_ id: UUID) {
        images[id] = nil
        try? FileManager.default.removeItem(at: file(id))
    }

    private func load(_ id: UUID, url: URL?, bookmark: Data?) {
        guard !pending.contains(id) else { return }
        pending.insert(id)
        let path = file(id)
        let scale = UIScreen.main.scale
        let width = Int(Self.widthPoints * scale)
        let worker = worker
        Task.detached(priority: .utility) {
            let image: UIImage? = {
                if let data = try? Data(contentsOf: path) { return UIImage(data: data, scale: scale) }
                var target = url
                if target == nil, let bookmark {
                    var stale = false
                    target = try? URL(resolvingBookmarkData: bookmark, bookmarkDataIsStale: &stale)
                }
                guard let target, let drawn = worker.draw(target, width: width, scale: scale) else { return nil }
                try? drawn.jpegData(compressionQuality: 0.85)?.write(to: path, options: .atomic)
                return drawn
            }()
            await MainActor.run {
                self.pending.remove(id)
                if let image { self.images[id] = image }
            }
        }
    }

    /// Owns a core of its own; one drawing at a time.
    private final class Worker: @unchecked Sendable {
        private let lock = NSLock()
        private var core: OpaquePointer?

        func draw(_ url: URL, width: Int, scale: CGFloat) -> UIImage? {
            lock.lock()
            defer { lock.unlock() }
            if core == nil {
                var o = lpr_core_options()
                lpr_core_options_init(&o)
                _ = withOptionalCString(NativeCanvas.fontDir) { fonts in
                    o.font_dir = fonts
                    return lpr_core_create_with(&o, &core)
                }
            }
            guard let core else { return nil }
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            var thumb: OpaquePointer?
            guard lpr_thumbnail_file(core, url.path, nil, Int32(width), &thumb) == LPR_OK, let thumb else { return nil }
            defer { lpr_thumbnail_close(thumb) }
            let w = Int(lpr_thumbnail_width(thumb)), h = Int(lpr_thumbnail_height(thumb))
            guard let pixels = lpr_thumbnail_pixels(thumb) else { return nil }
            // Premultiplied BGRA, the engine's order on Apple platforms.
            let data = Data(bytes: pixels, count: w * h * 4) as CFData
            guard let provider = CGDataProvider(data: data),
                  let cg = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4,
                                   space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                   bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Little.rawValue |
                                                            CGImageAlphaInfo.premultipliedFirst.rawValue),
                                   provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
            else { return nil }
            return UIImage(cgImage: cg, scale: scale, orientation: .up)
        }
    }
}
