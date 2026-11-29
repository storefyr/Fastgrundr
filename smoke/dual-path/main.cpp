// ============================================================================
//  Skyggelund Saga — "Dual-Path røgtest" (smoke test) for Fastgrundr
//  Mål: aarch64-linux-gnu, Jolla Phone 2026, Wayland (wl_shm), SDL2, C++17
//
//  SOP "Fastgrundr-filteret" — vil denne løsning crashe på en
//  software-renderet aarch64/Wayland-enhed? Hvis ja: forkast, find stabil vej.
//
//  Dual-path logik:
//    a) Hardware-accelereret renderer (OpenGL/EGL) *sonderes* i en isoleret
//       child-proces, så et ustabilt GPU-driver-crash aldrig kan crashe selve
//       røgtesten. Resultatet logges (ok / NULL / crash-signal).
//    b) Selve vinduet kører ALTID på den obligatoriske software-sti:
//       SDL_Surface + SDL_UpdateWindowSurface() — på Wayland præsenteres
//       pixels gennem wl_shm, helt uden GPU.
//       NB: Hvis SDL_CreateRenderer nogensinde benyttes på denne mål-enhed,
//       SKAL flaget SDL_RENDERER_SOFTWARE anvendes (verificeres i proben).
//
//  Visuelt: portræt-vindue, dyb jordbrun baggrund (Skyggelunds fundament),
//  én farvet rektangel (prototype-karakter) der flyttes via berøring
//  (mus understøttes som desktop-fallback). Stabilt 60 FPS game-loop.
// ============================================================================

#include <SDL.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr int kWindowWidth = 540;   // portræt-format (vertikalt)
constexpr int kWindowHeight = 960;
constexpr int kTargetFps = 60;
constexpr int kCharSize = 64;

