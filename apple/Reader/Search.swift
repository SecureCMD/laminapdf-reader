// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Combine
import SwiftUI

/// Search in the open document: the query, its options (remembered), and the matches as the canvas finds
/// them, from the page being read onward.
@MainActor
final class SearchModel: ObservableObject {
    @Published var open = false
    @Published var query = ""
    @Published private(set) var state = NativeCanvas.SearchState()
    @Published private(set) var matches: [NativeCanvas.SearchMatch] = []
    @AppStorage("searchMatchCase") var matchCase = false { willSet { objectWillChange.send() } }
    @AppStorage("searchWholeWords") var wholeWords = false { willSet { objectWillChange.send() } }
    @AppStorage("searchIgnoreAccents") var ignoreAccents = true { willSet { objectWillChange.send() } }

    private let canvas: NativeCanvas
    private var timer: AnyCancellable?
    private var pending: AnyCancellable?

    init(canvas: NativeCanvas) { self.canvas = canvas }

    /// Starts again a moment after typing stops, and at once for a changed option.
    func queryChanged() {
        pending = Just(()).delay(for: .milliseconds(250), scheduler: RunLoop.main).sink { [weak self] in self?.run() }
    }

    func run() {
        pending = nil
        matches = []
        let q = query.trimmingCharacters(in: .whitespaces)
        if q.isEmpty {
            canvas.clearSearch()
            state = canvas.searchState()
            timer = nil
            return
        }
        canvas.search(q, matchCase: matchCase, wholeWords: wholeWords, ignoreAccents: ignoreAccents)
        state = canvas.searchState()
        timer = Timer.publish(every: 0.15, on: .main, in: .common).autoconnect().sink { [weak self] _ in self?.poll() }
    }

    func close() {
        open = false
        pending = nil
        timer = nil
        canvas.clearSearch()
        state = canvas.searchState()
        matches = []
    }

    func step(_ direction: Int) {
        canvas.stepMatch(direction)
        state = canvas.searchState()
    }

    func show(_ match: NativeCanvas.SearchMatch) {
        canvas.showMatch(match.id)
        state = canvas.searchState()
    }

    private func poll() {
        let s = canvas.searchState()
        if s.count > matches.count {
            let firstTime = matches.isEmpty
            for i in matches.count..<s.count { if let m = canvas.searchMatch(i) { matches.append(m) } }
            // The first match found is shown at once: it is the nearest from the page being read.
            if firstTime, s.current < 0 { canvas.stepMatch(1) }
        }
        let now = canvas.searchState()
        if now != state { state = now }
        if now.done { timer = nil }
    }

    /// "27", "27+" while the search runs, "No matches".
    var countLabel: String {
        guard state.active else { return "" }
        if state.count == 0 { return state.done ? String(localized: "No matches") : "…" }
        let n = state.current >= 0 ? "\(state.current + 1) / \(state.count)" : "\(state.count)"
        return state.done ? n : n + "+"
    }
}

/// The search field with its count, previous and next, and the option chips; under the toolbar.
struct SearchBar: View {
    @ObservedObject var search: SearchModel
    @FocusState private var focused: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 12) {
                HStack {
                    Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
                    TextField("Search in document", text: $search.query)
                        .focused($focused)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .submitLabel(.search)
                        .onSubmit { search.step(1) }
                        .onChange(of: search.query) { _ in search.queryChanged() }
                    if !search.countLabel.isEmpty {
                        Text(search.countLabel).font(.footnote).monospacedDigit().foregroundStyle(.secondary)
                    }
                }
                .padding(.horizontal, 10).padding(.vertical, 7)
                .background(Color(uiColor: .tertiarySystemFill), in: RoundedRectangle(cornerRadius: 9))
                Button { search.step(-1) } label: { Image(systemName: "chevron.up") }
                    .keyboardShortcut("g", modifiers: [.command, .shift])
                    .disabled(search.state.count == 0)
                Button { search.step(1) } label: { Image(systemName: "chevron.down") }
                    .keyboardShortcut("g", modifiers: .command)
                    .disabled(search.state.count == 0)
                Button("Done") { search.close() }
                    .keyboardShortcut(.cancelAction)
            }
            HStack(spacing: 8) {
                chip("Match case", on: $search.matchCase)
                chip("Whole words", on: $search.wholeWords)
                chip("Ignore accents", on: $search.ignoreAccents)
            }
        }
        .padding(.horizontal, 16).padding(.vertical, 10)
        .onAppear { focused = true }
    }

    private func chip(_ title: LocalizedStringKey, on: Binding<Bool>) -> some View {
        Button {
            on.wrappedValue.toggle()
            search.run()
        } label: {
            Text(title).font(.footnote)
                .padding(.horizontal, 10).padding(.vertical, 5)
                .foregroundStyle(on.wrappedValue ? Palette.accent : Color.secondary)
                .background(on.wrappedValue ? Palette.accentWeak : Color.clear, in: Capsule())
                .overlay(Capsule().stroke(on.wrappedValue ? Color.clear : Color(uiColor: .separator)))
        }
        .buttonStyle(.plain)
    }
}

/// The matches as a list: page and the line around each match, the current one marked.
struct SearchResults: View {
    @ObservedObject var search: SearchModel

    var body: some View {
        ScrollViewReader { proxy in
            List(search.matches) { m in
                Button { search.show(m) } label: {
                    VStack(alignment: .leading, spacing: 3) {
                        Text("Page \(m.page + 1)").font(.caption).foregroundStyle(.secondary)
                        (Text(m.before) + Text(m.match).bold().foregroundColor(Palette.accent) + Text(m.after))
                            .font(.callout).lineLimit(2)
                    }
                }
                .buttonStyle(.plain)
                .listRowBackground(m.id == search.state.current ? Palette.accentWeak : Color.clear)
                .id(m.id)
            }
            .listStyle(.plain)
            .overlay {
                if search.state.active && search.state.done && search.matches.isEmpty {
                    Text("No matches").foregroundStyle(.secondary)
                }
            }
            .onChange(of: search.state.current) { c in
                if c >= 0 { withAnimation { proxy.scrollTo(c, anchor: .center) } }
            }
        }
    }
}
