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
//  PLUS: to kompasnåle fra sensor-fusionen — rå nordretning (orange) og
//  stabiliseret nordretning (cyan). Bløde, flade felter — ingen ryst/effekter.
// ============================================================================

#include <SDL.h>
#ifdef SKYGGELUND_HAS_SENSORS
#include <sensors/sensors.hpp>
#endif

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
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
// Blød, lysende grøn — prototype-karakteren
constexpr std::uint8_t kCharR = 140, kCharG = 220, kCharB = 140;
// Kompasnåle: rå nordretning (varm orange) og stabiliseret nordretning (kølig cyan)
constexpr std::uint8_t kRawNeedleR = 235, kRawNeedleG = 150, kRawNeedleB = 60;
constexpr std::uint8_t kStabNeedleR = 90, kStabNeedleG = 205, kStabNeedleB = 235;
// Kompasskive øverst på skærmen
constexpr int kCompassCx = kWindowWidth / 2;
constexpr int kCompassCy = kWindowHeight / 5;
constexpr int kCompassR = 90;

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[dual-path][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Tykk, blød linje på SDL_Surface (små felter langs linjen — ingen effekter).
void drawThickLine(SDL_Surface* s, int x0, int y0, int x1, int y1, int w,
                   std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    const std::uint32_t color = SDL_MapRGB(s->format, r, g, b);
    const double dx = x1 - x0, dy = y1 - y0;
    const double len = std::sqrt(dx * dx + dy * dy);
    const int steps = std::max(1, static_cast<int>(len));
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        const int x = x0 + static_cast<int>(dx * t);
        const int y = y0 + static_cast<int>(dy * t);
        SDL_Rect p{x - w / 2, y - w / 2, w, w};
        SDL_FillRect(s, &p, color);
    }
}

// Tegn én kompasnål: headingDeg=0 er nord (op på skærmen), voksende med uret.
void drawNeedle(SDL_Surface* s, double headingDeg, double length, int width,
                std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    const double rad = headingDeg * 3.14159265358979323846 / 180.0;
    const int ex = kCompassCx + static_cast<int>(std::sin(rad) * length);
    const int ey = kCompassCy - static_cast<int>(std::cos(rad) * length);
    drawThickLine(s, kCompassCx, kCompassCy, ex, ey, width, r, g, b);
}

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

    SDL_Rect charRect{kWindowWidth / 2 - kCharSize / 2,
                      kWindowHeight / 2 - kCharSize / 2, kCharSize, kCharSize};

    // Sensor-fusion til kompasnålene (rå + stabiliseret nord). Hvis kilderne ikke
    // kan åbnes, kører røgtesten videre uden nåle — aldrig fatal.
    bool compassOn = false;
#ifdef SKYGGELUND_HAS_SENSORS
    std::unique_ptr<skyggelund::sensors::IAccelSource> accelSrc;
    std::unique_ptr<skyggelund::sensors::IMagSource> magSrc;
    // Nål-konvention i biblioteket er atan2(-x, y) (vinkel fra skærm-top med uret).
    // Den eneste enheds-afhængige konstant er rotationen mellem sensor-aksene og
    // skærmen om den lodrette akse — kalibrér én gang pr. enhed:
    //   peg telefonens top mod magnetisk nord, læs "heading=" i [kompas]-loggen,
    //   kør så med SKYGGELUND_HEADING_OFFSET=<360 - heading>.
    skyggelund::sensors::SensorFusion::Config fusionCfg;
    if (const char* env = std::getenv("SKYGGELUND_HEADING_OFFSET"))
        fusionCfg.headingOffsetDeg = std::atof(env);
    fusionCfg.headingTauSec = 0.1;  // skarpere nål (mindre efterslæb ved rotation)
    log("INFO", "kompas offset=" + std::to_string(fusionCfg.headingOffsetDeg) +
                    " (kalibrér: top mod nord → SKYGGELUND_HEADING_OFFSET=360-heading)");
    skyggelund::sensors::SensorFusion fusion(fusionCfg);
    if (auto a = skyggelund::sensors::makeAutoSource()) {
        if (a->open()) {
            accelSrc = std::move(a);
            if (auto m = skyggelund::sensors::makeAutoMagSource()) {
                if (m->open()) {
                    magSrc = std::move(m);
                    compassOn = true;
                    log("INFO", "kompas aktiveret: kilde=" + accelSrc->name() + "+" +
                                    magSrc->name() + " (rå + stabiliseret nål)");
                }
            }
        }
    }
    if (!compassOn) log("WARN", "ingen sensorkilder — kompasnåle slået fra (ikke fatal)");
