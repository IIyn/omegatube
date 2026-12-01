#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "yt/innertube.h"

namespace omega::yt {

// A song as YouTube Music describes it (WEB_REMIX "next"): cleaner artist / album than a video's title and channel.
struct MusicTrack {
    std::string video_id, title, artist, album, year;
    std::string thumbnail;      // largest artwork URL (square for songs, 16:9 for music videos)
    bool square = false;        // artwork is a square album cover (lh3.googleusercontent.com)
    int64_t duration_s = 0;
};

// YouTube Music's "up next" for a video: the track itself, then the queue (the list's next tracks, or the song's
// radio when there is no list).
struct MusicQueue {
    MusicTrack current;
    std::vector<MusicTrack> tracks;    // after the current one
    std::string playlist_id;           // the list the queue comes from (radio: RDAMVM<id>)
    std::string lyrics_id;             // browse id of the lyrics tab (MPLYt...), empty when YouTube Music has none
};

struct LyricLine {
    int64_t start_ms = -1;  // -1: plain (unsynchronised) lyrics
    std::string text;
};

struct Lyrics {
    std::vector<LyricLine> lines;
    bool synced = false;
    std::string source;  // "YouTube Music · Source: Musixmatch", "LRCLIB"...
};

// YouTube Music's home rows (WEB_REMIX browse FEmusic_home, anonymous): Feed::shelves of items flagged music;
// continuation = the previous Feed::continuation for the following rows.
bool music_home(const std::string& continuation, Feed& out, std::string& error);

// YouTube Music's new releases (WEB_REMIX browse FEmusic_new_releases, anonymous): albums & singles, music videos.
bool music_new_releases(Feed& out, std::string& error);

// WEB_REMIX "next" for video_id (empty: the list's first track) (playlist_id empty: the song's radio, RDAMVM<id>).
bool music_queue(const std::string& video_id, const std::string& playlist_id, MusicQueue& out, std::string& error);

// YouTube Music's kind of a video (WEB_REMIX "next" without a list, ~20 KB): "MUSIC_VIDEO_TYPE_ATV" (a song's
// audio track), "_OMV" (official music video), "_UGC" (anything else: vlogs, films, fan uploads)... Answers are
// cached for the session.
bool music_video_type(const std::string& video_id, std::string& type, std::string& error);

// Lyrics of a track, best first: YouTube Music's synchronised lyrics, LRCLIB's synchronised ones (remote-config
// lyrics.lrclib, empty disables it), YouTube Music's plain text, LRCLIB's plain text. Returns false with an empty
// error when no source has lyrics for it.
bool fetch_lyrics(const MusicQueue& queue, Lyrics& out, std::string& error);

// The parts used separately (ytcheck): YouTube Music's lyrics tab, and LRCLIB.
bool youtube_music_lyrics(const std::string& lyrics_id, Lyrics& out, std::string& error);
bool lrclib_lyrics(const MusicTrack& track, Lyrics& out, std::string& error);

// "[01:02.50] words" lines (LRC) -> timed lines; untimed and metadata lines ([ar:...]) are left out.
std::vector<LyricLine> parse_lrc(const std::string& lrc);

}  // namespace omega::yt
