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

    private var shown: [Recent] {
        query.isEmpty ? model.recents : model.recents.filter { $0.name.localizedCaseInsensitiveContains(query) }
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
                                Button { model.open(recent) } label: { RecentTile(recent: recent) }
                                    .buttonStyle(.plain)
                                    .contextMenu {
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
        .alert(model.error ?? "", isPresented: Binding(get: { model.error != nil },
                                                       set: { if !$0 { model.error = nil } })) {
            Button("OK", role: .cancel) {}
        }
    }
}

private struct RecentTile: View {
    let recent: Recent

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            RoundedRectangle(cornerRadius: 6)
                .fill(Color(uiColor: .secondarySystemBackground))
                .overlay(RoundedRectangle(cornerRadius: 6).stroke(Color(uiColor: .separator), lineWidth: 0.5))
                .overlay(Text("PDF").font(.caption.weight(.semibold)).foregroundStyle(.secondary))
                .aspectRatio(0.75, contentMode: .fit)
            Text(recent.name).font(.subheadline).lineLimit(2)
            Text("\(recent.pages) pages").font(.caption).foregroundStyle(.secondary).monospacedDigit()
        }
        .contentShape(Rectangle())
    }
}
