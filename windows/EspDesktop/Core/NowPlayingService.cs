using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Text.Json;

namespace EspDesktop.Core;

internal delegate Task<bool> SendFields(string type, Dictionary<string, object?> fields);

internal sealed record CoverArt(byte[] Jpeg, string Sha256, int Side);

// The artwork.* transfer of the Linux companion (ArtworkSender in
// now_playing.py): artwork.begin, one ARTW binary chunk per artwork.ack,
// artwork.end after the ack for the last chunk. App icons go first and the two
// transfers never overlap: an icon parks the cover (artwork.abort) and the
// cover starts again from offset 0 once the icons are done.
internal sealed class ArtworkTransfer(SendFields send, Func<byte[], Task<bool>> sendBinary, Func<bool> iconsBusy,
    int chunkBytes, Func<DateTimeOffset> clock, TimeSpan? timeout = null)
{
    public static readonly byte[] Magic = "ARTW"u8.ToArray();
    private readonly TimeSpan timeout = timeout ?? TimeSpan.FromSeconds(12);
    private sealed class Transfer(uint generation, byte[] data, string sha256)
    {
        public uint Generation { get; } = generation;
        public byte[] Data { get; } = data;
        public string Sha256 { get; } = sha256;
        public int Offset { get; set; }
        public DateTimeOffset LastActivity { get; set; }
    }
    private Transfer? transfer, deferred;
    private uint lastGeneration, retriedGeneration;
    private string? lastSha256;

    public bool InFlight => transfer is not null;
    public uint TransferGeneration => transfer?.Generation ?? 0;
    public uint DeferredGeneration => deferred?.Generation ?? 0;
    public int Offset => transfer?.Offset ?? 0;

    // Whether this now_playing carries artworkSHA256 and starts a transfer. An
    // in-flight transfer is aborted when new art will be sent or the
    // generation moved on; deferred art for another generation is dropped.
    public async Task<bool> BeforeNowPlaying(uint generation, CoverArt? artwork, bool force)
    {
        var shouldSend = artwork is not null &&
            (force || generation != lastGeneration || artwork.Sha256 != lastSha256);
        if (transfer is { } running && (shouldSend || generation != running.Generation)) await AbortInFlight();
        if (artwork is null)
        {
            deferred = null;
            lastGeneration = 0;
            lastSha256 = null;
        }
        else if (deferred is not null && deferred.Generation != generation) deferred = null;
        return shouldSend;
    }

    public async Task AfterNowPlaying(uint generation, CoverArt? artwork, bool shouldSend)
    {
        if (!shouldSend || artwork is null)
        {
            await StartDeferred();
            return;
        }
        lastGeneration = generation;
        lastSha256 = artwork.Sha256;
        var pending = new Transfer(generation, artwork.Jpeg, artwork.Sha256);
        if (iconsBusy() || transfer is not null)
        {
            deferred = pending;
            return;
        }
        deferred = null;
        await Start(pending);
    }

    public async Task OnAck(uint generation, long nextOffset)
    {
        if (transfer is not { } running || generation != running.Generation || nextOffset != running.Offset) return;
        if (running.Offset >= running.Data.Length)
        {
            transfer = null;
            await send("artwork.end", new() { ["generation"] = running.Generation });
            await StartDeferred();
            return;
        }
        var count = Math.Min(chunkBytes, running.Data.Length - running.Offset);
        var frame = new byte[12 + count];
        Magic.CopyTo(frame, 0);
        BinaryPrimitives.WriteUInt32BigEndian(frame.AsSpan(4), running.Generation);
        BinaryPrimitives.WriteUInt32BigEndian(frame.AsSpan(8), (uint)running.Offset);
        running.Data.AsSpan(running.Offset, count).CopyTo(frame.AsSpan(12));
        running.Offset += count;
        running.LastActivity = clock();
        if (!await sendBinary(frame)) transfer = null;
    }

    // The panel dropped a transfer. One automatic resend for that generation
    // (the next now_playing); after that only artwork.request or a new song.
    public async Task OnAbort(uint generation)
    {
        var released = false;
        if (transfer is { } running && running.Generation == generation)
        {
            transfer = null;
            released = true;
        }
        if (generation == lastGeneration && retriedGeneration != generation)
        {
            retriedGeneration = generation;
            lastGeneration = 0;
            lastSha256 = null;
        }
        if (released) await StartDeferred();
    }

    // An app icon is about to start: park the cover and abort it on the panel.
    public async Task YieldToIcons()
    {
        if (transfer is not { } running) return;
        deferred = new Transfer(running.Generation, running.Data, running.Sha256);
        await AbortInFlight();
    }

    public async Task StartDeferred()
    {
        if (deferred is null || transfer is not null || iconsBusy()) return;
        var next = deferred;
        deferred = null;
        await Start(next);
    }

    public async Task CheckTimeout()
    {
        if (transfer is not { } running || clock() - running.LastActivity <= timeout) return;
        transfer = null;
        await send("artwork.abort", new() { ["generation"] = running.Generation });
        await StartDeferred();
    }

    public void Reset()
    {
        transfer = null;
        deferred = null;
        lastGeneration = 0;
        retriedGeneration = 0;
        lastSha256 = null;
    }

    private async Task AbortInFlight()
    {
        if (transfer is not { } running) return;
        transfer = null;
        await send("artwork.abort", new() { ["generation"] = running.Generation });
    }

    private async Task Start(Transfer next)
    {
        next.Offset = 0;
        next.LastActivity = clock();
        transfer = next;
        var sent = await send("artwork.begin", new()
        {
            ["generation"] = next.Generation,
            ["byteLength"] = next.Data.Length,
            ["sha256"] = next.Sha256,
            ["mimeType"] = "image/jpeg",
        });
        if (!sent && transfer == next) transfer = null;
    }
}

