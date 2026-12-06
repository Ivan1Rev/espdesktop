import Foundation

// Music on the panel: the pure part (Foundation only, so the logic can be
// checked without a Mac). It mirrors the Linux companion's now_playing.py and
// lyrics.py: the same messages, fields, limits and timing. The system side
// (MediaRemote adapter, AppleScript, artwork encoding, LRCLIB) is in
// NowPlayingSystem.swift.

/// Controls the panel's player may show for the current player (`controls` on now_playing).
enum NowPlayingControl: String, CaseIterable, Sendable {
    case playPause = "play_pause"
    case next
    case previous
    case seek
    case like
    case queue
    case lyrics
    case shuffle
}

/// A playback command for the Mac's current player.
enum NowPlayingCommand: Equatable, Sendable {
    case playPause
    case next
    case previous
    case seek(milliseconds: Int)
}

/// What the Mac is playing, from whichever source found it.
struct NowPlayingTrack: Sendable {
    var applicationIdentifier: String
    var applicationName: String
    var contentIdentifier: String
    var title: String
    var artist: String
    var album: String
    var isPlaying: Bool
    var durationMs: Double
    /// The position at `sampledAt` (seconds since 1970).
    var positionMs: Double
    var sampledAt: Double
    var controls: Set<NowPlayingControl>
    /// Changes whenever the cover changes; nil without a cover.
    var artworkKey: String?
    var artworkData: Data?

    init(applicationIdentifier: String, applicationName: String, contentIdentifier: String = "",
         title: String, artist: String = "", album: String = "", isPlaying: Bool,
         durationMs: Double = 0, positionMs: Double = 0, sampledAt: Double = 0,
         controls: Set<NowPlayingControl> = [.playPause, .next, .previous, .seek],
         artworkKey: String? = nil, artworkData: Data? = nil) {
        self.applicationIdentifier = applicationIdentifier
        self.applicationName = applicationName
        self.contentIdentifier = contentIdentifier
        self.title = title
        self.artist = artist
        self.album = album
        self.isPlaying = isPlaying
        self.durationMs = durationMs
        self.positionMs = positionMs
        self.sampledAt = sampledAt
        self.controls = controls
        self.artworkKey = artworkKey
        self.artworkData = artworkData
    }

    /// The song, not its state: a new identity is a new generation on the panel.
    /// Title and artist only: players fill in the album and cover a moment
    /// later, and some browsers change the content identifier on every update.
    var identity: String {
        [applicationIdentifier, title, artist].joined(separator: "\u{1f}")
    }

    /// The position at `now` (seconds since 1970): the sample plus the time since, while playing.
    func position(at now: Double) -> Double {
        var position = positionMs
        if isPlaying { position += max(0, now - sampledAt) * 1000 }
        let limit = durationMs > 0 ? min(durationMs, NowPlayingWire.maximumDurationMs) : NowPlayingWire.maximumDurationMs
        return min(max(position, 0), limit)
    }
}

extension NowPlayingTrack: Equatable {
    // The cover is compared by its key; comparing the bytes on every update is wasted work.
    static func == (lhs: NowPlayingTrack, rhs: NowPlayingTrack) -> Bool {
        lhs.applicationIdentifier == rhs.applicationIdentifier && lhs.applicationName == rhs.applicationName &&
            lhs.contentIdentifier == rhs.contentIdentifier && lhs.title == rhs.title &&
            lhs.artist == rhs.artist && lhs.album == rhs.album && lhs.isPlaying == rhs.isPlaying &&
            lhs.durationMs == rhs.durationMs && lhs.positionMs == rhs.positionMs &&
            lhs.sampledAt == rhs.sampledAt && lhs.controls == rhs.controls && lhs.artworkKey == rhs.artworkKey
    }
}

