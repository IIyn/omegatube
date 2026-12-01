using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using OmegaTube.Config;
using OmegaTube.Data;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;
using static OmegaTube.I18n;

namespace OmegaTube.Ui
{
    // SmartTube-style main screen: the rail (Home, Search, Subscriptions, History, the user's sections, then
    // Account / Settings) and, beside it, the selected entry. Moving in the rail opens the entry under the focus
    // after a short pause; Right / OK enters it, Left from its left edge or Back comes back to the rail.
    // Home shows YouTube's rows by topic, feeds a grid; Search, Account and Settings are whole screens hosted
    // beside the rail (scaled down a little, so their 1920-wide layouts fit).
    // Switching entries must not stall the remote: each entry keeps its own view once built (switching is a
    // show / hide; Home and Subscriptions refresh in the background each time, other feeds once older than
    // StaleAfter), and while the remote rests the entries not opened yet are built ahead (Prewarm).
    public class HomeScreen : Screen
    {
        private class Section
        {
            public string Key, Title, Icon, CacheKey, EmptyText;
            public Func<string, Task<FeedPage>> Loader;   // null: nothing to show (signed out) or a hosted screen
            public bool Shelves;                          // rows by topic (Home) instead of a grid
            public bool RefreshOnOpen;                    // new content each time it is opened (recommendations)
            public Func<Screen> Embed;                    // a screen shown beside the rail
        }

        private static int ContentX => Theme.Rail.Width + 20;
        private const int OpenDelayMs = 350;   // pause on a rail entry before it opens
        // Hosted screens (Account, Settings) sit beside the rail; a shifted nav (RailSpec.Shift) moves them further right.
        private int EmbedX => Theme.Rail.Width + Theme.Rail.Shift;
        private float EmbedScale => (1920f - EmbedX) / 1920f;
        private static readonly TimeSpan StaleAfter = TimeSpan.FromMinutes(5);
        private const int PrewarmIdleMs = 1500;   // remote untouched that long: build one entry ahead

        private readonly List<Section> sections = new List<Section>();
        private readonly Dictionary<string, Screen> embedded = new Dictionary<string, Screen>();
        private readonly TextLabel header;
        private readonly Dictionary<string, View> feeds = new Dictionary<string, View>();   // FeedGrid / ShelfList
        private readonly Dictionary<string, DateTime> loadedAt = new Dictionary<string, DateTime>();
        private readonly View feedHost;
        private View feedView;     // feed on display, if any
        private readonly View embedHost;
        private readonly ImageView rowFadeLeft, rowFadeRight, rowFadeBottom;   // edge fades over the rows band (HomeSpec)
        private HomeSpec fadesFor;  // the home spec whose fade images are loaded
        private HomeSpec heroFor;   // the home spec the hero was built for
        private Hero hero;          // homes with a hero (HomeSpec.Hero), built on first use (Omega never pays for it)
        private bool heroShown;     // the backdrop is on screen (a managed mirror: no native read per key)
        private bool visible;       // this screen is the one on display (not under the player, not paused)
        private Rail rail;
        private bool tinted;       // hero home, second row or lower (the page shows the tint colour if the spec says so)
        private TextLabel updateBanner;
        private Screen shown;      // hosted screen on display, if any
        private Timer openTimer, prewarmTimer;
        private string signature;  // sections as last built: rebuild the rail only when they change
        private int current;       // section shown beside the rail
        private bool inRail;
        private bool avatarFocused;  // focus is on the top-left profile avatar (above the rail entries)
        private bool dirty = true;
        private bool playlistsStale;   // a playlist changed (Save to...): reload the Playlists entry

