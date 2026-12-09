#include "util/win32.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>

namespace coop::win {

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::optional<std::string> env(const wchar_t* name) {
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    if (n == 0 || n >= 1024) return std::nullopt;
    return to_utf8(std::wstring(buf, n));
}

std::optional<std::filesystem::path> module_path(void* hmodule) {
    wchar_t buf[1024];
    DWORD n = GetModuleFileNameW(static_cast<HMODULE>(hmodule), buf, 1024);
    if (n == 0 || n >= 1024) return std::nullopt;
    return std::filesystem::path(std::wstring(buf, n));
}

std::optional<LoadedModule> find_larp_image_module() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap == INVALID_HANDLE_VALUE) return std::nullopt;
    MODULEENTRY32W e{};
    e.dwSize = sizeof e;
    std::optional<LoadedModule> found;
    for (BOOL ok = Module32FirstW(snap, &e); ok; ok = Module32NextW(snap, &e)) {
        std::string name = to_utf8(e.szModule);
        std::string lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.starts_with("larp-image-") && lower.ends_with(".dll")) {
            found = LoadedModule{name, to_utf8(e.szExePath),
                                 reinterpret_cast<uintptr_t>(e.modBaseAddr), e.modBaseSize};
            break;
        }
        e.dwSize = sizeof e;
    }
    CloseHandle(snap);
    return found;
}

bool is_key_down(int vkey) { return (GetAsyncKeyState(vkey) & 0x8000) != 0; }

bool key_pressed_edge(int vkey, bool& was_down) {
    bool down = is_key_down(vkey);
    bool hit = down && !was_down;
    was_down = down;
    return hit;
}

bool clipboard_set_text(const std::string& utf8) {
    std::wstring w = to_wide(utf8);
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (h) {
        if (void* dst = GlobalLock(h)) {
            memcpy(dst, w.c_str(), bytes);
            GlobalUnlock(h);
            ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        }
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}

std::optional<std::string> clipboard_get_text() {
    if (!OpenClipboard(nullptr)) return std::nullopt;
    std::optional<std::string> out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            size_t len = 0;
            while (len < 512 && p[len]) ++len;
            out = to_utf8(std::wstring(p, len));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

}  // namespace coop::win
