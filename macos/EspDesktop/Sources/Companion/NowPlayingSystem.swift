import AppKit
import CryptoKit
import Foundation
import ImageIO
import UniformTypeIdentifiers

// Music on the panel: where the Mac's "now playing" comes from.
//
// Apple has no public API for reading another app's playback. The system's
// Now Playing data lives in the private MediaRemote framework, which refuses
// third-party apps since macOS 15.4. Sources, in order:
//
// 1. The MediaRemote adapter (github.com/ungive/mediaremote-adapter, BSD-3,
//    bundled by Packaging/build_mediaremote_adapter.sh). Apple's own
//    /usr/bin/perl is still allowed to use MediaRemote; it loads the adapter's
//    small framework and streams every change as JSON. This sees every player
//    that shows up in Control Centre's Now Playing: Apple Music, Spotify,
//    TIDAL, Deezer, VLC, and browser tabs (SoundCloud, YouTube Music, Apple
//    Music on the web, ...) in Safari, Chrome, Edge, Firefox, Arc and Brave.
//    It runs only after the adapter's own `test` command confirms it works.
// 2. AppleScript, when the adapter is missing or stops working: Apple Music
//    and Spotify only (macOS asks once per app for Automation permission).
//    Browser players cannot be read this way.

// MARK: - Album art

