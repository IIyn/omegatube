#include "omega/core.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include <cstdio>

#include <mbedtls/sha256.h>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>

#include "media/webp_anim.h"
#include "net/http.h"
#include "player/player.h"
#include "yt/auth.h"
#include "yt/innertube.h"
#include "yt/js_solver.h"
#include "yt/music.h"
#include "yt/sponsorblock.h"
#include "yt/watch.h"

#include <memory>

#include <qrcodegen/qrcodegen.hpp>
#include "util/log.h"
#include "util/remote_config.h"

namespace {
constexpr const char* kVersion = OMEGA_VERSION;  // from the repo's VERSION file
}

struct omega_player {
    omega::Player impl;
    std::unique_ptr<omega::yt::WatchReporter> history;  // signed-in YouTube playback only
    nlohmann::json formats = {{"available", nlohmann::json::array()}};  // see omega_player_formats
    explicit omega_player(omega::PlayerConfig cfg) : impl(std::move(cfg)) {}
    ~omega_player() { history.reset(); }  // stop pinging before the player goes away
};

const char* omega_version(void) { return kVersion; }

int omega_selftest(void) {
    int result = 1;
    std::thread worker([&result] {
        try {
            std::string s = "omega";
            s += "tube";
            if (s.size() != 9) throw std::runtime_error("string");
            result = 0;
        } catch (...) {
            result = 2;
        }
    });
    worker.join();
    return result;
}

void omega_log_init_udp(const char* host, int port) {
    omega::log::init_udp(host ? host : "", port);
    OLOG("omegacore %s: log sink %s:%d", kVersion, host ? host : "-", port);
}

void omega_log_line(const char* text) {
    OLOG("app: %s", text ? text : "");
}

int omega_log_tail(char* buf, int buf_size, int max_lines) {
    if (!buf || buf_size <= 0) return 0;
    std::string joined;
    for (const auto& line : omega::log::tail(max_lines > 0 ? static_cast<size_t>(max_lines) : 0)) {
        joined += line;
        joined += '\n';
    }
    size_t n = std::min(joined.size(), static_cast<size_t>(buf_size - 1));
    memcpy(buf, joined.data(), n);
    buf[n] = '\0';
    return static_cast<int>(n);
}

omega_player* omega_player_create(void* window, int width, int height, const char* video_url, const char* audio_url) {
    omega::PlayerConfig cfg;
    cfg.window = window;
    cfg.width = width;
    cfg.height = height;
    cfg.video_url = video_url ? video_url : "";
    cfg.audio_url = audio_url ? audio_url : "";
    cfg.app_id = "org.omegatube.app";
    cfg.app_version = kVersion;
    auto* p = new omega_player(std::move(cfg));
    if (!p->impl.start()) {
        OLOG("player start failed: %s", p->impl.error().c_str());
        delete p;
        return nullptr;
    }
    return p;
}

namespace {

omega_player* start_youtube(void* window, int width, int height, omega::yt::Client& client,
                            const omega::yt::VideoInfo& info, const omega::yt::Format* video,
                            const omega::yt::Format* audio, int64_t start_ms,
                            const std::vector<std::string>& skipped_clients, bool& stream_refused) {
    stream_refused = false;
    if (video)
        OLOG("youtube: video itag %d %dx%d@%d %s %lld kb/s, audio itag %d %s %d Hz", video->itag, video->width,
             video->height, video->fps, video->codecs.c_str(), static_cast<long long>(video->bitrate / 1000), audio->itag,
             audio->codecs.c_str(), audio->audio_sample_rate);
    else
        OLOG("youtube: audio only, itag %d %s %lld kb/s %d Hz", audio->itag, audio->codecs.c_str(),
             static_cast<long long>(audio->bitrate / 1000), audio->audio_sample_rate);

    omega::PlayerConfig cfg;
    cfg.window = window;
    cfg.width = width;
    cfg.height = height;
    cfg.video_url = video ? video->url : "";
    cfg.audio_url = audio->url;
    // Music: no video track, nothing on the video plane (the app draws the whole screen).
    cfg.use_video = cfg.use_display = video != nullptr;
    // Stream requests carry the User-Agent of the client that resolved them (primary or fallback).
    cfg.stream_headers = info.user_agent.empty() ? client.stream_headers()
                                                 : omega::net::Headers{{"User-Agent", info.user_agent}};
    if (video) {
        cfg.fps = video->fps > 0 ? video->fps : 30;
        cfg.max_width = video->width;
        cfg.max_height = video->height;
    }
    cfg.duration_ms = info.length_s * 1000;
    cfg.live = info.is_live;
    cfg.start_ms = info.is_live ? 0 : start_ms;
    // Expired URLs (403/410): ask InnerTube again and keep the same formats (and audio language).
    std::string id = info.id, audio_track = audio->audio_track_id;
    int video_itag = video ? video->itag : 0, audio_itag = audio->itag;
    cfg.refresh_urls = [id, video_itag, audio_itag, audio_track, skipped_clients](std::string& v, std::string& a) {
        omega::yt::Client fresh_client;
        for (const auto& name : skipped_clients) fresh_client.skip_client(name);
        omega::yt::VideoInfo fresh;
        std::string err;
        if (!fresh_client.player(id, fresh, err)) {
            OLOG("refresh %s: %s", id.c_str(), err.c_str());
            return false;
        }
        for (const auto& f : fresh.formats) {
            if (f.itag == video_itag) v = f.url;
            if (f.itag == audio_itag && f.audio_track_id == audio_track) a = f.url;
        }
        return (video_itag == 0 || !v.empty()) && !a.empty();
    };
    cfg.app_id = "org.omegatube.app";
    cfg.app_version = kVersion;
    auto* p = new omega_player(std::move(cfg));
    if (!p->impl.start()) {
        OLOG("player start failed: %s", p->impl.error().c_str());
        stream_refused = p->impl.stream_refused();
        delete p;
        return nullptr;
    }
    if (omega::yt::shared_auth().signed_in() && !info.is_live) {
        omega::Player* player = &p->impl;
        p->history = std::make_unique<omega::yt::WatchReporter>(id, info.length_s * 1000, [player] {
            omega::PlayerStats s = player->stats();
            return s.state == 3 ? s.position_ms : int64_t(-1);  // only while PLAYING
        });
    }
    return p;
}

}  // namespace

