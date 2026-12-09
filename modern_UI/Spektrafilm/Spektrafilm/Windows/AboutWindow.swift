//  AboutWindow.swift — who made this, under what licence, and where the
//  source is.
//
//  **Not a nicety.** Two of the three licences the bundle carries require
//  something visible, and one of them names this screen: CC BY-SA 4.0, on the
//  film and paper profiles, says the attribution must survive "whether the LUT
//  is shipped inside a .cube header, an ICC profile field, an app's About
//  screen, a paid plugin … the form can vary; the information cannot
//  disappear." The GPL requires the licence text and an offer of the
//  corresponding source. So: the credit is on the front, the full texts are
//  one click away, and both are read out of the bundle rather than retyped
//  here — a licence text that drifts from the file beside it is worse than
//  none (HANDOFF-DISTRIBUTION §2.3).

import AppKit
import SwiftUI

struct AboutWindow: View {
    @State private var showing: Licence?

    /// One licence text in the bundle. `body` is read lazily: five files, of
    /// which the GPL alone is 35 kB, and the panel usually shows none of them.
    struct Licence: Identifiable, Hashable {
        let id: String       // the file name
        let english: String
        let simplifiedChinese: String
        @MainActor var title: String { L(english, zh: simplifiedChinese) }
        var url: URL? { AboutWindow.licenceDirectory?.appending(path: id) }
        var body: String {
            (url.flatMap { try? String(contentsOf: $0, encoding: .utf8) })
                ?? "\(id) is missing from this build. Run Tools/bundle-licenses.sh."
        }
    }

    /// Where the corresponding source is, and the **one** place that string
    /// lives in the app.
    ///
    /// This is the GPL's written offer, so it is not decoration: a binary
    /// distributed under GPL-3.0 has to tell the person holding it where to
    /// get the source *of that binary*. The shipped `Licenses/README.txt`
    /// carries the same sentence, written by `Tools/bundle-licenses.sh`, and
    /// `LicensingTests` asserts the two agree — they did not, for two product
    /// renames: the panel pointed here and the licence file still pointed at
    /// the upstream project, which is the source of the profiles and not of
    /// this application.
    ///
    /// **If the repository is renamed, change it here and in
    /// `bundle-licenses.sh`, then re-run that script.** GitHub redirects a
    /// renamed repository, so the old link keeps resolving and nothing breaks
    /// loudly — which is exactly why it needs saying.
    static let sourceURL = "https://github.com/LlEeOo-Z/Spektra-DavinciOFX-Win"
    /// The same URL as the panel shows it, without the scheme.
    static var sourceLabel: String {
        sourceURL.replacingOccurrences(of: "https://", with: "")
    }

    /// The upstream project: the profiles, the print model and the engine's
    /// science. A different work under a different licence, and the reason
    /// two source links appear on this panel rather than one.
    static let upstreamURL = "https://github.com/andreavolpato/spektrafilm"

    static let licences = [
        Licence(id: "SpektraLab-GPL-3.0.txt",
                english: "GNU GPL v3 — the application and the engine",
                simplifiedChinese: "GNU GPL v3（应用和渲染引擎）"),
        Licence(id: "Profiles-and-LUTs-CC-BY-SA-4.0.txt",
                english: "CC BY-SA 4.0 — the profiles and the print LUTs",
                simplifiedChinese: "CC BY-SA 4.0（感光材料配置和印相 LUT）"),
        Licence(id: "Profiles-and-LUTs-CHANGELOG.txt",
                english: "Changes to the profiles and LUTs in this build",
                simplifiedChinese: "此版本的感光材料配置和 LUT 变更"),
        Licence(id: "metal-cpp-Apache-2.0.txt", english: "Apache 2.0 — metal-cpp",
                simplifiedChinese: "Apache 2.0（metal-cpp）"),
    ]

    /// `Bundle(for:)`, not `Bundle.main`, for `EngineClient`'s reason: the
    /// unit-test target is standalone, so `Bundle.main` is Xcode's test agent
    /// and every lookup misses.
    static var licenceDirectory: URL? {
        Bundle(for: BundleToken.self).url(forResource: "Licenses", withExtension: nil,
                                          subdirectory: "Resources")
    }
    private final class BundleToken {}

