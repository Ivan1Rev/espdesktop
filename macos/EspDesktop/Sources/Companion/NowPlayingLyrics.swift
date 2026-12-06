import Foundation

// Lyrics for the panel's player (Foundation only). A Swift copy of the Linux
// companion's lyrics.py: the panel asks with action.invoke
// `spotify.lyrics.<generation>`; the Mac fetches the song's lyrics from LRCLIB
// and these functions turn them into `now_playing.lyrics` frames:
// - only characters the panel's lyric fonts can draw are kept (typographic
//   quotes, dashes and the ellipsis become plain ones, control characters go,
//   spaces collapse);
// - each line is at most 96 bytes of UTF-8, cut on a word boundary with "…";
// - a line with nothing drawable left becomes "...";
// - if fewer than half of the lines with letters survive as readable text the
//   answer is "unsupported" instead of a screen of dots;
// - at most 400 lines, frames of at most 64 lines that fit the text-frame limit.
enum NowPlayingLyrics {
    static let messageType = "now_playing.lyrics"
    static let maximumLines = 400
    static let maximumLineBytes = 96
    static let maximumFrameLines = 64
    static let maximumTimeMs = 86_400_000
    static let placeholder = "..."
    static let cutMark = "…"

    struct Line: Equatable, Sendable {
        var t: Int?
        var text: String
    }

    struct Prepared: Equatable, Sendable {
        var state: String
        var synced: Bool
        var lines: [Line]
        static let none = Prepared(state: "none", synced: false, lines: [])
    }

