import Foundation
import XCTest
@testable import Companion

// Pure Music (now playing) logic: messages, generations, artwork transfer,
// panel actions, lyrics and the MediaRemote adapter stream. Foundation only.

@MainActor
private final class ManualTimer: NowPlayingTimer {
    let seconds: Double
    let action: @MainActor () -> Void
    var cancelled = false
    init(seconds: Double, action: @escaping @MainActor () -> Void) {
        self.seconds = seconds
        self.action = action
    }
    func cancel() { cancelled = true }
    func fire() { if !cancelled { cancelled = true; action() } }
}

@MainActor
private final class Panel {
    var messages: [(type: String, fields: [String: Any])] = []
    var binary: [Data] = []
    var timers: [ManualTimer] = []
    var now = 1_000.0
    var iconsPending = false
    var slotFreedCount = 0
    var performed: [NowPlayingCommand] = []
    var performResult = true
    var lyricsAnswer = NowPlayingLyrics.Prepared.none
    var artworkFor: (NowPlayingTrack) -> NowPlayingArtwork? = { track in
        track.artworkData.map { NowPlayingArtwork(jpeg: $0, sha256: String(repeating: "a", count: 63) + "\($0.count % 10)") }
    }

    lazy var publisher = NowPlayingPublisher(environment: environment)

    var environment: NowPlayingEnvironment {
        var environment = NowPlayingEnvironment(
            sendMessage: { [unowned self] type, fields in messages.append((type, fields)); return true },
            sendBinary: { [unowned self] frame in binary.append(frame); return true },
            artwork: { [unowned self] track, _, _ in artworkFor(track) },
            perform: { [unowned self] command in performed.append(command); return performResult },
            lyrics: { [unowned self] _ in lyricsAnswer })
        environment.iconsPending = { [unowned self] in iconsPending }
        environment.slotFreed = { [unowned self] in slotFreedCount += 1 }
        environment.now = { [unowned self] in now }
        environment.schedule = { [unowned self] seconds, action in
            let timer = ManualTimer(seconds: seconds, action: action)
            timers.append(timer)
            return timer
        }
        environment.log = { _ in }
        environment.artworkChunkBytes = 4
        return environment
    }

    func types() -> [String] { messages.map(\.type) }
    func last(_ type: String) -> [String: Any]? { messages.last(where: { $0.type == type })?.fields }
    func clear() { messages.removeAll(); binary.removeAll() }
}

private func song(_ title: String = "Song", app: String = "com.spotify.client", playing: Bool = true,
                  artwork: Data? = nil, position: Double = 0, sampledAt: Double = 1_000,
                  duration: Double = 200_000) -> NowPlayingTrack {
    NowPlayingTrack(applicationIdentifier: app, applicationName: "Spotify", contentIdentifier: "id:" + title,
                    title: title, artist: "Artist", album: "Album", isPlaying: playing,
                    durationMs: duration, positionMs: position, sampledAt: sampledAt,
                    artworkKey: artwork.map { "key\($0.count)" }, artworkData: artwork)
}

private let popup = NowPlayingWire.SessionFeatures(features: ["now_playing_popup", "now_playing_lyrics"],
                                                    artworkSide: 120)

