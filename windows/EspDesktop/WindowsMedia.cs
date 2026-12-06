using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.WindowsRuntime;
using EspDesktop.Core;
using Windows.Foundation;
using Windows.Graphics.Imaging;
using Windows.Media.Control;
using Windows.Storage.Streams;
using Session = Windows.Media.Control.GlobalSystemMediaTransportControlsSession;
using SessionManager = Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager;
using Status = Windows.Media.Control.GlobalSystemMediaTransportControlsSessionPlaybackStatus;

namespace EspDesktop;

// What Windows itself shows in the volume flyout's media controls (the Global
// System Media Transport Controls): Spotify, Apple Music, Media Player, VLC,
// iTunes, and browser tabs playing SoundCloud, YouTube Music and other sites.
// Reads the chosen session for the display's Music widget and runs its
// play/pause, next, previous and seek buttons.
internal sealed class WindowsMedia : INowPlayingSource, IDisposable
{
    private const int MaximumThumbnailBytes = 2 * 1024 * 1024;
    private const int MaximumImageSide = 8192;
    private const long MaximumImagePixels = 4096L * 4096L;
    private const int ThumbnailCacheEntries = 4;
    private static readonly int[] JpegQualities = [85, 75, 65, 55, 45, 35];

    private readonly object gate = new();
    private readonly Dictionary<Session, Tracked> sessions = [];
    private readonly LinkedList<(string Key, byte[] Bytes)> thumbnails = new();
    private SessionManager? manager;
    private Task? starting;
    private System.Threading.Timer? poll;
    private bool enabled, refreshing, dirty, disposed;
    private Session? chosen;
    private bool chosenPropertiesDirty = true, pollDue;
    private GlobalSystemMediaTransportControlsSessionMediaProperties? properties;
    private string? thumbnailKey;
    private MediaSnapshot? current;

    private sealed class Tracked(Session session)
    {
        public Session Session { get; } = session;
        public bool Playing { get; set; }
        public long StartedPlaying { get; set; }
        public MediaStatus LastStatus { get; set; } = MediaStatus.Paused;
        public TypedEventHandler<Session, MediaPropertiesChangedEventArgs>? Properties { get; set; }
        public TypedEventHandler<Session, PlaybackInfoChangedEventArgs>? Playback { get; set; }
        public TypedEventHandler<Session, TimelinePropertiesChangedEventArgs>? Timeline { get; set; }
    }

    public event Action? Changed;

    public MediaSnapshot? Current
    {
        get { lock (gate) return current; }
    }

    // Settings switch "Show what's playing on the display".
    public void SetEnabled(bool value)
    {
        lock (gate)
        {
            if (disposed || enabled == value) return;
            enabled = value;
        }
        if (value) Start();
        else Stop();
    }

    private void Start()
    {
        lock (gate)
        {
            if (starting is not null || manager is not null) return;
            starting = Task.Run(async () =>
            {
                try
                {
                    var requested = await SessionManager.RequestAsync();
                    lock (gate)
                    {
                        if (!enabled || disposed) return;
                        manager = requested;
                        manager.SessionsChanged += OnSessionsChanged;
                        manager.CurrentSessionChanged += OnCurrentSessionChanged;
                        // A safety net for players that skip an event.
                        poll = new System.Threading.Timer(_ => Poll(), null, TimeSpan.FromSeconds(5), TimeSpan.FromSeconds(5));
                    }
                    Kick();
                }
                catch (Exception e) when (e is COMException or UnauthorizedAccessException or InvalidOperationException)
                {
                    // No media session manager (old Windows, or the service is off): nothing to show.
                }
                finally
                {
                    lock (gate) starting = null;
                }
            });
        }
    }

    private void Stop()
    {
        lock (gate)
        {
            poll?.Dispose();
            poll = null;
            if (manager is not null)
            {
                manager.SessionsChanged -= OnSessionsChanged;
                manager.CurrentSessionChanged -= OnCurrentSessionChanged;
                manager = null;
            }
            foreach (var tracked in sessions.Values) Unsubscribe(tracked);
            sessions.Clear();
            chosen = null;
            properties = null;
            thumbnailKey = null;
            thumbnails.Clear();
            if (current is null) return;
            current = null;
        }
        Changed?.Invoke();
    }

