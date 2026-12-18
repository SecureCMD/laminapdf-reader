// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import SwiftUI

/// Which outline entries are expanded; starts from the document's own open flags.
struct OutlineTree {
    let items: [OutlineItem]
    var expanded: Set<Int>

    init(_ items: [OutlineItem]) {
        self.items = items
        expanded = Set(items.filter { $0.open && $0.childCount > 0 }.map(\.id))
    }

    mutating func toggle(_ i: Int) {
        if expanded.contains(i) { expanded.remove(i) } else { expanded.insert(i) }
    }

    /// Expands every ancestor of an entry so that it shows.
    mutating func reveal(_ i: Int) {
        var p = i >= 0 && i < items.count ? items[i].parent : -1
        while p >= 0 {
            expanded.insert(p)
            p = items[p].parent
        }
    }

    /// Entries whose ancestors are all expanded, in document order.
    func visible() -> [OutlineItem] {
        var out: [OutlineItem] = []
        var hiddenBelow = Int.max  // depth under a collapsed entry
        for it in items {
            if it.depth > hiddenBelow { continue }
            hiddenBelow = Int.max
            out.append(it)
            if it.childCount > 0 && !expanded.contains(it.id) { hiddenBelow = it.depth }
        }
        return out
    }
}

struct ContentsList: View {
    let outline: Outline
    let current: Int
    let pick: (OutlineItem) -> Void
    @State private var tree: OutlineTree

    init(outline: Outline, current: Int, pick: @escaping (OutlineItem) -> Void) {
        self.outline = outline
        self.current = current
        self.pick = pick
        var tree = OutlineTree(outline.items)
        tree.reveal(current)
        _tree = State(initialValue: tree)
    }

    var body: some View {
        ScrollViewReader { proxy in
            List(tree.visible()) { item in
                row(item).id(item.id)
                    .listRowInsets(EdgeInsets())
                    .listRowBackground(item.id == current ? Palette.accentWeak : Color.clear)
            }
            .listStyle(.plain)
            .onAppear { if current >= 0 { proxy.scrollTo(current, anchor: .center) } }
            .onChange(of: current) { c in
                tree.reveal(c)
                if c >= 0 { withAnimation { proxy.scrollTo(c, anchor: .center) } }
            }
        }
    }

    private func row(_ item: OutlineItem) -> some View {
        let selected = item.id == current
        let enabled = item.page >= 0
        return HStack(spacing: 0) {
            Group {
                if item.childCount > 0 {
                    Button { tree.toggle(item.id) } label: {
                        Text(tree.expanded.contains(item.id) ? "▾" : "▸").frame(width: 40, height: 44)
                    }
                    .buttonStyle(.plain)
                } else {
                    Color.clear.frame(width: 40, height: 44)
                }
            }
            .padding(.leading, CGFloat(8 + 16 * item.depth))
            Text(item.title)
                .lineLimit(2)
                .foregroundStyle(selected ? Palette.accent : .primary)
                .frame(maxWidth: .infinity, alignment: .leading)
            Text(item.label)
                .font(.footnote).monospacedDigit()
                .foregroundStyle(selected ? Palette.accent : .secondary)
                .padding(.horizontal, 16)
        }
        .frame(minHeight: 48)
        .contentShape(Rectangle())
        .opacity(enabled ? 1 : 0.38)
        .onTapGesture { if enabled { pick(item) } }
    }
}
