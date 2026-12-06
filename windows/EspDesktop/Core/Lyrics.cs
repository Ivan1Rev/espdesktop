using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Reflection;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace EspDesktop.Core;

// Lyrics for the display's lyrics view, a port of the Linux companion's
// lyrics.py: only characters the panel's lyric fonts can draw
// (common/assets/text_glyphs.yaml), lines of at most 96 bytes cut on a word
// with "…", at most 400 lines, frames of at most 64 lines that each fit the
// 16,384-byte text-frame limit.

internal sealed record LyricsLine(int? T, string Text);

internal sealed record PreparedLyrics(string State, bool Synced, IReadOnlyList<LyricsLine> Lines)
{
    public static readonly PreparedLyrics None = new("none", false, []);
}

internal static class LyricsText
{
    public const string MessageType = "now_playing.lyrics";
    public const int MaximumLines = 400;
    public const int MaximumLineBytes = 96;
    public const int MaximumFrameLines = 64;
    public const int MaximumTimeMs = 86_400_000;
    public const string Placeholder = "...";
    private const string CutMark = "…";

    // Mirror of common/assets/text_glyphs.yaml (the tests compare them).
    public static readonly string[] TextGlyphs =
    [
        " ",
        "!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~",
        "¡¿ÀÁÂÃÄÅÆĄĂÇĆČĎĐÈÉÊËĘĚĞÌÍÎÏİĹĽŁŃŇÑÒÓÔÕÖŐØŔŘŚŞȘŠȚŤÙÚÛÜŮŰÝŹŻŽÞßàáâãäåæąăçćčďđèéêëęěğìíîïıĺľłńňñòóôõöőøŕřśşșšťțùúûüůűýźżžþÿ",
        "ЁЂЃЄЅІЇЈЉЊЋЌЎЏҐАБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмнопрстуфхцчшщъыьэюяёђѓєѕіїјљњћќўџґ",
        "ΑΆΒΓΔΕΈΖΗΉΘΙΊΪΚΛΜΝΞΟΌΠΡΣΤΥΎΫΦΧΨΩΏαάβγδεέζηήθιίϊΐκλμνξοόπρσςτυύϋΰφχψωώ",
        "—–…·°•€£¥¢µ¹²³¼½¾ªº«»‘’‚‛“”„′″‹›©®™¬¯±×÷",
    ];
    public static readonly IReadOnlySet<char> Glyphs = TextGlyphs.SelectMany(g => g).ToHashSet();

    // Typographic marks to plain ones.
    private static readonly Dictionary<char, string> Plain = new()
    {
        ['‘'] = "'", ['’'] = "'", ['‚'] = "'", ['‛'] = "'", ['′'] = "'", ['ʼ'] = "'",
        ['´'] = "'", ['`'] = "'",
        ['“'] = "\"", ['”'] = "\"", ['„'] = "\"", ['‟'] = "\"", ['″'] = "\"",
        ['‐'] = "-", ['‑'] = "-", ['‒'] = "-", ['–'] = "-", ['—'] = "-", ['―'] = "-",
        ['−'] = "-",
        ['…'] = "...",
    };
    private static readonly Regex Spaces = new(@"[\s   -​  　﻿]+", RegexOptions.CultureInvariant);

    private static int Letters(string text) => text.EnumerateRunes().Count(Rune.IsLetter);

    // Only what the fonts can draw: typographic marks made plain, the rest dropped, spaces collapsed.
    public static string Drawable(string text)
    {
        var safe = new StringBuilder(text.Length);
        for (var i = 0; i < text.Length; i++)
        {
            var c = text[i];
            if (char.IsHighSurrogate(c) && i + 1 < text.Length && char.IsLowSurrogate(text[i + 1]))
            {
                safe.Append(c).Append(text[++i]);
                continue;
            }
            safe.Append(char.IsSurrogate(c) || c <= '\u001f' || (c >= '\u007f' && c <= '\u009f') ? ' ' : c);
        }
        var normal = safe.ToString().Normalize(NormalizationForm.FormC);
        var plain = new StringBuilder(normal.Length);
        foreach (var c in normal) plain.Append(Plain.TryGetValue(c, out var replacement) ? replacement : c);
        var spaced = Spaces.Replace(plain.ToString(), " ");
        var kept = new string(spaced.Where(Glyphs.Contains).ToArray());
        return string.Join(' ', kept.Split(' ', StringSplitOptions.RemoveEmptyEntries));
    }

