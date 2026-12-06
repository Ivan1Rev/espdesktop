import Foundation

// Music on the panel, per display connection (Foundation only, testable without
// a Mac). A Swift port of the Linux companion's NowPlayingService and
// ArtworkSender: the same now_playing, artwork.* and now_playing.lyrics
// messages, generations, resync and artwork transfer.
//
// * Nothing is sent unless the display's auth.accepted lists
//   "now_playing_popup" (custom firmware); stock firmware never sees it.
// * The generation changes only when the song (or the player) changes, or
//   playback becomes unavailable; the last five are remembered.
// * now_playing is sent when a field changes, when the position drifts more
//   than 1.5 s from where the last message predicts, and every 15 s while
//   playing.
// * Album art is a baseline JPEG sent as artwork.begin, then one binary chunk
//   ("ARTW", big-endian generation and offset, JPEG bytes) per artwork.ack,
//   then artwork.end. App icons ("ICON" frames) and album art never overlap:
//   an icon request parks the art, which restarts when the icons are done.
// * Panel taps arrive as action.invoke `spotify.*` ids (the panel's player
//   uses them for every player).

struct NowPlayingArtwork: Equatable, Sendable {
    let jpeg: Data
    let sha256: String
}

@MainActor
protocol NowPlayingTimer: AnyObject {
    func cancel()
}

@MainActor
final class NowPlayingTaskTimer: NowPlayingTimer {
    private var task: Task<Void, Never>?

    init(seconds: Double, action: @escaping @MainActor () -> Void) {
        task = Task { @MainActor in
            try? await Task.sleep(nanoseconds: UInt64(max(0, seconds) * 1_000_000_000))
            guard !Task.isCancelled else { return }
            action()
        }
    }

    func cancel() {
        task?.cancel()
        task = nil
    }
}

/// What a publisher needs from its connection and from the Mac.
struct NowPlayingEnvironment {
    /// Send a contract message (type, fields). False when it was refused or could not be sent.
    var sendMessage: @MainActor (String, [String: Any]) -> Bool
    /// Send one binary frame.
    var sendBinary: @MainActor (Data) -> Bool
    /// The cover as a JPEG of side x side pixels that fits the byte limit, or nil.
    var artwork: @MainActor (NowPlayingTrack, Int, Int) -> NowPlayingArtwork?
    /// Run a playback command on the Mac's current player.
    var perform: @MainActor (NowPlayingCommand) async -> Bool
    /// Lyrics for a song, prepared for the panel ("none" when there are none).
    var lyrics: @MainActor (NowPlayingTrack) async -> NowPlayingLyrics.Prepared
    /// True while an app icon is being sent or waits to be sent.
    var iconsPending: @MainActor () -> Bool = { false }
    /// The binary transfer slot is free: start waiting app icons.
    var slotFreed: @MainActor () -> Void = {}
    /// Wall-clock seconds since 1970.
    var now: @MainActor () -> Double = { Date().timeIntervalSince1970 }
    var schedule: @MainActor (Double, @escaping @MainActor () -> Void) -> NowPlayingTimer = {
        NowPlayingTaskTimer(seconds: $0, action: $1)
    }
    var log: @MainActor (String) -> Void = { print("[EspDesktop] \($0)") }
    var maximumTextBytes = 16384
    var maximumArtworkBytes = 262_144
    var artworkChunkBytes = 12288
    var protocolVersion = 4
}

/// The album-art transfer (stop-and-wait, one chunk per artwork.ack).
@MainActor
final class NowPlayingArtworkSender {
    private struct Transfer {
        let generation: UInt32
        let data: Data
        let sha256: String
        var offset = 0
    }

    private let environment: NowPlayingEnvironment
    private var transfer: Transfer?
    private var deferred: Transfer?
    private var lastGeneration: UInt32 = 0
    private var lastSHA256: String?
    private var retriedGeneration: UInt32 = 0
    private var timer: NowPlayingTimer?

    init(environment: NowPlayingEnvironment) {
        self.environment = environment
    }

    var inFlight: Bool { transfer != nil }
    var transferGeneration: UInt32 { transfer?.generation ?? 0 }
    var deferredGeneration: UInt32 { deferred?.generation ?? 0 }
    var offset: Int { transfer?.offset ?? 0 }

