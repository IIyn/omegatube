#include "yt/innertube.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <mutex>
#include <unordered_map>

#include "util/log.h"
#include "util/remote_config.h"
#include "yt/auth.h"
#include "yt/js_solver.h"

namespace omega::yt {
namespace {

using json = nlohmann::json;

// One InnerTube client as described by remote-config.json ("player", "browse" or "search").
struct ClientDef {
    json client;  // context.client
    std::string user_agent, version, name_id;
};

ClientDef client_def_from(const json& c, const std::string& visitor, const std::string& version_override = "") {
    ClientDef d;
    d.user_agent = c.value("userAgent", "");
    d.version = version_override.empty() ? c.value("clientVersion", "") : version_override;
    d.name_id = std::to_string(c.value("clientNameId", 0));
    d.client = c.value("context", json::object());
    d.client["clientName"] = c.value("clientName", "");
    d.client["clientVersion"] = d.version;
    d.client["hl"] = cfg::language();
    d.client["gl"] = cfg::region();
    if (!visitor.empty()) d.client["visitorData"] = visitor;
    return d;
}

ClientDef client_def(const char* role, const std::string& visitor, const std::string& version_override = "") {
    return client_def_from(cfg::obj({"innertube", role}), visitor, version_override);
}

net::Headers client_headers(const ClientDef& d, const std::string& visitor) {
    net::Headers h = {{"Content-Type", "application/json"},
                      {"User-Agent", d.user_agent},
                      {"X-YouTube-Client-Name", d.name_id},
                      {"X-YouTube-Client-Version", d.version},
                      {"Origin", "https://www.youtube.com"}};
    if (!visitor.empty()) h.emplace_back("X-Goog-Visitor-Id", visitor);
    return h;
}

std::string text_of(const json& j) {
    if (!j.is_object()) return "";
    if (j.contains("simpleText")) return j["simpleText"].get<std::string>();
    std::string out;
    for (const json& run : j.value("runs", json::array())) out += run.value("text", "");
    if (out.empty() && j.contains("content")) out = j["content"].get<std::string>();  // view-model texts
    return out;
}

// First value of `key` anywhere under j (depth-first), or nullptr.
const json* find_key(const json& j, const char* key) {
    if (j.is_object()) {
        auto it = j.find(key);
        if (it != j.end()) return &*it;
        for (const json& v : j)
            if (const json* f = find_key(v, key)) return f;
    } else if (j.is_array()) {
        for (const json& v : j)
            if (const json* f = find_key(v, key)) return f;
    }
    return nullptr;
}

// A playlist card and a video card of the same first video are different entries.
bool already_listed(const Feed& out, const FeedItem& item) {
    for (const FeedItem& existing : out.items)
        if (existing.video_id == item.video_id && existing.playlist_id == item.playlist_id) return true;
    return false;
}

std::string playlist_kind(const std::string& playlist_id) { return playlist_id.compare(0, 2, "RD") == 0 ? "mix" : "playlist"; }

std::string last_thumbnail(const json& thumbs) {
    const json& list = thumbs.value("thumbnails", json::array());
    return list.empty() ? "" : list.back().value("url", "");
}

// The account's progress on a video: resume overlay (videoRenderer / tile) or progress bar (lockup).
int watched_percent(const json& j) {
    std::string d = j.dump();
    for (const char* key : {"\"percentDurationWatched\":", "\"startPercent\":"}) {
        size_t at = d.find(key);
        if (at != std::string::npos) return std::max(0, std::min(100, atoi(d.c_str() + at + strlen(key))));
    }
    return 0;
}

// The animated-preview WebP of an item, if YouTube offers one: richThumbnail.movingThumbnailRenderer in the WEB
// layouts; other layouts (TV tiles) name the field differently, so fall back to the first animated-WebP
// (/an_webp/) URL anywhere in the item. "" when there is none.
// The first string value under `v` that is an animated-WebP URL (no copies: a TV feed page has dozens of items and
// most have none).
const std::string* find_animated_webp(const json& v) {
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        return s.find("/an_webp/") != std::string::npos ? &s : nullptr;
    }
    if (v.is_array() || v.is_object())
        for (const json& child : v)
            if (const std::string* hit = find_animated_webp(child)) return hit;
    return nullptr;
}

std::string moving_thumbnail(const json& v) {
    if (const json* m = find_key(v, "movingThumbnailRenderer"); m && m->is_object()) {
        auto details = m->find("movingThumbnailDetails");
        if (details != m->end() && details->is_object()) {
            auto thumbs = details->find("thumbnails");
            if (thumbs != details->end() && thumbs->is_array() && !thumbs->empty() && (*thumbs)[0].is_object()) {
                auto url = (*thumbs)[0].find("url");
                if (url != (*thumbs)[0].end() && url->is_string() && !url->get_ref<const std::string&>().empty())
                    return url->get<std::string>();
            }
        }
    }
    if (const std::string* hit = find_animated_webp(v)) {
        std::string url = *hit;
        if (url.compare(0, 2, "//") == 0) url = "https:" + url;
        if (url.compare(0, 4, "http") == 0) return url;
    }
    return "";
}

void parse_video_renderer(const json& v, Feed& out) {
    FeedItem item;
    item.video_id = v.value("videoId", "");
    if (item.video_id.empty()) return;
    item.title = text_of(v.value("title", json::object()));
    item.channel = text_of(v.value("ownerText", v.value("longBylineText", json::object())));
    item.duration = text_of(v.value("lengthText", json::object()));
    item.views_text = text_of(v.value("shortViewCountText", v.value("viewCountText", json::object())));
    item.published = text_of(v.value("publishedTimeText", json::object()));
    item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
    item.preview = moving_thumbnail(v);
    for (const json& badge : v.value("badges", json::array()))
        if (badge.dump().find("LIVE") != std::string::npos) item.is_live = true;
    // Broadcasts have no length and count viewers ("18 k spectateurs" / "1.2K watching") instead of views.
    if (item.duration.empty() && (item.views_text.find("spectateur") != std::string::npos ||
                                  item.views_text.find("watching") != std::string::npos))
        item.is_live = true;
    item.watched_percent = watched_percent(v.value("thumbnailOverlays", json::array()));
    out.items.push_back(std::move(item));
}

// A row of a playlist page (WEB browse VL<id>): no channel avatar, "views • age" in videoInfo.
void parse_playlist_video(const json& v, Feed& out) {
    if (!v.value("isPlayable", true)) return;  // deleted / private entries
    FeedItem item;
    item.video_id = v.value("videoId", "");
    if (item.video_id.empty()) return;
    item.title = text_of(v.value("title", json::object()));
    item.channel = text_of(v.value("shortBylineText", json::object()));
    item.duration = text_of(v.value("lengthText", json::object()));
    const json& runs = v.value("videoInfo", json::object()).value("runs", json::array());
    if (!runs.empty()) item.views_text = runs[0].value("text", "");
    if (runs.size() >= 3) item.published = runs[2].value("text", "");
    item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
    item.watched_percent = watched_percent(v.value("thumbnailOverlays", json::array()));
    out.items.push_back(std::move(item));
}

// A tile line item that only separates the others: "•", " • ", or (2026-12 layout) blanks.
bool is_separator(std::string text) {
    for (const char* blank : {" ", "\xC2\xA0"})  // spaces, no-break spaces
        for (size_t at; (at = text.find(blank)) != std::string::npos;) text.erase(at, strlen(blank));
    return text.empty() || text == "\xE2\x80\xA2";
}

// TV client layout (as in SmartTube's TileItem / ytps5): id in onSelectCommand.watchEndpoint, title in
// metadata.tileMetadataRenderer, thumbnail and duration in header.tileHeaderRenderer.
void parse_tile(const json& t, Feed& out) {
    const json& cmd = t.value("onSelectCommand", json::object());
    FeedItem item;
    if (!cmd.contains("watchEndpoint")) {
        // YouTube Music lists (the account's music page: albums, charts, playlists) open their page, with no
        // first video: kept as music playlists, which the music player starts from the list.
        const json& browse = cmd.value("browseEndpoint", json::object());
        std::string id = browse.value("browseId", "");
        const json* page_type = find_key(browse, "pageType");
        if (t.value("contentType", "") != "TILE_CONTENT_TYPE_PLAYLIST" || id.rfind("VL", 0) != 0 || !page_type ||
            !page_type->is_string() || page_type->get<std::string>().rfind("MUSIC_PAGE_TYPE_", 0) != 0)
            return;  // Shorts (reelWatchEndpoint), channels
        item.playlist_id = id.substr(2);
        item.kind = "playlist";
        item.music = true;
        const json& meta = t.value("metadata", json::object()).value("tileMetadataRenderer", json::object());
        item.title = text_of(meta.value("title", json::object()));
        if (item.title.empty() || already_listed(out, item)) return;
        for (const json& line : meta.value("lines", json::array()))
            for (const json& li : line.value("lineRenderer", json::object()).value("items", json::array())) {
                std::string text = text_of(li.value("lineItemRenderer", json::object()).value("text", json::object()));
                if (item.channel.empty() && !is_separator(text))
                    item.channel = text;
            }
        int best = -1;
        if (const json* thumbs = find_key(t.value("header", json::object()), "thumbnails"))
            if (thumbs->is_array())
                for (const json& th : *thumbs)
                    if (th.value("width", 0) > best) {
                        best = th.value("width", 0);
                        item.thumbnail = th.value("url", "");
                    }
        // Square covers (googleusercontent) are cropped by URL to the cards' 16:9: their middle band.
        size_t eq = item.thumbnail.rfind('=');
        if (eq != std::string::npos && (item.thumbnail.find("googleusercontent.com") != std::string::npos ||
                                        item.thumbnail.find("ggpht.com") != std::string::npos))
            item.thumbnail = item.thumbnail.substr(0, eq) + "=w640-h360-p-l90-rj";
        out.items.push_back(std::move(item));
        return;
    }
    item.video_id = cmd["watchEndpoint"].value("videoId", "");
    if (item.video_id.empty()) return;
    if (t.value("contentType", "") == "TILE_CONTENT_TYPE_PLAYLIST") {
        item.playlist_id = cmd["watchEndpoint"].value("playlistId", "");
        if (item.playlist_id.empty()) return;
        item.kind = playlist_kind(item.playlist_id);
    }
    if (already_listed(out, item)) return;
    const json& meta = t.value("metadata", json::object()).value("tileMetadataRenderer", json::object());
    const json& header = t.value("header", json::object()).value("tileHeaderRenderer", json::object());
    item.title = text_of(meta.value("title", json::object()));
    if (item.title.empty()) return;
    // lines[0]: channel • views • age (sometimes split over two lines); separators are skipped. Since 2026-12 the
    // separators are "   " items and views a bare "32K" after a PLAY_ARROW icon item (no text).
    std::vector<std::string> parts;
    for (const json& line : meta.value("lines", json::array()))
        for (const json& li : line.value("lineRenderer", json::object()).value("items", json::array())) {
            std::string text = text_of(li.value("lineItemRenderer", json::object()).value("text", json::object()));
            if (!is_separator(text)) parts.push_back(text);
        }
    if (!parts.empty()) item.channel = parts[0];
    if (parts.size() > 1) item.views_text = parts[1];
    if (parts.size() > 2) item.published = parts[2];
    item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
    item.preview = moving_thumbnail(t);
    for (const json& o : header.value("thumbnailOverlays", json::array())) {
        const json& ts = o.value("thumbnailOverlayTimeStatusRenderer", json::object());
        if (ts.empty()) continue;
        item.duration = text_of(ts.value("text", json::object()));
        if (ts.value("style", "") == "LIVE") item.is_live = true;
    }
    item.watched_percent = watched_percent(header.value("thumbnailOverlays", json::array()));
    out.items.push_back(std::move(item));
}

// 2025+ layout: lockupViewModel (contentId, lockupMetadataViewModel; duration in a thumbnail badge).
void parse_lockup(const json& l, Feed& out) {
    std::string type = l.value("contentType", "");
    FeedItem item;
    if (type == "LOCKUP_CONTENT_TYPE_PLAYLIST") {
        // Playlist / mix: contentId is the list; play it from its first video (the card's watchEndpoint).
        item.playlist_id = l.value("contentId", "");
        const json* watch = find_key(l, "watchEndpoint");
        if (item.playlist_id.empty() || !watch || !watch->is_object()) return;
        item.video_id = watch->value("videoId", "");
        item.kind = playlist_kind(item.playlist_id);
    } else if (type == "LOCKUP_CONTENT_TYPE_VIDEO") {
        item.video_id = l.value("contentId", "");
    } else {
        return;
    }
    if (item.video_id.size() != 11) return;
    if (already_listed(out, item)) return;
    const json& meta = l.value("metadata", json::object()).value("lockupMetadataViewModel", json::object());
    item.title = text_of(meta.value("title", json::object()));
    if (item.title.empty()) return;
    // metadataRows: [channel], [views, age]
    std::vector<std::string> parts;
    const json& rows = meta.value("metadata", json::object())
                           .value("contentMetadataViewModel", json::object())
                           .value("metadataRows", json::array());
    for (const json& row : rows)
        for (const json& part : row.value("metadataParts", json::array())) {
            std::string text = text_of(part.value("text", json::object()));
            if (!text.empty()) parts.push_back(text);
        }
    if (!parts.empty()) item.channel = parts[0];
    if (parts.size() > 1) item.views_text = parts[1];
    if (parts.size() > 2) item.published = parts[2];
    item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
    item.preview = moving_thumbnail(l);
    std::string image = l.value("contentImage", json::object()).dump();
    for (const char* key : {"\"text\":\""}) {
        // The duration / LIVE badge: first thumbnailBadgeViewModel text.
        size_t badge = image.find("thumbnailBadgeViewModel");
        size_t at = badge == std::string::npos ? badge : image.find(key, badge);
        if (at != std::string::npos) {
            at += strlen(key);
            item.duration = image.substr(at, image.find('"', at) - at);
            if (item.duration == "LIVE" || item.duration == "EN DIRECT") item.is_live = true;
        }
    }
    if (item.kind == "mix") item.duration = "MIX";  // its badge is an icon
    if (item.views_text == "Playlist") item.views_text.clear();  // the type label, already shown by the badge
    item.watched_percent = watched_percent(l.value("contentImage", json::object()));
    out.items.push_back(std::move(item));
}

// Walks the whole response: YouTube moves renderers around between layouts, so search by key.
// highlights: where titled TV shelves go (subscriptions), instead of the main list.
void collect(const json& j, Feed& out, Feed* highlights = nullptr) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == "shelfRenderer" && it.value().is_object()) {
                const json& shelf = it.value();
                if (shelf.value("tvhtml5ShelfRendererType", "") == "TVHTML5_SHELF_RENDERER_TYPE_SHORTS") continue;
                if (highlights && shelf.contains("headerRenderer")) collect(shelf, *highlights);
                else collect(shelf, out, highlights);
            } else if (it.key() == "videoRenderer" || it.key() == "compactVideoRenderer") {
                parse_video_renderer(it.value(), out);
            } else if (it.key() == "lockupViewModel") {
                parse_lockup(it.value(), out);
            } else if (it.key() == "playlistVideoRenderer") {
                parse_playlist_video(it.value(), out);
            } else if (it.key() == "tileRenderer") {
                parse_tile(it.value(), out);
            } else if (it.key() == "nextContinuationData" && out.continuation.empty()) {
                out.continuation = it.value().value("continuation", "");
            } else if (it.key() == "reelShelfRenderer" || it.key() == "shortsLockupViewModel") {
                continue;  // Shorts: not playable in a TV layout
            } else if (it.key() == "continuationCommand" && out.continuation.empty() && it.value().contains("token")) {
                out.continuation = it.value().value("token", "");
            } else {  // continuationItemViewModel: the token sits in a nested continuationCommand
                collect(it.value(), out, highlights);
            }
        }
    } else if (j.is_array()) {
        for (const json& e : j) collect(e, out, highlights);
    }
}

