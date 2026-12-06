using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace EspDesktop.Core;

// Now playing for the display's Music widget and player (custom firmware that
// lists "now_playing_popup" in auth.accepted). The wire format mirrors the
// Linux companion (linux/espdesktop_companion/now_playing.py): now_playing,
// artwork.* with ARTW binary chunks, now_playing.lyrics, and the panel's
// spotify.* action ids, which the panel uses for every player.
// Everything here is plain logic so the tests can run it on any OS; the
// Windows media session reader lives in WindowsMedia.cs.

internal enum MediaStatus { Stopped, Paused, Playing }

internal enum MediaCommand { PlayPause, Next, Previous, Seek }

internal sealed record MediaControls(bool PlayPause, bool Next, bool Previous, bool Seek)
{
    public static readonly MediaControls None = new(false, false, false, false);
}

// One reading of the chosen player. SourceId is the Windows app id
// (SourceAppUserModelId); PositionMs was sampled at SampledAt; ArtworkKey names
// the current cover (null when the player gives none).
internal sealed record MediaSnapshot(
    string SourceId,
    string Title,
    string Artist,
    string Album,
    MediaStatus Status,
    double PositionMs,
    double DurationMs,
    DateTimeOffset? SampledAt,
    double PlaybackRate,
    MediaControls Controls,
    string? ArtworkKey);

internal sealed record LyricsAnswer(bool Synced, IReadOnlyList<LyricsLine> Lines);

internal interface INowPlayingSource
{
    // Raised from any thread after Current changed (or might have).
    event Action? Changed;
    // null: no player (or the feature is switched off).
    MediaSnapshot? Current { get; }
    // The cover named by key as a baseline JPEG, side x side, at most
    // maximumBytes; null when it is gone or cannot be made.
    Task<byte[]?> Artwork(string key, int side, int maximumBytes, CancellationToken token);
    Task<bool> Control(MediaCommand command, long positionMs, CancellationToken token);
    // null: no lyrics (none found, or the lookup failed).
    Task<LyricsAnswer?> Lyrics(string title, string artist, string album, double durationMs, CancellationToken token) =>
        Lrclib.Shared.Get(title, artist, album, durationMs, token);
}

// The optional auth.accepted fields of the custom firmware.
internal sealed record NowPlayingFeatures(IReadOnlySet<string> Features, int? ArtworkSide)
{
    public const string Popup = "now_playing_popup";
    public const string LyricsFeature = "now_playing_lyrics";
    public const int MinimumSide = 64;
    public const int MaximumSide = 480;
    public bool Enabled => Features.Contains(Popup);
    public bool Lyrics => Enabled && Features.Contains(LyricsFeature);
    private static readonly Regex Name = new(@"\A[a-z0-9][a-z0-9._-]{0,31}\z", RegexOptions.CultureInvariant);

    // Anything malformed counts as absent, as on Linux.
    public static NowPlayingFeatures Parse(JsonElement accepted)
    {
        var features = new HashSet<string>(StringComparer.Ordinal);
        if (accepted.ValueKind == JsonValueKind.Object &&
            accepted.TryGetProperty("features", out var list) && list.ValueKind == JsonValueKind.Array &&
            list.GetArrayLength() <= 16)
            foreach (var item in list.EnumerateArray())
                if (item.ValueKind == JsonValueKind.String && item.GetString() is { } name && Name.IsMatch(name))
                    features.Add(name);
        int? side = null;
        if (accepted.ValueKind == JsonValueKind.Object &&
            accepted.TryGetProperty("artworkSide", out var value) && value.ValueKind == JsonValueKind.Number &&
            value.TryGetInt32(out var number) && number is >= MinimumSide and <= MaximumSide)
            side = number;
        return new(features, side);
    }
}