enum NowPlayingArtworkEncoder {
    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    /// Centre-crop to a square, scale to `side`, flatten onto black and encode a
    /// baseline JPEG at quality 85, lowering it until it fits `maximumBytes`
    /// (the Linux companion's process_artwork).
    static func jpeg(from data: Data, side: Int, maximumBytes: Int) -> NowPlayingArtwork? {
        guard (NowPlayingWire.minimumArtworkSide...NowPlayingWire.maximumArtworkSide).contains(side),
              !data.isEmpty, data.count <= 16 * 1024 * 1024,
              let source = CGImageSourceCreateWithData(data as CFData, [kCGImageSourceShouldCache: false] as CFDictionary),
              CGImageSourceGetCount(source) > 0,
              let properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
              let width = (properties[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
              let height = (properties[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
              width > 0, height > 0, width <= 8192, height <= 8192, width * height <= 4096 * 4096 else { return nil }
        let thumbnail: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceThumbnailMaxPixelSize: min(2048, max(width, height)),
            kCGImageSourceShouldCacheImmediately: true,
        ]
        guard let image = CGImageSourceCreateThumbnailAtIndex(source, 0, thumbnail as CFDictionary) else { return nil }
        let square = min(image.width, image.height)
        guard square > 0,
              let cropped = image.cropping(to: CGRect(x: (image.width - square) / 2, y: (image.height - square) / 2,
                                                      width: square, height: square)),
              let context = CGContext(data: nil, width: side, height: side, bitsPerComponent: 8, bytesPerRow: 0,
                                      space: CGColorSpaceCreateDeviceRGB(),
                                      bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return nil }
        let rectangle = CGRect(x: 0, y: 0, width: side, height: side)
        context.setFillColor(CGColor(gray: 0, alpha: 1))
        context.fill(rectangle)
        context.interpolationQuality = .high
        context.draw(cropped, in: rectangle)
        guard let scaled = context.makeImage() else { return nil }
        for quality in [0.85, 0.75, 0.65, 0.55, 0.45, 0.35] {
            let output = NSMutableData()
            guard let destination = CGImageDestinationCreateWithData(
                output as CFMutableData, UTType.jpeg.identifier as CFString, 1, nil) else { return nil }
            let options: [CFString: Any] = [
                kCGImageDestinationLossyCompressionQuality: quality,
                kCGImagePropertyJFIFDictionary: [kCGImagePropertyJFIFIsProgressive: false],
            ]
            CGImageDestinationAddImage(destination, scaled, options as CFDictionary)
            guard CGImageDestinationFinalize(destination) else { continue }
            let jpeg = output as Data
            guard jpeg.count >= NowPlayingWire.minimumArtworkBytes, jpeg.count <= maximumBytes else { continue }
            guard jpeg.prefix(2) == Data([0xFF, 0xD8]), jpeg.suffix(2) == Data([0xFF, 0xD9]) else { return nil }
            return NowPlayingArtwork(jpeg: jpeg, sha256: sha256(jpeg))
        }
        return nil
    }
}

/// The last few covers per size, so a republish never re-encodes.
@MainActor
final class NowPlayingArtworkCache {
    private var entries: [(key: String, artwork: NowPlayingArtwork?)] = []

    func artwork(for track: NowPlayingTrack, side: Int, maximumBytes: Int) -> NowPlayingArtwork? {
        guard let data = track.artworkData else { return nil }
        let key = "\(track.artworkKey ?? NowPlayingArtworkEncoder.sha256(data))|\(side)|\(maximumBytes)"
        if let index = entries.firstIndex(where: { $0.key == key }) {
            let entry = entries.remove(at: index)
            entries.append(entry)
            return entry.artwork
        }
        let artwork = NowPlayingArtworkEncoder.jpeg(from: data, side: side, maximumBytes: maximumBytes)
        if artwork == nil { print("[EspDesktop] Music: the cover could not be converted") }
        entries.append((key, artwork))
        if entries.count > 8 { entries.removeFirst(entries.count - 8) }
        return artwork
    }
}

// MARK: - Helper processes

enum NowPlayingProcess {
    /// Run a short command off the main actor. Nil when it could not start or
    /// ran out of time.
    static func run(_ executable: String, _ arguments: [String], timeout: TimeInterval) async -> (status: Int32, output: Data)? {
        await Task.detached(priority: .userInitiated) {
            let process = Process()
            process.executableURL = URL(fileURLWithPath: executable)
            process.arguments = arguments
            let output = Pipe()
            process.standardInput = FileHandle.nullDevice
            process.standardOutput = output
            process.standardError = FileHandle.nullDevice
            do {
                try process.run()
            } catch {
                return nil
            }
            let deadline = DispatchWorkItem {
                if process.isRunning { process.terminate() }
            }
            DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + timeout, execute: deadline)
            let data = output.fileHandleForReading.readDataToEndOfFile()
            process.waitUntilExit()
            deadline.cancel()
            // Killed by the deadline (or a crash): no answer.
            guard process.terminationReason == .exit else { return nil }
            return (process.terminationStatus, data)
        }.value
    }
}

/// Splits a byte stream into lines; fed from a pipe's background handler.
private final class NowPlayingLineSplitter: @unchecked Sendable {
    private let lock = NSLock()
    private var buffer = Data()
    private static let maximumLineBytes = 32 * 1024 * 1024

    func append(_ data: Data) -> [Data] {
        lock.lock()
        defer { lock.unlock() }
        buffer.append(data)
        var lines: [Data] = []
        while let newline = buffer.firstIndex(of: 0x0A) {
            lines.append(buffer.subdata(in: buffer.startIndex..<newline))
            buffer.removeSubrange(buffer.startIndex...newline)
        }
        if buffer.count > Self.maximumLineBytes { buffer.removeAll() }
        return lines
    }
}

// MARK: - Source 1: the MediaRemote adapter

struct MediaRemoteAdapterFiles {
    let script: URL
    let framework: URL
    let testClient: URL?

    /// Inside the app: Resources/MediaRemoteAdapter/mediaremote-adapter.pl,
    /// Frameworks/MediaRemoteAdapter.framework, Helpers/MediaRemoteAdapterTestClient.
    /// For `swift run`: ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR holds all three.
    static func locate(bundle: Bundle = .main,
                       environment: [String: String] = ProcessInfo.processInfo.environment) -> MediaRemoteAdapterFiles? {
        let files = FileManager.default
        var candidates: [MediaRemoteAdapterFiles] = []
        let contents = bundle.bundleURL.appendingPathComponent("Contents", isDirectory: true)
        candidates.append(MediaRemoteAdapterFiles(
            script: contents.appendingPathComponent("Resources/MediaRemoteAdapter/mediaremote-adapter.pl"),
            framework: contents.appendingPathComponent("Frameworks/MediaRemoteAdapter.framework", isDirectory: true),
            testClient: contents.appendingPathComponent("Helpers/MediaRemoteAdapterTestClient")))
        if let directory = environment["ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR"], directory.hasPrefix("/") {
            let root = URL(fileURLWithPath: directory, isDirectory: true)
            candidates.append(MediaRemoteAdapterFiles(
                script: root.appendingPathComponent("mediaremote-adapter.pl"),
                framework: root.appendingPathComponent("MediaRemoteAdapter.framework", isDirectory: true),
                testClient: root.appendingPathComponent("MediaRemoteAdapterTestClient")))
        }
        for candidate in candidates where files.isReadableFile(atPath: candidate.script.path) &&
            files.fileExists(atPath: candidate.framework.appendingPathComponent("MediaRemoteAdapter").path) {
            let client = candidate.testClient.flatMap { files.isExecutableFile(atPath: $0.path) ? $0 : nil }
            return MediaRemoteAdapterFiles(script: candidate.script, framework: candidate.framework, testClient: client)
        }
        return nil
    }

    func arguments(_ command: [String]) -> [String] {
        [script.path, framework.path] + (testClient.map { [$0.path] } ?? []) + command
    }
}

@MainActor
final class MediaRemoteAdapterSource {
    static let perl = "/usr/bin/perl"

    var onTrack: ((NowPlayingTrack?) -> Void)?
    /// The stream ended: true when it ran long enough to be worth restarting.
    var onExit: ((Bool) -> Void)?

    private let files: MediaRemoteAdapterFiles
    private var process: Process?
    private var stream = MediaRemoteAdapterStream()
    private var startedAt = Date.distantPast
    private var lastArtwork: (data: Data, key: String)?

    init(files: MediaRemoteAdapterFiles) {
        self.files = files
    }

    /// The adapter's own check that /usr/bin/perl may still use MediaRemote.
    /// When nothing plays it briefly shows a silent test entry in Now Playing.
    static func works(_ files: MediaRemoteAdapterFiles) async -> Bool {
        guard files.testClient != nil else {
            // Without the test client, trust a one-off read that does not fail.
            return await NowPlayingProcess.run(perl, files.arguments(["get", "--no-artwork"]), timeout: 10)?.status == 0
        }
        return await NowPlayingProcess.run(perl, files.arguments(["test"]), timeout: 20)?.status == 0
    }

    func start() {
        stop()
        stream = MediaRemoteAdapterStream()
        let process = Process()
        process.executableURL = URL(fileURLWithPath: Self.perl)
        process.arguments = files.arguments(["stream", "--micros", "--debounce=100"])
        let output = Pipe()
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        let splitter = NowPlayingLineSplitter()
        output.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            if data.isEmpty {
                handle.readabilityHandler = nil
                return
            }
            let lines = splitter.append(data)
            guard !lines.isEmpty else { return }
            DispatchQueue.main.async { [weak self] in
                MainActor.assumeIsolated { self?.receive(lines) }
            }
        }
        process.terminationHandler = { [weak self] ended in
            let identifier = ObjectIdentifier(ended)
            DispatchQueue.main.async { [weak self] in
                MainActor.assumeIsolated { self?.processEnded(identifier) }
            }
        }
        do {
            try process.run()
        } catch {
            output.fileHandleForReading.readabilityHandler = nil
            print("[EspDesktop] Music: the MediaRemote adapter could not start: \(error.localizedDescription)")
            onExit?(false)
            return
        }
        self.process = process
        startedAt = Date()
    }

    func stop() {
        guard let process else { return }
        self.process = nil
        if let output = process.standardOutput as? Pipe { output.fileHandleForReading.readabilityHandler = nil }
        if process.isRunning { process.terminate() }
    }

    private func receive(_ lines: [Data]) {
        guard process != nil else { return }
        var changed = false
        for line in lines where !line.isEmpty { changed = stream.apply(line: line) || changed }
        guard changed else { return }
        let track = stream.track(
            receivedAt: Date().timeIntervalSince1970,
            localizedName: Self.applicationName,
            artworkKey: { [weak self] data in
                // Hash each new cover once.
                if let last = self?.lastArtwork, last.data == data { return last.key }
                let key = NowPlayingArtworkEncoder.sha256(data)
                self?.lastArtwork = (data, key)
                return key
            })
        onTrack?(track)
    }

    private func processEnded(_ identifier: ObjectIdentifier) {
        guard let process, ObjectIdentifier(process) == identifier else { return }
        self.process = nil
        let ranLong = Date().timeIntervalSince(startedAt) > 60
        print("[EspDesktop] Music: the MediaRemote adapter stopped (status \(process.terminationStatus))")
        onExit?(ranLong)
    }

    func perform(_ command: NowPlayingCommand) async -> Bool {
        let arguments: [String]
        switch command {
        case .playPause: arguments = ["send", "2"]      // kMRTogglePlayPause
        case .next: arguments = ["send", "4"]           // kMRNextTrack
        case .previous: arguments = ["send", "5"]       // kMRPreviousTrack
        case .seek(let milliseconds): arguments = ["seek", String(milliseconds * 1000)] // microseconds
        }
        return await NowPlayingProcess.run(Self.perl, files.arguments(arguments), timeout: 5)?.status == 0
    }

    static func applicationName(_ bundleIdentifier: String) -> String? {
        if let running = NSRunningApplication.runningApplications(withBundleIdentifier: bundleIdentifier).first,
           let name = running.localizedName, !name.isEmpty {
            return name
        }
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundleIdentifier) else { return nil }
        return FileManager.default.displayName(atPath: url.path).replacingOccurrences(of: ".app", with: "")
    }
}