        public HomeScreen(App app) : base(app)
        {
            Root.BackgroundColor = Theme.Background;
            header = Widgets.Label("", Theme.TitleSize + 2, Theme.Text, 1200);
            header.Position = new Position(ContentX + Theme.FocusMargin, 44);
            Root.Add(header);
            feedHost = new View { Size = new Size(1920, 1080) };   // under the rail, which is added last
            Root.Add(feedHost);
            // Hero homes: fades over the rows band (above the feed, under the nav) so the left cards tuck under the
            // nav and both ends of a row fade out instead of clipping hard at the screen edges. Pre-rendered PNG
            // scrims (feathered at the top, flush to the screen edges) — no visible rectangle and no TV banding.
            // Their images come from the HomeSpec when first shown (SetFades).
            rowFadeLeft = new ImageView { Size = new Size(90, 620),   // just feathers the screen edge: the nav is folded away, cards sit at the edge
                                          Position = new Position(0, 460), FittingMode = FittingModeType.ScaleToFill };
            rowFadeRight = new ImageView { Size = new Size(260, 620),
                                          Position = new Position(1660, 460), FittingMode = FittingModeType.ScaleToFill };
            // Bottom fade: while on the featured first row, the next row peeking at the bottom is faded out.
            rowFadeBottom = new ImageView { Size = new Size(1920, 180),
                                            Position = new Position(0, 900), FittingMode = FittingModeType.ScaleToFill };
            rowFadeLeft.Hide();
            rowFadeRight.Hide();
            rowFadeBottom.Hide();
            Root.Add(rowFadeLeft);
            Root.Add(rowFadeRight);
            Root.Add(rowFadeBottom);
            embedHost = new View { Position = new Position(EmbedX, 0), Size = new Size(1920 - EmbedX, 1080),
                                   ClippingMode = ClippingModeType.ClipChildren };
            embedHost.Hide();
            Root.Add(embedHost);
        }

        // A newer GitHub release exists: the app cannot install itself, so point to the release page.
        public void ShowUpdate(string version, string url)
        {
            if (updateBanner == null)
            {
                updateBanner = Widgets.Label("", Theme.SmallSize, Theme.Text, 0, 0);
                updateBanner.BackgroundColor = Theme.Accent;
                Widgets.Round(updateBanner, 6);
                updateBanner.Position = new Position(1000, 50);
                Root.Add(updateBanner);
            }
            updateBanner.Text = "  " + T("New version {0} available: {1}", version, url.Replace("https://", "")) + "  ";
            // A Settings built ahead lacks the "What's new" row: built again when next opened.
            if (embedded.TryGetValue("settings", out Screen settings) && settings != shown)
            {
                DropEmbedded("settings");
            }
        }

        private IFeedView Feed => feedView as IFeedView;

        // Something to look at: rows of the open feed, or a hosted screen (the launch screen waits for this).
        public bool HasContent => Feed == null || Feed.Count > 0;

        private void DropEmbedded(string key)
        {
            embedHost.Remove(embedded[key].Root);
            embedded[key].Root.Dispose();
            embedded.Remove(key);
        }

        // Sections or the account changed: rebuild the rail and reload at the next safe point.
        public void InvalidateRows()
        {
            dirty = true;
        }

        // A hosted screen replacing itself (Settings after an app language change).
        public void ReplaceEmbedded(Screen old, Screen replacement)
        {
            foreach (KeyValuePair<string, Screen> e in embedded)
            {
                if (e.Value != old)
                {
                    continue;
                }
                old.OnHide();
                embedHost.Remove(old.Root);
                old.Root.Dispose();
                embedded[e.Key] = replacement;
                Host(replacement);
                if (shown == old)
                {
                    shown = replacement;
                    replacement.OnShow();
                }
                else
                {
                    replacement.Root.Hide();
                }
                return;
            }
        }

        public override void OnShow()
        {
            visible = true;
            if (dirty)
            {
                ApplyPending(reloadFeed: true);
            }
            else
            {
                // Back from another screen (often a video just watched): History has changed.
                loadedAt.Remove("history");
                if (sections[current].Key == "history" || (playlistsStale && sections[current].Key == "playlists"))
                {
                    playlistsStale = playlistsStale && sections[current].Key != "playlists";
                    ShowSection(current);
                }
                Feed?.RefreshProgress();
                shown?.OnShow();
            }
            RefreshAvatar();
            UpdateFocus();
            StartPrewarm();
        }

        public override void OnHide()
        {
            visible = false;
            openTimer?.Stop();
            prewarmTimer?.Stop();
            prewarmTimer = null;
            hero?.SetActive(false);   // a video preview gives the decoder back
            CardPreviews.Stop();
            shown?.OnHide();
        }

