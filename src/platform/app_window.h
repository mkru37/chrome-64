#pragma once

#include "script/video_settings.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

struct SDL_Window;
union SDL_Event;

namespace chrome::platform {

struct AppWindowOptions {
    std::string title = "Chrome";
    int32_t width = 640;
    int32_t height = 480;
    bool fullscreen = false;
    bool forceWindowed = false;
    bool hidden = false;
    bool enableVulkan = true;
};

class AppWindow {
public:
    using ActivateCallback = std::function<void(bool active)>;
    using EventCallback = std::function<void(const SDL_Event& event)>;
    using ResizeCallback = std::function<void(int32_t width, int32_t height)>;

    AppWindow() = default;
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool Create(const AppWindowOptions& options, std::string& outError);
    bool CreateFromVideoSettings(const std::string& title,
                                 const script::RuntimeVideoSettings& settings,
                                 bool forceWindowed,
                                 bool hidden,
                                 std::string& outError);
    void Destroy();

    // Pumps SDL events. Returns false when quit has been requested.
    bool PollEvents();

    void SetTitle(const std::string& title);
    bool SetFullscreen(bool fullscreen);
    bool SetSize(int32_t width, int32_t height);
    std::vector<std::pair<int32_t, int32_t>> EnumerateDisplayModes() const;
    void SetActivateCallback(ActivateCallback callback);
    void SetEventCallback(EventCallback callback);
    void SetResizeCallback(ResizeCallback callback);

    SDL_Window* GetHandle() const { return window_; }
    bool IsOpen() const { return window_ != nullptr; }
    bool IsActive() const { return active_; }
    bool QuitRequested() const { return quitRequested_; }
    int32_t Width() const { return width_; }
    int32_t Height() const { return height_; }
    int32_t PixelWidth() const { return pixelWidth_; }
    int32_t PixelHeight() const { return pixelHeight_; }
    bool IsFullscreen() const { return fullscreen_; }

private:
    void RefreshWindowSizes();

    SDL_Window* window_ = nullptr;
    bool sdlVideoInitialized_ = false;
    bool active_ = true;
    bool quitRequested_ = false;
    int32_t width_ = 0;
    int32_t height_ = 0;
    int32_t pixelWidth_ = 0;
    int32_t pixelHeight_ = 0;
    bool fullscreen_ = false;
    ActivateCallback onActivate_;
    EventCallback onEvent_;
    ResizeCallback onResize_;
};

} // namespace chrome::platform