// MARK: - Source 2: AppleScript (Apple Music and Spotify)

@MainActor
final class AppleScriptNowPlayingSource {
    static let spotify = NowPlayingAppleScript.spotify
    static let music = NowPlayingAppleScript.music

    var onTrack: ((NowPlayingTrack?) -> Void)?
    var onStatus: ((String) -> Void)?

    private var loop: Task<Void, Never>?
    private var lastPlayer: String?
    private var artwork: (identity: String, data: Data?)?
    private var artworkTask: Task<Void, Never>?
    private var artworkLoading: String?
    private var asked: Set<String> = []
    private var showingDenied = false
    static let sharingStatus = "Sharing Apple Music and Spotify (browser players need macOS Now Playing access)"
    private var current: NowPlayingTrack?

    func start() {
        guard loop == nil else { return }
        loop = Task { @MainActor [weak self] in
            while !Task.isCancelled {
                await self?.poll()
                try? await Task.sleep(nanoseconds: 2_000_000_000)
            }
        }
    }

    func stop() {
        loop?.cancel()
        loop = nil
        artworkTask?.cancel()
        artworkTask = nil
        artworkLoading = nil
        current = nil
    }

    private func poll() async {
        let running = Set(NSWorkspace.shared.runningApplications.compactMap(\.bundleIdentifier))
        var found: [NowPlayingTrack] = []
        var denied: [String] = []
        for player in [Self.spotify, Self.music] where running.contains(player) {
            switch await read(player) {
            case .track(let track): found.append(track)
            case .denied: denied.append(player == Self.spotify ? "Spotify" : "Music")
            case .nothing: break
            }
        }
        guard loop != nil else { return }
        if !denied.isEmpty {
            onStatus?("Allow EspDesktop to control \(denied.joined(separator: " and ")) in System Settings → "
                      + "Privacy & Security → Automation.")
            showingDenied = true
        } else if showingDenied {
            showingDenied = false
            onStatus?(Self.sharingStatus)
        }
        // A playing player wins (the last one shown if both play); else keep the last one while paused.
        let playing = found.filter(\.isPlaying)
        var chosen = playing.first { $0.applicationIdentifier == lastPlayer } ?? playing.first
        if chosen == nil { chosen = found.first { $0.applicationIdentifier == lastPlayer } ?? found.first }
        guard var track = chosen else {
            if current != nil { current = nil; onTrack?(nil) }
            lastPlayer = nil
            return
        }
        lastPlayer = track.applicationIdentifier
        if let artwork, artwork.identity == track.identity {
            track.artworkData = artwork.data
            track.artworkKey = artwork.data.map { NowPlayingArtworkEncoder.sha256($0) }
        } else {
            loadArtwork(for: track)
        }
        current = track
        onTrack?(track)
    }

