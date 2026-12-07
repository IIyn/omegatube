using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using OmegaTube.Util;

namespace OmegaTube.Data
{
    public class VideoItem
    {
        public string Id, Title, Channel, Duration, Published, Thumbnail;
        public long Views = -1;   // view count (live: viewers), -1 when unknown; worded by I18n.Views / Watching
        public string Preview = "";   // animated-preview WebP (richThumbnail), empty when none
        public bool Live;
        public int WatchedPercent;   // account progress reported by YouTube (0 when unknown)
        // Playlist / mix card: plays Id within PlaylistId. Videos of a playlist keep Kind "video" + PlaylistId.
        public string PlaylistId = "";
        public string Kind = "video";   // video | playlist | mix
        public bool IsList => Kind == "playlist" || Kind == "mix";
        public bool Owned;   // the account's playlists section: created by the account (else saved from someone else)
        public bool Music;   // a song / music video / album (YouTube Music, a music section): opens in the music player
    }

    // A song as YouTube Music describes it (artist and album rather than a video's channel).
    public class MusicTrack
    {
        public string Id = "", Title = "", Artist = "", Album = "", Year = "", Thumbnail = "";
        public bool Square;        // album cover (else a 16:9 video thumbnail)
        public long DurationS;

        public VideoItem ToItem(string playlistId = "") => new VideoItem
        {
            Id = Id, Title = Title, Channel = Artist, Duration = "", Published = "",
            Thumbnail = "https://i.ytimg.com/vi/" + Id + "/mqdefault.jpg", PlaylistId = playlistId ?? "",
        };
    }

    // YouTube Music's "up next" for a video: the track, the ones after it, and where its lyrics are.
    public class MusicQueue
    {
        public MusicTrack Track;
        public List<MusicTrack> Tracks = new List<MusicTrack>();
        public string PlaylistId = "", LyricsId = "";
        public string Error;   // null on success
    }

    public class LyricLine
    {
        public long StartMs = -1;   // -1: plain lyrics
        public string Text = "";
    }

    public class Lyrics
    {
        public List<LyricLine> Lines = new List<LyricLine>();
        public bool Synced;
        public string Source = "";
        public bool None;      // no source has lyrics for this song
        public string Error;   // null on success / none
    }

    // An animated preview decoded by the core into one sprite-sheet image: Frames cells of a Cols x Rows grid
    // (row-major), each shown DelayMs. Path is the BMP on disk.
    public class PreviewSheet
    {
        public string Path;
        public int Cols, Rows, Frames, DelayMs;
        public bool None;   // the video has no animated preview (nothing to retry)
    }

    public class SkipSegment
    {
        public string Category;
        public long StartMs, EndMs;
        public bool Done;   // skipped once (or passed): never re-triggered
    }

    // One entry of the quality panel: the format a height cap selects.
    public class VideoQuality
    {
        public int Width, Height, Fps;
        public string Codec;   // avc1 | vp9 | av01
    }

    public class AudioTrack
    {
        public string Id, Name;
        public bool Default;
    }

    public class CaptionTrack
    {
        public string Url, Lang, Name;
        public bool Auto, Translatable;
    }

    public class CaptionCue
    {
        public long StartMs, EndMs;
        public string Text;
    }

    // What the core resolved for the playing video: formats, audio languages, subtitles, details.
    public class PlaybackInfo
    {
        public List<VideoQuality> Qualities = new List<VideoQuality>();   // highest first
        public VideoQuality Current;
        public bool Live;
        public string Title = "", Author = "", Description = "", Views = "", ChannelId = "";
        public List<AudioTrack> AudioTracks = new List<AudioTrack>();     // empty: single-language video
        public string AudioTrack = "";                                    // playing track id
        public List<CaptionTrack> Captions = new List<CaptionTrack>();
        public Dictionary<string, string> Translations = new Dictionary<string, string>();  // code -> name
    }

    // Watch-page details and the account's state for the playing video.
    public class VideoDetails
    {
        public string ChannelId = "", Channel = "", ChannelAvatar = "", Subscribers = "", Date = "";
        public long Likes = -1, Dislikes = -1;      // Return YouTube Dislike estimates
        public string LikeStatus = "";             // LIKE | DISLIKE | INDIFFERENT | "" (signed out)
        public int Subscribed = -1;                // 1 / 0 / -1 unknown
        public List<Chapter> Chapters = new List<Chapter>();   // in order, empty when the video has none
        public string Error;
    }

