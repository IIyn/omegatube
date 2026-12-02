using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using OmegaTube.Data;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;
using static OmegaTube.I18n;

namespace OmegaTube.Ui
{
    // "Now playing" music player: the audio track only (no video download), YouTube Music's view of the song (cover,
    // artist, album) and its lyrics beside it.
    //  - left: cover, title, artist • album, progress bar, buttons (previous, play/pause, next, lyrics, up next, video);
    //  - right: the lyrics, the sung line lit and kept in the middle when they are synchronised (YouTube Music's own,
    //    else LRCLIB), or plain text to scroll; or the up-next queue (the playlist, or the song's radio);
    //  - the queue plays on by itself; "Video" reopens the same song in the video player at the same position.
    // Focus: buttons (◀ ▶, OK), Up = progress bar (◀ ▶ seek), ▶ past the last button = the right panel (lyrics: ▲ ▼
    // pick a line, OK jumps there; queue: ▲ ▼, OK plays), Back = buttons, then leaves.
    public class MusicScreen : Screen
    {
        private enum Focus { Buttons, Timeline, Lyrics, Queue }
        private enum Action { Previous, PlayPause, Next, Lyrics, Queue, Video }

        private class Button
        {
            public Action Action;
            public View View;
            public ImageView Icon;
        }

        private const int ArtX = 130, ArtY = 110, ArtSize = 540;
        private const int TitleY = ArtY + ArtSize + 36, ArtistY = TitleY + 64;
        private const int TrackY = ArtistY + 74, ButtonsY = TrackY + 66, ButtonSize = 76;
        private const int PanelX = 800, PanelY = 70, PanelW = 1000, PanelH = 900;
        private const int LyricSize = 46, LyricLineH = 64, LyricGap = 22, LyricWrap = 36;
        private const int LyricAnchor = 300;   // where the sung line's top sits in the panel
        private const int QueueRowH = 100, QueueVisible = 8;
        private const long LyricLeadMs = 250;  // light a line a moment before it is sung
        private const double FollowAfterS = 5;   // the lyrics follow the song again this long after the last key
        private const double StartDelayS = 0.4;  // track changes wait this long (several "next" in a row start one player)

        private readonly long startMs;
        private readonly View art;
        private readonly ImageView cover, background;
        private readonly View spinner;
        private readonly Animation spin;
        private readonly TextLabel titleLabel, artistLabel, timeLabel, durationLabel, stateLabel, sourceLabel, toast, tooltip;
        private readonly View track, progressFill, playhead;
        private readonly List<Button> buttons = new List<Button>();
        private readonly View lyricsClip, lyricsBox, lyricCursor;
        private readonly View queuePanel, queueRows;
        private readonly List<View> queueViews = new List<View>();
        private readonly TextLabel queueTitle;
        private Animation lyricsScroll, queueScroll;

        private Focus focus = Focus.Buttons;
        private int buttonIndex = 1;   // play / pause
        private bool showQueue;        // right panel: queue instead of lyrics

        private MusicTrack current;
        private readonly List<MusicTrack> history = new List<MusicTrack>();   // played before, for "previous"
        private List<MusicTrack> upNext = new List<MusicTrack>();
        private string playlistId;
        private int queueIndex;

        private Lyrics lyrics;
        private readonly List<TextLabel> lyricLabels = new List<TextLabel>();
        private readonly List<int> lyricTops = new List<int>();
        private int litLine = -2;      // line drawn as sung (-1: before the first one)
        private int cursorLine = -1;   // line picked with ▲ ▼ (focus on the lyrics)
        private float plainScroll;     // plain lyrics: scroll offset
        private DateTime lastLyricKey = DateTime.MinValue;

        private IntPtr player = IntPtr.Zero;
        private NativeCore.PlayerStats stats;
        private int generation;        // bumped on each track change: late answers for an older track are dropped
        private DateTime startAt = DateTime.MaxValue;   // pending player start (track change)
        private long pendingStartMs;
        private bool closing, ended;
        private Timer tick;
        private DateTime toastUntil;
        private string playIcon = "pause";   // icon shown on the play / pause button (ResourceUrl is not read back)
        private string lastTickError;        // logged once per kind: the tick keeps running after an error

        // Playback clock for the lyrics: the core's position, carried forward with wall time between its updates
        // (ticks are 100 ms apart, and a position that stopped moving while playing must not freeze the lyrics).
        private long clockMs;
        private DateTime clockAt = DateTime.Now;
        private long lastRawMs = -1;
        private DateTime rawMovedAt = DateTime.Now;
        private bool clockRunning;
        private bool loggedStuck;
        private DateTime nextPosLog;