// The TV home: one Shelf per titled shelfRenderer (Shorts and ads left out); the page continuation is the one
// outside the shelves (theirs only extend their own row).
void collect_shelves(const json& j, Feed& out) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == "shelfRenderer" && it.value().is_object()) {
                const json& s = it.value();
                if (s.value("tvhtml5ShelfRendererType", "") == "TVHTML5_SHELF_RENDERER_TYPE_SHORTS") continue;
                Shelf shelf;
                if (s.contains("headerRenderer"))
                    if (const json* title = find_key(s["headerRenderer"], "title")) shelf.title = text_of(*title);
                Feed row;
                collect(s.value("content", json::object()), row);
                if (row.items.empty()) continue;
                shelf.items = std::move(row.items);
                shelf.continuation = row.continuation;
                out.shelves.push_back(std::move(shelf));
            } else if (it.key() == "nextContinuationData" && out.continuation.empty()) {
                out.continuation = it.value().value("continuation", "");
            } else if (it.key() != "adSlotRenderer") {
                collect_shelves(it.value(), out);
            }
        }
    } else if (j.is_array()) {
        for (const json& e : j) collect_shelves(e, out);
    }
}

// "video/mp4; codecs=\"avc1.64002A\"" -> mime + codecs
void split_mime(const std::string& full, std::string& mime, std::string& codecs) {
    size_t semi = full.find(';');
    mime = full.substr(0, semi);
    size_t q1 = full.find('"', semi == std::string::npos ? 0 : semi);
    size_t q2 = q1 == std::string::npos ? std::string::npos : full.find('"', q1 + 1);
    codecs = (q1 != std::string::npos && q2 != std::string::npos) ? full.substr(q1 + 1, q2 - q1 - 1) : "";
}

int64_t to_int(const json& j, const char* key) {
    auto it = j.find(key);
    if (it == j.end()) return 0;
    if (it->is_number()) return it->get<int64_t>();
    if (it->is_string()) return std::stoll(it->get<std::string>());
    return 0;
}

// Subtitle tracks and the machine-translation targets (captions.playerCaptionsTracklistRenderer).
void parse_captions(const json& captions, VideoInfo& out) {
    out.captions.clear();
    out.translations.clear();
    const json& list = captions.value("playerCaptionsTracklistRenderer", json::object());
    for (const json& t : list.value("captionTracks", json::array())) {
        CaptionTrack track;
        track.url = t.value("baseUrl", "");
        if (track.url.empty()) continue;
        if (track.url[0] == '/') track.url = "https://www.youtube.com" + track.url;
        track.lang = t.value("languageCode", "");
        track.name = text_of(t.value("name", json::object()));
        track.automatic = t.value("kind", "") == "asr";
        track.translatable = t.value("isTranslatable", false);
        if (track.name.empty()) track.name = track.lang;
        out.captions.push_back(std::move(track));
    }
    for (const json& l : list.value("translationLanguages", json::array())) {
        std::string code = l.value("languageCode", "");
        if (!code.empty()) out.translations.emplace_back(code, text_of(l.value("languageName", json::object())));
    }
}

// `url` without its `name` query parameter.
std::string drop_param(const std::string& url, const std::string& name) {
    size_t mark = url.find('?');
    if (mark == std::string::npos) return url;
    std::string out = url.substr(0, mark + 1);
    bool first = true;
    for (size_t at = mark + 1; at <= url.size();) {
        size_t end = url.find('&', at);
        if (end == std::string::npos) end = url.size();
        std::string pair = url.substr(at, end - at);
        if (!pair.empty() && pair.substr(0, pair.find('=')) != name) {
            out += (first ? "" : "&") + pair;
            first = false;
        }
        at = end + 1;
    }
    return out;
}

// POST to an InnerTube endpoint as the signed-in account (TV client + Bearer), as YouTube's TV app does.
net::Response post_as_account(const std::string& endpoint, json body, const std::string& access_token) {
    ClientDef def = client_def("browse", "");
    body["context"] = {{"client", def.client}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/" + endpoint + "?prettyPrint=false";
    req.headers = client_headers(def, "");
    req.headers.emplace_back("Authorization", "Bearer " + access_token);
    req.body = body.dump();
    return net::fetch(req);
}

std::string http_error(const char* what, const net::Response& res) {
    return std::string(what) + ": " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
}

// Every text of `key` objects under j (e.g. all "metadataParts" texts of a header).
void texts_under(const json& j, const char* key, std::vector<std::string>& out) {
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.key() == key && it.value().is_array()) {
                for (const json& part : it.value()) out.push_back(text_of(part.value("text", json::object())));
            } else {
                texts_under(it.value(), key, out);
            }
        }
    } else if (j.is_array()) {
        for (const json& e : j) texts_under(e, key, out);
    }
}