final class NowPlayingWireTests: XCTestCase {
    func testParsesPanelActions() {
        XCTAssertEqual(NowPlayingAction.parse("spotify.play_pause"), .transport(.playPause))
        XCTAssertEqual(NowPlayingAction.parse("spotify.next"), .transport(.next))
        XCTAssertEqual(NowPlayingAction.parse("spotify.previous"), .transport(.previous))
        XCTAssertEqual(NowPlayingAction.parse("spotify.seek.7.65000"), .seek(generation: 7, milliseconds: 65000))
        XCTAssertEqual(NowPlayingAction.parse("spotify.seek.7.0"), .seek(generation: 7, milliseconds: 0))
        XCTAssertEqual(NowPlayingAction.parse("spotify.lyrics.12"), .lyrics(generation: 12))
        XCTAssertEqual(NowPlayingAction.parse("spotify.like.3"), .like(generation: 3, liked: true))
        XCTAssertEqual(NowPlayingAction.parse("spotify.unlike.3"), .like(generation: 3, liked: false))
        XCTAssertEqual(NowPlayingAction.parse("spotify.queue.3.9"), .queue(generation: 3, index: 9))
        for invalid in ["spotify.seek.0.10", "spotify.seek.07.10", "spotify.seek.7.010", "spotify.seek.7.123456789",
                        "spotify.lyrics.4294967296", "spotify.queue.3.100", "spotify.next.1", "spotify.stop",
                        "media.next", "spotify.like", "spotify.seek.7.-1", "spotify.seek.7"] {
            XCTAssertNil(NowPlayingAction.parse(invalid), invalid)
        }
    }

    func testReadsSessionFeaturesAndIgnoresMalformedValues() {
        var features = NowPlayingWire.sessionFeatures([
            "features": ["now_playing_popup", "now_playing_lyrics", "BAD", "", 5], "artworkSide": 240,
        ])
        XCTAssertEqual(features.features, ["now_playing_popup", "now_playing_lyrics"])
        XCTAssertEqual(features.artworkSide, 240)
        XCTAssertTrue(features.popup)
        XCTAssertTrue(features.lyrics)
        features = NowPlayingWire.sessionFeatures(["features": ["now_playing_lyrics"], "artworkSide": 9999])
        XCTAssertFalse(features.popup)
        XCTAssertFalse(features.lyrics)
        XCTAssertNil(features.artworkSide)
        XCTAssertEqual(NowPlayingWire.sessionFeatures(["capabilityVersion": 24]).features, [])
        let tooMany = (0..<17).map { "f\($0)" }
        XCTAssertEqual(NowPlayingWire.sessionFeatures(["features": tooMany]).features, [])
    }

    func testCleansDisplayText() {
        XCTAssertEqual(NowPlayingWire.clean("  A\u{0}B\n\tC   D  "), "A B C D")
        XCTAssertEqual(NowPlayingWire.clean(String(repeating: "é", count: 200)).utf8.count, 256)
        XCTAssertEqual(NowPlayingWire.bound("aé", bytes: 2), "a")
        XCTAssertEqual(NowPlayingWire.clean("x" + String(repeating: " ", count: 300) + "y"), "x y")
    }

    func testBuildsFieldsLikeTheLinuxCompanion() {
        let unavailable = NowPlayingWire.fields(track: nil, generation: 3, hasArtwork: true, lyrics: true, now: 0)
        XCTAssertEqual(unavailable.state, "unavailable")
        XCTAssertFalse(unavailable.hasArtwork)
        XCTAssertNil(unavailable.message["controls"])

        var track = song(position: 10_000, sampledAt: 1_000)
        track.album = "artist"
        let playing = NowPlayingWire.fields(track: track, generation: 4, hasArtwork: true, lyrics: true, now: 1_002)
        XCTAssertEqual(playing.state, "playing")
        XCTAssertEqual(playing.positionMs, 12_000)
        XCTAssertEqual(playing.playbackRate, 1)
        XCTAssertEqual(playing.album, "") // same as the artist
        XCTAssertEqual(playing.controls, ["play_pause", "next", "previous", "seek", "lyrics"])
        XCTAssertEqual(playing.message["applicationName"] as? String, "Spotify")

        track.isPlaying = false
        track.durationMs = 0
        track.controls = [.playPause, .seek, .like]
        let paused = NowPlayingWire.fields(track: track, generation: 4, hasArtwork: false, lyrics: false, now: 1_100)
        XCTAssertEqual(paused.positionMs, 10_000)
        XCTAssertEqual(paused.playbackRate, 0)
        XCTAssertEqual(paused.controls, ["play_pause"])
    }