internal static class MediaApps
{
    // Desktop players by a distinctive part of their app id (lower case).
    private static readonly (string Part, string Name)[] Players =
    [
        ("spotify", "Spotify"),
        ("applemusic", "Apple Music"),
        ("apple.music", "Apple Music"),
        ("itunes", "iTunes"),
        ("tidal", "Tidal"),
        ("deezer", "Deezer"),
        ("amazonmusic", "Amazon Music"),
        ("amazon music", "Amazon Music"),
        ("soundcloud", "SoundCloud"),
        ("youtubemusic", "YouTube Music"),
        ("youtube music", "YouTube Music"),
        ("cider", "Cider"),
        ("microsoft.zunemusic", "Media Player"),
        ("microsoft.zunevideo", "Movies & TV"),
        ("vlc", "VLC"),
        ("foobar2000", "foobar2000"),
        ("musicbee", "MusicBee"),
        ("aimp", "AIMP"),
        ("winamp", "Winamp"),
        ("plex", "Plex"),
        ("pandora", "Pandora"),
    ];

    private static readonly (string Part, string Name)[] BrowserIds =
    [
        ("msedge", "Edge"),
        ("chrome", "Chrome"),
        ("firefox", "Firefox"),
        ("308046b0af4a39cb", "Firefox"), // Firefox's own app id
        ("6f193ccc56814779", "Firefox"), // Firefox Developer Edition
        ("brave", "Brave"),
        ("opera", "Opera"),
        ("vivaldi", "Vivaldi"),
        ("thebrowsercompany.arc", "Arc"),
    ];

    // Chromium installed web apps: <browser>._crx_<extension id>.
    private static readonly Dictionary<string, string> WebApps = new(StringComparer.OrdinalIgnoreCase)
    {
        ["cinhimbnkkaeohfgghhklpknlkffjgod"] = "YouTube Music",
        ["agimnkijcaahngcdmfeangaknmldooml"] = "YouTube",
        ["pjibgclleladliembfgfagdaldikeohf"] = "Spotify",
    };

    // Sites a browser tab may name in the title, artist or album.
    private static readonly (string Marker, string Name)[] Sites =
    [
        ("music.youtube.com", "YouTube Music"),
        ("youtube music", "YouTube Music"),
        ("soundcloud", "SoundCloud"),
        ("open.spotify.com", "Spotify"),
        ("music.apple.com", "Apple Music"),
        ("apple music", "Apple Music"),
        ("tidal.com", "Tidal"),
        ("deezer.com", "Deezer"),
        ("bandcamp", "Bandcamp"),
        ("twitch.tv", "Twitch"),
        ("youtube.com", "YouTube"),
        ("youtu.be", "YouTube"),
        ("- youtube", "YouTube"),
    ];

    private static readonly string[] SiteSuffixes =
    [
        " - YouTube Music", " - YouTube", " | Free Listening on SoundCloud", " | Listen online for free on SoundCloud",
        " on SoundCloud", " | Spotify", " on Apple Music", " - Apple Music",
    ];

    public static string? BrowserName(string sourceId)
    {
        var id = sourceId.ToLowerInvariant();
        foreach (var (part, name) in BrowserIds)
            if (id.Contains(part, StringComparison.Ordinal)) return name;
        return IsFirefoxInstallHash(sourceId) ? "Firefox" : null;
    }

    // Firefox names itself by a 16-digit hash of its install folder.
    private static bool IsFirefoxInstallHash(string id) => id.Length == 16 && id.All(Uri.IsHexDigit);

    // What the player shows as the source: the app's name, the site for a
    // browser tab whose text names it, or the browser's name.
    public static string FriendlyName(string sourceId, string title = "", string artist = "", string album = "")
    {
        var id = sourceId.Trim();
        var lower = id.ToLowerInvariant();
        var crx = lower.IndexOf("_crx_", StringComparison.Ordinal);
        if (crx >= 0)
        {
            var app = id[(crx + 5)..].Split('!', '.', '_')[0];
            if (WebApps.TryGetValue(app, out var webApp)) return webApp;
        }
        var browser = BrowserName(id);
        if (browser is null)
        {
            foreach (var (part, name) in Players)
                if (lower.Contains(part, StringComparison.Ordinal)) return name;
            return Fallback(id);
        }
        var text = $"{title}\n{artist}\n{album}".ToLowerInvariant();
        foreach (var (marker, name) in Sites)
            if (text.Contains(marker, StringComparison.Ordinal)) return name;
        return browser;
    }