    private static let spotifyScript = """
    on run argv
    \tset sep to character id 31
    \ttry
    \t\tif application id "com.spotify.client" is not running then return ""
    \t\ttell application id "com.spotify.client"
    \t\t\tset playerState to player state as string
    \t\t\tif playerState is "stopped" then return "stopped"
    \t\t\tset t to current track
    \t\t\tset out to playerState & sep & (name of t as string) & sep & (artist of t as string)
    \t\t\tset out to out & sep & (album of t as string) & sep & ((duration of t) as string)
    \t\t\tset out to out & sep & ((((player position) * 1000) div 1) as string)
    \t\t\tset out to out & sep & (id of t as string) & sep & (artwork url of t as string)
    \t\t\treturn out
    \t\tend tell
    \ton error errorMessage number errorNumber
    \t\treturn "error" & sep & (errorNumber as string)
    \tend try
    end run
    """

    private static let musicScript = """
    on run argv
    \tset sep to character id 31
    \ttry
    \t\tif application id "com.apple.Music" is not running then return ""
    \t\ttell application id "com.apple.Music"
    \t\t\tset playerState to player state as string
    \t\t\tif playerState is "stopped" then return "stopped"
    \t\t\tset t to current track
    \t\t\tset out to playerState & sep & (name of t as string)
    \t\t\tset a to ""
    \t\t\ttry
    \t\t\t\tset a to artist of t as string
    \t\t\tend try
    \t\t\tset b to ""
    \t\t\ttry
    \t\t\t\tset b to album of t as string
    \t\t\tend try
    \t\t\tset d to 0
    \t\t\ttry
    \t\t\t\tset d to ((duration of t) * 1000) div 1
    \t\t\tend try
    \t\t\tset p to 0
    \t\t\ttry
    \t\t\t\tset p to ((player position) * 1000) div 1
    \t\t\tend try
    \t\t\tset i to ""
    \t\t\ttry
    \t\t\t\tset i to persistent ID of t as string
    \t\t\tend try
    \t\t\tset n to 0
    \t\t\ttry
    \t\t\t\tset n to count of artworks of t
    \t\t\tend try
    \t\t\treturn out & sep & a & sep & b & sep & (d as string) & sep & (p as string) & sep & i & sep & (n as string)
    \t\tend tell
    \ton error errorMessage number errorNumber
    \t\treturn "error" & sep & (errorNumber as string)
    \tend try
    end run
    """