bool contains_any(const std::string& s, std::initializer_list<const char*> words) {
    for (const char* w : words)
        if (s.find(w) != std::string::npos) return true;
    return false;
}

}  // namespace

bool Client::ensure_visitor(std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!visitor_data_.empty()) return true;
    net::Request req;
    req.url = "https://www.youtube.com/";
    req.headers = {{"User-Agent", cfg::str({"innertube", "search", "userAgent"})}, {"Accept-Language", "en-US"}};
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "youtube.com: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    const std::string key = "\"VISITOR_DATA\":\"";
    size_t at = res.body.find(key);
    if (at == std::string::npos) {
        error = "VISITOR_DATA not found";
        return false;
    }
    at += key.size();
    visitor_data_ = res.body.substr(at, res.body.find('"', at) - at);
    const std::string ver_key = "\"INNERTUBE_CLIENT_VERSION\":\"";
    size_t v = res.body.find(ver_key);
    if (v != std::string::npos) {
        v += ver_key.size();
        web_client_version_ = res.body.substr(v, res.body.find('"', v) - v);
    }
    if (web_client_version_.empty()) web_client_version_ = cfg::str({"innertube", "search", "clientVersion"});
    OLOG("yt: visitorData %zu chars, web client %s", visitor_data_.size(), web_client_version_.c_str());
    return true;
}

void Client::adopt_session(Client& from) {
    std::string visitor, version;
    {
        std::lock_guard<std::mutex> lock(from.mutex_);
        visitor = from.visitor_data_;
        version = from.web_client_version_;
    }
    if (visitor.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (visitor_data_.empty()) {
        visitor_data_ = std::move(visitor);
        web_client_version_ = std::move(version);
    }
}

net::Headers Client::stream_headers() const { return {{"User-Agent", cfg::str({"innertube", "player", "userAgent"})}}; }

namespace {

// The player clients to try, in order (remote-config innertube.playerClients, as yt-dlp's client list).
// Older configs only have "player" (direct URLs) and "playerFallback" (TV client, deciphered, account retry).
// include_disabled: also the entries with "enabled": false (dev tooling picking one by name).
std::vector<json> player_clients(bool include_disabled) {
    json all = cfg::snapshot();
    const json* list = nullptr;
    if (all.contains("innertube") && all["innertube"].contains("playerClients")) list = &all["innertube"]["playerClients"];
    std::vector<json> out;
    if (list && list->is_array()) {
        for (const json& c : *list)
            if (c.is_object() && !c.value("clientName", "").empty() && (include_disabled || c.value("enabled", true)))
                out.push_back(c);
        if (!out.empty()) return out;
    }
    json primary = cfg::obj({"innertube", "player"});
    if (!primary.value("clientName", "").empty()) out.push_back(primary);
    json fallback = cfg::obj({"innertube", "playerFallback"});
    if (!fallback.value("clientName", "").empty()) {
        fallback["decipher"] = true;
        fallback["auth"] = "retry";
        out.push_back(fallback);
    }
    return out;
}

}  // namespace

bool Client::player(const std::string& video_id, VideoInfo& out, std::string& error, const std::string& only_client) {
    refusal_ = {};
    if (!ensure_visitor(error)) {
        refusal_ = {"NETWORK", error};
        return false;
    }
    // Always in the config's order, not the last client that worked first: after one video only TVHTML5 could
    // play, every video went through it (player JS + googlevideo refusing its URLs for ~5 s) while VISIONOS,
    // ~1 s, would have played them. A refused VISIONOS costs ~0.2 s.
    std::vector<json> clients = player_clients(!only_client.empty());
    std::string errors;
    for (size_t i = 0; i < clients.size(); i++) {
        const json& c = clients[i];
        std::string name = c.value("clientName", "");
        if (!only_client.empty() && name != only_client) continue;
        if (std::find(skipped_clients_.begin(), skipped_clients_.end(), name) != skipped_clients_.end()) continue;
        std::string err;
        if (try_client(c, video_id, out, err)) {
            out.client = name;
            if (i > 0) OLOG("yt: %s played through %s", video_id.c_str(), name.c_str());
            return true;
        }
        OLOG("yt: %s via %s: %s", video_id.c_str(), name.c_str(), err.c_str());
        errors += (errors.empty() ? "" : "; ") + name + ": " + err;
    }
    error = errors.empty() ? "no player client" : errors;
    return false;
}

// One client: deciphering when its URLs need the player JS, and (auth "retry") once more as the signed-in
// account when YouTube wants a login (bot check, age); auth "always" sends the account right away.
bool Client::try_client(const json& c, const std::string& video_id, VideoInfo& out, std::string& error) {
    bool decipher = c.value("decipher", false);
    if (decipher && !shared_decipher().ensure(error)) return false;
    std::string auth = c.value("auth", "never");
    std::string token;
    if (auth != "never" && shared_auth().signed_in()) {
        std::string token_error;
        token = shared_auth().access_token(token_error);
    }
    if (auth == "always" && !token.empty()) return player_with(c, video_id, out, error, token) && !out.formats.empty();
    if (player_with(c, video_id, out, error) && !out.formats.empty()) return true;
    bool account_may_help = refusal_.status == "LOGIN_REQUIRED" || refusal_.status.rfind("AGE_", 0) == 0;
    if (auth == "retry" && account_may_help && !token.empty()) {
        error.clear();
        if (player_with(c, video_id, out, error, token) && !out.formats.empty()) {
            OLOG("yt: %s played as the signed-in account", video_id.c_str());
            return true;
        }
    }
    if (error.empty()) error = decipher ? "no playable formats" : "no direct formats";
    return false;
}

bool Client::player_with(const json& c, const std::string& video_id, VideoInfo& out, std::string& error,
                         const std::string& access_token) {
    bool decipher = c.value("decipher", false);
    ClientDef def = client_def_from(c, visitor_data_);
    json body = {
        {"context", {{"client", def.client}}},
        {"videoId", video_id},
        {"contentCheckOk", true},
        {"racyCheckOk", true},
    };
    if (decipher)
        body["playbackContext"] = {{"contentPlaybackContext",
                                    {{"html5Preference", "HTML5_PREF_WANTS"},
                                     {"signatureTimestamp", shared_decipher().signature_timestamp()}}}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/player?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    if (!access_token.empty()) req.headers.emplace_back("Authorization", "Bearer " + access_token);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "player: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        refusal_ = res.status > 0 ? Refusal{"HTTP_" + std::to_string(res.status), ""} : Refusal{"NETWORK", res.error};
        return false;
    }

    last_response_ = res.body;
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "player: invalid json";
        return false;
    }
    const json& ps = r.value("playabilityStatus", json::object());
    std::string status = ps.value("status", "");
    if (status != "OK") {
        error = "playability " + status + ": " + ps.value("reason", "");
        refusal_ = {status, ps.value("reason", "")};
        return false;
    }
    const json& details = r.value("videoDetails", json::object());
    out.id = video_id;
    out.title = details.value("title", "");
    out.author = details.value("author", "");
    out.length_s = to_int(details, "lengthSeconds");
    out.is_live = details.value("isLive", false);
    out.description = details.value("shortDescription", "");
    out.channel_id = details.value("channelId", "");
    out.views = details.value("viewCount", "");
    parse_captions(r.value("captions", json::object()), out);
    out.formats.clear();
    out.user_agent = def.user_agent;
    size_t failed = 0;
    for (const json& f : r["streamingData"].value("adaptiveFormats", json::array())) {
        Format fmt;
        if (decipher) {
            std::string err;
            if (!shared_decipher().stream_url(f.value("url", ""), f.value("signatureCipher", ""), fmt.url, err)) {
                if (failed++ == 0) OLOG("yt: decipher itag %lld: %s", static_cast<long long>(to_int(f, "itag")), err.c_str());
                continue;
            }
        } else {
            if (!f.contains("url")) continue;  // ciphered formats: only through a deciphering client
            fmt.url = f.value("url", "");
        }
        fmt.itag = static_cast<int>(to_int(f, "itag"));
        split_mime(f.value("mimeType", ""), fmt.mime, fmt.codecs);
        fmt.width = static_cast<int>(to_int(f, "width"));
        fmt.height = static_cast<int>(to_int(f, "height"));
        fmt.fps = static_cast<int>(to_int(f, "fps"));
        fmt.bitrate = to_int(f, "bitrate");
        fmt.content_length = to_int(f, "contentLength");
        fmt.audio_sample_rate = static_cast<int>(to_int(f, "audioSampleRate"));
        fmt.audio_channels = static_cast<int>(to_int(f, "audioChannels"));
        if (f.value("isDrc", false)) continue;  // loudness-compressed duplicate of an audio format
        const json& track = f.value("audioTrack", json::object());
        fmt.audio_track_id = track.value("id", "");
        fmt.audio_track_name = track.value("displayName", "");
        fmt.audio_default = track.value("audioIsDefault", false);
        out.formats.push_back(std::move(fmt));
    }
    OLOG("yt: '%s' by %s, %llds, %zu formats (%s client%s)", out.title.c_str(), out.author.c_str(),
         static_cast<long long>(out.length_s), out.formats.size(), def.client.value("clientName", "").c_str(),
         failed ? (", " + std::to_string(failed) + " not deciphered").c_str() : "");
    return true;
}

bool Client::search(const std::string& query, const std::string& continuation, Feed& out, std::string& error) {
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}};
    if (continuation.empty()) {
        body["query"] = query;
    } else {
        body["continuation"] = continuation;
    }
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/search?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "search: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    last_response_ = res.body;
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "search: invalid json";
        return false;
    }
    out = Feed{};
    collect(r, out);
    OLOG("yt: search '%s'%s -> %zu items", query.c_str(), continuation.empty() ? "" : " (next page)", out.items.size());
    return true;
}