namespace {

// Why the last omega_player_create_youtube failed (omega_player_last_error).
std::mutex g_play_error_mutex;
nlohmann::json g_play_error = nlohmann::json::object();

void set_play_error(const std::string& kind, const std::string& status, const std::string& reason,
                    const std::string& detail) {
    std::lock_guard<std::mutex> lock(g_play_error_mutex);
    g_play_error = {{"kind", kind},
                    {"status", status},
                    {"reason", reason},
                    {"detail", detail},
                    {"signedIn", omega::yt::shared_auth().signed_in()}};
}

// YouTube's playabilityStatus (or HTTP refusal) -> the app's error kinds.
std::string refusal_kind(const std::string& status) {
    if (status == "LOGIN_REQUIRED") return "login";
    if (status.rfind("AGE_", 0) == 0 || status == "CONTENT_CHECK_REQUIRED") return "age";
    if (status == "LIVE_STREAM_OFFLINE") return "upcoming";
    if (status == "UNPLAYABLE") return "unplayable";
    if (status == "ERROR") return "unavailable";
    if (status == "HTTP_429") return "rate_limited";
    if (status.rfind("HTTP_", 0) == 0) return "http";
    if (status == "NETWORK") return "network";
    return "other";
}

// Audio languages of a multi-track video, in YouTube's order (one entry per track id).
nlohmann::json audio_tracks_json(const omega::yt::VideoInfo& info) {
    nlohmann::json tracks = nlohmann::json::array();
    std::vector<std::string> seen;
    for (const auto& f : info.formats) {
        if (!f.is_audio() || f.audio_track_id.empty() ||
            std::find(seen.begin(), seen.end(), f.audio_track_id) != seen.end())
            continue;
        seen.push_back(f.audio_track_id);
        tracks.push_back({{"id", f.audio_track_id}, {"name", f.audio_track_name}, {"default", f.audio_default}});
    }
    return tracks;
}

}  // namespace

omega_player* omega_player_create_youtube(void* window, int width, int height, const char* video_id,
                                          int max_height, const char* codecs, int64_t start_ms,
                                          const char* audio_track) {
    omega::yt::Client client;
    omega::yt::VideoInfo info;
    std::string error;
    if (!client.player(video_id ? video_id : "", info, error)) {
        OLOG("youtube %s: %s", video_id ? video_id : "-", error.c_str());
        const omega::yt::Client::Refusal& r = client.refusal();
        set_play_error(refusal_kind(r.status), r.status, r.reason, error);
        return nullptr;
    }
    std::vector<std::string> prefs = omega::yt::parse_codec_list(codecs && *codecs ? codecs : "avc1,vp9");
    // Clients whose streams googlevideo refused (403 even with fresh URLs: our IP flagged as a bot).
    std::vector<std::string> skipped_clients;
    for (;;) {
        std::vector<const omega::yt::Format*> videos =
            omega::yt::rank_videos(info, max_height > 0 ? max_height : 1080, prefs);
        const omega::yt::Format* audio = omega::yt::pick_audio(info, audio_track ? audio_track : "");
        if (videos.empty() || !audio) {
            OLOG("youtube %s: no playable video (%s) / AAC audio format", video_id, codecs ? codecs : "-");
            set_play_error("formats", "", "", videos.empty() ? "no video format for " + std::string(codecs ? codecs : "-")
                                                              : "no AAC audio format");
            return nullptr;
        }
        // A codec the TV refuses (ESPlayer rejects its stream info) is dropped and the next best format tried.
        std::vector<std::string> refused;
        bool stream_refused = false;
        for (const omega::yt::Format* video : videos) {
            if (std::find(refused.begin(), refused.end(), video->video_codec()) != refused.end()) continue;
            omega_player* p = start_youtube(window, width, height, client, info, video, audio, start_ms,
                                            skipped_clients, stream_refused);
            if (p) {
                // What the quality panel offers: the format each height cap would pick (codecs the TV refused aside).
                auto entry = [](const omega::yt::Format* f) {
                    return nlohmann::json{
                        {"width", f->width}, {"height", f->height}, {"fps", f->fps}, {"codec", f->video_codec()}};
                };
                nlohmann::json available = nlohmann::json::array();
                int last_height = -1;
                for (const omega::yt::Format* f : omega::yt::rank_videos(info, INT32_MAX, prefs)) {
                    if (f->height == last_height ||
                        std::find(refused.begin(), refused.end(), f->video_codec()) != refused.end())
                        continue;
                    last_height = f->height;
                    available.push_back(entry(f));
                }
                p->formats = {{"current", entry(video)},  {"available", available}, {"live", info.is_live},
                              {"title", info.title}, {"author", info.author}, {"description", info.description},
                              {"views", info.views}, {"channelId", info.channel_id}, {"audioTrack", audio->audio_track_id}};
                p->formats["audioTracks"] = audio_tracks_json(info);
                nlohmann::json captions = nlohmann::json::array(), translations = nlohmann::json::array();
                for (const auto& c : info.captions)
                    captions.push_back({{"url", c.url}, {"lang", c.lang}, {"name", c.name}, {"auto", c.automatic},
                                        {"translatable", c.translatable}});
                for (const auto& t : info.translations) translations.push_back({{"code", t.first}, {"name", t.second}});
                p->formats["captions"] = captions;
                p->formats["translations"] = translations;
                return p;
            }
            if (stream_refused) break;  // not the codec: the other formats of this client would be refused too
            refused.push_back(video->video_codec());
        }
        if (!stream_refused) {
            std::vector<std::string> last = omega::log::tail(1);  // "player start failed: ..."
            set_play_error("player", "", "", last.empty() ? "" : last.back());
            return nullptr;
        }
        OLOG("youtube %s: streams refused for %s, trying another player client", video_id, info.client.c_str());
        skipped_clients.push_back(info.client);
        client.skip_client(info.client);
        if (!client.player(video_id, info, error)) {
            OLOG("youtube %s: %s", video_id, error.c_str());
            // Shown like a bot check: same cause (flagged IP), same advice.
            set_play_error("login", "STREAM_REFUSED", "", "YouTube refused the video streams");
            return nullptr;
        }
    }
}

omega_player* omega_player_create_youtube_audio(void* window, int width, int height, const char* video_id,
                                                int64_t start_ms, const char* audio_track) {
    std::string id = video_id ? video_id : "";
    omega::yt::Client client;
    omega::yt::VideoInfo info;
    std::string error;
    if (!client.player(id, info, error)) {
        OLOG("youtube %s: %s", id.c_str(), error.c_str());
        const omega::yt::Client::Refusal& r = client.refusal();
        set_play_error(refusal_kind(r.status), r.status, r.reason, error);
        return nullptr;
    }
    std::vector<std::string> skipped_clients;
    for (;;) {
        const omega::yt::Format* audio = omega::yt::pick_audio(info, audio_track ? audio_track : "");
        if (!audio) {
            OLOG("youtube %s: no AAC audio format", id.c_str());
            set_play_error("formats", "", "", "no AAC audio format");
            return nullptr;
        }
        bool stream_refused = false;
        omega_player* p = start_youtube(window, width, height, client, info, nullptr, audio, start_ms, skipped_clients,
                                        stream_refused);
        if (p) {
            p->formats = {{"available", nlohmann::json::array()}, {"live", info.is_live}, {"title", info.title},
                          {"author", info.author}, {"description", info.description}, {"views", info.views},
                          {"channelId", info.channel_id}, {"audioTrack", audio->audio_track_id},
                          {"audioTracks", audio_tracks_json(info)}, {"captions", nlohmann::json::array()},
                          {"translations", nlohmann::json::array()}};
            return p;
        }
        if (!stream_refused) {
            std::vector<std::string> last = omega::log::tail(1);
            set_play_error("player", "", "", last.empty() ? "" : last.back());
            return nullptr;
        }
        OLOG("youtube %s: streams refused for %s, trying another player client", id.c_str(), info.client.c_str());
        skipped_clients.push_back(info.client);
        client.skip_client(info.client);
        if (!client.player(id, info, error)) {
            set_play_error("login", "STREAM_REFUSED", "", "YouTube refused the video streams");
            return nullptr;
        }
    }
}

