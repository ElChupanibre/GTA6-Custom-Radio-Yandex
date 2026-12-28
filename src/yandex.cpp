// yandex.cpp  --  music from Yandex Music (see yandex.hpp).
//
// The unofficial Yandex Music API (api.music.yandex.net), as its own clients use it:
//   /account/status                         who the token belongs to
//   /users/<uid>/playlists/list             the user's playlists
//   /users/<uid>/playlists/<kind>           one playlist with its track list
//   /users/<uid>/likes/tracks               the user's "Мне нравится" tracks
//   /tracks?track-ids=<id>,<id>...          full track information (title, artists, duration)
//   /get-file-info                          signed request for a full audio file (free tokens get MP3 320;
//                                           a Plus account may get FLAC)
//   /tracks/<id>/download-info              older way, used when /get-file-info gives nothing
//
// A signed /get-file-info request signs ts + trackId + quality + codecs + transport with
// HMAC-SHA256 using the desktop client's key and sends the desktop client's header. The older
// download-info answer points to an XML document; the file's direct link is made from its fields.
//
// The token is never logged. Nothing in a reply that contains the token is written to the log either.

#include "yandex.hpp"
#include "json_lite.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace fm {

const char kDefaultYandexIni[] =
    "# GTA6 Custom Radio - Yandex Music\n"
    "#\n"
    "# Plays your \"Мне нравится\" (liked tracks) and your playlists on the Custom station. Fill in token=\n"
    "# below, then restart the game. Lines starting with # or ; are ignored.\n"
    "#\n"
    "# token: a Yandex Music OAuth token. To get one, open this address in a browser:\n"
    "#   https://oauth.yandex.ru/authorize?response_type=token&client_id=23cabbbdc6cd418abb4b39c32c41195d\n"
    "#   sign in, allow access, and copy the access_token from the address the page goes to\n"
    "#   (music.yandex.ru/#access_token=...). Keep it to yourself: it gives access to your music.\n"
    "#   tools\\Get-Yandex-Token.cmd in the release ZIP asks for a token through Yandex's device login instead.\n"
    "#\n"
    "# What to add to Custom:\n"
    "#   liked=1    your \"Мне нравится\" tracks (the default)\n"
    "#   playlist=* every playlist of yours, or the name / number of one. For more, add one\n"
    "#              playlist= line for each. Empty for none.\n"
    "#\n"
    "# Songs are downloaded as they come up and kept in cache\\yandex, up to cache_mb MB.\n"
    "token=\n"
    "liked=1\n"
    "playlist=*\n"
    "cache_mb=2048\n";

namespace {

using json::Json;
using json::JsonParser;
using server::lower;
using server::url_encode;
using server::widen;
using OnList = std::function<void(int, std::string, std::vector<YtTrack>, std::string)>;

constexpr const char* kAndroidClient = "YandexMusicAndroid/6.05.0";
constexpr const char* kDesktopClient = "YandexMusicDesktopAppWindows/5.95.0";
constexpr const char* kDesktopKey = "kzqU4XhfCaY6B6JTHODeq5";
constexpr const char* kSignSalt = "XGRlBW9FXlekgbPrRHuSiA";
constexpr int kBatch = 50;
constexpr size_t kMaxSongs = 100000;

LogFn g_log = nullptr;
YandexConfig g_cfg;
std::atomic<bool> g_quit{false};
std::thread g_lister;
std::string g_uid;

struct Info {
    std::string api_id;    // Yandex track id, "123:456" when the album is known
    std::string title;     // for the log
};
std::mutex g_mu;
std::map<std::string, Info> g_info;   // by the cache's id ("yandex-123-456")

#define L(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

std::string trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string hex(const unsigned char* p, size_t n)
{
    std::string out;
    char b[3];
    for (size_t i = 0; i < n; ++i) { snprintf(b, sizeof b, "%02x", p[i]); out += b; }
    return out;
}

std::string md5(const std::string& s)
{
    unsigned char h[16];
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, (PUCHAR)s.data(), (ULONG)s.size(), h, sizeof h) < 0) return {};
    return hex(h, sizeof h);
}

std::string base64(const unsigned char* p, size_t n)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < n; i += 3) {
        const unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0) |
                           (i + 2 < n ? (unsigned)p[i + 2] : 0);
        out += t[(v >> 18) & 63];
        out += t[(v >> 12) & 63];
        out += i + 1 < n ? t[(v >> 6) & 63] : '=';
        out += i + 2 < n ? t[v & 63] : '=';
    }
    return out;
}

std::string hmac_sha256(const std::string& key, const std::string& msg)
{
    BCRYPT_ALG_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return {};
    unsigned char out[32];
    const NTSTATUS st = BCryptHash(h, (PUCHAR)key.data(), (ULONG)key.size(), (PUCHAR)msg.data(), (ULONG)msg.size(), out,
                                   sizeof out);
    BCryptCloseAlgorithmProvider(h, 0);
    return st < 0 ? std::string() : base64(out, sizeof out);
}

std::string base_url()
{
    std::string b = g_cfg.api_base;
    while (!b.empty() && b.back() == '/') b.pop_back();
    return b;
}