/// The now_playing fields without artworkSHA256 (the artwork transfer decides that one).
struct NowPlayingFields: Equatable {
    var generation: UInt32
    var applicationIdentifier: String
    var applicationName: String
    var contentIdentifier: String
    var title: String
    var artist: String
    var album: String
    var state: String
    var durationMs: Int
    var positionMs: Int
    var playbackRate: Int
    var hasArtwork: Bool
    var controls: [String]?

    var message: [String: Any] {
        var fields: [String: Any] = [
            "generation": generation, "applicationIdentifier": applicationIdentifier,
            "applicationName": applicationName, "contentIdentifier": contentIdentifier,
            "title": title, "artist": artist, "album": album, "state": state,
            "durationMs": durationMs, "positionMs": positionMs, "playbackRate": playbackRate,
            "hasArtwork": hasArtwork,
        ]
        if let controls { fields["controls"] = controls }
        return fields
    }

    /// True when the panel should hear about it: any field changed, or the
    /// position is more than 1.5 s away from where the last message predicts.
    func differs(from last: NowPlayingFields?, elapsedSeconds: Double) -> Bool {
        guard let last else { return true }
        var withoutPosition = self
        withoutPosition.positionMs = last.positionMs
        if withoutPosition != last { return true }
        var expected = Double(last.positionMs) + elapsedSeconds * 1000 * Double(last.playbackRate)
        if last.durationMs > 0 { expected = min(expected, Double(last.durationMs)) }
        return abs(Double(positionMs) - expected) > NowPlayingWire.seekThresholdMs
    }
}

enum NowPlayingWire {
    static let feature = "now_playing_popup"
    static let lyricsFeature = "now_playing_lyrics"
    static let actionPrefix = "spotify."
    static let defaultArtworkSide = 220
    static let minimumArtworkSide = 64
    static let maximumArtworkSide = 480
    static let minimumArtworkBytes = 12
    static let artworkMagic = Data("ARTW".utf8)
    static let artworkTimeoutSeconds = 12.0
    static let resyncSeconds = 15.0
    static let seekThresholdMs = 1500.0
    static let maximumGenerations = 5
    static let textBytes = 256
    static let maximumDurationMs = 86_400_000.0
    static let maximumFeatures = 16

    struct SessionFeatures: Equatable {
        var features: Set<String>
        var artworkSide: Int?
        var popup: Bool { features.contains(NowPlayingWire.feature) }
        var lyrics: Bool { popup && features.contains(NowPlayingWire.lyricsFeature) }
    }

    /// The optional auth.accepted `features` and `artworkSide` (custom firmware only).
    /// Anything malformed counts as absent, which keeps stock firmware on the old behaviour.
    static func sessionFeatures(_ message: [String: Any]) -> SessionFeatures {
        var features = Set<String>()
        if let raw = message["features"] as? [Any], raw.count <= maximumFeatures {
            for item in raw {
                if let value = item as? String, validFeature(value) { features.insert(value) }
            }
        }
        var side: Int?
        if let number = message["artworkSide"] as? NSNumber, !isBoolean(number),
           number.doubleValue.rounded(.towardZero) == number.doubleValue,
           Double(minimumArtworkSide)...Double(maximumArtworkSide) ~= number.doubleValue {
            side = number.intValue
        }
        return SessionFeatures(features: features, artworkSide: side)
    }

    private static func validFeature(_ value: String) -> Bool {
        // [a-z0-9][a-z0-9._-]{0,31}
        let bytes = Array(value.utf8)
        guard (1...32).contains(bytes.count) else { return false }
        for (index, byte) in bytes.enumerated() {
            let alphanumeric = (97...122).contains(byte) || (48...57).contains(byte)
            if index == 0 ? !alphanumeric : !(alphanumeric || byte == 46 || byte == 95 || byte == 45) { return false }
        }
        return true
    }

    static func isBoolean(_ number: NSNumber) -> Bool {
        #if canImport(Darwin)
        return CFGetTypeID(number) == CFBooleanGetTypeID()
        #else
        return false // Linux only type-checks and tests the pure logic
        #endif
    }