        public MusicScreen(App app, VideoItem item, long startMs = -1) : base(app)
        {
            this.startMs = Math.Max(0, startMs);
            playlistId = item.PlaylistId ?? "";
            // An album / playlist card has no video yet (Id empty): its first track comes with the queue.
            current = new MusicTrack { Id = item.Id ?? "", Title = item.Title ?? "", Artist = item.Channel ?? "",
                                       Thumbnail = string.IsNullOrEmpty(item.Id) ? item.Thumbnail ?? ""
                                                                                 : "https://i.ytimg.com/vi/" + item.Id + "/hq720.jpg" };
            Root.BackgroundColor = Color.Black;

            // The cover, huge and dim, as the backdrop (no blur on Tizen 5.5), under a dark veil.
            background = new ImageView { Size = new Size(1920, 1080), Opacity = 0.28f };
            Root.Add(background);
            Root.Add(Widgets.Box(new Color(0, 0, 0, 0.45f), 1920, 1080));

            art = new View { Position = new Position(ArtX, ArtY), Size = new Size(ArtSize, ArtSize),
                             ClippingMode = ClippingModeType.ClipChildren, BackgroundColor = Theme.Player.SurfaceHigh };
            Widgets.Round(art, Theme.Player.CardRadius);
            cover = new ImageView();
            art.Add(cover);
            Root.Add(art);
            spinner = Widgets.Spinner(80, Theme.Player.Text, out spin);
            spinner.Position = new Position(ArtX + ArtSize / 2, ArtY + ArtSize / 2);
            Root.Add(spinner);

            titleLabel = Widgets.Bold(Widgets.Label("", Theme.Player.TitleSize + 10, Theme.Player.Text, ArtSize, 60));
            titleLabel.Position = new Position(ArtX, TitleY);
            Root.Add(titleLabel);
            artistLabel = Widgets.Label("", Theme.Player.BodySize + 4, new Color(1, 1, 1, 0.7f), ArtSize, 42);
            artistLabel.Position = new Position(ArtX, ArtistY);
            Root.Add(artistLabel);

            track = Widgets.Rounded(new Color(1, 1, 1, 0.25f), ArtSize, 6, 3);
            track.Position = new Position(ArtX, TrackY);
            Root.Add(track);
            progressFill = Widgets.Rounded(Theme.Player.Text, 0, 6, 3);
            track.Add(progressFill);
            playhead = new ImageView { ResourceUrl = Theme.Image("playhead_dot"), Size = new Size(18, 18), Color = Theme.Player.Text };
            playhead.Position = new Position(ArtX - 9, TrackY - 6);
            playhead.Hide();
            Root.Add(playhead);
            timeLabel = Widgets.Label("0:00", Theme.Player.SmallSize + 1, new Color(1, 1, 1, 0.7f), 200);
            timeLabel.Position = new Position(ArtX, TrackY + 16);
            Root.Add(timeLabel);
            durationLabel = Widgets.Label("", Theme.Player.SmallSize + 1, new Color(1, 1, 1, 0.7f), 200);
            durationLabel.HorizontalAlignment = HorizontalAlignment.End;
            durationLabel.Position = new Position(ArtX + ArtSize - 200, TrackY + 16);
            Root.Add(durationLabel);

            int x = ArtX;
            AddButton(Action.Previous, "skip_previous", ref x);
            AddButton(Action.PlayPause, "pause", ref x);
            AddButton(Action.Next, "skip_next", ref x);
            AddButton(Action.Lyrics, "lyrics", ref x);
            AddButton(Action.Queue, "view_list", ref x);
            AddButton(Action.Video, "video", ref x);

            tooltip = Widgets.Label("", Theme.Player.SmallSize + 1, Theme.Player.CardTextFocused);
            tooltip.BackgroundColor = Theme.Player.CardInfoFocused;
            Widgets.Round(tooltip, 8);
            tooltip.ParentOrigin = Tizen.NUI.ParentOrigin.TopLeft;
            tooltip.PivotPoint = Tizen.NUI.PivotPoint.TopCenter;
            tooltip.PositionUsesPivotPoint = true;
            tooltip.Hide();
            Root.Add(tooltip);

            // Right panel: lyrics (clipped, scrolled by moving lyricsBox) or the queue.
            lyricsClip = new View { Position = new Position(PanelX, PanelY), Size = new Size(PanelW, PanelH),
                                    ClippingMode = ClippingModeType.ClipChildren };
            Root.Add(lyricsClip);
            lyricsBox = new View { Size = new Size(PanelW, 1) };
            lyricsClip.Add(lyricsBox);
            lyricCursor = Widgets.Rounded(new Color(1, 1, 1, 0.12f), PanelW, LyricLineH, 14);
            lyricCursor.Hide();
            lyricsBox.Add(lyricCursor);
            stateLabel = Widgets.Label("", Theme.Player.TitleSize, new Color(1, 1, 1, 0.6f), PanelW, 300);
            stateLabel.MultiLine = true;
            stateLabel.Position = new Position(PanelX, PanelY + LyricAnchor);
            Root.Add(stateLabel);
            sourceLabel = Widgets.Label("", Theme.Player.SmallSize, new Color(1, 1, 1, 0.45f), PanelW, 30);
            sourceLabel.Position = new Position(PanelX, PanelY + PanelH + 20);
            Root.Add(sourceLabel);

            queuePanel = new View { Position = new Position(PanelX, PanelY), Size = new Size(PanelW, PanelH) };
            queueTitle = Widgets.Bold(Widgets.Label(T("Up next"), Theme.Player.TitleSize + 2, Theme.Player.Text, PanelW, 56));
            queuePanel.Add(queueTitle);
            var queueClip = new View { Position = new Position(0, 80), Size = new Size(PanelW, QueueRowH * QueueVisible),
                                       ClippingMode = ClippingModeType.ClipChildren };
            queuePanel.Add(queueClip);
            queueRows = new View { Size = new Size(PanelW, 1) };
            queueClip.Add(queueRows);
            queuePanel.Hide();
            Root.Add(queuePanel);

            toast = Widgets.Label("", Theme.Player.TitleSize - 2, Theme.Player.Text, 0, 0);
            toast.BackgroundColor = new Color(0.09f, 0.09f, 0.09f, 0.9f);
            Widgets.Round(toast, 12);
            toast.ParentOrigin = Tizen.NUI.ParentOrigin.TopLeft;
            toast.PivotPoint = Tizen.NUI.PivotPoint.TopCenter;
            toast.PositionUsesPivotPoint = true;
            toast.Position = new Position(960, 40);
            toast.Hide();
            Root.Add(toast);

            ShowTrack();
            ShowLyricsState(T("Looking for lyrics…"));
            RefreshButtons();
        }

