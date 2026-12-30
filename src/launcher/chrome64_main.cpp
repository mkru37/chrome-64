#include "core/diagnostics.h"
#include "engine/engine_api.h"
#include "script/game_config.h"

#include <SDL3/SDL.h>
#include <windows.h>

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct LauncherOptions {
    bool skipMutex = false;
    bool forceWindowed = false;
    bool dedicatedServer = false;
    chrome::renderer::LightingMode lightingMode = chrome::renderer::LightingMode::Static;
    bool lightingModeExplicit = false;
    std::filesystem::path gameIniPath = "game.ini";
    std::filesystem::path gameDirOverride;
    std::vector<std::string> rawArgs;
};

LauncherOptions ParseCommandLineArgs(int argc, char** argv) {
    LauncherOptions opts;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        opts.rawArgs.emplace_back(arg);
        if (std::strcmp(arg, "-multi") == 0) {
            opts.skipMutex = true;
            continue;
        }
        if (std::strcmp(arg, "-windowed") == 0) {
            opts.forceWindowed = true;
            continue;
        }
        if (std::strcmp(arg, "-dedicated") == 0) {
            opts.dedicatedServer = true;
            continue;
        }
        if (std::strncmp(arg, "ini=", 4) == 0 && arg[4] != '\0') {
            opts.gameIniPath = arg + 4;
            continue;
        }
        if (std::strncmp(arg, "--game-dir=", 11) == 0 && arg[11] != '\0') {
            opts.gameDirOverride = arg + 11;
            continue;
        }
        if (std::strncmp(arg, "--lighting=", 11) == 0 || std::strncmp(arg, "-lighting=", 10) == 0) {
            const char* val = (arg[1] == '-') ? (arg + 11) : (arg + 10);
            if (_stricmp(val, "dynamic") == 0) {
                opts.lightingMode = chrome::renderer::LightingMode::Dynamic;
                opts.lightingModeExplicit = true;
            } else if (_stricmp(val, "static") == 0) {
                opts.lightingMode = chrome::renderer::LightingMode::Static;
                opts.lightingModeExplicit = true;
            }
            continue;
        }
    }
    return opts;
}

std::filesystem::path GetExecutableDirectory() {
    char modulePath[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(modulePath).parent_path();
}

} // namespace

int WINAPI WinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    const LauncherOptions opts = ParseCommandLineArgs(__argc, __argv);

    HANDLE singleInstanceMutex = nullptr;
    if (!opts.skipMutex) {
        singleInstanceMutex = CreateMutexA(nullptr, FALSE, "ChromeMutex");
        if (singleInstanceMutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
            MessageBoxA(nullptr, "Chrome is already running.", "Chrome64", MB_OK | MB_ICONWARNING);
            CloseHandle(singleInstanceMutex);
            return 0;
        }
    }

    const std::filesystem::path gameDir = opts.gameDirOverride.empty()
                                              ? GetExecutableDirectory()
                                              : opts.gameDirOverride;
    SetCurrentDirectoryA(gameDir.string().c_str());

    const std::filesystem::path iniPath = opts.gameIniPath.is_absolute()
                                              ? opts.gameIniPath
                                              : (gameDir / opts.gameIniPath);

    chrome::script::RuntimeGameIniConfig gameIni;
    std::string error;
    if (!chrome::script::LoadGameIni(iniPath, gameIni, error)) {
        MessageBoxA(nullptr, error.c_str(), "Chrome64 - game.ini error", MB_OK | MB_ICONERROR);
        if (singleInstanceMutex != nullptr) {
            CloseHandle(singleInstanceMutex);
        }
        return 1;
    }

    if (!chrome::engine::InitializeGameScript(gameIni, gameDir, &error)) {
        MessageBoxA(nullptr, error.c_str(), "Chrome64 - JVM init error", MB_OK | MB_ICONERROR);
        if (singleInstanceMutex != nullptr) {
            CloseHandle(singleInstanceMutex);
        }
        return 1;
    }

    chrome::engine::GameInitOptions gameOpts;
    gameOpts.gameDir = gameDir;
    gameOpts.cmdArgs = opts.rawArgs;
    gameOpts.isDedicated = opts.dedicatedServer;
    gameOpts.forceWindowed = opts.forceWindowed;
    gameOpts.lightingMode = opts.lightingMode;
    gameOpts.lightingModeExplicit = opts.lightingModeExplicit;

    auto game = std::make_unique<chrome::engine::CGame>();
    if (!game->Initialize(gameOpts, error)) {
        MessageBoxA(nullptr, error.c_str(), "Chrome64 - Engine init error", MB_OK | MB_ICONERROR);
        chrome::engine::UninitializeGameScript();
        if (singleInstanceMutex != nullptr) {
            CloseHandle(singleInstanceMutex);
        }
        return 1;
    }

    while (game->Tick()) {
        SDL_Delay(1);
    }

    const std::string lastErr = game->LastError();
    game->Destroy();
    chrome::engine::UninitializeGameScript();

    if (!lastErr.empty()) {
        MessageBoxA(nullptr, lastErr.c_str(), "Chrome64 - Runtime error", MB_OK | MB_ICONERROR);
    }

    if (singleInstanceMutex != nullptr) {
        CloseHandle(singleInstanceMutex);
    }
    return lastErr.empty() ? 0 : 1;
}