namespace {

// Previews: the InnerTube "player" answers (stream URLs, valid for hours) of the videos around the focus,
// resolved ahead by omega_preview_prefetch so a preview only has to fetch media when it starts. Two requests for
// the same video at once share one resolution (the second waits for the first).
struct PreviewResolution {
    omega::yt::VideoInfo info;
    omega::net::Headers headers;
    std::chrono::system_clock::time_point at;   // wall clock: a TV in standby must not look younger than it is
};
std::mutex g_preview_mutex;
std::condition_variable g_preview_cv;
std::map<std::string, PreviewResolution> g_preview_cache;
std::set<std::string> g_preview_resolving;
constexpr auto kPreviewTtl = std::chrono::minutes(90);
constexpr size_t kPreviewCacheSize = 8;
constexpr int kPreviewFrames = 36;   // animated-preview frames kept in a sprite sheet (6x6 cells of 320x180)
constexpr size_t kPreviewMaxBytes = 4u << 20;   // an animated preview is a few hundred KB

// Preview ids are YouTube video ids: 11 characters of [A-Za-z0-9_-].
bool valid_video_id(const std::string& id) {
    if (id.size() != 11) return false;
    for (char c : id)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')) return false;
    return true;
}

// Preview images only come from YouTube's image hosts, over https.
bool allowed_preview_url(const std::string& url) {
    static const char kScheme[] = "https://";
    if (url.compare(0, sizeof(kScheme) - 1, kScheme) != 0) return false;
    const size_t host_end = url.find_first_of("/?#", sizeof(kScheme) - 1);
    const std::string host = url.substr(sizeof(kScheme) - 1, host_end == std::string::npos ? std::string::npos : host_end - (sizeof(kScheme) - 1));
    for (const char* suffix : {".ytimg.com", ".ggpht.com", ".googleusercontent.com"}) {
        const std::string s = suffix;
        if (host.size() > s.size() && host.compare(host.size() - s.size(), s.size(), s) == 0) return true;
    }
    return false;
}

bool resolve_preview(const std::string& id, omega::yt::VideoInfo& info, omega::net::Headers& headers,
                     std::string& error) {
    std::unique_lock<std::mutex> lock(g_preview_mutex);
    g_preview_cv.wait(lock, [&] { return g_preview_resolving.count(id) == 0; });
    auto hit = g_preview_cache.find(id);
    if (hit != g_preview_cache.end() && std::chrono::system_clock::now() - hit->second.at < kPreviewTtl) {
        info = hit->second.info;
        headers = hit->second.headers;
        return true;
    }
    g_preview_resolving.insert(id);
    lock.unlock();

    // From here on the id is "in flight": whatever happens (even an exception while caching), it is released and
    // the waiters are woken, or the decoder chain would block on it for ever.
    struct Release {
        std::unique_lock<std::mutex>& lock;
        const std::string& id;
        ~Release() {
            if (!lock.owns_lock()) lock.lock();
            g_preview_resolving.erase(id);
            g_preview_cv.notify_all();
        }
    } release{lock, id};

    bool ok = false;
    try {
        omega::yt::Client client;
        client.adopt_session(omega::yt::shared_client());   // no home page fetch per resolution
        ok = client.player(id, info, error);
        if (ok) {
            headers = info.user_agent.empty() ? client.stream_headers()
                                              : omega::net::Headers{{"User-Agent", info.user_agent}};
            omega::yt::shared_client().adopt_session(client);   // (and the other way round, if it had none yet)
        }
    } catch (...) {
        error = "preview resolve: unexpected failure";
        return false;
    }
    if (!ok) return false;

    try {
        lock.lock();
        const auto now = std::chrono::system_clock::now();
        for (auto it = g_preview_cache.begin(); it != g_preview_cache.end();)
            it = now - it->second.at >= kPreviewTtl ? g_preview_cache.erase(it) : std::next(it);
        while (g_preview_cache.size() >= kPreviewCacheSize) {   // oldest first (entries live a fixed time: FIFO is LRU)
            auto oldest = g_preview_cache.begin();
            for (auto it = g_preview_cache.begin(); it != g_preview_cache.end(); ++it)
                if (it->second.at < oldest->second.at) oldest = it;
            g_preview_cache.erase(oldest);
        }
        g_preview_cache[id] = PreviewResolution{info, headers, now};
    } catch (...) {
        // Out of memory while caching: the answer is still good for this caller, it just is not kept.
    }
    return true;
}

void forget_preview(const std::string& id) {
    std::lock_guard<std::mutex> lock(g_preview_mutex);
    g_preview_cache.erase(id);
}

}  // namespace