unsigned long api_get(const std::string& path, const std::string& query, std::string& body, bool desktop)
{
    body.clear();
    server::Get get;
    get.url = base_url() + path + (query.empty() ? "" : "?" + query);
    get.agent = L"GTA6CustomRadio-Yandex/1.0";
    get.headers = L"Authorization: OAuth " + widen(g_cfg.token) + L"\r\nX-Yandex-Music-Client: " +
                  widen(desktop ? kDesktopClient : kAndroidClient) + L"\r\nAccept-Language: ru\r\n";
    get.receive_ms = 30000;
    get.quit = &g_quit;
    return server::http_get(get, &body);
}

// Downloads something from Yandex: a file into `file`, or text into *body. A direct file link doesn't
// need the token; if Yandex asks for it, one more try carries it.
unsigned long fetch_to_file(const std::string& url, const std::wstring& file)
{
    server::Get get;
    get.url = url;
    get.agent = L"GTA6CustomRadio-Yandex/1.0";
    get.accept = L"*/*";
    get.receive_ms = 120000;
    get.quit = &g_quit;
    get.follow_redirects = true;
    unsigned long st = server::http_get(get, nullptr, file);
    if (st == 401 || st == 403) {
        get.headers = L"Authorization: OAuth " + widen(g_cfg.token) + L"\r\n";
        st = server::http_get(get, nullptr, file);
    }
    return st;
}

unsigned long fetch_text(const std::string& url, std::string& body)
{
    body.clear();
    server::Get get;
    get.url = url;
    get.agent = L"GTA6CustomRadio-Yandex/1.0";
    get.accept = L"*/*";
    get.receive_ms = 30000;
    get.quit = &g_quit;
    get.follow_redirects = true;
    unsigned long st = server::http_get(get, &body);
    if (st == 401 || st == 403) {
        get.headers = L"Authorization: OAuth " + widen(g_cfg.token) + L"\r\n";
        body.clear();
        st = server::http_get(get, &body);
    }
    return st;
}

// A string or a number in the JSON, as text (ids come as numbers in some answers, as text in others).
std::string text(const Json& j, const char* k)
{
    const Json* v = j.get(k);
    if (!v) return {};
    if (v->kind == Json::Str) return v->str;
    if (v->kind == Json::Num) { char b[32]; snprintf(b, sizeof b, "%.0f", v->num); return b; }
    return {};
}

bool parse_json(const std::string& body, Json& root, const Json*& result)
{
    JsonParser ps{body.data(), body.data() + body.size()};
    if (!ps.value(root) || root.kind != Json::Obj) return false;
    result = root.get("result");
    if (!result) result = &root;
    return true;
}

enum class Reply { ok, error, refused, unreachable };
struct Answer {
    Reply reply = Reply::unreachable;
    unsigned long http = 0;
    Json root;
    const Json* result = nullptr;
};

void wait_s(int s)
{
    for (int i = 0; i < s * 10 && !g_quit; ++i) Sleep(100);
}

void call(Answer& a, const std::string& path, const std::string& query = {}, bool desktop = false, int tries = 3)
{
    while (tries-- > 0 && !g_quit) {
        a = Answer{};
        std::string body;
        a.http = api_get(path, query, body, desktop);
        if (g_quit) return;
        if (a.http == 401 || a.http == 403) { a.reply = Reply::refused; return; }
        if (a.http == 200) {
            a.reply = parse_json(body, a.root, a.result) ? Reply::ok : Reply::error;
            return;
        }
        if (a.http >= 400 && a.http < 500 && a.http != 408 && a.http != 429) { a.reply = Reply::error; return; }
        if (tries > 0) wait_s(2);
    }
}

std::string problem(const Answer& a)
{
    if (a.reply == Reply::refused)
        return "Yandex refused the token (HTTP " + std::to_string(a.http) + "): check token= in yandex.ini; it may have expired";
    if (a.http == 200) return "the answer has an unexpected shape";
    if (a.http) return "Yandex answered HTTP " + std::to_string(a.http);
    return "no answer from the Yandex Music API (is the internet connection up?)";
}

bool extract_uid(const Json* r, std::string& uid)
{
    if (!r || r->kind != Json::Obj) return false;
    if (const Json* account = r->get("account"); account && account->kind == Json::Obj) {
        const std::string u = text(*account, "uid");
        if (!u.empty()) { uid = u; return true; }
    }
    const std::string u = text(*r, "uid");
    if (!u.empty()) { uid = u; return true; }
    return false;
}

Reply account_uid(std::string& uid, std::string& why)
{
    Answer a;
    call(a, "/account/status");
    if (a.reply == Reply::refused) { why = problem(a); return a.reply; }
    if (a.reply == Reply::ok && extract_uid(a.result, uid)) return Reply::ok;
    Answer b;
    call(b, "/account");
    if (b.reply == Reply::refused) { why = problem(b); return b.reply; }
    if (b.reply == Reply::ok && extract_uid(b.result, uid)) return Reply::ok;
    why = a.reply == Reply::ok && b.reply == Reply::ok ? "couldn't read your account details" : problem(a.reply == Reply::unreachable ? a : b);
    return a.reply == Reply::unreachable || b.reply == Reply::unreachable ? Reply::unreachable : Reply::error;
}

