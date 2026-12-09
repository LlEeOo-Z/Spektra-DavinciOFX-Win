import Foundation
import XCTest

final class EditingHistoryTests: XCTestCase {
    private let start = Date(timeIntervalSinceReferenceDate: 100)

    func testFastEditsKeepTheFirstSnapshotAndExplicitStepsCanFollowImmediately() throws {
        var history = EditingHistory()
        let original = Sidecar()
        var changed = original
        changed.noFilm = true

        history.record(original, pairSnapshot: nil, at: start)
        history.record(changed, pairSnapshot: nil, at: start.addingTimeInterval(0.5))
        XCTAssertEqual(history.count, 1)

        history.beginStep()
        history.record(changed, pairSnapshot: nil, at: start.addingTimeInterval(0.5))
        XCTAssertEqual(history.count, 2)
        XCTAssertEqual(try XCTUnwrap(history.popLast()).sidecar, changed)
        XCTAssertEqual(try XCTUnwrap(history.popLast()).sidecar, original)
        XCTAssertNil(history.popLast())
    }

    func testEvictionKeepsEachPairWithItsOwnSidecar() throws {
        var history = EditingHistory()
        for step in 0...60 {
            var sidecar = Sidecar()
            sidecar.solvedEV = Double(step)
            let pair = HalfFramePair(folder: "folder-\(step)")
            let url = URL(fileURLWithPath: "/pair-\(step).spektrapair")
            history.record(sidecar, pairSnapshot: (url, pair), at: start.addingTimeInterval(Double(step)))
        }

        XCTAssertEqual(history.count, 60)
        for step in (1...60).reversed() {
            let entry = try XCTUnwrap(history.popLast())
            XCTAssertEqual(entry.sidecar.solvedEV, Double(step))
            XCTAssertEqual(entry.pairSnapshot?.url.lastPathComponent, "pair-\(step).spektrapair")
            XCTAssertEqual(entry.pairSnapshot?.pair.folder, "folder-\(step)")
        }
        XCTAssertNil(history.popLast())
    }
}
