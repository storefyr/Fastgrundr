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
//    skyggelund-sensor-check [--mag] [--source auto|sensord|iio|evdev|file:STI]
//                            [--device /dev/input/eventN] [--loop]
//                            [--duration SEK] [--print-hz HZ]
//
//  --mag vælger magnetometer (kompas, rå værdier) i stedet for accelerometer.
//  Selvtest kører syntetiske scenarier (ingen hardware nødvendig) og logger
//  "[sensor-selftest] OK ...". Live-kørsel logger én "[sensor] kilde=..."-linje
//  og så "[accel] ..." / "[mag] ..." pr. print-interval samt "[sensor] slut ...".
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
using skyggelund::sensors::IMagSource;
using skyggelund::sensors::MagAnalytics;
using skyggelund::sensors::MagSample;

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
                 "  skyggelund-sensor-check [--mag|--fusion] [--source auto|sensord|iio|evdev|file:STI]\n"
                 "                          [--mag-source auto|sensord|iio|file:STI] [--device /dev/input/eventN] [--loop]\n"
                 "                          [--duration SEK (0 = uendeligt)] [--print-hz HZ]\n"
                 "  --mag = magnetometer (rå værdier); --fusion = accel+mag fusion (stabil heading + rå)\n");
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
    bool mag = false;
    bool fusion = false;
    std::string magSource;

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
        else if (a == "--mag") mag = true;
        else if (a == "--fusion") fusion = true;
        else if (a == "--mag-source") magSource = need("--mag-source");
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

    ::signal(SIGTERM, onStop);
    ::signal(SIGINT, onStop);

    if (fusion) {
        // Sensor-fusion: accel-kilde (--source) + mag-kilde (--mag-source, default auto).
        std::unique_ptr<IAccelSource> asrc;
        if (source == "auto") asrc = skyggelund::sensors::makeAutoSource();
        else if (source == "sensord") { asrc = skyggelund::sensors::makeSensordSource(); if (asrc && !asrc->open()) { asrc->close(); asrc = nullptr; } }
        else if (source == "iio") { asrc = skyggelund::sensors::makeIioSource(); if (asrc && !asrc->open()) { asrc->close(); asrc = nullptr; } }
        else if (source == "evdev") { asrc = skyggelund::sensors::makeEvdevSource(device); if (asrc && !asrc->open()) { asrc->close(); asrc = nullptr; } }
        else if (source.rfind("file:", 0) == 0) { asrc = skyggelund::sensors::makeFileSource(source.substr(5), loop); if (asrc && !asrc->open()) { asrc->close(); asrc = nullptr; } }
        else { std::fprintf(stderr, "Ukendt --source: %s\n", source.c_str()); return 2; }
        const std::string ms = magSource.empty() ? "auto" : magSource;
        std::unique_ptr<IMagSource> msrc;
        if (ms == "auto") msrc = skyggelund::sensors::makeAutoMagSource();
        else if (ms == "sensord") { msrc = skyggelund::sensors::makeSensordMagSource(); if (msrc && !msrc->open()) { msrc->close(); msrc = nullptr; } }
        else if (ms == "iio") { msrc = skyggelund::sensors::makeIioMagSource(); if (msrc && !msrc->open()) { msrc->close(); msrc = nullptr; } }
        else if (ms.rfind("file:", 0) == 0) { msrc = skyggelund::sensors::makeFileMagSource(ms.substr(5), loop); if (msrc && !msrc->open()) { msrc->close(); msrc = nullptr; } }
        else { std::fprintf(stderr, "Ukendt --mag-source: %s\n", ms.c_str()); return 2; }
        if (!asrc || !msrc) {
            log("FATAL", "fusion: kunne ikke åbne både accel- og mag-kilde");
            return 2;
        }
        log("INFO", "kilde=" + asrc->name() + "+" + msrc->name() + " detalje=" + asrc->detail() +
                        " | " + msrc->detail() + " sensor=fusion");

        skyggelund::sensors::SensorFusion fus;
        const double start = nowSec();
        unsigned long long n = 0;
        const unsigned long long printEvery =
            printHz > 0.0 ? static_cast<unsigned long long>(std::max(1.0, 50.0 / printHz)) : 1;
        while (!g_stop) {
            if (duration > 0.0 && nowSec() - start >= duration) break;
            bool got = false;
            AccelSample a{};
            if (asrc->read(a, 20)) { fus.pushAccel(a); got = true; }
            MagSample m{};
            if (msrc->read(m, 20)) {
                fus.pushMag(m);
                got = true;
                ++n;
                const auto& f = fus.frame();
                if (n % printEvery == 0 || n == 1) {
                    std::fprintf(stderr,
                                 "[fusion] n=%llu t=%.3f heading=%.1f raaHeading=%.1f roll=%.1f pitch=%.1f "
                                 "shake=%.2f bpm=%.0f mag=%.1f ax=%.3f ay=%.3f az=%.3f mx=%.1f my=%.1f mz=%.1f\n",
                                 n, m.t, f.headingDeg, f.mag.headingDeg, f.rollDeg, f.pitchDeg,
                                 f.accel.shakePeak, f.accel.bpm, f.mag.mag, f.accelRaw.x, f.accelRaw.y,
                                 f.accelRaw.z, f.magRaw.x, f.magRaw.y, f.magRaw.z);
                    std::fflush(stderr);
                }
            }
            if (!got) ::usleep(2000);
        }
        asrc->close();
        msrc->close();
        const double secs = nowSec() - start;
        char m[256];
        std::snprintf(m, sizeof m,
                      "slut samples=%llu sekunder=%.1f kilde=%s+%s sensor=fusion heading=%.1f",
                      n, secs, asrc->name().c_str(), msrc->name().c_str(), fus.frame().headingDeg);
        log("INFO", m);
        return 0;
    }

    if (mag) {
        std::unique_ptr<IMagSource> src;
        if (source == "auto") {
            src = skyggelund::sensors::makeAutoMagSource();
        } else if (source == "sensord") {
            src = skyggelund::sensors::makeSensordMagSource();
            if (src && !src->open()) { src->close(); src = nullptr; }
        } else if (source == "iio") {
            src = skyggelund::sensors::makeIioMagSource();
            if (src && !src->open()) { src->close(); src = nullptr; }
        } else if (source.rfind("file:", 0) == 0) {
            src = skyggelund::sensors::makeFileMagSource(source.substr(5), loop);
            if (src && !src->open()) { src->close(); src = nullptr; }
        } else {
            std::fprintf(stderr, "Ukendt --source for --mag: %s (auto|sensord|iio|file:STI)\n",
                         source.c_str());
            return 2;
        }
        if (!src) {
            log("FATAL", "ingen mag-kilde tilgængelig (prøvede sensord + iio)");
            return 2;
        }
        log("INFO", "kilde=" + src->name() + " detalje=" + src->detail() + " sensor=mag");

        MagAnalytics analytics;
        const double start = nowSec();
        unsigned long long n = 0;
        double magSum = 0.0;
        const unsigned long long printEvery =
            printHz > 0.0 ? static_cast<unsigned long long>(std::max(1.0, 50.0 / printHz)) : 1;
        while (!g_stop) {
            if (duration > 0.0 && nowSec() - start >= duration) break;
            MagSample s{};
            if (!src->read(s, 100)) {
                if (src->name() == "file" && !loop) break;
                ::usleep(2000);
                continue;
            }
            const auto f = analytics.push(s);
            ++n;
            magSum += f.mag;
            if (n % printEvery == 0 || n == 1) {
                std::fprintf(stderr,
                             "[mag] n=%llu t=%.3f x=%.2f y=%.2f z=%.2f mag=%.2f smooth=%.2f "
                             "ryk=%.2f forst=%.2f forstAntal=%u bpm=%.0f konf=%.2f ro=%.2f heading=%.1f\n",
                             n, f.t, f.x, f.y, f.z, f.mag, f.smooth, f.jerk, f.distPeak,
                             f.distCount, f.bpm, f.bpmConf, f.calm, f.headingDeg);
                std::fflush(stderr);
            }
        }
        src->close();
        const double secs = nowSec() - start;
        char m[256];
        std::snprintf(m, sizeof m,
                      "slut samples=%llu sekunder=%.1f gennemsnitlig_mag=%.3f kilde=%s sensor=mag",
                      n, secs, n > 0 ? magSum / static_cast<double>(n) : 0.0, src->name().c_str());
        log("INFO", m);
        return 0;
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
            if (src->name() == "file" && !loop) break;  // EOF på fil uden loop
            // read() er ikke-blokerende og sover aldrig selv — pacing ligger her hos kalderen
            ::usleep(2000);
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
