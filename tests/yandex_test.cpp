// Tests the Yandex Music client against a small HTTP server in this process.
// Only 127.0.0.1 is used. The answers follow the unofficial API's shapes.
#include "../src/yandex.hpp"

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "  FAIL line " << __LINE__ << ": " #expr "\n"; ++failures; } } while (0)

std::mutex log_mu;
std::string log_text;
void log_line(const char* fmt, ...)
{
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(log_mu);
    log_text += std::string(b) + "\n";
}
std::string logged() { std::lock_guard<std::mutex> lk(log_mu); return log_text; }
bool in_log(const std::string& s) { return logged().find(s) != std::string::npos; }

struct Request {
    std::string path;
    std::string raw;
    std::map<std::string, std::string> args;
    std::string operator[](const char* k) const
    {
        const auto it = args.find(k);
        return it == args.end() ? std::string() : it->second;
    }
    bool header_has(const std::string& s) const { return raw.find(s) != std::string::npos; }
};
struct Response {
    std::string body;
    int status = 200;
    std::string location;   // for a 302
};

std::string unescape(const std::string& s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) { out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
        else if (s[i] == '+') out += ' ';
        else out += s[i];
    }
    return out;
}

class Server {
public:
    std::function<Response(const Request&)> answer;
    explicit Server(std::function<Response(const Request&)> a) : answer(std::move(a))
    {
        listen_ = socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        if (bind(listen_, (sockaddr*)&sa, sizeof sa) || listen(listen_, 16)) { std::cerr << "no test port\n"; exit(2); }
        int n = sizeof sa;
        getsockname(listen_, (sockaddr*)&sa, &n);
        port = ntohs(sa.sin_port);
        thread_ = std::thread([this] { run(); });
    }
    ~Server() { closesocket(listen_); if (thread_.joinable()) thread_.join(); }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port); }
    std::vector<Request> seen() { std::lock_guard<std::mutex> lk(mu_); return seen_; }
    int port = 0;

private:
    void run()
    {
        for (;;) {
            const SOCKET s = accept(listen_, nullptr, nullptr);
            if (s == INVALID_SOCKET) return;
            Request r;
            char b[4096];
            while (r.raw.find("\r\n\r\n") == std::string::npos) {
                const int n = recv(s, b, sizeof b, 0);
                if (n <= 0) break;
                r.raw.append(b, n);
            }
            const size_t sp = r.raw.find(' '), sp2 = sp == std::string::npos ? sp : r.raw.find(' ', sp + 1);
            if (sp == std::string::npos || sp2 == std::string::npos) { closesocket(s); continue; }
            const std::string target = r.raw.substr(sp + 1, sp2 - sp - 1);
            const size_t q = target.find('?');
            r.path = target.substr(0, q);
            for (size_t i = q; i != std::string::npos;) {
                const size_t e = target.find('&', i + 1);
                const std::string a = target.substr(i + 1, e == std::string::npos ? e : e - i - 1);
                const size_t eq = a.find('=');
                r.args[a.substr(0, eq)] = eq == std::string::npos ? std::string() : unescape(a.substr(eq + 1));
                i = e;
            }
            const Response res = answer(r);
            { std::lock_guard<std::mutex> lk(mu_); seen_.push_back(r); }
            const std::string out = "HTTP/1.1 " + std::to_string(res.status) + " OK\r\nConnection: close\r\nContent-Type: application/json\r\n" +
                                    (res.location.empty() ? std::string() : "Location: " + res.location + "\r\n") +
                                    "Content-Length: " + std::to_string(res.body.size()) + "\r\n\r\n" + res.body;
            send(s, out.data(), (int)out.size(), 0);
            shutdown(s, SD_SEND);
            closesocket(s);
        }
    }
    SOCKET listen_;
    std::thread thread_;
    std::mutex mu_;
    std::vector<Request> seen_;
};

// The sources as plugin.cpp gets them.
struct Lists {
    struct One { int index; std::string name, key; std::vector<fm::YtTrack> tracks; };
    std::mutex mu;
    std::vector<One> got;
    auto sink()
    {
        return [this](int i, std::string n, std::vector<fm::YtTrack> t, std::string k) {
            std::lock_guard<std::mutex> lk(mu);
            got.push_back({i, std::move(n), std::move(k), std::move(t)});
        };
    }
    size_t size() { std::lock_guard<std::mutex> lk(mu); return got.size(); }
    std::vector<One> snapshot() { std::lock_guard<std::mutex> lk(mu); return got; }
};
template <typename F> bool until(F f, int ms = 20000)
{
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)ms) { if (f()) return true; Sleep(10); }
    return f();
}