#endif
    double lastCompassLog = 0.0;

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

        // Sensor-fusion: læs ikke-blokerende og fod analytics (pacing i read-kaldet)
#ifdef SKYGGELUND_HAS_SENSORS
        if (compassOn) {
            skyggelund::sensors::AccelSample a{};
            if (accelSrc->read(a, 0)) fusion.pushAccel(a);
            skyggelund::sensors::MagSample m{};
            if (magSrc->read(m, 0)) fusion.pushMag(m);
        }
#endif

        // Tegn: dyb jordbrun baggrund + prototype-karakter — bløde, flade felter,
        // ingen effekter der kan ryste skærmen
        SDL_FillRect(surface, nullptr,
                     SDL_MapRGB(surface->format, kEarthBrownR, kEarthBrownG, kEarthBrownB));
        SDL_FillRect(surface, &charRect, SDL_MapRGB(surface->format, kCharR, kCharG, kCharB));
#ifdef SKYGGELUND_HAS_SENSORS
        if (compassOn && fusion.frame().headingValid) {
            // Kompasskive (mørk) + to nåle. NB: nålene viser MAGNETISK nord
            // (ikke justeret for misvisning — det kan spillet lægge til).
            SDL_Rect disc{kCompassCx - kCompassR, kCompassCy - kCompassR, kCompassR * 2,
                          kCompassR * 2};
            SDL_FillRect(surface, &disc,
                         SDL_MapRGB(surface->format, 38, 26, 18));
            // Rå nål (orange) er kun gyldig når telefonen ligger flad — ellers
            // tegnes kun en prik (planen x-y står lodret og giver ingen mening).
            const bool flat = std::fabs(fusion.frame().pitchDeg) < 25.0 &&
                              std::fabs(fusion.frame().rollDeg) < 25.0;
            if (flat) {
                drawNeedle(surface, fusion.frame().mag.headingDeg, kCompassR - 12, 10,
                           kRawNeedleR, kRawNeedleG, kRawNeedleB);
            } else {
                SDL_Rect dot{kCompassCx - 5, kCompassCy + kCompassR - 16, 10, 10};
                SDL_FillRect(surface, &dot,
                             SDL_MapRGB(surface->format, kRawNeedleR, kRawNeedleG, kRawNeedleB));
            }
            // Stabiliseret nål (cyan): tilt-kompenseret og opdateret ved ALLE
            // orienteringer — nålen bliver hængende i verdensretningen (nord),
            // også når telefonen drejes rundt eller holdes oprejst.
            drawNeedle(surface, fusion.frame().headingDeg, kCompassR - 34, 7,
                       kStabNeedleR, kStabNeedleG, kStabNeedleB);
            SDL_Rect hub{kCompassCx - 6, kCompassCy - 6, 12, 12};
            SDL_FillRect(surface, &hub, SDL_MapRGB(surface->format, 220, 220, 210));
            const double now = SDL_GetTicks() / 1000.0;
            if (now - lastCompassLog >= 2.0) {
                lastCompassLog = now;
                log("INFO", "[kompas] raa=" + std::to_string(fusion.frame().mag.headingDeg) +
                                " stabil=" + std::to_string(fusion.frame().headingDeg) +
                                " roll=" + std::to_string(fusion.frame().rollDeg) +
                                " pitch=" + std::to_string(fusion.frame().pitchDeg) +
                                (flat ? " (flad: raa gyldig)" : " (ikke flad: raa ugyldig)") +
                                " [magnetisk nord]");
            }
        }
#endif
        SDL_UpdateWindowSurface(window);  // præsentation via wl_shm — ingen GPU

        // Begræns til 60 FPS
        const std::uint64_t elapsed = SDL_GetPerformanceCounter() - frameStart;
        if (elapsed < frameTicks) {
            const auto ms = static_cast<Uint32>((frameTicks - elapsed) * 1000 / perfFreq);
            if (ms > 0) SDL_Delay(ms);
        }
    }

#ifdef SKYGGELUND_HAS_SENSORS
    if (accelSrc) accelSrc->close();
    if (magSrc) magSrc->close();
#endif
    SDL_DestroyWindow(window);
    SDL_Quit();
    log("INFO", "Røgtest afsluttet stabilt — ingen crash");
    return 0;
}