    func testPositionDriftDecidesWhetherToResend() {
        let track = song(position: 0, sampledAt: 1_000)
        let first = NowPlayingWire.fields(track: track, generation: 1, hasArtwork: false, lyrics: false, now: 1_000)
        let later = NowPlayingWire.fields(track: track, generation: 1, hasArtwork: false, lyrics: false, now: 1_010)
        XCTAssertTrue(first.differs(from: nil, elapsedSeconds: 0))
        XCTAssertFalse(later.differs(from: first, elapsedSeconds: 10))
        var seeked = later
        seeked.positionMs += 2_000
        XCTAssertTrue(seeked.differs(from: first, elapsedSeconds: 10))
        var renamed = first
        renamed.title = "Other"
        XCTAssertTrue(renamed.differs(from: first, elapsedSeconds: 0))
    }

    func testArtworkFrameHeader() {
        let frame = NowPlayingWire.artworkFrame(generation: 0x01020304, offset: 0x0A0B, chunk: Data([9, 8]))
        XCTAssertEqual(Array(frame), [65, 82, 84, 87, 1, 2, 3, 4, 0, 0, 0x0A, 0x0B, 9, 8])
    }

    func testNamesSources() {
        let none: (String) -> String? = { _ in nil }
        XCTAssertEqual(NowPlayingSourceName.name(bundleIdentifier: "com.apple.Music", localizedName: none), "Apple Music")
        XCTAssertEqual(NowPlayingSourceName.name(bundleIdentifier: "com.apple.WebKit.GPU",
                                                 parentBundleIdentifier: "com.apple.Safari", localizedName: none),
                       "Safari")
        XCTAssertEqual(NowPlayingSourceName.name(bundleIdentifier: "com.google.Chrome.app.abc",
                                                 localizedName: { _ in "YouTube Music" }), "YouTube Music")
        XCTAssertEqual(NowPlayingSourceName.name(bundleIdentifier: "x.y", localizedName: none), "x.y")
    }
}

final class NowPlayingAppleScriptTests: XCTestCase {
    func testReadsSpotifyAndMusicOutput() throws {
        let spotify = ["playing", "Song", "Band", "LP", "215000", "61234", "spotify:track:1",
                       "https://i.scdn.co/image/ab"].joined(separator: "\u{1f}")
        guard case .track(let track) = NowPlayingAppleScript.reading(spotify, player: "com.spotify.client", now: 50) else {
            return XCTFail("expected a track")
        }
        XCTAssertTrue(track.isPlaying)
        XCTAssertEqual(track.applicationName, "Spotify")
        XCTAssertEqual(track.durationMs, 215_000)
        XCTAssertEqual(track.positionMs, 61_234)
        XCTAssertEqual(track.sampledAt, 50)
        XCTAssertEqual(track.artworkKey, "url:https://i.scdn.co/image/ab")

        let music = ["paused", "Song", "", "", "0", "0", "ABC", "0"].joined(separator: "\u{1f}")
        guard case .track(let paused) = NowPlayingAppleScript.reading(music, player: "com.apple.Music", now: 0) else {
            return XCTFail("expected a track")
        }
        XCTAssertFalse(paused.isPlaying)
        XCTAssertEqual(paused.applicationName, "Apple Music")
        XCTAssertNil(paused.artworkKey)

        XCTAssertEqual(NowPlayingAppleScript.reading("error\u{1f}-1743", player: "com.apple.Music", now: 0), .denied)
        XCTAssertEqual(NowPlayingAppleScript.reading("stopped", player: "com.apple.Music", now: 0), .nothing)
        XCTAssertEqual(NowPlayingAppleScript.reading("", player: "com.apple.Music", now: 0), .nothing)
    }