    // At most maximumBytes of UTF-8; a longer line ends at a word boundary with "…".
    public static string Cut(string text, int maximumBytes = MaximumLineBytes)
    {
        if (Encoding.UTF8.GetByteCount(text) <= maximumBytes) return text;
        var head = Protocol.Bound(text, maximumBytes - Encoding.UTF8.GetByteCount(CutMark));
        var space = head.LastIndexOf(' ');
        if (space >= head.Length / 2) head = head[..space];
        return head.TrimEnd(' ', ',', ';', ':', '-') + CutMark;
    }

    public static string CleanLine(string text)
    {
        var cleaned = Cut(Drawable(text));
        return cleaned.Any(char.IsLetterOrDigit) || Visible(cleaned) ? cleaned : Placeholder;
    }

    // Punctuation alone ("?!") is still something to show; dots and spaces are not.
    private static bool Visible(string text) => text.Any(c => !char.IsWhiteSpace(c) && c is not '.' and not '…');

    private static bool Readable(string original, string cleaned)
    {
        var letters = Letters(original);
        return letters == 0 || Letters(cleaned) * 2 >= letters;
    }

    public static PreparedLyrics Prepare(IEnumerable<LyricsLine> lines, bool synced)
    {
        var raw = lines.ToList();
        if (synced)
        {
            var timed = raw.Where(line => line.T is not null).ToList();
            if (timed.Count == 0) synced = false;
            else raw = timed.OrderBy(line => line.T).ToList(); // stable: equal times keep their order
        }
        var output = new List<LyricsLine>();
        var withLetters = 0;
        var readable = 0;
        foreach (var line in raw)
        {
            var cleaned = CleanLine(line.Text);
            if (Letters(line.Text) > 0)
            {
                withLetters++;
                if (Readable(line.Text, cleaned)) readable++;
            }
            if (!synced && cleaned == Placeholder) continue; // blank lines between verses of plain text
            output.Add(new(synced ? Math.Clamp(line.T ?? 0, 0, MaximumTimeMs) : null, cleaned));
        }
        if (withLetters == 0 || output.Count == 0) return PreparedLyrics.None;
        if (readable * 2 < withLetters) return new("unsupported", false, []);
        while (output.Count > 0 && output[^1].Text == Placeholder) output.RemoveAt(output.Count - 1);
        return new("ok", synced, output.Take(MaximumLines).ToArray());
    }

    public static Dictionary<string, object?> Answer(uint generation, string state) => new()
    {
        ["generation"] = generation, ["state"] = state, ["synced"] = false, ["total"] = 0, ["offset"] = 0,
        ["lines"] = Array.Empty<object>(),
    };

    // The now_playing.lyrics frames for one song, in order.
    public static List<Dictionary<string, object?>> Frames(uint generation, PreparedLyrics prepared,
        int maximumBytes = 16384)
    {
        if (prepared.State != "ok" || prepared.Lines.Count == 0)
            return [Answer(generation, prepared.State != "ok" ? prepared.State : "none")];
        var total = prepared.Lines.Count;
        var result = new List<Dictionary<string, object?>>();
        var offset = 0;
        while (offset < total)
        {
            var lines = new List<Dictionary<string, object?>>();
            var fields = new Dictionary<string, object?>
            {
                ["generation"] = generation, ["state"] = "ok", ["synced"] = prepared.Synced, ["total"] = total,
                ["offset"] = offset, ["lines"] = lines,
            };
            while (offset + lines.Count < total && lines.Count < MaximumFrameLines)
            {
                var line = prepared.Lines[offset + lines.Count];
                lines.Add(prepared.Synced
                    ? new() { ["t"] = line.T ?? 0, ["text"] = line.Text }
                    : new() { ["text"] = line.Text });
                if (Protocol.EncodedSize(MessageType, fields) > maximumBytes)
                {
                    lines.RemoveAt(lines.Count - 1);
                    break;
                }
            }
            if (lines.Count == 0) throw new InvalidOperationException("A lyrics line does not fit a text frame.");
            result.Add(fields);
            offset += lines.Count;
        }
        return result;
    }