    /// Whether this now_playing carries artworkSHA256 and starts a transfer. An
    /// in-flight transfer is aborted when new art will be sent or the generation
    /// moved on; deferred art for another generation is dropped.
    func beforeNowPlaying(generation: UInt32, artwork: NowPlayingArtwork?, force: Bool) -> Bool {
        let shouldSend = artwork.map {
            force || generation != lastGeneration || $0.sha256 != lastSHA256
        } ?? false
        if let transfer, shouldSend || generation != transfer.generation { abortInFlight() }
        if artwork == nil {
            deferred = nil
            lastGeneration = 0
            lastSHA256 = nil
        } else if let deferred, deferred.generation != generation {
            self.deferred = nil
        }
        return shouldSend
    }

    func afterNowPlaying(generation: UInt32, artwork: NowPlayingArtwork?, shouldSend: Bool) {
        guard shouldSend, let artwork else {
            if transfer == nil { wake() }
            return
        }
        lastGeneration = generation
        lastSHA256 = artwork.sha256
        let pending = Transfer(generation: generation, data: artwork.jpeg, sha256: artwork.sha256)
        if environment.iconsPending() || transfer != nil {
            deferred = pending
            return
        }
        deferred = nil
        start(pending)
    }

    /// Send the next chunk, or artwork.end once the last chunk is acknowledged.
    func onAck(generation: UInt32, nextOffset: Int) {
        guard var current = transfer, generation == current.generation, nextOffset == current.offset else { return }
        if current.offset >= current.data.count {
            _ = environment.sendMessage("artwork.end", ["generation": current.generation])
            finish(wake: true)
            return
        }
        let end = min(current.offset + environment.artworkChunkBytes, current.data.count)
        let frame = NowPlayingWire.artworkFrame(generation: current.generation, offset: current.offset,
                                                chunk: current.data.subdata(in: current.offset..<end))
        current.offset = end
        transfer = current
        guard environment.sendBinary(frame) else {
            finish(wake: true)
            return
        }
        restartTimer()
    }

    /// The panel dropped a transfer. Allow one automatic resend for that
    /// generation (the next now_playing); after that only artwork.request or a
    /// new song sends the art again.
    func onAbort(generation: UInt32) {
        var released = false
        if let transfer, transfer.generation == generation {
            self.transfer = nil
            timer?.cancel()
            timer = nil
            released = true
        }
        if generation == lastGeneration && retriedGeneration != generation {
            retriedGeneration = generation
            lastGeneration = 0
            lastSHA256 = nil
        }
        if released { wake() }
    }

    /// An app icon was requested: park the in-flight art and abort it on the
    /// panel. It restarts from offset 0 when the icons are done.
    func yieldToIcons() {
        guard let transfer else { return }
        deferred = Transfer(generation: transfer.generation, data: transfer.data, sha256: transfer.sha256)
        abortInFlight()
    }

    /// Start parked art if nothing else uses the binary slot.
    func startDeferred() {
        guard let pending = deferred, transfer == nil, !environment.iconsPending() else { return }
        deferred = nil
        start(pending)
    }

    /// Forget everything (the panel session ended).
    func reset() {
        transfer = nil
        deferred = nil
        lastGeneration = 0
        lastSHA256 = nil
        retriedGeneration = 0
        timer?.cancel()
        timer = nil
    }

    private func abortInFlight() {
        guard let transfer else { return }
        _ = environment.sendMessage("artwork.abort", ["generation": transfer.generation])
        self.transfer = nil
        timer?.cancel()
        timer = nil
    }

    private func start(_ pending: Transfer) {
        var pending = pending
        pending.offset = 0
        transfer = pending
        let sent = environment.sendMessage("artwork.begin", [
            "generation": pending.generation, "byteLength": pending.data.count,
            "sha256": pending.sha256, "mimeType": "image/jpeg",
        ])
        guard sent else {
            finish(wake: true)
            return
        }
        restartTimer()
    }

    private func finish(wake shouldWake: Bool) {
        transfer = nil
        timer?.cancel()
        timer = nil
        if shouldWake { wake() }
    }

    /// The slot is free: app icons first, then parked art.
    private func wake() {
        environment.slotFreed()
        startDeferred()
    }

    private func restartTimer() {
        timer?.cancel()
        timer = environment.schedule(NowPlayingWire.artworkTimeoutSeconds) { [weak self] in
            self?.timedOut()
        }
    }

    private func timedOut() {
        guard let transfer else { return }
        environment.log("Music: the display stopped acknowledging artwork \(transfer.generation)")
        _ = environment.sendMessage("artwork.abort", ["generation": transfer.generation])
        finish(wake: true)
    }
}

