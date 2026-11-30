// ============================================================================
//  guard.cpp — se guard.hpp. Implementering med pipe + poll + waitpid(WNOHANG).
// ============================================================================
#include "guard.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>

#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace skyggelund::sensors::detail {
namespace {

void log(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[sensor][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

double nowMs() {
    using namespace std::chrono;
    return duration_cast<duration<double, std::milli>>(steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

bool reapChildNoBlock(pid_t pid, int timeoutMs) {
    if (pid <= 0) return true;
    const double deadline = nowMs() + timeoutMs;
    int st = 0;
    for (;;) {
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) return true;   // høstet
        if (r < 0) return true;       // ECHILD — allerede væk
        if (nowMs() >= deadline) return false;
        ::usleep(2000);
    }
}

void reapChildKill(pid_t pid, int timeoutMs) {
    if (pid <= 0) return;
    ::kill(pid, SIGKILL);
    if (reapChildNoBlock(pid, timeoutMs)) return;
    // Efter SIGKILL er exit garanteret (undtagen patologisk D-state), så denne
    // waitpid returnerer med det samme — vi efterlader aldrig en zombie.
    int st = 0;
    ::waitpid(pid, &st, 0);
}

bool runGuarded(const std::function<void(int)>& work, int timeoutMs, std::string& result) {
    result.clear();
    int fds[2];
    if (::pipe(fds) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return false;
    }
    if (pid == 0) {
        // ---- child: må gerne hænge — parent dræber den ved timeout ----
        ::close(fds[0]);
        work(fds[1]);
        ::close(fds[1]);
        ::_exit(0);
    }
    ::close(fds[1]);
    const int fd = fds[0];
    const double deadline = nowMs() + timeoutMs;
    bool eof = false;
    for (;;) {
        const double remain = deadline - nowMs();
        if (remain <= 0) break;
        struct pollfd pfd { fd, POLLIN, 0 };
        const int slice = remain > 20 ? 20 : static_cast<int>(remain);
        const int r = ::poll(&pfd, 1, slice);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) continue;  // timeout-slice — tjek deadline næste gang
        char tmp[4096];
        const ssize_t n = ::read(fd, tmp, sizeof tmp);
        if (n > 0) {
            result.append(tmp, static_cast<size_t>(n));
            continue;
        }
        if (n == 0) {
            eof = true;
            break;
        }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        break;
    }
    ::close(fd);
    if (eof) {
        int st = 0;
        ::waitpid(pid, &st, 0);  // child har allerede _exit()'et — waitpid er øjeblikkelig
        return true;
    }
    reapChildKill(pid, 2000);
    log("WARN", "runGuarded: arbejde nåede ikke at svare inden " + std::to_string(timeoutMs) +
                    " ms — child dræbt og høstet (ingen zombie, parent ikke blokeret)");
    return false;
}

}  // namespace skyggelund::sensors::detail
