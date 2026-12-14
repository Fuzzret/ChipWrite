#include "update.hpp"

#include <algorithm>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace cw {
namespace {

// The string value of the first "key" in a JSON text. Enough for the two
// fields read here, neither of which holds escapes.
std::string field(const std::string& json, const std::string& key) {
    size_t at = json.find('"' + key + '"');
    if (at == std::string::npos) return {};
    at = json.find_first_not_of(" \t\r\n:", at + key.size() + 2);
    if (at == std::string::npos || json[at] != '"') return {};
    const size_t end = json.find('"', at + 1);
    return end == std::string::npos ? std::string() : json.substr(at + 1, end - at - 1);
}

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

bool parseRelease(const std::string& json, Release& out) {
    const std::string tag = field(json, "tag_name"), page = field(json, "html_url");
    // The page is opened in a browser, so only this project's own is accepted.
    if (tag.empty() || page.rfind("https://github.com/Fuzzret/ChipWrite/releases/", 0) != 0) return false;
    out.version = tag[0] == 'v' ? tag.substr(1) : tag;
    out.page = page;
    return true;
}

Release latestRelease() {
#ifdef _WIN32
    struct Handle {
        HINTERNET h;
        ~Handle() { if (h) WinHttpCloseHandle(h); }
    };
    auto require = [](bool ok) {
        if (!ok) throw std::runtime_error("GitHub could not be reached");
    };
    const Handle session{WinHttpOpen(L"ChipWrite", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0)};
    require(session.h);
    WinHttpSetTimeouts(session.h, 4000, 4000, 4000, 4000);
    DWORD tls = 0x00000800;  // TLS 1.2, which GitHub requires and Windows 7 leaves off
    WinHttpSetOption(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls);
    const Handle connection{WinHttpConnect(session.h, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    require(connection.h);
    const Handle request{WinHttpOpenRequest(connection.h, L"GET", L"/repos/Fuzzret/ChipWrite/releases/latest",
                                            nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)};
    require(request.h);
    require(WinHttpSendRequest(request.h, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request.h, nullptr));
    std::string body;
    for (;;) {
        char part[4096];
        DWORD got = 0;
        require(WinHttpReadData(request.h, part, sizeof part, &got));
        if (!got) break;
        body.append(part, got);
        require(body.size() < 1000000);
    }
    Release release;
    require(parseRelease(body, release));
    return release;
#else
    throw std::runtime_error("Update checks are only available on Windows");
#endif
}

}  // namespace cw