int omega_preview_prefetch(const char* video_id) {
    try {
        std::string id = video_id ? video_id : "", error;
        omega::yt::VideoInfo info;
        omega::net::Headers headers;
        if (!valid_video_id(id) || !resolve_preview(id, info, headers, error)) {
            OLOG("preview prefetch %s: %s", id.c_str(), error.empty() ? "bad id" : error.c_str());
            return 0;
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

omega_player* omega_player_create_preview(void* window, int width, int height, const char* video_id, int max_height,
                                          const char* codecs, int64_t start_ms) {
    try {
        const std::string id = video_id ? video_id : "";
        if (!valid_video_id(id)) return nullptr;
        omega::yt::VideoInfo info;
        omega::net::Headers headers;
        std::string error;
        if (!resolve_preview(id, info, headers, error)) {
            OLOG("preview %s: %s", id.c_str(), error.c_str());
            return nullptr;
        }
        if (info.is_live) return nullptr;  // broadcasts: numbered segments from the live edge, not a quick preview
        std::vector<std::string> prefs = omega::yt::parse_codec_list(codecs && *codecs ? codecs : "avc1,vp9");
        std::vector<const omega::yt::Format*> videos =
            omega::yt::rank_videos(info, max_height > 0 ? max_height : 720, prefs);
        // 60 fps doubles the data (and the time to the first frames) for no visible gain in a muted backdrop: try the
        // <= 30 fps formats first (the best resolution, then codec preference, among them), the 60 fps ones after.
        std::stable_partition(videos.begin(), videos.end(), [](const omega::yt::Format* f) { return f->fps <= 30; });
        int tries = 0;
        for (const omega::yt::Format* video : videos) {
            if (++tries > 3) break;  // codecs the TV refuses: try a couple of others, not every format
            omega::PlayerConfig cfg;
            cfg.window = window;
            cfg.width = width;
            cfg.height = height;
            cfg.video_url = video->url;
            cfg.stream_headers = headers;
            cfg.fps = video->fps > 0 ? video->fps : 30;
            cfg.max_width = video->width;
            cfg.max_height = video->height;
            cfg.duration_ms = info.length_s * 1000;
            cfg.start_ms = start_ms > 0 ? start_ms : 0;
            cfg.use_audio = false;      // muted: no audio stream at all (also less data)
            cfg.max_queue_ms = 10000;   // short read-ahead: the user often moves on after a few seconds
            cfg.feed_ahead_ms = 6000;
            cfg.app_id = "org.omegatube.app";
            cfg.app_version = kVersion;
            std::unique_ptr<omega_player> p(new omega_player(std::move(cfg)));
            if (p->impl.start()) {
                // No WatchReporter: a preview is not a watch (no history entry, no view).
                OLOG("preview %s: itag %d %dx%d %s, video only", id.c_str(), video->itag, video->width, video->height,
                     video->codecs.c_str());
                return p.release();
            }
            OLOG("preview start failed: %s", p->impl.error().c_str());
        }
        forget_preview(id);  // possibly stale / refused URLs: resolve afresh next time
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

void omega_player_toggle_pause(omega_player* p) {
    if (p) p->impl.toggle_pause();
}

int omega_player_seek(omega_player* p, int64_t position_ms) { return p && p->impl.seek(position_ms) ? 0 : -1; }

int omega_player_set_rate(omega_player* p, double rate) { return p && p->impl.set_rate(rate) ? 0 : -1; }

void omega_player_get_stats(omega_player* p, omega_player_stats* out) {
    if (!p || !out) return;
    omega::PlayerStats s = p->impl.stats();
    out->state = s.state;
    out->eos = s.eos;
    out->position_ms = s.position_ms;
    out->video_queued_ms = s.video_queued_ms;
    out->audio_queued_ms = s.audio_queued_ms;
    out->video_submitted_ms = s.video_submitted_ms;
    out->audio_submitted_ms = s.audio_submitted_ms;
    out->longest_stall_ms = s.longest_stall_ms;
    out->video_underruns = s.video_underruns;
    out->audio_underruns = s.audio_underruns;
    out->stalls = s.stalls;
    out->errors = s.errors;
    out->video_kbps = s.video_kbps;
    out->audio_kbps = s.audio_kbps;
    out->duration_ms = s.duration_ms;
    out->reconnecting = s.reconnecting;
    out->buffering = s.buffering;
}

void omega_player_destroy(omega_player* p) { delete p; }

namespace {
char* to_c_json(const nlohmann::json& j);
}

char* omega_player_last_error(void) {
    std::lock_guard<std::mutex> lock(g_play_error_mutex);
    return to_c_json(g_play_error);
}

char* omega_player_formats(omega_player* p) {
    return to_c_json(p ? p->formats : nlohmann::json{{"available", nlohmann::json::array()}});
}

namespace {

char* to_c_json(const nlohmann::json& j) {
    std::string s = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    char* out = static_cast<char*>(malloc(s.size() + 1));
    memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

nlohmann::json items_json(const std::vector<omega::yt::FeedItem>& list) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& it : list)
        items.push_back({{"id", it.video_id},
                         {"title", it.title},
                         {"channel", it.channel},
                         {"duration", it.duration},
                         {"views", omega::yt::view_count(it.views_text)},
                         {"published", it.published},
                         {"thumbnail", it.thumbnail},
                         {"preview", it.preview},
                         {"live", it.is_live},
                         {"watched", it.watched_percent},
                         {"playlistId", it.playlist_id},
                         {"kind", it.kind},
                         {"music", it.music}});
    return items;
}

nlohmann::json feed_json(const omega::yt::Feed& feed) {
    nlohmann::json j = {{"items", items_json(feed.items)}, {"continuation", feed.continuation}};
    if (!feed.highlights.empty()) j["highlights"] = items_json(feed.highlights);
    if (!feed.shelves.empty()) {
        nlohmann::json shelves = nlohmann::json::array();
        for (const auto& s : feed.shelves)
            shelves.push_back({{"title", s.title}, {"items", items_json(s.items)}, {"continuation", s.continuation}});
        j["shelves"] = shelves;
    }
    return j;
}

}  // namespace

char* omega_yt_search(const char* query, const char* continuation) {
    omega::yt::Feed feed;
    std::string error;
    if (!omega::yt::shared_client().search(query ? query : "", continuation ? continuation : "", feed, error))
        return to_c_json({{"error", error}});
    return to_c_json(feed_json(feed));
}

namespace {

omega::yt::DeviceCode g_device_code;  // last code from omega_auth_begin (poll only receives its id)

}  // namespace

char* omega_yt_browse(const char* browse_id, const char* continuation) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    omega::yt::Feed feed;
    if (!omega::yt::shared_client().browse(browse_id ? browse_id : "", continuation ? continuation : "", token, feed,
                                           error))
        return to_c_json({{"error", error}});
    return to_c_json(feed_json(feed));
}

char* omega_yt_playlist(const char* video_id, const char* playlist_id) {
    omega::yt::Feed feed;
    std::string title, error;
    std::string token = omega::yt::shared_auth().signed_in() ? omega::yt::shared_auth().access_token(error) : "";
    error.clear();  // no token: public lists and mixes still work
    if (!omega::yt::shared_client().playlist(video_id ? video_id : "", playlist_id ? playlist_id : "", feed, title,
                                             error, token))
        return to_c_json({{"error", error}});
    nlohmann::json j = feed_json(feed);
    j["title"] = title;
    return to_c_json(j);
}

char* omega_yt_playlist_page(const char* playlist_id, const char* continuation) {
    omega::yt::Feed feed;
    std::string title, error;
    std::string token = omega::yt::shared_auth().signed_in() ? omega::yt::shared_auth().access_token(error) : "";
    error.clear();  // no token: public lists still open
    if (!omega::yt::shared_client().playlist_page(playlist_id ? playlist_id : "", continuation ? continuation : "",
                                                  feed, title, error, token))
        return to_c_json({{"error", error}});
    nlohmann::json j = feed_json(feed);
    j["title"] = title;
    return to_c_json(j);
}

char* omega_yt_related(const char* video_id) {
    omega::yt::Feed feed;
    std::string error;
    std::string token = omega::yt::shared_auth().signed_in() ? omega::yt::shared_auth().access_token(error) : "";
    error.clear();
    if (!omega::yt::shared_client().related(video_id ? video_id : "", token, feed, error))
        return to_c_json({{"error", error}});
    return to_c_json(feed_json(feed));
}

char* omega_yt_details(const char* video_id) {
    std::string id = video_id ? video_id : "", error;
    std::string token = omega::yt::shared_auth().signed_in() ? omega::yt::shared_auth().access_token(error) : "";
    omega::yt::VideoDetails d;
    if (!omega::yt::shared_client().details(id, token, d, error)) return to_c_json({{"error", error}});
    int64_t likes = -1, dislikes = -1;
    std::string vote_error;
    if (!omega::yt::vote_counts(id, likes, dislikes, vote_error)) OLOG("details %s: %s", id.c_str(), vote_error.c_str());
    nlohmann::json chapters = nlohmann::json::array();
    for (const auto& c : d.chapters) chapters.push_back({{"start", c.start_ms}, {"title", c.title}, {"thumbnail", c.thumbnail}});
    return to_c_json({{"channelId", d.channel_id},
                      {"chapters", chapters},
                      {"channel", d.channel},
                      {"channelAvatar", d.channel_avatar},
                      {"subscribers", d.subscribers},
                      {"date", d.date},
                      {"likes", likes},
                      {"dislikes", dislikes},
                      {"likeStatus", d.like_status},
                      {"subscribed", d.subscribed}});
}

namespace {

// Runs an account action with a fresh access token: {"ok":true} or {"error"}.
template <typename Fn>
char* account_action(Fn action) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    if (!action(token, error)) return to_c_json({{"error", error}});
    return to_c_json({{"ok", true}});
}

}  // namespace

char* omega_yt_rate(const char* video_id, const char* rating) {
    std::string id = video_id ? video_id : "", r = rating ? rating : "none";
    return account_action([&](const std::string& token, std::string& error) {
        return omega::yt::rate_video(id, r, token, error);
    });
}

char* omega_yt_library_playlists(void) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    std::vector<omega::yt::LibraryPlaylist> lists;
    if (!omega::yt::shared_client().library_playlists(token, lists, error)) return to_c_json({{"error", error}});
    nlohmann::json items = nlohmann::json::array();
    for (const auto& p : lists) {
        bool mix = p.id.compare(0, 2, "RD") == 0;
        items.push_back({{"id", p.video_id}, {"title", p.title}, {"channel", p.subtitle}, {"duration", p.count},
                         {"thumbnail", p.thumbnail}, {"playlistId", p.id}, {"kind", mix ? "mix" : "playlist"},
                         {"owned", p.owned}});
    }
    return to_c_json({{"items", items}});
}

char* omega_yt_playlist_options(const char* video_id) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    std::vector<omega::yt::PlaylistOption> options;
    if (!omega::yt::playlist_options(video_id ? video_id : "", token, options, error))
        return to_c_json({{"error", error}});
    nlohmann::json list = nlohmann::json::array();
    for (const auto& o : options)
        list.push_back({{"id", o.id}, {"title", o.title}, {"privacy", o.privacy}, {"contains", o.contains}});
    return to_c_json({{"playlists", list}});
}