    public void Dispose()
    {
        Stop();
        lock (gate) disposed = true;
    }

    private void Poll()
    {
        lock (gate) pollDue = true;
        Kick();
    }

    private void OnSessionsChanged(SessionManager sender, SessionsChangedEventArgs args) => Kick();
    private void OnCurrentSessionChanged(SessionManager sender, CurrentSessionChangedEventArgs args) => Kick();

    // Coalesce bursts of events into one refresh at a time.
    private void Kick()
    {
        lock (gate)
        {
            if (!enabled || disposed || manager is null) return;
            if (refreshing) { dirty = true; return; }
            refreshing = true;
        }
        _ = Task.Run(async () =>
        {
            var changed = false;
            while (true)
            {
                try { changed |= await Refresh(); }
                catch (Exception e) when (e is COMException or InvalidOperationException or ObjectDisposedException or
                    UnauthorizedAccessException or IOException or ArgumentException)
                {
                    // A player that closed mid-read: the next event or poll catches up.
                }
                lock (gate)
                {
                    if (!dirty) { refreshing = false; break; }
                    dirty = false;
                }
            }
            if (changed) Changed?.Invoke();
        });
    }

    private async Task<bool> Refresh()
    {
        SessionManager? source;
        lock (gate) source = manager;
        if (source is null) return false;
        var list = source.GetSessions();
        // Match by object first; the app id is a fallback in case Windows
        // hands out a new wrapper for the same session.
        Session? Match(Session? session) => session is null ? null :
            list.FirstOrDefault(s => ReferenceEquals(s, session)) ??
            list.FirstOrDefault(s => s.SourceAppUserModelId == session.SourceAppUserModelId);
        var system = Match(source.GetCurrentSession());
        var candidates = new List<SessionCandidate>();
        Session? next;
        lock (gate)
        {
            foreach (var gone in sessions.Keys.Where(s => !list.Contains(s)).ToArray())
            {
                Unsubscribe(sessions[gone]);
                sessions.Remove(gone);
            }
            foreach (var session in list)
            {
                if (!sessions.TryGetValue(session, out var tracked))
                {
                    tracked = new Tracked(session);
                    Subscribe(tracked);
                    sessions[session] = tracked;
                }
                var status = session.GetPlaybackInfo()?.PlaybackStatus ?? Status.Closed;
                if (status == Status.Closed) continue;
                var playing = status == Status.Playing;
                if (playing && !tracked.Playing) tracked.StartedPlaying = Environment.TickCount64;
                tracked.Playing = playing;
                candidates.Add(new(session, playing, tracked.StartedPlaying));
            }
            next = SessionChoice.Choose(candidates, system, Match(chosen)) as Session;
            if (!ReferenceEquals(next, chosen))
            {
                chosen = next;
                chosenPropertiesDirty = true;
            }
        }
        if (next is null) return Publish(null);

        GlobalSystemMediaTransportControlsSessionMediaProperties? media, previous;
        bool reread, recheck;
        string? key;
        lock (gate)
        {
            reread = chosenPropertiesDirty || properties is null;
            recheck = pollDue;
            chosenPropertiesDirty = false;
            pollDue = false;
            media = previous = properties;
            key = thumbnailKey;
        }
        if (reread || recheck)
        {
            media = await next.TryGetMediaPropertiesAsync();
            // The poll only reads the cover again when the song changed.
            var sameSong = !reread && previous is not null && media is not null && media.Title == previous.Title &&
                media.Artist == previous.Artist && media.AlbumTitle == previous.AlbumTitle;
            if (!sameSong)
            {
                var bytes = media?.Thumbnail is { } thumbnail ? await ReadThumbnail(thumbnail) : null;
                key = bytes is null ? null : Protocol.Hash(bytes);
                lock (gate)
                {
                    if (bytes is not null && key is not null)
                    {
                        if (!thumbnails.Any(t => t.Key == key)) thumbnails.AddLast((key, bytes));
                        while (thumbnails.Count > ThumbnailCacheEntries) thumbnails.RemoveFirst();
                    }
                    thumbnailKey = key;
                }
            }
            lock (gate) properties = media;
        }

        var info = next.GetPlaybackInfo();
        var timeline = next.GetTimelineProperties();
        var controls = info?.Controls;
        var duration = timeline is null ? 0 : (timeline.EndTime - timeline.StartTime).TotalMilliseconds;
        var position = timeline is null ? 0 : (timeline.Position - timeline.StartTime).TotalMilliseconds;
        MediaStatus mapped;
        lock (gate)
        {
            var tracked = sessions.GetValueOrDefault(next);
            mapped = info?.PlaybackStatus switch
            {
                Status.Playing => MediaStatus.Playing,
                Status.Paused or Status.Stopped or Status.Opened => MediaStatus.Paused,
                _ => tracked?.LastStatus ?? MediaStatus.Paused, // Changing: between two songs
            };
            if (tracked is not null) tracked.LastStatus = mapped;
        }
        var snapshot = new MediaSnapshot(
            next.SourceAppUserModelId ?? "",
            media?.Title ?? "",
            string.IsNullOrWhiteSpace(media?.Artist) ? media?.AlbumArtist ?? "" : media?.Artist ?? "",
            media?.AlbumTitle ?? "",
            mapped,
            Math.Max(0, position),
            Math.Max(0, duration),
            timeline?.LastUpdatedTime,
            info?.PlaybackRate is { } rate && rate > 0 ? rate : 1,
            new MediaControls(
                controls is not null && (controls.IsPlayPauseToggleEnabled || controls.IsPlayEnabled || controls.IsPauseEnabled),
                controls?.IsNextEnabled == true,
                controls?.IsPreviousEnabled == true,
                controls?.IsPlaybackPositionEnabled == true && duration > 0),
            key);
        return Publish(snapshot);
    }