    // A chapter of the video: where it starts and its title (YouTube's seek bar markers).
    public class Chapter
    {
        public long StartMs;
        public string Title = "", Thumbnail = "";
    }

    // A top-level comment (texts as YouTube displays them).
    public class Comment
    {
        public string Id = "", Author = "", Avatar = "", Text = "", Published = "", Likes = "", Replies = "", ReplyToken = "";
        public bool Pinned, Creator, Hearted, Liked, Disliked;
    }

    // A page of comments; the first one also carries the header (count, sort tokens, posting params).
    public class CommentPage
    {
        public List<Comment> Items = new List<Comment>();
        public string Continuation = "", Count = "", SortTop = "", SortNewest = "", CreateParams = "";
        public bool Disabled;
        public string Error;
    }

    // A playlist of the "Save to..." menu (Watch later first, then the account's own ones).
    public class PlaylistOption
    {
        public string Id = "", Title = "", Privacy = "";   // PUBLIC | UNLISTED | PRIVATE
        public bool Contains;                               // the video is in it
    }

    public class AccountInfo
    {
        public string Name, Handle, Photo, Error;
    }

    // One signed-in account for the profile picker / switcher.
    public class ProfileAccount
    {
        public string Id, Name, Handle, Photo;
        public bool Active;
    }

    // Why a video could not start (see omega_player_last_error).
    public class PlayError
    {
        public string Kind = "other";   // login | age | upcoming | unplayable | unavailable | rate_limited | http | network | formats | player | other
        public string Status = "";      // YouTube's playabilityStatus or "HTTP_<code>"
        public string Reason = "";      // YouTube's own message, in the app language
        public string Detail = "";      // technical error
        public bool SignedIn;
    }

    public class FeedPage
    {
        public List<VideoItem> Items = new List<VideoItem>();
        public List<VideoItem> Highlights = new List<VideoItem>();  // subscriptions: YouTube's "most relevant" shelf
        public string Continuation = "";
        public string Title = "";   // playlists, channels
        public string Avatar = "", Subscribers = "";   // channels
        public List<Shelf> Shelves = new List<Shelf>();   // home: rows by topic (Items then empty)
        public string Error;
    }

    // A titled row of the home; Continuation gives more items of that row (YouTube.Browse("", token)).
    public class Shelf
    {
        public string Title = "";
        public List<VideoItem> Items = new List<VideoItem>();
        public string Continuation = "";
        public Func<string, Task<FeedPage>> Loader;   // more items of this row; null: YouTube.Browse("", Continuation)
        public bool Grid;   // rows homes (HomeSpec.Feeds): a fixed row of the grid under the featured row (no sliding, an optional heading)
    }