        private void AddButton(Action action, string icon, ref int x)
        {
            var view = new View { Position = new Position(x, ButtonsY), Size = new Size(ButtonSize, ButtonSize),
                                  BackgroundColor = Theme.Player.GlassButton, PivotPoint = Tizen.NUI.PivotPoint.Center,
                                  PositionUsesPivotPoint = false };
            Widgets.Round(view, ButtonSize / 2);
            var img = new ImageView { ResourceUrl = Theme.Icon(icon), Size = new Size(44, 44), Position = new Position(16, 16) };
            view.Add(img);
            Root.Add(view);
            buttons.Add(new Button { Action = action, View = view, Icon = img });
            x += ButtonSize + 16;
        }

        // ---------------------------------------------------------------- lifecycle

        public override void OnShow()
        {
            tick = new Timer(100);
            tick.Tick += (s, e) => UiGuard.Tick("MusicScreen.OnTick", () => { OnTick(); return true; });
            tick.Start();
            pendingStartMs = startMs;
            if (current.Id.Length > 0)
            {
                startAt = DateTime.Now;   // the first track starts at once (a list's, once the queue names it)
            }
            int gen = generation;
            UiGuard.Fire("MusicScreen.LoadQueue", () => LoadQueue(current.Id, gen, true));
        }

        public override void OnHide() => Close();

        public override void OnPause()
        {
            // Leaving the app: give the decoder back, like the video player.
            App.Pop();
        }

        private void Close()
        {
            if (closing)
            {
                return;
            }
            closing = true;
            tick?.Stop();
            spin.Stop();
            SavePosition();
            PlayerScreen.Release(player);
            player = IntPtr.Zero;
        }

        // Like the video player: the track's position goes to the local store (resume point, cards' progress bars).
        private void SavePosition()
        {
            if (player != IntPtr.Zero && stats.DurationMs > 0 && current.Id.Length > 0)
            {
                LocalStore.SavePosition(current.Id, stats.Eos != 0 ? stats.DurationMs : stats.PositionMs, stats.DurationMs);
            }
        }

        private async Task StartPlayer(int gen, long fromMs)
        {
            IntPtr window = App.EcoreWindow;
            int w = (int)Window.Instance.WindowSize.Width, h = (int)Window.Instance.WindowSize.Height;
            string id = current.Id, audio = App.Config.Player.AudioLang;
            SetLoading(true);
            await PlayerScreen.DecoderIdle;
            if (closing || gen != generation)
            {
                return;
            }
            IntPtr created = await Task.Run(() => NativeCore.PlayerCreateYouTubeAudio(window, w, h, id, fromMs, audio));
            if (closing || gen != generation)
            {
                PlayerScreen.Release(created);
                return;
            }
            player = created;
            if (player == IntPtr.Zero)
            {
                SetLoading(false);
                var (title, hint) = PlayerScreen.ErrorTexts(YouTube.LastPlayError());
                Toast(title);
                if (upNext.Count > 0)
                {
                    UiGuard.Fire("MusicScreen.skip", async () =>
                    {
                        await Task.Delay(2500);   // say why, then go on with the queue
                        if (!closing && gen == generation)
                        {
                            Next();
                        }
                    });
                }
                else
                {
                    ShowLyricsState(title + (hint.Length > 0 ? "\n\n" + hint : ""));
                }
            }
        }