    func testDecodesAppleScriptData() {
        XCTAssertEqual(NowPlayingAppleScript.hexData(fromAppleScriptData: "«data tdtaFFD8ff00»"), Data([0xFF, 0xD8, 0xFF, 0]))
        XCTAssertNil(NowPlayingAppleScript.hexData(fromAppleScriptData: "«data tdtaFFD»"))
        XCTAssertNil(NowPlayingAppleScript.hexData(fromAppleScriptData: ""))
    }
}

final class MediaRemoteAdapterStreamTests: XCTestCase {
    private func line(_ object: [String: Any]) -> Data {
        try! JSONSerialization.data(withJSONObject: object)
    }

    func testMergesDiffsAndBuildsTrack() throws {
        var stream = MediaRemoteAdapterStream()
        XCTAssertTrue(stream.apply(line: line(["type": "data", "diff": false, "payload": [
            "bundleIdentifier": "com.apple.WebKit.GPU", "parentApplicationBundleIdentifier": "com.apple.Safari",
            "title": "Track", "artist": "Band", "album": "LP", "playing": true,
            "durationMicros": 180_000_000, "elapsedTimeMicros": 30_000_000, "timestampEpochMicros": 1_000_000_000,
            "artworkData": Data([1, 2, 3]).base64EncodedString(),
            "supportedCommands": [["id": 2, "enabled": true], ["id": 4, "enabled": true],
                                  ["id": 5, "enabled": false], ["id": 24, "name": "SeekToPlaybackPosition"]],
        ] as [String: Any]])))
        var track = try XCTUnwrap(stream.track(receivedAt: 5, localizedName: { _ in nil }, artworkKey: { "\($0.count)" }))
        XCTAssertEqual(track.applicationIdentifier, "com.apple.Safari")
        XCTAssertEqual(track.applicationName, "Safari")
        XCTAssertEqual(track.durationMs, 180_000)
        XCTAssertEqual(track.positionMs, 30_000)
        XCTAssertEqual(track.sampledAt, 1_000)
        XCTAssertEqual(track.controls, [.playPause, .next, .seek])
        XCTAssertEqual(track.artworkData, Data([1, 2, 3]))
        XCTAssertEqual(track.artworkKey, "3")

        XCTAssertTrue(stream.apply(line: line(["type": "data", "diff": true,
                                               "payload": ["playing": false, "artworkData": NSNull()]])))
        track = try XCTUnwrap(stream.track(receivedAt: 5, localizedName: { _ in nil }, artworkKey: { "\($0.count)" }))
        XCTAssertFalse(track.isPlaying)
        XCTAssertNil(track.artworkData)
        XCTAssertEqual(track.title, "Track")

        XCTAssertTrue(stream.apply(line: line(["type": "data", "diff": false, "payload": [String: Any]()])))
        XCTAssertNil(stream.track(receivedAt: 5, localizedName: { _ in nil }, artworkKey: { _ in "" }))
        XCTAssertFalse(stream.apply(line: Data("not json".utf8)))
    }

    func testMissingCommandListAssumesTheCommonControls() {
        XCTAssertEqual(MediaRemoteAdapterStream.controls(from: nil), [.playPause, .next, .previous, .seek])
    }
}

@MainActor
final class NowPlayingPublisherTests: XCTestCase {
    func testStockFirmwareNeverHearsAboutMusic() {
        let panel = Panel()
        panel.publisher.startSession(NowPlayingWire.SessionFeatures(features: [], artworkSide: nil), track: song())
        panel.publisher.update(track: song("Other"))
        XCTAssertTrue(panel.messages.isEmpty)
        XCTAssertFalse(panel.publisher.invoke("media.next") { _ in })
    }

