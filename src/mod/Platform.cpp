#include "mod/Platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace invmove::platform {

bool isGameWindowFocused() {
    HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    return pid == GetCurrentProcessId();
}

bool isAnyKeyDown(std::vector<int> const& keys) {
    for (int key : keys) {
        if (key > 0 && key < 255 && (GetAsyncKeyState(key) & 0x8000) != 0) {
            return true;
        }
    }
    return false;
}

} // namespace invmove::platform