        // The track's YouTube Music data: metadata, the queue after it and its lyrics tab; then the lyrics.
        private async Task LoadQueue(string id, int gen, bool first)
        {
            MusicQueue q = await YouTube.MusicQueue(id, playlistId);
            if (closing || gen != generation)
            {
                return;
            }
            string lyricsId = "";
            if (q.Error == null && q.Track != null)
            {
                current = q.Track;
                upNext = q.Tracks;
                playlistId = q.PlaylistId;
                lyricsId = q.LyricsId;
                ShowTrack();
            }
            else if (first && !string.IsNullOrEmpty(playlistId))
            {
                // YouTube Music does not open this list (private, or the account's own): its videos as tracks.
                FeedPage page = id.Length > 0 ? await YouTube.Playlist(id, playlistId) : await YouTube.PlaylistPage(playlistId);
                if (closing || gen != generation)
                {
                    return;
                }
                upNext = page.Items.ConvertAll(v => new MusicTrack { Id = v.Id, Title = v.Title ?? "", Artist = v.Channel ?? "",
                                                                     Thumbnail = "https://i.ytimg.com/vi/" + v.Id + "/hq720.jpg" });
                if (id.Length == 0 && upNext.Count > 0)
                {
                    current = upNext[0];   // the list's whole page: play it from the top
                    upNext.RemoveAt(0);
                    ShowTrack();
                }
            }
            else if (q.Error != null)
            {
                NativeCore.Log("music queue " + id + ": " + q.Error);
            }
            if (first && id.Length == 0)
            {
                if (current.Id.Length == 0)
                {
                    SetLoading(false);
                    ShowLyricsState(T("Cannot play this list"));
                    return;
                }
                startAt = DateTime.Now;
            }
            queueIndex = Math.Min(queueIndex, Math.Max(0, upNext.Count - 1));
            BuildQueue();
            Lyrics l = await YouTube.Lyrics(current, lyricsId);
            if (closing || gen != generation)
            {
                return;
            }
            SetLyrics(l);
        }

        // ---------------------------------------------------------------- track

        private void ShowTrack()
        {
            titleLabel.Text = current.Title;
            var parts = new List<string>();
            foreach (string p in new[] { current.Artist, current.Album, current.Year })
            {
                if (!string.IsNullOrEmpty(p))
                {
                    parts.Add(p);
                }
            }
            artistLabel.Text = string.Join("  •  ", parts);
            string url = string.IsNullOrEmpty(current.Thumbnail) ? "https://i.ytimg.com/vi/" + current.Id + "/hq720.jpg" : current.Thumbnail;
            if (current.Square)
            {
                cover.Size = new Size(ArtSize, ArtSize);
                cover.Position = new Position(0, 0);
                background.Size = new Size(1920, 1920);
                background.Position = new Position(0, -420);
            }
            else
            {
                // A 16:9 video picture: its middle square.
                int wide = ArtSize * 16 / 9;
                cover.Size = new Size(wide, ArtSize);
                cover.Position = new Position(-(wide - ArtSize) / 2, 0);
                background.Size = new Size(1920, 1080);
                background.Position = new Position(0, 0);
            }
            if (cover.ResourceUrl != url)
            {
                cover.ResourceUrl = url;
                background.ResourceUrl = url;
            }
            durationLabel.Text = current.DurationS > 0 ? PlayerScreen.Format(current.DurationS * 1000) : "";
        }

        // Switches to another track: the player restarts shortly (several presses in a row start only the last one).
        private void PlayTrack(MusicTrack next, bool remember)
        {
            if (remember)
            {
                history.Add(current);
            }
            generation++;
            SavePosition();
            PlayerScreen.Release(player);
            player = IntPtr.Zero;
            stats = default(NativeCore.PlayerStats);
            clockMs = 0;
            clockAt = DateTime.Now;
            clockRunning = false;
            lastRawMs = -1;
            loggedStuck = false;
            ended = false;
            current = next;
            ShowTrack();
            UpdateProgress();
            SetLyrics(null);
            ShowLyricsState(T("Looking for lyrics…"));
            BuildQueue();
            SetLoading(true);
            pendingStartMs = 0;
            startAt = DateTime.Now.AddSeconds(StartDelayS);
            int gen = generation;
            UiGuard.Fire("MusicScreen.LoadQueue", () => LoadQueue(next.Id, gen, false));
        }

        private void Next()
        {
            if (upNext.Count == 0)
            {
                Toast(T("End of the queue"));
                return;
            }
            MusicTrack next = upNext[0];
            upNext.RemoveAt(0);
            PlayTrack(next, true);
        }