    /// The glyph list of the panel's lyric fonts (common/assets/text_glyphs.yaml).
    static let textGlyphs = [
        " ",
        "!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~",
        "\u{a1}\u{bf}\u{c0}\u{c1}\u{c2}\u{c3}\u{c4}\u{c5}\u{c6}\u{104}\u{102}\u{c7}\u{106}\u{10c}\u{10e}\u{110}"
            + "\u{c8}\u{c9}\u{ca}\u{cb}\u{118}\u{11a}\u{11e}\u{cc}\u{cd}\u{ce}\u{cf}\u{130}\u{139}\u{13d}\u{141}"
            + "\u{143}\u{147}\u{d1}\u{d2}\u{d3}\u{d4}\u{d5}\u{d6}\u{150}\u{d8}\u{154}\u{158}\u{15a}\u{15e}\u{218}"
            + "\u{160}\u{21a}\u{164}\u{d9}\u{da}\u{db}\u{dc}\u{16e}\u{170}\u{dd}\u{179}\u{17b}\u{17d}\u{de}\u{df}"
            + "\u{e0}\u{e1}\u{e2}\u{e3}\u{e4}\u{e5}\u{e6}\u{105}\u{103}\u{e7}\u{107}\u{10d}\u{10f}\u{111}\u{e8}"
            + "\u{e9}\u{ea}\u{eb}\u{119}\u{11b}\u{11f}\u{ec}\u{ed}\u{ee}\u{ef}\u{131}\u{13a}\u{13e}\u{142}\u{144}"
            + "\u{148}\u{f1}\u{f2}\u{f3}\u{f4}\u{f5}\u{f6}\u{151}\u{f8}\u{155}\u{159}\u{15b}\u{15f}\u{219}\u{161}"
            + "\u{165}\u{21b}\u{f9}\u{fa}\u{fb}\u{fc}\u{16f}\u{171}\u{fd}\u{17a}\u{17c}\u{17e}\u{fe}\u{ff}",
        "\u{401}\u{402}\u{403}\u{404}\u{405}\u{406}\u{407}\u{408}\u{409}\u{40a}\u{40b}\u{40c}\u{40e}\u{40f}"
            + "\u{490}\u{410}\u{411}\u{412}\u{413}\u{414}\u{415}\u{416}\u{417}\u{418}\u{419}\u{41a}\u{41b}\u{41c}"
            + "\u{41d}\u{41e}\u{41f}\u{420}\u{421}\u{422}\u{423}\u{424}\u{425}\u{426}\u{427}\u{428}\u{429}\u{42a}"
            + "\u{42b}\u{42c}\u{42d}\u{42e}\u{42f}\u{430}\u{431}\u{432}\u{433}\u{434}\u{435}\u{436}\u{437}\u{438}"
            + "\u{439}\u{43a}\u{43b}\u{43c}\u{43d}\u{43e}\u{43f}\u{440}\u{441}\u{442}\u{443}\u{444}\u{445}\u{446}"
            + "\u{447}\u{448}\u{449}\u{44a}\u{44b}\u{44c}\u{44d}\u{44e}\u{44f}\u{451}\u{452}\u{453}\u{454}\u{455}"
            + "\u{456}\u{457}\u{458}\u{459}\u{45a}\u{45b}\u{45c}\u{45e}\u{45f}\u{491}",
        "\u{391}\u{386}\u{392}\u{393}\u{394}\u{395}\u{388}\u{396}\u{397}\u{389}\u{398}\u{399}\u{38a}\u{3aa}"
            + "\u{39a}\u{39b}\u{39c}\u{39d}\u{39e}\u{39f}\u{38c}\u{3a0}\u{3a1}\u{3a3}\u{3a4}\u{3a5}\u{38e}\u{3ab}"
            + "\u{3a6}\u{3a7}\u{3a8}\u{3a9}\u{38f}\u{3b1}\u{3ac}\u{3b2}\u{3b3}\u{3b4}\u{3b5}\u{3ad}\u{3b6}\u{3b7}"
            + "\u{3ae}\u{3b8}\u{3b9}\u{3af}\u{3ca}\u{390}\u{3ba}\u{3bb}\u{3bc}\u{3bd}\u{3be}\u{3bf}\u{3cc}\u{3c0}"
            + "\u{3c1}\u{3c3}\u{3c2}\u{3c4}\u{3c5}\u{3cd}\u{3cb}\u{3b0}\u{3c6}\u{3c7}\u{3c8}\u{3c9}\u{3ce}",
        "\u{2014}\u{2013}\u{2026}\u{b7}\u{b0}\u{2022}\u{20ac}\u{a3}\u{a5}\u{a2}\u{b5}\u{b9}\u{b2}\u{b3}\u{bc}"
            + "\u{bd}\u{be}\u{aa}\u{ba}\u{ab}\u{bb}\u{2018}\u{2019}\u{201a}\u{201b}\u{201c}\u{201d}\u{201e}\u{2032}"
            + "\u{2033}\u{2039}\u{203a}\u{a9}\u{ae}\u{2122}\u{ac}\u{af}\u{b1}\u{d7}\u{f7}",
    ]
    static let glyphs = Set(textGlyphs.joined().unicodeScalars)

    private static let plain: [Unicode.Scalar: String] = [
        "\u{2018}": "'", "\u{2019}": "'", "\u{201a}": "'", "\u{201b}": "'", "\u{2032}": "'", "\u{2bc}": "'",
        "\u{b4}": "'", "`": "'",
        "\u{201c}": "\"", "\u{201d}": "\"", "\u{201e}": "\"", "\u{201f}": "\"", "\u{2033}": "\"",
        "\u{2010}": "-", "\u{2011}": "-", "\u{2012}": "-", "\u{2013}": "-", "\u{2014}": "-", "\u{2015}": "-",
        "\u{2212}": "-",
        "\u{2026}": "...",
    ]

    private static func isSpace(_ scalar: Unicode.Scalar) -> Bool {
        let value = scalar.value
        return scalar.properties.isWhitespace || value == 0xA0 || value == 0x1680 ||
            (0x2000...0x200B).contains(value) || value == 0x202F || value == 0x205F ||
            value == 0x3000 || value == 0xFEFF
    }

    private static func isControl(_ scalar: Unicode.Scalar) -> Bool {
        scalar.value <= 0x1F || (0x7F...0x9F).contains(scalar.value)
    }