std::string mp3() { return std::string("\xFF\xFB\x90\x00", 4) + std::string(400, 'm'); }

void pure_tests()
{
    auto def = fm::yandex_parse(fm::kDefaultYandexIni);
    CHECK(def.token.empty() && def.liked && def.playlists.size() == 1 && def.playlists[0] == "*" && def.cache_mb == 2048);
    CHECK(fm::yandex_sources(def).size() == 2);
    CHECK(fm::yandex_sources(def)[0].kind == fm::YandexSource::liked);

    const auto c = fm::yandex_parse("; comment\r\nTOKEN = \"abc\"\r\nliked=0\r\nplaylist=Дорога\r\nplaylist=2:7\r\n"
                                    "playlist=\r\ncache_mb=512\r\n");
    CHECK(c.token == "abc");
    CHECK(!c.liked);
    CHECK(c.playlists.size() == 2 && c.playlists[0] == "Дорога" && c.playlists[1] == "2:7");
    CHECK(c.cache_mb == 512);
    const auto src = fm::yandex_sources(c);
    CHECK(src.size() == 2 && src[0].kind == fm::YandexSource::playlist && src[0].name == "Дорога");

    const std::vector<std::string> codecs = {"flac", "mp3"};
    CHECK(fm::yandex_file_sign("123:456", "lossless", codecs, "raw", 1700000000) ==
          "cY1pNUcmxj6NqqqpkG8sTTFr7cQmfZqPeT2wcuVw0LA");
    const std::string xml = "<download-info><host>strm.example</host><path>/get-mp3/x.mp3</path>"
                            "<ts>1700000000</ts><s>sig-123</s></download-info>";
    CHECK(fm::yandex_direct_link("123:456", xml) ==
          "https://strm.example/get-mp3/7d7bc7c07f008cee91c5ffe6a8489442/1700000000/get-mp3/x.mp3?trackId=123%3A456");
    CHECK(fm::yandex_audio_type(std::string("\xFF\xFB\x90\x00", 4) + std::string(12, 'm')) == ".mp3");
    CHECK(fm::yandex_audio_type("fLaC" + std::string(12, '\0')) == ".flac");
    CHECK(fm::yandex_audio_type("ID3" + std::string(12, '\0')) == ".mp3");
    CHECK(fm::yandex_audio_type("<html>nope</html>").empty());
    CHECK(fm::yandex_audio_type("").empty());
}

