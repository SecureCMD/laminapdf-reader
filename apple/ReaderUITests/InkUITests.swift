// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import XCTest

/// The pen's saving flows. Before running, put two PDFs in the app's Documents folder
/// (`xcrun simctl get_app_container booted com.securecmd.laminapdf.reader data`): `ro.pdf`, made read-only
/// (`chmod 444`), and `rw.pdf`, a fresh writable copy.
final class InkUITests: XCTestCase {
    override func setUp() {
        continueAfterFailure = false
    }

    /// Ink on a file that cannot be written: Done says so and offers a copy, which then becomes the document.
    func testReadOnlyFileOffersACopy() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-open", "ro.pdf", "-look", "normal", "-ink", "300,600,1200,700"]
        app.launch()
        let done = app.buttons["Done"]
        XCTAssertTrue(done.waitForExistence(timeout: 15))
        done.tap()
        let alert = app.alerts["The ink could not be saved"]
        XCTAssertTrue(alert.waitForExistence(timeout: 10))
        alert.buttons["Save a Copy…"].tap()
        let move = app.buttons["DOCPicker.actionButton"]  // "Save" in the system picker
        XCTAssertTrue(move.waitForExistence(timeout: 15))
        // The picker lists its locations a moment after it shows; a tap before that is lost.
        sleep(3)
        attach(app, "file mover")
        move.tap()
        sleep(3)
        if move.exists {
            attach(app, "still in the picker")
            move.tap()
        }
        // A copy of the same name may be there from an earlier run: keep both.
        let keepBoth = app.buttons["Keep Both"]
        if keepBoth.waitForExistence(timeout: 3) { keepBoth.tap() }
        // The picker goes; back on the document (the copy), with no alert.
        let gone = NSPredicate(format: "exists == false")
        expectation(for: gone, evaluatedWith: move)
        waitForExpectations(timeout: 20)
        attach(app, "copy open")
        XCTAssertTrue(app.buttons["Pen"].waitForExistence(timeout: 15))
        XCTAssertFalse(app.alerts.firstMatch.exists)
    }

    /// Ink saved into the file changes its bytes: the library still shows it once, and it reopens.
    func testSavedInkKeepsOneRecentEntry() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-open", "rw.pdf", "-look", "normal", "-ink", "300,600,1200,700"]
        app.launch()
        let done = app.buttons["Done"]
        XCTAssertTrue(done.waitForExistence(timeout: 15))
        done.tap()
        XCTAssertFalse(app.alerts.firstMatch.waitForExistence(timeout: 3))
        app.buttons["‹ Library"].tap()
        let tiles = app.staticTexts.matching(NSPredicate(format: "label == 'rw'"))
        XCTAssertTrue(tiles.firstMatch.waitForExistence(timeout: 10))
        attach(app, "library")
        let before = tiles.count  // 1 from a clean install; entries of earlier runs may be there too
        // Opened again (its new bytes): no new entry.
        tiles.firstMatch.tap()
        XCTAssertTrue(app.buttons["Pen"].waitForExistence(timeout: 15))
        app.buttons["‹ Library"].tap()
        XCTAssertTrue(tiles.firstMatch.waitForExistence(timeout: 10))
        XCTAssertEqual(tiles.count, before)
    }

    private func attach(_ app: XCUIApplication, _ name: String) {
        let shot = XCTAttachment(screenshot: app.screenshot())
        shot.name = name
        shot.lifetime = .keepAlways
        add(shot)
    }
}