        private void Previous()
        {
            if (Position > 5000 || history.Count == 0)
            {
                Seek(0);
                return;
            }
            MusicTrack prev = history[history.Count - 1];
            history.RemoveAt(history.Count - 1);
            upNext.Insert(0, current);
            PlayTrack(prev, false);
        }

        private void TogglePause()
        {
            if (player != IntPtr.Zero)
            {
                NativeCore.PlayerTogglePause(player);
            }
        }

        private void Seek(long target)
        {
            IntPtr p = player;
            if (p == IntPtr.Zero)
            {
                return;
            }
            target = Math.Max(0, target);
            clockMs = target;   // the lyrics and the bar move at once
            clockAt = DateTime.Now;
            UpdateProgress();
            UpdateLyrics(true);
            Task.Run(() => NativeCore.PlayerSeek(p, target));
        }

        // ---------------------------------------------------------------- per tick

        private long Position => clockMs + (clockRunning ? (long)(DateTime.Now - clockAt).TotalMilliseconds : 0);

        private void SyncClock(DateTime now)
        {
            long raw = stats.PositionMs;
            bool playing = stats.State == 3 && stats.Buffering == 0 && stats.Eos == 0;
            if (raw != lastRawMs)
            {
                // The core moved: trust it (it is exact; the estimate only fills the gaps).
                lastRawMs = raw;
                rawMovedAt = now;
                clockMs = raw;
                clockAt = now;
            }
            else if (!playing || !clockRunning)
            {
                clockMs = Position;   // freeze where the estimate stands
                clockAt = now;
            }
            else if (!loggedStuck && (now - rawMovedAt).TotalSeconds > 3)
            {
                loggedStuck = true;
                NativeCore.Log($"music: player position stuck at {raw} ms while playing, lyrics follow the wall clock");
            }
            clockRunning = playing;
            // The estimate never runs more than 2 s ahead of a core that keeps reporting the same position.
            if (clockRunning && (now - rawMovedAt).TotalSeconds < 3 && Position > raw + 2000)
            {
                clockMs = raw;
                clockAt = now;
            }
            if (now >= nextPosLog && player != IntPtr.Zero)
            {
                nextPosLog = now.AddSeconds(10);
                NativeCore.Log($"music: {current.Id} state {stats.State} core {raw} ms clock {Position} ms, line {litLine}/" +
                               $"{(lyrics != null ? lyrics.Lines.Count : 0)} {(lyrics != null && lyrics.Synced ? "synced" : "plain/none")}");
            }
        }

        private void OnTick()
        {
            try
            {
                Step();
            }
            catch (Exception e)
            {
                // Keep ticking (a stopped timer freezes the bar and the lyrics for good); say it once.
                string kind = e.GetType().Name + e.TargetSite;
                if (kind != lastTickError)
                {
                    lastTickError = kind;
                    UiGuard.Report("MusicScreen.OnTick", e);
                }
            }
        }

        private void Step()
        {
            DateTime now = DateTime.Now;
            if (now >= startAt && !closing)
            {
                startAt = DateTime.MaxValue;
                int gen = generation;
                long from = pendingStartMs;
                UiGuard.Fire("MusicScreen.Start", () => StartPlayer(gen, from));
            }
            if (player != IntPtr.Zero)
            {
                NativeCore.PlayerGetStats(player, out stats);
                if (stats.State == 3 || stats.State == 4)
                {
                    SetLoading(stats.Buffering != 0);
                }
                string icon = stats.State == 4 ? "play" : "pause";
                if (icon != playIcon)
                {
                    playIcon = icon;
                    buttons.Find(b => b.Action == Action.PlayPause).Icon.ResourceUrl = Theme.Icon(icon);
                }
                if (stats.Eos != 0 && !ended)
                {
                    ended = true;
                    Next();
                    return;
                }
            }
            SyncClock(now);
            UpdateProgress();
            UpdateLyrics(false);
            if (toast.Visibility && now > toastUntil)
            {
                toast.Hide();
            }
        }

        private void UpdateProgress()
        {
            long duration = stats.DurationMs > 0 ? stats.DurationMs : current.DurationS * 1000;
            long pos = Math.Max(0, Position);
            float f = duration > 0 ? Math.Min(1f, (float)pos / duration) : 0f;
            progressFill.SizeWidth = ArtSize * f;
            playhead.PositionX = ArtX + ArtSize * f - 9;
            Widgets.SetVisible(playhead, focus == Focus.Timeline);
            timeLabel.Text = PlayerScreen.Format(pos);
            if (duration > 0)
            {
                durationLabel.Text = PlayerScreen.Format(duration);
            }
        }

        private void SetLoading(bool on)
        {
            if (on == spinner.Visibility)
            {
                return;
            }
            Widgets.SetVisible(spinner, on);
            if (on)
            {
                spin.Play();
            }
            else
            {
                spin.Stop();
            }
        }

        // ---------------------------------------------------------------- lyrics

