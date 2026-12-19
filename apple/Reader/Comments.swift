// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Combine
import SwiftUI

/// The document's comments, collected while the list is open, and the one tapped on a page.
@MainActor
final class CommentsModel: ObservableObject {
    @Published var open = false {
        didSet { open ? start() : stop() }
    }
    @Published private(set) var state = NativeCanvas.CommentsState()
    @Published private(set) var comments: [NativeCanvas.Comment] = []
    @Published var current: Int?
    /// The comment tapped on a page, shown on its own.
    @Published var tapped: NativeCanvas.Comment?

    private let canvas: NativeCanvas
    private var timer: AnyCancellable?

    init(canvas: NativeCanvas) { self.canvas = canvas }

    func tappedOnPage() { tapped = canvas.comment(NativeCanvas.tappedComment) }

    func show(_ c: NativeCanvas.Comment) {
        current = c.id
        canvas.showComment(c.id)
    }

    func closeTapped() {
        tapped = nil
        if !open { canvas.unmarkComment() }
    }

    private func start() {
        canvas.loadComments()
        poll()
        timer = Timer.publish(every: 0.2, on: .main, in: .common).autoconnect().sink { [weak self] _ in self?.poll() }
    }

    private func stop() {
        timer = nil
        current = nil
        canvas.unmarkComment()
    }

    private func poll() {
        let s = canvas.commentsState()
        if s.count > comments.count {
            comments += (comments.count..<s.count).compactMap { canvas.comment($0) }
        } else if s.count < comments.count {
            comments = []  // another document
        }
        state = s
        if s.done { timer = nil }
    }
}

/// What kind of comment, in words.
func commentKind(_ type: String) -> String {
    switch type {
    case "Text": String(localized: "Note")
    case "FreeText": String(localized: "Text box")
    case "Highlight": String(localized: "Highlight")
    case "Underline": String(localized: "Underline")
    case "Squiggly": String(localized: "Squiggly underline")
    case "StrikeOut": String(localized: "Strikethrough")
    case "Ink": String(localized: "Drawing")
    case "Square": String(localized: "Rectangle")
    case "Circle": String(localized: "Ellipse")
    case "Line": String(localized: "Line")
    case "Polygon": String(localized: "Polygon")
    case "PolyLine": String(localized: "Polyline")
    case "Stamp": String(localized: "Stamp")
    case "Caret": String(localized: "Insertion")
    case "FileAttachment": String(localized: "Attachment")
    case "Sound": String(localized: "Sound")
    default: type
    }
}

private struct CommentHeader: View {
    let comment: NativeCanvas.Comment

    var body: some View {
        HStack(spacing: 6) {
            Circle().fill(comment.color.map { Color(uiColor: Palette.rgb($0)) } ?? Color.secondary.opacity(0.4))
                .frame(width: 10, height: 10)
            Text(commentKind(comment.type)).font(.subheadline.weight(.semibold))
            if !comment.state.isEmpty {
                Text(comment.state).font(.caption).padding(.horizontal, 6).padding(.vertical, 1)
                    .background(Capsule().fill(Color.secondary.opacity(0.15)))
            }
            Spacer()
            Text("Page \(comment.page + 1)").font(.caption).foregroundStyle(.secondary)
        }
    }
}

private struct Byline: View {
    let author, date: String

    var body: some View {
        let parts = [author, date].filter { !$0.isEmpty }
        if !parts.isEmpty {
            Text(parts.joined(separator: " · ")).font(.caption).foregroundStyle(.secondary)
        }
    }
}

/// The comments of the document, in page order; a tap goes to one and marks it.
struct CommentsList: View {
    @ObservedObject var model: CommentsModel

    var body: some View {
        ScrollViewReader { proxy in
            List(model.comments) { c in
                VStack(alignment: .leading, spacing: 4) {
                    CommentHeader(comment: c)
                    Byline(author: c.author, date: c.date)
                    if !c.text.isEmpty { Text(c.text).font(.body).lineLimit(model.current == c.id ? nil : 3) }
                    if model.current == c.id {
                        ForEach(Array(c.replies.enumerated()), id: \.offset) { _, r in Reply(reply: r) }
                    } else if !c.replies.isEmpty {
                        Text(c.replies.count == 1 ? String(localized: "1 reply") : String(localized: "\(c.replies.count) replies"))
                            .font(.caption).foregroundStyle(.secondary)
                    }
                }
                .padding(.vertical, 4)
                .contentShape(Rectangle())
                .onTapGesture { model.show(c) }
                .listRowBackground(model.current == c.id ? Color.accentColor.opacity(0.12) : Color.clear)
                .id(c.id)
            }
            .listStyle(.plain)
            .overlay {
                if model.comments.isEmpty {
                    if model.state.done {
                        Text("No comments").foregroundStyle(.secondary)
                    } else {
                        ProgressView("Looking for comments…")
                    }
                }
            }
            .onChange(of: model.current) { id in if let id { withAnimation { proxy.scrollTo(id) } } }
        }
    }
}

private struct Reply: View {
    let reply: NativeCanvas.Comment.Reply

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Byline(author: reply.author, date: reply.date)
            Text(reply.text).font(.callout)
        }
        .padding(.leading, 12)
        .overlay(alignment: .leading) { Rectangle().fill(Color.secondary.opacity(0.3)).frame(width: 2) }
        .padding(.top, 4)
    }
}

/// One comment in full, with its replies: what a tap on a note opens.
struct CommentDetail: View {
    let comment: NativeCanvas.Comment
    let done: () -> Void

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 8) {
                    CommentHeader(comment: comment)
                    Byline(author: comment.author, date: comment.date)
                    if !comment.subject.isEmpty { Text(comment.subject).font(.headline) }
                    if !comment.text.isEmpty { Text(comment.text).textSelection(.enabled) }
                    ForEach(Array(comment.replies.enumerated()), id: \.offset) { _, r in Reply(reply: r) }
                }
                .padding()
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .navigationTitle(commentKind(comment.type))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done", action: done) } }
        }
        .presentationDetents([.medium, .large])
    }
}