namespace {

// TV "next" with a playlist: the list is the "Up next" shelf whose tiles play within it, from the current video on
// (a window of ~20); its title is in singleColumnWatchNextResults.playlist. False when the answer has no such shelf.
bool tv_playlist_window(const json& r, const std::string& video_id, const std::string& playlist_id, Feed& out,
                        std::string& title) {
    std::vector<const json*> shelves;
    std::function<void(const json&)> walk = [&](const json& j) {
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key() == "shelfRenderer" && it.value().is_object()) shelves.push_back(&it.value());
                else walk(it.value());
            }
        } else if (j.is_array()) {
            for (const json& e : j) walk(e);
        }
    };
    walk(r);
    for (const json* shelf : shelves) {
        // The tiles' commands nest several endpoints: the list's shelf is the one naming it.
        if (shelf->dump().find("\"playlistId\":\"" + playlist_id + "\"") == std::string::npos) continue;
        Feed all;
        collect(*shelf, all);
        size_t after = 0;
        for (size_t i = 0; i < all.items.size(); i++)
            if (all.items[i].video_id == video_id) after = i + 1;
        out = Feed{};
        for (size_t i = after; i < all.items.size(); i++) {
            all.items[i].playlist_id = playlist_id;
            all.items[i].kind = "video";
            out.items.push_back(std::move(all.items[i]));
        }
        if (const json* p = find_key(r, "playlist"); p && p->is_object()) {
            const json& inner = p->contains("playlist") ? (*p)["playlist"] : *p;
            const json& t = inner.value("title", json());
            title = t.is_string() ? t.get<std::string>() : text_of(t);
        }
        return true;
    }
    return false;
}

}  // namespace

bool Client::playlist(const std::string& video_id, const std::string& playlist_id, Feed& out, std::string& title,
                      std::string& error, const std::string& access_token) {
    if (!access_token.empty() && playlist_kind(playlist_id) == "playlist") {
        net::Response tv = post_as_account("next", {{"videoId", video_id}, {"playlistId", playlist_id}}, access_token);
        json r = tv.ok() ? json::parse(tv.body, nullptr, false) : json();
        if (r.is_object() && tv_playlist_window(r, video_id, playlist_id, out, title)) {
            OLOG("yt: playlist %s '%s' from %s -> %zu next items (account)", playlist_id.c_str(), title.c_str(),
                 video_id.c_str(), out.items.size());
            return true;
        }
        // Watch later (and lists the watch page leaves out): its pages as the account, from the current video on.
        Feed page;
        std::string page_title, page_error, continuation;
        std::vector<FeedItem> next;
        bool found = false;
        for (int n = 0; n < 20 && next.size() < 25; n++) {
            if (!playlist_page(playlist_id, continuation, page, page_title, page_error, access_token)) break;
            if (n == 0) title = page_title;
            for (FeedItem& item : page.items) {
                if (found && next.size() < 25) next.push_back(std::move(item));
                else if (item.video_id == video_id) found = true;
            }
            continuation = page.continuation;
            if (continuation.empty()) break;
        }
        if (found) {
            out = Feed{};
            out.items = std::move(next);
            OLOG("yt: playlist %s '%s' from %s -> %zu next items (account pages)", playlist_id.c_str(), title.c_str(),
                 video_id.c_str(), out.items.size());
            return true;
        }
        OLOG("yt: playlist %s as the account: %s, trying without it", playlist_id.c_str(),
             tv.ok() ? "no playlist shelf" : http_error("next", tv).c_str());
    }
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}, {"videoId", video_id}, {"playlistId", playlist_id}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/next?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "playlist: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    const json* panel = r.is_discarded() ? nullptr : find_key(r, "playlist");
    if (panel && panel->is_object() && panel->contains("playlist")) panel = &(*panel)["playlist"];
    if (!panel || !panel->is_object() || !panel->contains("contents")) {
        error = "playlist: no playlist panel";
        return false;
    }
    const json& t = panel->value("title", json());
    title = t.is_string() ? t.get<std::string>() : text_of(t);
    out = Feed{};
    // The panel is a window of the list around the current video: keep what comes after it.
    std::vector<FeedItem> all;
    size_t after = 0;
    for (const json& c : (*panel)["contents"]) {
        const json& v = c.value("playlistPanelVideoRenderer", json::object());
        FeedItem item;
        item.video_id = v.value("videoId", "");
        if (item.video_id.empty()) continue;  // unavailable entries
        item.title = text_of(v.value("title", json::object()));
        item.channel = text_of(v.value("shortBylineText", json::object()));
        item.duration = text_of(v.value("lengthText", json::object()));
        item.thumbnail = "https://i.ytimg.com/vi/" + item.video_id + "/mqdefault.jpg";
        item.playlist_id = playlist_id;
        if (v.value("selected", false) || item.video_id == video_id) after = all.size() + 1;
        all.push_back(std::move(item));
    }
    // A window of what follows (each new video asks again, so it slides along the list): a row of hundreds of
    // cards reaches coordinates the TV's GPU does not render reliably.
    constexpr size_t kWindow = 25;
    size_t first = std::min(after, all.size());
    out.items.assign(all.begin() + static_cast<long>(first),
                     all.begin() + static_cast<long>(std::min(all.size(), first + kWindow)));
    OLOG("yt: playlist %s '%s' from %s -> %zu next items", playlist_id.c_str(), title.c_str(), video_id.c_str(),
         out.items.size());
    return true;
}

namespace {

// Continuations of a playlist read through the TV client carry this prefix: its tokens only work with that client.
constexpr const char* kTvPage = "tv:";

}  // namespace

bool Client::playlist_page(const std::string& playlist_id, const std::string& continuation, Feed& out,
                           std::string& title, std::string& error, const std::string& access_token) {
    bool tv_next = continuation.compare(0, 3, kTvPage) == 0;
    if (!access_token.empty() && (continuation.empty() || tv_next)) {
        // As the account (TV client): private lists open too, and the videos carry the account's progress.
        json body = json::object();
        if (continuation.empty()) body["browseId"] = "VL" + playlist_id;
        else body["continuation"] = continuation.substr(3);
        net::Response res = post_as_account("browse", body, access_token);
        json r = res.ok() ? json::parse(res.body, nullptr, false) : json();
        if (res.ok() && r.is_object()) {
            last_response_ = res.body;
            out = Feed{};
            collect(r, out);
            for (FeedItem& item : out.items) {
                item.playlist_id = playlist_id;
                item.kind = "video";
            }
            if (!out.continuation.empty()) out.continuation = kTvPage + out.continuation;
            if (const json* meta = find_key(r, "entityMetadataRenderer")) title = text_of(meta->value("title", json::object()));
            OLOG("yt: playlist page %s%s '%s' -> %zu items (account)", playlist_id.c_str(),
                 continuation.empty() ? "" : " (next page)", title.c_str(), out.items.size());
            return true;
        }
        error = res.ok() ? "playlist: invalid json" : http_error("playlist", res);
        if (tv_next) return false;
        OLOG("yt: %s, trying without the account", error.c_str());
    }
    if (tv_next) {
        error = "playlist: signed out";
        return false;
    }
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}};
    if (continuation.empty()) body["browseId"] = "VL" + playlist_id;
    else body["continuation"] = continuation;
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = http_error("playlist", res);
        return false;
    }
    last_response_ = res.body;
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "playlist: invalid json";
        return false;
    }
    out = Feed{};
    collect(r, out);
    for (FeedItem& item : out.items) item.playlist_id = playlist_id;
    if (const json* meta = find_key(r, "playlistMetadataRenderer")) title = meta->value("title", "");
    OLOG("yt: playlist page %s%s '%s' -> %zu items", playlist_id.c_str(), continuation.empty() ? "" : " (next page)",
         title.c_str(), out.items.size());
    return true;
}

namespace {

// "Private • @handle" -> "@handle" (empty when there is no handle: mixes).
std::string owner_handle(const std::string& subtitle) {
    size_t at = subtitle.rfind('@');
    return at == std::string::npos ? "" : subtitle.substr(at);
}

// One tile of the TV library's playlists grid; false when it is not a playlist.
bool parse_library_tile(const json& t, LibraryPlaylist& p, std::string& handle) {
    if (t.value("contentType", "") != "TILE_CONTENT_TYPE_PLAYLIST") return false;
    p.id = t.value("contentId", "");
    if (p.id.empty()) {
        // Older layouts: the list only in the browse endpoint ("VL" + id).
        const json* browse = find_key(t.value("onSelectCommand", json::object()), "browseId");
        if (browse && browse->is_string() && browse->get<std::string>().compare(0, 2, "VL") == 0)
            p.id = browse->get<std::string>().substr(2);
    }
    if (p.id.empty()) return false;
    const json& meta = t.value("metadata", json::object()).value("tileMetadataRenderer", json::object());
    const json& header = t.value("header", json::object()).value("tileHeaderRenderer", json::object());
    p.title = text_of(meta.value("title", json::object()));
    for (const json& line : meta.value("lines", json::array())) {
        for (const json& li : line.value("lineRenderer", json::object()).value("items", json::array())) {
            std::string text = text_of(li.value("lineItemRenderer", json::object()).value("text", json::object()));
            if (!text.empty() && text != "\xE2\x80\xA2") {
                p.subtitle = text;
                break;
            }
        }
        if (!p.subtitle.empty()) break;
    }
    p.thumbnail = last_thumbnail(header.value("thumbnail", json::object()));
    for (const json& o : header.value("thumbnailOverlays", json::array())) {
        const json& ts = o.value("thumbnailOverlayTimeStatusRenderer", json::object());
        if (!ts.empty()) p.count = text_of(ts.value("text", json::object()));
    }
    // The long-press menu: "Play" (its first video) and the owner ("Private • @handle").
    const json& menu = t.value("onLongPressCommand", json::object()).value("showMenuCommand", json::object());
    if (const json* watch = find_key(menu, "watchEndpoint"); watch && watch->is_object())
        p.video_id = watch->value("videoId", "");
    handle = owner_handle(text_of(menu.value("subtitle", json::object())));
    return true;
}

}  // namespace

