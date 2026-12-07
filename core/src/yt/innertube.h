#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "net/http.h"

namespace omega::yt {

struct Format {
    int itag = 0;
    std::string url;
    std::string mime;    // e.g. video/mp4
    std::string codecs;  // e.g. avc1.64002A
    int width = 0, height = 0, fps = 0;
    int64_t bitrate = 0;
    int64_t content_length = 0;
    int audio_sample_rate = 0, audio_channels = 0;
    // Videos with several audio languages (dubbed): the same itags once per track.
    std::string audio_track_id;    // e.g. "fr.3", "en.4" (empty: single-track video)
    std::string audio_track_name;  // e.g. "Français (doublage)", "English (United States) original"
    bool audio_default = false;
    bool is_video() const { return mime.compare(0, 6, "video/") == 0; }
    bool is_audio() const { return mime.compare(0, 6, "audio/") == 0; }
    // "avc1", "vp9" or "av01" for the video codecs we can play (8-bit SDR only), else "".
    std::string video_codec() const;
};

// One entry of a feed (search results, channel videos...).
struct FeedItem {
    std::string video_id, title, channel, duration, published, thumbnail;
    // The view (live: viewer) count as YouTube writes it in the client language ("1,2 M de vues", "32K"): only
    // read by the parsers; the app gets view_count(views_text) and words it itself.
    std::string views_text;
    // Animated preview (richThumbnail.movingThumbnailRenderer): an animated WebP shown on hover where YouTube
    // offers one; empty otherwise.
    std::string preview;
    // Playlists and mixes: playlist_id + the first video to play (video_id). Videos inside a playlist
    // (Client::playlist) keep kind "video" with the playlist_id they belong to.
    std::string playlist_id;
    std::string kind = "video";  // "video" | "playlist" | "mix"
    bool is_live = false;
    int watched_percent = 0;  // account's progress as YouTube reports it (signed-in feeds)
    bool music = false;       // from YouTube Music: the app opens it in its music player
};

// "1,2 M de vues" -> 1200000, "32K" -> 32000, "12 тыс. просмотров" -> 12000, "1,234 views" -> 1234: the count
// in a YouTube view / viewer text, in the client language (cfg::language()); -1 when there is none.
int64_t view_count(const std::string& text);

// A titled row of the TV home ("Recommandations", "Jeux vidéo"...); continuation = more items of that row.
struct Shelf {
    std::string title;
    std::vector<FeedItem> items;
    std::string continuation;
};

struct Feed {
    std::vector<FeedItem> items;
    // FEsubscriptions: YouTube's picked shelf ("Les plus pertinentes") kept apart from the chronological feed.
    std::vector<FeedItem> highlights;
    // FEwhat_to_watch: the home's rows (items stays empty); continuation then gives more rows.
    std::vector<Shelf> shelves;
    std::string continuation;  // empty when there is no next page
};

// One subtitle track of a video (playerCaptionsTracklistRenderer).
struct CaptionTrack {
    std::string url;   // timedtext base URL (fetch_captions adds the format / translation)
    std::string lang;  // e.g. "fr", "en-US"
    std::string name;  // e.g. "Français", "Anglais (générés automatiquement)"
    bool automatic = false;   // speech recognition ("asr")
    bool translatable = false;
};

struct CaptionCue {
    int64_t start_ms = 0, end_ms = 0;
    std::string text;
};

struct VideoInfo {
    std::string id, title, author;
    std::string description, views;  // views: raw count
    std::string channel_id;
    int64_t length_s = 0;
    bool is_live = false;  // broadcasting now: formats are numbered-segment streams (net::LiveReader)
    std::string user_agent;  // of the client that resolved the formats (stream requests must send it)
    std::string client;      // its clientName
    std::vector<Format> formats;  // directly playable adaptive formats only
    std::vector<CaptionTrack> captions;
    // Languages a translatable caption track can be machine-translated to: (code, name).
    std::vector<std::pair<std::string, std::string>> translations;
};

// A chapter of the video (YouTube's own markers: the creator's from the description, or automatic ones).
struct Chapter {
    int64_t start_ms = 0;
    std::string title;
    std::string thumbnail;  // a still of the chapter (YouTube's), may be empty
};

struct VideoDetails {
    std::string channel_id, channel, channel_avatar, subscribers;  // subscribers: display text ("1,2 M d'abonnés")
    std::string date;           // display text ("12 mars 2023")
    std::string like_status;    // "LIKE" | "DISLIKE" | "INDIFFERENT" | "" (signed out / unknown)
    int subscribed = -1;        // 1 / 0, -1 unknown
    std::vector<Chapter> chapters;  // in order, empty when the video has none
};

// A playlist of the account's library (TV FEplaylist_aggregation): Watch later, Liked videos, the playlists the
// account created and the ones it saved (others' playlists, mixes).
struct LibraryPlaylist {
    std::string id, title, thumbnail;
    std::string count;     // display text ("250 videos", "Mix"), may be empty
    std::string subtitle;  // privacy for the account's own lists ("Private", "Unlisted"), else the owner channel
    std::string video_id;  // first video (plays the list from its start), empty for an empty list
    bool owned = false;    // created by the account (Watch later and Liked videos included)
};

// A playlist the account can add a video to ("Save to..." menu: Watch later first, then the created ones).
struct PlaylistOption {
    std::string id, title;
    std::string privacy;    // PUBLIC | UNLISTED | PRIVATE
    bool contains = false;  // the video is already in it
};

struct ChannelInfo {
    std::string title, avatar, subscribers;
};

// A top-level comment of a video (texts as YouTube displays them, in the request language).
struct Comment {
    std::string id, author, avatar, text, published;  // author: "@handle"; published: "il y a 17 heures"
    std::string likes;     // display count ("8", "1,2 k"), empty when none
    std::string replies;   // reply count ("3"), empty when none
    bool pinned = false, creator = false, hearted = false;
    std::string reply_token;              // continuation of the thread's replies, empty when none
    bool liked = false, disliked = false;  // the account's vote (only when read with an access token)
};

// One page of a video's comments; the first page (continuation empty) also fills the header fields.
struct CommentPage {
    std::vector<Comment> items;
    std::string continuation;               // next page, empty at the end
    std::string count;                      // "83 commentaires"
    std::string sort_top, sort_newest;      // continuations reloading the list in that order
    std::string create_params;              // createCommentParams for post_comment
    bool disabled = false;                  // comments are turned off
};

// InnerTube client impersonating the visionOS YouTube app: as of 2026-10 it gets direct (non-ciphered,
// non-throttled) stream URLs without PO token. See tools/yt-probe/probe.py to re-check.
class Client {
public:
    // Tries the player clients of remote-config innertube.playerClients in order, like yt-dlp's client list;
    // only_client: that clientName alone (dev tooling).
    bool player(const std::string& video_id, VideoInfo& out, std::string& error, const std::string& only_client = "");
    // Leaves that client out of the following player() calls (its streams were refused).
    void skip_client(const std::string& name) { skipped_clients_.push_back(name); }
    // HTTP headers the googlevideo stream requests must carry (same User-Agent as the player request).
    net::Headers stream_headers() const;

