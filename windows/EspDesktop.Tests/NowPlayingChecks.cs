using System.Buffers.Binary;
using System.Net;
using System.Text;
using System.Text.Json;
using EspDesktop.Core;
using static EspDesktop.Core.Protocol;

namespace EspDesktop.Tests;

// A media session the tests control: what the display's Music widget follows.
internal sealed class FakeMedia : INowPlayingSource
{
    public static readonly byte[] Jpeg = [0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0xFF, 0xD9];
    private MediaSnapshot? current;
    public event Action? Changed;
    public MediaSnapshot? Current { get { lock (this) return current; } }
    public List<(MediaCommand Command, long Position)> Commands { get; } = [];
    public int ArtworkRequests;
    public int LyricsRequests;
    public bool ControlResult { get; set; } = true;
    public LyricsAnswer? LyricsReply { get; set; } = new(true, [new(1000, "First line"), new(2500, "Second line")]);

    public void Set(MediaSnapshot? snapshot)
    {
        lock (this) current = snapshot;
        Changed?.Invoke();
    }

    public static MediaSnapshot Song(string title, MediaStatus status = MediaStatus.Playing, string source = "Spotify.exe",
        string? art = "cover-1", double position = 1000, DateTimeOffset? sampled = null) =>
        new(source, title, "Test artist", "Test album", status, position, 200_000, sampled ?? DateTimeOffset.UtcNow, 1,
            new MediaControls(true, true, true, true), art);

    public Task<byte[]?> Artwork(string key, int side, int maximumBytes, CancellationToken token)
    {
        Interlocked.Increment(ref ArtworkRequests);
        return Task.FromResult<byte[]?>(key == "broken" ? [1, 2, 3] : Jpeg);
    }

    public Task<bool> Control(MediaCommand command, long positionMs, CancellationToken token)
    {
        lock (Commands) Commands.Add((command, positionMs));
        return Task.FromResult(ControlResult);
    }

    public Task<LyricsAnswer?> Lyrics(string title, string artist, string album, double durationMs, CancellationToken token)
    {
        Interlocked.Increment(ref LyricsRequests);
        return Task.FromResult(LyricsReply);
    }
}

internal static class NowPlayingChecks
{
    public static async Task Run(Action<bool, string> check)
    {
        Names(check);
        Messages(check);
        Lyrics(check);
        await Service(check);
        await Lrclib(check);
        Console.WriteLine("Passed Windows now playing names, session choice, messages, artwork transfer, player buttons and lyrics checks.");
    }

    private static bool Valid(string type, Dictionary<string, object?> fields)
    {
        var message = Message(type);
        foreach (var (name, value) in fields) message[name] = value;
        using var document = JsonDocument.Parse(JsonSerializer.SerializeToUtf8Bytes(message));
        return Protocol.Valid(document.RootElement, "mac_to_panel", "connected");
    }