    private func read(_ player: String) async -> NowPlayingAppleScript.Reading {
        // The first request may wait for the Automation prompt.
        let first = asked.insert(player).inserted
        let script = player == Self.spotify ? Self.spotifyScript : Self.musicScript
        guard let output = await CompanionAppleScript.run(script, timeout: first ? 60 : 3) else { return .nothing }
        return NowPlayingAppleScript.reading(output, player: player, now: Date().timeIntervalSince1970)
    }

    private func loadArtwork(for track: NowPlayingTrack) {
        guard let key = track.artworkKey else {
            artwork = (track.identity, nil)
            return
        }
        let identity = track.identity
        guard artworkLoading != identity else { return }
        artworkLoading = identity
        artworkTask?.cancel()
        artworkTask = Task { @MainActor [weak self] in
            let data: Data?
            if key.hasPrefix("url:") {
                data = await Self.download(String(key.dropFirst(4)))
            } else {
                data = await Self.musicArtwork()
            }
            guard let self, !Task.isCancelled else { return }
            self.artworkLoading = nil
            self.artwork = (identity, data)
            if var current = self.current, current.identity == identity, let data {
                current.artworkData = data
                current.artworkKey = NowPlayingArtworkEncoder.sha256(data)
                self.current = current
                self.onTrack?(current)
            }
        }
    }

