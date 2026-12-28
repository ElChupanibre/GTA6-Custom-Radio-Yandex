// yandex.hpp  --  music from Yandex Music on the Custom station (no game code here).
//
// Your "Мне нравится" (liked tracks) and your Yandex Music playlists become music sources on Custom.
// Their songs are downloaded as they come up into cache\yandex and play like local files: same
// decoders, same loudness evening-out, same sound through the game.
//
// Authentication is a Yandex OAuth token (yandex.ini, token=). The mod talks to Yandex Music's
// unofficial API (api.music.yandex.net); the token is never written to the log and is only sent
// to Yandex's API hosts.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "server_music.hpp"

namespace fm {

struct YandexConfig {
    std::wstring dir;       // plugins\gta6-custom-radio (songs are kept in cache\yandex)
    std::string token;      // OAuth token (never written to the log)
    std::string api_base = "https://api.music.yandex.net";   // for tests; normally not in yandex.ini
    bool liked = true;      // your "Мне нравится" as a source
    std::vector<std::string> playlists = {"*"};   // by name / kind / "owner:kind"; "*" = every playlist
    int cache_mb = 2048;    // song cache size limit
    int retry_s = 30;       // between tries when Yandex doesn't answer (not in yandex.ini)
    bool on() const { return !token.empty(); }
};

extern const char kDefaultYandexIni[];
YandexConfig yandex_parse(const std::string& ini);   // the text of yandex.ini

struct YandexSource {
    enum Kind { liked, playlist, all_playlists } kind;
    std::string name;       // shown on Custom
    std::string key;        // "liked", or a permanent playlist key ("owner:kind") once read
};
std::vector<YandexSource> yandex_sources(const YandexConfig& cfg);

// on_list(index, name, tracks, key) runs on Yandex's thread: index = the entry of `wanted` it answers,
// or -1 for a playlist found through "*" (a new source to add); key = what stays the same when a
// playlist is renamed. An empty list = there's nothing to play, or Yandex refused the token.
void yandex_start(LogFn log, const YandexConfig& cfg, std::vector<YandexSource> wanted,
                  std::function<void(int, std::string, std::vector<YtTrack>, std::string)> on_list);
void yandex_stop();

// Yandex songs share YouTube's track list type; their ids start with "yandex-".
SongCache& yandex_songs();

// ---- pieces shared with the tests (no network) ------------------------------------------------------

// Signature for the signed /get-file-info request:
//   base64(HMAC-SHA256(DESKTOP_SIGN_KEY, ts + track_id + quality + codecs + transport))[:-1]
// track_id is sent exactly as passed to /get-file-info ("id" or "id:album").
std::string yandex_file_sign(const std::string& track_id, const std::string& quality,
                             const std::vector<std::string>& codecs, const std::string& transport,
                             long long ts);

// The direct file link from the XML a legacy download-info entry points to:
//   https://{host}/get-mp3/{md5(SIGN_SALT + path[1:] + s)}/{ts}{path}?trackId={track_id}
std::string yandex_direct_link(const std::string& track_id, const std::string& xml);

// What a downloaded file really is, by its first bytes: an extension the mod's decoders play, or "".
std::string yandex_audio_type(const std::string& head);

} // namespace fm