struct Playlist {
    std::string key;     // "owner:kind"
    std::string owner;
    std::string kind;
    std::string title;
};

Reply playlists_list(std::vector<Playlist>& out, std::string& why)
{
    Answer a;
    call(a, "/users/" + g_uid + "/playlists/list");
    if (a.reply != Reply::ok) { why = problem(a); return a.reply; }
    const Json* r = a.result;
    const Json* arr = nullptr;
    if (r && r->kind == Json::Arr) arr = r;
    else if (r && r->kind == Json::Obj) {
        const Json* ps = r->get("playlists");
        if (ps && ps->kind == Json::Arr) arr = ps;
    }
    if (!arr) { why = "the playlists answer has an unexpected shape"; return Reply::error; }
    for (const Json& p : arr->arr) {
        if (p.kind != Json::Obj) continue;
        const std::string kind = text(p, "kind");
        if (kind.empty()) continue;
        if (kind == "3") continue;   // "Мне нравится" (liked tracks): the liked= source already has it
        std::string owner = g_uid;
        const std::string uid = text(p, "uid");
        if (!uid.empty()) owner = uid;
        if (const Json* o = p.get("owner"); o && o->kind == Json::Obj) {
            const std::string ou = text(*o, "uid");
            if (!ou.empty()) owner = ou;
        }
        out.push_back({owner + ":" + kind, owner, kind, p.s("title")});
    }
    return Reply::ok;
}

// A track reference from a likes / playlist entry: "id" or "id:album".
std::string ref_from_json(const Json& e)
{
    if (e.kind == Json::Str) return e.str;
    if (e.kind == Json::Num) { char b[32]; snprintf(b, sizeof b, "%.0f", e.num); return b; }
    if (e.kind != Json::Obj) return {};
    const Json* nested = e.get("track");
    const Json* src = &e;
    const Json* idv = e.get("id");
    if ((!idv || idv->kind == Json::Null) && nested && nested->kind == Json::Obj) src = nested;
    std::string id = text(*src, "id");
    if (id.empty() && nested && nested->kind == Json::Obj) id = text(*nested, "id");
    if (id.empty()) return {};
    if (id.find(':') != std::string::npos) return id;
    std::string album = text(*src, "album_id");
    if (album.empty()) album = text(*src, "albumId");
    if (album.empty() && nested && nested->kind == Json::Obj) {
        if (const Json* albums = nested->get("albums"); albums && albums->kind == Json::Arr && !albums->arr.empty())
            album = text(albums->arr[0], "id");
    }
    return album.empty() ? id : id + ":" + album;
}

void refs_from_array(const Json* arr, std::vector<std::string>& refs)
{
    if (!arr || arr->kind != Json::Arr) return;
    for (const Json& e : arr->arr) {
        std::string ref = ref_from_json(e);
        if (!ref.empty()) refs.push_back(std::move(ref));
    }
}

Reply liked_refs(std::vector<std::string>& refs, std::string& why)
{
    Answer a;
    call(a, "/users/" + g_uid + "/likes/tracks");
    if (a.reply != Reply::ok) { why = problem(a); return a.reply; }
    const Json* r = a.result;
    const Json* entries = nullptr;
    if (r && r->kind == Json::Arr) entries = r;
    else if (r && r->kind == Json::Obj) {
        const Json* lib = r->get("library");
        const Json* src = lib && lib->kind == Json::Obj ? lib : r;
        entries = src->get("tracks");
    }
    refs_from_array(entries, refs);
    return Reply::ok;
}

Reply playlist_refs(const Playlist& p, std::vector<std::string>& refs, std::string& why)
{
    Answer a;
    call(a, "/users/" + url_encode(p.owner) + "/playlists/" + url_encode(p.kind));
    bool legacy = false;
    if (a.reply == Reply::refused || a.reply == Reply::unreachable) { why = problem(a); return a.reply; }
    if (a.reply == Reply::ok && a.result && a.result->kind == Json::Obj) {
        if (const Json* tracks = a.result->get("tracks"); tracks && tracks->kind == Json::Arr)
            refs_from_array(tracks, refs);
        else legacy = true;
    } else legacy = true;
    if (!legacy) return Reply::ok;
    refs.clear();
    Answer b;
    call(b, "/playlists/" + url_encode(p.key) + "/with-tracks", {}, false, 2);
    if (b.reply == Reply::refused || b.reply == Reply::unreachable) { why = problem(b); return b.reply; }
    if (b.reply == Reply::ok && b.result && b.result->kind == Json::Obj)
        if (const Json* tracks = b.result->get("tracks"); tracks && tracks->kind == Json::Arr)
            refs_from_array(tracks, refs);
    if (b.reply != Reply::ok) why = problem(b);
    return b.reply == Reply::ok ? Reply::ok : Reply::error;
}

