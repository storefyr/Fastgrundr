// ============================================================================
//  guard.cpp — se guard.hpp. Implementering med pipe + poll + waitpid(WNOHANG).
// ============================================================================
#include "guard.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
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

int openGuarded(const char* path, int flags, int timeoutMs) {
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(sv[0]);
        ::close(sv[1]);
        return -1;
    }
    if (pid == 0) {
        // ---- child: åbner path; hænger den, dræbes den af parent ved timeout ----
        ::close(sv[0]);
        const int fd = ::open(path, flags | O_CLOEXEC);
        char cmsgBuf[CMSG_SPACE(sizeof(int))];
        if (fd >= 0) {
            std::memset(cmsgBuf, 0, sizeof cmsgBuf);
            struct msghdr mh;
            std::memset(&mh, 0, sizeof mh);
            char iovBuf[1] = {'k'};
            struct iovec iov;
            iov.iov_base = iovBuf;
            iov.iov_len = 1;
            mh.msg_iov = &iov;
            mh.msg_iovlen = 1;
            mh.msg_control = cmsgBuf;
            mh.msg_controllen = sizeof cmsgBuf;
            struct cmsghdr* cmsg = CMSG_FIRSTHDR(&mh);
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_RIGHTS;
            cmsg->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
            ::sendmsg(sv[1], &mh, 0);
            ::close(fd);
        } else {
            char iovBuf[1] = {'e'};
            struct iovec iov;
            iov.iov_base = iovBuf;
            iov.iov_len = 1;
            struct msghdr mh;
            std::memset(&mh, 0, sizeof mh);
            mh.msg_iov = &iov;
            mh.msg_iovlen = 1;
            ::sendmsg(sv[1], &mh, 0);
        }
        ::close(sv[1]);
        ::_exit(0);
    }
    ::close(sv[1]);
    const int fd = sv[0];
    const double deadline = nowMs() + timeoutMs;
    int gotFd = -1;
    bool done = false;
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
        if (r == 0) continue;
        char buf[1];
        char cmsgBuf[CMSG_SPACE(sizeof(int))];
        struct iovec iov;
        iov.iov_base = buf;
        iov.iov_len = 1;
        struct msghdr mh;
        std::memset(&mh, 0, sizeof mh);
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cmsgBuf;
        mh.msg_controllen = sizeof cmsgBuf;
        const ssize_t n = ::recvmsg(fd, &mh, 0);
        if (n > 0) {
            if (buf[0] == 'k') {
                struct cmsghdr* cmsg = CMSG_FIRSTHDR(&mh);
                if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
                    std::memcpy(&gotFd, CMSG_DATA(cmsg), sizeof(int));
            }
            done = true;
            break;
        }
        if (n == 0) { done = true; break; }  // child lukket uden svar
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        break;
    }
    ::close(fd);
    if (done && gotFd >= 0) {
        int st = 0;
        ::waitpid(pid, &st, 0);
        return gotFd;
    }
    reapChildKill(pid, 2000);
    if (!done)
        log("WARN", std::string("openGuarded: open(\"") + path +
                        "\") nåede ikke at svare inden " + std::to_string(timeoutMs) +
                        " ms — child dræbt og høstet (parent ikke blokeret)");
    return -1;
}

}  // namespace skyggelund::sensors::detail
