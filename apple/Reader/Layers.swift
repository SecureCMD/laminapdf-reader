// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import SwiftUI

/// The document's layers as it presents them: labels, nested layers with a switch each, and a way back to
/// the document's own choice.
struct LayersPanel: View {
    let canvas: NativeCanvas
    @State private var rows: [NativeCanvas.LayerRow] = []
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List(rows) { row in
                if row.layer < 0 {
                    Text(row.name).font(.subheadline.weight(.semibold)).foregroundStyle(.secondary)
                        .padding(.leading, CGFloat(row.depth) * 16)
                } else {
                    Toggle(isOn: binding(row)) {
                        HStack(spacing: 6) {
                            Text(row.name.isEmpty ? String(localized: "Unnamed layer") : row.name)
                            if row.locked { Image(systemName: "lock.fill").font(.caption).foregroundStyle(.secondary) }
                        }
                    }
                    .disabled(row.locked)
                    .padding(.leading, CGFloat(row.depth) * 16)
                }
            }
            .listStyle(.plain)
            .navigationTitle("Layers")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button("Reset") {
                        canvas.resetLayers()
                        rows = canvas.layerRows()
                    }
                }
                ToolbarItem(placement: .topBarTrailing) { Button("Done") { dismiss() } }
            }
        }
        .frame(minWidth: 320, idealWidth: 360, minHeight: 360, idealHeight: 520)
        .onAppear { rows = canvas.layerRows() }
    }

    private func binding(_ row: NativeCanvas.LayerRow) -> Binding<Bool> {
        Binding(
            get: { rows.first { $0.id == row.id }?.visible ?? row.visible },
            set: { on in
                canvas.setLayer(row.layer, visible: on)
                rows = canvas.layerRows()  // a radio-button group may have turned others off
            })
    }
}
