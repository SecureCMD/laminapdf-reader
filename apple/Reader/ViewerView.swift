// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Combine
import SwiftUI

/// The document: toolbar on top, outline in a sidebar that stays open on regular width (a sheet on
/// compact width), the canvas in the rest.
struct ViewerView: View {
    @EnvironmentObject private var model: ReaderModel
    @ObservedObject var doc: OpenDocument
    @Environment(\.horizontalSizeClass) private var sizeClass
    @Environment(\.colorScheme) private var scheme
    @State private var sidebar = false
    @State private var section = -1
    @State private var layers = false
    @State private var hasLayers = false
    @StateObject private var search: SearchModel
    @StateObject private var comments: CommentsModel

    init(doc: OpenDocument) {
        self.doc = doc
        _search = StateObject(wrappedValue: SearchModel(canvas: doc.canvas))
        _comments = StateObject(wrappedValue: CommentsModel(canvas: doc.canvas))
    }
    @AppStorage("spreads") private var spreads = PageLayout.Spreads.single.rawValue
    @AppStorage("across") private var across = false
    @AppStorage("rightToLeft") private var rightToLeft = false
    @AppStorage("pageLook") private var pageLook = PageLook.normal.rawValue
    // The pen: out or not, the tool, and each tool's colour and width (0 thin, 1 medium, 2 thick).
    @State private var inking = false
    @State private var tool: NativeCanvas.Tool = .pen
    @AppStorage("penColor") private var penColor = 0x000000
    @AppStorage("penWidth") private var penWidth = 1
    @AppStorage("highlighterColor") private var highlighterColor = 0xFFD400
    @AppStorage("highlighterWidth") private var highlighterWidth = 1
    @AppStorage("fingerDraws") private var fingerDraws = false
    /// A copy with the edits, waiting for the reader to choose where it goes.
    @State private var copy: URL?

    // What the file asks for, for this document only, until the reader picks otherwise in the View menu.
    @State private var fileSpreads: PageLayout.Spreads?
    @State private var fileRightToLeft: Bool?

    private var layout: PageLayout {
        PageLayout(spreads: fileSpreads ?? PageLayout.Spreads(rawValue: spreads) ?? .single, across: across,
                   rightToLeft: fileRightToLeft ?? rightToLeft)
    }
    private var spreadsChoice: Binding<String> {
        Binding(get: { layout.spreads.rawValue }, set: { fileSpreads = nil; spreads = $0 })
    }
    private var rightToLeftChoice: Binding<Bool> {
        Binding(get: { layout.rightToLeft }, set: { fileRightToLeft = nil; rightToLeft = $0 })
    }
    private let poll = Timer.publish(every: 0.4, on: .main, in: .common).autoconnect()

    private var docked: Bool { sizeClass == .regular }