struct Track {
    std::string id;
    std::string title;
    std::string artist;
    double duration = 0;
};

bool track_from_json(const Json& t, Track& out)
{
    if (t.kind != Json::Obj) return false;
    if (const Json* av = t.get("available"); av && av->kind == Json::Bool && av->num == 0) return false;
    std::string id = text(t, "id");
    if (id.empty()) return false;
    if (id.find(':') == std::string::npos) {
        std::string album;
        if (const Json* albums = t.get("albums"); albums && albums->kind == Json::Arr && !albums->arr.empty())
            album = text(albums->arr[0], "id");
        if (!album.empty()) id += ":" + album;
    }
    std::string title = t.s("title");
    if (title.empty()) title = "(unnamed)";
    std::string artist;
    if (const Json* artists = t.get("artists"); artists && artists->kind == Json::Arr)
        for (const Json& a : artists->arr) {
            if (a.kind != Json::Obj) continue;
            const std::string n = a.s("name");
            if (n.empty()) continue;
            if (!artist.empty()) artist += ", ";
            artist += n;
        }
    double duration = 0;
    if (const Json* dm = t.get("durationMs"); dm && dm->kind == Json::Num) duration = dm->num / 1000.0;
    out = {id, title, artist, duration};
    return true;
}

Reply tracks_batch(const std::vector<std::string>& ids, std::map<std::string, Track>& found, std::string& why)
{
    std::string list;
    for (const std::string& id : ids) list += (list.empty() ? "" : ",") + id;
    Answer a;
    call(a, "/tracks", "track-ids=" + url_encode(list));
    if (a.reply != Reply::ok) { why = problem(a); return a.reply; }
    const Json* r = a.result;
    if (!r || r->kind != Json::Arr) return Reply::ok;   // nothing found (a removed track)
    for (const Json& e : r->arr) {
        Track t;
        if (!track_from_json(e, t)) continue;
        found[t.id] = t;
        if (const size_t c = t.id.find(':'); c != std::string::npos) found[t.id.substr(0, c)] = t;
    }
    return Reply::ok;
}

// Full information for the referenced tracks, in the order they were given (duplicates kept here; the
// caller drops them). Yandex omits tracks that are gone, so the result can be shorter than `refs`.
Reply resolve_refs(const std::vector<std::string>& refs, std::vector<Track>& out, std::string& why)
{
    out.clear();
    std::vector<std::string> unique;
    std::set<std::string> seen;
    for (const std::string& r : refs) {
        if (r.empty() || !seen.insert(r).second) continue;
        unique.push_back(r);
        if (unique.size() >= kMaxSongs) break;
    }
    std::map<std::string, Track> found;
    for (size_t at = 0; at < unique.size(); at += (size_t)kBatch) {
        std::vector<std::string> batch(unique.begin() + at, unique.begin() + std::min(unique.size(), at + kBatch));
        std::string batch_why;
        Reply r = tracks_batch(batch, found, batch_why);
        if (r == Reply::refused || r == Reply::unreachable) { why = batch_why; return r; }
        if (r != Reply::ok) {
            // One bad id can make the whole batch fail: ask for them one by one so the rest still play.
            for (const std::string& id : batch) {
                std::string one_why;
                const Reply one = tracks_batch({id}, found, one_why);
                if (one == Reply::refused || one == Reply::unreachable) { why = one_why; return one; }
            }
        }
    }
    for (const std::string& ref : unique) {
        auto it = found.find(ref);
        if (it == found.end()) {
            const size_t c = ref.find(':');
            if (c != std::string::npos) it = found.find(ref.substr(0, c));
        }
        if (it != found.end()) out.push_back(it->second);
    }
    return Reply::ok;
}

std::string cache_id(const std::string& api_id)
{
    std::string out = "yandex-";
    for (const char c : api_id) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        out += plain ? c : (c == ':' ? '-' : '_');
    }
    return out;
}

std::vector<YtTrack> tracks_to_yt(const std::vector<Track>& tracks)
{
    std::vector<YtTrack> out;
    std::set<std::string> seen;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const Track& t : tracks) {
        if (out.size() >= kMaxSongs || !seen.insert(t.id).second) continue;
        YtTrack y;
        y.id = cache_id(t.id);
        y.title = t.title;
        y.artist = t.artist;
        y.duration = t.duration;
        g_info[y.id] = Info{t.id, t.artist.empty() ? t.title : t.artist + " - " + t.title};
        out.push_back(std::move(y));
    }
    return out;
}

// ---- what the downloaded file is -------------------------------------------------------------------
std::string codec_ext(const std::string& codec)
{
    const std::string c = lower(codec);
    if (c == "mp3") return ".mp3";
    if (c == "flac") return ".flac";
    if (c == "aac") return ".aac";
    if (c == "aac-mp4" || c == "he-aac-mp4" || c == "m4a" || c == "mp4") return ".m4a";
    if (c == "wav") return ".wav";
    if (c == "ogg" || c == "vorbis") return ".ogg";
    return {};
}