    private static func isLetter(_ scalar: Unicode.Scalar) -> Bool {
        switch scalar.properties.generalCategory {
        case .uppercaseLetter, .lowercaseLetter, .titlecaseLetter, .modifierLetter, .otherLetter: return true
        default: return false
        }
    }

    private static func isAlphanumeric(_ scalar: Unicode.Scalar) -> Bool {
        if isLetter(scalar) { return true }
        switch scalar.properties.generalCategory {
        case .decimalNumber, .letterNumber, .otherNumber: return true
        default: return false
        }
    }

    static func letters(_ text: String) -> Int { text.unicodeScalars.filter(isLetter).count }

    private static func collapse(_ text: String) -> String {
        text.unicodeScalars.split(whereSeparator: { $0.properties.isWhitespace })
            .map(String.init).joined(separator: " ")
    }

    /// Only what the fonts can draw: typographic marks made plain, the rest dropped, spaces collapsed.
    static func drawable(_ text: String) -> String {
        var mapped = ""
        for scalar in text.precomposedStringWithCanonicalMapping.unicodeScalars {
            if isControl(scalar) || isSpace(scalar) {
                mapped.unicodeScalars.append(" ")
            } else if let replacement = plain[scalar] {
                mapped += replacement
            } else {
                mapped.unicodeScalars.append(scalar)
            }
        }
        var kept = String.UnicodeScalarView()
        for scalar in mapped.unicodeScalars where glyphs.contains(scalar) { kept.append(scalar) }
        return collapse(String(kept))
    }

    /// At most `maximumBytes` of UTF-8; a longer line ends at a word boundary with "…".
    static func cut(_ text: String, maximumBytes: Int = maximumLineBytes) -> String {
        if text.utf8.count <= maximumBytes { return text }
        let room = maximumBytes - cutMark.utf8.count
        var kept: [Unicode.Scalar] = []
        var used = 0
        for scalar in text.unicodeScalars {
            let size = String(scalar).utf8.count
            if used + size > room { break }
            kept.append(scalar)
            used += size
        }
        if let space = kept.lastIndex(of: " "), space >= kept.count / 2 { // a word boundary not too far back
            kept = Array(kept[..<space])
        }
        while let last = kept.last, " ,;:-".unicodeScalars.contains(last) { kept.removeLast() }
        var head = String.UnicodeScalarView()
        head.append(contentsOf: kept)
        return String(head) + cutMark
    }

    private static func visible(_ text: String) -> Bool {
        // Punctuation alone ("?!") is still something to show; dots and spaces are not.
        text.unicodeScalars.contains { !$0.properties.isWhitespace && $0 != "." && $0 != "\u{2026}" }
    }

    static func cleanLine(_ text: String) -> String {
        let cleaned = cut(drawable(text))
        return cleaned.unicodeScalars.contains(where: isAlphanumeric) || visible(cleaned) ? cleaned : placeholder
    }

    /// Sanitise fetched lines for the panel.
    static func prepare(_ input: [Line], synced wantSynced: Bool) -> Prepared {
        var synced = wantSynced
        var raw = input
        if synced {
            let timed = input.enumerated().filter { $0.element.t != nil }
            if timed.isEmpty {
                synced = false
            } else {
                // Stable: equal times keep their order.
                raw = timed.sorted { ($0.element.t!, $0.offset) < ($1.element.t!, $1.offset) }.map(\.element)
            }
        }
        var output: [Line] = []
        var withLetters = 0
        var readable = 0
        for line in raw {
            let cleaned = cleanLine(line.text)
            let count = letters(line.text)
            if count > 0 {
                withLetters += 1
                if letters(cleaned) * 2 >= count { readable += 1 }
            }
            if !synced && cleaned == placeholder { continue } // blank lines between verses of plain text
            let time = synced ? min(max(line.t ?? 0, 0), maximumTimeMs) : nil
            output.append(Line(t: time, text: cleaned))
        }
        if withLetters == 0 || output.isEmpty { return .none }
        if readable * 2 < withLetters { return Prepared(state: "unsupported", synced: false, lines: []) }
        // Synced lyrics often end with an empty gap line: no use at the end.
        while output.last?.text == placeholder { output.removeLast() }
        return Prepared(state: "ok", synced: synced, lines: Array(output.prefix(maximumLines)))
    }