        private void ShowLyricsState(string text)
        {
            stateLabel.Text = text;
            Widgets.SetVisible(stateLabel, text.Length > 0 && !showQueue);
        }

        private void SetLyrics(Lyrics l)
        {
            lyrics = l != null && l.Lines.Count > 0 ? l : null;
            foreach (TextLabel label in lyricLabels)
            {
                lyricsBox.Remove(label);
                label.Dispose();
            }
            lyricLabels.Clear();
            lyricTops.Clear();
            litLine = -2;
            cursorLine = -1;
            plainScroll = 0;
            lyricCursor.Hide();
            lyricsBox.PositionY = 0;
            sourceLabel.Text = "";
            if (l == null)
            {
                return;
            }
            if (lyrics == null)
            {
                NativeCore.Log($"music: no lyrics for {current.Id}" + (l.Error != null ? ": " + l.Error : ""));
                ShowLyricsState(l.Error != null ? T("Lyrics unavailable") : T("No lyrics for this song"));
                if (focus == Focus.Lyrics)
                {
                    SetFocus(Focus.Buttons);
                }
                return;
            }
            ShowLyricsState("");
            NativeCore.Log($"music: lyrics for {current.Id}: {lyrics.Lines.Count} lines, " +
                           $"{(lyrics.Synced ? "synced from " + lyrics.Lines[0].StartMs + " ms" : "plain")}, {l.Source}");
            int y = 0;
            foreach (LyricLine line in lyrics.Lines)
            {
                string text = line.Text.Length == 0 && lyrics.Synced ? "♪" : line.Text;
                string wrapped = Widgets.Wrap(text, LyricWrap);
                int rows = text.Length == 0 ? 0 : wrapped.Split('\n').Length;
                int height = rows == 0 ? LyricLineH / 2 : rows * LyricLineH;
                var label = Widgets.Bold(Widgets.Label(wrapped, LyricSize, Theme.Player.Text, PanelW - 40, height));
                label.MultiLine = true;
                label.Ellipsis = false;
                label.Position = new Position(20, y);
                label.TextColor = new Color(1, 1, 1, lyrics.Synced ? 0.38f : 0.85f);
                lyricsBox.Add(label);
                lyricLabels.Add(label);
                lyricTops.Add(y);
                y += height + LyricGap;
            }
            lyricsBox.SizeHeight = y;
            sourceLabel.Text = T("Lyrics: {0}", l.Source) + (lyrics.Synced ? "" : "  •  " + T("not synchronised"));
            lyricsBox.PositionY = lyrics.Synced ? LyricAnchor : 0;
            UpdateLyrics(true);
        }

        // Synchronised lyrics: lights the line being sung and scrolls it to the anchor (unless the user is picking a
        // line with ▲ ▼: then the panel follows the cursor until it has been left alone a few seconds).
        private void UpdateLyrics(bool force)
        {
            if (lyrics == null || !lyrics.Synced)
            {
                return;
            }
            long pos = Position + LyricLeadMs;
            int line = -1;
            for (int i = 0; i < lyrics.Lines.Count && lyrics.Lines[i].StartMs <= pos; i++)
            {
                line = i;
            }
            if (line == litLine && !force)
            {
                return;
            }
            for (int i = 0; i < lyricLabels.Count; i++)
            {
                float alpha = i == line ? 1f : i < line ? 0.5f : 0.38f;
                lyricLabels[i].TextColor = new Color(1, 1, 1, alpha);
            }
            litLine = line;
            bool picking = focus == Focus.Lyrics && (DateTime.Now - lastLyricKey).TotalSeconds < FollowAfterS;
            if (!picking)
            {
                if (focus == Focus.Lyrics)
                {
                    MoveCursor(Math.Max(0, line), false);
                }
                ScrollLyricsTo(Math.Max(0, line));
            }
        }

        private void ScrollLyricsTo(int line)
        {
            if (line < 0 || line >= lyricTops.Count)
            {
                return;
            }
            float y = LyricAnchor - lyricTops[line];
            lyricsScroll = Widgets.Slide(lyricsBox, 0, y, lyricsScroll, 450);
        }

        private void MoveCursor(int line, bool scroll)
        {
            if (lyrics == null || lyricLabels.Count == 0)
            {
                return;
            }
            cursorLine = Math.Max(0, Math.Min(lyricLabels.Count - 1, line));
            TextLabel l = lyricLabels[cursorLine];
            lyricCursor.Position = new Position(0, l.PositionY - 8);
            lyricCursor.Size = new Size(PanelW, l.SizeHeight + 16);
            lyricCursor.Show();
            if (scroll)
            {
                ScrollLyricsTo(cursorLine);
            }
        }