std::string audio_type(const std::string& h)
{
    const auto at = [&](size_t i, const char* s) { return h.compare(i, strlen(s), s) == 0; };
    if (h.size() < 12) return {};
    if (at(0, "fLaC")) return ".flac";
    if (at(0, "ID3")) return ".mp3";
    if (at(0, "RIFF") && at(8, "WAVE")) return ".wav";
    if (at(0, "OggS")) return h.substr(0, 64).find("\x01vorbis") != std::string::npos ? ".ogg" : "";
    if (at(4, "ftyp")) return ".m4a";
    if (at(0, "\x30\x26\xB2\x75")) return ".wma";
    const unsigned char a = (unsigned char)h[0], b = (unsigned char)h[1];
    if (a == 0xFF && (b & 0xF6) == 0xF0) return ".aac";
    if (a == 0xFF && (b & 0xE0) == 0xE0 && (b & 0x06)) return ".mp3";
    return {};
}

std::string head_of(const std::wstring& file)
{
    std::string s(4096, '\0');
    FILE* f = _wfopen(file.c_str(), L"rb");
    s.resize(f ? fread(s.data(), 1, s.size(), f) : 0);
    if (f) fclose(f);
    return s;
}

// A file downloaded from Yandex: its extension, or "" if it isn't playable (an error page, for one).
std::string save_audio(const std::string& url, const std::wstring& file, const std::string& codec,
                       const std::string& title, ULONGLONG t0)
{
    const unsigned long st = fetch_to_file(url, file);
    if (g_quit) return {};
    if (st != 200) {
        L("yandex: couldn't download %s (HTTP %lu)", title.c_str(), st);
        return {};
    }
    const std::string head = head_of(file);
    std::string ext = audio_type(head);
    if (head.compare(0, 3, "ID3") == 0) {
        const std::string ce = codec_ext(codec);
        if (!ce.empty()) ext = ce;
    }
    if (ext.empty() && !head.empty()) {
        const bool text_like = head[0] == '<' || head[0] == '{' || head[0] == '[';
        const std::string ce = codec_ext(codec);
        if (!text_like && !ce.empty()) ext = ce;   // MP3 frames and some containers are not recognised by eye
    }
    if (ext.empty()) {
        DeleteFileW(file.c_str());
        L("yandex: Yandex sent %s in a format the mod can't play", title.c_str());
        return {};
    }
    L("yandex: got %s (%s, %.1f s)", title.c_str(), ext.c_str() + 1, (GetTickCount64() - t0) / 1000.0);
    return ext;
}

std::string xml_field(const std::string& xml, const char* name)
{
    const std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
    const size_t a = xml.find(open);
    if (a == std::string::npos) return {};
    const size_t b = xml.find(close, a + open.size());
    if (b == std::string::npos) return {};
    return trim(xml.substr(a + open.size(), b - a - open.size()));
}

std::string legacy_link(const std::string& track_id, const std::string& host, const std::string& path,
                        const std::string& ts, const std::string& s, bool salted)
{
    if (host.empty() || path.empty() || ts.empty() || s.empty()) return {};
    std::string p = path;
    if (p[0] != '/') p = "/" + p;
    std::string sig = s;
    if (salted) sig = md5(std::string(kSignSalt) + p.substr(1) + s);
    if (sig.empty()) return {};
    return "https://" + host + "/get-mp3/" + sig + "/" + ts + p + "?trackId=" + url_encode(track_id);
}

std::string direct_link_from_xml(const std::string& track_id, const std::string& xml, bool salted)
{
    return legacy_link(track_id, xml_field(xml, "host"), xml_field(xml, "path"), xml_field(xml, "ts"),
                       xml_field(xml, "s"), salted);
}