bool Client::library_playlists(const std::string& access_token, std::vector<LibraryPlaylist>& out, std::string& error) {
    out.clear();
    std::vector<std::string> handles;
    std::string continuation;
    for (int page = 0; page < 10; page++) {  // 10 pages of ~27 lists: beyond that, a library nobody browses on a TV
        json body = json::object();
        if (continuation.empty()) body["browseId"] = "FEplaylist_aggregation";
        else body["continuation"] = continuation;
        net::Response res = post_as_account("browse", body, access_token);
        if (!res.ok()) {
            if (page > 0) break;  // keep the pages already read
            error = http_error("library", res);
            return false;
        }
        json r = json::parse(res.body, nullptr, false);
        if (r.is_discarded()) {
            if (page > 0) break;
            error = "library: invalid json";
            return false;
        }
        // (No last_response_ here: the app loads the library alongside Watch later's page on the shared client.)
        std::function<void(const json&)> walk = [&](const json& j) {
            if (j.is_object()) {
                for (auto it = j.begin(); it != j.end(); ++it) {
                    if (it.key() == "tileRenderer" && it.value().is_object()) {
                        LibraryPlaylist p;
                        std::string handle;
                        bool seen = false;
                        for (const LibraryPlaylist& e : out) seen = seen || e.id == it.value().value("contentId", "");
                        if (!seen && parse_library_tile(it.value(), p, handle)) {
                            out.push_back(std::move(p));
                            handles.push_back(handle);
                        }
                    } else {
                        walk(it.value());
                    }
                }
            } else if (j.is_array()) {
                for (const json& e : j) walk(e);
            }
        };
        walk(r);
        const json* next = find_key(r, "nextContinuationData");
        std::string token = next && next->is_object() ? next->value("continuation", "") : "";
        if (token.empty() || token == continuation) break;
        continuation = token;
    }
    // The account's handle is the owner of its Watch later / Liked videos: the lists it also owns are its own.
    std::string mine;
    for (size_t i = 0; i < out.size(); i++)
        if ((out[i].id == "WL" || out[i].id == "LL") && !handles[i].empty()) mine = handles[i];
    for (size_t i = 0; i < out.size(); i++)
        out[i].owned = out[i].id == "WL" || out[i].id == "LL" || (!mine.empty() && handles[i] == mine);
    // Watch later first, then Liked videos, then YouTube's order (recently updated first).
    std::stable_sort(out.begin(), out.end(), [](const LibraryPlaylist& a, const LibraryPlaylist& b) {
        auto rank = [](const std::string& id) { return id == "WL" ? 0 : id == "LL" ? 1 : 2; };
        return rank(a.id) < rank(b.id);
    });
    OLOG("yt: library -> %zu playlists (owner %s)", out.size(), mine.c_str());
    return true;
}

bool Client::related(const std::string& video_id, const std::string& access_token, Feed& out, std::string& error) {
    // Signed in: the TV "next" answer as the account, i.e. YouTube's suggestions for this viewer (the anonymous
    // WEB one only knows the video's topic). Its shelves of tiles: Up next, from the channel, recommended...
    if (!access_token.empty()) {
        net::Response tv = post_as_account("next", {{"videoId", video_id}}, access_token);
        json t = tv.ok() ? json::parse(tv.body, nullptr, false) : json();
        if (t.is_object()) {
            out = Feed{};
            collect(t, out);
            out.continuation.clear();
            out.items.erase(std::remove_if(out.items.begin(), out.items.end(),
                                           [&](const FeedItem& i) { return i.video_id == video_id; }),
                            out.items.end());
            OLOG("yt: related %s (account) -> %zu items", video_id.c_str(), out.items.size());
            if (!out.items.empty()) return true;
        } else {
            OLOG("yt: related %s: %s", video_id.c_str(), http_error("tv next", tv).c_str());
        }
    }
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}, {"videoId", video_id}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/next?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "next: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "next: invalid json";
        return false;
    }
    out = Feed{};
    // Only the secondary results column: the primary one repeats the current video.
    const json* secondary = nullptr;
    try {
        secondary = &r.at("contents").at("twoColumnWatchNextResults").at("secondaryResults");
    } catch (const json::exception&) {
    }
    collect(secondary ? *secondary : r, out);
    out.items.erase(std::remove_if(out.items.begin(), out.items.end(),
                                   [&](const FeedItem& i) { return i.video_id == video_id; }),
                    out.items.end());
    OLOG("yt: related %s -> %zu items", video_id.c_str(), out.items.size());
    return true;
}

bool Client::details(const std::string& video_id, const std::string& access_token, VideoDetails& out,
                     std::string& error) {
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}, {"videoId", video_id}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/next?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = http_error("next", res);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "next: invalid json";
        return false;
    }
    out = VideoDetails{};
    if (const json* primary = find_key(r, "videoPrimaryInfoRenderer"))
        out.date = text_of(primary->value("dateText", json::object()));
    if (const json* owner = find_key(r, "videoOwnerRenderer")) {
        out.channel = text_of(owner->value("title", json::object()));
        out.channel_avatar = last_thumbnail(owner->value("thumbnail", json::object()));
        out.subscribers = text_of(owner->value("subscriberCountText", json::object()));
        // The channel link moved from navigationEndpoint into the title runs: take any browseId under the owner.
        if (const json* browse = find_key(*owner, "browseId"))
            if (browse->is_string()) out.channel_id = browse->get<std::string>();
    }
    if (out.channel_id.empty())
        if (const json* sub = find_key(r, "subscribeButtonRenderer"))
            if (sub->is_object()) out.channel_id = sub->value("channelId", "");
    if (out.channel_avatar.compare(0, 2, "//") == 0) out.channel_avatar = "https:" + out.channel_avatar;

    // Chapters: the seek bar's markers (playerOverlays...multiMarkersPlayerBarRenderer.markersMap). The creator's
    // (DESCRIPTION_CHAPTERS) win over YouTube's automatic ones (AUTO_CHAPTERS); other keys are quizzes, heatmaps...
    if (const json* markers = find_key(r, "markersMap"); markers && markers->is_array()) {
        const json* best = nullptr;
        for (const json& entry : *markers) {
            const std::string key = entry.value("key", "");
            if (!entry.contains("value") || !entry["value"].contains("chapters")) continue;
            if (key == "DESCRIPTION_CHAPTERS" || (key == "AUTO_CHAPTERS" && !best)) best = &entry["value"]["chapters"];
        }
        if (best && best->is_array()) {
            for (const json& c : *best) {
                const json chapter = c.value("chapterRenderer", json::object());
                const json start = chapter.value("timeRangeStartMillis", json());
                if (!start.is_number()) continue;
                std::string thumb = last_thumbnail(chapter.value("thumbnail", json::object()));
                if (thumb.compare(0, 2, "//") == 0) thumb = "https:" + thumb;
                out.chapters.push_back({start.get<int64_t>(), text_of(chapter.value("title", json::object())), thumb});
            }
            std::sort(out.chapters.begin(), out.chapters.end(),
                      [](const Chapter& a, const Chapter& b) { return a.start_ms < b.start_ms; });
        }
    }

    // The account's state: only the TV "next" answer (with the Bearer token) knows it.
    if (!access_token.empty()) {
        net::Response tv = post_as_account("next", {{"videoId", video_id}}, access_token);
        json t = tv.ok() ? json::parse(tv.body, nullptr, false) : json();
        if (t.is_object()) {
            if (const json* like = find_key(t, "likeStatus"))
                if (like->is_string()) out.like_status = like->get<std::string>();
            if (const json* sub = find_key(t, "subscribeButtonRenderer"))
                if (sub->is_object()) {
                    if (sub->contains("subscribed")) out.subscribed = sub->value("subscribed", false) ? 1 : 0;
                    if (out.channel_id.empty()) out.channel_id = sub->value("channelId", "");
                }
        } else {
            OLOG("yt: details %s: account state %s", video_id.c_str(), http_error("tv next", tv).c_str());
        }
    }
    OLOG("yt: details %s: '%s' %s, %s, like %s, subscribed %d, %zu chapters", video_id.c_str(), out.channel.c_str(),
         out.subscribers.c_str(), out.date.c_str(), out.like_status.c_str(), out.subscribed, out.chapters.size());
    return true;
}

bool Client::channel(const std::string& channel_id, const std::string& continuation, Feed& out, ChannelInfo& header,
                     std::string& error) {
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    json body = {{"context", {{"client", def.client}}}};
    if (continuation.empty()) {
        body["browseId"] = channel_id;
        body["params"] = "EgZ2aWRlb3PyBgQKAjoA";  // "Vidéos" tab
    } else {
        body["continuation"] = continuation;
    }
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false";
    req.headers = client_headers(def, visitor_data_);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = http_error("channel", res);
        return false;
    }
    last_response_ = res.body;
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "channel: invalid json";
        return false;
    }
    out = Feed{};
    collect(r, out);
    if (const json* meta = find_key(r, "channelMetadataRenderer")) {
        header.title = meta->value("title", "");
        header.avatar = last_thumbnail(meta->value("avatar", json::object()));
    }
    if (const json* page = find_key(r, "pageHeaderViewModel")) {
        std::vector<std::string> parts;
        texts_under(*page, "metadataParts", parts);
        for (const std::string& p : parts)
            if (contains_any(p, {"abonn", "subscriber"})) header.subscribers = p;
    }
    // Videos of a channel page carry no channel name: lockups then list [views, age] where parse_lockup
    // expects [channel, views, age].
    for (FeedItem& item : out.items) {
        if (contains_any(item.channel, {"vue", "view"})) {
            item.published = item.views_text;
            item.views_text = item.channel;
            item.channel.clear();
        }
        if (item.channel.empty()) item.channel = header.title;
    }
    OLOG("yt: channel %s%s -> %zu items", channel_id.c_str(), continuation.empty() ? "" : " (next page)",
         out.items.size());
    return true;
}