        // Plain lyrics: ▲ ▼ scroll a few lines.
        private void ScrollPlain(int direction)
        {
            if (lyrics == null)
            {
                return;
            }
            float max = Math.Max(0, lyricsBox.SizeHeight - PanelH + 100);
            plainScroll = Math.Max(0, Math.Min(max, plainScroll + direction * LyricLineH * 4));
            lyricsScroll = Widgets.Slide(lyricsBox, 0, -plainScroll, lyricsScroll, 250);
        }

        // ---------------------------------------------------------------- queue

        private void BuildQueue()
        {
            foreach (View old in queueViews)
            {
                queueRows.Remove(old);
                old.Dispose();
            }
            queueViews.Clear();
            queueRows.PositionY = 0;
            queueTitle.Text = upNext.Count > 0 ? T("Up next") : T("Nothing up next");
            for (int i = 0; i < upNext.Count && i < 50; i++)
            {
                MusicTrack t = upNext[i];
                var row = new View { Position = new Position(0, i * QueueRowH), Size = new Size(PanelW, QueueRowH - 10) };
                Widgets.Round(row, 14);
                var thumb = new ImageView { ResourceUrl = "https://i.ytimg.com/vi/" + t.Id + "/mqdefault.jpg",
                                            Size = new Size(142, 80), Position = new Position(10, 5) };
                Widgets.Round(thumb, 8);
                row.Add(thumb);
                var title = Widgets.Label(t.Title, Theme.Player.BodySize + 2, Theme.Player.Text, PanelW - 330, 40);
                title.Position = new Position(174, 8);
                row.Add(title);
                var artist = Widgets.Label(t.Artist, Theme.Player.BodySize, new Color(1, 1, 1, 0.6f), PanelW - 330, 34);
                artist.Position = new Position(174, 48);
                row.Add(artist);
                var dur = Widgets.Label(t.DurationS > 0 ? PlayerScreen.Format(t.DurationS * 1000) : "", Theme.Player.BodySize,
                                        new Color(1, 1, 1, 0.6f), 120, 40);
                dur.HorizontalAlignment = HorizontalAlignment.End;
                dur.Position = new Position(PanelW - 140, 26);
                row.Add(dur);
                queueRows.Add(row);
                queueViews.Add(row);
            }
            RefreshQueue();
        }

        private void RefreshQueue()
        {
            int n = queueViews.Count;
            for (int i = 0; i < n; i++)
            {
                bool f = focus == Focus.Queue && i == queueIndex;
                queueViews[i].BackgroundColor = f ? new Color(1, 1, 1, 0.16f) : Color.Transparent;
            }
            int top = Math.Max(0, Math.Min(queueIndex - 2, n - QueueVisible));
            queueScroll = Widgets.Slide(queueRows, 0, -top * QueueRowH, queueScroll);
        }

        private void ShowPanel(bool queue)
        {
            showQueue = queue;
            Widgets.SetVisible(queuePanel, queue);
            Widgets.SetVisible(lyricsClip, !queue);
            Widgets.SetVisible(sourceLabel, !queue);
            Widgets.SetVisible(stateLabel, !queue && stateLabel.Text.Length > 0);
        }

        // ---------------------------------------------------------------- focus and keys

        private void SetFocus(Focus f)
        {
            focus = f;
            if (f != Focus.Lyrics)
            {
                lyricCursor.Hide();
                cursorLine = -1;
            }
            RefreshButtons();
            RefreshQueue();
            UpdateProgress();
        }

        private void RefreshButtons()
        {
            for (int i = 0; i < buttons.Count; i++)
            {
                Button b = buttons[i];
                bool f = focus == Focus.Buttons && i == buttonIndex;
                bool on = (b.Action == Action.Lyrics && !showQueue) || (b.Action == Action.Queue && showQueue);
                b.View.BackgroundColor = f ? Theme.Player.Accent : on ? new Color(1, 1, 1, 0.28f) : Theme.Player.GlassButton;
                b.View.Scale = f ? new Vector3(1.12f, 1.12f, 1f) : Vector3.One;
            }
            if (focus != Focus.Buttons)
            {
                tooltip.Hide();
                return;
            }
            Button cur = buttons[buttonIndex];
            tooltip.Text = "  " + ButtonName(cur.Action) + "  ";
            tooltip.Position = new Position(cur.View.PositionX + ButtonSize / 2f, ButtonsY + ButtonSize + 14);
            tooltip.Show();
        }

        private string ButtonName(Action a)
        {
            switch (a)
            {
                case Action.Previous: return T("Previous");
                case Action.PlayPause: return stats.State == 4 ? T("Play") : T("Pause");
                case Action.Next: return T("Next");
                case Action.Lyrics: return T("Lyrics");
                case Action.Queue: return T("Up next");
                default: return T("Watch the video");
            }
        }