    private static readonly Regex Stamp = new(@"\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\]", RegexOptions.CultureInvariant);

    // LRC text ("[mm:ss.xx] words", several stamps per line allowed).
    public static List<LyricsLine> ParseLrc(string text)
    {
        var output = new List<LyricsLine>();
        foreach (var row in text.Split('\n'))
        {
            var line = row.TrimEnd('\r');
            var stamps = Stamp.Matches(line).ToList();
            if (stamps.Count == 0 || stamps[0].Index != 0) continue;
            var words = line[(stamps[^1].Index + stamps[^1].Length)..].Trim();
            foreach (var match in stamps)
            {
                var fraction = match.Groups[3].Success ? match.Groups[3].Value : "0";
                var ms = int.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture) * 60000 +
                    int.Parse(match.Groups[2].Value, CultureInfo.InvariantCulture) * 1000 +
                    int.Parse(fraction.PadRight(3, '0')[..3], CultureInfo.InvariantCulture);
                output.Add(new(ms, words));
            }
        }
        return output.OrderBy(line => line.T ?? 0).ToList();
    }
}

// LRCLIB (https://lrclib.net), free and without a key. One request per song,
// cached; a 429 pauses requests; every failure just means "no lyrics".
internal sealed class Lrclib(HttpMessageInvoker http, Func<DateTimeOffset>? clock = null, string endpoint = Lrclib.Endpoint)
{
    public const string Endpoint = "https://lrclib.net/api/get";
    private const int CacheEntries = 20;
    private const int MaximumResponseBytes = 1024 * 1024;
    private const int MaximumPlainLines = 600;
    private static readonly TimeSpan Timeout = TimeSpan.FromSeconds(6);
    private static readonly TimeSpan Pause = TimeSpan.FromSeconds(60);

    public static readonly Lrclib Shared = new(new HttpClient(new SocketsHttpHandler
    {
        UseCookies = false,
        AllowAutoRedirect = true,
        MaxAutomaticRedirections = 3,
        AutomaticDecompression = DecompressionMethods.All,
    }));

    // Descriptive and without personal data, as LRCLIB asks.
    public static string UserAgent
    {
        get
        {
            var version = typeof(Lrclib).Assembly.GetName().Version;
            var text = version is null ? "0" : $"{version.Major}.{version.Minor}.{Math.Max(0, version.Build)}";
            return $"EspDesktop-Windows-Companion/{text} (+https://github.com/jtenniswood/espdesktop)";
        }
    }

    private readonly Func<DateTimeOffset> now = clock ?? (() => DateTimeOffset.UtcNow);
    private readonly LinkedList<(string Key, LyricsAnswer? Answer)> cache = new();
    private readonly object gate = new();
    private DateTimeOffset pausedUntil;

    public static string CacheKey(string title, string artist, string album, double durationMs) =>
        $"{artist}\u001f{title}\u001f{album}\u001f{Math.Round(Math.Max(0, durationMs) / 1000)}";

    public static string Query(string title, string artist, string album, double durationMs)
    {
        var parts = new List<string>
        {
            "artist_name=" + Uri.EscapeDataString(artist),
            "track_name=" + Uri.EscapeDataString(title),
        };
        if (album.Length > 0) parts.Add("album_name=" + Uri.EscapeDataString(album));
        if (durationMs > 0)
            parts.Add("duration=" + Math.Round(durationMs / 1000).ToString(CultureInfo.InvariantCulture));
        return string.Join('&', parts);
    }