/// Publishes the Mac's current song to one display.
@MainActor
final class NowPlayingPublisher {
    private let environment: NowPlayingEnvironment
    let artwork: NowPlayingArtworkSender
    private(set) var enabled = false
    private(set) var lyricsEnabled = false
    private(set) var artworkSide = NowPlayingWire.defaultArtworkSide
    private(set) var generation: UInt32 = 0
    private(set) var track: NowPlayingTrack?
    private var currentIdentity: String?
    private(set) var generations: [UInt32] = []
    private var lastBuilt: NowPlayingFields?
    private var lastSentAt = 0.0
    private var forceArtwork = false
    private var resync: NowPlayingTimer?
    private var resyncActive = false
    private var lyricsTask: Task<Void, Never>?

    init(environment: NowPlayingEnvironment) {
        self.environment = environment
        artwork = NowPlayingArtworkSender(environment: environment)
    }

    // MARK: Panel session

    /// Call after auth.accepted. Publishing starts only for "now_playing_popup".
    func startSession(_ features: NowPlayingWire.SessionFeatures, track: NowPlayingTrack?) {
        artwork.reset()
        lastBuilt = nil
        update(track: track, publishing: false)
        enabled = features.popup
        lyricsEnabled = features.lyrics
        guard enabled else {
            stopResync()
            return
        }
        artworkSide = features.artworkSide ?? NowPlayingWire.defaultArtworkSide
        ensureGeneration()
        forceArtwork = true
        publish()
        updateResync()
    }

    /// Call when the display disconnects (or the user turns Music off).
    func endSession() {
        enabled = false
        lyricsEnabled = false
        artwork.reset()
        stopResync()
        lastBuilt = nil
        lyricsTask?.cancel()
        lyricsTask = nil
    }

    // MARK: Updates from the Mac

    func update(track: NowPlayingTrack?) {
        update(track: track, publishing: true)
    }

    private func update(track: NowPlayingTrack?, publishing: Bool) {
        self.track = track
        let identity = track?.identity
        if generation == 0 || identity != currentIdentity { newGeneration(identity) }
        guard publishing else { return }
        publish()
        updateResync()
    }

    private func newGeneration(_ identity: String?) {
        generation = generation == UInt32.max ? 1 : generation + 1
        currentIdentity = identity
        generations.append(generation)
        if generations.count > NowPlayingWire.maximumGenerations {
            generations.removeFirst(generations.count - NowPlayingWire.maximumGenerations)
        }
    }

    private func ensureGeneration() {
        if generation == 0 { newGeneration(track?.identity) }
    }

    // MARK: Messages from the panel

    func artworkAcknowledged(generation: UInt32, nextOffset: Int) {
        guard enabled else { return }
        artwork.onAck(generation: generation, nextOffset: nextOffset)
    }

    func artworkAborted(generation: UInt32) {
        guard enabled else { return }
        artwork.onAbort(generation: generation)
    }

    /// The panel lost the art: republish now_playing with the art forced.
    func artworkRequested(generation: UInt32) {
        guard enabled, generation == self.generation else { return }
        forceArtwork = true
        publish()
    }

    /// Handle a `spotify.*` action.invoke id; false when the id is not ours.
    /// `done(status)` is called exactly once with an action.result status.
    func invoke(_ actionIdentifier: String, done: @escaping @MainActor (String) -> Void) -> Bool {
        guard actionIdentifier.hasPrefix(NowPlayingWire.actionPrefix) else { return false }
        var finished = false
        let finish: @MainActor (String) -> Void = { status in
            guard !finished else { return }
            finished = true
            done(status)
        }
        guard let action = NowPlayingAction.parse(actionIdentifier) else {
            finish("not_allowed")
            return true
        }
        switch action {
        case .transport(let command):
            let control: NowPlayingControl = switch command {
            case .next: .next
            case .previous: .previous
            default: .playPause
            }
            guard let track else { finish("not_found"); return true }
            guard track.controls.contains(control) else { finish("not_allowed"); return true }
            run(command, finish: finish)
        case .like(let generation, _):
            // No Mac player source can like a song for us.
            finish(generations.contains(generation) ? "not_allowed" : "not_found")
        case .queue:
            // No up-next list is sent from the Mac.
            finish("not_found")
        case .seek(let generation, let milliseconds):
            guard generation == self.generation else { finish("not_found"); return true }
            guard let track, track.durationMs > 0 else { finish("not_found"); return true }
            guard Double(milliseconds) <= track.durationMs else { finish("not_allowed"); return true }
            guard track.controls.contains(.seek) else { finish("not_allowed"); return true }
            run(.seek(milliseconds: milliseconds), finish: finish)
        case .lyrics(let generation):
            lyrics(generation: generation, finish: finish)
        }
        return true
    }