    @MainActor private static var version: String {
        let info = Bundle(for: BundleToken.self).infoDictionary
        let short = info?["CFBundleShortVersionString"] as? String ?? "?"
        let build = info?["CFBundleVersion"] as? String ?? "?"
        return L("Version \(short) (\(build))", zh: "版本 \(short) (\(build))")
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
            Divider()
            credits
            Divider()
            licenceList
        }
        .frame(width: 460)
        .background(Theme.card)
        .sheet(item: $showing) { licence in
            LicenceSheet(licence: licence) { showing = nil }
        }
    }

    private var header: some View {
        HStack(alignment: .top, spacing: 14) {
            Image(nsImage: NSApp.applicationIconImage)
                .resizable().frame(width: 64, height: 64)
            VStack(alignment: .leading, spacing: 3) {
                Text("SpektraLab").font(.system(size: 20, weight: .semibold))
                Text(AboutWindow.version).font(Theme.Font.sublabel).foregroundStyle(.secondary)
                Text(L("A spectral film and print simulation for macOS.",
                       zh: "适用于 macOS 的光谱胶片与印相模拟。"))
                    .font(Theme.Font.sublabel).foregroundStyle(.secondary)
            }
            Spacer(minLength: 0)
        }
        .padding(20)
    }

    private var credits: some View {
        VStack(alignment: .leading, spacing: 10) {
            // The one line that says which name belongs to which thing. This
            // app is SpektraLab; the engine, the profiles and the LUTs it uses
            // are spektrafilm's, and `SPEKTRAFILM_LICENSE.txt` asks that the
            // product branding be kept apart from the factual reference —
            // which it welcomes. Saying so on the About panel is where that
            // distinction is legible.
            Text(L("SpektraLab uses the spektrafilm engine, film and paper profiles, and the print-preview LUTs baked from them.",
                   zh: "SpektraLab 使用 spektrafilm 的引擎、胶片与相纸配置，以及由这些配置生成的印相预览 LUT。"))
                .font(Theme.Font.sublabel).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            // The attribution the CC BY-SA licence requires, in the form it
            // suggests: author, canonical source, licence.
            VStack(alignment: .leading, spacing: 2) {
                Text(L("Film simulation, measured profiles and print model", zh: "胶片模拟、实测材料配置与印相模型"))
                    .font(Theme.Font.groupHeader).foregroundStyle(Theme.text)
                Text(L("Andrea Volpato — licensed CC BY-SA 4.0", zh: "Andrea Volpato，采用 CC BY-SA 4.0 许可"))
                    .font(Theme.Font.sublabel).foregroundStyle(.secondary)
                link(AboutWindow.upstreamURL.replacingOccurrences(of: "https://", with: ""),
                     AboutWindow.upstreamURL)
            }
            VStack(alignment: .leading, spacing: 2) {
                Text(L("SpektraLab and its render engine", zh: "SpektraLab 及其渲染引擎"))
                    .font(Theme.Font.groupHeader).foregroundStyle(Theme.text)
                // The GPL's written offer, and the only form of it that is
                // any use: a place to get the code. It points at this
                // application's own repository, which is the work the GPL
                // covers — the upstream link above covers the profiles.
                Text(L("Free software under the GNU GPL v3 or later. You have the right to the corresponding source.",
                       zh: "本软件按 GNU GPL 第 3 版或更高版本发布。您有权获取对应的源代码。"))
                    .font(Theme.Font.sublabel).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                link(AboutWindow.sourceLabel, AboutWindow.sourceURL)
            }
            Text(L("The eight print-preview LUTs are derived from the profiles and carry the same CC BY-SA 4.0 licence. The changelog below describes the changes.",
                   zh: "八个印相预览 LUT 派生自材料配置，同样采用 CC BY-SA 4.0 许可。具体变更见下方记录。"))
                .font(Theme.Font.caption).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(20)
    }

    private var licenceList: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(L("Licences", zh: "许可协议")).font(Theme.Font.groupHeader).foregroundStyle(Theme.text)
            ForEach(AboutWindow.licences) { licence in
                Button { showing = licence } label: {
                    HStack(spacing: 6) {
                        Text(licence.title).font(Theme.Font.listItem).foregroundStyle(Theme.text)
                            .lineLimit(1).truncationMode(.tail)
                        Spacer(minLength: 0)
                        Image(systemName: "chevron.right").font(.system(size: 9))
                            .foregroundStyle(Theme.dim)
                    }
                    .frame(height: 20).contentShape(Rectangle())
                }
                .buttonStyle(.plain)
            }
            if let dir = AboutWindow.licenceDirectory {
                Button(L("Show the licence files in Finder", zh: "在访达中显示许可文件")) {
                    NSWorkspace.shared.activateFileViewerSelecting([dir])
                }
                .buttonStyle(.link).font(Theme.Font.caption)
            } else {
                // Said rather than hidden: a build with no licence texts is a
                // build that should not have been made.
                Text(L("This build carries no licence texts. Run Tools/bundle-licenses.sh and rebuild.",
                       zh: "此构建缺少许可文件。请运行 Tools/bundle-licenses.sh 后重新构建。"))
                    .font(Theme.Font.caption).foregroundStyle(Theme.accent)
            }
        }
        .padding(20)
    }

    private func link(_ label: String, _ url: String) -> some View {
        Button(label) { if let u = URL(string: url) { NSWorkspace.shared.open(u) } }
            .buttonStyle(.link).font(Theme.Font.sublabel)
    }
}

/// One licence, in full, selectable and scrollable.
///
/// Rendered in the app rather than handed to TextEdit: a signed, notarised
/// bundle's resources are read-only and opening them in another app is one
/// more thing that can fail on a stranger's machine, when the obligation is
/// simply that the text be *available*.
private struct LicenceSheet: View {
    let licence: AboutWindow.Licence
    let dismiss: () -> Void
    @State private var text = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(licence.title).font(.system(size: 13, weight: .semibold))
            ScrollView {
                Text(text)
                    .font(.system(size: 10.5, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(8)
            }
            .background(Theme.well, in: RoundedRectangle(cornerRadius: 4))
            HStack {
                if let url = licence.url {
                    Button(L("Show in Finder", zh: "在访达中显示")) {
                        NSWorkspace.shared.activateFileViewerSelecting([url])
                    }
                    .buttonStyle(.link).font(Theme.Font.caption)
                }
                Spacer()
                Button(L("Done", zh: "完成"), action: dismiss).keyboardShortcut(.defaultAction)
            }
        }
        .padding(16)
        .frame(width: 640, height: 520)
        .task { text = licence.body }
    }
}