    func testPublishesSongAndSendsArtworkInChunks() throws {
        let panel = Panel()
        let cover = Data([0xFF, 0xD8, 1, 2, 3, 4, 5, 6, 0xFF, 0xD9])
        panel.publisher.startSession(popup, track: song(artwork: cover))
        XCTAssertEqual(panel.types(), ["now_playing", "artwork.begin"])
        let message = try XCTUnwrap(panel.last("now_playing"))
        XCTAssertEqual(message["generation"] as? UInt32, 1)
        XCTAssertEqual(message["hasArtwork"] as? Bool, true)
        XCTAssertNotNil(message["artworkSHA256"])
        XCTAssertEqual(panel.last("artwork.begin")?["byteLength"] as? Int, cover.count)

        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 0)
        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 0) // duplicate: ignored
        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 4)
        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 8)
        XCTAssertEqual(panel.binary.count, 3)
        XCTAssertEqual(Array(panel.binary[1].prefix(12)), [65, 82, 84, 87, 0, 0, 0, 1, 0, 0, 0, 4])
        XCTAssertEqual(Data(panel.binary.map { $0.dropFirst(12) }.joined()), cover)
        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 10)
        XCTAssertEqual(panel.types().last, "artwork.end")
        XCTAssertFalse(panel.publisher.artworkInFlight)

        // The same song again: nothing new to say, and the art is not resent.
        panel.clear()
        panel.publisher.update(track: song(artwork: cover))
        XCTAssertTrue(panel.messages.isEmpty)
    }

    func testNewSongIsANewGenerationAndAbortsOldArt() {
        let panel = Panel()
        panel.publisher.startSession(popup, track: song(artwork: Data(repeating: 1, count: 10)))
        panel.clear()
        panel.publisher.update(track: song("Next", artwork: Data(repeating: 2, count: 11)))
        XCTAssertEqual(panel.types(), ["artwork.abort", "now_playing", "artwork.begin"])
        XCTAssertEqual(panel.last("artwork.abort")?["generation"] as? UInt32, 1)
        XCTAssertEqual(panel.last("now_playing")?["generation"] as? UInt32, 2)

        panel.clear()
        panel.publisher.update(track: nil)
        XCTAssertEqual(panel.types(), ["artwork.abort", "now_playing"])
        XCTAssertEqual(panel.last("now_playing")?["state"] as? String, "unavailable")
        XCTAssertEqual(panel.last("now_playing")?["generation"] as? UInt32, 3)
    }

    func testAppIconsTakePriorityOverArtwork() {
        let panel = Panel()
        panel.iconsPending = true
        panel.publisher.startSession(popup, track: song(artwork: Data(repeating: 1, count: 10)))
        XCTAssertEqual(panel.types(), ["now_playing"])
        panel.iconsPending = false
        panel.publisher.startDeferredArtwork()
        XCTAssertEqual(panel.types(), ["now_playing", "artwork.begin"])

        panel.clear()
        panel.publisher.artworkAcknowledged(generation: 1, nextOffset: 0)
        panel.publisher.yieldToIcons()
        XCTAssertEqual(panel.types(), ["artwork.abort"])
        XCTAssertFalse(panel.publisher.artworkInFlight)
        panel.publisher.startDeferredArtwork()
        XCTAssertEqual(panel.types(), ["artwork.abort", "artwork.begin"]) // from offset 0 again
    }

    func testPanelAbortAllowsOneAutomaticResend() {
        let panel = Panel()
        let track = song(artwork: Data(repeating: 1, count: 10))
        panel.publisher.startSession(popup, track: track)
        panel.publisher.artworkAborted(generation: 1)
        XCTAssertGreaterThan(panel.slotFreedCount, 0)
        panel.clear()
        panel.now += 1
        panel.publisher.publish(forced: true)
        XCTAssertEqual(panel.types(), ["now_playing", "artwork.begin"])
        panel.publisher.artworkAborted(generation: 1)
        panel.clear()
        panel.publisher.publish(forced: true)
        XCTAssertEqual(panel.types(), ["now_playing"])
        XCTAssertNil(panel.last("now_playing")?["artworkSHA256"])
        // artwork.request always resends.
        panel.clear()
        panel.publisher.artworkRequested(generation: 1)
        XCTAssertEqual(panel.types(), ["now_playing", "artwork.begin"])
    }

    func testArtworkTimeoutAbortsTheTransfer() throws {
        let panel = Panel()
        panel.publisher.startSession(popup, track: song(artwork: Data(repeating: 1, count: 10)))
        let timer = try XCTUnwrap(panel.timers.last { $0.seconds == NowPlayingWire.artworkTimeoutSeconds && !$0.cancelled })
        panel.clear()
        timer.fire()
        XCTAssertEqual(panel.types(), ["artwork.abort"])
        XCTAssertFalse(panel.publisher.artworkInFlight)
    }

    func testResyncWhilePlaying() throws {
        let panel = Panel()
        panel.publisher.startSession(popup, track: song())
        let resync = try XCTUnwrap(panel.timers.last { $0.seconds == NowPlayingWire.resyncSeconds && !$0.cancelled })
        panel.clear()
        panel.now += 15
        resync.fire()
        XCTAssertEqual(panel.types(), ["now_playing"])
        XCTAssertEqual(panel.last("now_playing")?["positionMs"] as? Int, 15_000)
        panel.publisher.update(track: song(playing: false, position: 15_000, sampledAt: panel.now))
        XCTAssertTrue(panel.timers.filter { $0.seconds == NowPlayingWire.resyncSeconds }.allSatisfy(\.cancelled))
    }

    func testTransportAndSeekActions() async {
        let panel = Panel()
        panel.publisher.startSession(popup, track: song())
        var statuses: [String] = []
        let record: @MainActor (String) -> Void = { statuses.append($0) }

        XCTAssertTrue(panel.publisher.invoke("spotify.play_pause", done: record))
        XCTAssertTrue(panel.publisher.invoke("spotify.seek.1.65000", done: record))
        XCTAssertTrue(panel.publisher.invoke("spotify.seek.9.65000", done: record))       // old generation
        XCTAssertTrue(panel.publisher.invoke("spotify.seek.1.99999999", done: record))    // past the end
        XCTAssertTrue(panel.publisher.invoke("spotify.like.1", done: record))
        XCTAssertTrue(panel.publisher.invoke("spotify.like.77", done: record))
        XCTAssertTrue(panel.publisher.invoke("spotify.queue.1.0", done: record))
        XCTAssertTrue(panel.publisher.invoke("spotify.bogus", done: record))
        for _ in 0..<20 where statuses.count < 8 { await Task.yield() }
        XCTAssertEqual(statuses.sorted(), ["not_allowed", "not_allowed", "not_allowed", "not_found", "not_found",
                                           "not_found", "performed", "performed"])
        XCTAssertEqual(panel.performed, [.playPause, .seek(milliseconds: 65000)])

        var noNext = song()
        noNext.controls = [.playPause]
        panel.publisher.update(track: noNext)
        statuses.removeAll()
        _ = panel.publisher.invoke("spotify.next", done: record)
        XCTAssertEqual(statuses, ["not_allowed"])
        panel.publisher.update(track: nil)
        statuses.removeAll()
        _ = panel.publisher.invoke("spotify.previous", done: record)
        XCTAssertEqual(statuses, ["not_found"])
    }

    func testLyricsAreSentAsFramesForTheCurrentSong() async throws {
        let panel = Panel()
        panel.lyricsAnswer = NowPlayingLyrics.prepare(
            [NowPlayingLyrics.Line(t: 1000, text: "Hello"), NowPlayingLyrics.Line(t: 2000, text: "World")], synced: true)
        panel.publisher.startSession(popup, track: song())
        panel.clear()
        var statuses: [String] = []
        _ = panel.publisher.invoke("spotify.lyrics.1") { statuses.append($0) }
        XCTAssertEqual(statuses, ["performed"])
        for _ in 0..<20 where panel.last("now_playing.lyrics") == nil { await Task.yield() }
        let frame = try XCTUnwrap(panel.last("now_playing.lyrics"))
        XCTAssertEqual(frame["state"] as? String, "ok")
        XCTAssertEqual(frame["synced"] as? Bool, true)
        XCTAssertEqual(frame["total"] as? Int, 2)
        XCTAssertTrue(NowPlayingLyrics.valid(frame))

        statuses.removeAll()
        _ = panel.publisher.invoke("spotify.lyrics.5") { statuses.append($0) }
        XCTAssertEqual(statuses, ["not_found"])

        let noLyrics = Panel()
        noLyrics.publisher.startSession(NowPlayingWire.SessionFeatures(features: ["now_playing_popup"]), track: song())
        _ = noLyrics.publisher.invoke("spotify.lyrics.1") { statuses.append($0) }
        XCTAssertEqual(statuses.last, "not_allowed")
        XCTAssertNil(noLyrics.last("now_playing")?["controls"].flatMap { ($0 as? [String])?.first { $0 == "lyrics" } })
    }

    func testEndSessionStopsEverything() {
        let panel = Panel()
        panel.publisher.startSession(popup, track: song(artwork: Data(repeating: 1, count: 10)))
        panel.publisher.endSession()
        panel.clear()
        panel.publisher.update(track: song("Other"))
        panel.publisher.artworkRequested(generation: panel.publisher.generation)
        XCTAssertTrue(panel.messages.isEmpty)
        XCTAssertFalse(panel.publisher.artworkInFlight)
    }
}

