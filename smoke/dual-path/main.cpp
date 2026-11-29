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
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

namespace {

constexpr int kWindowWidth = 540;   // portræt-format (vertikalt)
constexpr int kWindowHeight = 960;
constexpr int kTargetFps = 60;
constexpr int kCharSize = 64;

// Dyb, jordbrun — fundamentet i Skyggelund
constexpr std::uint8_t kEarthBrownR = 50, kEarthBrownG = 32, kEarthBrownB = 22;
// Blød, lysende grøn — Magikerdrengen
constexpr std::uint8_t kMagikerR = 140, kMagikerG = 220, kMagikerB = 140;
// Varm rav — Rangerrpigen
constexpr std::uint8_t kRangerR = 232, kRangerG = 196, kRangerB = 106;
// Mørk kant — "gode skygger" der beskytter Skyggelund mod omverdenen
constexpr std::uint8_t kShadowR = 20, kShadowG = 12, kShadowB = 8;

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

// Loopback-selvhjælpstest: de to roller (Magikerdrengen og Rangerrpigen)
// synkroniserer over 127.0.0.1 på samme enhed — ingen ekstern server og ingen
// bred lyttning. Kører i isoleret child, så en fejl aldrig når selve testen.
bool loopbackSelfTest() {
    log("INFO", "Loopback-selvhjælpstest: magiker <-> ranger over 127.0.0.1 ...");
    const pid_t pid = fork();
    if (pid < 0) {
        log("WARN", std::string("fork til loopback fejlede: ") + std::strerror(errno));
        return false;
    }
    if (pid == 0) {
        // ---- child: to roller = to sockets på loopback ----
        const int srv = socket(AF_INET, SOCK_STREAM, 0);
        if (srv < 0) _exit(2);
        int one = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // kun loopback
        addr.sin_port = 0;                               // vilkårlig fri port
        if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) _exit(3);
        if (listen(srv, 1) != 0) _exit(4);
        socklen_t alen = sizeof(addr);
        getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen);
        const int cli = socket(AF_INET, SOCK_STREAM, 0);
        if (cli < 0 || connect(cli, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
            _exit(5);
        const int acc = accept(srv, nullptr, nullptr);
        if (acc < 0) _exit(6);

        const Uint32 t0 = SDL_GetTicks();
        const char* msg = "skygge-lys:magiker->ranger";
        if (send(cli, msg, std::strlen(msg), 0) < 0) _exit(7);
        char buf[128] = {0};
        if (recv(acc, buf, sizeof(buf) - 1, 0) <= 0) _exit(8);
        const char* reply = "sti-fundet:ranger->magiker";
        if (send(acc, reply, std::strlen(reply), 0) < 0) _exit(9);
        char buf2[128] = {0};
        const ssize_t n2 = recv(cli, buf2, sizeof(buf2) - 1, 0);
        const Uint32 ms = SDL_GetTicks() - t0;
        if (n2 <= 0 || std::string(buf2) != reply) _exit(10);
        std::fprintf(stderr, "[dual-path][INFO] [loopback] modtaget: %s | svar: %s\n", buf, buf2);
        close(cli);
        close(acc);
        close(srv);
        std::fprintf(stderr, "[dual-path][INFO] [loopback-sync] OK round-trip=%ums roller=magiker,ranger\n",
                     static_cast<unsigned>(ms));
        _exit(0);
    }
    // ---- parent ----
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        log("WARN", "[loopback-sync] FEJL — waitpid fejlede");
        return false;
    }
    if (WIFSIGNALED(status)) {
        log("WARN", "[loopback-sync] FEJL — child crashede (signal " + std::to_string(WTERMSIG(status)) + ")");
        return false;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    log("WARN", "[loopback-sync] FEJL — child exit " + std::to_string(WEXITSTATUS(status)));
    return false;
}

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
    log("INFO", "Skyggelund Saga — Dual-Path røgtest starter (C++17, SDL2)");

    // a) Sonde først — før parent selv initialiserer SDL
    probeHardwareRenderer();

    // Loopback-selvhjælpstest (to roller på samme enhed)
    loopbackSelfTest();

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

    // To spillere på SAMME skærm: Magikerdrengen (venstre halvdel) og
    // Rangerrpigen (højre halvdel) — så samarbejdet kan testes på én enhed.
    SDL_Rect magikerRect{kWindowWidth / 4 - kCharSize / 2,
                         kWindowHeight / 2 - kCharSize / 2, kCharSize, kCharSize};
    SDL_Rect rangerRect{3 * kWindowWidth / 4 - kCharSize / 2,
                        kWindowHeight / 2 - kCharSize / 2, kCharSize, kCharSize};
    log("INFO",
        "[twoplayer] OK samme-skærm tilstand: magiker=venstre halvdel, ranger=højre halvdel");

    SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_BLEND);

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
                    // Venstre halvdel styrer magikeren, højre halvdel rangeren
                    SDL_Rect& active = (px < surface->w / 2) ? magikerRect : rangerRect;
                    active.x = clampInt(px - active.w / 2, 0, surface->w - active.w);
                    active.y = clampInt(py - active.h / 2, 0, surface->h - active.h);
                    break;
                }
                case SDL_MOUSEBUTTONDOWN:
                case SDL_MOUSEMOTION:
                    // Mus-fallback så røgtesten også kan køres på desktop
                    if (event.type == SDL_MOUSEBUTTONDOWN ||
                        (event.motion.state & SDL_BUTTON_LMASK) != 0) {
                        SDL_Rect& active =
                            (event.motion.x < surface->w / 2) ? magikerRect : rangerRect;
                        active.x = clampInt(event.motion.x - active.w / 2, 0, surface->w - active.w);
                        active.y = clampInt(event.motion.y - active.h / 2, 0, surface->h - active.h);
                    }
                    break;
                case SDL_WINDOWEVENT:
                    if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                        surface = SDL_GetWindowSurface(window);  // genhent ved resize
                        SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_BLEND);
                    }
                    break;
                default:
                    break;
            }
        }

        // Tegn: dyb jordbrun baggrund, beskyttende skyggeram ("gode skygger")
        // og de to prototype-karakterer — bløde, flade felter, ingen rystelser
        SDL_FillRect(surface, nullptr,
                     SDL_MapRGB(surface->format, kEarthBrownR, kEarthBrownG, kEarthBrownB));
        const Uint32 shadow = SDL_MapRGBA(surface->format, kShadowR, kShadowG, kShadowB, 90);
        const int frame = 24;
        const SDL_Rect top{0, 0, surface->w, frame};
        const SDL_Rect bottom{0, surface->h - frame, surface->w, frame};
        const SDL_Rect left{0, 0, frame, surface->h};
        const SDL_Rect right{surface->w - frame, 0, frame, surface->h};
        SDL_FillRect(surface, &top, shadow);
        SDL_FillRect(surface, &bottom, shadow);
        SDL_FillRect(surface, &left, shadow);
        SDL_FillRect(surface, &right, shadow);
        SDL_FillRect(surface, &magikerRect,
                     SDL_MapRGB(surface->format, kMagikerR, kMagikerG, kMagikerB));
        SDL_FillRect(surface, &rangerRect,
                     SDL_MapRGB(surface->format, kRangerR, kRangerG, kRangerB));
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
