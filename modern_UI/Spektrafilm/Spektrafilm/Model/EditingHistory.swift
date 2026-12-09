import Foundation

/// Holds the snapshots for edits that have not yet been undone. A pair and
/// its sidecar form a single step, so eviction and undo always move them
/// together.
struct EditingHistory {
    struct Entry {
        let sidecar: Sidecar
        let pairSnapshot: (url: URL, pair: HalfFramePair)?
    }

    private var entries: [Entry] = []
    private var lastRecordedAt = Date.distantPast

    var count: Int { entries.count }

    /// Successive changes during a slider drag share the first snapshot.
    mutating func record(_ sidecar: Sidecar, pairSnapshot: (url: URL, pair: HalfFramePair)?,
                         at time: Date = Date()) {
        guard time.timeIntervalSince(lastRecordedAt) > 0.5 else { return }
        lastRecordedAt = time
        entries.append(Entry(sidecar: sidecar, pairSnapshot: pairSnapshot))
        if entries.count > 60 { entries.removeFirst() }
    }

    /// Explicit edits and the first edit after undo start their own step.
    mutating func beginStep() { lastRecordedAt = .distantPast }

    mutating func popLast() -> Entry? { entries.popLast() }
}
