#include "yt/music.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>

#include <nlohmann/json.hpp>

#include "net/http.h"
#include "util/log.h"
#include "util/remote_config.h"

namespace omega::yt {
namespace {

using json = nlohmann::json;

constexpr const char* kSeparator = " \xE2\x80\xA2 ";  // " • " between the parts of a byline

// YouTube Music web client (remote-config innertube.music; these defaults keep it working without that key).
json music_client() {
    json c = cfg::obj({"innertube", "music"});
    if (!c.is_object() || c.value("clientName", "").empty())
        c = {{"clientName", "WEB_REMIX"},
             {"clientVersion", "1.20250310.01.00"},
             {"clientNameId", 67},
             {"userAgent",
              "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36"}};
    return c;
}

// YouTube Music ties continuations (more home rows) to the visitor that got the first page: keep the one it hands
// out and send it back with every request.
std::mutex g_visitor_mutex;
std::string g_visitor;
// Interface language override for this thread's requests (english_track), empty: the user's.
thread_local std::string t_language;

bool music_post(const char* endpoint, json body, json& out, std::string& error) {
    std::string visitor;
    {
        std::lock_guard<std::mutex> lock(g_visitor_mutex);
        visitor = g_visitor;
    }
    json c = music_client();
    json client = c.value("context", json::object());
    client["clientName"] = c.value("clientName", "");
    client["clientVersion"] = c.value("clientVersion", "");
    client["hl"] = t_language.empty() ? cfg::language() : t_language;
    client["gl"] = cfg::region();
    if (!visitor.empty()) client["visitorData"] = visitor;
    body["context"] = {{"client", client}};
    net::Request req;
    req.method = "POST";
    req.url = std::string("https://music.youtube.com/youtubei/v1/") + endpoint + "?prettyPrint=false";
    req.headers = {{"Content-Type", "application/json"},
                   {"User-Agent", c.value("userAgent", "")},
                   {"X-YouTube-Client-Name", std::to_string(c.value("clientNameId", 67))},
                   {"X-YouTube-Client-Version", c.value("clientVersion", "")},
                   {"Origin", "https://music.youtube.com"},
                   {"Referer", "https://music.youtube.com/"}};
    if (!visitor.empty()) req.headers.emplace_back("X-Goog-Visitor-Id", visitor);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = std::string("music ") + endpoint + ": " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    out = json::parse(res.body, nullptr, false);
    if (!out.is_object()) {
        error = std::string("music ") + endpoint + ": invalid json";
        return false;
    }
    const json& ctx = out.value("responseContext", json::object());
    if (visitor.empty() && ctx.contains("visitorData") && ctx["visitorData"].is_string()) {
        std::lock_guard<std::mutex> lock(g_visitor_mutex);
        g_visitor = ctx["visitorData"].get<std::string>();
    }
    return true;
}

std::string text_of(const json& j) {
    if (!j.is_object()) return "";
    if (j.contains("simpleText") && j["simpleText"].is_string()) return j["simpleText"].get<std::string>();
    std::string out;
    for (const json& run : j.value("runs", json::array())) out += run.value("text", "");
    return out;
}

// j[key] by reference (json::value() returns a copy: pointers found inside it would dangle), null when absent.
const json& member(const json& j, const char* key) {
    static const json none;
    if (!j.is_object()) return none;
    auto it = j.find(key);
    return it == j.end() ? none : *it;
}

// First value of `key` anywhere under j (depth first).
const json* find_key(const json& j, const char* key) {
    if (j.is_object()) {
        auto it = j.find(key);
        if (it != j.end()) return &*it;
        for (const json& v : j)
            if (const json* hit = find_key(v, key)) return hit;
    } else if (j.is_array()) {
        for (const json& v : j)
            if (const json* hit = find_key(v, key)) return hit;
    }
    return nullptr;
}

void find_all(const json& j, const char* key, std::vector<const json*>& out) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == key) out.push_back(&it.value());
            else find_all(it.value(), key, out);
        }
    } else if (j.is_array()) {
        for (const json& v : j) find_all(v, key, out);
    }
}