    var body: some View {
        VStack(spacing: 0) {
            toolbar
            Divider()
            if inking {
                inkBar
                Divider()
            }
            if search.open {
                SearchBar(search: search)
                Divider()
            }
            HStack(spacing: 0) {
                if docked && search.open && !search.query.isEmpty {
                    SearchResults(search: search)
                        .frame(width: 320)
                        .transition(.move(edge: .leading))
                    Divider()
                } else if docked && comments.open {
                    CommentsList(model: comments)
                        .frame(width: 320)
                        .transition(.move(edge: .leading))
                    Divider()
                } else if docked && sidebar, let outline = doc.outline {
                    ContentsList(outline: outline, current: section, pick: pick)
                        .frame(width: 320)
                        .transition(.move(edge: .leading))
                    Divider()
                }
                ZStack(alignment: .bottom) {
                    CanvasSurface(canvas: doc.canvas, inking: inking, fingerDraws: fingerDraws)
                        .ignoresSafeArea(edges: .bottom)
                    if let notice = model.notice {
                        Text(notice)
                            .font(.callout)
                            .padding(.horizontal, 16).padding(.vertical, 10)
                            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 10))
                            .padding(.bottom, 72)
                            .allowsHitTesting(false)
                    }
                    Text("\(doc.page + 1) / \(doc.pageCount)")
                        .font(.footnote).monospacedDigit()
                        .padding(.horizontal, 12).padding(.vertical, 6)
                        .background(.regularMaterial, in: Capsule())
                        .padding(.bottom, 24)
                        .allowsHitTesting(false)
                }
            }
        }
        .sheet(item: $comments.tapped, onDismiss: { comments.closeTapped() }) { c in
            CommentDetail(comment: c) { comments.closeTapped() }
        }
        .sheet(isPresented: Binding(get: { !docked && comments.open }, set: { if !$0 { comments.open = false } })) {
            NavigationStack {
                CommentsList(model: comments)
                    .navigationTitle("Comments")
                    .navigationBarTitleDisplayMode(.inline)
                    .toolbar { Button("Done") { comments.open = false } }
            }
        }
        .sheet(isPresented: Binding(get: { !docked && sidebar }, set: { if !$0 { sidebar = false } })) {
            if let outline = doc.outline {
                NavigationStack {
                    ContentsList(outline: outline, current: section, pick: pick)
                        .navigationTitle("Outline").navigationBarTitleDisplayMode(.inline)
                }
            }
        }
        .alert(doc.inkProblem ?? "", isPresented: Binding(get: { doc.inkProblem != nil },
                                                          set: { if !$0 { doc.inkProblem = nil } })) {
            Button("OK", role: .cancel) {}
        }
        .alert("The ink could not be saved", isPresented: $doc.saveFailed) {
            Button("Save a Copy…") { copy = doc.saveCopy() }
            Button("Keep the ink", role: .cancel) {}
            Button("Discard the ink and close", role: .destructive) { model.discardAndClose() }
        } message: {
            Text("This file cannot be changed here. A copy with the ink can be saved elsewhere.")
        }
        .fileMover(isPresented: Binding(get: { copy != nil }, set: { _ in }), file: copy) { result in
            // The copy becomes the document being read; the original stays as it was. The temporary file goes.
            if let copy { try? FileManager.default.removeItem(at: copy.deletingLastPathComponent()) }
            copy = nil
            if case .success(let url) = result {
                inking = false
                model.replace(with: url)
            }
        }
        .alert("Open this link?", isPresented: Binding(get: { doc.link != nil }, set: { if !$0 { doc.link = nil } }),
               presenting: doc.link) { url in
            Button("Open") { UIApplication.shared.open(url) }
            Button("Cancel", role: .cancel) {}
        } message: { url in
            Text(url.absoluteString)
        }
        .onAppear {
            // Debug: `-search <text>` opens search with that text.
            let args = ProcessInfo.processInfo.arguments
            if let i = args.firstIndex(of: "-search"), i + 1 < args.count {
                search.open = true
                search.query = args[i + 1]
                search.run()
            }
            // Debug: `-ink x0,y0,x1,y1` (pixels) takes the pen out and draws a stroke, for scripted screenshots.
            if let i = args.firstIndex(of: "-ink"), i + 1 < args.count {
                let v = args[i + 1].split(separator: ",").compactMap { Float($0) }
                if v.count == 4 {
                    startInking()
                    DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { doc.canvas.testStroke(v) }
                }
            }
            // Debug: `-select <x> <y>` (fractions of the view) selects the word there once the page is drawn.
            if let i = args.firstIndex(of: "-select"), i + 2 < args.count, let fx = Float(args[i + 1]),
               let fy = Float(args[i + 2]) {
                let canvas = doc.canvas
                DispatchQueue.main.asyncAfter(deadline: .now() + 2) {
                    let (w, h) = canvas.viewSize
                    canvas.select(atX: fx * Float(w), y: fy * Float(h))
                }
            }
            hasLayers = !doc.canvas.layerRows().isEmpty
            doc.canvas.onComment = { [weak comments] in comments?.tappedOnPage() }
            // Debug: `-comments` opens the comment list.
            if args.contains("-comments") { comments.open = true }
            // Debug: `-comment <n>` goes to comment n and opens it.
            if let i = args.firstIndex(of: "-comment"), i + 1 < args.count, let n = Int(args[i + 1]) {
                let canvas = doc.canvas
                DispatchQueue.main.asyncAfter(deadline: .now() + 2) {
                    canvas.loadComments()
                    DispatchQueue.main.asyncAfter(deadline: .now() + 1) {
                        canvas.showComment(n)
                        comments.tapped = canvas.comment(n)
                    }
                }
            }
            // Debug: `-layers` opens the layer panel.
            if hasLayers && args.contains("-layers") { layers = true }
            if let p = doc.prefs {
                if p.rightToLeft { fileRightToLeft = true }
                // Two pages side by side only where they fit.
                if docked, let s = p.spreads { fileSpreads = s }
            }
            doc.canvas.setLayout(layout)
            // Debug: `-look sepia|night` sets how pages look.
            if let i = args.firstIndex(of: "-look"), i + 1 < args.count {
                pageLook = (args[i + 1] == "night" ? PageLook.night : args[i + 1] == "sepia" ? .sepia : .normal).rawValue
            }
            applyDisplay()
        }
        .onChange(of: layout) { l in
            doc.canvas.setLayout(l)
            doc.page = doc.canvas.currentPage
        }
        .onChange(of: scheme) { _ in applyDisplay() }
        .onChange(of: pageLook) { _ in applyDisplay() }
        .onReceive(poll) { _ in
            guard sidebar, let outline = doc.outline else { return }
            let s = doc.canvas.currentSection(outline)
            if s != section { section = s }
        }
        .onChange(of: doc.outline != nil) { has in
            guard has, let outline = doc.outline else { return }
            section = doc.canvas.currentSection(outline)
            // Debug: `-contents` opens the outline once it is loaded.
            if ProcessInfo.processInfo.arguments.contains("-contents") { sidebar = true }
        }
    }

    private var toolbar: some View {
        // On compact width (iPhone) the text buttons become their icons (board F04) so the title has room.
        HStack(spacing: docked ? 16 : 14) {
            Button { model.close() } label: {
                if docked { Text("‹ Library") } else { Image(systemName: "chevron.left") }
            }
            .accessibilityLabel("Library")
            if doc.outline != nil {
                Button {
                    if let outline = doc.outline { section = doc.canvas.currentSection(outline) }
                    comments.open = false
                    withAnimation(.easeOut(duration: 0.2)) { sidebar.toggle() }
                } label: {
                    if docked { Text("Contents") } else { Image(systemName: "list.bullet.indent") }
                }
                .accessibilityLabel("Contents")
            }
            Spacer()
            VStack(spacing: 0) {
                Text(doc.title).font(.headline).lineLimit(1)
                Text(doc.pageCount == 1 ? "1 page" : "\(doc.pageCount) pages").font(.caption).foregroundStyle(.secondary)
            }
            Spacer()
            Button {
                sidebar = false
                withAnimation(.easeOut(duration: 0.2)) { comments.open.toggle() }
            } label: { Image(systemName: comments.open ? "text.bubble.fill" : "text.bubble") }
                .accessibilityLabel("Comments")
            if hasLayers {
                Button { layers = true } label: { Image(systemName: "square.3.layers.3d") }
                    .accessibilityLabel("Layers")
                    .popover(isPresented: $layers) { LayersPanel(canvas: doc.canvas) }
            }
            Button {
                if inking { stopInking() } else { startInking() }
            } label: { Image(systemName: inking ? "pencil.tip.crop.circle.fill" : "pencil.tip.crop.circle") }
                .accessibilityLabel("Pen")
            // Command-Z and Shift-Command-Z: undo and redo ink (hidden; the pen bar has the buttons).
            Button("") { doc.canvas.undo() }
                .keyboardShortcut("z", modifiers: .command)
                .frame(width: 0, height: 0).opacity(0).accessibilityHidden(true)
            Button("") { doc.canvas.redo() }
                .keyboardShortcut("z", modifiers: [.command, .shift])
                .frame(width: 0, height: 0).opacity(0).accessibilityHidden(true)
            Button {
                if search.open { search.close() } else { search.open = true }
            } label: { Image(systemName: "magnifyingglass") }
                .keyboardShortcut("f", modifiers: .command)
                .accessibilityLabel("Search")
            Menu {
                Picker("Pages", selection: spreadsChoice) {
                    Text("One page").tag(PageLayout.Spreads.single.rawValue)
                    Text("Two pages").tag(PageLayout.Spreads.pairs.rawValue)
                    Text("Two pages, cover alone").tag(PageLayout.Spreads.cover.rawValue)
                }
                Picker("Scroll", selection: $across) {
                    Text("Scroll down").tag(false)
                    Text("Scroll across").tag(true)
                }
                Toggle("Right to left", isOn: rightToLeftChoice)
                Picker("Page look", selection: $pageLook) {
                    Text("Normal pages").tag(PageLook.normal.rawValue)
                    Text("Sepia pages").tag(PageLook.sepia.rawValue)
                    Text("Night pages").tag(PageLook.night.rawValue)
                }
            } label: {
                if docked { Text("View") } else { Image(systemName: "rectangle.split.1x2") }
            }
            .accessibilityLabel("View")
            // Control-Option-N: night pages on or off (hidden; the menu shows the choice).
            Button("") {
                pageLook = pageLook == PageLook.night.rawValue ? PageLook.normal.rawValue : PageLook.night.rawValue
            }
            .keyboardShortcut("n", modifiers: [.control, .option])
            .frame(width: 0, height: 0)
            .opacity(0)
            .accessibilityHidden(true)
            Button { doc.canvas.fit() } label: {
                if docked { Text("Fit") } else { Image(systemName: "arrow.left.and.right") }
            }
            .accessibilityLabel("Fit")
        }
        .padding(.horizontal, docked ? 16 : 12)
        .frame(height: 52)
    }

    // MARK: pen

    private static let penColors = [0x000000, 0x1D4ED8, 0xDC2626, 0x15803D]
    private static let penColorNames = ["Black", "Blue", "Red", "Green"]
    private static let highlighterColors = [0xFFD400, 0x7CE08A, 0xFF8AC8, 0x7CC4FF]
    private static let highlighterColorNames = ["Yellow", "Green", "Pink", "Blue"]
    private static let penWidths: [Float] = [0.8, 1.5, 3]
    private static let highlighterWidths: [Float] = [8, 12, 18]

    private func startInking() {
        inking = true
        applyTool()
    }

    private func stopInking() {
        inking = false
        doc.canvas.setTool(.none)
        doc.saveInk()
    }

    private func applyTool() {
        guard inking else { return }
        switch tool {
        case .highlighter:
            doc.canvas.setTool(.highlighter, color: UInt32(highlighterColor),
                               width: Self.highlighterWidths[min(max(highlighterWidth, 0), 2)], opacity: 0.35)
        case .eraser: doc.canvas.setTool(.eraser)
        default:
            doc.canvas.setTool(.pen, color: UInt32(penColor), width: Self.penWidths[min(max(penWidth, 0), 2)], opacity: 1)
        }
    }

    /// The pen bar: one row on regular width; on compact width (iPhone) the tools and actions on the first row
    /// and the colours and widths on a second, so everything stays on screen.
    private var inkBar: some View {
        Group {
            if docked {
                HStack(spacing: 14) {
                    toolPicker
                    inkStyle
                    Spacer(minLength: 0)
                    inkActions
                }
                .frame(height: 48)
            } else {
                VStack(spacing: 2) {
                    HStack(spacing: 14) {
                        toolPicker
                        Spacer(minLength: 0)
                        inkActions
                    }
                    .frame(height: 44)
                    if tool != .eraser {
                        HStack(spacing: 6) {
                            inkStyle
                            Spacer(minLength: 0)
                        }
                        .frame(height: 40)
                    }
                }
            }
        }
        .padding(.horizontal, docked ? 16 : 12)
    }

    private var toolPicker: some View {
        Picker("Tool", selection: Binding(get: { tool }, set: { tool = $0; applyTool() })) {
            if docked {
                Text("Pen").tag(NativeCanvas.Tool.pen)
                Text("Highlighter").tag(NativeCanvas.Tool.highlighter)
                Text("Eraser").tag(NativeCanvas.Tool.eraser)
            } else {
                Image(systemName: "pencil.tip").accessibilityLabel("Pen").tag(NativeCanvas.Tool.pen)
                Image(systemName: "highlighter").accessibilityLabel("Highlighter").tag(NativeCanvas.Tool.highlighter)
                Image(systemName: "eraser").accessibilityLabel("Eraser").tag(NativeCanvas.Tool.eraser)
            }
        }
        .pickerStyle(.segmented)
        .fixedSize()
    }

    @ViewBuilder private var inkStyle: some View {
        if tool != .eraser {
            let highlighter = tool == .highlighter
            let colors = highlighter ? Self.highlighterColors : Self.penColors
            let names = highlighter ? Self.highlighterColorNames : Self.penColorNames
            let chosen = highlighter ? highlighterColor : penColor
            ForEach(colors.indices, id: \.self) { i in
                Button {
                    if highlighter { highlighterColor = colors[i] } else { penColor = colors[i] }
                    applyTool()
                } label: {
                    Circle().fill(Color(uiColor: Palette.rgb(UInt32(colors[i]))))
                        .frame(width: chosen == colors[i] ? 28 : 22, height: chosen == colors[i] ? 28 : 22)
                        .overlay(Circle().stroke(chosen == colors[i] ? Color.accentColor : Color.secondary,
                                                 lineWidth: chosen == colors[i] ? 3 : 1))
                        .frame(width: 36, height: 36)
                }
                .accessibilityLabel(names[i])
                .accessibilityAddTraits(chosen == colors[i] ? .isSelected : [])
            }
            let width = highlighter ? highlighterWidth : penWidth
            ForEach(0..<3, id: \.self) { i in
                Button {
                    if highlighter { highlighterWidth = i } else { penWidth = i }
                    applyTool()
                } label: {
                    Circle().fill(width == i ? Color.accentColor : Color.secondary)
                        .frame(width: CGFloat(6 + 5 * i), height: CGFloat(6 + 5 * i))
                        .frame(width: 32, height: 36)
                }
                .accessibilityLabel(["Thin", "Medium", "Thick"][i])
                .accessibilityAddTraits(width == i ? .isSelected : [])
            }
        }
    }

    @ViewBuilder private var inkActions: some View {
        Button { doc.canvas.undo() } label: { Image(systemName: "arrow.uturn.backward") }
            .disabled(doc.editState & NativeCanvas.canUndo == 0)
            .accessibilityLabel("Undo")
        Button { doc.canvas.redo() } label: { Image(systemName: "arrow.uturn.forward") }
            .disabled(doc.editState & NativeCanvas.canRedo == 0)
            .accessibilityLabel("Redo")
        Toggle(isOn: $fingerDraws) { Image(systemName: "hand.draw") }
            .toggleStyle(.button)
            .accessibilityLabel("Draw with finger")
        Button("Done") { stopInking() }.bold().fixedSize()
    }

    private func applyDisplay() {
        doc.canvas.setDisplay(background: scheme == .dark ? Palette.canvasDark : Palette.canvasLight,
                              look: PageLook(rawValue: pageLook) ?? .normal)
    }

    private func pick(_ item: OutlineItem) {
        doc.canvas.goTo(page: item.page, y: item.y)
        section = item.id
        if !docked { sidebar = false }
    }
}