    /// Text without splitting a UTF-8 code point.
    static func bound(_ text: String, bytes maximum: Int) -> String {
        var scalars = String.UnicodeScalarView()
        var used = 0
        for scalar in text.unicodeScalars {
            let size = String(scalar).utf8.count
            if used + size > maximum { break }
            scalars.append(scalar)
            used += size
        }
        return String(scalars)
    }

    /// Display text: no control characters, single spaces, cut to `maximumBytes` of UTF-8.
    static func clean(_ text: String, maximumBytes: Int = textBytes) -> String {
        var scalars = String.UnicodeScalarView()
        for scalar in text.unicodeScalars {
            let value = scalar.value
            scalars.append(value <= 0x1F || (0x7F...0x9F).contains(value) ? " " : scalar)
        }
        let words = String(scalars).unicodeScalars.split { $0.properties.isWhitespace }.map(String.init)
        var result = bound(words.joined(separator: " "), bytes: maximumBytes)
        while result.unicodeScalars.last.map({ $0.properties.isWhitespace }) == true {
            result.unicodeScalars.removeLast()
        }
        return result
    }

    /// The controls listed on now_playing, in contract order.
    static func controls(for track: NowPlayingTrack, lyrics: Bool) -> [String] {
        var available = track.controls.subtracting([.like, .queue, .lyrics])
        if track.durationMs <= 0 { available.remove(.seek) }
        if lyrics && lyricsPossible(track) { available.insert(.lyrics) }
        return NowPlayingControl.allCases.filter(available.contains).map(\.rawValue)
    }

    /// LRCLIB needs a title and an artist.
    static func lyricsPossible(_ track: NowPlayingTrack?) -> Bool {
        guard let track else { return false }
        return !clean(track.title).isEmpty && !clean(track.artist).isEmpty
    }

    static func fields(track: NowPlayingTrack?, generation: UInt32, hasArtwork: Bool, lyrics: Bool,
                       now: Double) -> NowPlayingFields {
        guard let track else {
            return NowPlayingFields(
                generation: generation, applicationIdentifier: "", applicationName: "", contentIdentifier: "",
                title: "", artist: "", album: "", state: "unavailable", durationMs: 0, positionMs: 0,
                playbackRate: 0, hasArtwork: false, controls: nil)
        }
        let title = clean(track.title)
        let artist = clean(track.artist)
        var album = clean(track.album)
        if !album.isEmpty, album.lowercased() == artist.lowercased() {
            album = "" // podcasts report the show as both; avoid "Show · Show"
        }
        let duration = min(max(track.durationMs, 0), maximumDurationMs)
        return NowPlayingFields(
            generation: generation,
            applicationIdentifier: bound(track.applicationIdentifier, bytes: textBytes),
            applicationName: clean(track.applicationName),
            contentIdentifier: bound(track.contentIdentifier, bytes: textBytes),
            title: title, artist: artist, album: album,
            state: track.isPlaying ? "playing" : "paused",
            durationMs: Int(duration.rounded()),
            positionMs: Int(track.position(at: now).rounded()),
            playbackRate: track.isPlaying ? 1 : 0,
            hasArtwork: hasArtwork,
            controls: controls(for: track, lyrics: lyrics))
    }

    /// The size of a message as JSONSerialization encodes it for the socket.
    static func encodedSize(type: String, fields: [String: Any], protocolVersion: Int) -> Int {
        var envelope = fields
        envelope["type"] = type
        envelope["protocol"] = protocolVersion
        guard JSONSerialization.isValidJSONObject(envelope),
              let data = try? JSONSerialization.data(withJSONObject: envelope) else { return Int.max }
        return data.count
    }

    /// One binary artwork chunk: "ARTW", big-endian generation and offset, then the JPEG bytes.
    static func artworkFrame(generation: UInt32, offset: Int, chunk: Data) -> Data {
        var frame = artworkMagic
        var generationBytes = generation.bigEndian
        var offsetBytes = UInt32(offset).bigEndian
        withUnsafeBytes(of: &generationBytes) { frame.append(contentsOf: $0) }
        withUnsafeBytes(of: &offsetBytes) { frame.append(contentsOf: $0) }
        frame.append(chunk)
        return frame
    }
}