        private void Activate(Action a)
        {
            switch (a)
            {
                case Action.Previous:
                    Previous();
                    break;
                case Action.PlayPause:
                    TogglePause();
                    break;
                case Action.Next:
                    Next();
                    break;
                case Action.Lyrics:
                    ShowPanel(false);
                    if (lyrics != null)
                    {
                        EnterLyrics();
                    }
                    break;
                case Action.Queue:
                    ShowPanel(true);
                    if (upNext.Count > 0)
                    {
                        SetFocus(Focus.Queue);
                    }
                    break;
                case Action.Video:
                    var video = current.ToItem(playlistId);
                    PlayerScreen.KeepAsVideo(video.Id);   // the user wants the picture: no switching back
                    App.Replace(new PlayerScreen(App, video, player != IntPtr.Zero ? Position : 0));
                    return;
            }
            RefreshButtons();
        }

        private void EnterLyrics()
        {
            lastLyricKey = DateTime.MinValue;
            SetFocus(Focus.Lyrics);
            if (lyrics.Synced)
            {
                MoveCursor(Math.Max(0, litLine), true);
            }
        }

        private void EnterPanel()
        {
            if (showQueue && upNext.Count > 0)
            {
                SetFocus(Focus.Queue);
            }
            else if (!showQueue && lyrics != null)
            {
                EnterLyrics();
            }
        }

        public override bool OnKey(string key)
        {
            bool back = key == "XF86Back" || key == "Escape";
            if (key.StartsWith("XF86AudioRaise") || key.StartsWith("XF86AudioLower") || key.StartsWith("XF86AudioMute"))
            {
                return true;
            }
            switch (key)
            {
                case "XF86PlayBack":
                case "XF86AudioPlay":
                case "XF86AudioPause":
                    TogglePause();
                    return true;
                case "XF86AudioNext":
                    Next();
                    return true;
                case "XF86AudioPrev":
                    Previous();
                    return true;
                case "XF86AudioForward":
                case "XF86AudioRewind":
                    Seek(Position + (key == "XF86AudioForward" ? 1 : -1) * App.Config.Player.SeekStepSeconds * 1000L);
                    return true;
            }
            switch (focus)
            {
                case Focus.Buttons:
                    if (back)
                    {
                        return false;
                    }
                    if (key == "Left" && buttonIndex > 0)
                    {
                        buttonIndex--;
                        RefreshButtons();
                    }
                    else if (key == "Right" && buttonIndex < buttons.Count - 1)
                    {
                        buttonIndex++;
                        RefreshButtons();
                    }
                    else if (key == "Right")
                    {
                        EnterPanel();
                    }
                    else if (key == "Up")
                    {
                        SetFocus(Focus.Timeline);
                    }
                    else if (key == "Return")
                    {
                        Activate(buttons[buttonIndex].Action);
                    }
                    return true;

                case Focus.Timeline:
                    if (key == "Left" || key == "Right")
                    {
                        Seek(Position + (key == "Left" ? -1 : 1) * App.Config.Player.SeekStepSeconds * 1000L);
                    }
                    else if (key == "Down" || back)
                    {
                        SetFocus(Focus.Buttons);
                    }
                    else if (key == "Return")
                    {
                        TogglePause();
                    }
                    return true;

                case Focus.Lyrics:
                    if (back || key == "Left")
                    {
                        SetFocus(Focus.Buttons);
                        UpdateLyrics(true);
                        return true;
                    }
                    lastLyricKey = DateTime.Now;
                    if (lyrics == null)
                    {
                        SetFocus(Focus.Buttons);
                    }
                    else if (!lyrics.Synced && (key == "Up" || key == "Down"))
                    {
                        ScrollPlain(key == "Up" ? -1 : 1);
                    }
                    else if (key == "Up" || key == "Down")
                    {
                        MoveCursor(cursorLine + (key == "Up" ? -1 : 1), true);
                    }
                    else if (key == "Return" && lyrics.Synced && cursorLine >= 0)
                    {
                        Seek(lyrics.Lines[cursorLine].StartMs);
                        lastLyricKey = DateTime.MinValue;   // follow the song again from there
                    }
                    return true;

                case Focus.Queue:
                    if (back || key == "Left")
                    {
                        SetFocus(Focus.Buttons);
                    }
                    else if ((key == "Up" || key == "Down") && upNext.Count > 0)
                    {
                        queueIndex = Math.Max(0, Math.Min(Math.Min(upNext.Count, 50) - 1, queueIndex + (key == "Up" ? -1 : 1)));
                        RefreshQueue();
                    }
                    else if (key == "Return" && queueIndex < upNext.Count)
                    {
                        MusicTrack pick = upNext[queueIndex];
                        upNext.RemoveRange(0, queueIndex + 1);
                        queueIndex = 0;
                        PlayTrack(pick, true);
                    }
                    return true;
            }
            return false;
        }

        private void Toast(string text)
        {
            toast.Text = "  " + text + "  ";
            toast.Show();
            toastUntil = DateTime.Now.AddSeconds(3);
        }
    }
}
