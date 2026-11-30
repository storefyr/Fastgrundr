// ============================================================================
//  iio_source.cpp — accelerometer via Linux IIO (sysfs): /sys/bus/iio/devices
//  Fallback når hverken sensord (D-Bus) eller evdev er tilgængelige under
//  sailjail. Læser in_accel_{x,y,z}_raw + in_accel_scale og ganger sammen;
//  AutoScaler normaliserer til g (m/s² vs g vs mg aflæses automatisk).
//  Rod-sti kan sættes eksplicit (test) eller via SKYGGELUND_IIO_ROOT.
// ============================================================================
#include "../include/sensors/sensors.hpp"
#include "evdev_decoder.hpp"
#include "guard.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

namespace skyggelund::sensors {
namespace {

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[sensor][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

double nowSec() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

bool readFileDouble(const std::string& path, double& out) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64] = {0};
    const ssize_t n = ::read(fd, buf, sizeof buf - 1);
    ::close(fd);
    if (n <= 0) return false;
    return std::sscanf(buf, "%lf", &out) == 1;
}

bool exists(const std::string& path) {
    return ::access(path.c_str(), R_OK) == 0;
}

// Fælles IIO-parent: prefix "in_accel" (autokalibreres til g) eller "in_mag"
// (rå værdier, raw*scale). open() kører altid i bevogtet child (runGuarded),
// read() er ikke-blokerende (min. 10 ms mellem læsninger).
class IioSourceBase {
public:
    IioSourceBase(std::string root, std::string prefix, bool autoscale)
        : root_(std::move(root)), prefix_(std::move(prefix)), autoscale_(autoscale) {}

    std::string detail() const { return devDir_; }

    bool openBase() {
        if (root_.empty()) {
            const char* env = ::getenv("SKYGGELUND_IIO_ROOT");
            root_ = env ? env : "/sys/bus/iio/devices";
        }
        // Søgningen kører i en bevogtet child (runGuarded): et hængt sysfs-kald kan
        // aldrig fryse spillet — ved timeout dræbes child og høstes, open() fejler pænt.
        std::string result;
        const bool ok = detail::runGuarded([this](int fd) { scanTo(fd); }, 2000, result);
        if (!ok) {
            log("WARN", "iio: open() nåede ikke at svare inden for 2000 ms — giver pænt op");
            return false;
        }
        int rawMode = 1;
        char dirBuf[512] = {0};
        if (std::sscanf(result.c_str(), "%511s %d", dirBuf, &rawMode) < 1 || dirBuf[0] == '\0') {
            log("WARN", "iio: fandt ingen iio:device* med " + prefix_ + "_{x,y,z} i " + root_);
            return false;
        }
        devDir_ = dirBuf;
        rawMode_ = rawMode != 0;
        log("INFO", "iio: bruger " + devDir_ + (rawMode_ ? " (raw+scale)" : " (input)"));
        return true;
    }

    // Kontrakt: ikke-blokerende — readRaw() sover ALDRIG. Hvis der kaldes igen inden
    // for min-intervallet, returneres false med det samme; pacing ligger hos kalderen.
    bool readRaw(double& t, double& x, double& y, double& z) {
        const double now = nowSec();
        if (now - lastRead_ < 0.010) return false;
        lastRead_ = now;
        const char* suffix = rawMode_ ? "_raw" : "_input";
        double rx = 0, ry = 0, rz = 0, scale = 1.0;
        const std::string sx = devDir_ + "/" + prefix_ + "_x" + suffix;
        const std::string sy = devDir_ + "/" + prefix_ + "_y" + suffix;
        const std::string sz = devDir_ + "/" + prefix_ + "_z" + suffix;
        if (!readFileDouble(sx, rx) || !readFileDouble(sy, ry) || !readFileDouble(sz, rz))
            return false;
        if (rawMode_) {
            if (!readFileDouble(devDir_ + "/" + prefix_ + "_scale", scale))
                readFileDouble(devDir_ + "/" + prefix_ + "_x_scale", scale);
            if (scale <= 0.0) scale = 1.0;
        }
        const double vx = rx * scale, vy = ry * scale, vz = rz * scale;
        double s = 1.0;
        if (autoscale_) {
            const double mag = std::sqrt(vx * vx + vy * vy + vz * vz);
            scaler_.add(mag);
            if (scaler_.calibrated() && !calibLogged_) {
                calibLogged_ = true;
                char m[160];
                std::snprintf(m, sizeof m,
                              "iio autokalibrering: median |v|=%.4f -> skala=%.8f (-> g)",
                              scaler_.lastMedian(), scaler_.scale());
                log("INFO", m);
            }
            s = scaler_.scale();
        }
        t = lastRead_;
        x = vx * s;
        y = vy * s;
        z = vz * s;
        return true;
    }

    void closeBase() {}

protected:
    // Kører inde i runGuarded-child'en: skriver "<dir> <rawMode>\n" på fd.
    void scanTo(int fd) const {
        DIR* d = ::opendir(root_.c_str());
        if (!d) return;
        struct dirent* e;
        while ((e = ::readdir(d)) != nullptr) {
            const std::string n = e->d_name;
            if (n.rfind("iio:device", 0) != 0) continue;
            const std::string dir = root_ + "/" + n;
            const bool hasRaw = exists(dir + "/" + prefix_ + "_x_raw") &&
                                exists(dir + "/" + prefix_ + "_y_raw") &&
                                exists(dir + "/" + prefix_ + "_z_raw");
            const bool hasInput = exists(dir + "/" + prefix_ + "_x_input") &&
                                  exists(dir + "/" + prefix_ + "_y_input") &&
                                  exists(dir + "/" + prefix_ + "_z_input");
            if (hasRaw || hasInput) {
                ::dprintf(fd, "%s %d\n", dir.c_str(), hasRaw ? 1 : 0);
                break;
            }
        }
        ::closedir(d);
    }

    std::string root_;
    std::string prefix_;
    bool autoscale_;
    std::string devDir_;
    bool rawMode_ = true;
    bool calibLogged_ = false;
    double lastRead_ = 0.0;
    detail::AutoScaler scaler_;
};

class IioSource : public IioSourceBase, public IAccelSource {
public:
    explicit IioSource(std::string root) : IioSourceBase(std::move(root), "in_accel", true) {}
    std::string name() const override { return "iio"; }
    std::string detail() const override { return devDir_; }
    bool open() override { return openBase(); }
    bool read(AccelSample& out, int timeoutMs) override {
        (void)timeoutMs;
        double t, x, y, z;
        if (!readRaw(t, x, y, z)) return false;
        out = {t, x, y, z};
        return true;
    }
    void close() override { closeBase(); }
};

class IioMagSource : public IioSourceBase, public IMagSource {
public:
    explicit IioMagSource(std::string root) : IioSourceBase(std::move(root), "in_mag", false) {}
    std::string name() const override { return "iio"; }
    std::string detail() const override { return devDir_ + " (in_mag rå*scale)"; }
    bool open() override { return openBase(); }
    bool read(MagSample& out, int timeoutMs) override {
        (void)timeoutMs;
        double t, x, y, z;
        if (!readRaw(t, x, y, z)) return false;
        out = {t, x, y, z};
        return true;
    }
    void close() override { closeBase(); }
};

}  // namespace

std::unique_ptr<IAccelSource> makeIioSource(const std::string& root) {
    return std::unique_ptr<IAccelSource>(new IioSource(root));
}

std::unique_ptr<IMagSource> makeIioMagSource(const std::string& root) {
    return std::unique_ptr<IMagSource>(new IioMagSource(root));
}

}  // namespace skyggelund::sensors