/// Panel taps: action.invoke ids, the same as the Linux companion's.
enum NowPlayingAction: Equatable {
    case transport(NowPlayingCommand)
    case like(generation: UInt32, liked: Bool)
    case queue(generation: UInt32, index: Int)
    case seek(generation: UInt32, milliseconds: Int)
    case lyrics(generation: UInt32)

    /// spotify.play_pause | next | previous | like.<g> | unlike.<g> | queue.<g>.<i> |
    /// seek.<g>.<ms> | lyrics.<g>; nil for anything else.
    static func parse(_ identifier: String) -> NowPlayingAction? {
        guard identifier.hasPrefix(NowPlayingWire.actionPrefix) else { return nil }
        let parts = identifier.dropFirst(NowPlayingWire.actionPrefix.count)
            .split(separator: ".", omittingEmptySubsequences: false).map(String.init)
        switch (parts.first ?? "", parts.count) {
        case ("play_pause", 1): return .transport(.playPause)
        case ("next", 1): return .transport(.next)
        case ("previous", 1): return .transport(.previous)
        case ("like", 2), ("unlike", 2):
            guard let generation = generationNumber(parts[1]) else { return nil }
            return .like(generation: generation, liked: parts[0] == "like")
        case ("lyrics", 2):
            guard let generation = generationNumber(parts[1]) else { return nil }
            return .lyrics(generation: generation)
        case ("queue", 3):
            // index: 0 or [1-9][0-9]?
            guard let generation = generationNumber(parts[1]),
                  let index = digits(parts[2], maximumLength: 2) else { return nil }
            return .queue(generation: generation, index: index)
        case ("seek", 3):
            // milliseconds: 0 or [1-9][0-9]{0,7}
            guard let generation = generationNumber(parts[1]),
                  let milliseconds = digits(parts[2], maximumLength: 8) else { return nil }
            return .seek(generation: generation, milliseconds: milliseconds)
        default: return nil
        }
    }

    /// [1-9][0-9]{0,9}, at most UInt32.max (larger generations never existed).
    private static func generationNumber(_ text: String) -> UInt32? {
        guard let value = digits(text, maximumLength: 10), value >= 1, value <= Int(UInt32.max) else { return nil }
        return UInt32(value)
    }

    /// Decimal digits without a leading zero (a lone "0" is allowed).
    private static func digits(_ text: String, maximumLength: Int) -> Int? {
        let bytes = Array(text.utf8)
        guard (1...maximumLength).contains(bytes.count), bytes.allSatisfy({ (48...57).contains($0) }),
              bytes.count == 1 || bytes[0] != 48 else { return nil }
        return Int(text)
    }
}

/// Friendly source names for `applicationName`.
enum NowPlayingSourceName {
    static let known: [String: String] = [
        "com.spotify.client": "Spotify",
        "com.apple.Music": "Apple Music",
        "com.apple.iTunes": "Apple Music",
        "com.apple.podcasts": "Podcasts",
        "com.apple.TV": "Apple TV",
        "com.apple.QuickTimePlayerX": "QuickTime Player",
        "com.apple.Safari": "Safari",
        "com.apple.SafariTechnologyPreview": "Safari",
        "com.google.Chrome": "Chrome",
        "com.google.Chrome.beta": "Chrome",
        "com.google.Chrome.canary": "Chrome",
        "org.mozilla.firefox": "Firefox",
        "org.mozilla.firefoxdeveloperedition": "Firefox",
        "com.microsoft.edgemac": "Edge",
        "company.thebrowser.Browser": "Arc",
        "com.brave.Browser": "Brave",
        "com.operasoftware.Opera": "Opera",
        "com.vivaldi.Vivaldi": "Vivaldi",
        "app.zen-browser.zen": "Zen",
        "com.tidal.desktop": "TIDAL",
        "com.amazon.music": "Amazon Music",
        "com.deezer.deezer-desktop": "Deezer",
        "sh.cider.genten.mac": "Cider",
        "com.github.th-ch.youtube-music": "YouTube Music",
        "org.videolan.vlc": "VLC",
        "com.colliderli.iina": "IINA",
    ]

