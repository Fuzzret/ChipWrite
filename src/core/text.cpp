#include "text.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <iconv.h>
#endif

namespace cw {
namespace {

bool isUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        const int extra = c < 0x80 ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : (c & 0xF0) == 0xE0 ? 2
                        : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        if (extra < 0 || i + extra >= s.size()) return false;
        for (int k = 1; k <= extra; ++k)
            if ((s[i + k] & 0xC0) != 0x80) return false;
        i += extra + 1;
    }
    return true;
}

bool fromShiftJis(const std::string& in, std::string& out) {
#ifdef _WIN32
    const int wide = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, in.data(), int(in.size()), nullptr, 0);
    if (wide <= 0) return false;
    std::wstring w(wide, 0);
    MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, in.data(), int(in.size()), w.data(), wide);
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, nullptr, 0, nullptr, nullptr);
    out.assign(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, out.data(), n, nullptr, nullptr);
    return true;
#else
    iconv_t cd = iconv_open("UTF-8", "CP932");
    if (cd == iconv_t(-1)) return false;
    out.assign(in.size() * 4 + 4, 0);
    char* src = const_cast<char*>(in.data());
    char* dst = out.data();
    size_t srcLeft = in.size(), dstLeft = out.size();
    const bool ok = iconv(cd, &src, &srcLeft, &dst, &dstLeft) != size_t(-1);
    iconv_close(cd);
    out.resize(out.size() - dstLeft);
    return ok;
#endif
}

}  // namespace

std::string toUtf8(const std::string& bytes) {
    if (isUtf8(bytes)) return bytes;
    std::string out;
    if (fromShiftJis(bytes, out)) return out;
    out.clear();
    for (unsigned char c : bytes) out += c < 0x80 ? char(c) : '?';
    return out;
}

}  // namespace cw
