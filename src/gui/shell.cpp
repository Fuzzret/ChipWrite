#include "shell.hpp"

#include <cstring>

#include <algorithm>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#endif

#ifndef _WIN32
#include <spawn.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
extern "C" char** environ;
#endif

namespace shell {
namespace {

std::filesystem::path toPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

#ifdef _WIN32
const wchar_t* const kTypes[] = {L".mid", L".midi", L".rmi", L".smf"};
HANDLE running = nullptr;  // tells other copies that this one is open
std::vector<MediaKey> pressed;  // only the main thread touches this

bool setValue(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY handle;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr))
        return false;
    const LONG result = RegSetValueExW(handle, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                       DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(handle);
    return result == ERROR_SUCCESS;
}

void removeValue(const std::wstring& key, const wchar_t* name) {
    HKEY handle;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_SET_VALUE, &handle)) return;
    RegDeleteValueW(handle, name);
    RegCloseKey(handle);
}

// RegDeleteTree is missing on Windows XP, so delete from the leaves up.
void removeKeys(std::initializer_list<const wchar_t*> keys) {
    for (const wchar_t* key : keys) RegDeleteKeyW(HKEY_CURRENT_USER, key);
}

bool SDLCALL onMessage(void*, MSG* message) {
    if (message->message == WM_HOTKEY && message->wParam >= 1 && message->wParam <= 4)
        pressed.push_back(MediaKey(message->wParam - 1));
    return true;
}
#endif

}  // namespace

bool registerFileTypes() {
#ifdef _WIN32
    wchar_t exe[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length == MAX_PATH) return false;
    const std::wstring command = L"\"" + std::wstring(exe) + L"\" \"%1\"";
    bool ok = setValue(L"Software\\Classes\\ChipWrite.midi", nullptr, L"MIDI song");
    ok &= setValue(L"Software\\Classes\\ChipWrite.midi\\shell\\open\\command", nullptr, command);
    ok &= setValue(L"Software\\ChipWrite\\Capabilities", L"ApplicationName", L"ChipWrite");
    ok &= setValue(L"Software\\ChipWrite\\Capabilities", L"ApplicationDescription", L"Chiptune-style MIDI player");
    for (const wchar_t* type : kTypes) {
        ok &= setValue(std::wstring(L"Software\\Classes\\") + type + L"\\OpenWithProgids", L"ChipWrite.midi", L"");
        ok &= setValue(L"Software\\ChipWrite\\Capabilities\\FileAssociations", type, L"ChipWrite.midi");
    }
    ok &= setValue(L"Software\\RegisteredApplications", L"ChipWrite", L"Software\\ChipWrite\\Capabilities");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
#else
    return false;
#endif
}

void unregisterFileTypes() {
#ifdef _WIN32
    for (const wchar_t* type : kTypes)
        removeValue(std::wstring(L"Software\\Classes\\") + type + L"\\OpenWithProgids", L"ChipWrite.midi");
    removeValue(L"Software\\RegisteredApplications", L"ChipWrite");
    removeKeys({L"Software\\Classes\\ChipWrite.midi\\shell\\open\\command",
                L"Software\\Classes\\ChipWrite.midi\\shell\\open", L"Software\\Classes\\ChipWrite.midi\\shell",
                L"Software\\Classes\\ChipWrite.midi", L"Software\\ChipWrite\\Capabilities\\FileAssociations",
                L"Software\\ChipWrite\\Capabilities", L"Software\\ChipWrite"});
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

bool fileTypesRegistered() {
#ifdef _WIN32
    HKEY handle;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\ChipWrite.midi\\shell\\open\\command", 0,
                      KEY_QUERY_VALUE, &handle))
        return false;
    RegCloseKey(handle);
    return true;
#else
    return false;
#endif
}

void openDefaultApps() {
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
#endif
}

std::string programPath() {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    const std::u8string s = std::filesystem::path(path).u8string();
    return std::string(s.begin(), s.end());
#else
    // Asked once: after an update the running file has another name.
    static const std::string path = [] {
        std::string found(32768, '\0');
#ifdef __APPLE__
        uint32_t size = uint32_t(found.size());
        if (_NSGetExecutablePath(found.data(), &size)) return std::string();
        found.resize(std::strlen(found.c_str()));
#else
        const ssize_t length = readlink("/proc/self/exe", found.data(), found.size());
        if (length <= 0 || size_t(length) >= found.size()) return std::string();
        found.resize(size_t(length));
#endif
        std::error_code error;
        const auto real = std::filesystem::canonical(found, error);
        return error ? found : real.string();
    }();
    return path;
#endif
}