// Publishes the chosen player to a display that lists now_playing_popup and
// runs the player's buttons. Every method runs on the display session's loop;
// background work (cover art, lyrics) hands its result back through a queue
// and calls wake so the loop picks it up with Pump.
internal sealed class NowPlayingService
{
    public const int DefaultArtworkSide = 220;
    private static readonly TimeSpan Resync = TimeSpan.FromSeconds(15);
    private static readonly TimeSpan ArtworkRetry = TimeSpan.FromSeconds(30);
    private static readonly TimeSpan ArtworkRefetch = TimeSpan.FromSeconds(10);
    private const int ArtworkCacheEntries = 8;
    private const int MinimumArtworkBytes = 12;

    private readonly INowPlayingSource source;
    private readonly SendFields send;
    private readonly Action wake;
    private readonly NowPlayingFeatures features;
    private readonly int maximumArtworkBytes, maximumTextBytes;
    private readonly Func<DateTimeOffset> clock;
    private readonly CancellationToken token;
    private readonly ConcurrentQueue<object> results = new();
    private readonly LinkedList<(string Key, int Side, CoverArt Art)> artCache = new();
    private sealed record ArtResult(string Key, int Side, byte[]? Jpeg);
    private sealed record LyricsResult(uint Generation, string? Content, List<Dictionary<string, object?>> Frames);

    private bool started;
    private uint generation;
    private string? content;
    private CoverArt? art;
    private string? artKey, fetching;
    private DateTimeOffset fetchFailedAt = DateTimeOffset.MinValue;
    private Dictionary<string, object?>? lastBuilt;
    private DateTimeOffset lastSentAt, nextResync = DateTimeOffset.MaxValue;
    private bool forceArtwork;
    private MediaSnapshot? snapshot;

    public NowPlayingService(INowPlayingSource source, NowPlayingFeatures features, SendFields send,
        Func<byte[], Task<bool>> sendBinary, Func<bool> iconsBusy, Action wake, int chunkBytes,
        int maximumArtworkBytes, int maximumTextBytes, Func<DateTimeOffset>? clock, CancellationToken token)
    {
        this.source = source;
        this.features = features;
        this.send = send;
        this.wake = wake;
        this.maximumArtworkBytes = Math.Max(MinimumArtworkBytes, maximumArtworkBytes);
        this.maximumTextBytes = maximumTextBytes;
        this.clock = clock ?? (() => DateTimeOffset.UtcNow);
        this.token = token;
        ArtworkSide = features.ArtworkSide ?? DefaultArtworkSide;
        Artwork = new ArtworkTransfer(send, sendBinary, iconsBusy, chunkBytes, this.clock);
    }

    public ArtworkTransfer Artwork { get; }
    public int ArtworkSide { get; }
    public uint Generation => generation;
    public bool Enabled => features.Enabled;

    public async Task Start()
    {
        if (!Enabled) return;
        started = true;
        Artwork.Reset();
        lastBuilt = null;
        forceArtwork = true;
        await Pump();
    }

    public void End() => Artwork.Reset();