namespace {

std::string trimmed(std::string s) {
    size_t a = s.find_first_not_of(" \t\n ");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\n");
    return s.substr(a, b - a + 1);
}

std::string string_at(const json& j, std::initializer_list<const char*> path) {
    const json* at = &j;
    for (const char* k : path) {
        if (!at->is_object() || !at->contains(k)) return "";
        at = &(*at)[k];
    }
    return at->is_string() ? at->get<std::string>() : "";
}

// First continuationCommand token under j.
std::string continuation_token(const json& j) {
    if (const json* cmd = find_key(j, "continuationCommand"))
        if (cmd->is_object()) return cmd->value("token", "");
    return "";
}

// New layout: the thread only holds keys, the texts are commentEntityPayload mutations of frameworkUpdates.
Comment comment_from_entity(const json& p) {
    Comment c;
    const json& props = p.value("properties", json::object());
    const json& author = p.value("author", json::object());
    const json& toolbar = p.value("toolbar", json::object());
    c.id = props.value("commentId", "");
    c.text = string_at(props, {"content", "content"});
    c.published = props.value("publishedTime", "");
    c.author = author.value("displayName", "");
    c.avatar = author.value("avatarThumbnailUrl", "");
    c.creator = author.value("isCreator", false);
    if (c.avatar.empty())
        if (const json* src = find_key(p.value("avatar", json::object()), "sources"))
            if (src->is_array() && !src->empty()) c.avatar = src->back().value("url", "");
    c.likes = trimmed(toolbar.value("likeCountNotliked", ""));
    if (c.likes == "0") c.likes.clear();
    c.replies = trimmed(toolbar.value("replyCount", ""));
    if (c.replies == "0") c.replies.clear();
    c.hearted = toolbar.value("heartState", "") == "TOOLBAR_HEART_STATE_HEARTED";
    return c;
}

// Old layout: commentRenderer carries everything.
Comment comment_from_renderer(const json& r) {
    Comment c;
    c.id = r.value("commentId", "");
    c.author = text_of(r.value("authorText", json::object()));
    c.avatar = last_thumbnail(r.value("authorThumbnail", json::object()));
    c.text = text_of(r.value("contentText", json::object()));
    c.published = text_of(r.value("publishedTimeText", json::object()));
    c.likes = trimmed(text_of(r.value("voteCount", json::object())));
    c.replies = r.contains("replyCount") ? std::to_string(r.value("replyCount", 0)) : "";
    if (c.replies == "0") c.replies.clear();
    c.creator = r.value("authorIsChannelOwner", false);
    c.pinned = r.contains("pinnedCommentBadge");
    return c;
}

// Header + threads + next page of a comments continuation answer (reload or append), or of a create_comment one.
void parse_comments(const json& r, CommentPage& out) {
    std::unordered_map<std::string, const json*> entities;
    static const json kNone = json::array();
    const json* mutations = &kNone;
    if (r.contains("frameworkUpdates") && r["frameworkUpdates"].is_object()) {
        const json& fu = r["frameworkUpdates"];
        if (fu.contains("entityBatchUpdate") && fu["entityBatchUpdate"].contains("mutations"))
            mutations = &fu["entityBatchUpdate"]["mutations"];
    }
    // Pointers into r itself (value() would return copies).
    if (mutations->is_array())
        for (const json& m : *mutations) {
            if (!m.is_object() || !m.contains("payload") || !m["payload"].is_object()) continue;
            const json& p = m["payload"];
            if (!p.contains("commentEntityPayload") || !p["commentEntityPayload"].is_object()) continue;
            const json& e = p["commentEntityPayload"];
            entities[m.value("entityKey", "")] = &e;
            if (e.contains("key")) entities[e.value("key", "")] = &e;
        }
    auto from_view_model = [&](const json& vm, Comment& c) {
        const json& model = vm.contains("commentViewModel") ? vm["commentViewModel"] : vm;
        auto e = entities.find(model.value("commentKey", ""));
        if (e == entities.end()) return false;
        c = comment_from_entity(*e->second);
        c.pinned = model.contains("pinnedText");
        return true;
    };
    auto add = [&](Comment c) {
        if (c.avatar.compare(0, 2, "//") == 0) c.avatar = "https:" + c.avatar;
        if (!c.text.empty() || !c.author.empty()) out.items.push_back(std::move(c));
    };
    std::function<void(const json&)> walk = [&](const json& j) {
        if (j.is_array()) {
            for (const json& e : j) walk(e);
            return;
        }
        if (!j.is_object()) return;
        for (auto it = j.begin(); it != j.end(); ++it) {
            const std::string& k = it.key();
            const json& v = it.value();
            if (k == "commentsHeaderRenderer" && v.is_object()) {
                out.count = text_of(v.value("countText", json::object()));
                if (out.count.empty()) out.count = text_of(v.value("commentsCount", json::object()));
                if (const json* items = find_key(v, "subMenuItems"))
                    if (items->is_array()) {
                        if (items->size() > 0) out.sort_top = continuation_token((*items)[0]);
                        if (items->size() > 1) out.sort_newest = continuation_token((*items)[1]);
                    }
                if (const json* params = find_key(v, "createCommentParams"))
                    if (params->is_string()) out.create_params = params->get<std::string>();
            } else if (k == "commentThreadRenderer" && v.is_object()) {
                Comment c;
                if (const json* vm = find_key(v, "commentViewModel")) {
                    if (!from_view_model(*vm, c)) continue;
                } else if (const json* cr = find_key(v, "commentRenderer")) {
                    c = comment_from_renderer(*cr);
                } else {
                    continue;
                }
                if (v.contains("replies")) c.reply_token = continuation_token(v["replies"]);
                add(std::move(c));
            } else if (k == "commentViewModel" && v.is_object()) {
                // A reply: outside any thread.
                Comment c;
                if (from_view_model(v, c)) add(std::move(c));
            } else if (k == "commentRenderer" && v.is_object()) {
                add(comment_from_renderer(v));
            } else if (k == "continuationItemRenderer" && v.is_object()) {
                // The thread's own replies continuation sits inside commentThreadRenderer, skipped above.
                std::string token = continuation_token(v);
                if (!token.empty()) out.continuation = token;
            } else if (k == "frameworkUpdates") {
                continue;
            } else {
                walk(v);
            }
        }
    };
    walk(r);
}

// Params of the comment endpoints. YouTube only hands them to WEB sessions, which refuse the TV OAuth token, so
// they are built here: protobuf, base64, '=' percent-encoded.
void pb_varint(std::string& out, uint64_t v) {
    for (; v >= 0x80; v >>= 7) out += static_cast<char>((v & 0x7f) | 0x80);
    out += static_cast<char>(v);
}

void pb_int(std::string& out, int field, uint64_t v) {
    pb_varint(out, static_cast<uint64_t>(field) << 3);
    pb_varint(out, v);
}

void pb_string(std::string& out, int field, const std::string& v) {
    pb_varint(out, (static_cast<uint64_t>(field) << 3) | 2);
    pb_varint(out, v.size());
    out += v;
}

std::string params_token(const std::string& pb) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < pb.size(); i += 3) {
        size_t left = pb.size() - i;
        unsigned n = static_cast<unsigned char>(pb[i]) << 16;
        if (left > 1) n |= static_cast<unsigned char>(pb[i + 1]) << 8;
        if (left > 2) n |= static_cast<unsigned char>(pb[i + 2]);
        out += kAlphabet[(n >> 18) & 63];
        out += kAlphabet[(n >> 12) & 63];
        out += left > 1 ? std::string(1, kAlphabet[(n >> 6) & 63]) : "%3D";
        out += left > 2 ? std::string(1, kAlphabet[n & 63]) : "%3D";
    }
    return out;
}

// {2: videoId, [4: commentId,] 5: {1: 0}, 10: 7}: a comment, or a reply in a thread.
std::string create_params(const std::string& video_id, const std::string& comment_id) {
    if (video_id.empty()) return "";
    std::string pb, inner;
    pb_string(pb, 2, video_id);
    if (!comment_id.empty()) pb_string(pb, 4, comment_id);
    pb_int(inner, 1, 0);
    pb_string(pb, 5, inner);
    pb_int(pb, 10, 7);
    return params_token(pb);
}

// {1: action, 2: 2, 3: commentId, 5: videoId, 6: 0, 7: undo, 23: " "}, as in the WEB toolbar's own commands.
std::string comment_action_params(int action, bool undo, const std::string& video_id, const std::string& comment_id) {
    std::string pb;
    pb_int(pb, 1, static_cast<uint64_t>(action));
    pb_int(pb, 2, 2);
    pb_string(pb, 3, comment_id);
    pb_string(pb, 5, video_id);
    pb_int(pb, 6, 0);
    pb_int(pb, 7, undo ? 1 : 0);
    pb_string(pb, 23, " ");
    return params_token(pb);
}

// The account's vote on each comment: the TV client answers the same continuation as WEB, as commentRenderers
// carrying it. Cosmetic: on any failure the comments simply show no vote.
void apply_votes(const std::string& token, const std::string& access_token, CommentPage& page) {
    net::Response res = post_as_account("next", {{"continuation", token}}, access_token);
    if (!res.ok()) {
        OLOG("yt: comment votes: http %d", res.status);
        return;
    }
    json r = json::parse(res.body, nullptr, false);
    std::unordered_map<std::string, std::string> votes;
    std::function<void(const json&)> walk = [&](const json& j) {
        if (j.is_array()) {
            for (const json& e : j) walk(e);
        } else if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key() == "commentRenderer" && it.value().is_object()) {
                    const json& c = it.value();
                    votes[c.value("commentId", "")] = c.value("isLiked", false) ? "LIKE" : c.value("voteStatus", "");
                } else {
                    walk(it.value());
                }
            }
        }
    };
    try {
        walk(r);
    } catch (const json::exception& e) {
        OLOG("yt: comment votes: %s", e.what());
        return;
    }
    for (Comment& c : page.items) {
        auto v = votes.find(c.id);
        if (v == votes.end()) continue;
        c.liked = v->second == "LIKE";
        c.disliked = v->second == "DISLIKE";
    }
}

}  // namespace

bool Client::comments(const std::string& video_id, const std::string& continuation, const std::string& access_token,
                      CommentPage& out, std::string& error) {
    if (!ensure_visitor(error)) return false;
    ClientDef def = client_def("search", visitor_data_, web_client_version_);
    auto next = [&](json body, json& r) {
        body["context"] = {{"client", def.client}};
        net::Request req;
        req.method = "POST";
        req.url = "https://www.youtube.com/youtubei/v1/next?prettyPrint=false";
        req.headers = client_headers(def, visitor_data_);
        req.body = body.dump();
        net::Response res = net::fetch(req);
        if (!res.ok()) {
            error = http_error("comments", res);
            return false;
        }
        last_response_ = res.body;
        r = json::parse(res.body, nullptr, false);
        if (r.is_discarded()) {
            error = "comments: invalid json";
            return false;
        }
        return true;
    };
    out = CommentPage{};
    std::string token = continuation;
    if (token.empty()) {
        // The watch page only holds the continuation of the comments section.
        json watch;
        if (!next({{"videoId", video_id}}, watch)) return false;
        std::function<void(const json&)> find_section = [&](const json& j) {
            if (!token.empty()) return;
            if (j.is_object()) {
                auto it = j.find("itemSectionRenderer");
                if (it != j.end() && it->is_object() && it->value("sectionIdentifier", "") == "comment-item-section") {
                    token = continuation_token(*it);
                    return;
                }
                for (const json& v : j) find_section(v);
            } else if (j.is_array()) {
                for (const json& v : j) find_section(v);
            }
        };
        find_section(watch);
        if (token.empty()) {
            out.disabled = true;  // turned off, or a live chat instead
            OLOG("yt: comments %s: none (disabled)", video_id.c_str());
            return true;
        }
    }
    json r;
    if (!next({{"continuation", token}}, r)) return false;
    try {
        parse_comments(r, out);
    } catch (const json::exception& e) {
        error = std::string("comments: ") + e.what();
        return false;
    }
    if (out.create_params.empty()) out.create_params = create_params(video_id, "");
    if (!access_token.empty() && !out.items.empty()) apply_votes(token, access_token, out);
    OLOG("yt: comments %s%s -> %zu items, count '%s', next %s, post %s", video_id.c_str(),
         continuation.empty() ? "" : " (continuation)", out.items.size(), out.count.c_str(),
         out.continuation.empty() ? "no" : "yes", out.create_params.empty() ? "no" : "yes");
    return true;
}