final class NowPlayingLyricsTests: XCTestCase {
    func testDrawableTextAndCutting() {
        XCTAssertEqual(NowPlayingLyrics.drawable("“Don’t” — stop…  ♪"), "\"Don't\" - stop...")
        XCTAssertEqual(NowPlayingLyrics.drawable("Ça\u{0}va\u{00A0}bien"), "Ça va bien")
        let long = String(repeating: "word ", count: 40)
        let cut = NowPlayingLyrics.cut(long)
        XCTAssertLessThanOrEqual(cut.utf8.count, 96)
        // The same as the Linux companion's lyrics.cut.
        XCTAssertEqual(cut, String(repeating: "word ", count: 17) + "word…")
        XCTAssertEqual(NowPlayingLyrics.cleanLine("♪♪"), "...")
        XCTAssertEqual(NowPlayingLyrics.cleanLine("?!"), "?!")
    }

    func testPrepareSortsSyncedAndDropsBlankPlainLines() {
        let synced = NowPlayingLyrics.prepare([
            .init(t: 3000, text: "c"), .init(t: 1000, text: "a"), .init(t: nil, text: "x"), .init(t: 2000, text: "b"),
            .init(t: 4000, text: ""),
        ], synced: true)
        XCTAssertEqual(synced.state, "ok")
        XCTAssertTrue(synced.synced)
        XCTAssertEqual(synced.lines.map(\.text), ["a", "b", "c"])
        let plain = NowPlayingLyrics.prepare([.init(t: nil, text: "one"), .init(t: nil, text: ""),
                                              .init(t: nil, text: "two")], synced: true)
        XCTAssertFalse(plain.synced)
        XCTAssertEqual(plain.lines.map(\.text), ["one", "two"])
        XCTAssertEqual(NowPlayingLyrics.prepare([.init(t: nil, text: "君の名は"), .init(t: nil, text: "ok")],
                                                synced: false).state, "ok")
        XCTAssertEqual(NowPlayingLyrics.prepare([.init(t: nil, text: "君の名は"), .init(t: nil, text: "君の名は"),
                                                 .init(t: nil, text: "ok")], synced: false).state, "unsupported")
        XCTAssertEqual(NowPlayingLyrics.prepare([.init(t: nil, text: "...")], synced: false), .none)
    }