    private static void Names(Action<bool, string> check)
    {
        check(MediaApps.FriendlyName("Spotify.exe") == "Spotify", "Spotify desktop app");
        check(MediaApps.FriendlyName("SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify") == "Spotify", "Spotify Store app");
        check(MediaApps.FriendlyName("AppleInc.AppleMusicWin_nzyj5cx40ttqa!App") == "Apple Music", "Apple Music app");
        check(MediaApps.FriendlyName("Microsoft.ZuneMusic_8wekyb3d8bbwe!Microsoft.ZuneMusic") == "Media Player", "Media Player");
        check(MediaApps.FriendlyName("Chrome", "Song", "Artist") == "Chrome", "a browser tab without a site keeps the browser name");
        check(MediaApps.FriendlyName("MSEdge", "Song", "Artist") == "Edge", "Edge");
        check(MediaApps.FriendlyName("308046B0AF4A39CB", "Song", "Artist") == "Firefox", "Firefox install id");
        check(MediaApps.FriendlyName("Chrome", "Song", "Artist | Free Listening on SoundCloud") == "SoundCloud",
            "a SoundCloud tab");
        check(MediaApps.FriendlyName("MSEdge", "Song - YouTube Music") == "YouTube Music", "a YouTube Music tab");
        check(MediaApps.FriendlyName("Chrome", "Video - YouTube") == "YouTube", "a YouTube tab");
        check(MediaApps.FriendlyName("Chrome._crx_cinhimbnkkaeohfgghhklpknlkffjgod") == "YouTube Music", "the YouTube Music web app");
        check(MediaApps.FriendlyName(@"C:\Program Files\Tools\coolplayer.exe") == "coolplayer", "an unknown program");
        check(MediaApps.FriendlyName("Contoso.Player_abc123!App") == "Player", "an unknown Store app");
        check(MediaApps.FriendlyName("") == "Media", "no app id");
        check(MediaApps.TrimSiteSuffix("Chrome", "Song - YouTube") == "Song" &&
              MediaApps.TrimSiteSuffix("Spotify.exe", "Song - YouTube") == "Song - YouTube", "trim a site from browser titles only");

        object a = new(), b = new(), c = new();
        check(SessionChoice.Choose([], null, null) is null, "no session");
        check(ReferenceEquals(SessionChoice.Choose([new(a, true, 1), new(b, true, 5)], a, b), a), "the system's playing session first");
        check(ReferenceEquals(SessionChoice.Choose([new(a, false, 1), new(b, true, 5)], a, b), b), "keep the followed player while it plays");
        check(ReferenceEquals(SessionChoice.Choose([new(a, false, 1), new(b, true, 5), new(c, true, 9)], a, null), c),
            "the most recently started player");
        check(ReferenceEquals(SessionChoice.Choose([new(a, false, 1), new(b, false, 5)], a, b), b), "keep a paused player");
        check(ReferenceEquals(SessionChoice.Choose([new(a, false, 1), new(b, false, 5)], b, null), b), "then the system's session");
        check(ReferenceEquals(SessionChoice.Choose([new(a, false, 1), new(b, false, 5)], null, c), a), "then the first session");
    }