    // Video search (WEB client). Pass the previous Feed::continuation to get the next page.
    bool search(const std::string& query, const std::string& continuation, Feed& out, std::string& error);
    // The videos after video_id in a playlist or mix (WEB "next" endpoint with playlistId). A mix is endless:
    // asking again from a later video continues it.
    // access_token (may be empty): signed in, a playlist (not a mix) is read as the account through TV "next",
    // which also opens private / unlisted lists; WEB otherwise or if that fails.
    bool playlist(const std::string& video_id, const std::string& playlist_id, Feed& out, std::string& title,
                  std::string& error, const std::string& access_token = "");
    // A whole playlist (WEB browse VL<id>), in order, paged; the first page also gives its title.
    // access_token (may be empty): read as the account through the TV client, which also opens private lists
    // (Watch later "WL", Liked videos "LL", the account's private / unlisted ones); falls back to WEB.
    bool playlist_page(const std::string& playlist_id, const std::string& continuation, Feed& out,
                       std::string& title, std::string& error, const std::string& access_token = "");
    // The account's playlists (all pages of the TV library), Watch later and Liked videos first.
    bool library_playlists(const std::string& access_token, std::vector<LibraryPlaylist>& out, std::string& error);
    // Related videos of a watch page, for the player's suggestions row: with an access token the account's
    // suggestions (TV "next"), else (or if that fails) the anonymous WEB "next" ones.
    bool related(const std::string& video_id, const std::string& access_token, Feed& out, std::string& error);
    // Watch-page details (WEB "next"): date, channel; plus, with an access token, the account's like and
    // subscription state (TV "next").
    bool details(const std::string& video_id, const std::string& access_token, struct VideoDetails& out,
                 std::string& error);
    // A channel's videos tab (WEB browse), newest first; the first page also fills the channel header.
    bool channel(const std::string& channel_id, const std::string& continuation, Feed& out, struct ChannelInfo& header,
                 std::string& error);
    // Comments of a video (WEB "next"): continuation empty = the first page (top comments) with the header;
    // else a page continuation or one of the sort tokens.
    // access_token (may be empty): also fills the account's votes (Comment::liked / disliked). A reply_token as
    // continuation gives that thread's replies.
    bool comments(const std::string& video_id, const std::string& continuation, const std::string& access_token,
                  CommentPage& out, std::string& error);
    // Signed-in feeds through the TV client: FEwhat_to_watch (home), FEsubscriptions, FEhistory.
    bool browse(const std::string& browse_id, const std::string& continuation, const std::string& access_token,
                Feed& out, std::string& error);