    private bool Publish(MediaSnapshot? snapshot)
    {
        lock (gate)
        {
            if (!enabled || Equals(current, snapshot)) return false;
            current = snapshot;
            return true;
        }
    }

    private void Subscribe(Tracked tracked)
    {
        tracked.Properties = (_, _) =>
        {
            lock (gate)
                if (ReferenceEquals(tracked.Session, chosen)) chosenPropertiesDirty = true;
            Kick();
        };
        tracked.Playback = (_, _) => Kick();
        tracked.Timeline = (_, _) => Kick();
        tracked.Session.MediaPropertiesChanged += tracked.Properties;
        tracked.Session.PlaybackInfoChanged += tracked.Playback;
        tracked.Session.TimelinePropertiesChanged += tracked.Timeline;
    }

    private static void Unsubscribe(Tracked tracked)
    {
        try
        {
            if (tracked.Properties is not null) tracked.Session.MediaPropertiesChanged -= tracked.Properties;
            if (tracked.Playback is not null) tracked.Session.PlaybackInfoChanged -= tracked.Playback;
            if (tracked.Timeline is not null) tracked.Session.TimelinePropertiesChanged -= tracked.Timeline;
        }
        catch (Exception e) when (e is COMException or ObjectDisposedException) { }
    }

    private static async Task<byte[]?> ReadThumbnail(IRandomAccessStreamReference reference)
    {
        try
        {
            using var stream = await reference.OpenReadAsync();
            if (stream.Size > MaximumThumbnailBytes) return null;
            using var input = stream.AsStreamForRead();
            using var copy = new MemoryStream();
            var buffer = new byte[64 * 1024];
            int read;
            while ((read = await input.ReadAsync(buffer)) > 0)
            {
                copy.Write(buffer, 0, read);
                if (copy.Length > MaximumThumbnailBytes) return null;
            }
            return copy.Length == 0 ? null : copy.ToArray();
        }
        catch (Exception e) when (e is COMException or IOException or UnauthorizedAccessException or
            InvalidOperationException or ArgumentException or OverflowException)
        {
            return null;
        }
    }

