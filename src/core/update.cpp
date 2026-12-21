#include "update.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>

#include "inflate.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern "C" char** environ;
#endif

namespace cw {
namespace {

const std::string kReleases = "https://github.com/Fuzzret/ChipWrite/releases/";

// Just enough JSON for GitHub's answer.
struct Json {
    std::string text;  // of a string or number
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json& operator[](const std::string& key) const {
        static const Json none;
        const auto found = fields.find(key);
        return found == fields.end() ? none : found->second;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : s_(text) {}
    Json read(int depth = 0) {
        Json out;
        const char c = next();
        if (depth > 30) bad();
        if (c == '{') {
            ++at_;
            for (bool first = true; next() != '}'; first = false) {
                if (!first) expect(',');
                if (next() != '"') bad();
                const std::string key = string();
                expect(':');
                out.fields[key] = read(depth + 1);
            }
            ++at_;
        } else if (c == '[') {
            ++at_;
            for (bool first = true; next() != ']'; first = false) {
                if (!first) expect(',');
                out.items.push_back(read(depth + 1));
            }
            ++at_;
        } else if (c == '"') {
            out.text = string();
        } else {  // a number, true, false or null
            const size_t end = std::min(s_.find_first_of(",]} \t\r\n", at_), s_.size());
            if (end == at_) bad();
            out.text = s_.substr(at_, end - at_);
            at_ = end;
        }
        return out;
    }

private:
    [[noreturn]] static void bad() { throw std::runtime_error("GitHub's answer could not be read"); }
    char next() {
        at_ = s_.find_first_not_of(" \t\r\n", at_);
        if (at_ == std::string::npos) bad();
        return s_[at_];
    }
    void expect(char c) {
        if (next() != c) bad();
        ++at_;
    }
    uint32_t hex() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i, ++at_) {
            const char c = at_ < s_.size() ? s_[at_] : ' ';
            const int digit = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (digit < 0) bad();
            v = v << 4 | uint32_t(digit);
        }
        return v;
    }
    std::string string() {
        std::string out;
        for (++at_;; ) {
            if (at_ >= s_.size()) bad();
            const char c = s_[at_++];
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            if (at_ >= s_.size()) bad();
            const char escape = s_[at_++];
            if (escape != 'u') {
                static const std::string kFrom = "nrtbf", kTo = "\n\r\t\b\f";
                const size_t i = kFrom.find(escape);
                out += i == std::string::npos ? escape : kTo[i];
                continue;
            }
            uint32_t v = hex();
            if (v >= 0xD800 && v < 0xDC00 && s_.compare(at_, 2, "\\u") == 0) {
                at_ += 2;
                const uint32_t low = hex();
                v = low >= 0xDC00 && low < 0xE000 ? 0x10000 + ((v & 0x3FF) << 10) + (low & 0x3FF) : '?';
            }
            if (v >= 0xD800 && v < 0xE000) v = '?';
            if (v < 0x80) out += char(v);
            else if (v < 0x800) out += {char(0xC0 | v >> 6), char(0x80 | (v & 63))};
            else if (v < 0x10000) out += {char(0xE0 | v >> 12), char(0x80 | (v >> 6 & 63)), char(0x80 | (v & 63))};
            else out += {char(0xF0 | v >> 18), char(0x80 | (v >> 12 & 63)), char(0x80 | (v >> 6 & 63)), char(0x80 | (v & 63))};
        }
    }

