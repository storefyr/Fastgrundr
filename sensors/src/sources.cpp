// ============================================================================
//  sources.cpp — fil- og evdev-kilder til accelerometer-data + auto-valg.
//  Se sensors.hpp for enheder (g) og kilde-rækkefølge.
// ============================================================================
#include "../include/sensors/sensors.hpp"
#include "evdev_decoder.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace skyggelund::sensors {
namespace {

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[sensor][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

bool containsNoCase(const std::string& hay, const std::string& needle) {
    if (needle.size() > hay.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        size_t j = 0;
        for (; j < needle.size(); ++j) {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) break;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
//  FileSource — tekstlinjer "t x y z" (4 kolonner) eller "x y z" (3 kolonner,
//  t = løbenummer / 50 s). '#' starter en kommentar. loop=true: spring tilbage
//  til filstart ved EOF (replay).
// ---------------------------------------------------------------------------
class FileSource : public IAccelSource {
public:
    FileSource(std::string path, bool loop) : path_(std::move(path)), loop_(loop) {}
    std::string name() const override { return "file"; }
    std::string detail() const override { return path_ + (loop_ ? " (loop)" : ""); }

    bool open() override {
        fd_ = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) {
            log("WARN", "file: kan ikke åbne " + path_ + ": " + std::strerror(errno));
            return false;
        }
        return true;
    }

    bool read(AccelSample& out, int timeoutMs) override {
        if (fd_ < 0) return false;
        for (;;) {
            const size_t nl = buf_.find('\n');
            if (nl != std::string::npos) {
                std::string line = buf_.substr(0, nl);
                buf_.erase(0, nl + 1);
                if (line.empty() || line[0] == '#') continue;
                double a = 0, b = 0, c = 0, d = 0;
                const int got = std::sscanf(line.c_str(), "%lf %lf %lf %lf", &a, &b, &c, &d);
                if (got == 4) { out = {a, b, c, d}; return true; }
                if (got == 3) { out = {seq_ / 50.0, a, b, c}; ++seq_; return true; }
                continue;  // ugyldig linje — spring videre
            }
            struct pollfd pfd { fd_, POLLIN, 0 };
            const int r = ::poll(&pfd, 1, timeoutMs);
            if (r <= 0) return false;  // timeout (r==0) eller fejl
            char tmp[4096];
            const ssize_t n = ::read(fd_, tmp, sizeof tmp);
            if (n == 0) {
                if (loop_) {
                    ::lseek(fd_, 0, SEEK_SET);
                    buf_.clear();
                    continue;
                }
                return false;  // EOF
            }
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
                return false;
            }
            buf_.append(tmp, static_cast<size_t>(n));
        }
    }

    void close() override {
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }

private:
    std::string path_;
    bool loop_;
    int fd_ = -1;
    std::string buf_;
    unsigned long long seq_ = 0;
};

// ---------------------------------------------------------------------------
//  EvdevSource — direkte læsning af /dev/input/event* (EV_ABS X/Y/Z).
//  ioctl-koderne er en del af den stabile input-ABI.
// ---------------------------------------------------------------------------
class EvdevSource : public IAccelSource {
public:
    explicit EvdevSource(std::string device) : wantDevice_(std::move(device)) {}
    std::string name() const override { return "evdev"; }
    std::string detail() const override { return device_ + " (\"" + devName_ + "\")"; }

    bool open() override {
        if (!wantDevice_.empty()) {
            if (!openDevice(wantDevice_)) {
                log("WARN", "evdev: kan ikke åbne " + wantDevice_);
                return false;
            }
        } else {
            bool found = false;
            for (int i = 0; i < 64 && !found; ++i) {
                char p[64];
                std::snprintf(p, sizeof p, "/dev/input/event%d", i);
                if (openDevice(p)) found = true;
            }
            if (!found) {
                log("WARN", "evdev: fandt ingen accelerometer-node i /dev/input/event*");
                return false;
            }
        }
        const int fl = ::fcntl(fd_, F_GETFL, 0);
        if (fl >= 0) ::fcntl(fd_, F_SETFL, fl | O_NONBLOCK);
        return true;
    }

    bool read(AccelSample& out, int timeoutMs) override {
        if (fd_ < 0) return false;
        for (;;) {
            while (leftover_.size() >= sizeof(detail::SkInputEvent)) {
                detail::SkInputEvent ev;
                std::memcpy(&ev, leftover_.data(), sizeof ev);
                leftover_.erase(0, sizeof ev);
                AccelSample raw{};
                if (dec_.feed(ev, raw)) {
                    const double mag = std::sqrt(raw.x * raw.x + raw.y * raw.y + raw.z * raw.z);
                    scaler_.add(mag);
                    if (scaler_.calibrated() && !calibLogged_) {
                        calibLogged_ = true;
                        char m[160];
                        std::snprintf(m, sizeof m,
                                      "evdev autokalibrering: median |v|=%.4f -> skala=%.8f (-> g)",
                                      scaler_.lastMedian(), scaler_.scale());
                        log("INFO", m);
                    }
                    const double s = scaler_.scale();
                    out = {raw.t, raw.x * s, raw.y * s, raw.z * s};
                    return true;
                }
            }
            struct pollfd pfd { fd_, POLLIN, 0 };
            const int r = ::poll(&pfd, 1, timeoutMs);
            if (r <= 0) return false;
            char tmp[4096];
            const ssize_t n = ::read(fd_, tmp, sizeof tmp);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                    return false;
                return false;  // EOF/fejl
            }
            leftover_.append(tmp, static_cast<size_t>(n));
        }
    }

    void close() override {
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }

private:
    bool openDevice(const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        char name[256] = {0};
        const unsigned long reqName = _IOC(_IOC_READ, 'E', 0x06, sizeof name);
        const bool hasName = ::ioctl(fd, reqName, name) >= 0;
        unsigned char evbits[16] = {0};
        const unsigned long reqEv = _IOC(_IOC_READ, 'E', 0x20 + 0 /*EV_SYN*/, sizeof evbits);
        const bool hasEv = ::ioctl(fd, reqEv, evbits) >= 0;
        const bool hasAbs = hasEv && ((evbits[detail::kEvAbs / 8] >> (detail::kEvAbs % 8)) & 1);
        unsigned char absbits[16] = {0};
        const unsigned long reqAbs = _IOC(_IOC_READ, 'E', 0x20 + detail::kEvAbs, sizeof absbits);
        const bool hasAbsBits = hasAbs && ::ioctl(fd, reqAbs, absbits) >= 0;
        const auto has = [&](int code) {
            return hasAbsBits && ((absbits[code / 8] >> (code % 8)) & 1);
        };
        const bool accelAxes = has(detail::kAbsX) && has(detail::kAbsY) && has(detail::kAbsZ);
        const bool namedAccel = hasName && containsNoCase(name, "accel");
        if (!accelAxes && !namedAccel) { ::close(fd); return false; }
        detail::SkAbsInfo ai{};
        const auto absinfo = [&](int code, detail::SkAbsInfo& out) {
            const unsigned long req = _IOC(_IOC_READ, 'E', 0x40 + code, sizeof(detail::SkAbsInfo));
            return ::ioctl(fd, req, &out) >= 0;
        };
        if (absinfo(detail::kAbsX, ai)) dec_.setAxisResolution(detail::kAbsX, ai.resolution);
        if (absinfo(detail::kAbsY, ai)) dec_.setAxisResolution(detail::kAbsY, ai.resolution);
        if (absinfo(detail::kAbsZ, ai)) dec_.setAxisResolution(detail::kAbsZ, ai.resolution);
        fd_ = fd;
        device_ = path;
        devName_ = hasName ? name : "ukendt";
        log("INFO", "evdev: åbnede " + path + " (\"" + devName_ + "\")");
        return true;
    }

    std::string wantDevice_;
    int fd_ = -1;
    std::string device_, devName_;
    std::string leftover_;
    detail::EvdevDecoder dec_;
    detail::AutoScaler scaler_;
    bool calibLogged_ = false;
};

}  // namespace

std::unique_ptr<IAccelSource> makeFileSource(const std::string& path, bool loop) {
    return std::unique_ptr<IAccelSource>(new FileSource(path, loop));
}

std::unique_ptr<IAccelSource> makeEvdevSource(const std::string& device) {
    return std::unique_ptr<IAccelSource>(new EvdevSource(device));
}

std::unique_ptr<IAccelSource> makeAutoSource() {
    // Rækkefølge på Sailfish OS 5.x (sailjail): sensord (system-D-Bus) først,
    // så IIO/sysfs, så evdev — første kilde der virker vinder.
    if (auto s = makeSensordSource()) {
        if (s->open()) return s;
        s->close();
    }
    if (auto s = makeIioSource()) {
        if (s->open()) return s;
        s->close();
    }
    if (auto s = makeEvdevSource()) {
        if (s->open()) return s;
        s->close();
    }
    return nullptr;
}

}  // namespace skyggelund::sensors