char* omega_yt_playlist_edit(const char* playlist_id, const char* video_id, int add) {
    std::string list = playlist_id ? playlist_id : "", id = video_id ? video_id : "";
    return account_action([&](const std::string& token, std::string& error) {
        return omega::yt::edit_playlist(list, id, add != 0, token, error);
    });
}

char* omega_yt_playlist_create(const char* title, const char* privacy, const char* video_id) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    std::string id;
    if (!omega::yt::create_playlist(title ? title : "", privacy ? privacy : "", video_id ? video_id : "", token, id,
                                    error))
        return to_c_json({{"error", error}});
    return to_c_json({{"playlistId", id}});
}

char* omega_yt_subscribe(const char* channel_id, int subscribe) {
    std::string id = channel_id ? channel_id : "";
    return account_action([&](const std::string& token, std::string& error) {
        return omega::yt::set_subscribed(id, subscribe != 0, token, error);
    });
}

char* omega_yt_channel(const char* channel_id, const char* continuation) {
    omega::yt::Feed feed;
    omega::yt::ChannelInfo header;
    std::string error;
    if (!omega::yt::shared_client().channel(channel_id ? channel_id : "", continuation ? continuation : "", feed, header,
                                            error))
        return to_c_json({{"error", error}});
    nlohmann::json j = feed_json(feed);
    j["title"] = header.title;
    j["avatar"] = header.avatar;
    j["subscribers"] = header.subscribers;
    return to_c_json(j);
}

namespace {

nlohmann::json comment_json(const omega::yt::Comment& c) {
    return {{"id", c.id},           {"author", c.author}, {"avatar", c.avatar},   {"text", c.text},
            {"published", c.published}, {"likes", c.likes}, {"replies", c.replies}, {"pinned", c.pinned},
            {"creator", c.creator}, {"hearted", c.hearted}, {"replyToken", c.reply_token},
            {"liked", c.liked}, {"disliked", c.disliked}};
}

}  // namespace

char* omega_yt_comments(const char* video_id, const char* continuation) {
    omega::yt::CommentPage page;
    std::string error;
    std::string token = omega::yt::shared_auth().signed_in() ? omega::yt::shared_auth().access_token(error) : "";
    error.clear();  // no token: the comments still load, without the account's votes
    if (!omega::yt::shared_client().comments(video_id ? video_id : "", continuation ? continuation : "", token, page, error))
        return to_c_json({{"error", error}});
    nlohmann::json items = nlohmann::json::array();
    for (const auto& c : page.items) items.push_back(comment_json(c));
    return to_c_json({{"items", items},
                      {"continuation", page.continuation},
                      {"count", page.count},
                      {"sortTop", page.sort_top},
                      {"sortNewest", page.sort_newest},
                      {"createParams", page.create_params},
                      {"disabled", page.disabled}});
}