// Dyb, jordbrun — fundamentet i Skyggelund
constexpr std::uint8_t kEarthBrownR = 50, kEarthBrownG = 32, kEarthBrownB = 22;
// Blød, lysende grøn — prototype-karakteren
constexpr std::uint8_t kCharR = 140, kCharG = 220, kCharB = 140;

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[dual-path][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Exit-koder for probe-child-processen
enum ProbeExit : int {
    kProbeOk = 0,       // hardware-renderer virkede
    kProbeNoAccel = 3,  // SDL_CreateRenderer(ACCELERATED) returnerede NULL
    kProbeInitFail = 4  // SDL/vindue kunne ikke initialiseres i child
};

// a) Hardware-sondering (OpenGL/EGL) i isoleret child — et crash her når
//    aldrig parent, som kun aflæser exit-status/signalet.
bool probeHardwareRenderer() {
    log("INFO", "Sonderer hardware-renderer (OpenGL/EGL) i isoleret child-proces...");
    const pid_t pid = fork();
    if (pid < 0) {
        log("WARN", std::string("fork() fejlede: ") + std::strerror(errno) +
                        " — antager ingen hardware-sti");
        return false;
    }
    if (pid == 0) {
        // ---- child: denne proces MÅ gerne crashe; parent håndterer det ----
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "[probe] SDL_Init fejlede: %s\n", SDL_GetError());
            _exit(kProbeInitFail);
        }
        SDL_Window* w = SDL_CreateWindow("probe", 0, 0, 64, 64, SDL_WINDOW_HIDDEN);
        if (w == nullptr) {
            std::fprintf(stderr, "[probe] vindue fejlede: %s\n", SDL_GetError());
            SDL_Quit();
            _exit(kProbeInitFail);
        }
        const int n = SDL_GetNumRenderDrivers();
        for (int i = 0; i < n; ++i) {
            SDL_RendererInfo info;
            if (SDL_GetRenderDriverInfo(i, &info) == 0)
                std::fprintf(stderr, "[probe] render-driver %d: %s (flags=0x%x)\n",
                             i, info.name, info.flags);
        }
        SDL_Renderer* r =
            SDL_CreateRenderer(w, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (r == nullptr) {
            std::fprintf(stderr, "[probe] ACCELERATED renderer NULL: %s\n", SDL_GetError());
            // Software-rendereren skal altid virke — SDL_RENDERER_SOFTWARE er
            // det ENESTE tilladte SDL_CreateRenderer-flag på denne mål-enhed.
            SDL_Renderer* sw = SDL_CreateRenderer(w, -1, SDL_RENDERER_SOFTWARE);
            if (sw != nullptr) {
                SDL_RendererInfo swInfo;
                SDL_GetRendererInfo(sw, &swInfo);
                std::fprintf(stderr, "[probe] software-renderer OK: %s\n", swInfo.name);
                SDL_DestroyRenderer(sw);
            }
            SDL_DestroyWindow(w);
            SDL_Quit();
            _exit(kProbeNoAccel);
        }
        SDL_RendererInfo info;
        SDL_GetRendererInfo(r, &info);
        std::fprintf(stderr, "[probe] hardware-renderer OK: %s (flags=0x%x)\n", info.name,
                     info.flags);
        SDL_SetRenderDrawColor(r, 0, 0, 0, SDL_ALPHA_OPAQUE);
        SDL_RenderClear(r);
        SDL_RenderPresent(r);
        SDL_DestroyRenderer(r);
        SDL_DestroyWindow(w);
        SDL_Quit();
        _exit(kProbeOk);
    }
    // ---- parent ----
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        log("WARN", "waitpid() fejlede — antager ingen hardware-sti");
        return false;
    }
    if (WIFSIGNALED(status)) {
        log("WARN", "Hardware-sondering CRASHEDE i GPU-driver (signal " +
                        std::to_string(WTERMSIG(status)) +
                        ") — hardware-sti forkastet, software-fallback bruges");
        return false;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == kProbeOk) {
        log("INFO", "Hardware-renderer (OpenGL/EGL) tilgængelig — røgtesten kører "
                    "alligevel på software-stien af stabilitetshensyn");
        return true;
    }
    log("WARN", "Hardware-renderer ikke tilgængelig — obligatorisk software-fallback "
                "(SDL_Surface/wl_shm) aktiveres");
    return false;
}

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
    log("INFO", "Skyggelund Saga — Dual-Path røgtest starter (C++17, SDL2)");

    // a) Sonde først — før parent selv initialiserer SDL
    probeHardwareRenderer();

    // Sikr Wayland når vi kører under en Wayland-session (Jolla Phone 2026).
    // På rene X11/Windows-maskiner vælger SDL ellers deres egen driver.
    if (std::getenv("WAYLAND_DISPLAY") != nullptr)
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "wayland");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        log("FATAL", std::string("SDL_Init fejlede: ") + SDL_GetError());
        return 1;
    }
    const char* driver = SDL_GetCurrentVideoDriver();
    log("INFO", std::string("Video-driver: ") + (driver != nullptr ? driver : "(ingen)") +
                    " — forventet på målet: wayland");

    // b) Portræt-vindue, klargjort til software-rendering
    SDL_Window* window = SDL_CreateWindow("Skyggelund Saga — Dual-Path røgtest",
                                          SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                          kWindowWidth, kWindowHeight, SDL_WINDOW_SHOWN);
    if (window == nullptr) {
        log("FATAL", std::string("SDL_CreateWindow fejlede: ") + SDL_GetError());
        SDL_Quit();
        return 1;
    }

    // Software-sti: SDL_Surface + SDL_UpdateWindowSurface (wl_shm på Wayland)
    SDL_Surface* surface = SDL_GetWindowSurface(window);
    if (surface == nullptr) {
        log("FATAL", std::string("SDL_GetWindowSurface fejlede: ") + SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    SDL_Rect charRect{kWindowWidth / 2 - kCharSize / 2,
                      kWindowHeight / 2 - kCharSize / 2, kCharSize, kCharSize};

    // Stabilt 60 FPS game-loop
    const std::uint64_t perfFreq = SDL_GetPerformanceFrequency();
    const std::uint64_t frameTicks = perfFreq / kTargetFps;

    bool running = true;
    while (running) {
        const std::uint64_t frameStart = SDL_GetPerformanceCounter();

        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
                case SDL_QUIT:
                    running = false;
                    break;
                case SDL_FINGERDOWN:
                case SDL_FINGERMOTION: {
                    // Berøringskoordinater er normaliserede [0..1]
                    const int px = static_cast<int>(event.tfinger.x * surface->w);
                    const int py = static_cast<int>(event.tfinger.y * surface->h);
                    charRect.x = clampInt(px - charRect.w / 2, 0, surface->w - charRect.w);
                    charRect.y = clampInt(py - charRect.h / 2, 0, surface->h - charRect.h);
                    break;
                }
                case SDL_MOUSEBUTTONDOWN:
                case SDL_MOUSEMOTION:
                    // Mus-fallback så røgtesten også kan køres på desktop
                    if (event.type == SDL_MOUSEBUTTONDOWN ||
                        (event.motion.state & SDL_BUTTON_LMASK) != 0) {
                        charRect.x =
                            clampInt(event.motion.x - charRect.w / 2, 0, surface->w - charRect.w);
                        charRect.y =
                            clampInt(event.motion.y - charRect.h / 2, 0, surface->h - charRect.h);
                    }
                    break;
                case SDL_WINDOWEVENT:
                    if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                        surface = SDL_GetWindowSurface(window);  // genhent ved resize
                    break;
                default:
                    break;
            }
        }

        // Tegn: dyb jordbrun baggrund + prototype-karakter — bløde, flade felter,
        // ingen effekter der kan ryste skærmen
        SDL_FillRect(surface, nullptr,
                     SDL_MapRGB(surface->format, kEarthBrownR, kEarthBrownG, kEarthBrownB));
        SDL_FillRect(surface, &charRect, SDL_MapRGB(surface->format, kCharR, kCharG, kCharB));
        SDL_UpdateWindowSurface(window);  // præsentation via wl_shm — ingen GPU

        // Begræns til 60 FPS
        const std::uint64_t elapsed = SDL_GetPerformanceCounter() - frameStart;
        if (elapsed < frameTicks) {
            const auto ms = static_cast<Uint32>((frameTicks - elapsed) * 1000 / perfFreq);
            if (ms > 0) SDL_Delay(ms);
        }
    }

    SDL_DestroyWindow(window);
    SDL_Quit();
    log("INFO", "Røgtest afsluttet stabilt — ingen crash");
    return 0;
}