    func testFramesFitTheTextLimit() {
        let lines = (0..<150).map { NowPlayingLyrics.Line(t: $0 * 1000, text: "Line number \($0) of a song") }
        let prepared = NowPlayingLyrics.prepare(lines, synced: true)
        let frames = NowPlayingLyrics.frames(generation: 4, prepared: prepared, maximumBytes: 16384, protocolVersion: 4)
        XCTAssertEqual(frames.count, 3)
        XCTAssertEqual(frames.map { $0["offset"] as? Int }, [0, 64, 128])
        XCTAssertTrue(frames.allSatisfy(NowPlayingLyrics.valid))
        let small = NowPlayingLyrics.frames(generation: 4, prepared: prepared, maximumBytes: 1000, protocolVersion: 4)
        XCTAssertEqual(small.map { $0["offset"] as? Int }.prefix(5), [0, 19, 38, 57, 76]) // as on Linux
        XCTAssertEqual(small.count, 9)
        XCTAssertTrue(small.allSatisfy {
            NowPlayingWire.encodedSize(type: "now_playing.lyrics", fields: $0, protocolVersion: 4) <= 1000
        })
        let none = NowPlayingLyrics.frames(generation: 4, prepared: .none, maximumBytes: 16384, protocolVersion: 4)
        XCTAssertEqual(none.count, 1)
        XCTAssertEqual(none[0]["state"] as? String, "none")
    }