    private static void Messages(Action<bool, string> check)
    {
        check(NowPlayingMessages.Clean(" a\u0000b\u0085\tc\nd  \ud800 ") == "a b c d \uFFFD", "clean display text");
        var long300 = new string('é', 300);
        check(Encoding.UTF8.GetByteCount(NowPlayingMessages.Clean(long300)) == 256, "bound text to 256 bytes");
        var emoji = NowPlayingMessages.Clean("a" + string.Concat(Enumerable.Repeat("🙂", 80)));
        check(Encoding.UTF8.GetByteCount(emoji) == 253 && !char.IsHighSurrogate(emoji[^1]), "never split a character");

        var now = new DateTimeOffset(2026, 12, 6, 12, 0, 0, TimeSpan.Zero);
        var song = FakeMedia.Song("Song", sampled: now.AddSeconds(-3));
        var built = NowPlayingMessages.Build(song, 7, true, true, now);
        check(Valid("now_playing", built), "now_playing matches the contract");
        check(built["state"] as string == "playing" && (long)built["positionMs"]! == 4000 && built["playbackRate"] is 1 &&
              built["applicationName"] as string == "Spotify" && built["hasArtwork"] is true,
            "a playing song with the position at send time");
        check(((string[])built["controls"]!).SequenceEqual(["play_pause", "next", "previous", "seek", "lyrics"]),
            "list the controls this player offers, lyrics when the display asks for them");
        check(!((string[])NowPlayingMessages.Build(song, 7, true, false, now)["controls"]!).Contains("lyrics"),
            "no lyrics control for a display without the lyrics view");
        var limited = song with { Controls = new MediaControls(true, false, false, false), Status = MediaStatus.Paused };
        var paused = NowPlayingMessages.Build(limited, 7, false, false, now);
        check(paused["state"] as string == "paused" && (long)paused["positionMs"]! == 1000 && paused["playbackRate"] is 0 &&
              ((string[])paused["controls"]!).SequenceEqual(["play_pause"]), "a paused song with only play/pause");
        check(NowPlayingMessages.AllControls.Length == 8 &&
              NowPlayingMessages.AllControls.SequenceEqual(["play_pause", "next", "previous", "seek", "like", "queue", "lyrics", "shuffle"]),
            "the controls enum of the contract addition");
        var stopped = NowPlayingMessages.Build(song with { Title = "", Artist = "" }, 8, false, true, now);
        check(Valid("now_playing", stopped) && stopped["state"] as string == "stopped" && stopped["contentIdentifier"] as string == "" &&
              ((string[])stopped["controls"]!).Length == 0, "a player with nothing loaded");
        var none = NowPlayingMessages.Build(null, 9, false, true, now);
        check(Valid("now_playing", none) && none["state"] as string == "unavailable" && none["applicationName"] as string == "",
            "no player");
        var huge = song with { Title = new string('"', 400), Artist = new string('\\', 400), Album = new string('x', 400),
            SourceId = new string('y', 400) };
        check(Valid("now_playing", NowPlayingMessages.Build(huge, 1, true, true, now)), "every text field at its limit");
        check(NowPlayingMessages.Build(song with { Album = "test ARTIST" }, 1, false, false, now)["album"] as string == "",
            "no \"Artist · Artist\"");

        check(NowPlayingMessages.ContentIdentifier(null) is null && NowPlayingMessages.ContentIdentifier(song with { Title = "" , Artist = "" }) == "",
            "content identifiers for no player and an empty player");
        check(NowPlayingMessages.ContentIdentifier(song) == NowPlayingMessages.ContentIdentifier(song with { PositionMs = 9 }) &&
              NowPlayingMessages.ContentIdentifier(song) != NowPlayingMessages.ContentIdentifier(song with { Title = "Other" }) &&
              NowPlayingMessages.ContentIdentifier(song) != NowPlayingMessages.ContentIdentifier(song with { SourceId = "Chrome" }),
            "one content identifier per player and song");
        check(NowPlayingMessages.Position(song with { SampledAt = now.AddHours(-1) }, now) == 200_000, "the position stops at the end");
        check(NowPlayingMessages.Position(song with { SampledAt = default(DateTimeOffset) }, now) == 1000, "no sample time: no guessing");

        var later = NowPlayingMessages.Build(song, 7, true, true, now.AddSeconds(5));
        check(!NowPlayingMessages.Changed(built, later, 5000), "a song playing on is not a change");
        var seeked = NowPlayingMessages.Build(song with { PositionMs = 60_000 }, 7, true, true, now.AddSeconds(5));
        check(NowPlayingMessages.Changed(built, seeked, 5000), "a seek is a change");
        check(NowPlayingMessages.Changed(built, NowPlayingMessages.Build(limited, 7, true, true, now), 0), "pause is a change");
        check(NowPlayingMessages.Changed(built, NowPlayingMessages.Build(song with { Controls = MediaControls.None }, 7, true, true, now), 0),
            "a change of controls is a change");

        check(MediaAction.Parse("spotify.play_pause") is { Kind: "play_pause" } &&
              MediaAction.Parse("spotify.seek.4294967295.86400000") is { Kind: "seek", Generation: uint.MaxValue, Value: 86400000 } &&
              MediaAction.Parse("spotify.lyrics.3") is { Kind: "lyrics", Generation: 3 } &&
              MediaAction.Parse("spotify.queue.3.12") is { Kind: "queue", Generation: 3, Value: 12 } &&
              MediaAction.Parse("spotify.like.9999999999") is { Kind: "stale" } &&
              MediaAction.Parse("spotify.seek.0.10") is null && MediaAction.Parse("spotify.play") is null &&
              MediaAction.Parse("spotify.seek.1.-5") is null, "player action ids");

        using var accepted = JsonDocument.Parse("""{"features":["now_playing_popup","now_playing_lyrics","Bad Name"],"artworkSide":480}""");
        var features = NowPlayingFeatures.Parse(accepted.RootElement);
        check(features is { Enabled: true, Lyrics: true, ArtworkSide: 480 } && !features.Features.Contains("Bad Name"),
            "read the display's now playing features");
        using var stock = JsonDocument.Parse("""{"capabilityVersion":24,"artworkSide":481}""");
        check(NowPlayingFeatures.Parse(stock.RootElement) is { Enabled: false, Lyrics: false, ArtworkSide: null },
            "stock firmware gets no now playing");
    }

