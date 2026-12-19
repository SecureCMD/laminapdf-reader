// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import SwiftUI
import UniformTypeIdentifiers

/// Recents grid and one Open action.
struct LibraryView: View {
    @EnvironmentObject private var model: ReaderModel
    @State private var picking = false
    @State private var query = ""
    @State private var missing: Recent?

    private var shown: [Recent] {
        let all = model.shownRecents
        return query.isEmpty ? all : all.filter { $0.name.localizedCaseInsensitiveContains(query) }
    }

    var body: some View {
        NavigationStack {
            Group {
                if model.recents.isEmpty {
                    VStack(spacing: 16) {
                        Text("No recent documents").font(.title3).foregroundStyle(.secondary)
                        Button("Open from Files…") { picking = true }.buttonStyle(.borderedProminent)
                    }
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                    ScrollView {
                        LazyVGrid(columns: [GridItem(.adaptive(minimum: 170, maximum: 200), spacing: 24)],
                                  spacing: 24) {
                            ForEach(shown) { recent in
                                let gone = model.unavailable.contains(recent.id)
                                Button {
                                    if gone { missing = recent } else { model.open(recent) }
                                } label: { RecentTile(recent: recent, gone: gone) }
                                    .buttonStyle(.plain)
                                    .contextMenu {
                                        Button(recent.pinned ? "Unpin" : "Pin") { model.pin(recent, !recent.pinned) }
                                        Button("Remove from Recent", role: .destructive) { model.forget(recent) }
                                    }
                            }
                        }
                        .padding(24)
                    }
                    .searchable(text: $query, prompt: "Search")
                }
            }
            .navigationTitle("Recent")
            .toolbar {
                ToolbarItem(placement: .primaryAction) {
                    Button("Open") { picking = true }
                }
            }
            .overlay { if model.opening { ProgressView() } }
        }
        .fileImporter(isPresented: $picking, allowedContentTypes: [.pdf]) { result in
            if case let .success(url) = result { model.open(url) }
        }
        .onAppear { model.check() }
        .alert(missing?.name ?? "", isPresented: Binding(get: { missing != nil }, set: { if !$0 { missing = nil } }),
               presenting: missing) { recent in
            Button("Remove from Recent", role: .destructive) { model.forget(recent) }
            Button("Cancel", role: .cancel) {}
        } message: { _ in
            Text("This file is no longer available. It may have been moved or deleted.")
        }
        .alert(model.error ?? "", isPresented: Binding(get: { model.error != nil },
                                                       set: { if !$0 { model.error = nil } })) {
            Button("OK", role: .cancel) {}
        }
    }
}

private struct RecentTile: View {
    let recent: Recent
    let gone: Bool
    @ObservedObject private var thumbnails = Thumbnails.shared

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Color(uiColor: .secondarySystemBackground)
                .aspectRatio(0.75, contentMode: .fit)
                .overlay {
                    if !gone, let image = thumbnails.image(for: recent) {
                        Image(uiImage: image).resizable().scaledToFit()
                            .shadow(color: .black.opacity(0.18), radius: 3, y: 1)
                    } else {
                        Text("PDF").font(.caption.weight(.semibold)).foregroundStyle(.secondary)
                    }
                }
                .clipShape(RoundedRectangle(cornerRadius: 6))
            HStack(alignment: .firstTextBaseline, spacing: 4) {
                if recent.pinned { Image(systemName: "pin.fill").font(.caption2).foregroundStyle(.secondary) }
                Text(recent.name).font(.subheadline).lineLimit(2)
            }
            if gone {
                Text("Unavailable").font(.caption).foregroundStyle(.red)
            } else {
                Text("\(recent.page + 1) / \(recent.pages)").font(.caption).foregroundStyle(.secondary).monospacedDigit()
            }
        }
        .contentShape(Rectangle())
    }
}