void recordVersion(const std::string& version) {
#ifdef _WIN32
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                             L"{7C1A52F4-3B8E-4E0B-9C57-8F1D0C6B2A91}_is1";  // AppId in installer/chipwrite.iss
    HKEY handle;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &handle)) return;
    wchar_t where[1024] = L"";
    DWORD size = sizeof where - sizeof(wchar_t);
    const LONG result = RegQueryValueExW(handle, L"InstallLocation", nullptr, nullptr, reinterpret_cast<BYTE*>(where), &size);
    RegCloseKey(handle);
    std::error_code error;
    const auto here = toPath(programPath()).parent_path();
    if (result != ERROR_SUCCESS || !std::filesystem::equivalent(where, here, error)) return;  // another copy is the installed one
    const std::wstring wide(version.begin(), version.end());
    setValue(key, L"DisplayVersion", wide);
    setValue(key, L"DisplayName", L"ChipWrite version " + wide);
#else
    (void)version;
#endif
}

bool restart(const std::vector<std::string>& arguments) {
#ifdef _WIN32
    if (running) CloseHandle(running);  // or the new copy would hand over to this one
    running = nullptr;
    std::wstring line = L'"' + toPath(programPath()).wstring() + L'"';
    for (const auto& a : arguments) line += L" \"" + toPath(a).wstring() + L'"';
    STARTUPINFOW start{};
    start.cb = sizeof start;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(toPath(programPath()).c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start,
                        &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    std::vector<std::string> words = {programPath()};
    if (words.front().empty()) return false;
    words.insert(words.end(), arguments.begin(), arguments.end());
    std::vector<char*> list;
    for (auto& w : words) list.push_back(w.data());
    list.push_back(nullptr);
    pid_t child = 0;
    return posix_spawn(&child, words.front().c_str(), nullptr, nullptr, list.data(), environ) == 0;
#endif
}

bool handToRunningCopy(const std::string& dataDir, const std::vector<std::string>& files) {
#ifdef _WIN32
    running = CreateMutexW(nullptr, FALSE, L"Local\\ChipWrite.running");  // held until this process ends
    if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
    // Selecting several files in Explorer starts several copies at once, so
    // wait for the file if another one is writing it.
    for (int attempt = 0; attempt < 50 && !files.empty(); ++attempt) {
        std::ofstream out(toPath(dataDir + "inbox.txt"), std::ios::app);
        if (!out) { Sleep(20); continue; }
        for (const auto& file : files) {
            std::error_code error;
            const std::u8string full = std::filesystem::absolute(toPath(file), error).u8string();
            out << std::string(full.begin(), full.end()) << '\n';
        }
        break;
    }
    if (const HWND window = FindWindowW(L"SDL_app", L"ChipWrite")) {
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
    }
    return true;
#else
    (void)dataDir;
    (void)files;
    return false;
#endif
}

std::vector<std::string> takeHandedFiles(const std::string& dataDir) {
    std::vector<std::string> files;
    std::error_code error;
    const auto inbox = toPath(dataDir + "inbox.txt"), taken = toPath(dataDir + "inbox.taken");
    if (!std::filesystem::exists(inbox, error)) return files;
    std::filesystem::rename(inbox, taken, error);
    if (error) return files;  // still being written; try again shortly
    {
        std::ifstream in(taken);
        for (std::string line; std::getline(in, line);)
            if (!line.empty()) files.push_back(line);
    }
    std::filesystem::remove(taken, error);
    return files;
}

void enableMediaKeys(bool on) {
#ifdef _WIN32
    static bool enabled = false;
    if (on == enabled) return;
    enabled = on;
    static const UINT kKeys[] = {VK_MEDIA_PLAY_PAUSE, VK_MEDIA_NEXT_TRACK, VK_MEDIA_PREV_TRACK, VK_MEDIA_STOP};
    SDL_SetWindowsMessageHook(on ? onMessage : nullptr, nullptr);
    for (int i = 0; i < 4; ++i) {
        if (on) RegisterHotKey(nullptr, i + 1, 0, kKeys[i]);  // fails quietly if another program has it
        else UnregisterHotKey(nullptr, i + 1);
    }
#else
    (void)on;
#endif
}

bool renderText(const std::string& utf8, int maxWidth, int textHeight, std::vector<uint32_t>& pixels, int& width,
                int& height) {
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
    if (length <= 0 || maxWidth <= 0 || textHeight <= 0) return false;
    std::wstring text(length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), text.data(), length);
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    const HFONT font = CreateFontW(-textHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    const HGDIOBJ oldFont = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), length, &size);
    width = std::min<int>(size.cx + 4, maxWidth);
    height = size.cy + 4;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // top row first
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const bool ok = bitmap && bits;
    if (ok) {
        const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT area{2, 2, width - 2, height - 2};
        DrawTextW(dc, text.c_str(), length, &area, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        GdiFlush();
        const uint32_t* from = static_cast<const uint32_t*>(bits);
        pixels.resize(size_t(width) * height);
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = (from[i] >> 8 & 255) << 24 | 0xFFFFFF;
        SelectObject(dc, oldBitmap);
    }
    if (bitmap) DeleteObject(bitmap);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    return ok;
#else
    (void)utf8, (void)maxWidth, (void)textHeight, (void)pixels, (void)width, (void)height;
    return false;
#endif
}

std::vector<MediaKey> takeMediaKeys() {
    std::vector<MediaKey> out;
#ifdef _WIN32
    out.swap(pressed);
#endif
    return out;
}

}  // namespace shell