    private static void Lyrics(Action<bool, string> check)
    {
        using (var stream = typeof(NowPlayingChecks).Assembly.GetManifestResourceStream("TextGlyphs.yaml")!)
        using (var reader = new StreamReader(stream))
        {
            var lines = reader.ReadToEnd().Split('\n').Where(line => line.StartsWith("- \"", StringComparison.Ordinal))
                .Select(line => JsonSerializer.Deserialize<string>(line[2..].TrimEnd('\r'))!).ToArray();
            check(lines.SequenceEqual(LyricsText.TextGlyphs), "the lyric glyphs match common/assets/text_glyphs.yaml");
        }
        check(LyricsText.Drawable("“Don’t” — stop…\tnow 🎵") == "\"Don't\" - stop... now", "make typographic marks plain");
        var cut = LyricsText.Cut(string.Join(' ', Enumerable.Repeat("word", 40)));
        check(Encoding.UTF8.GetByteCount(cut) <= 96 && cut.EndsWith('\u2026') && !cut.Contains("wor\u2026"), "cut a long line on a word");
        var synced = LyricsText.Prepare([new(3000, "Third"), new(1000, "First"), new(2000, ""), new(4000, "")], true);
        check(synced is { State: "ok", Synced: true } && synced.Lines.Select(l => l.T).SequenceEqual([1000, 2000, 3000]) &&
              synced.Lines[1].Text == "...", "synced lyrics in time order, a gap line kept, the end trimmed");
        var plain = LyricsText.Prepare([new(null, "One"), new(null, ""), new(null, "Two")], false);
        check(plain is { State: "ok", Synced: false } && plain.Lines.Count == 2, "plain lyrics skip blank lines");
        check(LyricsText.Prepare([new(1000, "君の名は"), new(2000, "夢の中")], true).State == "unsupported",
            "lyrics the fonts cannot draw");
        check(LyricsText.Prepare([new(null, "")], false).State == "none", "empty lyrics");
        var many = LyricsText.Prepare(Enumerable.Range(0, 500).Select(i => new LyricsLine(i * 1000, $"Line {i} " + new string('"', 110))), true);
        var frames = LyricsText.Frames(5, many);
        check(many.Lines.Count == 400 && frames.Sum(f => ((System.Collections.ICollection)f["lines"]!).Count) == 400 &&
              frames.All(f => Valid(LyricsText.MessageType, f) && EncodedSize(LyricsText.MessageType, f) <= 16384) &&
              frames.Select(f => (int)f["offset"]!).SequenceEqual(frames.Select((_, i) =>
                  frames.Take(i).Sum(x => ((System.Collections.ICollection)x["lines"]!).Count))),
            "lyrics frames fit the text limit, in order");
        check(Valid(LyricsText.MessageType, LyricsText.Frames(5, PreparedLyrics.None)[0]), "a \"none\" lyrics frame");
        var lrc = LyricsText.ParseLrc("[ar:x]\n[00:01.50]One\r\n[00:03.00][00:05.25]Two\nno stamp\n[01:00]Three");
        check(lrc.Select(l => (l.T, l.Text)).SequenceEqual([(1500, "One"), (3000, "Two"), (5250, "Two"), (60000, "Three")]),
            "parse LRC");
        check(EspDesktop.Core.Lrclib.Parse("""{"instrumental":true,"plainLyrics":"x"}"""u8) is null, "instrumental means none");
        check(EspDesktop.Core.Lrclib.Parse("""{"syncedLyrics":"[00:01.00]Hi","plainLyrics":"Hi"}"""u8) is { Synced: true, Lines.Count: 1 },
            "prefer synced lyrics");
        check(EspDesktop.Core.Lrclib.Parse("""{"syncedLyrics":null,"plainLyrics":"A\nB"}"""u8) is { Synced: false, Lines.Count: 2 },
            "fall back to plain lyrics");
        check(EspDesktop.Core.Lrclib.Parse("not json"u8) is null, "a broken answer means none");
        check(EspDesktop.Core.Lrclib.Query("Song & Dance", "Artist", "", 201_400) ==
              "artist_name=Artist&track_name=Song%20%26%20Dance&duration=201", "LRCLIB query");
    }