// "3:45" / "1:02:03" -> seconds
int64_t clock_seconds(const std::string& text) {
    int64_t total = 0;
    bool any = false;
    int64_t part = 0;
    for (char ch : text) {
        if (isdigit(static_cast<unsigned char>(ch))) {
            part = part * 10 + (ch - '0');
            any = true;
        } else if (ch == ':') {
            total = (total + part) * 60;
            part = 0;
        } else {
            return 0;
        }
    }
    return any ? total + part : 0;
}

std::string page_type(const json& run) {
    const json* t = find_key(member(run, "navigationEndpoint"), "pageType");
    return t && t->is_string() ? t->get<std::string>() : "";
}

// playlistPanelVideoRenderer -> track. Byline runs: "Artist • Album • 2019" (songs) or "Artist • 12 M views • ..."
// (videos); artists and albums are recognised by the page their run links to.
bool parse_panel_video(const json& v, MusicTrack& t) {
    t.video_id = v.value("videoId", "");
    if (t.video_id.empty()) return false;
    t.title = text_of(v.value("title", json::object()));
    t.duration_s = clock_seconds(text_of(v.value("lengthText", json::object())));
    std::vector<std::string> groups(1);
    std::vector<std::string> types(1);
    for (const json& run : v.value("longBylineText", json::object()).value("runs", json::array())) {
        std::string text = run.value("text", "");
        if (text == kSeparator) {
            groups.emplace_back();
            types.emplace_back();
            continue;
        }
        groups.back() += text;
        std::string type = page_type(run);
        if (!type.empty()) types.back() = type;
    }
    t.artist = groups[0];
    for (size_t i = 1; i < groups.size(); ++i) {
        const std::string& g = groups[i];
        if (types[i] == "MUSIC_PAGE_TYPE_ALBUM") t.album = g;
        else if (types[i] == "MUSIC_PAGE_TYPE_ARTIST") t.artist += ", " + g;
        else if (g.size() == 4 && std::all_of(g.begin(), g.end(), [](char c) { return isdigit(static_cast<unsigned char>(c)); }))
            t.year = g;
    }
    // Largest thumbnail; album covers (lh3) are resized by URL to a sharp square.
    int best = -1;
    for (const json& th : v.value("thumbnail", json::object()).value("thumbnails", json::array())) {
        int w = th.value("width", 0);
        if (w > best) {
            best = w;
            t.thumbnail = th.value("url", "");
            t.square = th.value("height", 0) == w;
        }
    }
    if (t.thumbnail.find("googleusercontent.com") != std::string::npos) {
        size_t eq = t.thumbnail.rfind('=');
        if (eq != std::string::npos) t.thumbnail = t.thumbnail.substr(0, eq) + "=w720-h720-l90-rj";
        t.square = true;
    } else if (!t.square) {
        t.thumbnail = "https://i.ytimg.com/vi/" + t.video_id + "/hq720.jpg";
    }
    return true;
}

std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

// Cuts title at the first of the markers (case-insensitive, matched after a space), trimming the spaces left.
std::string cut_at(std::string title, std::initializer_list<const char*> markers) {
    std::string low = lower(title);
    size_t cut = std::string::npos;
    for (const char* m : markers) {
        size_t at = low.find(m);
        if (at != std::string::npos && at > 0 && at < cut) cut = at;
    }
    if (cut != std::string::npos) title = title.substr(0, cut);
    while (!title.empty() && (title.back() == ' ' || title.back() == '-')) title.pop_back();
    return title;
}

// "Song (Official Audio) (feat. X & Y) [4K]" -> "Song": music video titles carry decorations and credits LRCLIB's
// track names don't have, in the interface's language ("(avec X et Y)", "(con X)"...). Every trailing group goes (a
// different version, "(Live)", "(Remix)", is told apart by duration afterwards), then unbracketed credits.
std::string clean_title(std::string title) {
    for (;;) {
        while (!title.empty() && title.back() == ' ') title.pop_back();
        if (title.empty() || (title.back() != ')' && title.back() != ']')) break;
        size_t open = title.find_last_of(title.back() == ')' ? '(' : '[');
        if (open == std::string::npos || open == 0) break;
        title = title.substr(0, open);
    }
    return cut_at(title, {" feat. ", " feat ", " ft. ", " ft ", " featuring ", " avec ", " con ", " mit "});
}