        public override void OnResume()
        {
            visible = true;   // back from the Home button / another HDMI source: previews and the ring start again
            UpdateFocus();
        }

        public override void OnPause()
        {
            visible = false;
            hero?.SetActive(false);   // leaving the app: release the decoder (re-armed by the next key press)
            CardPreviews.Stop();
            shown?.OnPause();
        }

        // Rebuilds what InvalidateRows asked for. reloadFeed: also refresh the feed on display.
        private void ApplyPending(bool reloadFeed)
        {
            if (!dirty)
            {
                return;
            }
            dirty = false;
            if (!Rebuild() && reloadFeed)
            {
                // Same entries, but their content changed (subscription, account): every feed is outdated.
                loadedAt.Clear();
                if (sections[current].Embed == null)
                {
                    ShowSection(current);
                }
            }
        }

        private List<Section> BuildSections()
        {
            bool signedIn = YouTube.SignedIn();
            var list = new List<Section>
            {
                new Section
                {
                    Key = "home", Title = T("Home"), Icon = "home", CacheKey = "home-shelves", Shelves = true, RefreshOnOpen = true,
                    Loader = signedIn ? (Func<string, Task<FeedPage>>)(c => YouTube.Browse("FEwhat_to_watch", c)) : null,
                    EmptyText = T("Sign in to your account (Account menu) to see your recommendations, or use Search and the menu sections."),
                },
                new Section { Key = "search", Title = T("Search"), Icon = "search", Embed = () => new SearchScreen(App) },
                new Section
                {
                    Key = "subscriptions", Title = T("Subscriptions"), Icon = "subscriptions", CacheKey = "subscriptions",
                    RefreshOnOpen = true,
                    Loader = signedIn ? (Func<string, Task<FeedPage>>)(c => YouTube.Browse("FEsubscriptions", c)) : null,
                    EmptyText = T("Sign in to your account (Account menu) to see the videos of your subscriptions."),
                },
                new Section
                {
                    Key = "history", Title = T("History"), Icon = "history", CacheKey = "history",
                    Loader = signedIn ? (Func<string, Task<FeedPage>>)(c => YouTube.Browse("FEhistory", c)) : null,
                    EmptyText = T("Sign in to your account (Account menu) to see your history."),
                },
                new Section
                {
                    // The account's music rows (signed in), YouTube Music's new releases, then its home's playlists (no
                    // account needed for those two).
                    Key = "music", Title = T("YouTube Music"), Icon = "music", CacheKey = "music-home", Shelves = true,
                    RefreshOnOpen = true,
                    Loader = c => YouTube.MusicHome(c),
                    EmptyText = T("YouTube Music is unavailable for now."),
                },
                new Section
                {
                    // Rows: Watch later's videos, the account's playlists, the saved ones. Not cached: a cached row
                    // would keep the generic row loader instead of Watch later's own one.
                    Key = "playlists", Title = T("Playlists"), Icon = "playlist_play", Shelves = true, RefreshOnOpen = true,
                    Loader = signedIn ? (Func<string, Task<FeedPage>>)PlaylistShelves : null,
                    EmptyText = T("Sign in to your account (Account menu) to see your playlists."),
                },
            };
            foreach (HomeRow row in App.Config.HomeRows)
            {
                if (!row.Visible)
                {
                    continue;
                }
                string query = row.Query;
                bool music = row.Icon == "music";   // a music section: its videos open in the music player
                list.Add(new Section
                {
                    Key = "search:" + query, Title = row.Title, Icon = row.Icon, CacheKey = "search:" + query,
                    Loader = music ? (Func<string, Task<FeedPage>>)(c => MusicSearch(query, c)) : c => YouTube.Search(query, c),
                });
            }
            list.Add(new Section { Key = "account", Title = T("Account"), Icon = "set_account", Embed = () => new AccountScreen(App) });
            list.Add(new Section { Key = "settings", Title = T("Settings"), Icon = "settings", Embed = () => new SettingsScreen(App) });
            return list;
        }