    private sealed class Recorder
    {
        public readonly List<(string Type, Dictionary<string, object?> Fields)> Messages = [];
        public readonly List<byte[]> Binary = [];
        public bool IconsBusy;
        public DateTimeOffset Now = new(2026, 12, 6, 12, 0, 0, TimeSpan.Zero);
        public readonly SemaphoreSlim Woken = new(0);
        public Task<bool> Send(string type, Dictionary<string, object?> fields)
        {
            if (!Valid(type, fields)) throw new InvalidOperationException("invalid " + type);
            lock (Messages) Messages.Add((type, new(fields)));
            return Task.FromResult(true);
        }
        public Task<bool> SendBinary(byte[] frame) { lock (Binary) Binary.Add(frame); return Task.FromResult(true); }
        public (string Type, Dictionary<string, object?> Fields)[] Take(string type)
        {
            lock (Messages)
            {
                var found = Messages.Where(m => m.Type == type).ToArray();
                Messages.RemoveAll(m => m.Type == type);
                return found;
            }
        }
        public void Clear() { lock (Messages) Messages.Clear(); lock (Binary) Binary.Clear(); }
    }

    private static async Task Service(Action<bool, string> check)
    {
        var media = new FakeMedia();
        var panel = new Recorder();
        using var accepted = JsonDocument.Parse("""{"features":["now_playing_popup","now_playing_lyrics"],"artworkSide":300}""");
        using var lifetime = new CancellationTokenSource(TimeSpan.FromSeconds(20));
        var service = new NowPlayingService(media, NowPlayingFeatures.Parse(accepted.RootElement), panel.Send, panel.SendBinary,
            () => panel.IconsBusy, () => panel.Woken.Release(), 8, 262144, 16384, () => panel.Now, lifetime.Token);
        async Task Settle()
        {
            while (await panel.Woken.WaitAsync(TimeSpan.FromMilliseconds(300), lifetime.Token)) await service.Pump();
        }
        JsonElement Panel(string json) => JsonDocument.Parse(json).RootElement.Clone();

        await service.Start();
        var first = panel.Take("now_playing");
        check(first is [{ Fields: var nothing }] && nothing["state"] as string == "unavailable" && (uint)nothing["generation"]! == 1,
            "start with \"nothing playing\"");

        media.Set(FakeMedia.Song("Song A", sampled: panel.Now));
        await service.Pump();
        await Settle();
        var withArt = panel.Take("now_playing");
        check(withArt.Length >= 1 && (uint)withArt[0].Fields["generation"]! == 2 && withArt[0].Fields["title"] as string == "Song A",
            "a new song is a new generation");
        var last = withArt[^1].Fields;
        check(last["hasArtwork"] is true && last["artworkSHA256"] as string == Hash(FakeMedia.Jpeg), "announce the cover");
        var begin = panel.Take("artwork.begin");
        check(begin is [{ Fields: var b }] && (int)b["byteLength"]! == FakeMedia.Jpeg.Length && b["sha256"] as string == Hash(FakeMedia.Jpeg) &&
              (uint)b["generation"]! == 2, "artwork.begin");
        check(media.ArtworkRequests == 1, "one cover request");

        await service.HandlePanelMessage(Panel("""{"type":"artwork.ack","generation":2,"nextOffset":0}"""));
        await service.HandlePanelMessage(Panel("""{"type":"artwork.ack","generation":2,"nextOffset":8}"""));
        check(panel.Binary.Count == 2 && panel.Binary[0].AsSpan(0, 4).SequenceEqual("ARTW"u8) &&
              BinaryPrimitives.ReadUInt32BigEndian(panel.Binary[0].AsSpan(4)) == 2 &&
              BinaryPrimitives.ReadUInt32BigEndian(panel.Binary[1].AsSpan(8)) == 8 &&
              panel.Binary.SelectMany(f => f[12..]).SequenceEqual(FakeMedia.Jpeg), "ARTW chunks, one per ack");
        await service.HandlePanelMessage(Panel("""{"type":"artwork.ack","generation":2,"nextOffset":3}"""));
        check(panel.Binary.Count == 2, "ignore an ack for the wrong offset");
        await service.HandlePanelMessage(Panel("""{"type":"artwork.ack","generation":2,"nextOffset":16}"""));
        check(panel.Take("artwork.end") is [{ Fields: var end }] && (uint)end["generation"]! == 2 && !service.Artwork.InFlight,
            "artwork.end after the last ack");
        panel.Clear();

        await service.Pump();
        check(panel.Take("now_playing").Length == 0, "nothing new: nothing sent");
        panel.Now += TimeSpan.FromSeconds(16);
        await service.Tick();
        var resync = panel.Take("now_playing");
        check(resync is [{ Fields: var r }] && (long)r["positionMs"]! == 17000 && !r.ContainsKey("artworkSHA256") &&
              panel.Take("artwork.begin").Length == 0, "resync the position every 15 s without resending the cover");

        await service.HandlePanelMessage(Panel("""{"type":"artwork.request","generation":2}"""));
        check(panel.Take("now_playing") is [{ Fields: var again }] && again["artworkSHA256"] is string &&
              panel.Take("artwork.begin").Length == 1, "artwork.request sends the cover again");
        panel.IconsBusy = true;
        await service.Artwork.YieldToIcons();
        check(panel.Take("artwork.abort") is [{ Fields: var parked }] && (uint)parked["generation"]! == 2 &&
              service.Artwork.DeferredGeneration == 2, "an app icon parks the cover");
        await service.Artwork.StartDeferred();
        check(panel.Take("artwork.begin").Length == 0, "the cover waits for the icons");
        panel.IconsBusy = false;
        await service.Artwork.StartDeferred();
        check(panel.Take("artwork.begin").Length == 1 && service.Artwork.Offset == 0, "the cover starts again from the beginning");
        panel.Now += TimeSpan.FromSeconds(13);
        await service.Artwork.CheckTimeout();
        check(panel.Take("artwork.abort").Length == 1 && !service.Artwork.InFlight, "a silent display times the cover out");
        panel.Clear();

        check(await service.Invoke("windows.test") is null, "other actions are not ours");
        check(await service.Invoke("spotify.play_pause") == "performed" && await service.Invoke("spotify.next") == "performed" &&
              await service.Invoke("spotify.previous") == "performed", "transport buttons");
        check(await service.Invoke("spotify.seek.2.30000") == "performed" && await service.Invoke("spotify.seek.1.30000") == "not_found" &&
              await service.Invoke("spotify.seek.2.300000") == "not_allowed", "seek only the song on screen, inside its length");
        lock (media.Commands)
            check(media.Commands.SequenceEqual([(MediaCommand.PlayPause, 0L), (MediaCommand.Next, 0L), (MediaCommand.Previous, 0L),
                (MediaCommand.Seek, 30000L)]), "run the commands on the player");
        check(await service.Invoke("spotify.like.2") == "not_allowed" && await service.Invoke("spotify.queue.2.0") == "not_found" &&
              await service.Invoke("spotify.bogus") == "not_allowed", "like and up next are not available on Windows");
        media.ControlResult = false;
        check(await service.Invoke("spotify.next") == "failed", "a player that refuses");
        media.ControlResult = true;

        panel.Clear();
        check(await service.Invoke("spotify.lyrics.2") == "performed", "lyrics are asked for");
        await Settle();
        var lyrics = panel.Take(LyricsText.MessageType);
        check(lyrics is [{ Fields: var l }] && l["state"] as string == "ok" && l["synced"] is true && (int)l["total"]! == 2 &&
              media.LyricsRequests == 1, "synced lyrics frames");
        check(await service.Invoke("spotify.lyrics.1") == "not_found", "no lyrics for an old song");

        media.Set(FakeMedia.Song("Song B", MediaStatus.Paused, art: null));
        await service.Pump();
        await Settle();
        var songB = panel.Take("now_playing");
        check(songB.Length == 1 && (uint)songB[0].Fields["generation"]! == 3 && songB[0].Fields["hasArtwork"] is false &&
              songB[0].Fields["state"] as string == "paused", "a song without a cover");
        media.Set(FakeMedia.Song("Song A", sampled: panel.Now));
        await service.Pump();
        await Settle();
        check(panel.Take("artwork.begin").Length == 1 && media.ArtworkRequests == 1, "a cover seen before comes from the cache");

        media.LyricsReply = null;
        panel.Clear();
        check(await service.Invoke("spotify.lyrics.4") == "performed", "lyrics for the new song");
        await Settle();
        check(panel.Take(LyricsText.MessageType) is [{ Fields: var noLyrics }] && noLyrics["state"] as string == "none",
            "no lyrics found");

        media.Set(null);
        await service.Pump();
        await Settle();
        check(panel.Take("now_playing") is [{ Fields: var gone }] && gone["state"] as string == "unavailable" &&
              (uint)gone["generation"]! == 5, "the player closed");
        check(await service.Invoke("spotify.play_pause") == "not_found", "no player to control");

        var stock = new NowPlayingService(media, NowPlayingFeatures.Parse(JsonDocument.Parse("{}").RootElement), panel.Send,
            panel.SendBinary, () => false, () => { }, 8, 262144, 16384, null, lifetime.Token);
        panel.Clear();
        await stock.Start();
        check(panel.Messages.Count == 0 && await stock.Invoke("spotify.play_pause") is null, "nothing for stock firmware");
    }