    /// Spotify covers: https://i.scdn.co only, at most 2 MB, 5 s.
    private static func download(_ address: String) async -> Data? {
        guard let url = URL(string: address), url.scheme == "https", url.host == "i.scdn.co",
              url.user == nil, url.password == nil, url.port == nil || url.port == 443 else { return nil }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 5)
        request.setValue("image/jpeg,image/png,image/webp;q=0.9", forHTTPHeaderField: "Accept")
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpCookieStorage = nil
        let session = URLSession(configuration: configuration)
        defer { session.finishTasksAndInvalidate() }
        guard let result = try? await session.data(for: request),
              let http = result.1 as? HTTPURLResponse, http.statusCode == 200,
              http.url?.host == "i.scdn.co", result.0.count <= 2 * 1024 * 1024 else { return nil }
        return result.0
    }

    /// Apple Music covers: the raw image data of the current track's first artwork.
    private static func musicArtwork() async -> Data? {
        let script = """
        tell application id "com.apple.Music"
        \ttry
        \t\treturn raw data of artwork 1 of current track
        \tend try
        end tell
        return ""
        """
        guard let output = await CompanionAppleScript.run(script, timeout: 5) else { return nil }
        return NowPlayingAppleScript.hexData(fromAppleScriptData: output)
    }

    func perform(_ command: NowPlayingCommand, player: String) async -> Bool {
        guard player == Self.spotify || player == Self.music else { return false }
        let verb: String
        var arguments: [String] = []
        switch command {
        case .playPause: verb = "playpause"
        case .next: verb = "next track"
        case .previous: verb = "previous track"
        case .seek(let milliseconds):
            verb = "set player position to ((item 1 of argv) as integer) / 1000"
            arguments = [String(milliseconds)]
        }
        let script = """
        on run argv
        \ttell application id "\(player)" to \(verb)
        \treturn "ok"
        end run
        """
        let done = await CompanionAppleScript.run(script, arguments: arguments, timeout: 3) == "ok"
        if done {
            // Show the result on the panel without waiting for the next poll.
            try? await Task.sleep(nanoseconds: 250_000_000)
            await poll()
        }
        return done
    }
}

// MARK: - Lyrics from LRCLIB

@MainActor
final class LRCLIBClient {
    private var cache: [(identity: String, lyrics: NowPlayingLyrics.Prepared)] = []
    private var pending: [String: Task<NowPlayingLyrics.Prepared?, Never>] = [:]
    private var pausedUntil = Date.distantPast
    private let session: URLSession

    init() {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpCookieStorage = nil
        configuration.httpShouldSetCookies = false
        configuration.timeoutIntervalForRequest = 6
        configuration.timeoutIntervalForResource = 6
        session = URLSession(configuration: configuration)
    }

    /// No personal data: the app's name, version and project page only.
    static var userAgent: String {
        let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev"
        return "EspDesktop-macOS-Companion/\(version) (https://github.com/jtenniswood/espdesktop)"
    }

    /// Lyrics for a song: cached for the last 20 songs, one request per song,
    /// paused after a 429. Failures read as "none" and are not cached.
    func lyrics(for track: NowPlayingTrack) async -> NowPlayingLyrics.Prepared {
        let identity = track.identity
        if let index = cache.firstIndex(where: { $0.identity == identity }) {
            let entry = cache.remove(at: index)
            cache.append(entry)
            return entry.lyrics
        }
        if let running = pending[identity] { return await running.value ?? .none }
        guard Date() >= pausedUntil,
              let url = LRCLIB.requestURL(title: track.title, artist: track.artist, album: track.album,
                                          durationMs: track.durationMs) else { return .none }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 6)
        request.setValue(Self.userAgent, forHTTPHeaderField: "User-Agent")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        let session = self.session
        let job = Task<NowPlayingLyrics.Prepared?, Never> { @MainActor [weak self] in
            let outcome: LRCLIB.Outcome
            if let result = try? await session.data(for: request), let http = result.1 as? HTTPURLResponse {
                outcome = LRCLIB.outcome(status: http.statusCode, body: result.0,
                                         retryAfter: http.value(forHTTPHeaderField: "Retry-After"))
            } else {
                outcome = .failed(retryAfterSeconds: nil)
            }
            switch outcome {
            case .found(let prepared):
                self?.remember(identity, prepared)
                return prepared
            case .none:
                self?.remember(identity, .none)
                return NowPlayingLyrics.Prepared.none
            case .failed(let retryAfter):
                if let retryAfter { self?.pausedUntil = Date().addingTimeInterval(retryAfter) }
                print("[EspDesktop] Music lyrics: LRCLIB did not answer")
                return nil
            }
        }
        pending[identity] = job
        let result = await job.value
        pending[identity] = nil
        return result ?? .none
    }

    private func remember(_ identity: String, _ lyrics: NowPlayingLyrics.Prepared) {
        cache.removeAll { $0.identity == identity }
        cache.append((identity, lyrics))
        if cache.count > 20 { cache.removeFirst(cache.count - 20) }
    }
}

// MARK: - The monitor

