// ============================================================================
//  Skyggelund Saga / Fastgrundr — skyggelund-sensor-check
//
//  CLI/diagnostik for sensor-laget (sensors/): læser accelerometer-data fra
//  hardware (sensord via system-D-Bus, eller evdev) og streamer rå prøver +
//  generiske afledte mål (hældning, ryk, puls, rolighed) på stderr — så
//  Skyggelund Saga (eller hvilket som helst andet spil) kan bruge præcis de
//  data, scenarierne har brug for.
//
//  Brug:
//    skyggelund-sensor-check --selftest
//    skyggelund-sensor-check [--source auto|sensord|evdev|file:STI]
//                            [--device /dev/input/eventN] [--loop]
//                            [--duration SEK] [--print-hz HZ]
//
//  Selvtest kører syntetiske scenarier (ingen hardware nødvendig) og logger
//  "[sensor-selftest] OK ...". Live-kørsel logger én "[sensor] kilde=..."-linje
//  og så "[accel] ..." pr. print-interval samt "[sensor] slut ..." til sidst.
// ============================================================================
#include <sensors/sensors.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <signal.h>
#include <unistd.h>

namespace {

using skyggelund::sensors::AccelAnalytics;
using skyggelund::sensors::AccelSample;
using skyggelund::sensors::Frame;
using skyggelund::sensors::IAccelSource;

volatile sig_atomic_t g_stop = 0;
void onStop(int) { g_stop = 1; }

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[sensor][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

void usage() {
    std::fprintf(stderr,
                 "Brug:\n"
                 "  skyggelund-sensor-check --selftest\n"
                 "  skyggelund-sensor-check [--source auto|sensord|iio|evdev|file:STI]\n"
                 "                          [--device /dev/input/eventN] [--loop]\n"
                 "                          [--duration SEK (0 = uendeligt)] [--print-hz HZ]\n");
}

double nowSec() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

int main(int argc, char** argv) {
    std::string source = "auto";
    std::string device;
    double duration = 0.0;
    double printHz = 10.0;
    bool loop = false;
    bool selftest = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Mangler værdi for %s\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--selftest") selftest = true;
        else if (a == "--source") source = need("--source");
        else if (a == "--device") device = need("--device");
        else if (a == "--duration") duration = std::atof(need("--duration"));
        else if (a == "--print-hz") printHz = std::atof(need("--print-hz"));
        else if (a == "--loop") loop = true;
        else if (a == "--help" || a == "-h") { usage(); return 0; }
        else {
            std::fprintf(stderr, "Ukendt argument: %s\n", a.c_str());
            usage();
            return 2;
        }
    }

    if (selftest) {
        return skyggelund::sensors::runSelfTest() ? 0 : 1;
    }

    std::unique_ptr<IAccelSource> src;
    if (source == "auto") {
        src = skyggelund::sensors::makeAutoSource();
    } else if (source == "sensord") {
        src = skyggelund::sensors::makeSensordSource();
        if (src && !src->open()) { src->close(); src = nullptr; }
    } else if (source == "iio") {
        src = skyggelund::sensors::makeIioSource();
        if (src && !src->open()) { src->close(); src = nullptr; }
    } else if (source == "evdev") {
        src = skyggelund::sensors::makeEvdevSource(device);
        if (src && !src->open()) { src->close(); src = nullptr; }
    } else if (source.rfind("file:", 0) == 0) {
        src = skyggelund::sensors::makeFileSource(source.substr(5), loop);
        if (src && !src->open()) { src->close(); src = nullptr; }
    } else {
        std::fprintf(stderr, "Ukendt --source: %s (auto|sensord|iio|evdev|file:STI)\n", source.c_str());
        return 2;
    }

    if (!src) {
        log("FATAL", "ingen sensor-kilde tilgængelig (prøvede sensord + iio + evdev)");
        return 2;
    }
    log("INFO", "kilde=" + src->name() + " detalje=" + src->detail());

    ::signal(SIGTERM, onStop);
    ::signal(SIGINT, onStop);

    AccelAnalytics analytics;
    const double start = nowSec();
    unsigned long long n = 0;
    double magSum = 0.0;
    const unsigned long long printEvery =
        printHz > 0.0 ? static_cast<unsigned long long>(std::max(1.0, 50.0 / printHz)) : 1;

    while (!g_stop) {
        if (duration > 0.0 && nowSec() - start >= duration) break;
        AccelSample s{};
        if (!src->read(s, 100)) {
            if (duration <= 0.0 && src->name() != "file") {
                // timeout uden data — fortsæt (kilden lever stadig)
                continue;
            }
            if (src->name() == "file" && !loop) break;  // EOF på fil uden loop
            continue;
        }
        const Frame f = analytics.push(s);
        ++n;
        magSum += f.mag;
        if (n % printEvery == 0 || n == 1) {
            std::fprintf(stderr,
                         "[accel] n=%llu t=%.3f x=%.3f y=%.3f z=%.3f mag=%.3f roll=%.1f pitch=%.1f "
                         "lin=%.3f ryk=%.1f shake=%.2f shakeAntal=%u bpm=%.0f konf=%.2f ro=%.2f\n",
                         n, f.t, f.x, f.y, f.z, f.mag, f.rollDeg, f.pitchDeg, f.lin, f.jerk,
                         f.shakePeak, f.shakeCount, f.bpm, f.bpmConf, f.calm);
            std::fflush(stderr);
        }
    }

    src->close();
    const double secs = nowSec() - start;
    char m[256];
    std::snprintf(m, sizeof m,
                  "slut samples=%llu sekunder=%.1f gennemsnitlig_mag=%.3f kilde=%s",
                  n, secs, n > 0 ? magSum / static_cast<double>(n) : 0.0, src->name().c_str());
    log("INFO", m);
    return 0;
}