char* omega_preview_sheet(const char* video_id, const char* url, const char* out_path) {
    try {
        const std::string id = video_id ? video_id : "";
        std::string preview = url ? url : "";
        if (!valid_video_id(id)) return to_c_json({{"error", "preview: bad id"}});
        if (preview.empty()) {
            // Feeds whose items carry no preview URL (the TV client's home tiles): the WEB search for the video's id
            // lists it with its richThumbnail. The URL is signed, so it cannot be built from the id. A client of its
            // own (the shared one keeps per-request state), borrowing the shared session.
            omega::yt::Client client;
            client.adopt_session(omega::yt::shared_client());
            omega::yt::Feed feed;
            std::string error;
            if (!client.search(id, "", feed, error)) return to_c_json({{"error", "preview: " + error}});
            omega::yt::shared_client().adopt_session(client);
            for (const auto& it : feed.items)
                if (it.video_id == id && !it.preview.empty()) {
                    preview = it.preview;
                    break;
                }
            if (preview.empty()) return to_c_json({{"error", "preview: none"}, {"none", true}});
        }
        if (!allowed_preview_url(preview)) return to_c_json({{"error", "preview: unexpected host"}, {"none", true}});
        omega::net::Request req;
        req.url = preview;
        omega::net::Response res = omega::net::fetch(req, kPreviewMaxBytes);
        if (!res.ok())
            return to_c_json({{"error", "preview: " + (res.error.empty() ? "http " + std::to_string(res.status) : res.error)}});
        omega::media::SpriteSheet sheet;
        std::string error;
        if (!omega::media::webp_to_sheet(res.body, out_path ? out_path : "", kPreviewFrames, sheet, error))
            return sheet.none ? to_c_json({{"error", error}, {"none", true}}) : to_c_json({{"error", error}});
        return to_c_json({{"cols", sheet.cols}, {"rows", sheet.rows}, {"frames", sheet.frames}, {"delay", sheet.delay_ms}});
    } catch (const std::exception& e) {
        return to_c_json({{"error", std::string("preview: ") + e.what()}});
    }
}

char* omega_yt_post_comment(const char* create_params, const char* text) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    omega::yt::Comment c;
    if (!omega::yt::post_comment(create_params ? create_params : "", text ? text : "", token, c, error))
        return to_c_json({{"error", error}});
    nlohmann::json comment = c.id.empty() && c.text.empty() ? nlohmann::json() : comment_json(c);
    return to_c_json({{"ok", true}, {"comment", comment}});
}

char* omega_yt_post_reply(const char* video_id, const char* comment_id, const char* text) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    omega::yt::Comment c;
    if (!omega::yt::post_reply(video_id ? video_id : "", comment_id ? comment_id : "", text ? text : "", token, c, error))
        return to_c_json({{"error", error}});
    nlohmann::json comment = c.id.empty() && c.text.empty() ? nlohmann::json() : comment_json(c);
    return to_c_json({{"ok", true}, {"comment", comment}});
}

char* omega_yt_comment_action(const char* video_id, const char* comment_id, const char* action) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    if (!omega::yt::comment_action(video_id ? video_id : "", comment_id ? comment_id : "", action ? action : "", token, error))
        return to_c_json({{"error", error}});
    return to_c_json({{"ok", true}});
}

char* omega_yt_captions(const char* url, const char* translate_to) {
    std::vector<omega::yt::CaptionCue> cues;
    std::string error;
    if (!omega::yt::fetch_captions(url ? url : "", translate_to ? translate_to : "", cues, error))
        return to_c_json({{"error", error}});
    nlohmann::json list = nlohmann::json::array();
    for (const auto& c : cues) list.push_back({{"start", c.start_ms}, {"end", c.end_ms}, {"text", c.text}});
    return to_c_json({{"cues", list}});
}

namespace {

nlohmann::json music_track_json(const omega::yt::MusicTrack& t) {
    return {{"id", t.video_id},  {"title", t.title},         {"artist", t.artist}, {"album", t.album},
            {"year", t.year},    {"thumbnail", t.thumbnail}, {"square", t.square}, {"duration", t.duration_s}};
}

}  // namespace

// YouTube Music page, in pages: the signed-in account's music rows (TV client "FEtopics_music": listen again, mixes
// and artists for you...), then YouTube Music's new releases, then its anonymous home (generic playlists) last.
// The continuation names the stage: "tv:<token>", "new:", "ytm:<token>" ("" starts over).
char* omega_music_home(const char* continuation) {
    std::string next = continuation ? continuation : "";
    if (next.empty()) {
        omega::yt::Auth& auth = omega::yt::shared_auth();
        next = auth.signed_in() ? "tv:" : "new:";
    }
    omega::yt::Feed feed;
    // A stage without rows (failed, or nothing for this account) hands over to the next one.
    while (feed.shelves.empty() && !next.empty()) {
        std::string stage = next.substr(0, next.find(':') + 1), token = next.substr(stage.size());
        next.clear();
        omega::yt::Feed page;
        std::string err;
        if (stage == "tv:") {
            std::string access = omega::yt::shared_auth().access_token(err);
            bool ok = !access.empty() &&
                      omega::yt::shared_client().browse("FEtopics_music", token, access, page, err);
            if (!ok) OLOG("music: account rows: %s", err.empty() ? "signed out" : err.c_str());
            // Everything opens in the music player (the account's own mixes, "Mixed for you", unknown to anonymous
            // YouTube Music, play from the signed-in list there).
            std::vector<omega::yt::Shelf> rows;
            for (auto& sh : page.shelves) {
                for (auto& it : sh.items) it.music = true;
                if (sh.title.empty() && !rows.empty()) {   // the TV splits long rows: the rest comes untitled
                    for (auto& it : sh.items) rows.back().items.push_back(std::move(it));
                } else {
                    rows.push_back(std::move(sh));
                }
            }
            page.shelves = std::move(rows);
            next = ok && !page.continuation.empty() ? "tv:" + page.continuation : "new:";
        } else if (stage == "new:") {
            if (!omega::yt::music_new_releases(page, err)) OLOG("music: new releases: %s", err.c_str());
            next = "ytm:";
        } else if (stage == "ytm:") {
            if (!omega::yt::music_home(token, page, err)) {
                if (feed.shelves.empty()) return to_c_json({{"error", err}});
            }
            next = page.continuation.empty() ? "" : "ytm:" + page.continuation;
        }
        feed.shelves = std::move(page.shelves);
    }
    feed.continuation = next;
    return to_c_json(feed_json(feed));
}

char* omega_music_type(const char* video_id) {
    std::string type, error;
    if (!omega::yt::music_video_type(video_id ? video_id : "", type, error)) return to_c_json({{"error", error}});
    const std::string prefix = "MUSIC_VIDEO_TYPE_";
    if (type.rfind(prefix, 0) == 0) type = type.substr(prefix.size());
    return to_c_json({{"type", type}, {"music", type == "ATV" || type == "OMV"}});
}

char* omega_music_queue(const char* video_id, const char* playlist_id) {
    omega::yt::MusicQueue q;
    std::string error;
    if (!omega::yt::music_queue(video_id ? video_id : "", playlist_id ? playlist_id : "", q, error))
        return to_c_json({{"error", error}});
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : q.tracks) tracks.push_back(music_track_json(t));
    return to_c_json({{"track", music_track_json(q.current)},
                      {"tracks", tracks},
                      {"playlistId", q.playlist_id},
                      {"lyricsId", q.lyrics_id}});
}