    // Why the last player() call was refused: playabilityStatus.status ("LOGIN_REQUIRED", "UNPLAYABLE",
    // "LIVE_STREAM_OFFLINE", ...) with YouTube's reason (in the request language), "HTTP_<code>" for a
    // refused request or "NETWORK"; empty status when YouTube accepted (e.g. no playable formats).
    struct Refusal {
        std::string status, reason;
    };
    const Refusal& refusal() const { return refusal_; }

    // Takes over the visitor id and web client version another client already fetched. A fresh client would GET the
    // YouTube home page (hundreds of KB) before its first request; short-lived clients (previews) borrow instead.
    void adopt_session(Client& from);

    // Raw JSON of the last player/browse response (dev tooling: ytcheck --dump).
    const std::string& last_response() const { return last_response_; }

private:
    bool try_client(const nlohmann::json& client, const std::string& video_id, VideoInfo& out, std::string& error);
    bool player_with(const nlohmann::json& client, const std::string& video_id, VideoInfo& out, std::string& error,
                     const std::string& access_token = "");
    bool ensure_visitor(std::string& error);
    std::string last_response_;
    Refusal refusal_;
    std::vector<std::string> skipped_clients_;
    std::mutex mutex_;  // guards the lazily fetched session data below
    std::string visitor_data_;
    std::string web_client_version_;
};

// Playable video formats at or below max_height, best first: highest resolution, then fps, then the codec
// order of `codecs` (e.g. {"avc1", "vp9", "av01"}; codecs not listed are excluded).
std::vector<const Format*> rank_videos(const VideoInfo& info, int max_height, const std::vector<std::string>& codecs);
// "avc1,vp9" -> {"avc1", "vp9"}
std::vector<std::string> parse_codec_list(const std::string& list);
// The AAC format with the highest bitrate of the preferred audio track: `track` is a track id ("fr.3") or a
// language ("fr"); empty, or not offered, picks the default (original) track.
const Format* pick_audio(const VideoInfo& info, const std::string& track = "");

// Downloads a caption track (json3), optionally machine-translated to `translate_to`, as timed cues.
bool fetch_captions(const std::string& url, const std::string& translate_to, std::vector<CaptionCue>& out,
                    std::string& error);

// Like / dislike / neutral ("like", "dislike", "none") and (un)subscribe, as the signed-in account (TV client).
bool rate_video(const std::string& video_id, const std::string& rating, const std::string& access_token,
                std::string& error);
bool set_subscribed(const std::string& channel_id, bool subscribe, const std::string& access_token, std::string& error);

// Posts a top-level comment as the signed-in account; create_params from CommentPage. Fills `out` with the
// created comment when YouTube returns it.
bool post_comment(const std::string& create_params, const std::string& text, const std::string& access_token,
                  Comment& out, std::string& error);
// A reply in the thread of comment_id (a top-level comment's id).
bool post_reply(const std::string& video_id, const std::string& comment_id, const std::string& text,
                const std::string& access_token, Comment& out, std::string& error);
// action: like, unlike, dislike, undislike.
bool comment_action(const std::string& video_id, const std::string& comment_id, const std::string& action,
                    const std::string& access_token, std::string& error);

// "Save to..." menu of a video: the account's playlists it can be added to, with whether it is already in them.
bool playlist_options(const std::string& video_id, const std::string& access_token, std::vector<PlaylistOption>& out,
                      std::string& error);
// Adds video_id to (add) or removes it from one of the account's playlists ("WL" = Watch later).
bool edit_playlist(const std::string& playlist_id, const std::string& video_id, bool add,
                   const std::string& access_token, std::string& error);
// Creates a playlist (privacy PUBLIC | UNLISTED | PRIVATE) holding video_id (may be empty); gives its id.
bool create_playlist(const std::string& title, const std::string& privacy, const std::string& video_id,
                     const std::string& access_token, std::string& playlist_id, std::string& error);

// Raw POST to an InnerTube endpoint as the signed-in account (TV client + Bearer); dev tooling (ytcheck --account-post).
bool account_post(const std::string& endpoint, const nlohmann::json& body, const std::string& access_token,
                  std::string& response, std::string& error);

// Return YouTube Dislike estimates (returnyoutubedislikeapi.com): likes, dislikes; -1 when unknown.
bool vote_counts(const std::string& video_id, int64_t& likes, int64_t& dislikes, std::string& error);

// Name and avatar of the signed-in account (TV client accounts_list).
struct AccountInfo {
    std::string name, handle, photo;
};
bool account_info(const std::string& access_token, AccountInfo& out, std::string& error);

// Search-as-you-type suggestions (Google suggest service, YouTube dataset).
bool suggest(const std::string& query, std::vector<std::string>& out, std::string& error);

// Shared Client used by the C API (thread-safe: requests are serialised).
Client& shared_client();

}  // namespace omega::yt