// "Daft Punk - Topic", "DaftPunkVEVO", "Daft Punk, Pharrell Williams", "A & B", "A et B" (YouTube Music joins artists
// in the interface's language) -> the main artist, as LRCLIB files it.
std::string main_artist(std::string artist) {
    artist = cut_at(artist, {" - topic", ", ", " & ", " x ", " feat", " ft.", " et ", " and ", " y ", " und ", " e ",
                             " i ", " en ", " og ", " och ", " ve ", " \xD0\xB8 "});
    if (artist.size() > 4 && artist.compare(artist.size() - 4, 4, "VEVO") == 0) artist.resize(artist.size() - 4);
    return artist;
}

std::vector<LyricLine> plain_lines(const std::string& text) {
    std::vector<LyricLine> out;
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back({-1, line});
        at = end + 1;
    }
    while (!out.empty() && out.back().text.empty()) out.pop_back();
    return out;
}

bool lrclib_get(const std::string& url, json& out, std::string& error) {
    net::Request req;
    req.url = url;
    // LRCLIB asks clients to name themselves.
    req.headers = {{"User-Agent", "OmegaTube (https://github.com/IIyn/omegatube)"}};
    net::Response res = net::fetch(req, 4 * 1024 * 1024);
    if (res.status == 404) {
        OLOG("lrclib: %s -> 404", url.substr(url.find("/api/")).c_str());
        out = json();
        return true;
    }
    if (!res.ok()) {
        error = "lrclib: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    out = json::parse(res.body, nullptr, false);
    OLOG("lrclib: %s -> %d, %zu bytes, %s", url.substr(url.find("/api/")).c_str(), res.status, res.body.size(),
         out.is_array() ? (std::to_string(out.size()) + " results").c_str() : out.is_object() ? "record" : "?");
    if (out.is_discarded()) {
        error = "lrclib: invalid json";
        return false;
    }
    return true;
}

bool lrclib_record(const json& r, Lyrics& out) {
    if (!r.is_object()) return false;
    std::string synced = r.value("syncedLyrics", json()).is_string() ? r["syncedLyrics"].get<std::string>() : "";
    std::string plain = r.value("plainLyrics", json()).is_string() ? r["plainLyrics"].get<std::string>() : "";
    out = Lyrics{};
    out.source = "LRCLIB";
    if (!synced.empty()) {
        out.lines = parse_lrc(synced);
        out.synced = !out.lines.empty();
    }
    if (out.lines.empty() && !plain.empty()) out.lines = plain_lines(plain);
    return !out.lines.empty();
}

// Largest thumbnail under j (musicThumbnailRenderer): album / playlist covers come square from googleusercontent,
// which also crops them by URL: the 16:9 cards get the cover's middle band instead of a squashed square.
std::string card_thumbnail(const json& j, const std::string& video_id) {
    std::string url;
    int best = -1;
    if (const json* thumbs = find_key(j, "thumbnails"))
        for (const json& t : *thumbs)
            if (t.value("width", 0) > best) {
                best = t.value("width", 0);
                url = t.value("url", "");
            }
    if (url.find("googleusercontent.com") != std::string::npos || url.find("ggpht.com") != std::string::npos) {
        size_t eq = url.rfind('=');
        if (eq != std::string::npos) return url.substr(0, eq) + "=w640-h360-p-l90-rj";
    }
    if (!video_id.empty()) return "https://i.ytimg.com/vi/" + video_id + "/mqdefault.jpg";
    return url;
}

// What an item plays: a video (watchEndpoint, maybe within a list) or a whole list (watchPlaylistEndpoint).
void play_target(const json& item, FeedItem& out) {
    const json* play = find_key(item, "playNavigationEndpoint");
    const json& nav = member(item, "navigationEndpoint");
    for (const json* e : {play, &nav}) {
        if (!e || !e->is_object()) continue;
        const json& watch = member(*e, "watchEndpoint");
        if (watch.is_object()) {
            out.video_id = watch.value("videoId", "");
            if (out.playlist_id.empty()) out.playlist_id = watch.value("playlistId", "");
            if (!out.video_id.empty()) return;
        }
        const json& list = member(*e, "watchPlaylistEndpoint");
        if (list.is_object() && out.playlist_id.empty()) out.playlist_id = list.value("playlistId", "");
    }
    if (out.video_id.empty()) {
        const json& data = member(item, "playlistItemData");
        if (data.is_object()) out.video_id = data.value("videoId", "");
    }
}

bool parse_music_item(const std::string& renderer, const json& v, FeedItem& item) {
    play_target(v, item);
    if (item.video_id.empty() && item.playlist_id.empty()) return false;  // artists, moods: nothing to play
    if (renderer == "musicTwoRowItemRenderer") {
        item.title = text_of(member(v, "title"));
        item.channel = text_of(member(v, "subtitle"));
        item.thumbnail = card_thumbnail(member(v, "thumbnailRenderer"), "");
    } else {
        const json& cols = member(v, "flexColumns");
        std::vector<std::string> texts;
        if (cols.is_array())
            for (const json& c : cols) texts.push_back(text_of(member(member(c, "musicResponsiveListItemFlexColumnRenderer"), "text")));
        if (!texts.empty()) item.title = texts[0];
        if (texts.size() > 1) item.channel = texts[1];
        item.thumbnail = card_thumbnail(member(v, "thumbnail"), "");
    }
    if (item.title.empty()) return false;
    if (item.thumbnail.empty() && !item.video_id.empty())
        item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
    // A song or video plays within its list; a list on its own is a playlist (the video player's playlist page
    // needs no first video; the music player starts it from its first track).
    item.kind = item.video_id.empty() ? "playlist" : "video";
    item.music = true;
    return true;
}

void collect_music_shelves(const json& j, Feed& out) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            const std::string& key = it.key();
            if ((key == "musicCarouselShelfRenderer" || key == "musicImmersiveCarouselShelfRenderer") && it->is_object()) {
                Shelf shelf;
                if (const json* title = find_key(member(*it, "header"), "title")) shelf.title = text_of(*title);
                const json& contents = member(*it, "contents");
                if (contents.is_array())
                    for (const json& c : contents)
                        for (auto r = c.begin(); r != c.end(); ++r) {
                            if (r.key() != "musicTwoRowItemRenderer" && r.key() != "musicResponsiveListItemRenderer") continue;
                            FeedItem item;
                            if (parse_music_item(r.key(), r.value(), item)) shelf.items.push_back(std::move(item));
                        }
                if (!shelf.items.empty()) out.shelves.push_back(std::move(shelf));
            } else if (key == "nextContinuationData" && out.continuation.empty() && it->is_object()) {
                out.continuation = it->value("continuation", "");
            } else {
                collect_music_shelves(*it, out);
            }
        }
    } else if (j.is_array()) {
        for (const json& e : j) collect_music_shelves(e, out);
    }
}

}  // namespace