    // A browser tab without media metadata shows its page title: drop the
    // site's suffix ("Song - YouTube" -> "Song").
    public static string TrimSiteSuffix(string sourceId, string title)
    {
        if (BrowserName(sourceId) is null) return title;
        foreach (var suffix in SiteSuffixes)
            if (title.Length > suffix.Length && title.EndsWith(suffix, StringComparison.OrdinalIgnoreCase))
                return title[..^suffix.Length].TrimEnd();
        return title;
    }

    // Unknown apps: "Company.App_hash!App" -> "App", "C:\...\player.exe" -> "player".
    private static string Fallback(string id)
    {
        var name = id.Split('!')[0];
        name = name.Replace('/', '\\');
        name = name[(name.LastIndexOf('\\') + 1)..];
        if (name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) name = name[..^4];
        var underscore = name.IndexOf('_');
        if (underscore > 0) name = name[..underscore];
        var dot = name.LastIndexOf('.');
        if (dot >= 0 && dot < name.Length - 1) name = name[(dot + 1)..];
        name = NowPlayingMessages.Clean(name, 64);
        return name.Length > 0 ? name : "Media";
    }
}

// Which media session the display follows.
internal sealed record SessionCandidate(object Key, bool Playing, long StartedPlaying);

internal static class SessionChoice
{
    // 1. the system's current session when it plays; 2. the one followed so
    // far when it plays; 3. the session that most recently started playing;
    // 4. nothing plays: keep the one followed so far (paused); 5. the
    // system's current session; 6. the first one.
    public static object? Choose(IReadOnlyList<SessionCandidate> sessions, object? systemCurrent, object? previous)
    {
        if (sessions.Count == 0) return null;
        SessionCandidate? Find(object? key) => key is null ? null : sessions.FirstOrDefault(s => ReferenceEquals(s.Key, key));
        if (Find(systemCurrent) is { Playing: true } current) return current.Key;
        if (Find(previous) is { Playing: true } kept) return kept.Key;
        var playing = sessions.Where(s => s.Playing).MaxBy(s => s.StartedPlaying);
        if (playing is not null) return playing.Key;
        if (Find(previous) is { } paused) return paused.Key;
        if (Find(systemCurrent) is { } system) return system.Key;
        return sessions[0].Key;
    }
}

internal static class NowPlayingMessages
{
    public const int TextBytes = 256;
    public const double MaximumDurationMs = 86_400_000;
    public static readonly string[] AllControls = ["play_pause", "next", "previous", "seek", "like", "queue", "lyrics", "shuffle"];