        // The Playlists entry as rows: "Watch later" (its videos, more as the row is scrolled), "Your playlists"
        // (Watch later and Liked videos cards first, then the created ones) and "Saved playlists" (others'
        // playlists and mixes). One page: the library comes whole from the core.
        private static async Task<FeedPage> PlaylistShelves(string continuation)
        {
            if (!string.IsNullOrEmpty(continuation))
            {
                return new FeedPage();
            }
            Task<FeedPage> watchLater = YouTube.PlaylistPage("WL");
            FeedPage library = await YouTube.LibraryPlaylists();
            FeedPage later = await watchLater;
            if (library.Error != null)
            {
                return library;
            }
            var page = new FeedPage();
            if (later.Error == null && later.Items.Count > 0)
            {
                page.Shelves.Add(new Shelf
                {
                    Title = T("Watch later"), Items = later.Items, Continuation = later.Continuation,
                    Loader = c => YouTube.PlaylistPage("WL", c),
                });
            }
            List<VideoItem> own = library.Items.FindAll(i => i.Owned), saved = library.Items.FindAll(i => !i.Owned);
            if (own.Count > 0)
            {
                page.Shelves.Add(new Shelf { Title = T("Your playlists"), Items = own, Loader = NoMore });
            }
            if (saved.Count > 0)
            {
                page.Shelves.Add(new Shelf { Title = T("Saved playlists"), Items = saved, Loader = NoMore });
            }
            return page;
        }

        private static Task<FeedPage> NoMore(string continuation) => Task.FromResult(new FeedPage());

        private static async Task<FeedPage> MusicSearch(string query, string continuation)
        {
            FeedPage page = await YouTube.Search(query, continuation);
            foreach (VideoItem v in page.Items)
            {
                v.Music = !v.Live;   // a live (radio stream) stays in the video player
            }
            return page;
        }

        // A video was saved to / removed from a playlist: the Playlists entry reloads when next on display.
        public void InvalidatePlaylists()
        {
            playlistsStale = true;
        }

        // Returns false when the sections are unchanged (nothing rebuilt).
        private bool Rebuild()
        {
            List<Section> next = BuildSections();
            var sig = new System.Text.StringBuilder();
            sig.Append(Theme.Generation).Append('\n');   // another interface (or the same plugin updated): new rail + feeds
            foreach (Section s in next)
            {
                sig.Append(s.Key).Append('|').Append(s.Title).Append('|').Append(s.Icon).Append('|').Append(s.Loader != null).Append('\n');
            }
            if (rail != null && sig.ToString() == signature)
            {
                return false;
            }
            signature = sig.ToString();
            // The page of the interface now in use (another theme may have left its colour or tint).
            tinted = false;
            Root.BackgroundColor = Theme.Background;
            string currentKey = rail != null && current < sections.Count ? sections[current].Key : null;
            sections.Clear();
            sections.AddRange(next);

            // Hosted screens carry texts of the previous language / account: rebuilt when next opened.
            foreach (string key in new List<string>(embedded.Keys))
            {
                if (embedded[key] != shown)
                {
                    DropEmbedded(key);
                }
            }
            // Feeds too (signed in / out, language, section list): built again when opened.
            foreach (View v in feeds.Values)
            {
                feedHost.Remove(v);
                v.Dispose();
            }
            feeds.Clear();
            loadedAt.Clear();
            feedView = null;

            if (rail != null)
            {
                Root.Remove(rail);
                rail.Dispose();
            }
            var entries = new List<Rail.Entry>();
            foreach (Section s in sections)
            {
                entries.Add(new Rail.Entry { Icon = s.Icon, Label = s.Title });
            }
            rail = new Rail(entries);
            Root.Add(rail);  // last: the expanded rail draws over the content
            embedHost.Position = new Position(EmbedX, 0);
            embedHost.Size = new Size(1920 - EmbedX, 1080);
            RefreshAvatar();

            int index = currentKey != null ? sections.FindIndex(s => s.Key == currentKey) : -1;
            if (index < 0)
            {
                // Signed out, Home has nothing: start on the first feed section instead.
                bool signedIn = sections[0].Loader != null;
                index = signedIn ? 0 : sections.FindIndex(s => s.Loader != null);
                index = Math.Max(0, index);
                inRail = !signedIn;
            }
            ShowSection(index);
            return true;
        }