    /// A frame without lines: "none", "unsupported" or "loading".
    static func answer(generation: UInt32, state: String) -> [String: Any] {
        ["generation": generation, "state": state, "synced": false, "total": 0, "offset": 0, "lines": [Any]()]
    }

    /// The now_playing.lyrics frames for one song, in order.
    static func frames(generation: UInt32, prepared: Prepared, maximumBytes: Int,
                       protocolVersion: Int) -> [[String: Any]] {
        guard prepared.state == "ok", !prepared.lines.isEmpty else {
            return [answer(generation: generation, state: prepared.state == "ok" ? "none" : prepared.state)]
        }
        let total = prepared.lines.count
        var result: [[String: Any]] = []
        var offset = 0
        while offset < total {
            var items: [[String: Any]] = []
            func frame() -> [String: Any] {
                ["generation": generation, "state": "ok", "synced": prepared.synced, "total": total,
                 "offset": offset, "lines": items]
            }
            while offset + items.count < total && items.count < maximumFrameLines {
                let line = prepared.lines[offset + items.count]
                items.append(prepared.synced ? ["t": line.t ?? 0, "text": line.text] : ["text": line.text])
                if NowPlayingWire.encodedSize(type: messageType, fields: frame(),
                                              protocolVersion: protocolVersion) > maximumBytes {
                    items.removeLast()
                    break
                }
            }
            if items.isEmpty { return [answer(generation: generation, state: "none")] }
            result.append(frame())
            offset += items.count
        }
        return result
    }

    /// The contract check for one frame (the generated Mac schema may predate this message).
    static func valid(_ frame: [String: Any]) -> Bool {
        func integer(_ value: Any?, _ range: ClosedRange<Double>) -> Bool {
            guard let number = value as? NSNumber, !NowPlayingWire.isBoolean(number) else { return false }
            return range.contains(number.doubleValue) && number.doubleValue.rounded(.towardZero) == number.doubleValue
        }
        guard integer(frame["generation"], 1...Double(UInt32.max)),
              let state = frame["state"] as? String, ["ok", "none", "loading", "unsupported"].contains(state),
              frame["synced"] is Bool,
              integer(frame["total"], 0...400), integer(frame["offset"], 0...400),
              let lines = frame["lines"] as? [[String: Any]], lines.count <= maximumFrameLines else { return false }
        return lines.allSatisfy { line in
            guard let text = line["text"] as? String, text.utf8.count <= maximumLineBytes,
                  !text.utf8.contains(0) else { return false }
            return line["t"] == nil || integer(line["t"], 0...Double(maximumTimeMs))
        }
    }

    /// LRC text ("[mm:ss.xx] words", several stamps per line allowed).
    static func parseLRC(_ text: String) -> [Line] {
        var lines: [(line: Line, order: Int)] = []
        for row in text.split(omittingEmptySubsequences: false, whereSeparator: { $0 == "\n" || $0 == "\r\n" }) {
            var rest = Substring(row.hasSuffix("\r") ? row.dropLast() : row)
            var stamps: [Int] = []
            while let found = leadingStamp(rest) {
                stamps.append(found.milliseconds)
                rest = found.rest
            }
            for stamp in stamps {
                lines.append((Line(t: stamp, text: rest.trimmingCharacters(in: .whitespaces)), lines.count))
            }
            if lines.count >= maximumLines { break }
        }
        return lines.sorted { ($0.line.t ?? 0, $0.order) < ($1.line.t ?? 0, $1.order) }.map(\.line)
    }