bool Client::browse(const std::string& browse_id, const std::string& continuation, const std::string& access_token,
                    Feed& out, std::string& error) {
    ClientDef def = client_def("browse", "");
    json body = {{"context", {{"client", def.client}}}};
    if (continuation.empty()) body["browseId"] = browse_id;
    else body["continuation"] = continuation;
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false";
    req.headers = client_headers(def, "");
    req.headers.emplace_back("Authorization", "Bearer " + access_token);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "browse " + browse_id + ": " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    last_response_ = res.body;
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "browse: invalid json";
        return false;
    }
    out = Feed{};
    if (browse_id == "FEwhat_to_watch" || browse_id == "FEtopics_music") {
        // Home, and the account's music page: rows by topic (next pages bring more rows).
        collect_shelves(r, out);
    } else {
        // Subscriptions "Tous" tab: a titled "most relevant" shelf, then untitled shelves in date order.
        Feed picked;
        collect(r, out, browse_id == "FEsubscriptions" && continuation.empty() ? &picked : nullptr);
        out.highlights = std::move(picked.items);
    }
    OLOG("yt: browse %s%s -> %zu items, %zu highlights, %zu shelves", browse_id.c_str(),
         continuation.empty() ? "" : " (next page)", out.items.size(), out.highlights.size(), out.shelves.size());
    return true;
}

bool suggest(const std::string& query, std::vector<std::string>& out, std::string& error) {
    std::string q;
    for (unsigned char c : query) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.') {
            q += static_cast<char>(c);
        } else {
            char hex[4];
            snprintf(hex, sizeof(hex), "%%%02X", c);
            q += hex;
        }
    }
    net::Request req;
    req.url = "https://suggestqueries.google.com/complete/search?client=firefox&ds=yt&ie=utf-8&oe=utf-8&hl=" + cfg::language() + "&q=" + q;
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "suggest: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);  // ["query", ["s1", "s2", ...]]
    out.clear();
    if (r.is_array() && r.size() > 1 && r[1].is_array())
        for (const json& s : r[1])
            if (s.is_string()) out.push_back(s.get<std::string>());
    return true;
}

Client& shared_client() {
    static Client client;
    return client;
}

std::string Format::video_codec() const {
    if (!is_video()) return "";
    if (mime == "video/mp4" && codecs.compare(0, 4, "avc1") == 0) return "avc1";
    // VP9 profile 0 only: YouTube labels it "vp9"; "vp09.02..." is 10-bit HDR.
    if (mime == "video/webm" && (codecs == "vp9" || codecs.compare(0, 8, "vp09.00.") == 0)) return "vp9";
    // av01.<profile>.<level><tier>.<bitdepth>[...]: main profile, 8-bit (the 10-bit ones are HDR).
    if (mime == "video/mp4" && codecs.compare(0, 7, "av01.0.") == 0) {
        size_t dot = codecs.find('.', 7);
        if (dot != std::string::npos && codecs.compare(dot + 1, 2, "08") == 0) return "av01";
    }
    return "";
}

std::vector<const Format*> rank_videos(const VideoInfo& info, int max_height, const std::vector<std::string>& codecs) {
    auto pref = [&codecs](const Format* f) {
        return std::find(codecs.begin(), codecs.end(), f->video_codec()) - codecs.begin();
    };
    std::vector<const Format*> out;
    for (const Format& f : info.formats)
        if (f.height <= max_height && pref(&f) < static_cast<long>(codecs.size())) out.push_back(&f);
    std::stable_sort(out.begin(), out.end(), [&](const Format* a, const Format* b) {
        if (a->height != b->height) return a->height > b->height;
        if (a->fps != b->fps) return a->fps > b->fps;
        return pref(a) < pref(b);
    });
    return out;
}

std::vector<std::string> parse_codec_list(const std::string& list) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) comma = list.size();
        std::string item = list.substr(start, comma - start);
        item.erase(0, item.find_first_not_of(' '));
        item.erase(item.find_last_not_of(' ') + 1);
        if (!item.empty()) out.push_back(item);
        start = comma + 1;
    }
    return out;
}

const Format* pick_audio(const VideoInfo& info, const std::string& track) {
    auto aac = [](const Format& f) {
        return f.is_audio() && f.mime == "audio/mp4" && f.codecs.compare(0, 4, "mp4a") == 0;
    };
    // The track to play: exact id, else same language ("fr" matches "fr.3" and "fr-FR.3"), else the default.
    std::string wanted;
    if (!track.empty()) {
        for (const Format& f : info.formats)
            if (aac(f) && f.audio_track_id == track) wanted = track;
        std::string lang = track.substr(0, track.find_first_of(".-"));
        for (const Format& f : info.formats) {
            if (!wanted.empty() || !aac(f) || f.audio_track_id.empty()) continue;
            if (f.audio_track_id.substr(0, f.audio_track_id.find_first_of(".-")) == lang) wanted = f.audio_track_id;
        }
    }
    if (wanted.empty())
        for (const Format& f : info.formats)
            if (aac(f) && f.audio_default) wanted = f.audio_track_id;
    const Format* best = nullptr;
    for (const Format& f : info.formats) {
        if (!aac(f) || (!wanted.empty() && f.audio_track_id != wanted)) continue;
        if (!best || f.bitrate > best->bitrate) best = &f;
    }
    return best;
}

bool fetch_captions(const std::string& url, const std::string& translate_to, std::vector<CaptionCue>& out,
                    std::string& error) {
    net::Request req;
    req.url = drop_param(drop_param(url, "fmt"), "tlang") + "&fmt=json3";
    if (!translate_to.empty()) req.url += "&tlang=" + translate_to;
    req.headers = {{"User-Agent", cfg::str({"innertube", "search", "userAgent"})}};
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "captions: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    if (!r.is_object()) {
        error = res.body.empty() ? "captions: empty answer" : "captions: invalid json";
        return false;
    }
    out.clear();
    // json3: events {tStartMs, dDurationMs, segs:[{utf8}]}; speech-recognition tracks split lines into
    // word segments and add "\n"-only events, which carry nothing to show.
    for (const json& e : r.value("events", json::array())) {
        if (!e.contains("segs")) continue;
        CaptionCue cue;
        for (const json& seg : e["segs"]) cue.text += seg.value("utf8", "");
        size_t first = cue.text.find_first_not_of(" \n");
        if (first == std::string::npos) continue;
        cue.text = cue.text.substr(first, cue.text.find_last_not_of(" \n") + 1 - first);
        cue.start_ms = to_int(e, "tStartMs");
        cue.end_ms = cue.start_ms + to_int(e, "dDurationMs");
        out.push_back(std::move(cue));
    }
    OLOG("yt: captions %s -> %zu cues", translate_to.empty() ? "" : ("-> " + translate_to).c_str(), out.size());
    return true;
}

bool rate_video(const std::string& video_id, const std::string& rating, const std::string& access_token,
                std::string& error) {
    std::string endpoint = rating == "like" ? "like/like" : rating == "dislike" ? "like/dislike" : "like/removelike";
    net::Response res = post_as_account(endpoint, {{"target", {{"videoId", video_id}}}}, access_token);
    if (!res.ok()) {
        error = http_error(endpoint.c_str(), res);
        return false;
    }
    OLOG("yt: %s %s ok", endpoint.c_str(), video_id.c_str());
    return true;
}

bool playlist_options(const std::string& video_id, const std::string& access_token, std::vector<PlaylistOption>& out,
                      std::string& error) {
    out.clear();
    net::Response res = post_as_account("playlist/get_add_to_playlist", {{"videoIds", json::array({video_id})}},
                                        access_token);
    if (!res.ok()) {
        error = http_error("get_add_to_playlist", res);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    if (r.is_discarded()) {
        error = "get_add_to_playlist: invalid json";
        return false;
    }
    std::function<void(const json&)> walk = [&](const json& j) {
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key() == "playlistAddToOptionRenderer" && it.value().is_object()) {
                    const json& o = it.value();
                    PlaylistOption p;
                    p.id = o.value("playlistId", "");
                    p.title = text_of(o.value("title", json::object()));
                    p.privacy = o.value("privacy", "");
                    p.contains = o.value("containsSelectedVideos", "") == "ALL";
                    if (!p.id.empty()) out.push_back(std::move(p));
                } else {
                    walk(it.value());
                }
            }
        } else if (j.is_array()) {
            for (const json& e : j) walk(e);
        }
    };
    walk(r);
    OLOG("yt: save options for %s -> %zu playlists", video_id.c_str(), out.size());
    return true;
}

namespace {

// Playlist edits answer 200 with a status: only STATUS_SUCCEEDED counts.
bool succeeded(const char* what, const net::Response& res, std::string& error) {
    if (!res.ok()) {
        error = http_error(what, res);
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 300).c_str());
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    std::string status = r.is_object() ? r.value("status", "") : "";
    if (!status.empty() && status != "STATUS_SUCCEEDED") {
        error = std::string(what) + ": refused (" + status + ")";
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 300).c_str());
        return false;
    }
    return true;
}

}  // namespace

bool edit_playlist(const std::string& playlist_id, const std::string& video_id, bool add,
                   const std::string& access_token, std::string& error) {
    json action = add ? json{{"action", "ACTION_ADD_VIDEO"}, {"addedVideoId", video_id}}
                      : json{{"action", "ACTION_REMOVE_VIDEO_BY_VIDEO_ID"}, {"removedVideoId", video_id}};
    net::Response res = post_as_account("browse/edit_playlist",
                                        {{"playlistId", playlist_id}, {"actions", json::array({action})}}, access_token);
    if (!succeeded("edit_playlist", res, error)) return false;
    OLOG("yt: %s %s %s ok", add ? "added" : "removed", video_id.c_str(), playlist_id.c_str());
    return true;
}

