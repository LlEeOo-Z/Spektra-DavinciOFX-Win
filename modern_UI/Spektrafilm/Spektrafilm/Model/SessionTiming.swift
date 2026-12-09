import Foundation
import Observation

/// Elapsed time for the frame operation shown by the editor.
@MainActor
@Observable
final class SessionWorkClock {
    private(set) var seconds: Double = 0
    @ObservationIgnored private var ticker: Task<Void, Never>?

    func start(isWorking: @escaping @MainActor () -> Bool) {
        guard ticker == nil else { return }
        let started = Date()
        seconds = 0
        ticker = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: .milliseconds(200))
                guard let self else { return }
                self.seconds = Date().timeIntervalSince(started)
                if !isWorking() { break }
            }
            self?.ticker = nil
            self?.seconds = 0
        }
    }
}

extension Session {
    /// Wall-clock for one stage of the open path, logged under
    /// `SPEKTRAFILM_CANVAS_LOG=1`.
    ///
    /// Tracks decode, engine setup and render separately. The render's
    /// `elapsed_ms` omits the work that prepares its input.
    /// A **class**, not a struct, and that is load-bearing: one open is one
    /// instrument, and a develop that joins an open already in flight (Solve
    /// pressed while the decode is still landing) has to report *that* open's
    /// stages. Handed by value, the second caller starts from zero and the
    /// `open` record describes half the path it is supposed to describe — which
    /// is exactly what RFC-016 §3 asks a record to fix.
    final class LoadClock {
        private var last = Date()
        private var total = Date()
        private var parts: [String] = []
        /// The same laps, as record fields (RFC-016 §3 `open`: "carrying the
        /// LoadClock stages as fields rather than a prose line"). Milliseconds
        /// as a `Double`, not the integer the stderr line rounds to — a 1 MP
        /// frame's `preview-texture` is under a millisecond often enough that
        /// rounding it to 0 would make the field a lie.
        private(set) var stages: [LogField] = []

        func lap(_ name: String) {
            let now = Date()
            let ms = now.timeIntervalSince(last) * 1000
            parts.append("\(name) \(Int(ms))")
            stages.append(.init(LoadClock.fieldName(name), ms))
            last = now
        }

        func summary() -> String {
            "open path (ms): " + parts.joined(separator: " · ") +
            " · TOTAL \(Int(Date().timeIntervalSince(total) * 1000))"
        }

        func totalMs() -> Double { Date().timeIntervalSince(total) * 1000 }

        /// Session setup a cold frame has to pay again before a print can be
        /// restored or recomputed.
        var setupMs: Double {
            let wanted = Set([
                Self.fieldName("decode"),
                Self.fieldName("frame"),
                Self.fieldName("engine.open"),
                Self.fieldName("solve"),
            ])
            return stages.filter { wanted.contains($0.name) }.reduce(0) { total, field in
                switch field.value {
                case .double(let value): total + value
                case .int(let value): total + Double(value)
                case .string, .bool: total
                }
            }
        }

        /// `engine.open` → `engine_open_ms`. The log's keys are snake_case and
        /// greppable; the stderr line keeps the engine's own spelling, because
        /// `AGENTS.md` documents it and people grep for it.
        static func fieldName(_ stage: String) -> String {
            stage.replacingOccurrences(of: "-", with: "_")
                 .replacingOccurrences(of: ".", with: "_") + "_ms"
        }
    }
}