    // Take finished background work and the source's latest reading; send
    // now_playing when something the display shows changed.
    public async Task Pump(bool forced = false)
    {
        if (!started) return;
        await Drain();
        snapshot = source.Current;
        var next = NowPlayingMessages.ContentIdentifier(snapshot);
        if (generation == 0 || next != content) NewGeneration(next);
        MaybeFetchArtwork(ArtworkRetry);
        await Publish(forced);
    }

    // Every couple of seconds: resync while playing, artwork timeouts.
    public async Task Tick()
    {
        if (!started) return;
        await Artwork.CheckTimeout();
        await Pump(forced: clock() >= nextResync);
        await Artwork.StartDeferred();
    }

    // artwork.ack / artwork.abort / artwork.request (already contract-checked).
    public async Task<bool> HandlePanelMessage(JsonElement message)
    {
        var type = Protocol.Text(message, "type");
        if (type is not ("artwork.ack" or "artwork.abort" or "artwork.request")) return false;
        if (!started) return true;
        var messageGeneration = Protocol.UInt(message, "generation");
        switch (type)
        {
            case "artwork.ack":
                await Artwork.OnAck(messageGeneration, (long)message.GetProperty("nextOffset").GetDouble());
                break;
            case "artwork.abort":
                await Artwork.OnAbort(messageGeneration);
                break;
            default:
                if (messageGeneration != generation) break;
                MaybeFetchArtwork(ArtworkRefetch);
                forceArtwork = true;
                await Pump();
                break;
        }
        return true;
    }

    // A spotify.* action.invoke id (the panel's player buttons, for every
    // player). null: not ours. Works while Windows is locked, as on Linux.
    public async Task<string?> Invoke(string actionId)
    {
        if (!started || !actionId.StartsWith(MediaAction.Prefix, StringComparison.Ordinal)) return null;
        if (MediaAction.Parse(actionId) is not { } action) return "not_allowed";
        snapshot = source.Current;
        switch (action.Kind)
        {
            case "play_pause" or "next" or "previous":
                if (!NowPlayingMessages.HasTrack(snapshot)) return "not_found";
                var command = action.Kind switch
                {
                    "play_pause" => MediaCommand.PlayPause,
                    "next" => MediaCommand.Next,
                    _ => MediaCommand.Previous,
                };
                return await Control(command, 0) ? "performed" : "failed";
            case "like" or "unlike":
                return "not_allowed"; // Windows media sessions cannot like a song
            case "queue":
                return "not_found"; // no up-next list is sent from Windows
            case "seek":
                if (action.Generation != generation) return "not_found";
                var duration = NowPlayingMessages.HasTrack(snapshot) ? snapshot!.DurationMs : 0;
                if (duration <= 0) return "not_found";
                if (action.Value > duration) return "not_allowed";
                if (!snapshot!.Controls.Seek) return "not_allowed";
                return await Control(MediaCommand.Seek, action.Value) ? "performed" : "failed";
            case "lyrics":
                return await Lyrics(action.Generation);
            default:
                return "not_found";
        }
    }

    private async Task<bool> Control(MediaCommand command, long positionMs)
    {
        try { return await source.Control(command, positionMs, token); }
        catch (Exception e) when (e is not OperationCanceledException) { return false; }
        finally { wake(); }
    }

    private async Task<string> Lyrics(uint requested)
    {
        if (!features.Lyrics) return "not_allowed";
        if (requested != generation) return "not_found";
        var current = snapshot;
        var (title, artist, album) = current is null ? ("", "", "") : NowPlayingMessages.Presentation(current);
        if (!NowPlayingMessages.HasTrack(current) || title.Length == 0 || artist.Length == 0)
        {
            await SendLyrics(LyricsText.Frames(requested, PreparedLyrics.None, maximumTextBytes));
            return "performed";
        }
        var expected = content;
        var duration = current!.DurationMs;
        _ = Task.Run(async () =>
        {
            List<Dictionary<string, object?>> frames;
            try
            {
                var answer = await source.Lyrics(title, artist, album, duration, token);
                var prepared = answer is null ? PreparedLyrics.None : LyricsText.Prepare(answer.Lines, answer.Synced);
                frames = LyricsText.Frames(requested, prepared, maximumTextBytes);
            }
            catch (OperationCanceledException) { return; }
            catch (Exception) { frames = LyricsText.Frames(requested, PreparedLyrics.None, maximumTextBytes); }
            results.Enqueue(new LyricsResult(requested, expected, frames));
            wake();
        }, CancellationToken.None);
        return "performed";
    }