    const std::string& s_;
    size_t at_ = 0;
};

// Release notes are Markdown; the marks that would only get in the way are left out.
std::string plain(const std::string& markdown) {
    std::string out;
    for (size_t i = 0; i < markdown.size(); ++i) {
        if (out.size() > 6000 && markdown[i] == '\n') return out + "\n...";
        const char c = markdown[i];
        if (c == '\r' || c == '`' || (c == '*' && (markdown.compare(i, 2, "**") == 0 || (i && markdown[i - 1] == '*')))) continue;
        if (c == '#' && (out.empty() || out.back() == '\n')) {
            while (i + 1 < markdown.size() && (markdown[i + 1] == '#' || markdown[i + 1] == ' ')) ++i;
            continue;
        }
        out += c;
    }
    return out;
}

#ifdef _WIN32
struct Handle {
    HINTERNET h;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

// Reads https://host/path. `size` is the length expected, or 0 if it is not known.
std::vector<uint8_t> fetch(const wchar_t* host, const std::string& path, size_t most, size_t size,
                           const UpdateProgress& progress) {
    auto require = [](bool ok) {
        if (!ok) throw std::runtime_error("GitHub could not be reached");
    };
    const Handle session{WinHttpOpen(L"ChipWrite", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0)};
    require(session.h);
    const int patience = size ? 15000 : 4000;
    WinHttpSetTimeouts(session.h, 4000, 4000, patience, patience);
    DWORD tls = 0x00000800;  // TLS 1.2, which GitHub requires and Windows 7 leaves off
    WinHttpSetOption(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls);
    const Handle connection{WinHttpConnect(session.h, host, INTERNET_DEFAULT_HTTPS_PORT, 0)};
    require(connection.h);
    const std::wstring wide(path.begin(), path.end());  // plain ASCII
    const Handle request{WinHttpOpenRequest(connection.h, L"GET", wide.c_str(), nullptr, nullptr, nullptr,
                                            WINHTTP_FLAG_SECURE)};
    require(request.h);
    require(WinHttpSendRequest(request.h, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request.h, nullptr));
    DWORD status = 0, length = sizeof status;
    require(WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
                                &length, nullptr));
    if (status != 200) throw std::runtime_error("GitHub answered with error " + std::to_string(status));
    std::vector<uint8_t> body, part(32768);
    for (;;) {
        DWORD got = 0;
        require(WinHttpReadData(request.h, part.data(), DWORD(part.size()), &got));
        if (!got) break;
        body.insert(body.end(), part.begin(), part.begin() + got);
        if (body.size() > most) throw std::runtime_error("The download is larger than it should be");
        if (progress && !progress(size ? double(body.size()) / double(size) : 0)) throw std::runtime_error("Cancelled");
    }
    return body;
}
const wchar_t* const kApiHost = L"api.github.com";
const wchar_t* const kFileHost = L"github.com";
#else
// Elsewhere the system's curl does the talking, so no TLS library is linked in.
// It is run directly, not through a shell.
std::vector<uint8_t> fetch(const char* host, const std::string& path, size_t most, size_t size,
                           const UpdateProgress& progress) {
    // A download may take long, but not stand still; a question must be quick.
    std::vector<std::string> words = {"curl", "--silent", "--fail", "--location", "--proto", "=https",
                                      "--proto-redir", "=https", "--user-agent", "ChipWrite",
                                      "--connect-timeout", "4"};
    if (size) words.insert(words.end(), {"--speed-limit", "1", "--speed-time", "15"});
    else words.insert(words.end(), {"--max-time", "8"});
    words.push_back("https://" + std::string(host) + path);
    std::vector<char*> arguments;
    for (auto& w : words) arguments.push_back(w.data());
    arguments.push_back(nullptr);

    int ends[2];
    if (pipe(ends)) throw std::runtime_error("GitHub could not be reached");
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
    posix_spawn_file_actions_addclose(&actions, ends[1]);
    pid_t child = 0;
    const int failed = posix_spawnp(&child, "curl", &actions, nullptr, arguments.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(ends[1]);
    if (failed) {
        close(ends[0]);
        throw std::runtime_error("The curl program is needed to reach GitHub");
    }
    std::vector<uint8_t> body, part(32768);
    const char* stopped = nullptr;
    for (;;) {
        const ssize_t got = read(ends[0], part.data(), part.size());
        if (got <= 0) break;
        body.insert(body.end(), part.begin(), part.begin() + got);
        if (body.size() > most) stopped = "The download is larger than it should be";
        else if (progress && !progress(size ? double(body.size()) / double(size) : 0)) stopped = "Cancelled";
        if (stopped) {
            kill(child, SIGTERM);
            break;
        }
    }
    close(ends[0]);
    int status = 0;
    const bool waited = waitpid(child, &status, 0) == child;
    if (stopped) throw std::runtime_error(stopped);
    if (!waited || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("GitHub could not be reached");
    return body;
}
const char* const kApiHost = "api.github.com";
const char* const kFileHost = "github.com";
#endif

}  // namespace

bool isNewer(const std::string& candidate, const std::string& current) {
    auto next = [](const std::string& s, size_t& at) {
        long n = 0;
        while (at < s.size() && (s[at] < '0' || s[at] > '9')) ++at;
        while (at < s.size() && s[at] >= '0' && s[at] <= '9') n = std::min(n * 10 + (s[at++] - '0'), 1000000L);
        return n;
    };
    size_t a = 0, b = 0;
    for (int part = 0; part < 4; ++part) {
        const long x = next(candidate, a), y = next(current, b);
        if (x != y) return x > y;
    }
    return false;
}

bool parseRelease(const std::string& json, Release& out, const std::string& build) {
    Json answer;
    try {
        answer = JsonReader(json).read();
    } catch (const std::runtime_error&) {
        return false;
    }
    const std::string tag = answer["tag_name"].text, page = answer["html_url"].text;
    const std::string version = !tag.empty() && tag[0] == 'v' ? tag.substr(1) : tag;
    // The page is opened in a browser, so only this project's own is accepted.
    if (version.empty() || version.size() > 30 || page.rfind(kReleases, 0) != 0) return false;
    // It becomes part of a file name and a setting.
    if (version.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != std::string::npos)
        return false;
    out = {};
    out.version = version;
    out.page = page;
    out.notes = plain(answer["body"].text);
    const std::string file = "ChipWrite-" + version + "-" + build + ".zip";
    for (const Json& asset : answer["assets"].items) {
        const std::string digest = asset["digest"].text, size = asset["size"].text;
        if (build.empty() || asset["name"].text != file) continue;
        if (asset["browser_download_url"].text != kReleases + "download/" + tag + "/" + file) continue;
        if (digest.size() != 71 || digest.rfind("sha256:", 0) != 0) continue;
        if (digest.find_first_not_of("0123456789abcdef", 7) != std::string::npos) continue;
        if (size.empty() || size.size() > 9 || size.find_first_not_of("0123456789") != std::string::npos) continue;
        out.file = file;
        out.size = std::stoull(size);
        out.sha256 = digest.substr(7);
    }
    return true;
}

std::string sha256(const std::vector<uint8_t>& data) {
    static constexpr uint32_t kRounds[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::array<uint32_t, 8> h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    auto block = [&h](const uint8_t* p) {
        std::array<uint32_t, 64> w;
        for (size_t i = 0; i < 16; ++i)
            w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (size_t i = 16; i < 64; ++i)
            w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ w[i - 15] >> 3) +
                   (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ w[i - 2] >> 10);
        auto v = h;
        for (size_t i = 0; i < 64; ++i) {
            const uint32_t a = v[7] + (std::rotr(v[4], 6) ^ std::rotr(v[4], 11) ^ std::rotr(v[4], 25)) +
                               ((v[4] & v[5]) ^ (~v[4] & v[6])) + kRounds[i] + w[i];
            const uint32_t b = (std::rotr(v[0], 2) ^ std::rotr(v[0], 13) ^ std::rotr(v[0], 22)) +
                               ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            v = {a + b, v[0], v[1], v[2], v[3] + a, v[4], v[5], v[6]};
        }
        for (size_t i = 0; i < 8; ++i) h[i] += v[i];
    };
    const size_t whole = data.size() / 64 * 64;
    for (size_t at = 0; at < whole; at += 64) block(data.data() + at);
    std::vector<uint8_t> rest(data.begin() + std::ptrdiff_t(whole), data.end());
    rest.push_back(0x80);
    while (rest.size() % 64 != 56) rest.push_back(0);
    for (int shift = 56; shift >= 0; shift -= 8) rest.push_back(uint8_t(uint64_t(data.size()) * 8 >> shift));
    for (size_t at = 0; at < rest.size(); at += 64) block(rest.data() + at);
    std::string out;
    for (uint32_t v : h)
        for (int shift = 28; shift >= 0; shift -= 4) out += "0123456789abcdef"[v >> shift & 15];
    return out;
}

Release latestRelease() {
#if defined(CW_NO_MF)  // the Windows XP build, which is fetched by hand
    const std::string build;
#elif defined(_WIN64)
    const std::string build = "windows-x64";
#elif defined(_WIN32)
    const std::string build = "windows-x86";
#elif defined(__APPLE__) && defined(__aarch64__)
    const std::string build = "macos-arm64";
#elif defined(__linux__) && defined(__x86_64__)
    const std::string build = "linux-x64";
#else
    const std::string build;
#endif
    const auto body = fetch(kApiHost, "/repos/Fuzzret/ChipWrite/releases/latest", 1000000, 0, nullptr);
    Release release;
    if (!parseRelease(std::string(body.begin(), body.end()), release, build))
        throw std::runtime_error("GitHub's answer could not be read");
    return release;
}

std::vector<uint8_t> downloadRelease(const Release& release, const UpdateProgress& progress) {
    if (release.file.empty()) throw std::runtime_error("This release has to be downloaded by hand");
    const std::string tag = release.page.substr(release.page.find_last_of('/') + 1);
    auto data = fetch(kFileHost, "/Fuzzret/ChipWrite/releases/download/" + tag + "/" + release.file,
                      size_t(release.size), size_t(release.size), progress);
    if (data.size() != release.size || sha256(data) != release.sha256)
        throw std::runtime_error("The download was damaged on the way");
    return data;
}

namespace {

const char* const kFresh = ".chipwrite-new";
const char* const kAside = ".chipwrite-old";

std::filesystem::path pathOf(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::filesystem::path with(std::filesystem::path path, const char* ending) { return path += ending; }

// A program for Windows, Linux or macOS, by its first bytes.
bool windowsProgram(const std::vector<uint8_t>& d) { return d.size() > 2 && d[0] == 'M' && d[1] == 'Z'; }
bool unixProgram(const std::vector<uint8_t>& d) {
    return d.size() > 4 && ((d[0] == 0x7F && d[1] == 'E' && d[2] == 'L' && d[3] == 'F') ||
                            (d[0] == 0xCF && d[1] == 0xFA && d[2] == 0xED && d[3] == 0xFE));
}

}  // namespace

void installRelease(const std::vector<uint8_t>& zip, const std::string& folder, const std::string& program) {
    std::vector<ZipEntry> files = unzip(zip);
    bool complete = false;
    for (auto& f : files) {
        // Releases hold plain files only. Anything else could write outside the folder.
        if (f.name.empty() || f.name[0] == '.' || f.name.find_first_of("/\\:*?\"<>|") != std::string::npos || f.data.empty())
            throw std::runtime_error("The update holds a file that was not expected");
        if ((f.name == "chipwrite.exe" && windowsProgram(f.data)) || (f.name == "chipwrite" && unixProgram(f.data))) {
            complete = true;
            f.name = program;
        }
    }
    if (!complete) throw std::runtime_error("The update does not hold the program");

    std::error_code error, ignored;
    std::vector<std::filesystem::path> targets;
    for (const auto& f : files) targets.push_back(pathOf(folder) / pathOf(f.name));
    auto clear = [&] {
        for (const auto& t : targets) std::filesystem::remove(with(t, kFresh), ignored);
    };
    // Everything is written before anything is replaced.
    for (size_t i = 0; i < files.size(); ++i) {
        std::ofstream out(with(targets[i], kFresh), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(files[i].data.data()), std::streamsize(files[i].data.size()));
        out.close();
        if (unixProgram(files[i].data)) {  // the archive does not say which files may be run
            using std::filesystem::perms;
            std::filesystem::permissions(with(targets[i], kFresh),
                                         perms::owner_all | perms::group_read | perms::group_exec |
                                             perms::others_read | perms::others_exec, ignored);
        }
        if (!out) {
            clear();
            throw std::runtime_error("The program's folder cannot be written to");
        }
    }
    struct Moved { std::filesystem::path target; bool had; };
    std::vector<Moved> moved;
    for (const auto& t : targets) {
        // Set aside an earlier leftover too, which may still be running.
        std::filesystem::remove(with(t, kAside), ignored);
        const bool had = std::filesystem::exists(t, ignored);
        if (had) std::filesystem::rename(t, with(t, kAside), error);
        if (!error) {
            moved.push_back({t, had});
            std::filesystem::rename(with(t, kFresh), t, error);
        }
        if (!error) continue;
        for (auto m = moved.rbegin(); m != moved.rend(); ++m) {
            std::filesystem::remove(m->target, ignored);
            if (m->had) std::filesystem::rename(with(m->target, kAside), m->target, ignored);
        }
        clear();
        throw std::runtime_error("The program's files could not be replaced");
    }
}

void cleanUpUpdate(const std::string& folder) {
    std::error_code error;
    std::vector<std::filesystem::path> old;
    for (std::filesystem::directory_iterator it(pathOf(folder), error), end; !error && it != end; it.increment(error))
        if (it->path().extension() == kAside || it->path().extension() == kFresh) old.push_back(it->path());
    for (const auto& path : old) std::filesystem::remove(path, error);
}

}  // namespace cw