char* omega_music_lyrics(const char* video_id, const char* lyrics_id, const char* title, const char* artist,
                         const char* album, int duration_s) {
    omega::yt::MusicQueue q;
    q.current.video_id = video_id ? video_id : "";
    q.current.title = title ? title : "";
    q.current.artist = artist ? artist : "";
    q.current.album = album ? album : "";
    q.current.duration_s = duration_s;
    q.lyrics_id = lyrics_id ? lyrics_id : "";
    omega::yt::Lyrics lyrics;
    std::string error;
    if (!omega::yt::fetch_lyrics(q, lyrics, error))
        return to_c_json(error.empty() ? nlohmann::json{{"none", true}} : nlohmann::json{{"error", error}});
    nlohmann::json lines = nlohmann::json::array();
    for (const auto& l : lyrics.lines) lines.push_back({{"t", l.start_ms}, {"text", l.text}});
    return to_c_json({{"synced", lyrics.synced}, {"source", lyrics.source}, {"lines", lines}});
}

char* omega_sb_segments(const char* video_id) {
    std::vector<omega::yt::SkipSegment> segments;
    std::string error;
    if (!omega::yt::sponsor_segments(video_id ? video_id : "", segments, error)) return to_c_json({{"error", error}});
    nlohmann::json list = nlohmann::json::array();
    for (const auto& s : segments) list.push_back({{"category", s.category}, {"start", s.start_s}, {"end", s.end_s}});
    return to_c_json({{"segments", list}});
}

void omega_init(const char* data_dir) {
    std::string dir = data_dir ? data_dir : "";
    if (!dir.empty() && dir.back() != '/') dir += '/';
    if (!dir.empty()) omega::log::init_file(dir + "omega.log");
    OLOG("omegacore %s", kVersion);
    omega::cfg::init(dir + "remote-config.json");
    omega::yt::shared_auth().init(dir + "accounts.json");  // migrates a legacy auth.json
    if (!dir.empty()) omega::yt::shared_decipher().set_cache_dir(dir.substr(0, dir.size() - 1));
}

char* omega_config_refresh(void) {
    std::string error;
    if (!omega::cfg::refresh(error)) return to_c_json({{"error", error}});
    return to_c_json({{"ok", true}});
}

void omega_set_locale(const char* language, const char* region) {
    omega::cfg::set_locale(language ? language : "", region ? region : "");
}

char* omega_update_check(void) { return to_c_json(omega::cfg::check_update(kVersion)); }

namespace {
std::string form_escape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            char hex[4];
            snprintf(hex, sizeof(hex), "%%%02X", c);
            out += hex;
        }
    }
    return out;
}
}  // namespace

int omega_report_available(void) { return omega::cfg::str({"reports", "paste"}).empty() ? 0 : 1; }

// reports.paste: the service's URL (OmegaTube's own Worker, github.com/IIyn/omegatube-logs). reports.field
// empty: the text is the raw body; otherwise a form with the text in that field plus reports.params.
// Either way the service must answer with the paste's https URL.
char* omega_report_upload(const char* text) {
    omega::net::Request req;
    req.method = "POST";
    req.url = omega::cfg::str({"reports", "paste"});
    if (req.url.empty()) return to_c_json({{"error", "no log service configured"}});
    std::string field = omega::cfg::str({"reports", "field"});
    if (field.empty()) {
        req.headers = {{"User-Agent", "OmegaTube"}, {"Content-Type", "text/plain; charset=utf-8"}};
        req.body = text ? text : "";
    } else {
        req.headers = {{"User-Agent", "OmegaTube"}, {"Content-Type", "application/x-www-form-urlencoded"}};
        req.body = field + "=" + form_escape(text ? text : "");
        std::string params = omega::cfg::str({"reports", "params"});
        if (!params.empty()) req.body += "&" + params;
    }
    omega::net::Response res = omega::net::fetch(req);
    if (!res.ok()) {
        OLOG("report upload: HTTP %d %s", res.status, res.error.c_str());
        return to_c_json({{"error", res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error}});
    }
    std::string url = res.body;
    while (!url.empty() && isspace(static_cast<unsigned char>(url.back()))) url.pop_back();
    if (url.rfind("https://", 0) != 0) return to_c_json({{"error", "unexpected answer"}});
    // 206: some services (paste.rs) keep only the beginning of a text over their size limit.
    return to_c_json({{"url", url}, {"partial", res.status == 206}});
}