    /// A known app's name, else the app's own name (an installed web app such as
    /// "YouTube Music" or "SoundCloud" keeps its name), else the identifier.
    /// Browser helpers (Safari plays through com.apple.WebKit.GPU) use the parent app.
    static func name(bundleIdentifier: String, parentBundleIdentifier: String? = nil,
                     localizedName: (String) -> String?) -> String {
        for identifier in [parentBundleIdentifier, bundleIdentifier].compactMap({ $0 }) where !identifier.isEmpty {
            if let name = known[identifier] { return name }
        }
        for identifier in [parentBundleIdentifier, bundleIdentifier].compactMap({ $0 }) where !identifier.isEmpty {
            if let name = localizedName(identifier), !name.isEmpty { return name }
        }
        return bundleIdentifier
    }
}

/// The MediaRemote adapter's `stream --micros` output, one JSON object per line:
/// {"type":"data","diff":bool,"payload":{...}}. A diff payload updates the last
/// full one; a key set to null was removed.
struct MediaRemoteAdapterStream {
    private(set) var payload: [String: Any] = [:]

    /// Apply one line. Returns true when the state may have changed.
    mutating func apply(line: Data) -> Bool {
        guard let object = try? JSONSerialization.jsonObject(with: line) as? [String: Any],
              object["type"] as? String == "data",
              let update = object["payload"] as? [String: Any] else { return false }
        if (object["diff"] as? Bool) == true {
            for (key, value) in update {
                if value is NSNull { payload.removeValue(forKey: key) } else { payload[key] = value }
            }
        } else {
            payload = update.filter { !($0.value is NSNull) }
        }
        return true
    }

    /// The MediaRemote commands behind each panel control (MRCommand ids, or their names).
    static func controls(from supported: Any?) -> Set<NowPlayingControl> {
        guard let commands = supported as? [[String: Any]] else {
            return [.playPause, .next, .previous, .seek]
        }
        var result = Set<NowPlayingControl>()
        for command in commands {
            if (command["enabled"] as? Bool) == false { continue }
            let identifier = (command["id"] as? NSNumber)?.intValue ?? -1
            let name = (command["name"] as? String ?? "").lowercased()
            if [0, 1, 2].contains(identifier) || name.contains("playpause") || name == "play" || name == "pause" {
                result.insert(.playPause)
            }
            if identifier == 4 || name.contains("nexttrack") { result.insert(.next) }
            if identifier == 5 || name.contains("previoustrack") { result.insert(.previous) }
            if identifier == 24 || name.contains("playbackposition") { result.insert(.seek) }
        }
        return result
    }