    public async Task<LyricsAnswer?> Get(string title, string artist, string album, double durationMs, CancellationToken token)
    {
        if (title.Length == 0 || artist.Length == 0) return null;
        var key = CacheKey(title, artist, album, durationMs);
        lock (gate)
        {
            for (var node = cache.First; node is not null; node = node.Next)
                if (node.Value.Key == key)
                {
                    cache.Remove(node);
                    cache.AddLast(node);
                    return node.Value.Answer;
                }
            if (now() < pausedUntil) return null;
        }
        var (answer, remember) = await Fetch(title, artist, album, durationMs, token).ConfigureAwait(false);
        if (remember)
            lock (gate)
            {
                cache.AddLast((key, answer));
                while (cache.Count > CacheEntries) cache.RemoveFirst();
            }
        return answer;
    }

    // remember: false for failures worth trying again later (network, 5xx, 429).
    private async Task<(LyricsAnswer? Answer, bool Remember)> Fetch(string title, string artist, string album,
        double durationMs, CancellationToken token)
    {
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(Timeout);
        try
        {
            using var request = new HttpRequestMessage(HttpMethod.Get, endpoint + "?" + Query(title, artist, album, durationMs));
            request.Headers.TryAddWithoutValidation("User-Agent", UserAgent);
            request.Headers.TryAddWithoutValidation("Lrclib-Client", UserAgent);
            request.Headers.Accept.ParseAdd("application/json");
            using var response = await http.SendAsync(request, deadline.Token).ConfigureAwait(false);
            if (response.StatusCode == HttpStatusCode.NotFound) return (null, true);
            if (response.StatusCode == HttpStatusCode.TooManyRequests)
            {
                var wait = response.Headers.RetryAfter?.Delta is { } delta && delta > TimeSpan.Zero
                    ? TimeSpan.FromSeconds(Math.Min(delta.TotalSeconds, 3600)) : Pause;
                lock (gate) pausedUntil = now() + wait;
                return (null, false);
            }
            if (response.StatusCode != HttpStatusCode.OK) return (null, false);
            if (response.Content.Headers.ContentLength > MaximumResponseBytes) return (null, false);
            await using var stream = await response.Content.ReadAsStreamAsync(deadline.Token).ConfigureAwait(false);
            var buffer = new byte[MaximumResponseBytes + 1];
            var used = 0;
            int read;
            while (used < buffer.Length && (read = await stream.ReadAsync(buffer.AsMemory(used), deadline.Token).ConfigureAwait(false)) > 0)
                used += read;
            if (used > MaximumResponseBytes) return (null, false);
            return (Parse(buffer.AsSpan(0, used)), true);
        }
        catch (Exception e) when (e is HttpRequestException or OperationCanceledException or IOException or
            InvalidOperationException or JsonException)
        {
            token.ThrowIfCancellationRequested();
            return (null, false);
        }
    }

    // An /api/get answer: synced lyrics first, then plain; instrumental means none.
    public static LyricsAnswer? Parse(ReadOnlySpan<byte> json)
    {
        try
        {
            var reader = new Utf8JsonReader(json, new JsonReaderOptions { MaxDepth = 8 });
            using var document = JsonDocument.ParseValue(ref reader);
            var body = document.RootElement;
            if (body.ValueKind != JsonValueKind.Object) return null;
            if (body.TryGetProperty("instrumental", out var instrumental) && instrumental.ValueKind == JsonValueKind.True)
                return null;
            if (body.TryGetProperty("syncedLyrics", out var synced) && synced.ValueKind == JsonValueKind.String &&
                synced.GetString() is { } lrc && lrc.Trim().Length > 0)
            {
                var lines = LyricsText.ParseLrc(lrc);
                if (lines.Count > 0) return new(true, lines);
            }
            if (body.TryGetProperty("plainLyrics", out var plain) && plain.ValueKind == JsonValueKind.String &&
                plain.GetString() is { } text && text.Trim().Length > 0)
                return new(false, text.Split('\n').Take(MaximumPlainLines)
                    .Select(row => new LyricsLine(null, row.TrimEnd('\r'))).ToArray());
            return null;
        }
        catch (JsonException) { return null; }
    }
}