    // Display text: no control characters or lone surrogates, single spaces,
    // at most maximumBytes of UTF-8 without splitting a character.
    public static string Clean(string? value, int maximumBytes = TextBytes)
    {
        if (string.IsNullOrEmpty(value)) return "";
        var text = new StringBuilder(value.Length);
        for (var i = 0; i < value.Length; i++)
        {
            var c = value[i];
            if (char.IsHighSurrogate(c) && i + 1 < value.Length && char.IsLowSurrogate(value[i + 1]))
            {
                text.Append(c).Append(value[++i]);
                continue;
            }
            if (char.IsSurrogate(c)) text.Append('\uFFFD');
            else if (c <= '\u001f' || (c >= '\u007f' && c <= '\u009f')) text.Append(' ');
            else text.Append(c);
        }
        var single = string.Join(' ', text.ToString().Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries));
        return Protocol.Bound(single, maximumBytes).TrimEnd();
    }

    // Title, artist and album as the player shows them ("Artist · Album").
    public static (string Title, string Artist, string Album) Presentation(MediaSnapshot snapshot)
    {
        var title = Clean(MediaApps.TrimSiteSuffix(snapshot.SourceId, snapshot.Title ?? ""));
        var artist = Clean(snapshot.Artist);
        var album = Clean(snapshot.Album);
        if (album.Length > 0 && string.Equals(album, artist, StringComparison.OrdinalIgnoreCase))
            album = ""; // podcasts often report the show as both
        return (title, artist, album);
    }

    public static bool HasTrack(MediaSnapshot? snapshot) =>
        snapshot is not null && (Clean(snapshot.Title).Length > 0 || Clean(snapshot.Artist).Length > 0);

    // null: no player; "": a player with nothing loaded; otherwise one id per
    // player and song (the generation changes with it).
    public static string? ContentIdentifier(MediaSnapshot? snapshot)
    {
        if (snapshot is null) return null;
        if (!HasTrack(snapshot)) return "";
        var (title, artist, album) = Presentation(snapshot);
        return "windows:" + Protocol.Hash($"{snapshot.SourceId}\u001f{title}\u001f{artist}\u001f{album}")[..32];
    }

    public static double Position(MediaSnapshot snapshot, DateTimeOffset now)
    {
        var position = snapshot.PositionMs;
        if (snapshot.Status == MediaStatus.Playing && snapshot.SampledAt is { } sampled && sampled.Year > 1601)
            position += Math.Max(0, (now - sampled).TotalMilliseconds) * Math.Max(0, snapshot.PlaybackRate);
        var limit = snapshot.DurationMs > 0 ? Math.Min(snapshot.DurationMs, MaximumDurationMs) : MaximumDurationMs;
        return Math.Clamp(position, 0, limit);
    }

    public static string[] Controls(MediaSnapshot? snapshot, bool lyrics)
    {
        if (!HasTrack(snapshot)) return [];
        var controls = new List<string>();
        var c = snapshot!.Controls;
        if (c.PlayPause) controls.Add("play_pause");
        if (c.Next) controls.Add("next");
        if (c.Previous) controls.Add("previous");
        if (c.Seek && snapshot.DurationMs > 0) controls.Add("seek");
        var (title, artist, _) = Presentation(snapshot);
        if (lyrics && title.Length > 0 && artist.Length > 0) controls.Add("lyrics");
        return controls.ToArray();
    }

    // now_playing fields without artworkSHA256 (the artwork transfer decides it).
    public static Dictionary<string, object?> Build(MediaSnapshot? snapshot, uint generation, bool hasArtwork,
        bool lyrics, DateTimeOffset now)
    {
        var name = snapshot is null ? "" : Clean(MediaApps.FriendlyName(snapshot.SourceId, snapshot.Title, snapshot.Artist, snapshot.Album));
        var fields = new Dictionary<string, object?>
        {
            ["generation"] = generation,
            ["applicationIdentifier"] = snapshot is null ? "" : Protocol.Bound(Clean(snapshot.SourceId, 1024), TextBytes),
            ["applicationName"] = name,
        };
        if (!HasTrack(snapshot))
        {
            fields["contentIdentifier"] = "";
            fields["title"] = "";
            fields["artist"] = "";
            fields["album"] = "";
            fields["state"] = snapshot is null ? "unavailable" : "stopped";
            fields["durationMs"] = 0L;
            fields["positionMs"] = 0L;
            fields["playbackRate"] = 0;
            fields["hasArtwork"] = false;
            fields["controls"] = Array.Empty<string>();
            return fields;
        }
        var (title, artist, album) = Presentation(snapshot!);
        var playing = snapshot!.Status == MediaStatus.Playing;
        fields["contentIdentifier"] = ContentIdentifier(snapshot);
        fields["title"] = title;
        fields["artist"] = artist;
        fields["album"] = album;
        fields["state"] = playing ? "playing" : "paused";
        fields["durationMs"] = (long)Math.Round(Math.Clamp(snapshot.DurationMs, 0, MaximumDurationMs));
        fields["positionMs"] = (long)Math.Round(Position(snapshot, now));
        fields["playbackRate"] = playing ? 1 : 0;
        fields["hasArtwork"] = hasArtwork;
        fields["controls"] = Controls(snapshot, lyrics);
        return fields;
    }

    // Seek-bar drift that counts as a change (the panel interpolates between messages).
    public const double SeekThresholdMs = 1500;

    public static bool Changed(Dictionary<string, object?>? last, Dictionary<string, object?> built, double elapsedMs)
    {
        if (last is null) return true;
        foreach (var key in built.Keys.Union(last.Keys))
        {
            if (key == "positionMs") continue;
            last.TryGetValue(key, out var a);
            built.TryGetValue(key, out var b);
            if (!SameValue(a, b)) return true;
        }
        var lastPosition = Convert.ToDouble(last["positionMs"], CultureInfo.InvariantCulture);
        var rate = Convert.ToDouble(last["playbackRate"], CultureInfo.InvariantCulture);
        var expected = lastPosition + elapsedMs * rate;
        var duration = Convert.ToDouble(last["durationMs"], CultureInfo.InvariantCulture);
        if (duration > 0) expected = Math.Min(expected, duration);
        return Math.Abs(Convert.ToDouble(built["positionMs"], CultureInfo.InvariantCulture) - expected) > SeekThresholdMs;
    }

    private static bool SameValue(object? a, object? b) => (a, b) switch
    {
        (string[] x, string[] y) => x.SequenceEqual(y),
        (null, null) => true,
        (null, _) or (_, null) => false,
        _ => a.Equals(b),
    };
}