    private func run(_ command: NowPlayingCommand, finish: @escaping @MainActor (String) -> Void) {
        let perform = environment.perform
        Task { @MainActor in
            finish(await perform(command) ? "performed" : "failed")
        }
    }

    /// `spotify.lyrics.<generation>`: answered at once; the lyrics follow as
    /// now_playing.lyrics frames (or "none" / "unsupported"). Nothing is sent
    /// for a song that is no longer the current one.
    private func lyrics(generation: UInt32, finish: @escaping @MainActor (String) -> Void) {
        guard lyricsEnabled else { finish("not_allowed"); return }
        guard generation == self.generation else { finish("not_found"); return }
        guard let track, NowPlayingWire.lyricsPossible(track) else {
            sendLyrics(.none, generation: generation)
            finish("performed")
            return
        }
        let identity = track.identity
        finish("performed")
        let fetch = environment.lyrics
        lyricsTask?.cancel()
        lyricsTask = Task { @MainActor [weak self] in
            let prepared = await fetch(track)
            guard let self, !Task.isCancelled, self.lyricsEnabled, generation == self.generation,
                  identity == self.currentIdentity else { return }
            self.environment.log("Music lyrics: \(prepared.state), \(prepared.lines.count) lines"
                + (prepared.synced ? " (time-synced)" : ""))
            self.sendLyrics(prepared, generation: generation)
        }
    }

    private func sendLyrics(_ prepared: NowPlayingLyrics.Prepared, generation: UInt32) {
        let frames = NowPlayingLyrics.frames(generation: generation, prepared: prepared,
                                             maximumBytes: environment.maximumTextBytes,
                                             protocolVersion: environment.protocolVersion)
        for frame in frames {
            guard lyricsEnabled, environment.sendMessage(NowPlayingLyrics.messageType, frame) else { return }
        }
    }

    // MARK: Binary slot

    var artworkInFlight: Bool { artwork.inFlight }
    func yieldToIcons() { artwork.yieldToIcons() }
    func startDeferredArtwork() { if enabled { artwork.startDeferred() } }

    // MARK: Publishing

    /// Send now_playing if something changed (or `forced`). Returns true if sent.
    @discardableResult
    func publish(forced: Bool = false) -> Bool {
        guard enabled else { return false }
        ensureGeneration()
        let now = environment.now()
        let art = track.flatMap { environment.artwork($0, artworkSide, environment.maximumArtworkBytes) }
        let built = NowPlayingWire.fields(track: track, generation: generation, hasArtwork: art != nil,
                                          lyrics: lyricsEnabled, now: now)
        let force = forceArtwork
        guard forced || force || built.differs(from: lastBuilt, elapsedSeconds: now - lastSentAt) else { return false }
        forceArtwork = false
        let sending = built.hasArtwork ? art : nil
        var message = built.message
        let sendArtwork = artwork.beforeNowPlaying(generation: generation, artwork: sending, force: force)
        if sendArtwork, let sending { message["artworkSHA256"] = sending.sha256 }
        guard environment.sendMessage("now_playing", message) else {
            artwork.afterNowPlaying(generation: generation, artwork: nil, shouldSend: false)
            return false
        }
        lastBuilt = built
        lastSentAt = now
        artwork.afterNowPlaying(generation: generation, artwork: sending, shouldSend: sendArtwork)
        updateResync(restart: true)
        return true
    }

    private func updateResync(restart: Bool = false) {
        let playing = enabled && track?.isPlaying == true
        guard playing else {
            stopResync()
            return
        }
        guard restart || !resyncActive else { return }
        resync?.cancel()
        resyncActive = true
        resync = environment.schedule(NowPlayingWire.resyncSeconds) { [weak self] in
            guard let self else { return }
            self.resyncActive = false
            self.publish(forced: true)
            self.updateResync()
        }
    }

    private func stopResync() {
        resync?.cancel()
        resync = nil
        resyncActive = false
    }
}