        private void Host(Screen screen)
        {
            embedHost.Position = new Position(EmbedX, 0);          // the interface may have just changed
            embedHost.Size = new Size(1920 - EmbedX, 1080);
            View r = screen.Root;
            r.WidthResizePolicy = ResizePolicyType.Fixed;
            r.HeightResizePolicy = ResizePolicyType.Fixed;
            r.Size = new Size(1920, 1080);
            r.ParentOrigin = Tizen.NUI.ParentOrigin.TopLeft;
            r.PivotPoint = Tizen.NUI.PivotPoint.TopLeft;
            r.PositionUsesPivotPoint = true;
            r.Scale = new Vector3(EmbedScale, EmbedScale, 1f);
            r.Position = new Position(0, (1080 - 1080 * EmbedScale) / 2);
            embedHost.Add(r);
        }

        private void ShowSection(int index)
        {
            openTimer?.Stop();
            bool otherSection = index != current;
            current = index;
            Section s = sections[index];
            rail.Select(index);
            if (otherSection && hero != null)
            {
                hero.SetActive(false);
                hero.ClearArt();   // the new category's picture must not appear over the old one's
            }
            if (s.Embed != null)
            {
                Screen screen = EmbeddedFor(s);
                header.Hide();
                ShowFeed(null);
                if (shown != screen)
                {
                    HideEmbedded();
                    shown = screen;
                    screen.Root.Show();
                    screen.OnShow();
                }
                embedHost.Show();
                UpdateHero();   // a hosted screen covers the hero
                return;
            }
            HideEmbedded();
            embedHost.Hide();
            // A hero home shows the item info on the hero and gives each row its own title: no big section header.
            Widgets.SetVisible(header, Theme.Home.Header);
            header.Text = s.Title;
            bool built = feeds.ContainsKey(s.Key);
            View v = FeedFor(s);
            ShowFeed(v);
            UpdateHero();
            if (built)
            {
                Feed.RefreshProgress();
                if (s.RefreshOnOpen || !loadedAt.TryGetValue(s.Key, out DateTime at) || DateTime.Now - at > StaleAfter)
                {
                    loadedAt[s.Key] = DateTime.Now;
                    Feed.Refresh();
                }
            }
        }

        private void ShowFeed(View v)
        {
            if (feedView == v)
            {
                return;
            }
            if (feedView != null)
            {
                Feed.SetFocused(false);
                feedView.Hide();
            }
            feedView = v;
            if (v != null)
            {
                v.Show();
                Feed.Wake();
            }
        }

        // The entry's feed view, built (hidden) and loading on first use.
        private View FeedFor(Section s)
        {
            if (feeds.TryGetValue(s.Key, out View v))
            {
                return v;
            }
            // The home spec places the feed: rows (Home, or every feed in a Rows home) or a grid.
            HomeSpec home = Theme.Home;
            bool rows = s.Loader != null && (s.Shelves || home.Feeds == FeedLayout.Rows);
            if (rows)
            {
                // Under the rail: full width so cards scroll left under the translucent nav. Hero mode: row 0 is
                // shown over the hero backdrop; moving to a later row scrolls the list up to fill the screen and the
                // hero is hidden (handled in UpdateHero via RowChanged).
                RowsSpec r = home.Rows;
                int x = r.UnderRail ? 0 : ContentX;
                var list = new ShelfList(1920 - x, 1080 - r.Top, r, heroMode: home.Hero != null) { Position = new Position(x, r.Top) };
                if (home.Hero != null)
                {
                    list.RowChanged = UpdateHero;
                }
                list.Show(s.Shelves ? s.Loader : AsRows(s.Loader, s.Title, r), s.Shelves ? s.CacheKey : null);   // rows-from-a-flat-feed are not cached
                v = list;
            }
            else
            {
                int cx = home.GridLeft >= 0 ? home.GridLeft : ContentX;
                int gridTop = home.GridTop;
                var grid = new FeedGrid(1920 - cx, 1080 - gridTop) { Position = new Position(cx, gridTop) };
                grid.Show(s.Loader, s.CacheKey, s.EmptyText);
                v = grid;
            }
            v.Hide();
            feedHost.Add(v);
            feeds[s.Key] = v;
            loadedAt[s.Key] = DateTime.Now;
            return v;
        }