bool music_home(const std::string& continuation, Feed& out, std::string& error) {
    out = Feed{};
    json body = continuation.empty() ? json{{"browseId", "FEmusic_home"}} : json{{"continuation", continuation}};
    json r;
    if (!music_post("browse", body, r, error)) return false;
    collect_music_shelves(continuation.empty() ? r : r.value("continuationContents", json::object()), out);
    OLOG("music: home%s -> %zu rows%s", continuation.empty() ? "" : " (more)", out.shelves.size(),
         out.continuation.empty() ? "" : ", more to come");
    return true;
}

bool music_new_releases(Feed& out, std::string& error) {
    out = Feed{};
    json r;
    if (!music_post("browse", {{"browseId", "FEmusic_new_releases"}}, r, error)) return false;
    collect_music_shelves(r, out);
    out.continuation.clear();   // a single page
    OLOG("music: new releases -> %zu rows", out.shelves.size());
    return true;
}

bool music_video_type(const std::string& video_id, std::string& type, std::string& error) {
    static std::mutex cache_mutex;
    static std::map<std::string, std::string> cache;
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        auto hit = cache.find(video_id);
        if (hit != cache.end()) {
            type = hit->second;
            return true;
        }
    }
    json r;
    if (!music_post("next", {{"videoId", video_id}}, r, error)) return false;
    type.clear();
    std::vector<const json*> panels;
    find_all(r, "playlistPanelVideoRenderer", panels);
    for (const json* p : panels) {
        if (p->value("videoId", "") != video_id) continue;
        if (const json* t = find_key(member(*p, "navigationEndpoint"), "musicVideoType"))
            if (t->is_string()) type = t->get<std::string>();
        break;
    }
    std::lock_guard<std::mutex> lock(cache_mutex);
    if (cache.size() > 500) cache.clear();
    cache[video_id] = type;
    OLOG("music: %s is %s", video_id.c_str(), type.empty() ? "unknown" : type.c_str());
    return true;
}