// The panel's player buttons. The firmware keeps the spotify.* names for every player.
internal sealed record MediaAction(string Kind, uint Generation = 0, long Value = 0)
{
    private static readonly Regex Pattern = new(
        @"\Aspotify\.(?:" +
        @"(?<transport>play_pause|next|previous)" +
        @"|(?<like>like|unlike)\.(?<likeGeneration>[1-9][0-9]{0,9})" +
        @"|queue\.(?<queueGeneration>[1-9][0-9]{0,9})\.(?<index>0|[1-9][0-9]?)" +
        @"|seek\.(?<seekGeneration>[1-9][0-9]{0,9})\.(?<seekMs>0|[1-9][0-9]{0,7})" +
        @"|lyrics\.(?<lyricsGeneration>[1-9][0-9]{0,9})" +
        @")\z", RegexOptions.CultureInvariant);

    public const string Prefix = "spotify.";

    // null: not a well-formed player action.
    public static MediaAction? Parse(string id)
    {
        var match = Pattern.Match(id);
        if (!match.Success) return null;
        static uint? Generation(Group group) =>
            ulong.TryParse(group.Value, NumberStyles.None, CultureInfo.InvariantCulture, out var value) && value <= uint.MaxValue
                ? (uint)value : null;
        if (match.Groups["transport"].Success) return new(match.Groups["transport"].Value);
        if (match.Groups["like"].Success)
            return Generation(match.Groups["likeGeneration"]) is { } g ? new(match.Groups["like"].Value, g) : new("stale");
        if (match.Groups["queueGeneration"].Success)
            return Generation(match.Groups["queueGeneration"]) is { } q
                ? new("queue", q, long.Parse(match.Groups["index"].Value, CultureInfo.InvariantCulture)) : new("stale");
        if (match.Groups["seekGeneration"].Success)
            return Generation(match.Groups["seekGeneration"]) is { } s
                ? new("seek", s, long.Parse(match.Groups["seekMs"].Value, CultureInfo.InvariantCulture)) : new("stale");
        return Generation(match.Groups["lyricsGeneration"]) is { } l ? new("lyrics", l) : new("stale");
    }
}