// The older download-info route: a list of variants; download the first one that is a full track we
// can play. Preview-only variants (a limited account) are skipped and reported.
std::string fetch_legacy(const Info& info, const std::wstring& file, ULONGLONG t0)
{
    std::string body;
    unsigned long st = 0;
    for (int tries = 0; tries < 3 && !g_quit; ++tries) {
        st = api_get("/tracks/" + url_encode(info.api_id) + "/download-info", {}, body, false);
        if (g_quit) return {};
        if (st == 200) break;
        if (st == 403 || st == 429 || (st >= 500 && st < 600)) { Sleep(1000); continue; }
        break;
    }
    if (st != 200) {
        L("yandex: couldn't get download options for %s (HTTP %lu)", info.title.c_str(), st);
        return {};
    }
    Json root;
    const Json* res = nullptr;
    if (!parse_json(body, root, res)) {
        L("yandex: the download options for %s aren't readable", info.title.c_str());
        return {};
    }
    struct Variant { std::string codec, direct, info_url; int bitrate = -1; bool preview = false, encrypted = false; };
    std::vector<Variant> variants;
    auto add = [&](const Json& e) {
        if (e.kind != Json::Obj) return;
        Variant v;
        v.codec = lower(e.s("codec"));
        if (const Json* b = e.get("bitrate"); b && b->kind == Json::Num) v.bitrate = (int)b->num;
        if (v.bitrate < 0) if (const Json* b = e.get("bitrateInKbps"); b && b->kind == Json::Num) v.bitrate = (int)b->num;
        if (v.bitrate < 0) if (const Json* b = e.get("bitRate"); b && b->kind == Json::Num) v.bitrate = (int)b->num;
        v.direct = e.s("directLink");
        v.info_url = e.s("downloadInfoUrl");
        if (v.info_url.empty()) v.info_url = e.s("download_info_url");
        if (const Json* pv = e.get("preview"); pv && pv->kind == Json::Bool) v.preview = pv->num != 0;
        v.encrypted = e.get("key") || e.get("encryption");
        variants.push_back(std::move(v));
    };
    const Json* r = res;
    if (r && r->kind == Json::Arr) for (const Json& e : r->arr) add(e);
    else if (r && r->kind == Json::Obj) {
        if (const Json* items = r->get("items"); items && items->kind == Json::Arr) for (const Json& e : items->arr) add(e);
        else add(*r);
    }
    // A limited account gets one entry with no bitrate and no direct link: that's a 30-second preview.
    if (variants.size() == 1 && variants[0].direct.empty() && !variants[0].info_url.empty() && variants[0].bitrate <= 0)
        variants[0].preview = true;
    bool any_preview = false, any_playable = false;
    std::vector<Variant> candidates;
    for (const Variant& v : variants) {
        if (v.preview) { any_preview = true; continue; }
        if (v.encrypted) continue;   // encrypted variants would need AES-CTR decryption
        any_playable = true;
        if (v.direct.empty() && v.info_url.empty()) continue;
        candidates.push_back(v);
    }
    auto rank = [](const std::string& c) {
        if (c == "mp3") return 0;
        if (c == "aac") return 1;
        if (c == "aac-mp4" || c == "he-aac-mp4") return 2;
        if (c == "flac") return 3;
        return 4;
    };
    std::sort(candidates.begin(), candidates.end(), [&](const Variant& a, const Variant& b) {
        return rank(a.codec) != rank(b.codec) ? rank(a.codec) < rank(b.codec) : a.bitrate > b.bitrate;
    });
    for (const Variant& v : candidates) {
        if (g_quit) return {};
        if (!v.direct.empty()) {
            const std::string ext = save_audio(v.direct, file, v.codec, info.title, t0);
            if (!ext.empty()) return ext;
            continue;
        }
        std::string xml;
        if (fetch_text(v.info_url, xml) != 200) {
            L("yandex: couldn't read the file link for %s", info.title.c_str());
            continue;
        }
        // The documented link is signed with MD5(SIGN_SALT + path[1:] + s); some answers already carry
        // the final signature in <s>, so if the first link doesn't work, try that form too.
        for (const bool salted : {true, false}) {
            const std::string link = direct_link_from_xml(info.api_id, xml, salted);
            if (link.empty()) continue;
            const std::string ext = save_audio(link, file, v.codec, info.title, t0);
            if (!ext.empty()) return ext;
        }
    }
    if (any_preview && !any_playable)
        L("yandex: %s is only a preview: Yandex Music Plus may be needed for this track", info.title.c_str());
    return {};
}

// Downloads a song for the cache (see SongCache::Fetch).
std::string fetch(const std::string& id, const std::wstring& file)
{
    Info info;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        const auto it = g_info.find(id);
        if (it == g_info.end()) return {};
        info = it->second;
    }
    const ULONGLONG t0 = GetTickCount64();
    // 1. Signed /get-file-info: the full track even on a free token (MP3 320); a Plus account may
    //    answer with FLAC. Ask for lossless/flac+mp3: asking for MP3 alone can give a 30-second preview.
    for (int attempt = 0; attempt < 5 && !g_quit; ++attempt) {
        const long long ts = (long long)time(nullptr);
        const std::vector<std::string> codecs = {"flac", "mp3"};
        const std::string sign = yandex_file_sign(info.api_id, "lossless", codecs, "raw", ts);
        const std::string q = "ts=" + std::to_string(ts) + "&trackId=" + url_encode(info.api_id) +
                              "&quality=lossless&codecs=" + url_encode("flac,mp3") + "&transports=raw&sign=" +
                              url_encode(sign);
        std::string body;
        const unsigned long st = api_get("/get-file-info", q, body, true);
        if (g_quit) return {};
        if (st == 403) { Sleep(400 * (attempt + 1)); continue; }   // Yandex sometimes refuses a fresh signature
        if (st != 200) break;
        Json root;
        const Json* res = nullptr;
        if (!parse_json(body, root, res) || !res || res->kind != Json::Obj) break;
        const Json* di = res->get("downloadInfo");
        if (!di || di->kind != Json::Obj) di = res;
        if (text(*di, "quality") == "preview") { Sleep(400 * (attempt + 1)); continue; }
        std::string url = text(*di, "url");
        if (url.empty())
            if (const Json* urls = di->get("urls"); urls && urls->kind == Json::Arr && !urls->arr.empty() &&
                                                   urls->arr[0].kind == Json::Str)
                url = urls->arr[0].str;
        const std::string codec = text(*di, "codec");
        if (url.empty()) break;
        const std::string ext = save_audio(url, file, codec, info.title, t0);
        if (!ext.empty()) return ext;
    }
    if (g_quit) return {};
    // 2. The older /tracks/<id>/download-info route.
    return fetch_legacy(info, file, t0);
}

