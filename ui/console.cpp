#include "console.h"

#ifdef _WIN32
// Kept in its own file so <windows.h> (and its min/max macros) never leaks
// into the rest of femu.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>

void AttachToParentConsole() {
    // A GUI-subsystem process only has a valid stdout handle if its launcher
    // redirected it; the C runtime already writes to that, so we're done.
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out != nullptr && out != INVALID_HANDLE_VALUE) return;

    // Launched from Explorer (no parent console): nothing to attach to.
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;

    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
}
#else
void AttachToParentConsole() {}
#endif