    private async Task SendLyrics(List<Dictionary<string, object?>> frames)
    {
        foreach (var frame in frames)
            if (!await send(LyricsText.MessageType, frame)) return;
    }

    private async Task Drain()
    {
        while (results.TryDequeue(out var result))
        {
            switch (result)
            {
                case ArtResult done:
                    if (fetching == done.Key) fetching = null;
                    if (done.Jpeg is not { } jpeg || jpeg.Length < MinimumArtworkBytes || jpeg.Length > maximumArtworkBytes ||
                        jpeg[0] != 0xFF || jpeg[1] != 0xD8 || jpeg[^2] != 0xFF || jpeg[^1] != 0xD9)
                    {
                        fetchFailedAt = clock();
                        break;
                    }
                    var made = new CoverArt(jpeg, Protocol.Hash(jpeg), done.Side);
                    Remember(done.Key, done.Side, made);
                    if (artKey == done.Key && done.Side == ArtworkSide) art = made;
                    break;
                case LyricsResult lyrics:
                    if (features.Lyrics && lyrics.Generation == generation && lyrics.Content == content)
                        await SendLyrics(lyrics.Frames);
                    break;
            }
        }
    }

    private void NewGeneration(string? next)
    {
        generation = generation == uint.MaxValue ? 1 : generation + 1;
        content = next;
        art = null;
        artKey = null;
    }

    private void MaybeFetchArtwork(TimeSpan retryAfter)
    {
        var key = NowPlayingMessages.HasTrack(snapshot) ? snapshot!.ArtworkKey : null;
        if (key is null)
        {
            art = null;
            artKey = null;
            return;
        }
        if (key == artKey && (art is not null || fetching == key || clock() - fetchFailedAt < retryAfter)) return;
        artKey = key;
        art = null;
        for (var node = artCache.First; node is not null; node = node.Next)
            if (node.Value.Key == key && node.Value.Side == ArtworkSide)
            {
                artCache.Remove(node);
                artCache.AddLast(node);
                art = node.Value.Art;
                return;
            }
        if (fetching == key) return;
        fetching = key;
        var side = ArtworkSide;
        var limit = maximumArtworkBytes;
        _ = Task.Run(async () =>
        {
            byte[]? jpeg;
            try { jpeg = await source.Artwork(key, side, limit, token); }
            catch (OperationCanceledException) { return; }
            catch (Exception) { jpeg = null; }
            results.Enqueue(new ArtResult(key, side, jpeg));
            wake();
        }, CancellationToken.None);
    }

    private void Remember(string key, int side, CoverArt made)
    {
        for (var node = artCache.First; node is not null; node = node.Next)
            if (node.Value.Key == key && node.Value.Side == side)
            {
                artCache.Remove(node);
                break;
            }
        artCache.AddLast((key, side, made));
        while (artCache.Count > ArtworkCacheEntries) artCache.RemoveFirst();
    }

    private async Task<bool> Publish(bool forced)
    {
        var now = clock();
        var built = NowPlayingMessages.Build(snapshot, generation, art is not null, features.Lyrics, now);
        var force = forceArtwork;
        var elapsed = (now - lastSentAt).TotalMilliseconds;
        if (!(forced || force || NowPlayingMessages.Changed(lastBuilt, built, elapsed)))
        {
            UpdateResync(now, restart: false);
            return false;
        }
        forceArtwork = false;
        var shown = built["hasArtwork"] is true ? art : null;
        var fields = new Dictionary<string, object?>(built);
        var sendArtwork = await Artwork.BeforeNowPlaying(generation, shown, force);
        if (sendArtwork && shown is not null) fields["artworkSHA256"] = shown.Sha256;
        if (!await send("now_playing", fields))
        {
            await Artwork.AfterNowPlaying(generation, null, false);
            return false;
        }
        lastBuilt = built;
        lastSentAt = now;
        await Artwork.AfterNowPlaying(generation, shown, sendArtwork);
        UpdateResync(now, restart: true);
        return true;
    }

    private void UpdateResync(DateTimeOffset now, bool restart)
    {
        var playing = snapshot is { Status: MediaStatus.Playing } && NowPlayingMessages.HasTrack(snapshot);
        if (!playing) nextResync = DateTimeOffset.MaxValue;
        else if (restart || nextResync == DateTimeOffset.MaxValue) nextResync = now + Resync;
    }
}