        // Rows homes: a flat feed (history, a topic search...) shown like Home. The first videos (FlatFeatured) are the
        // first row (over the hero backdrop when there is one); the rest follow as grid rows (GridColumns), loaded downward
        // as you go (the feed's next pages add rows). Where the feed has its own groups (subscriptions' "most
        // relevant" shelf) that group is the first titled row, as on Home, and the latest videos follow as the grid.
        private static Func<string, Task<FeedPage>> AsRows(Func<string, Task<FeedPage>> flat, string title, RowsSpec spec)
        {
            var pool = new List<VideoItem>();   // videos not yet placed: rows are filled five at a time
            bool featured = false, headingPending = false;
            int generation = 0;   // bumped by every first page: a next page still on its way from before is ignored
            return async c =>
            {
                int mine = string.IsNullOrEmpty(c) ? ++generation : generation;
                FeedPage page = await flat(c);
                if (page.Error != null || mine != generation)
                {
                    return page;   // (a stale page is dropped by the list too; it must not touch the pool)
                }
                var shelves = new List<Shelf>();
                if (string.IsNullOrEmpty(c))
                {
                    pool.Clear();
                    featured = false;
                    headingPending = false;
                    if (page.Highlights.Count > 0)
                    {
                        shelves.Add(new Shelf { Title = T("Most relevant"), Items = page.Highlights });
                        featured = true;
                        headingPending = true;   // the grid under it is introduced by "Latest"
                    }
                }
                pool.AddRange(page.Items);
                if (!featured)
                {
                    int n = Math.Min(spec.FlatFeatured, pool.Count);
                    shelves.Add(new Shelf { Title = title, Items = pool.GetRange(0, n) });
                    pool.RemoveRange(0, n);
                    featured = true;
                }
                bool end = string.IsNullOrEmpty(page.Continuation);
                while (pool.Count >= spec.GridColumns || (end && pool.Count > 0))
                {
                    int n = Math.Min(spec.GridColumns, pool.Count);
                    shelves.Add(new Shelf { Title = headingPending ? T("Latest") : "", Items = pool.GetRange(0, n), Grid = true });
                    pool.RemoveRange(0, n);
                    headingPending = false;
                }
                page.Shelves = shelves;
                return page;   // Continuation stays: the list asks for the next page (more grid rows) near its end
            };
        }

        private Screen EmbeddedFor(Section s)
        {
            if (!embedded.TryGetValue(s.Key, out Screen screen))
            {
                screen = s.Embed();
                embedded[s.Key] = screen;
                Host(screen);
                screen.Root.Hide();
            }
            return screen;
        }

        // While the remote rests, builds one entry not opened yet per tick: the hosted screens (whose
        // construction is the heavy part of their first opening), then the account feeds. Search sections
        // are left to be opened (each would cost a search request).
        private void StartPrewarm()
        {
            if (prewarmTimer != null)
            {
                return;
            }
            prewarmTimer = new Timer(500);
            prewarmTimer.Tick += (sender, e) => UiGuard.Tick("HomeScreen.prewarm", () =>
            {
                if (!UiWork.IdleFor(PrewarmIdleMs))
                {
                    return true;
                }
                foreach (Section s in sections)
                {
                    if (s.Embed != null && !embedded.ContainsKey(s.Key))
                    {
                        EmbeddedFor(s);
                        return true;
                    }
                }
                foreach (Section s in sections)
                {
                    if (s.Embed == null && s.Loader != null && !s.Key.StartsWith("search:") && !feeds.ContainsKey(s.Key))
                    {
                        FeedFor(s);
                        return true;
                    }
                }
                prewarmTimer = null;
                return false;
            });
            prewarmTimer.Start();
        }

        private void HideEmbedded()
        {
            if (shown != null)
            {
                shown.OnHide();
                shown.Root.Hide();
                shown = null;
            }
        }