    func testParsesLRC() {
        let lines = NowPlayingLyrics.parseLRC("[ar:Someone]\n[00:12.50]Hello\r\n[01:02][00:01.2]Twice\nplain")
        XCTAssertEqual(lines, [.init(t: 1200, text: "Twice"), .init(t: 12500, text: "Hello"),
                               .init(t: 62000, text: "Twice")])
    }

    func testLRCLIBRequestAndAnswers() throws {
        let url = try XCTUnwrap(LRCLIB.requestURL(title: "Song & Dance", artist: "A+B", album: "", durationMs: 125_400))
        XCTAssertEqual(url.absoluteString,
                       "https://lrclib.net/api/get?artist_name=A%2BB&track_name=Song%20%26%20Dance&duration=125")
        XCTAssertNil(LRCLIB.requestURL(title: "Song", artist: " ", album: "", durationMs: 0))

        XCTAssertEqual(LRCLIB.outcome(status: 404, body: Data(), retryAfter: nil), .none)
        XCTAssertEqual(LRCLIB.outcome(status: 429, body: Data(), retryAfter: "30"), .failed(retryAfterSeconds: 30))
        XCTAssertEqual(LRCLIB.outcome(status: 500, body: Data(), retryAfter: nil), .failed(retryAfterSeconds: nil))
        let instrumental = try JSONSerialization.data(withJSONObject: ["instrumental": true])
        XCTAssertEqual(LRCLIB.outcome(status: 200, body: instrumental, retryAfter: nil), .none)
        let synced = try JSONSerialization.data(withJSONObject: ["syncedLyrics": "[00:01.00]Hi\n[00:02.00]There",
                                                                 "plainLyrics": "Hi\nThere"])
        guard case .found(let prepared) = LRCLIB.outcome(status: 200, body: synced, retryAfter: nil) else {
            return XCTFail("expected lyrics")
        }
        XCTAssertTrue(prepared.synced)
        XCTAssertEqual(prepared.lines.map(\.t), [1000, 2000])
        let plain = try JSONSerialization.data(withJSONObject: ["syncedLyrics": "", "plainLyrics": "Hi\n\nThere"])
        guard case .found(let plainPrepared) = LRCLIB.outcome(status: 200, body: plain, retryAfter: nil) else {
            return XCTFail("expected lyrics")
        }
        XCTAssertFalse(plainPrepared.synced)
        XCTAssertEqual(plainPrepared.lines.map(\.text), ["Hi", "There"])
    }
}