    public async Task<byte[]?> Artwork(string key, int side, int maximumBytes, CancellationToken token)
    {
        byte[]? bytes;
        lock (gate) bytes = thumbnails.FirstOrDefault(t => t.Key == key).Bytes;
        if (bytes is null) return null;
        try { return await Cover(bytes, side, maximumBytes, token); }
        catch (Exception e) when (e is COMException or IOException or ArgumentException or InvalidOperationException or
            OverflowException)
        {
            return null;
        }
    }

    // Centre-crop to a square, scale to side x side and encode a baseline JPEG
    // at quality 85, lowering the quality until it fits (as on Linux).
    // Transparent pixels end up black.
    private static async Task<byte[]?> Cover(byte[] image, int side, int maximumBytes, CancellationToken token)
    {
        using var input = new InMemoryRandomAccessStream();
        await input.WriteAsync(image.AsBuffer());
        input.Seek(0);
        var decoder = await BitmapDecoder.CreateAsync(input);
        var width = decoder.PixelWidth;
        var height = decoder.PixelHeight;
        if (width == 0 || height == 0 || width > MaximumImageSide || height > MaximumImageSide ||
            (long)width * height > MaximumImagePixels) return null;
        var scale = side / (double)Math.Min(width, height);
        var scaledWidth = Math.Max((uint)side, (uint)Math.Round(width * scale));
        var scaledHeight = Math.Max((uint)side, (uint)Math.Round(height * scale));
        var transform = new BitmapTransform
        {
            ScaledWidth = scaledWidth,
            ScaledHeight = scaledHeight,
            InterpolationMode = BitmapInterpolationMode.Fant,
            Bounds = new BitmapBounds
            {
                X = (scaledWidth - (uint)side) / 2,
                Y = (scaledHeight - (uint)side) / 2,
                Width = (uint)side,
                Height = (uint)side,
            },
        };
        var pixels = await decoder.GetPixelDataAsync(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Premultiplied, transform,
            ExifOrientationMode.IgnoreExifOrientation, ColorManagementMode.ColorManageToSRgb);
        var data = pixels.DetachPixelData();
        foreach (var quality in JpegQualities)
        {
            token.ThrowIfCancellationRequested();
            using var output = new InMemoryRandomAccessStream();
            var options = new BitmapPropertySet
            {
                ["ImageQuality"] = new BitmapTypedValue(quality / 100f, PropertyType.Single),
            };
            var encoder = await BitmapEncoder.CreateAsync(BitmapEncoder.JpegEncoderId, output, options);
            encoder.SetPixelData(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Ignore, (uint)side, (uint)side, 96, 96, data);
            await encoder.FlushAsync();
            if (output.Size > (ulong)maximumBytes) continue;
            output.Seek(0);
            var buffer = new Windows.Storage.Streams.Buffer((uint)output.Size);
            var read = await output.ReadAsync(buffer, (uint)output.Size, InputStreamOptions.None);
            var jpeg = read.ToArray();
            if (jpeg.Length >= 12 && jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[^2] == 0xFF && jpeg[^1] == 0xD9) return jpeg;
        }
        return null;
    }

    public async Task<bool> Control(MediaCommand command, long positionMs, CancellationToken token)
    {
        Session? session;
        lock (gate) session = chosen;
        if (session is null) return false;
        var info = session.GetPlaybackInfo();
        var result = command switch
        {
            MediaCommand.PlayPause when info?.Controls?.IsPlayPauseToggleEnabled == true =>
                await session.TryTogglePlayPauseAsync().AsTask(token),
            MediaCommand.PlayPause when info?.PlaybackStatus == Status.Playing => await session.TryPauseAsync().AsTask(token),
            MediaCommand.PlayPause => await session.TryPlayAsync().AsTask(token),
            MediaCommand.Next => await session.TrySkipNextAsync().AsTask(token),
            MediaCommand.Previous => await session.TrySkipPreviousAsync().AsTask(token),
            MediaCommand.Seek => await session.TryChangePlaybackPositionAsync(
                (session.GetTimelineProperties()?.StartTime ?? TimeSpan.Zero).Ticks + positionMs * TimeSpan.TicksPerMillisecond).AsTask(token),
            _ => false,
        };
        Kick();
        return result;
    }
}
