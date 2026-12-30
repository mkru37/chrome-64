#include "platform/app_window.h"

#include <SDL3/SDL.h>

#include <atomic>

namespace chrome::platform {

namespace {
std::atomic<int> g_sdlVideoRefCount{0};
}

AppWindow::~AppWindow() {
    Destroy();
}

bool AppWindow::Create(const AppWindowOptions& options, std::string& outError) {
    Destroy();

    if (g_sdlVideoRefCount.fetch_add(1) == 0) {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            g_sdlVideoRefCount.fetch_sub(1);
            outError = std::string("SDL_Init(SDL_INIT_VIDEO) failed: ") + SDL_GetError();
            return false;
        }
    }
    sdlVideoInitialized_ = true;

    // Keep fullscreen window visible when external overlays (e.g. ShareX) take focus
    // SRC: ChromeEngine2.c:238036-238050 (CGame::AppWindowInit window creation)
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");

    const int32_t w = options.width > 0 ? options.width : 640;
    const int32_t h = options.height > 0 ? options.height : 480;
    const bool useFullscreen = options.fullscreen && !options.forceWindowed;

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
    if (useFullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }
    if (options.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    }
    if (options.enableVulkan) {
        flags |= SDL_WINDOW_VULKAN;
    }

    const char* title = options.title.empty() ? "Chrome" : options.title.c_str();
    window_ = SDL_CreateWindow(title, w, h, flags);
    if (window_ == nullptr) {
        outError = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
        Destroy();
        return false;
    }

    width_ = w;
    height_ = h;
    pixelWidth_ = w;
    pixelHeight_ = h;
    fullscreen_ = useFullscreen;
    RefreshWindowSizes();
    active_ = !options.hidden;
    quitRequested_ = false;
    return true;
}

bool AppWindow::CreateFromVideoSettings(const std::string& title,
                                        const script::RuntimeVideoSettings& settings,
                                        bool forceWindowed,
                                        bool hidden,
                                        std::string& outError) {
    AppWindowOptions opts;
    opts.title = title;
    opts.width = settings.width;
    opts.height = settings.height;
    opts.fullscreen = settings.fullscreen;
    opts.forceWindowed = forceWindowed;
    opts.hidden = hidden;
    return Create(opts, outError);
}

void AppWindow::Destroy() {
    if (window_ != nullptr) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (sdlVideoInitialized_) {
        sdlVideoInitialized_ = false;
        if (g_sdlVideoRefCount.fetch_sub(1) == 1) {
            SDL_Quit();
        }
    }
    width_ = 0;
    height_ = 0;
    pixelWidth_ = 0;
    pixelHeight_ = 0;
    fullscreen_ = false;
    active_ = false;
}

bool AppWindow::PollEvents() {
    if (window_ == nullptr) {
        return false;
    }

    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_EVENT_QUIT:
                quitRequested_ = true;
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if (event.window.windowID == SDL_GetWindowID(window_)) {
                    quitRequested_ = true;
                }
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                if (event.window.windowID == SDL_GetWindowID(window_)) {
                    active_ = true;
                    if (onActivate_) {
                        onActivate_(true);
                    }
                }
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                if (event.window.windowID == SDL_GetWindowID(window_)) {
                    active_ = false;
                    if (onActivate_) {
                        onActivate_(false);
                    }
                }
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                if (event.window.windowID == SDL_GetWindowID(window_)) {
                    RefreshWindowSizes();
                    if (onResize_) {
                        onResize_(width_, height_);
                    }
                }
                break;
            default:
                break;
        }

        if (onEvent_) {
            onEvent_(event);
        }
    }

    return !quitRequested_;
}

void AppWindow::SetTitle(const std::string& title) {
    if (window_ != nullptr) {
        SDL_SetWindowTitle(window_, title.c_str());
    }
}