    // Async wrappers over the native core's YouTube data calls (network runs on the thread pool,
    // continuations come back on the UI thread through the Tizen synchronization context).
    public static class YouTube
    {
        public static Task<FeedPage> Search(string query, string continuation = "")
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtSearch(query, continuation ?? ""))));
        }

        // The videos after videoId in a playlist / mix (page.Title: the list's name).
        public static Task<FeedPage> Playlist(string videoId, string playlistId)
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtPlaylist(videoId, playlistId))));
        }

        // A whole playlist, in order and paged (page.Title on the first page).
        public static Task<FeedPage> PlaylistPage(string playlistId, string continuation = "")
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtPlaylistPage(playlistId, continuation ?? ""))));
        }

        // The account's playlists: Watch later and Liked videos first, then the created and saved ones
        // (VideoItem.Owned tells them apart). Items are playlist / mix cards: Id = first video, Duration = video count.
        public static Task<FeedPage> LibraryPlaylists()
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtLibraryPlaylists());
                FeedPage page = ToPage(root);
                List<object> raw = Json.Arr(root, "items") ?? new List<object>();
                for (int i = 0; i < page.Items.Count && i < raw.Count; i++)
                {
                    page.Items[i].Owned = Json.Bool(raw[i], "owned");
                }
                return page;
            });
        }

        // The "Save to..." menu of a video. Null on error.
        public static Task<List<PlaylistOption>> PlaylistOptions(string videoId)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtPlaylistOptions(videoId));
                if (Json.Str(root, "error", null) != null)
                {
                    return null;
                }
                var list = new List<PlaylistOption>();
                foreach (object o in Json.Arr(root, "playlists") ?? new List<object>())
                {
                    list.Add(new PlaylistOption
                    {
                        Id = Json.Str(o, "id"), Title = Json.Str(o, "title"), Privacy = Json.Str(o, "privacy"),
                        Contains = Json.Bool(o, "contains"),
                    });
                }
                return list;
            });
        }

        // Adds / removes a video in one of the account's playlists ("WL" = Watch later). Returns the error or null.
        public static Task<string> PlaylistEdit(string playlistId, string videoId, bool add) =>
            Task.Run(() => Json.Str(Call(NativeCore.YtPlaylistEdit(playlistId, videoId, add)), "error", null));

        // Creates a playlist (privacy PUBLIC | UNLISTED | PRIVATE) holding videoId. Returns (its id or null, error or null).
        public static Task<(string, string)> PlaylistCreate(string title, string privacy, string videoId)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtPlaylistCreate(title, privacy, videoId ?? ""));
                string error = Json.Str(root, "error", null);
                return (error == null ? Json.Str(root, "playlistId") : null, error);
            });
        }

        public static Task<FeedPage> Channel(string channelId, string continuation = "")
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtChannel(channelId, continuation ?? ""))));
        }

        public static Task<VideoDetails> Details(string videoId)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtDetails(videoId));
                var chapters = new List<Chapter>();
                foreach (object c in Json.Arr(root, "chapters") ?? new List<object>())
                {
                    chapters.Add(new Chapter
                    {
                        StartMs = (long)Json.Num(c, "start"), Title = Json.Str(c, "title"), Thumbnail = Json.Str(c, "thumbnail"),
                    });
                }
                return new VideoDetails
                {
                    Chapters = chapters,
                    ChannelId = Json.Str(root, "channelId"), Channel = Json.Str(root, "channel"),
                    ChannelAvatar = Json.Str(root, "channelAvatar"), Subscribers = Json.Str(root, "subscribers"),
                    Date = Json.Str(root, "date"), Likes = (long)Json.Num(root, "likes", -1),
                    Dislikes = (long)Json.Num(root, "dislikes", -1), LikeStatus = Json.Str(root, "likeStatus"),
                    Subscribed = (int)Json.Num(root, "subscribed", -1), Error = Json.Str(root, "error", null),
                };
            });
        }

        // Downloads and decodes a video's animated preview into a sprite sheet at `path`. url: the item's preview
        // URL, or "" to look it up by id. Null on a (possibly transient) failure; None = the video has no preview.
        public static Task<PreviewSheet> Preview(string videoId, string url, string path)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.PreviewSheet(videoId, url ?? "", path));
                if (Json.Str(root, "error", null) != null)
                {
                    return Json.Bool(root, "none") ? new PreviewSheet { None = true } : null;
                }
                var sheet = new PreviewSheet
                {
                    Path = path, Cols = (int)Json.Num(root, "cols"), Rows = (int)Json.Num(root, "rows"),
                    Frames = (int)Json.Num(root, "frames"), DelayMs = (int)Json.Num(root, "delay", 100),
                };
                sheet.Frames = Math.Min(sheet.Frames, sheet.Cols * sheet.Rows);   // never a cell past the sheet
                return sheet.Cols > 0 && sheet.Rows > 0 && sheet.Frames > 0 ? sheet : null;
            });
        }

        // "like" | "dislike" | "none". Returns the error, or null.
        public static Task<string> Rate(string videoId, string rating) =>
            Task.Run(() => Json.Str(Call(NativeCore.YtRate(videoId, rating)), "error", null));

        public static Task<string> Subscribe(string channelId, bool subscribe) =>
            Task.Run(() => Json.Str(Call(NativeCore.YtSubscribe(channelId, subscribe)), "error", null));

        // continuation: "" = first page, else a page / sort continuation.
        public static Task<CommentPage> Comments(string videoId, string continuation = "")
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtComments(videoId, continuation ?? ""));
                var page = new CommentPage
                {
                    Continuation = Json.Str(root, "continuation"), Count = Json.Str(root, "count"),
                    SortTop = Json.Str(root, "sortTop"), SortNewest = Json.Str(root, "sortNewest"),
                    CreateParams = Json.Str(root, "createParams"), Disabled = Json.Bool(root, "disabled"),
                    Error = Json.Str(root, "error", null),
                };
                foreach (object o in Json.Arr(root, "items") ?? new List<object>())
                {
                    page.Items.Add(ToComment(o));
                }
                return page;
            });
        }

        // Returns (the created comment or null, error or null).
        public static Task<(Comment, string)> PostComment(string createParams, string text)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtPostComment(createParams, text));
                string error = Json.Str(root, "error", null);
                object c = Json.Obj(root, "comment");
                return (error == null && c != null ? ToComment(c) : null, error);
            });
        }

        // A reply in the thread of commentId. Returns (the created reply or null, error or null).
        public static Task<(Comment, string)> PostReply(string videoId, string commentId, string text)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtPostReply(videoId, commentId, text));
                string error = Json.Str(root, "error", null);
                object c = Json.Obj(root, "comment");
                return (error == null && c != null ? ToComment(c) : null, error);
            });
        }

        // action: like, unlike, dislike, undislike. Returns the error or null.
        public static Task<string> CommentAction(string videoId, string commentId, string action) =>
            Task.Run(() => Json.Str(Call(NativeCore.YtCommentAction(videoId, commentId, action)), "error", null));

        private static Comment ToComment(object o)
        {
            return new Comment
            {
                Id = Json.Str(o, "id"), Author = Json.Str(o, "author"), Avatar = Json.Str(o, "avatar"),
                Text = Json.Str(o, "text"), Published = Json.Str(o, "published"), Likes = Json.Str(o, "likes"),
                Replies = Json.Str(o, "replies"), Pinned = Json.Bool(o, "pinned"), Creator = Json.Bool(o, "creator"),
                Hearted = Json.Bool(o, "hearted"), ReplyToken = Json.Str(o, "replyToken"),
                Liked = Json.Bool(o, "liked"), Disliked = Json.Bool(o, "disliked"),
            };
        }

        public static Task<FeedPage> Related(string videoId)
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtRelated(videoId))));
        }

        // Signed-in feeds: FEwhat_to_watch (recommended), FEsubscriptions, FEhistory.
        public static Task<FeedPage> Browse(string browseId, string continuation = "")
        {
            return Task.Run(() => ToPage(Call(NativeCore.YtBrowse(browseId, continuation ?? ""))));
        }

        private static FeedPage ToPage(object root)
        {
            {
                var page = new FeedPage();
                page.Error = Json.Str(root, "error", null);
                page.Items = ToItems(root, "items");
                page.Highlights = ToItems(root, "highlights");
                page.Continuation = Json.Str(root, "continuation");
                page.Title = Json.Str(root, "title");
                page.Avatar = Json.Str(root, "avatar");
                page.Subscribers = Json.Str(root, "subscribers");
                foreach (object s in Json.Arr(root, "shelves") ?? new List<object>())
                {
                    page.Shelves.Add(new Shelf { Title = Json.Str(s, "title"), Items = ToItems(s, "items"), Continuation = Json.Str(s, "continuation") });
                }
                return page;
            }
        }

        // Feed items as the core's JSON (and the feed cache) writes them.
        public static List<VideoItem> ToItems(object root, string key)
        {
            var items = new List<VideoItem>();
            foreach (object o in Json.Arr(root, key) ?? new List<object>())
            {
                items.Add(new VideoItem
                {
                    Id = Json.Str(o, "id"),
                    Title = Json.Str(o, "title"),
                    Channel = Json.Str(o, "channel"),
                    Duration = Json.Str(o, "duration"),
                    Views = (long)Json.Num(o, "views", -1),   // a text in caches older than 1.7.2: unknown
                    Published = Json.Str(o, "published"),
                    Thumbnail = Json.Str(o, "thumbnail"),
                    Preview = Json.Str(o, "preview"),
                    Live = Json.Bool(o, "live"),
                    WatchedPercent = (int)Json.Num(o, "watched"),
                    PlaylistId = Json.Str(o, "playlistId"),
                    Kind = Json.Str(o, "kind", "video"),
                    Music = Json.Bool(o, "music"),
                });
            }
            return items;
        }

        public static Task<List<string>> Suggest(string query)
        {
            return Task.Run(() =>
            {
                var list = new List<string>();
                foreach (object o in Json.Arr(Call(NativeCore.YtSuggest(query)), "suggestions") ?? new List<object>())
                {
                    if (o is string s)
                    {
                        list.Add(s);
                    }
                }
                return list;
            });
        }

        public static Task<List<SkipSegment>> SponsorSegments(string videoId)
        {
            return Task.Run(() =>
            {
                var list = new List<SkipSegment>();
                foreach (object o in Json.Arr(Call(NativeCore.SbSegments(videoId)), "segments") ?? new List<object>())
                {
                    list.Add(new SkipSegment
                    {
                        Category = Json.Str(o, "category"),
                        StartMs = (long)(Json.Num(o, "start") * 1000),
                        EndMs = (long)(Json.Num(o, "end") * 1000),
                    });
                }
                list.Sort((a, b) => a.StartMs.CompareTo(b.StartMs));
                return list;
            });
        }

        // YouTube Music's home: rows of songs, albums and playlists (items flagged Music); continuation = more rows.
        public static Task<FeedPage> MusicHome(string continuation = "")
        {
            return Task.Run(() =>
            {
                FeedPage page = ToPage(Call(NativeCore.MusicHome(continuation ?? "")));
                foreach (Shelf s in page.Shelves)
                {
                    s.Loader = c => Task.FromResult(new FeedPage());   // a row comes whole
                }
                return page;
            });
        }

        // YouTube Music's verdict on a video: a song or an official music video (true), anything else (false);
        // null when it could not be asked.
        public static Task<bool?> IsMusic(string videoId)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.MusicType(videoId));
                return Json.Str(root, "error", null) != null ? (bool?)null : Json.Bool(root, "music");
            });
        }

        public static Task<MusicQueue> MusicQueue(string videoId, string playlistId = "")
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.MusicQueue(videoId, playlistId ?? ""));
                var q = new MusicQueue { Error = Json.Str(root, "error", null) };
                if (q.Error != null)
                {
                    return q;
                }
                q.Track = ToTrack(Json.Obj(root, "track"));
                foreach (object o in Json.Arr(root, "tracks") ?? new List<object>())
                {
                    q.Tracks.Add(ToTrack(o));
                }
                q.PlaylistId = Json.Str(root, "playlistId");
                q.LyricsId = Json.Str(root, "lyricsId");
                return q;
            });
        }

        public static Task<Lyrics> Lyrics(MusicTrack track, string lyricsId)
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.MusicLyrics(track.Id, lyricsId ?? "", track.Title, track.Artist, track.Album, (int)track.DurationS));
                var l = new Lyrics
                {
                    Error = Json.Str(root, "error", null), None = Json.Bool(root, "none"),
                    Synced = Json.Bool(root, "synced"), Source = Json.Str(root, "source"),
                };
                foreach (object o in Json.Arr(root, "lines") ?? new List<object>())
                {
                    l.Lines.Add(new LyricLine { StartMs = (long)Json.Num(o, "t", -1), Text = Json.Str(o, "text") });
                }
                return l;
            });
        }

        private static MusicTrack ToTrack(object o) => new MusicTrack
        {
            Id = Json.Str(o, "id"), Title = Json.Str(o, "title"), Artist = Json.Str(o, "artist"), Album = Json.Str(o, "album"),
            Year = Json.Str(o, "year"), Thumbnail = Json.Str(o, "thumbnail"), Square = Json.Bool(o, "square"),
            DurationS = (long)Json.Num(o, "duration"),
        };

        public static bool SignedIn() => Json.Bool(Call(NativeCore.AuthStatus()), "signedIn");

        // {deviceCode, userCode, verificationUrl, qrUrl, interval, expiresIn} or {error}
        public static Task<object> BeginSignIn() => Task.Run(() => Call(NativeCore.AuthBegin()));

        // "pending" | "slow_down" | "done" | "denied" | "expired" | "failed"
        public static Task<string> PollSignIn(string deviceCode) =>
            Task.Run(() => Json.Str(Call(NativeCore.AuthPoll(deviceCode)), "status", "failed"));

        public static void SignOut() => NativeCore.AuthSignOut();

        // QR modules as rows of '0'/'1'.
        public static List<string> Qr(string text)
        {
            var rows = new List<string>();
            foreach (object o in Json.Arr(Call(NativeCore.QrEncode(text)), "rows") ?? new List<object>())
            {
                rows.Add(o as string ?? "");
            }
            return rows;
        }

        // Why the last PlayerCreateYouTube failed. No network call.
        public static PlayError LastPlayError()
        {
            object root = Call(NativeCore.PlayerLastError());
            return new PlayError
            {
                Kind = Json.Str(root, "kind", "other"), Status = Json.Str(root, "status"), Reason = Json.Str(root, "reason"),
                Detail = Json.Str(root, "detail"), SignedIn = Json.Bool(root, "signedIn"),
            };
        }

        // What the player resolved (qualities, audio tracks, captions...). No network call.
        public static PlaybackInfo Playback(IntPtr player)
        {
            object root = Call(NativeCore.PlayerFormats(player));
            var info = new PlaybackInfo
            {
                Live = Json.Bool(root, "live", false),
                Title = Json.Str(root, "title"),
                Author = Json.Str(root, "author"),
                Description = Json.Str(root, "description"),
                Views = Json.Str(root, "views"),
                ChannelId = Json.Str(root, "channelId"),
                AudioTrack = Json.Str(root, "audioTrack"),
            };
            object cur = Json.Obj(root, "current");
            info.Current = cur != null ? ToQuality(cur) : null;
            foreach (object o in Json.Arr(root, "available") ?? new List<object>())
            {
                info.Qualities.Add(ToQuality(o));
            }
            foreach (object o in Json.Arr(root, "audioTracks") ?? new List<object>())
            {
                info.AudioTracks.Add(new AudioTrack { Id = Json.Str(o, "id"), Name = Json.Str(o, "name"), Default = Json.Bool(o, "default") });
            }
            foreach (object o in Json.Arr(root, "captions") ?? new List<object>())
            {
                info.Captions.Add(new CaptionTrack
                {
                    Url = Json.Str(o, "url"), Lang = Json.Str(o, "lang"), Name = Json.Str(o, "name"),
                    Auto = Json.Bool(o, "auto"), Translatable = Json.Bool(o, "translatable"),
                });
            }
            foreach (object o in Json.Arr(root, "translations") ?? new List<object>())
            {
                info.Translations[Json.Str(o, "code")] = Json.Str(o, "name");
            }
            return info;
        }

        // Timed subtitle lines of a caption track, machine-translated when translateTo is set. Null on error.
        public static Task<List<CaptionCue>> Captions(string url, string translateTo = "")
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.YtCaptions(url, translateTo ?? ""));
                if (Json.Str(root, "error", null) != null)
                {
                    return null;
                }
                var list = new List<CaptionCue>();
                foreach (object o in Json.Arr(root, "cues") ?? new List<object>())
                {
                    list.Add(new CaptionCue { StartMs = (long)Json.Num(o, "start"), EndMs = (long)Json.Num(o, "end"), Text = Json.Str(o, "text") });
                }
                list.Sort((a, b) => a.StartMs.CompareTo(b.StartMs));
                return list;
            });
        }

        public static Task<AccountInfo> Account()
        {
            return Task.Run(() =>
            {
                object root = Call(NativeCore.AuthAccount());
                return new AccountInfo
                {
                    Name = Json.Str(root, "name"), Handle = Json.Str(root, "handle"), Photo = Json.Str(root, "photo"),
                    Error = Json.Str(root, "error", null),
                };
            });
        }

        // All signed-in accounts (cached profiles; no network call). The active one has Active == true.
        public static List<ProfileAccount> Accounts()
        {
            var list = new List<ProfileAccount>();
            foreach (object o in Json.Arr(Call(NativeCore.AuthAccounts()), "accounts") ?? new List<object>())
            {
                list.Add(new ProfileAccount
                {
                    Id = Json.Str(o, "id"), Name = Json.Str(o, "name"), Handle = Json.Str(o, "handle"),
                    Photo = Json.Str(o, "photo"), Active = Json.Bool(o, "active"),
                });
            }
            return list;
        }

        // Makes the account with this id active. True on success.
        public static bool SwitchAccount(string id) => Json.Str(Call(NativeCore.AuthSwitch(id)), "error", null) == null;

        private static VideoQuality ToQuality(object o)
        {
            return new VideoQuality { Width = (int)Json.Num(o, "width"), Height = (int)Json.Num(o, "height"), Fps = (int)Json.Num(o, "fps"), Codec = Json.Str(o, "codec") };
        }

        public static object Call(IntPtr json)
        {
            try
            {
                return Json.Parse(NativeCore.Utf8(json));
            }
            catch (Exception e)
            {
                return new Dictionary<string, object> { ["error"] = e.Message };
            }
            finally
            {
                NativeCore.Free(json);
            }
        }
    }
}