// ---- the lists -------------------------------------------------------------------------------------
bool playlist_matches(const Playlist& p, const std::string& want)
{
    const std::string w = lower(want);
    return lower(p.title) == w || lower(p.kind) == w || lower(p.key) == w;
}

void lister(std::vector<YandexSource> wanted, OnList on_list)
{
    std::string uid, why;
    for (;;) {
        if (g_quit) return;
        uid.clear();
        why.clear();
        const Reply r = account_uid(uid, why);
        if (g_quit) return;
        if (r == Reply::ok) break;
        if (r == Reply::refused) {
            L("yandex: %s; off until the game restarts", why.c_str());
            for (size_t i = 0; i < wanted.size(); ++i)
                if (wanted[i].kind != YandexSource::all_playlists)
                    on_list((int)i, wanted[i].name, {}, wanted[i].key);
            return;
        }
        L("yandex: %s; trying again every %d s", why.empty() ? "couldn't read your Yandex Music account" : why.c_str(),
          g_cfg.retry_s);
        wait_s(g_cfg.retry_s);
    }
    g_uid = uid;
    L("yandex: connected to Yandex Music (account %s)", uid.c_str());

    bool need_lists = false;
    for (const YandexSource& w : wanted)
        if (w.kind != YandexSource::liked) need_lists = true;
    std::vector<Playlist> lists;
    if (need_lists) {
        for (;;) {
            if (g_quit) return;
            lists.clear();
            why.clear();
            const Reply r = playlists_list(lists, why);
            if (g_quit) return;
            if (r == Reply::ok) { L("yandex: %zu playlist(s)", lists.size()); break; }
            if (r == Reply::refused) {
                L("yandex: %s; off until the game restarts", why.c_str());
                for (size_t i = 0; i < wanted.size(); ++i)
                    if (wanted[i].kind != YandexSource::all_playlists)
                        on_list((int)i, wanted[i].name, {}, wanted[i].key);
                return;
            }
            L("yandex: %s; trying again every %d s", why.empty() ? "couldn't read your playlists" : why.c_str(),
              g_cfg.retry_s);
            wait_s(g_cfg.retry_s);
        }
    }

    std::vector<std::string> named;   // explicit playlist= entries: "*" leaves them out
    for (const YandexSource& w : wanted)
        if (w.kind == YandexSource::playlist) named.push_back(w.name);
    const auto is_named = [&](const Playlist& p) {
        for (const std::string& n : named)
            if (playlist_matches(p, n)) return true;
        return false;
    };

    std::vector<int> todo(wanted.size());
    for (size_t i = 0; i < wanted.size(); ++i) todo[i] = (int)i;
    std::set<std::string> added;   // playlists added through "*"

    while (!todo.empty() && !g_quit) {
        std::vector<int> later;
        for (const int i : todo) {
            if (g_quit) return;
            const YandexSource& w = wanted[i];
            if (w.kind == YandexSource::liked) {
                std::vector<std::string> refs;
                why.clear();
                Reply r = liked_refs(refs, why);
                if (r == Reply::refused) {
                    L("yandex: %s; off until the game restarts", why.c_str());
                    return;
                }
                if (r == Reply::unreachable) { later.push_back(i); continue; }
                if (r != Reply::ok) {
                    L("yandex: couldn't read your liked tracks: %s", why.c_str());
                    on_list(i, w.name, {}, w.key);
                    continue;
                }
                std::vector<Track> tracks;
                r = resolve_refs(refs, tracks, why);
                if (r == Reply::refused) { L("yandex: %s; off until the game restarts", why.c_str()); return; }
                if (r == Reply::unreachable) { later.push_back(i); continue; }
                std::vector<YtTrack> songs = tracks_to_yt(tracks);
                L("yandex: '%s': %zu song(s)", w.name.c_str(), songs.size());
                on_list(i, w.name, std::move(songs), "liked");
                continue;
            }
            if (w.kind == YandexSource::playlist) {
                const auto it = std::find_if(lists.begin(), lists.end(), [&](const Playlist& p) { return playlist_matches(p, w.name); });
                if (it == lists.end()) {
                    L("yandex: there's no playlist named '%s' in your account", w.name.c_str());
                    on_list(i, w.name, {}, {});
                    continue;
                }
                std::vector<std::string> refs;
                why.clear();
                Reply r = playlist_refs(*it, refs, why);
                if (r == Reply::refused) { L("yandex: %s; off until the game restarts", why.c_str()); return; }
                if (r == Reply::unreachable) { later.push_back(i); continue; }
                if (r != Reply::ok) {
                    L("yandex: couldn't read the playlist '%s': %s", w.name.c_str(), why.c_str());
                    on_list(i, w.name, {}, it->key);
                    continue;
                }
                std::vector<Track> tracks;
                r = resolve_refs(refs, tracks, why);
                if (r == Reply::refused) { L("yandex: %s; off until the game restarts", why.c_str()); return; }
                if (r == Reply::unreachable) { later.push_back(i); continue; }
                std::vector<YtTrack> songs = tracks_to_yt(tracks);
                const std::string title = it->title.empty() ? w.name : it->title;
                L("yandex: playlist '%s': %zu song(s)", title.c_str(), songs.size());
                on_list(i, title, std::move(songs), it->key);
                continue;
            }
            bool retry = false;   // for "*": retry a playlist that didn't answer
            for (const Playlist& p : lists) {
                if (g_quit) return;
                if (added.count(p.key) || is_named(p)) continue;
                std::vector<std::string> refs;
                why.clear();
                Reply r = playlist_refs(p, refs, why);
                if (r == Reply::refused) { L("yandex: %s; off until the game restarts", why.c_str()); return; }
                if (r == Reply::unreachable) { retry = true; continue; }
                if (r != Reply::ok) {
                    L("yandex: couldn't read the playlist '%s': %s", p.title.c_str(), why.c_str());
                    continue;
                }
                std::vector<Track> tracks;
                r = resolve_refs(refs, tracks, why);
                if (r == Reply::refused) { L("yandex: %s; off until the game restarts", why.c_str()); return; }
                if (r == Reply::unreachable) { retry = true; continue; }
                added.insert(p.key);
                std::vector<YtTrack> songs = tracks_to_yt(tracks);
                if (songs.empty()) continue;
                L("yandex: playlist '%s': %zu song(s)", p.title.c_str(), songs.size());
                on_list(-1, p.title, std::move(songs), p.key);
            }
            if (retry) later.push_back(i);
        }
        todo.swap(later);
        if (!todo.empty() && !g_quit) wait_s(g_cfg.retry_s);
    }
}

} // namespace

