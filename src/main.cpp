#include <windows.h>
#include <cstdio>

static HMODULE selfModule = nullptr;

static DWORD WINAPI Initialize(LPVOID) {
    CreateDirectoryA("RawaRontok", nullptr);
    FILE* log = nullptr;
    fopen_s(&log, "RawaRontok\\startup.log", "a");
    if (log) {
        fputs("Rawa Rontok 3.0: scaffold loaded. GTA hooks not installed.\n", log);
        fclose(log);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        selfModule = module;
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, Initialize, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    return TRUE;
}