std::vector<LyricLine> parse_lrc(const std::string& lrc) {
    std::vector<LyricLine> out;
    for (const LyricLine& raw : plain_lines(lrc)) {
        const std::string& line = raw.text;
        // One or more [mm:ss.xx] stamps, then the words (a line repeated in a chorus may carry several stamps).
        std::vector<int64_t> stamps;
        size_t at = 0;
        while (at < line.size() && line[at] == '[') {
            size_t close = line.find(']', at);
            if (close == std::string::npos) break;
            std::string tag = line.substr(at + 1, close - at - 1);
            size_t colon = tag.find(':');
            if (colon == std::string::npos || colon == 0 || !isdigit(static_cast<unsigned char>(tag[0]))) break;
            // Parsed by hand: strtod follows the process locale, and the TV's French one wants "14,91".
            int64_t minutes = 0, seconds = 0, frac = 0, scale = 1000;
            size_t i = 0;
            for (; i < colon; i++) {
                if (!isdigit(static_cast<unsigned char>(tag[i]))) break;
                minutes = minutes * 10 + (tag[i] - '0');
            }
            if (i != colon) break;
            for (i = colon + 1; i < tag.size() && isdigit(static_cast<unsigned char>(tag[i])); i++)
                seconds = seconds * 10 + (tag[i] - '0');
            if (i == colon + 1) break;
            if (i < tag.size() && (tag[i] == '.' || tag[i] == ',' || tag[i] == ':')) {
                for (i++; i < tag.size() && isdigit(static_cast<unsigned char>(tag[i])); i++)
                    if (scale > 1) frac += (tag[i] - '0') * (scale /= 10);
            }
            if (i != tag.size()) break;
            stamps.push_back((minutes * 60 + seconds) * 1000 + frac);
            at = close + 1;
        }
        if (stamps.empty()) continue;
        std::string words = line.substr(at);
        size_t first = words.find_first_not_of(' ');
        words = first == std::string::npos ? "" : words.substr(first, words.find_last_not_of(" \t") + 1 - first);
        for (int64_t ms : stamps) out.push_back({ms, words});
    }
    std::stable_sort(out.begin(), out.end(), [](const LyricLine& a, const LyricLine& b) { return a.start_ms < b.start_ms; });
    return out;
}