        // The rail's entry opens once the focus rests on it.
        private void ScheduleOpen()
        {
            openTimer?.Stop();
            openTimer = new Timer(OpenDelayMs);
            openTimer.Tick += (s, e) => UiGuard.Tick("HomeScreen.open", () =>
            {
                if (inRail && rail.Index != current)
                {
                    ShowSection(rail.Index);
                    UpdateFocus();
                }
                return false;
            });
            openTimer.Start();
        }

        // Something to move to beside the rail.
        private bool ContentFocusable()
        {
            Section s = sections[current];
            if (s.Embed != null)
            {
                return true;
            }
            return Feed != null && Feed.Count > 0;
        }

        // Hero homes only: the focused item's artwork fills the backdrop; hidden for hosted screens and in Omega.
        private void UpdateHero()
        {
            // Not on display (a video is playing, the app is paused): a feed that finishes loading behind the player
            // must not start previews or touch the window's background, which belongs to the player then.
            if (!visible)
            {
                return;
            }
            HomeSpec home = Theme.Home;
            if (home.Hero == null && !tinted && !heroShown)
            {
                return;   // no hero (Omega): nothing to start or undo, whatever key this was
            }
            // The hero backdrop is for the first row only; on later rows (or Omega, or a hosted screen) it is
            // hidden and the rows scroll over the plain background like a normal list.
            bool heroSection = home.Hero != null && sections.Count > 0 && current < sections.Count && sections[current].Embed == null;
            bool onFirstRow = heroSection && (Feed?.FocusedRow ?? 0) == 0;
            VideoItem item = onFirstRow ? Feed?.FocusedItem : null;
            if (item == null)
            {
                // Later rows, a hosted screen, Omega, or nothing loaded yet in this category (just opened): no
                // backdrop, rather than the previous category's artwork, title and preview until the videos arrive.
                if (heroShown || tinted)
                {
                    hero?.SetActive(false);   // stops a video preview
                    ShowHero(false);
                }
                // From the second row down the page may turn the tint (Theme.PageTint), so the cards (with
                // their shadows) lift off it. (Set after the preview stopped: that hands the window back its opaque
                // background.)
                tinted = heroSection && !onFirstRow;
                Root.BackgroundColor = tinted && home.TintBelowFirstRow ? Theme.PageTint : Theme.Background;
                // Rows 2+: the focused card plays its animated preview (setting on, content focused).
                CardPreviews.Show(tinted && App.Config.CardPreview && !inRail && shown == null ? Feed?.FocusedCardView as Card : null);
                return;
            }
            CardPreviews.Stop();
            if (tinted)
            {
                tinted = false;
                Root.BackgroundColor = Theme.Background;   // back on the first row; the video plane handles its own see-through
            }
            EnsureHero();
            ShowHero(true);
            hero.SetActive(true);
            hero.SetUpcoming(Feed.ItemsAfterFocus(2));   // their streams are resolved ahead
            hero.Display(item);
            hero.AttachRing(Feed.FocusedCardView);   // preview countdown on that card's corner
        }

        // The backdrop and the edge fades that go with it, shown or hidden together.
        private void ShowHero(bool show)
        {
            heroShown = show;
            if (hero != null)
            {
                Widgets.SetVisible(hero, show);
            }
            HomeSpec home = Theme.Home;
            if (show && fadesFor != home)
            {
                fadesFor = home;
                SetFade(rowFadeLeft, home.FadeLeft);
                SetFade(rowFadeRight, home.FadeRight);
                SetFade(rowFadeBottom, home.FadeBottom);
            }
            Widgets.SetVisible(rowFadeLeft, show && home.FadeLeft != null);
            Widgets.SetVisible(rowFadeRight, show && home.FadeRight != null);
            Widgets.SetVisible(rowFadeBottom, show && home.FadeBottom != null);
        }

        private static void SetFade(ImageView fade, string image)
        {
            fade.ResourceUrl = image != null ? Theme.ImagePath(image) : "";
        }