namespace {
std::string sha256_hex(const std::string& s) {
    unsigned char digest[32];
    mbedtls_sha256(reinterpret_cast<const unsigned char*>(s.data()), s.size(), digest, 0);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (unsigned char b : digest) {
        out += hex[b >> 4];
        out += hex[b & 15];
    }
    return out;
}

// A private IPv4 address (10/8, 172.16/12, 192.168/16): a plugin author's computer on the local network.
bool private_lan_host(const std::string& host) {
    unsigned a, b, c, d;
    char extra;
    if (sscanf(host.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return false;
    return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}
}  // namespace

// Plugins and the plugin index (docs/plugins.md). The shell checks the hash and unpacks the file; nothing here is
// interpreted. Written to a temporary name first so a cut transfer never leaves a partial file at out_path.
// https, or plain http to a local network address (testing a plugin from one's computer; what is installed is the
// same sandboxed data whatever the transport, and official files are checked against their hash).
char* omega_fetch_image(const char* url, const char* out_base) {
    try {
        const std::string base = out_base ? out_base : "";
        omega::net::Request req;
        req.url = url ? url : "";
        omega::net::Url parsed;
        if (base.empty() || !omega::net::Url::parse(req.url, parsed) || !parsed.tls)
            return to_c_json({{"error", "bad arguments (https only)"}});
        omega::net::Response res = omega::net::fetch(req, 2u << 20);
        if (!res.ok()) return to_c_json({{"error", res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error}});
        std::string error;
        if (omega::media::is_webp(res.body)) {
            const std::string path = base + ".bmp";
            if (!omega::media::webp_still_to_bmp(res.body, path, error)) return to_c_json({{"error", error}});
            return to_c_json({{"path", path}});
        }
        const bool png = res.body.compare(0, 4, "\x89PNG") == 0;
        const std::string path = base + (png ? ".png" : ".jpg");
        const std::string part = path + ".part";
        FILE* f = fopen(part.c_str(), "wb");
        if (!f) return to_c_json({{"error", "cannot write the file"}});
        bool written = fwrite(res.body.data(), 1, res.body.size(), f) == res.body.size();
        written = fclose(f) == 0 && written;
        if (!written || rename(part.c_str(), path.c_str()) != 0) {
            remove(part.c_str());
            return to_c_json({{"error", "cannot write the file"}});
        }
        return to_c_json({{"path", path}});
    } catch (const std::exception& e) {
        return to_c_json({{"error", std::string("image: ") + e.what()}});
    }
}

char* omega_download(const char* url, const char* out_path, int max_bytes) {
    try {
        const std::string target = out_path ? out_path : "";
        omega::net::Request req;
        req.url = url ? url : "";
        omega::net::Url parsed;
        if (!omega::net::Url::parse(req.url, parsed) || (!parsed.tls && !private_lan_host(parsed.host)))
            return to_c_json({{"error", "https addresses only (or http on the local network)"}});
        if (target.empty() || max_bytes <= 0) return to_c_json({{"error", "bad arguments"}});
        req.headers = {{"User-Agent", "OmegaTube"}};
        omega::net::Response res = omega::net::fetch(req, static_cast<size_t>(max_bytes));
        if (!res.ok()) return to_c_json({{"error", res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error}});
        const std::string part = target + ".part";
        FILE* f = fopen(part.c_str(), "wb");
        if (!f) return to_c_json({{"error", "cannot write the file"}});
        bool written = fwrite(res.body.data(), 1, res.body.size(), f) == res.body.size();
        written = fclose(f) == 0 && written;
        if (!written || rename(part.c_str(), target.c_str()) != 0) {
            remove(part.c_str());
            return to_c_json({{"error", "cannot write the file"}});
        }
        return to_c_json({{"size", res.body.size()}, {"sha256", sha256_hex(res.body)}});
    } catch (const std::exception& e) {
        return to_c_json({{"error", std::string("download: ") + e.what()}});
    }
}

void omega_auth_init(const char* token_path) { omega::yt::shared_auth().init(token_path ? token_path : ""); }

char* omega_auth_status(void) { return to_c_json({{"signedIn", omega::yt::shared_auth().signed_in()}}); }

char* omega_auth_begin(void) {
    omega::yt::DeviceCode code;
    std::string error;
    if (!omega::yt::shared_auth().begin(code, error)) return to_c_json({{"error", error}});
    g_device_code = code;
    return to_c_json({{"deviceCode", code.device_code},
                      {"userCode", code.user_code},
                      {"verificationUrl", code.verification_url},
                      {"qrUrl", omega::yt::prefilled_verification_url(code.verification_url, code.user_code)},
                      {"interval", code.interval_s},
                      {"expiresIn", code.expires_in_s}});
}

char* omega_auth_poll(const char* device_code) {
    omega::yt::DeviceCode code = g_device_code;
    if (device_code) code.device_code = device_code;
    std::string error;
    static const char* names[] = {"pending", "slow_down", "done", "denied", "expired", "failed"};
    omega::yt::PollResult r = omega::yt::shared_auth().poll(code, error);
    if (r == omega::yt::PollResult::Done) {
        // Cache the new account's profile so the picker can show its name/avatar without another round-trip.
        std::string e;
        std::string token = omega::yt::shared_auth().access_token(e);
        omega::yt::AccountInfo info;
        if (!token.empty() && omega::yt::account_info(token, info, e))
            omega::yt::shared_auth().cache_profile(omega::yt::shared_auth().active_id(), info.name, info.handle, info.photo);
    }
    return to_c_json({{"status", names[static_cast<int>(r)]}, {"error", error}});
}

void omega_auth_sign_out(void) { omega::yt::shared_auth().sign_out(); }

char* omega_auth_account(void) {
    std::string error;
    std::string token = omega::yt::shared_auth().access_token(error);
    if (token.empty()) return to_c_json({{"error", error.empty() ? "signed out" : error}});
    omega::yt::AccountInfo account;
    if (!omega::yt::account_info(token, account, error)) return to_c_json({{"error", error}});
    omega::yt::shared_auth().cache_profile(omega::yt::shared_auth().active_id(), account.name, account.handle, account.photo);
    return to_c_json({{"name", account.name}, {"handle", account.handle}, {"photo", account.photo}});
}

// All signed-in accounts for the picker: {"accounts":[{"id","name","handle","photo","active"}]}.
char* omega_auth_accounts(void) {
    nlohmann::json arr = nlohmann::json::array();
    std::string active = omega::yt::shared_auth().active_id();
    for (const auto& a : omega::yt::shared_auth().accounts())
        arr.push_back({{"id", a.id}, {"name", a.name}, {"handle", a.handle}, {"photo", a.photo}, {"active", a.id == active}});
    return to_c_json({{"accounts", arr}});
}

// Makes the account with this id active. {"ok":true} or {"error"}.
char* omega_auth_switch(const char* id) {
    if (!omega::yt::shared_auth().switch_to(id ? id : "")) return to_c_json({{"error", "no such account"}});
    return to_c_json({{"ok", true}});
}

char* omega_qr_encode(const char* text) {
    try {
        qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(text ? text : "", qrcodegen::QrCode::Ecc::MEDIUM);
        nlohmann::json rows = nlohmann::json::array();
        for (int y = 0; y < qr.getSize(); ++y) {
            std::string row;
            for (int x = 0; x < qr.getSize(); ++x) row += qr.getModule(x, y) ? '1' : '0';
            rows.push_back(row);
        }
        return to_c_json({{"size", qr.getSize()}, {"rows", rows}});
    } catch (const std::exception& e) {
        return to_c_json({{"error", e.what()}});
    }
}

char* omega_yt_suggest(const char* query) {
    std::vector<std::string> list;
    std::string error;
    if (!omega::yt::suggest(query ? query : "", list, error)) return to_c_json({{"error", error}});
    return to_c_json({{"suggestions", list}});
}

void omega_free(void* p) { free(p); }

void omega_player_diagnose(void* window, int width, int height, const char* video_url, const char* audio_url) {
    struct Variant {
        const char* name;
        bool video, audio, display;
        const char* app_type;
    };
    const Variant variants[] = {
        {"av, display, MSE", true, true, true, "MSE"},
        {"video only", true, false, true, "MSE"},
        {"audio only", false, true, true, "MSE"},
        {"av, no display", true, true, false, "MSE"},
        {"av, no app_info", true, true, true, ""},
        {"av, type HTML5", true, true, true, "HTML5"},
        {"av, type native", true, true, true, "native"},
    };
    for (const Variant& v : variants) {
        omega::PlayerConfig cfg;
        cfg.window = window;
        cfg.width = width;
        cfg.height = height;
        cfg.video_url = video_url ? video_url : "";
        cfg.audio_url = audio_url ? audio_url : "";
        cfg.app_id = "org.omegatube.app";
        cfg.app_version = kVersion;
        cfg.app_type = v.app_type;
        cfg.use_video = v.video;
        cfg.use_audio = v.audio;
        cfg.use_display = v.display;
        OLOG("=== diag: %s", v.name);
        int result = 0;
        {
            omega::Player player(cfg);
            if (player.start()) {
                for (int i = 0; i < 80 && (result = player.prepare_result()) == 0; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
            } else {
                OLOG("start failed: %s", player.error().c_str());
            }
        }
        OLOG("=== diag result [%s]: %s", v.name, result == 1 ? "PREPARED" : (result < 0 ? "FAILED" : "TIMEOUT"));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    OLOG("=== diag done");
}