bool music_queue(const std::string& video_id, const std::string& playlist_id, MusicQueue& out, std::string& error) {
    out = MusicQueue{};
    out.playlist_id = playlist_id.empty() ? "RDAMVM" + video_id : playlist_id;
    json body = {{"playlistId", out.playlist_id}, {"isAudioOnly", true}};
    if (!video_id.empty()) body["videoId"] = video_id;
    json r;
    if (!music_post("next", body, r, error)) return false;
    // Lyrics tab: a browseEndpoint MPLYt...; unselectable when YouTube Music has no lyrics for the song.
    std::vector<const json*> tabs;
    find_all(r, "tabRenderer", tabs);
    for (const json* tab : tabs) {
        const json* id = find_key(member(*tab, "endpoint"), "browseId");
        if (id && id->is_string() && id->get<std::string>().rfind("MPLY", 0) == 0 && !tab->value("unselectable", false))
            out.lyrics_id = id->get<std::string>();
    }
    std::vector<const json*> panels;
    find_all(r, "playlistPanelVideoRenderer", panels);
    bool after_current = false;
    for (const json* p : panels) {
        MusicTrack t;
        if (!parse_panel_video(*p, t)) continue;
        if (out.current.video_id.empty() && (t.video_id == video_id || video_id.empty())) {
            out.current = t;
            after_current = true;
        } else if (after_current && t.video_id != out.current.video_id &&
                   std::none_of(out.tracks.begin(), out.tracks.end(),
                                [&](const MusicTrack& x) { return x.video_id == t.video_id; })) {
            out.tracks.push_back(std::move(t));
        }
    }
    if (out.current.video_id.empty()) {
        error = "music next: " + (video_id.empty() ? out.playlist_id : video_id) + " not in the queue";
        return false;
    }
    OLOG("music: %s '%s' by '%s' (album '%s'), %zu next, lyrics %s", out.current.video_id.c_str(), out.current.title.c_str(),
         out.current.artist.c_str(), out.current.album.c_str(), out.tracks.size(),
         out.lyrics_id.empty() ? "none" : out.lyrics_id.c_str());
    return true;
}

bool youtube_music_lyrics(const std::string& lyrics_id, Lyrics& out, std::string& error) {
    out = Lyrics{};
    if (lyrics_id.empty()) return false;
    json r;
    if (!music_post("browse", {{"browseId", lyrics_id}}, r, error)) return false;
    // Timed lyrics (served to some clients): timedLyricsData [{lyricLine, cueRange{startTimeMilliseconds}}].
    if (const json* timed = find_key(r, "timedLyricsData")) {
        for (const json& l : *timed) {
            const json& cue = l.value("cueRange", json::object());
            const json& start = cue.value("startTimeMilliseconds", json());
            int64_t ms = start.is_string() ? atoll(start.get<std::string>().c_str()) : start.is_number() ? start.get<int64_t>() : -1;
            if (ms >= 0) out.lines.push_back({ms, l.value("lyricLine", "")});
        }
        out.synced = !out.lines.empty();
        if (const json* src = find_key(r, "sourceMessage")) out.source = src->is_string() ? src->get<std::string>() : text_of(*src);
    }
    if (out.lines.empty()) {
        const json* shelf = find_key(r, "musicDescriptionShelfRenderer");
        if (!shelf) return false;
        out.lines = plain_lines(text_of(shelf->value("description", json::object())));
        out.source = text_of(shelf->value("footer", json::object()));
    }
    out.source = out.source.empty() ? "YouTube Music" : "YouTube Music \xC2\xB7 " + out.source;
    return !out.lines.empty();
}

namespace {

// Best LRCLIB search result for the track: a duration within 10 s (else another version: live, remix, extended),
// synchronised lyrics first, then the closest duration.
bool pick_lrclib(const std::string& url, const MusicTrack& track, Lyrics& out, std::string& error) {
    json r;
    if (!lrclib_get(url, r, error) || !r.is_array()) return false;
    const json* best = nullptr;
    int64_t best_score = INT64_MAX;
    for (const json& c : r) {
        if (c.value("instrumental", false)) continue;
        int64_t d = c.value("duration", json()).is_number() ? static_cast<int64_t>(c["duration"].get<double>()) : 0;
        int64_t gap = track.duration_s > 0 && d > 0 ? std::llabs(d - track.duration_s) : 5;
        if (track.duration_s > 0 && gap > 10) continue;   // another version (live, remix, extended)
        // Prefer synchronised lyrics, then the closest duration.
        int64_t score = gap + (c.value("syncedLyrics", json()).is_string() ? 0 : 100);
        if (score < best_score) {
            best_score = score;
            best = &c;
        }
    }
    return best && lrclib_record(*best, out);
}

}  // namespace