std::string yandex_file_sign(const std::string& track_id, const std::string& quality,
                             const std::vector<std::string>& codecs, const std::string& transport, long long ts)
{
    std::string msg = std::to_string(ts) + track_id + quality;
    for (const std::string& c : codecs) msg += c;
    msg += transport;
    std::string sig = hmac_sha256(kDesktopKey, msg);
    if (!sig.empty() && sig.back() == '=') sig.pop_back();
    return sig;
}

std::string yandex_direct_link(const std::string& track_id, const std::string& xml)
{
    return direct_link_from_xml(track_id, xml, true);
}

std::string yandex_audio_type(const std::string& head) { return audio_type(head); }

YandexConfig yandex_parse(const std::string& ini)
{
    YandexConfig c;
    bool own_playlists = false;
    for (size_t pos = 0; pos < ini.size();) {
        const size_t e = std::min(ini.find('\n', pos), ini.size());
        const std::string raw = ini.substr(pos, e - pos);
        pos = e + 1;
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = lower(trim(line.substr(0, eq)));
        std::string val = trim(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') val = val.substr(1, val.size() - 2);
        if (key == "token") c.token = val;
        else if (key == "api_base") c.api_base = val.empty() ? "https://api.music.yandex.net" : val;
        else if (key == "liked") c.liked = atoi(val.c_str()) != 0;
        else if (key == "cache_mb") c.cache_mb = atoi(val.c_str());
        else if (key == "retry_s") c.retry_s = atoi(val.c_str()) > 0 ? atoi(val.c_str()) : 30;
        else if (key == "playlist") {
            if (!own_playlists) c.playlists.clear();
            own_playlists = true;
            if (!val.empty() && std::find(c.playlists.begin(), c.playlists.end(), val) == c.playlists.end())
                c.playlists.push_back(val);
        }
    }
    return c;
}

std::vector<YandexSource> yandex_sources(const YandexConfig& cfg)
{
    std::vector<YandexSource> out;
    if (cfg.liked) out.push_back({YandexSource::liked, "Мне нравится", "liked"});
    for (const std::string& p : cfg.playlists)
        out.push_back({p == "*" ? YandexSource::all_playlists : YandexSource::playlist, p, {}});
    return out;
}

void yandex_start(LogFn log, const YandexConfig& cfg, std::vector<YandexSource> wanted, OnList on_list)
{
    g_log = log;
    g_cfg = cfg;
    g_quit = false;
    g_uid.clear();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_info.clear();
    }
    CreateDirectoryW((cfg.dir + L"\\cache").c_str(), nullptr);
    L("yandex: %zu source(s) asked for in yandex.ini (api %s)", wanted.size(), base_url().c_str());
    yandex_songs().start(log, cfg.dir + L"\\cache\\yandex", cfg.cache_mb, fetch);
    g_lister = std::thread([wanted = std::move(wanted), on_list = std::move(on_list)] {
        // An exception on this thread would end the game.
        try { lister(std::move(wanted), std::move(on_list)); } catch (...) { L("yandex: couldn't read your music (out of memory?)"); }
    });
}

void yandex_stop()
{
    g_quit = true;
    if (g_lister.joinable()) g_lister.join();
    yandex_songs().stop();
}

SongCache& yandex_songs()
{
    static SongCache songs("yandex-");
    return songs;
}

} // namespace fm