    /// The current track, or nil when no player reports anything.
    /// `receivedAt` (seconds since 1970) stands in for a missing sample time.
    func track(receivedAt: Double, localizedName: (String) -> String?,
               artworkKey: (Data) -> String) -> NowPlayingTrack? {
        let bundle = payload["bundleIdentifier"] as? String ?? ""
        let title = payload["title"] as? String ?? ""
        guard !bundle.isEmpty, !title.isEmpty else { return nil }
        let parent = payload["parentApplicationBundleIdentifier"] as? String
        func number(_ key: String) -> Double? {
            guard let value = payload[key] as? NSNumber, !NowPlayingWire.isBoolean(value) else { return nil }
            let double = value.doubleValue
            return double.isFinite ? double : nil
        }
        let rate = number("playbackRate")
        let playing = (payload["playing"] as? Bool) ?? ((rate ?? 0) > 0)
        let duration = max(0, (number("durationMicros") ?? 0) / 1000)
        let elapsed = max(0, (number("elapsedTimeMicros") ?? 0) / 1000)
        let stamp = (number("timestampEpochMicros") ?? 0) / 1_000_000
        let sampled = stamp > 0 ? stamp : receivedAt
        var artwork: Data?
        if let encoded = payload["artworkData"] as? String, !encoded.isEmpty {
            artwork = Data(base64Encoded: encoded, options: .ignoreUnknownCharacters)
        }
        let content = (payload["contentItemIdentifier"] as? String).flatMap { $0.isEmpty ? nil : $0 }
            ?? (payload["uniqueIdentifier"] as? String)
            ?? ((payload["uniqueIdentifier"] as? NSNumber)?.stringValue ?? "")
        return NowPlayingTrack(
            applicationIdentifier: (parent?.isEmpty == false ? parent! : bundle),
            applicationName: NowPlayingSourceName.name(bundleIdentifier: bundle, parentBundleIdentifier: parent,
                                                       localizedName: localizedName),
            contentIdentifier: content,
            title: title,
            artist: payload["artist"] as? String ?? "",
            album: payload["album"] as? String ?? "",
            isPlaying: playing,
            durationMs: duration,
            positionMs: elapsed,
            sampledAt: sampled,
            controls: Self.controls(from: payload["supportedCommands"]),
            artworkKey: artwork.map(artworkKey),
            artworkData: artwork)
    }
}

/// The AppleScript fallback's output (Apple Music and Spotify), parsed.
enum NowPlayingAppleScript {
    static let spotify = "com.spotify.client"
    static let music = "com.apple.Music"

    enum Reading: Equatable {
        case track(NowPlayingTrack)
        case denied
        case nothing
    }

    /// state, title, artist, album, duration ms, position ms, id, then the
    /// cover (Spotify: its URL; Music: how many artworks), separated by U+001F;
    /// or "error", number.
    static func reading(_ output: String, player: String, now: Double) -> Reading {
        let fields = output.components(separatedBy: "\u{1f}")
        if fields.first == "error" {
            return fields.count > 1 && fields[1] == "-1743" ? .denied : .nothing
        }
        guard fields.count >= 8, !fields[1].isEmpty else { return .nothing }
        let state = fields[0]
        let isSpotify = player == spotify
        var track = NowPlayingTrack(
            applicationIdentifier: player,
            applicationName: isSpotify ? "Spotify" : "Apple Music",
            contentIdentifier: fields[6],
            title: fields[1], artist: fields[2], album: fields[3],
            isPlaying: state == "playing" || state == "fast forwarding" || state == "rewinding",
            durationMs: max(0, Double(fields[4]) ?? 0),
            positionMs: max(0, Double(fields[5]) ?? 0),
            sampledAt: now,
            controls: [.playPause, .next, .previous, .seek])
        if isSpotify {
            track.artworkKey = fields[7].isEmpty ? nil : "url:" + fields[7]
        } else {
            track.artworkKey = (Int(fields[7]) ?? 0) > 0 ? "music:" + track.identity : nil
        }
        return .track(track)
    }

    /// osascript prints data as «data XXXX0123ABCD…» (a four-letter type, then hex).
    static func hexData(fromAppleScriptData text: String) -> Data? {
        guard let start = text.range(of: "«data "),
              let end = text.range(of: "»", range: start.upperBound..<text.endIndex) else { return nil }
        let body = Array(text[start.upperBound..<end.lowerBound].utf8.dropFirst(4))
        guard !body.isEmpty, body.count % 2 == 0 else { return nil }
        var data = Data(capacity: body.count / 2)
        var index = 0
        while index < body.count {
            guard let high = hexValue(body[index]), let low = hexValue(body[index + 1]) else { return nil }
            data.append(high << 4 | low)
            index += 2
        }
        return data
    }

    private static func hexValue(_ byte: UInt8) -> UInt8? {
        switch byte {
        case 48...57: return byte - 48
        case 65...70: return byte - 55
        case 97...102: return byte - 87
        default: return nil
        }
    }
}