    private sealed class FakeLrclib(Func<HttpRequestMessage, HttpResponseMessage> answer) : HttpMessageHandler
    {
        public readonly List<HttpRequestMessage> Requests = [];
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Requests.Add(request);
            return Task.FromResult(answer(request));
        }
    }

    private static async Task Lrclib(Action<bool, string> check)
    {
        var status = HttpStatusCode.OK;
        var handler = new FakeLrclib(_ => status == HttpStatusCode.OK
            ? new(status) { Content = new StringContent("""{"syncedLyrics":"[00:01.00]Hello","plainLyrics":"Hello"}""") }
            : new(status));
        var now = DateTimeOffset.UtcNow;
        var lrclib = new EspDesktop.Core.Lrclib(new HttpMessageInvoker(handler), () => now);
        var answer = await lrclib.Get("Song", "Artist", "Album", 180_000, CancellationToken.None);
        var request = handler.Requests.Single();
        var agent = request.Headers.TryGetValues("User-Agent", out var values) ? string.Join(' ', values) : "";
        check(answer is { Synced: true } && request.RequestUri!.Host == "lrclib.net" &&
              request.RequestUri.Query.Contains("track_name=Song", StringComparison.Ordinal) &&
              agent.Contains("EspDesktop", StringComparison.Ordinal) &&
              !agent.Contains(Environment.UserName, StringComparison.OrdinalIgnoreCase) &&
              !agent.Contains(Environment.MachineName, StringComparison.OrdinalIgnoreCase), "LRCLIB request with a plain User-Agent");
        await lrclib.Get("Song", "Artist", "Album", 180_000, CancellationToken.None);
        check(handler.Requests.Count == 1, "lyrics are cached");
        status = HttpStatusCode.NotFound;
        check(await lrclib.Get("Other", "Artist", "", 0, CancellationToken.None) is null, "404 means none");
        status = HttpStatusCode.TooManyRequests;
        check(await lrclib.Get("Third", "Artist", "", 0, CancellationToken.None) is null, "429 means none");
        var count = handler.Requests.Count;
        check(await lrclib.Get("Fourth", "Artist", "", 0, CancellationToken.None) is null && handler.Requests.Count == count,
            "pause after 429");
        now += TimeSpan.FromMinutes(2);
        status = HttpStatusCode.OK;
        check(await lrclib.Get("Fourth", "Artist", "", 0, CancellationToken.None) is not null, "resume after the pause");
        check(await lrclib.Get("", "Artist", "", 0, CancellationToken.None) is null, "no title: no request");
    }
}