    /// "[m:ss]", "[mm:ss.xx]" or "[mmm:ss:xxx]" at the start of `text`.
    private static func leadingStamp(_ text: Substring) -> (milliseconds: Int, rest: Substring)? {
        guard text.first == "[", let close = text.firstIndex(of: "]") else { return nil }
        let inside = text[text.index(after: text.startIndex)..<close]
        let parts = inside.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
        guard parts.count == 2 else { return nil }
        let minutes = parts[0]
        var seconds = parts[1]
        var fraction: Substring = "0"
        if let separator = seconds.firstIndex(where: { $0 == "." || $0 == ":" }) {
            fraction = seconds[seconds.index(after: separator)...]
            seconds = seconds[..<separator]
        }
        func digits(_ value: Substring, _ range: ClosedRange<Int>) -> Int? {
            guard range.contains(value.count), value.allSatisfy({ $0.isASCII && $0.isNumber }) else { return nil }
            return Int(value)
        }
        guard let minute = digits(minutes, 1...3), let second = digits(seconds, 1...2),
              digits(fraction, 1...3) != nil else { return nil }
        let millis = Int(String(fraction).padding(toLength: 3, withPad: "0", startingAt: 0)) ?? 0
        return (minute * 60_000 + second * 1000 + millis, text[text.index(after: close)...])
    }
}

/// LRCLIB (https://lrclib.net, free, no key): the request and the answer.
enum LRCLIB {
    enum Outcome: Equatable {
        case found(Prepared)
        case none
        case failed(retryAfterSeconds: Double?)
        typealias Prepared = NowPlayingLyrics.Prepared
    }

    static let endpoint = "https://lrclib.net/api/get"
    static let pauseSeconds = 60.0

    /// /api/get with title, artist, album and length (seconds); nil without a title or artist.
    static func requestURL(title: String, artist: String, album: String, durationMs: Double) -> URL? {
        let title = NowPlayingWire.clean(title)
        let artist = NowPlayingWire.clean(artist)
        guard !title.isEmpty, !artist.isEmpty else { return nil }
        var query: [(String, String)] = [("artist_name", artist), ("track_name", title)]
        let album = NowPlayingWire.clean(album)
        if !album.isEmpty { query.append(("album_name", album)) }
        let seconds = Int((durationMs / 1000).rounded())
        if seconds > 0 { query.append(("duration", String(seconds))) }
        var allowed = CharacterSet.alphanumerics.intersection(CharacterSet(charactersIn: "\u{0}"..."\u{7f}"))
        allowed.insert(charactersIn: "-._~")
        let encoded = query.map { key, value in
            key + "=" + (value.addingPercentEncoding(withAllowedCharacters: allowed) ?? "")
        }.joined(separator: "&")
        return URL(string: endpoint + "?" + encoded)
    }

    /// Turn an HTTP answer into lyrics (prepared for the panel), "none" or a failure.
    static func outcome(status: Int, body: Data, retryAfter: String?) -> Outcome {
        switch status {
        case 404: return .none
        case 429:
            let seconds = retryAfter.flatMap(Double.init).flatMap { $0 > 0 ? min($0, 3600) : nil }
            return .failed(retryAfterSeconds: seconds ?? pauseSeconds)
        case 200: break
        default: return .failed(retryAfterSeconds: nil)
        }
        guard let object = try? JSONSerialization.jsonObject(with: body) as? [String: Any] else {
            return .failed(retryAfterSeconds: nil)
        }
        if (object["instrumental"] as? Bool) == true { return .none }
        if let synced = object["syncedLyrics"] as? String,
           !synced.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let lines = NowPlayingLyrics.parseLRC(synced)
            if !lines.isEmpty { return .found(NowPlayingLyrics.prepare(lines, synced: true)) }
        }
        if let plain = object["plainLyrics"] as? String,
           !plain.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let rows = plain.split(omittingEmptySubsequences: false, whereSeparator: { $0 == "\n" || $0 == "\r\n" })
            let lines = rows.prefix(NowPlayingLyrics.maximumLines).map {
                NowPlayingLyrics.Line(t: nil, text: String($0))
            }
            return .found(NowPlayingLyrics.prepare(Array(lines), synced: false))
        }
        return .none
    }
}
