// openthx-background.exe: starts openthx-engine.exe (the one next to it) with
// the same arguments and no console window, then exits. The logon entry runs
// this instead of the engine: the engine is a console program, so started
// directly by Windows it would open a terminal window at every login. This
// one is a GUI-subsystem program, so Windows opens no window for it either.

#include <windows.h>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t self[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return 1;
    std::wstring engine(self, n);
    engine = engine.substr(0, engine.find_last_of(L'\\') + 1) + L"openthx-engine.exe";

    // Our own arguments, as typed: everything after the program name.
    const wchar_t *args = GetCommandLineW();
    if (*args == L'"') {
        args++;
        while (*args && *args != L'"') args++;
        if (*args) args++;
    } else {
        while (*args && *args != L' ' && *args != L'\t') args++;
    }
    std::wstring command = L"\"" + engine + L"\"" + args;

    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(engine.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return 1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