        // Backmost layer of the home: built the first time a hero home needs it, for the HomeSpec in use. The
        // built-in specs are shared instances, so switching between the built-in interfaces keeps it.
        private void EnsureHero()
        {
            HomeSpec home = Theme.Home;
            if (hero != null && heroFor == home)
            {
                return;
            }
            if (hero != null)
            {
                // Another interface (a plugin) with its own hero geometry and images.
                hero.Release();
                Root.Remove(hero);
                hero.Dispose();
            }
            heroFor = home;
            hero = new Hero(App, home.Hero, home.Rows);
            // While its video preview plays, the TV's video plane (under the window) must show through.
            hero.SeeThrough = on =>
            {
                Root.BackgroundColor = on ? Color.Transparent : Theme.Background;
                Window.Instance.BackgroundColor = on ? Color.Transparent : Color.Black;
            };
            hero.Hide();
            Root.Add(hero);
            hero.LowerToBottom();
        }

        private void UpdateFocus()
        {
            rail.SetFocused(inRail && !avatarFocused);
            rail.SetAvatarFocused(inRail && avatarFocused);
            Feed?.SetFocused(!inRail && shown == null);
            UpdateHero();
        }

        // Shows the active account's photo on the top-left avatar (default icon when signed out).
        private void RefreshAvatar()
        {
            ProfileAccount active = YouTube.Accounts().Find(a => a.Active);
            rail?.SetAvatar(active?.Photo);
        }

        // OK on the avatar: cycle to the next signed-in account and reload; with fewer than two accounts, open
        // the Account screen instead (to add or manage one).
        private void CycleAccount()
        {
            List<ProfileAccount> accts = YouTube.Accounts();
            if (accts.Count < 2)
            {
                int ai = sections.FindIndex(s => s.Key == "account");
                if (ai >= 0)
                {
                    avatarFocused = false;
                    ShowSection(ai);
                    inRail = ContentFocusable() ? false : inRail;
                }
                return;
            }
            int idx = accts.FindIndex(a => a.Active);
            ProfileAccount next = accts[(idx + 1) % accts.Count];
            if (YouTube.SwitchAccount(next.Id))
            {
                rail.SetAvatar(next.Photo);
                InvalidateRows();
                ApplyPending(reloadFeed: true);
            }
        }

        public override bool OnKey(string key)
        {
            visible = true;   // a key can only come to the screen on display (belt and braces for a missed resume)
            bool back = key == "XF86Back" || key == "Escape";
            if (inRail)
            {
                if (avatarFocused)
                {
                    switch (key)
                    {
                        case "Down":
                            avatarFocused = false;   // back down to the first rail entry
                            break;
                        case "Right":
                        case "Return":
                            CycleAccount();
                            break;
                        default:
                            if (back || key == "Left")
                            {
                                avatarFocused = false;
                            }
                            else
                            {
                                return true;
                            }
                            break;
                    }
                    UpdateFocus();
                    return true;
                }
                switch (key)
                {
                    case "Up":
                        if (rail.Index == 0)
                        {
                            avatarFocused = true;   // above the first entry sits the profile avatar
                        }
                        else
                        {
                            rail.Move(-1);
                            ScheduleOpen();
                        }
                        break;
                    case "Down":
                        rail.Move(1);
                        ScheduleOpen();
                        break;
                    case "Right":
                    case "Return":
                        if (rail.Index != current)
                        {
                            ShowSection(rail.Index);
                        }
                        if (ContentFocusable())
                        {
                            inRail = false;
                        }
                        break;
                    default:
                        if (back)
                        {
                            return false;   // asks to quit the app
                        }
                        return true;
                }
                UpdateFocus();
                return true;
            }

            if (shown != null)
            {
                // A hosted screen: Back / Left it does not use bring the focus back to the rail.
                if (!shown.OnKey(key) && (back || key == "Left"))
                {
                    inRail = true;
                }
                ApplyPending(reloadFeed: false);
            }
            else if (back)
            {
                inRail = true;
            }
            else if (key == "Return")
            {
                VideoItem item = Feed?.FocusedItem;
                if (item != null)
                {
                    // A preview playing: the full player carries on from where it is (the preview stops first).
                    long from = hero?.TakeVideoPosition(item.Id) ?? -1;
                    App.Play(item, from);
                }
                return true;
            }
            else if (Feed != null && !Feed.Move(key) && key == "Left")
            {
                inRail = true;
            }
            UpdateFocus();
            return true;
        }
    }
}
