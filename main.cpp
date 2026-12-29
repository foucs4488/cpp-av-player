#include "media.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::duration<double>;

namespace {
struct SDLGuard { ~SDLGuard() { SDL_Quit(); } };
void require(bool ok) { if (!ok) throw std::runtime_error(SDL_GetError()); }

class Screen {
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window{nullptr, SDL_DestroyWindow};
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer{nullptr, SDL_DestroyRenderer};
    std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
    int w = 0, h = 0;
public:
    explicit Screen(bool hidden) {
        window.reset(SDL_CreateWindow("AV Player", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            hidden ? 320 : 960, hidden ? 180 : 540,
            SDL_WINDOW_RESIZABLE | (hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN)));
        require(bool(window));
        if (!hidden) renderer.reset(SDL_CreateRenderer(window.get(), -1, SDL_RENDERER_ACCELERATED));
        if (!renderer) renderer.reset(SDL_CreateRenderer(window.get(), -1, SDL_RENDERER_SOFTWARE));
        require(bool(renderer));
    }
    double progressHit(int x, int y) const {
        int width, height;
        SDL_GetWindowSize(window.get(), &width, &height);
        if (y < height - 24) return -1.0;
        return std::clamp(double(x) / std::max(1, width), 0.0, 1.0);
    }
    void upload(const Picture& f) {
        if (!texture || w != f.width || h != f.height) {
            w = f.width;
            h = f.height;
            texture.reset(SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STREAMING, w, h));
            require(bool(texture));
        }
        require(!SDL_UpdateTexture(texture.get(), nullptr, f.pixels.data(), f.stride));
    }
    void draw(double pos, double duration, bool paused) {
        auto* r = renderer.get();
        int x, y;
        require(!SDL_GetRendererOutputSize(r, &x, &y));
        SDL_SetRenderDrawColor(r, 18, 22, 29, 255);
        SDL_RenderClear(r);
        if (texture && x > 0 && y > 8) {
            const double scale = std::min(double(x) / w, double(y - 8) / h);
            const int dw = std::max(1, int(w * scale)), dh = std::max(1, int(h * scale));
            SDL_Rect rect{(x - dw) / 2, (y - 8 - dh) / 2, dw, dh};
            require(!SDL_RenderCopy(r, texture.get(), nullptr, &rect));
        }
        if (duration > 0) {
            SDL_SetRenderDrawColor(r, 60, 68, 79, 255);
            SDL_Rect bar{0, y - 8, x, 8};
            SDL_RenderFillRect(r, &bar);
            bar.w = int(std::clamp(pos / duration, 0.0, 1.0) * x);
            SDL_SetRenderDrawColor(r, paused ? 245 : 30, 192, 170, 255);
            SDL_RenderFillRect(r, &bar);
        }
        SDL_RenderPresent(r);
        char title[150];
        std::snprintf(title, sizeof title, "%s   %02d:%02d / %02d:%02d   |   Space: pause   Left/Right: seek   Esc: quit",
            paused ? "Paused" : "AV Player", int(pos) / 60, int(pos) % 60, int(duration) / 60, int(duration) % 60);
        SDL_SetWindowTitle(window.get(), title);
    }
};
}

int main(int argc, char** argv) try {
    bool hidden = false, exercise = false;
    const char* file = nullptr;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--headless") hidden = true;
        else if (arg == "--exercise-controls") exercise = true;
        else if (!file && arg.rfind("--", 0) != 0) file = argv[i];
        else throw std::runtime_error("Unknown argument");
    }
    if (!file || (exercise && !hidden)) {
        std::cerr << "Usage: av_player [--headless [--exercise-controls]] FILE\n";
        return 2;
    }
    SDL_SetMainReady();
    if (hidden) {
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
        SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
        // SDL2 兼容层可能由 SDL3 提供。
        SDL_setenv("SDL_VIDEO_DRIVER", "dummy", 1);
        SDL_setenv("SDL_AUDIO_DRIVER", "dummy", 1);
    }
    require(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER));
    SDLGuard guard;
    Screen screen(hidden);
    Playback media(file);
    media.start(0, false);
    const auto began = Clock::now();
    auto anchor = began, last_draw = began - std::chrono::seconds(1);
    double pos = 0, base = 0;
    bool paused = false, quit = false;
    int shown = 0, pauses = 0, seeks = 0, step = 0;
    auto seek = [&](double target) {
        if (media.duration <= 0) return;
        target = std::clamp(target, 0.0, std::max(0.0, media.duration - 0.1));
        media.start(target, paused);
        // 暂停时保留最后一帧。新画面在用户继续播放后替换旧纹理。
        base = pos = target;
        anchor = Clock::now();
        ++seeks;
    };
    while (!quit) {
        // 测试通过同一条 SDL 事件路径执行暂停、继续及进度跳转。
        if (exercise && step < 3 && Seconds(Clock::now() - began).count() >= 0.12 * (step + 1)) {
            SDL_Event fake{};
            fake.type = SDL_KEYDOWN;
            fake.key.keysym.sym = ++step < 3 ? SDLK_SPACE : SDLK_RIGHT;
            require(SDL_PushEvent(&fake) == 1);
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) quit = true;
            if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                const double hit = screen.progressHit(ev.button.x, ev.button.y);
                if (hit >= 0) seek(media.duration * hit);
            }
            if (ev.type != SDL_KEYDOWN || ev.key.repeat) continue;
            switch (ev.key.keysym.sym) {
            case SDLK_ESCAPE: quit = true; break;
            case SDLK_SPACE:
                paused = !paused;
                media.pause(paused);
                if (paused) ++pauses;
                base = pos;
                anchor = Clock::now();
                break;
            case SDLK_LEFT: seek(pos - 5); break;
            case SDLK_RIGHT: seek(pos + 5); break;
            case SDLK_HOME: seek(0); break;
            }
        }
        if (quit) break;
        bool redraw = false;
        if (!paused) {
            const double fallback = base + Seconds(Clock::now() - anchor).count();
            pos = std::max(pos, media.clock(fallback));
            Picture picture;
            if (media.next(pos, picture)) {
                screen.upload(picture);
                redraw = true;
                ++shown;
            }
        }
        if (redraw || Seconds(Clock::now() - last_draw).count() > 0.1) {
            screen.draw(pos, media.duration, paused);
            last_draw = Clock::now();
        }
        if (!paused && media.done()) break;
        SDL_Delay(2);
    }
    if (!quit) {
        media.join();
        if (!media.decoded && !media.samples) throw std::runtime_error("No decoded frames");
        std::cout << "decoded=" << media.decoded << " shown=" << shown
                  << " samples=" << media.samples << " queue_peak=" << media.peak
                  << " pauses=" << pauses << " seeks=" << seeks
                  << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                         Clock::now() - began).count() << '\n';
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Playback failed: " << e.what() << '\n';
    return 1;
}