bool create_playlist(const std::string& title, const std::string& privacy, const std::string& video_id,
                     const std::string& access_token, std::string& playlist_id, std::string& error) {
    json body = {{"title", title}, {"privacyStatus", privacy.empty() ? "PRIVATE" : privacy}};
    if (!video_id.empty()) body["videoIds"] = json::array({video_id});
    net::Response res = post_as_account("playlist/create", body, access_token);
    if (!succeeded("create_playlist", res, error)) return false;
    json r = json::parse(res.body, nullptr, false);
    playlist_id = r.is_object() ? r.value("playlistId", "") : "";
    if (playlist_id.empty()) {
        error = "create_playlist: no playlist id";
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 300).c_str());
        return false;
    }
    OLOG("yt: created playlist %s (%s)", playlist_id.c_str(), privacy.c_str());
    return true;
}

bool account_post(const std::string& endpoint, const json& body, const std::string& access_token, std::string& response,
                  std::string& error) {
    net::Response res = post_as_account(endpoint, body, access_token);
    response = res.body;
    if (!res.ok()) {
        error = http_error(endpoint.c_str(), res);
        return false;
    }
    return true;
}

bool set_subscribed(const std::string& channel_id, bool subscribe, const std::string& access_token, std::string& error) {
    std::string endpoint = subscribe ? "subscription/subscribe" : "subscription/unsubscribe";
    net::Response res = post_as_account(endpoint, {{"channelIds", json::array({channel_id})}}, access_token);
    if (!res.ok()) {
        error = http_error(endpoint.c_str(), res);
        return false;
    }
    OLOG("yt: %s %s ok", endpoint.c_str(), channel_id.c_str());
    return true;
}

namespace {

// A comment or reply creation: only a succeeded status or the new comment itself counts (a 200 can be a refusal).
bool create_comment_request(const char* endpoint, const json& body, const std::string& access_token, Comment& out,
                            std::string& error) {
    net::Response res = post_as_account(endpoint, body, access_token);
    if (!res.ok()) {
        error = http_error(endpoint, res);
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 300).c_str());
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    CommentPage page;
    std::string status;
    if (r.is_object()) {
        try {
            parse_comments(r, page);
            status = r.value("actionResult", json::object()).value("status", "");
        } catch (const json::exception& e) {
            OLOG("yt: %s answer: %s", endpoint, e.what());
        }
    }
    if (page.items.empty() && status != "STATUS_SUCCEEDED") {
        error = std::string(endpoint) + ": refused" + (status.empty() ? std::string() : " (" + status + ")");
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 600).c_str());
        return false;
    }
    if (!page.items.empty()) out = page.items.front();
    OLOG("yt: %s ok (%s, status '%s')", endpoint, page.items.empty() ? "not returned" : out.id.c_str(), status.c_str());
    return true;
}

}  // namespace

bool post_comment(const std::string& create_params, const std::string& text, const std::string& access_token,
                  Comment& out, std::string& error) {
    return create_comment_request("comment/create_comment", {{"createCommentParams", create_params}, {"commentText", text}},
                                  access_token, out, error);
}

bool post_reply(const std::string& video_id, const std::string& comment_id, const std::string& text,
                const std::string& access_token, Comment& out, std::string& error) {
    return create_comment_request("comment/create_comment_reply",
                                  {{"createReplyParams", create_params(video_id, comment_id)}, {"commentText", text}},
                                  access_token, out, error);
}

bool comment_action(const std::string& video_id, const std::string& comment_id, const std::string& action,
                    const std::string& access_token, std::string& error) {
    // Codes read from the WEB toolbar: 5 like, 4 dislike, field 7 undoes them. Never guess one: 6 DELETES the comment.
    int type = action == "like" || action == "unlike" ? 5 : action == "dislike" || action == "undislike" ? 4 : 0;
    bool undo = action == "unlike" || action == "undislike";
    if (type == 0 || video_id.empty() || comment_id.empty()) {
        error = "comment action '" + action + "' not supported";
        return false;
    }
    json body = {{"actions", json::array({comment_action_params(type, undo, video_id, comment_id)})}};
    net::Response res = post_as_account("comment/perform_comment_action", body, access_token);
    if (!res.ok()) {
        error = http_error("comment action", res);
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 300).c_str());
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    bool done = false;
    try {
        if (r.is_object() && r.contains("actionResults") && r["actionResults"].is_array())
            for (const json& a : r["actionResults"]) done = done || a.value("status", "") == "STATUS_SUCCEEDED";
    } catch (const json::exception& e) {
        OLOG("yt: comment action answer: %s", e.what());
    }
    if (!done) {
        error = "comment action: refused";
        OLOG("yt: %s %s", error.c_str(), res.body.substr(0, 600).c_str());
        return false;
    }
    OLOG("yt: comment %s %s ok", action.c_str(), comment_id.c_str());
    return true;
}

bool vote_counts(const std::string& video_id, int64_t& likes, int64_t& dislikes, std::string& error) {
    likes = dislikes = -1;
    std::string api = cfg::str({"returnYouTubeDislike", "api"});
    if (api.empty()) api = "https://returnyoutubedislikeapi.com";
    net::Request req;
    req.url = api + "/votes?videoId=" + video_id;
    req.headers = {{"User-Agent", "OmegaTube"}};
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = http_error("ryd", res);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    if (!r.is_object()) {
        error = "ryd: invalid json";
        return false;
    }
    likes = to_int(r, "likes");
    dislikes = to_int(r, "dislikes");
    return true;
}

bool account_info(const std::string& access_token, AccountInfo& out, std::string& error) {
    ClientDef def = client_def("browse", "");
    json body = {{"context", {{"client", def.client}}}};
    net::Request req;
    req.method = "POST";
    req.url = "https://www.youtube.com/youtubei/v1/account/accounts_list?prettyPrint=false";
    req.headers = client_headers(def, "");
    req.headers.emplace_back("Authorization", "Bearer " + access_token);
    req.body = body.dump();
    net::Response res = net::fetch(req);
    if (!res.ok()) {
        error = "accounts_list: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error);
        return false;
    }
    json r = json::parse(res.body, nullptr, false);
    // accountItem {accountName, accountPhoto, channelHandle, isSelected}: the selected one, else the first.
    std::vector<const json*> items;
    std::function<void(const json&)> walk = [&](const json& j) {
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if ((it.key() == "accountItem" || it.key() == "accountItemRenderer") && it.value().is_object())
                    items.push_back(&it.value());
                else
                    walk(it.value());
            }
        } else if (j.is_array()) {
            for (const json& e : j) walk(e);
        }
    };
    if (!r.is_discarded()) walk(r);
    const json* item = nullptr;
    for (const json* i : items)
        if (!item || i->value("isSelected", false)) item = i;
    if (!item) {
        error = "accounts_list: no account";
        return false;
    }
    out.name = text_of(item->value("accountName", json::object()));
    out.handle = text_of(item->value("channelHandle", json::object()));
    out.photo = last_thumbnail(item->value("accountPhoto", json::object()));
    if (out.photo.compare(0, 2, "//") == 0) out.photo = "https:" + out.photo;
    return true;
}


namespace {
// Bytes of the blank at text[i]: a space, a no-break space or a narrow no-break space (fr "1 234"); 0 for none.
size_t blank_at(const std::string& text, size_t i) {
    if (text[i] == ' ') return 1;
    if (text.compare(i, 2, "\xC2\xA0") == 0) return 2;
    if (text.compare(i, 3, "\xE2\x80\xAF") == 0) return 3;
    return 0;
}
}  // namespace

int64_t view_count(const std::string& text) {
    size_t i = text.find_first_of("0123456789");
    if (i == std::string::npos) return -1;
    // The number: groups of digits between marks ("," "." or blanks), as long as a digit follows the mark.
    std::vector<std::string> groups(1);
    std::string marks;  // marks[g]: the one before groups[g + 1] (' ' for any blank)
    while (i < text.size()) {
        char c = text[i];
        if (c >= '0' && c <= '9') {
            groups.back() += c;
            i++;
            continue;
        }
        size_t len = c == ',' || c == '.' ? 1 : blank_at(text, i);
        if (len == 0 || i + len >= text.size() || text[i + len] < '0' || text[i + len] > '9') break;
        marks += c == ',' || c == '.' ? c : ' ';
        groups.emplace_back();
        i += len;
    }
    // "1,5 k" / "1.5K": the last "," or "." is the decimal mark, unless 3 digits follow it ("1,234" / "1.234").
    std::string whole, fraction;
    for (size_t g = 0; g < groups.size(); g++) {
        bool decimal = g > 0 && g + 1 == groups.size() && marks[g - 1] != ' ' && groups[g].size() != 3;
        (decimal ? fraction : whole) += groups[g];
    }
    // The magnitude word right after the number ("K", "M de vues", "mil.", "тыс."), in the client language.
    while (i < text.size() && blank_at(text, i)) i += blank_at(text, i);
    std::string word;
    while (i < text.size() && text[i] != '.' && !blank_at(text, i))
        word += static_cast<char>(std::tolower(static_cast<unsigned char>(text[i++])));
    std::string lang = cfg::language();
    bool mil_is_million = lang == "cs" || lang == "sk";  // "1,2 mil." in Czech; "12 mil" is 12 thousand in Spanish
    int64_t scale = 1;
    for (const char* w : {"k", "tis", "tsd", "\xD1\x82\xD1\x8B\xD1\x81"})  // тыс
        if (word == w) scale = 1000;
    for (const char* w : {"m", "mi", "mio", "mln", "\xD0\xBC\xD0\xBB\xD0\xBD"})  // млн
        if (word == w) scale = 1000000;
    for (const char* w : {"b", "bn", "md", "mrd", "mld", "\xD0\xBC\xD0\xBB\xD1\x80\xD0\xB4"})  // млрд
        if (word == w) scale = 1000000000;
    if (word == "mil") scale = mil_is_million ? 1000000 : 1000;
    // Digits only, no strtod: the TV core runs in a locale whose decimal mark is ",".
    int64_t n = 0;
    for (char c : whole) n = n * 10 + (c - '0');
    n *= scale;
    int64_t unit = scale;
    for (char c : fraction) {
        unit /= 10;
        n += (c - '0') * unit;
    }
    return n;
}

}  // namespace omega::yt
