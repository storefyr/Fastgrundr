// ============================================================================
//  iio_source.cpp — accelerometer via Linux IIO (sysfs): /sys/bus/iio/devices
//  Fallback når hverken sensord (D-Bus) eller evdev er tilgængelige under
//  sailjail. Læser in_accel_{x,y,z}_raw + in_accel_scale og ganger sammen;
//  AutoScaler normaliserer til g (m/s² vs g vs mg aflæses automatisk).
//  Rod-sti kan sættes eksplicit (test) eller via SKYGGELUND_IIO_ROOT.
// ============================================================================
#include "../include/sensors/sensors.hpp"
#include "evdev_decoder.hpp"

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

class IioSource : public IAccelSource {
public:
    explicit IioSource(std::string root) : root_(std::move(root)) {}
    std::string name() const override { return "iio"; }
    std::string detail() const override { return devDir_; }

    bool open() override {
        if (root_.empty()) {
            const char* env = ::getenv("SKYGGELUND_IIO_ROOT");
            root_ = env ? env : "/sys/bus/iio/devices";
        }
        DIR* d = ::opendir(root_.c_str());
        if (!d) {
            log("WARN", "iio: kan ikke åbne " + root_ + ": " + std::strerror(errno));
            return false;
        }
        std::string found;
        struct dirent* e;
        while ((e = ::readdir(d)) != nullptr) {
            const std::string n = e->d_name;
            if (n.rfind("iio:device", 0) != 0) continue;
            const std::string dir = root_ + "/" + n;
            const bool hasRaw =
                exists(dir + "/in_accel_x_raw") && exists(dir + "/in_accel_y_raw") &&
                exists(dir + "/in_accel_z_raw");
            const bool hasInput =
                exists(dir + "/in_accel_x_input") && exists(dir + "/in_accel_y_input") &&
                exists(dir + "/in_accel_z_input");
            if (hasRaw || hasInput) {
                found = dir;
                break;
            }
        }
        ::closedir(d);
        if (found.empty()) {
            log("WARN", "iio: fandt ingen iio:device* med in_accel_{x,y,z} i " + root_);
            return false;
        }
        devDir_ = found;
        rawMode_ = exists(found + "/in_accel_x_raw");
        log("INFO", "iio: bruger " + found + (rawMode_ ? " (raw+scale)" : " (input)"));
        return true;
    }

    bool read(AccelSample& out, int timeoutMs) override {
        // pacing: IIO-sysfs svarer med det samme — begræns til ca. 100 Hz
        (void)timeoutMs;
        const double t = nowSec();
        if (t - lastRead_ < 0.010) {
            const double wait = 0.010 - (t - lastRead_);
            ::usleep(static_cast<useconds_t>(wait * 1.0e6));
        }
        lastRead_ = nowSec();
        const char* suffix = rawMode_ ? "_raw" : "_input";
        double rx = 0, ry = 0, rz = 0, scale = 1.0;
        const std::string sx = devDir_ + "/in_accel_x" + suffix;
        const std::string sy = devDir_ + "/in_accel_y" + suffix;
        const std::string sz = devDir_ + "/in_accel_z" + suffix;
        if (!readFileDouble(sx, rx) || !readFileDouble(sy, ry) || !readFileDouble(sz, rz))
            return false;
        if (rawMode_) {
            if (!readFileDouble(devDir_ + "/in_accel_scale", scale))
                readFileDouble(devDir_ + "/in_accel_x_scale", scale);
            if (scale <= 0.0) scale = 1.0;
        }
        const double x = rx * scale, y = ry * scale, z = rz * scale;
        const double mag = std::sqrt(x * x + y * y + z * z);
        scaler_.add(mag);
        if (scaler_.calibrated() && !calibLogged_) {
            calibLogged_ = true;
            char m[160];
            std::snprintf(m, sizeof m,
                          "iio autokalibrering: median |v|=%.4f -> skala=%.8f (-> g)",
                          scaler_.lastMedian(), scaler_.scale());
            log("INFO", m);
        }
        const double s = scaler_.scale();
        out = {lastRead_, x * s, y * s, z * s};
        return true;
    }

    void close() override {}

private:
    std::string root_;
    std::string devDir_;
    bool rawMode_ = true;
    bool calibLogged_ = false;
    double lastRead_ = 0.0;
    detail::AutoScaler scaler_;
};

}  // namespace

std::unique_ptr<IAccelSource> makeIioSource(const std::string& root) {
    return std::unique_ptr<IAccelSource>(new IioSource(root));
}

}  // namespace skyggelund::sensors
