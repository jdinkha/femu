#include "paths.h"
#include <SDL3/SDL.h>
#include <fstream>

namespace fs = std::filesystem;

std::filesystem::path PathFromUtf8(const std::string& utf8) {
    // u8path is the C++17 way to say "these bytes are UTF-8" (deprecated in
    // C++20 in favour of char8_t, but we build as C++17).
    return fs::u8path(utf8);
}

std::string Utf8FromPath(const fs::path& path) {
    return path.u8string(); // std::string in C++17
}

// True if we can create (and then remove) a file in `dir`. Probing with a real
// file is the only reliable check: permission bits and ACLs don't tell the
// whole story on Windows (UAC virtualization, read-only media, etc.).
static bool IsWritableDir(const fs::path& dir) {
    const fs::path probe = dir / ".femu_write_test";
    {
        std::ofstream f(probe, std::ios::trunc);
        if (!f.is_open()) return false;
    }
    std::error_code ec;
    fs::remove(probe, ec);
    return true;
}

fs::path FindDataDir() {
    // 1. Portable: next to the exe. SDL owns this string; don't free it.
    if (const char* base = SDL_GetBasePath()) {
        fs::path dir = PathFromUtf8(base);
        if (IsWritableDir(dir)) return dir;
    }

    // 2. Per-user app-data folder. SDL creates it if needed; we own the string.
    if (char* pref = SDL_GetPrefPath("femu", "femu")) {
        fs::path dir = PathFromUtf8(pref);
        SDL_free(pref);
        return dir;
    }

    // 3. Last resort: the working directory (femu's pre-0.1 behaviour).
    return fs::current_path();
}