bool AppWindow::SetFullscreen(bool fullscreen) {
    // SRC: ChromeEngine2.c:238036-238050 (CGame::AppWindowInit windowed vs fullscreen)
    if (window_ == nullptr) {
        return false;
    }
    if (!SDL_SetWindowFullscreen(window_, fullscreen)) {
        return false;
    }
    fullscreen_ = fullscreen;
    if (!fullscreen) {
        SDL_SetWindowResizable(window_, true);
        const SDL_DisplayID disp = SDL_GetDisplayForWindow(window_);
        SDL_Rect usable{};
        if (disp != 0 && SDL_GetDisplayUsableBounds(disp, &usable)) {
            int curW = 0;
            int curH = 0;
            SDL_GetWindowSize(window_, &curW, &curH);
            int top = 0, left = 0, bottom = 0, right = 0;
            SDL_GetWindowBordersSize(window_, &top, &left, &bottom, &right);
            const int maxW = (usable.w > (left + right)) ? (usable.w - (left + right)) : usable.w;
            const int maxH = (usable.h > (top + bottom)) ? (usable.h - (top + bottom)) : usable.h;
            if (maxW > 0 && maxH > 0 && (curW > maxW || curH > maxH)) {
                const int clampedW = curW > maxW ? maxW : curW;
                const int clampedH = curH > maxH ? maxH : curH;
                SDL_SetWindowSize(window_, clampedW, clampedH);
                SDL_SetWindowPosition(window_,
                                      usable.x + left + (maxW - clampedW) / 2,
                                      usable.y + top + (maxH - clampedH) / 2);
            }
        }
    }
    RefreshWindowSizes();
    if (onResize_) {
        onResize_(width_, height_);
    }
    return true;
}

bool AppWindow::SetSize(int32_t width, int32_t height) {
    if (window_ == nullptr || width <= 0 || height <= 0) {
        return false;
    }
    if (fullscreen_) {
        return true;
    }
    if (!SDL_SetWindowSize(window_, width, height)) {
        return false;
    }
    RefreshWindowSizes();
    if (onResize_) {
        onResize_(width_, height_);
    }
    return true;
}

std::vector<std::pair<int32_t, int32_t>> AppWindow::EnumerateDisplayModes() const {
    std::vector<std::pair<int32_t, int32_t>> modes = {
        {800, 600},
        {1024, 768},
        {1280, 720},
        {1280, 1024},
        {1600, 900},
        {1920, 1080},
    };
    const auto addUnique = [&](int32_t w, int32_t h) {
        if (w < 640 || h < 480) return;
        for (const auto& m : modes) {
            if (m.first == w && m.second == h) return;
        }
        modes.emplace_back(w, h);
    };

    const SDL_DisplayID displayId = (window_ != nullptr)
                                        ? SDL_GetDisplayForWindow(window_)
                                        : SDL_GetPrimaryDisplay();
    if (displayId != 0) {
        if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(displayId)) {
            addUnique(desktop->w, desktop->h);
        }
        int count = 0;
        SDL_DisplayMode** sdlModes = SDL_GetFullscreenDisplayModes(displayId, &count);
        if (sdlModes != nullptr) {
            for (int i = 0; i < count; ++i) {
                if (sdlModes[i] != nullptr) {
                    addUnique(sdlModes[i]->w, sdlModes[i]->h);
                }
            }
            SDL_free(sdlModes);
        }
    }
    return modes;
}

void AppWindow::RefreshWindowSizes() {
    if (window_ == nullptr) {
        return;
    }
    int logicalW = 0;
    int logicalH = 0;
    if (SDL_GetWindowSize(window_, &logicalW, &logicalH) && logicalW > 0 && logicalH > 0) {
        width_ = logicalW;
        height_ = logicalH;
    }
    int pixW = 0;
    int pixH = 0;
    if (SDL_GetWindowSizeInPixels(window_, &pixW, &pixH) && pixW > 0 && pixH > 0) {
        pixelWidth_ = pixW;
        pixelHeight_ = pixH;
    } else {
        pixelWidth_ = width_;
        pixelHeight_ = height_;
    }
    fullscreen_ = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
}

void AppWindow::SetActivateCallback(ActivateCallback callback) {
    onActivate_ = std::move(callback);
}

void AppWindow::SetEventCallback(EventCallback callback) {
    onEvent_ = std::move(callback);
}

void AppWindow::SetResizeCallback(ResizeCallback callback) {
    onResize_ = std::move(callback);
}

} // namespace chrome::platform