bool lrclib_lyrics(const MusicTrack& track, Lyrics& out, std::string& error) {
    out = Lyrics{};
    std::string api = cfg::str({"lyrics", "lrclib"}, "https://lrclib.net");
    if (api.empty() || track.title.empty()) return false;
    std::string title = clean_title(track.title);
    std::string artist = main_artist(track.artist);
    // "Artist - Song" titles (uploads outside YouTube Music's catalogue): the song is after the dash.
    size_t dash = title.find(" - ");
    if (dash != std::string::npos && (artist.empty() || lower(title.substr(0, dash)).find(lower(artist)) == 0 ||
                                      lower(artist).find(lower(title.substr(0, dash))) == 0)) {
        if (artist.empty()) artist = main_artist(title.substr(0, dash));
        title = clean_title(title.substr(dash + 3));
    }
    OLOG("lrclib: '%s' by '%s', %llds", title.c_str(), artist.c_str(), static_cast<long long>(track.duration_s));
    if (title.empty()) return false;
    json r;
    // Exact match first (title, artist, album, duration within 2 s), then searches scored by duration.
    std::string url = api + "/api/get?track_name=" + url_encode(title) + "&artist_name=" + url_encode(artist);
    if (!track.album.empty()) url += "&album_name=" + url_encode(track.album);
    if (track.duration_s > 0) url += "&duration=" + std::to_string(track.duration_s);
    // Each step stops on synchronised lyrics; plain ones are kept from the first step that has them, in case no
    // later step has better (LRCLIB often holds a plain copy under one spelling and synced ones under another).
    Lyrics plain;
    auto done = [&](bool found) {
        if (found && out.synced) return true;
        if (found && plain.lines.empty()) plain = out;
        out = Lyrics{};
        return false;
    };
    if (!lrclib_get(url, r, error)) return false;
    if (done(lrclib_record(r, out))) return true;
    if (done(pick_lrclib(api + "/api/search?track_name=" + url_encode(title) + "&artist_name=" + url_encode(artist),
                         track, out, error)))
        return true;
    // Free text: catches artists filed under another spelling ("Beyoncé" / "Beyonce", "AC/DC" / "ACDC").
    if (error.empty() &&
        done(pick_lrclib(api + "/api/search?q=" + url_encode(artist.empty() ? title : artist + " " + title), track,
                         out, error)))
        return true;
    out = std::move(plain);
    if (!out.lines.empty()) error.clear();
    return !out.lines.empty();
}


namespace {

// The track as YouTube Music names it in English: it joins artists and credits in the interface's language
// ("Travis Scott et Grand Theft Auto VI", "(avec X et Y)"), while LRCLIB files songs under the English forms.
MusicTrack english_track(const MusicTrack& track) {
    std::string lang = cfg::language();
    if (track.video_id.empty() || lang.empty() || lang.rfind("en", 0) == 0) return track;
    MusicQueue q;
    std::string err;
    t_language = "en";
    bool ok = music_queue(track.video_id, "", q, err);
    t_language.clear();
    if (!ok || q.current.video_id != track.video_id || q.current.title.empty()) {
        OLOG("lyrics: no English metadata for %s%s%s", track.video_id.c_str(), err.empty() ? "" : ": ", err.c_str());
        return track;
    }
    MusicTrack en = q.current;
    if (en.duration_s <= 0) en.duration_s = track.duration_s;
    return en;
}

}  // namespace

bool fetch_lyrics(const MusicQueue& queue, Lyrics& out, std::string& error) {
    out = Lyrics{};
    std::string err;
    Lyrics ytm;
    if (youtube_music_lyrics(queue.lyrics_id, ytm, err) && ytm.synced) {
        out = std::move(ytm);
    } else {
        if (!err.empty()) OLOG("lyrics: %s", err.c_str());
        err.clear();
        Lyrics lrc;
        bool found = lrclib_lyrics(english_track(queue.current), lrc, err);
        if (!err.empty()) OLOG("lyrics: %s", err.c_str());
        if (found && (lrc.synced || ytm.lines.empty())) out = std::move(lrc);
        else out = std::move(ytm);
        error = out.lines.empty() ? err : "";
    }
    OLOG("lyrics %s: %zu lines, %s, %s", queue.current.video_id.c_str(), out.lines.size(),
         out.synced ? "synced" : "plain", out.source.empty() ? "-" : out.source.c_str());
    return !out.lines.empty();
}

}  // namespace omega::yt