void live_tests(const fs::path& root)
{
    std::error_code ec;
    fs::remove_all(root, ec);
    ec.clear();
    fs::create_directories(root, ec);
    if (!fs::exists(root)) {
        std::cerr << "  FAIL cannot create the fixture folder " << root.string() << ": " << ec.message() << "\n";
        ++failures;
        return;
    }

    std::string base_url;
    std::atomic<bool> api_header_ok{true}, desktop_header_ok{true}, sign_ok{true};
    Server server([&](const Request& r) -> Response {
        if (r.path == "/account/status") {
            if (!r.header_has("Authorization: OAuth test-token") ||
                !r.header_has("X-Yandex-Music-Client: YandexMusicAndroid/6.05.0"))
                api_header_ok = false;
            return {R"({"result":{"account":{"uid":42}}})"};
        }
        if (r.path == "/users/42/likes/tracks")
            return {R"({"result":{"library":{"tracks":[{"id":"1","album_id":"10"},{"id":"2","album_id":"20"}]}}})"};
        if (r.path == "/users/42/playlists/list")
            return {R"({"result":[{"kind":7,"title":"Дорога","owner":{"uid":42},"trackCount":2},)"
                    R"({"kind":3,"title":"Мне нравится","owner":{"uid":42}}]})"};
        if (r.path == "/users/42/playlists/7")
            return {R"({"result":{"tracks":[{"id":"1","album_id":"10"},{"id":"3","album_id":"30"}]}})"};
        if (r.path == "/tracks") {
            if (!r.header_has("Authorization: OAuth test-token")) api_header_ok = false;
            std::string out = R"({"result":[)";
            bool first = true;
            std::string ids = r["track-ids"];
            for (size_t p = 0; p < ids.size();) {
                const size_t e = ids.find(',', p);
                const std::string id = ids.substr(p, e == std::string::npos ? e : e - p);
                p = e == std::string::npos ? ids.size() : e + 1;
                const size_t c = id.find(':');
                const std::string track = id.substr(0, c), album = c == std::string::npos ? "0" : id.substr(c + 1);
                const std::string title = track == "1" ? "Song One" : track == "2" ? "Song Two" : "Song Three";
                out += std::string(first ? "" : ",") + R"({"id":)" + track + R"(,"title":")" + title +
                       R"(","artists":[{"name":"Artist A"}],"albums":[{"id":)" + album +
                       R"(}],"durationMs":123000})";
                first = false;
            }
            out += "]}";
            return {out};
        }
        if (r.path == "/get-file-info") {
            if (!r.header_has("X-Yandex-Music-Client: YandexMusicDesktopAppWindows/5.95.0") ||
                !r.header_has("Authorization: OAuth test-token"))
                desktop_header_ok = false;
            const std::vector<std::string> codecs = {"flac", "mp3"};
            if (r["quality"] != "lossless" || r["codecs"] != "flac,mp3" || r["transports"] != "raw" ||
                r["sign"] != fm::yandex_file_sign(r["trackId"], "lossless", codecs, "raw", strtoll(r["ts"].c_str(), nullptr, 10)))
                sign_ok = false;
            std::string safe = r["trackId"];
            for (char& ch : safe) if (ch == ':') ch = '-';
            return {R"({"result":{"downloadInfo":{"quality":"hq","codec":"mp3","bitrate":320,"url":")" + base_url +
                    "/files/" + safe + R"("}}})"};
        }
        // A redirect on the way to the file: the downloader must follow it.
        if (r.path == "/files/1-10") return {"", 302, "/audio/1-10"};
        if (r.path == "/audio/1-10") return {mp3()};
        if (r.path.rfind("/files/", 0) == 0) return {mp3()};
        return {R"({"error":{"message":"no route"}})", 404};
    });
    base_url = server.url();

    auto cfg = fm::yandex_parse("token=test-token\napi_base=" + base_url + "\nliked=1\nplaylist=*\ncache_mb=64\n");
    cfg.dir = root.wstring();
    cfg.retry_s = 1;
    Lists lists;
    fm::yandex_start(&log_line, cfg, fm::yandex_sources(cfg), lists.sink());
    CHECK(until([&] { return lists.size() >= 2; }));
    Sleep(300);   // "Мне нравится" (kind 3) must not be added again through "*"
    CHECK(lists.size() == 2);
    const auto got = lists.snapshot();
    const Lists::One* liked = nullptr;
    const Lists::One* pl = nullptr;
    for (const auto& g : got) {
        if (g.index == 0) liked = &g;
        if (g.index == -1) pl = &g;
    }
    CHECK(liked && liked->key == "liked" && liked->name == "Мне нравится" && liked->tracks.size() == 2);
    if (liked && liked->tracks.size() == 2) {
        CHECK(liked->tracks[0].id == "yandex-1-10" && liked->tracks[0].title == "Song One" &&
              liked->tracks[0].artist == "Artist A" && liked->tracks[0].duration == 123.0);
        CHECK(liked->tracks[1].id == "yandex-2-20" && liked->tracks[1].title == "Song Two");
        CHECK(fm::server_songs(liked->tracks[0].id) == &fm::yandex_songs());
    }
    CHECK(pl && pl->key == "42:7" && pl->name == "Дорога" && pl->tracks.size() == 2);
    if (pl && pl->tracks.size() == 2) CHECK(pl->tracks[1].id == "yandex-3-30" && pl->tracks[1].title == "Song Three");
    CHECK(api_header_ok.load());
    CHECK(desktop_header_ok.load());
    CHECK(sign_ok.load());

    if (liked && !liked->tracks.empty()) {
        const std::string id = liked->tracks[0].id;
        fm::yandex_songs().fetch_now(id);
        std::wstring path;
        CHECK(until([&] { return fm::yandex_songs().cached(id, path); }));
        CHECK(fs::path(path).extension() == ".mp3");
        std::ifstream f(path, std::ios::binary);
        char head[2] = {};
        f.read(head, 2);
        CHECK((unsigned char)head[0] == 0xFF && (unsigned char)head[1] == 0xFB);
        CHECK(in_log("yandex: got Artist A - Song One"));
        CHECK(!in_log("test-token"));
    }
    fm::yandex_stop();

    // The older download-info route, with a directLink in the entry.
    std::atomic<bool> legacy_ok{false};
    std::string legacy_base;
    Server legacy([&](const Request& r) -> Response {
        if (r.path == "/account/status") return {R"({"result":{"uid":42}})"};
        if (r.path == "/users/42/likes/tracks")
            return {R"({"result":{"library":{"tracks":[{"id":"4","album_id":"40"}]}}})"};
        if (r.path == "/tracks")
            return {R"({"result":[{"id":4,"title":"Legacy Song","artists":[{"name":"Old Band"}],"albums":[{"id":40}],"durationMs":60000}]})"};
        if (r.path == "/get-file-info") return {R"({"error":"nope"})", 404};
        if (r.path == "/tracks/4%3A40/download-info") {
            legacy_ok = true;
            return {R"({"result":[{"codec":"mp3","bitrate":320,"preview":false,"directLink":")" + legacy_base +
                    R"(/files/4.mp3"}]})"};
        }
        if (r.path == "/files/4.mp3") return {mp3()};
        return {R"({"error":{"message":"no route"}})", 404};
    });
    legacy_base = legacy.url();
    fs::create_directories(root / "legacy", ec);
    auto cfg2 = fm::yandex_parse("token=test-token\napi_base=" + legacy.url() + "\nliked=1\nplaylist=\ncache_mb=64\n");
    cfg2.dir = (root / "legacy").wstring();
    cfg2.retry_s = 1;
    Lists lists2;
    fm::yandex_start(&log_line, cfg2, fm::yandex_sources(cfg2), lists2.sink());
    CHECK(until([&] { return lists2.size() >= 1; }));
    const auto got2 = lists2.snapshot();
    CHECK(got2.size() == 1 && got2[0].tracks.size() == 1 && got2[0].tracks[0].id == "yandex-4-40");
    if (!got2.empty() && !got2[0].tracks.empty()) {
        fm::yandex_songs().fetch_now(got2[0].tracks[0].id);
        std::wstring path;
        CHECK(until([&] { return fm::yandex_songs().cached(got2[0].tracks[0].id, path); }));
        CHECK(fs::path(path).extension() == ".mp3");
        CHECK(legacy_ok.load());
        CHECK(in_log("yandex: got Old Band - Legacy Song"));
    }
    fm::yandex_stop();

    // A refused token is reported without the token in the log, and the source is left empty.
    Server refuse([](const Request&) -> Response { return {R"({"error":"unauthorized"})", 401}; });
    fs::create_directories(root / "refuse", ec);
    auto cfg3 = fm::yandex_parse("token=very-secret-token\napi_base=" + refuse.url() + "\nliked=1\nplaylist=\n");
    cfg3.dir = (root / "refuse").wstring();
    cfg3.retry_s = 1;
    Lists lists3;
    fm::yandex_start(&log_line, cfg3, fm::yandex_sources(cfg3), lists3.sink());
    CHECK(until([&] { return lists3.size() >= 1; }));
    const auto got3 = lists3.snapshot();
    CHECK(got3.size() == 1 && got3[0].tracks.empty());
    CHECK(in_log("refused the token"));
    CHECK(!in_log("very-secret-token"));
    fm::yandex_stop();

    fs::remove_all(root, ec);
}

} // namespace

int main(int argc, char** argv)
{
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    pure_tests();
    fs::path root;
    if (argc > 1) root = fs::absolute(fs::path(argv[1]));
    else root = fs::temp_directory_path() / ("gta6cr-yandex-" + std::to_string(GetCurrentProcessId()));
    live_tests(root);
    WSACleanup();
    if (failures) {
        std::cerr << failures << " failure(s)\n---- log ----\n" << logged() << "---- end ----\n";
        return 1;
    }
    std::cout << "all Yandex Music checks passed\n";
    return 0;
}