/// Follows the Mac's current player for every display that shows Music.
@MainActor
final class NowPlayingMonitor {
    enum Source: Equatable {
        case none
        case mediaRemote
        case appleScript
    }

    var onChange: ((NowPlayingTrack?) -> Void)?
    var onStatus: ((String) -> Void)?
    private(set) var track: NowPlayingTrack?
    private(set) var source = Source.none
    private(set) var running = false
    private var adapterWorks: Bool?
    private var adapterRestarts = 0
    private var adapter: MediaRemoteAdapterSource?
    private var appleScript: AppleScriptNowPlayingSource?
    private var startTask: Task<Void, Never>?
    private let artworkCache = NowPlayingArtworkCache()
    private let lyricsClient = LRCLIBClient()
    private let locateAdapter: () -> MediaRemoteAdapterFiles?

    init(locateAdapter: @escaping () -> MediaRemoteAdapterFiles? = { MediaRemoteAdapterFiles.locate() }) {
        self.locateAdapter = locateAdapter
    }

    func start() {
        guard !running else { return }
        running = true
        guard adapterWorks != false, let files = locateAdapter() else {
            startAppleScript(reason: adapterWorks == false
                ? "macOS refused the MediaRemote adapter"
                : "the MediaRemote adapter is not part of this build")
            return
        }
        if adapterWorks == true {
            startAdapter(files)
            return
        }
        status("Checking macOS Now Playing access…")
        startTask = Task { @MainActor [weak self] in
            let works = await MediaRemoteAdapterSource.works(files)
            guard let self, self.running, !Task.isCancelled else { return }
            self.adapterWorks = works
            if works {
                self.startAdapter(files)
            } else {
                self.startAppleScript(reason: "macOS refused the MediaRemote adapter")
            }
        }
    }

    func stop() {
        running = false
        startTask?.cancel()
        startTask = nil
        adapter?.stop()
        adapter = nil
        appleScript?.stop()
        appleScript = nil
        source = .none
        track = nil
        status("Waiting for a display that shows Music")
    }

    private func startAdapter(_ files: MediaRemoteAdapterFiles) {
        let adapter = MediaRemoteAdapterSource(files: files)
        adapter.onTrack = { [weak self] track in self?.receive(track) }
        adapter.onExit = { [weak self] ranLong in self?.adapterEnded(ranLong: ranLong) }
        self.adapter = adapter
        source = .mediaRemote
        status("Sharing what's playing in any app or browser (macOS Now Playing)")
        adapter.start()
    }

    private func adapterEnded(ranLong: Bool) {
        guard running, source == .mediaRemote else { return }
        adapter = nil
        if ranLong && adapterRestarts < 5, let files = locateAdapter() {
            adapterRestarts += 1
            startAdapter(files)
            return
        }
        adapterWorks = false
        startAppleScript(reason: "the MediaRemote adapter stopped working")
    }

    private func startAppleScript(reason: String) {
        print("[EspDesktop] Music: using AppleScript for Apple Music and Spotify (\(reason))")
        let source = AppleScriptNowPlayingSource()
        source.onTrack = { [weak self] track in self?.receive(track) }
        source.onStatus = { [weak self] message in self?.status(message) }
        appleScript = source
        self.source = .appleScript
        status(AppleScriptNowPlayingSource.sharingStatus)
        source.start()
    }

    private func receive(_ track: NowPlayingTrack?) {
        guard running, track != self.track else { return }
        self.track = track
        onChange?(track)
    }

    private func status(_ message: String) {
        onStatus?(message)
    }

    func perform(_ command: NowPlayingCommand) async -> Bool {
        switch source {
        case .mediaRemote: return await adapter?.perform(command) ?? false
        case .appleScript:
            guard let player = track?.applicationIdentifier else { return false }
            return await appleScript?.perform(command, player: player) ?? false
        case .none: return false
        }
    }

    func artwork(for track: NowPlayingTrack, side: Int, maximumBytes: Int) -> NowPlayingArtwork? {
        artworkCache.artwork(for: track, side: side, maximumBytes: maximumBytes)
    }

    func lyrics(for track: NowPlayingTrack) async -> NowPlayingLyrics.Prepared {
        await lyricsClient.lyrics(for: track)
    }
}
