// ============================================================================
//  sensord_source.cpp — accelerometer via Sailfish sensor framework (sensord)
//  over system-D-Bus: service com.nokia.SensorService, manager /SensorManager
//  (interface local.SensorManager: loadPlugin/requestSensor), sensor-objekt
//  /SensorManager/accelerometer (start + data-signal).
//
//  Stabilitet (Fastgrundr-filteret):
//    - libdbus-1.so.3 dlopen'es ved køretid (ingen build/link-afhængighed);
//      hvis den mangler, fejler open() pænt.
//    - AL D-Bus-kode kører i en ISOLERET child-proces, der skriver parse'de
//      prøver ("t x y z" i g) på et pipe. Et crash derinde kan aldrig crashe
//      spillet — parent læser bare EOF og falder tilbage til næste kilde.
//    - Interface/metode/signal-navne opdages ved D-Bus Introspect, så små
//      forskelle mellem sensord-versioner håndteres uden kodeændring.
// ============================================================================
#include "../include/sensors/sensors.hpp"
#include "evdev_decoder.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <chrono>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace skyggelund::sensors {
namespace {

void clog(const char* level, const std::string& msg) {
    std::fprintf(stderr, "[sensord-child][%s] %s\n", level, msg.c_str());
    std::fflush(stderr);
}

// --- minimale libdbus-ABI-deklarationer (ABI-stabile i årtier) -------------
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;

struct DBusError {
    const char* name;
    const char* message;
    unsigned int dummy1 : 1;
    unsigned int dummy2 : 1;
    unsigned int dummy3 : 1;
    unsigned int dummy4 : 1;
    unsigned int dummy5 : 1;
    void* padding1;
};

struct DBusMessageIter {
    void* dummy1;
    void* dummy2;
    unsigned int dummy3;
    int dummy4, dummy5, dummy6, dummy7, dummy8, dummy9, dummy10, dummy11;
    int pad1;
    void* pad2;
    void* pad3;
};

// DBusBusType: DBUS_BUS_SESSION = 0, DBUS_BUS_SYSTEM = 1, DBUS_BUS_STARTER = 2
constexpr int kBusSystem = 1;
constexpr int kMsgSignal = 4;
constexpr int kTypeDouble = 'd';
constexpr int kTypeInt32 = 'i';
constexpr int kTypeUInt32 = 'u';
constexpr int kTypeInt64 = 'x';
constexpr int kTypeUInt64 = 't';
constexpr int kTypeBoolean = 'b';
constexpr int kTypeString = 's';
constexpr int kTypeArray = 'a';
constexpr int kTypeVariant = 'v';
constexpr int kTypeStruct = 'r';

typedef void (*FnErrorInit)(DBusError*);
typedef int (*FnErrorIsSet)(const DBusError*);
typedef void (*FnErrorFree)(DBusError*);
typedef DBusConnection* (*FnBusGet)(int, DBusError*);
typedef void (*FnSetExitOnDisconnect)(DBusConnection*, int);
typedef DBusMessage* (*FnNewMethodCall)(const char*, const char*, const char*, const char*);
typedef void (*FnMsgUnref)(DBusMessage*);
typedef int (*FnIterInitAppend)(DBusMessage*, DBusMessageIter*);
typedef int (*FnIterAppendBasic)(DBusMessageIter*, int, const void*);
typedef DBusMessage* (*FnSendReplyBlock)(DBusConnection*, DBusMessage*, int, DBusError*);
typedef int (*FnMsgIterInit)(DBusMessage*, DBusMessageIter*);
typedef int (*FnIterArgType)(DBusMessageIter*);
typedef void (*FnIterGetBasic)(DBusMessageIter*, void*);
typedef int (*FnIterNext)(DBusMessageIter*);
typedef void (*FnIterRecurse)(DBusMessageIter*, DBusMessageIter*);
typedef int (*FnMsgType)(DBusMessage*);
typedef const char* (*FnMsgMember)(DBusMessage*);
typedef void (*FnBusAddMatch)(DBusConnection*, const char*, DBusError*);  // dbus_bus_add_match returnerer void
typedef unsigned int (*FnAddFilter)(DBusConnection*, void*, void*, void*);
typedef int (*FnReadWriteDispatch)(DBusConnection*, int);
typedef void (*FnConnUnref)(DBusConnection*);

struct DbusApi {
    FnErrorInit error_init = nullptr;
    FnErrorIsSet error_is_set = nullptr;
    FnErrorFree error_free = nullptr;
    FnBusGet bus_get = nullptr;
    FnSetExitOnDisconnect set_exit_on_disconnect = nullptr;
    FnNewMethodCall new_method_call = nullptr;
    FnMsgUnref msg_unref = nullptr;
    FnIterInitAppend iter_init_append = nullptr;
    FnIterAppendBasic iter_append_basic = nullptr;
    FnSendReplyBlock send_reply_block = nullptr;
    FnMsgIterInit msg_iter_init = nullptr;
    FnIterArgType iter_arg_type = nullptr;
    FnIterGetBasic iter_get_basic = nullptr;
    FnIterNext iter_next = nullptr;
    FnIterRecurse iter_recurse = nullptr;
    FnMsgType msg_type = nullptr;
    FnMsgMember msg_member = nullptr;
    FnBusAddMatch bus_add_match = nullptr;
    FnAddFilter conn_add_filter = nullptr;
    FnReadWriteDispatch read_write_dispatch = nullptr;
    FnConnUnref conn_unref = nullptr;
};

template <typename F>
bool loadSym(void* h, const char* name, F& out) {
    void* p = ::dlsym(h, name);
    if (!p) return false;
    std::memcpy(&out, &p, sizeof out);
    return true;
}

bool loadApi(void* h, DbusApi& a) {
    bool ok = true;
    ok &= loadSym(h, "dbus_error_init", a.error_init);
    ok &= loadSym(h, "dbus_error_is_set", a.error_is_set);
    ok &= loadSym(h, "dbus_error_free", a.error_free);
    ok &= loadSym(h, "dbus_bus_get", a.bus_get);
    ok &= loadSym(h, "dbus_connection_set_exit_on_disconnect", a.set_exit_on_disconnect);
    ok &= loadSym(h, "dbus_message_new_method_call", a.new_method_call);
    ok &= loadSym(h, "dbus_message_unref", a.msg_unref);
    ok &= loadSym(h, "dbus_message_iter_init_append", a.iter_init_append);
    ok &= loadSym(h, "dbus_message_iter_append_basic", a.iter_append_basic);
    ok &= loadSym(h, "dbus_connection_send_with_reply_and_block", a.send_reply_block);
    ok &= loadSym(h, "dbus_message_iter_init", a.msg_iter_init);
    ok &= loadSym(h, "dbus_message_iter_get_arg_type", a.iter_arg_type);
    ok &= loadSym(h, "dbus_message_iter_get_basic", a.iter_get_basic);
    ok &= loadSym(h, "dbus_message_iter_next", a.iter_next);
    ok &= loadSym(h, "dbus_message_iter_recurse", a.iter_recurse);
    ok &= loadSym(h, "dbus_message_get_type", a.msg_type);
    ok &= loadSym(h, "dbus_message_get_member", a.msg_member);
    ok &= loadSym(h, "dbus_bus_add_match", a.bus_add_match);
    ok &= loadSym(h, "dbus_connection_add_filter", a.conn_add_filter);
    ok &= loadSym(h, "dbus_connection_read_write_dispatch", a.read_write_dispatch);
    ok &= loadSym(h, "dbus_connection_unref", a.conn_unref);
    return ok;
}

bool iequals(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
        ++a; ++b;
    }
    return *a == *b;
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

// Lille XML-hjælper: værdien af attr="..." i et enkelt tag.
std::string attrOf(const std::string& tag, const char* attr) {
    const std::string key = std::string(attr) + "=\"";
    const size_t p = tag.find(key);
    if (p == std::string::npos) return "";
    const size_t b = p + key.size();
    const size_t e = tag.find('"', b);
    if (e == std::string::npos) return "";
    return tag.substr(b, e - b);
}

// Metodekald med (string, int64) — f.eks. sensord requestSensor(id, pid) "sx".
DBusMessage* callStrInt64(const DbusApi& a, DBusConnection* conn, const char* dest,
                          const char* path, const char* iface, const char* method,
                          const char* strArg, long long intArg) {
    DBusMessage* m = a.new_method_call(dest, path, iface, method);
    if (!m) return nullptr;
    DBusMessageIter it;
    if (!a.iter_init_append(m, &it)) { a.msg_unref(m); return nullptr; }
    const char* s = strArg;
    if (!a.iter_append_basic(&it, kTypeString, &s)) { a.msg_unref(m); return nullptr; }
    long long v = intArg;
    if (!a.iter_append_basic(&it, kTypeInt64, &v)) { a.msg_unref(m); return nullptr; }
    DBusError err;
    a.error_init(&err);
    DBusMessage* r = a.send_reply_block(conn, m, 5000, &err);
    if (a.error_is_set(&err)) {
        clog("WARN", std::string("D-Bus fejl ved ") + method + ": " +
                         (err.message ? err.message : "?"));
        a.error_free(&err);
        a.msg_unref(m);
        return nullptr;
    }
    a.msg_unref(m);
    return r;
}

// Læs første int-argument af et reply (f.eks. session-id fra requestSensor).
bool replyInt(const DbusApi& a, DBusMessage* r, int& out) {
    if (!r) return false;
    DBusMessageIter it;
    if (!a.msg_iter_init(r, &it)) return false;
    const int t = a.iter_arg_type(&it);
    if (t == kTypeInt32) {
        a.iter_get_basic(&it, &out);
        return true;
    }
    if (t == kTypeInt64) {
        long long v = 0;
        a.iter_get_basic(&it, &v);
        out = static_cast<int>(v);
        return true;
    }
    return false;
}

// Kort sammenfatning af Introspect-XML: metoder/signaler/properties med signaturer.
std::string summarizeXml(const std::string& xml) {
    std::string out;
    size_t pos = 0;
    std::string curIface;
    const auto addTag = [&](const std::string& tag, const std::string& kind) {
        std::string name = attrOf(tag, "name");
        if (name.empty()) return;
        if (!out.empty()) out += ", ";
        out += kind + ":" + name;
        if (kind == "method" || kind == "signal") {
            // saml arg-typer indtil lukketaget
            std::string sig;
            size_t p = xml.find(tag, pos);
            (void)p;
        }
    };
    while (pos < xml.size()) {
        const size_t itag = xml.find("<interface ", pos);
        const size_t stag = xml.find("<signal ", pos);
        const size_t mtag = xml.find("<method ", pos);
        const size_t ptag = xml.find("<property ", pos);
        size_t next = xml.size();
        char kind = 0;
        if (itag != std::string::npos) { next = itag; kind = 'i'; }
        if (stag != std::string::npos && stag < next) { next = stag; kind = 's'; }
        if (mtag != std::string::npos && mtag < next) { next = mtag; kind = 'm'; }
        if (ptag != std::string::npos && ptag < next) { next = ptag; kind = 'p'; }
        if (kind == 0) break;
        const size_t tagEnd = xml.find('>', next);
        if (tagEnd == std::string::npos) break;
        const std::string tag = xml.substr(next, tagEnd - next + 1);
        if (kind == 'i') {
            curIface = attrOf(tag, "name");
            if (!out.empty()) out += " | ";
            out += "[" + curIface + "] ";
        } else if (kind == 's') {
            addTag(tag, "signal");
        } else if (kind == 'm') {
            addTag(tag, "method");
        } else if (kind == 'p') {
            addTag(tag, "prop");
        }
        pos = tagEnd + 1;
    }
    if (out.size() > 1500) out = out.substr(0, 1500) + "...";
    return out;
}

// Metodekald uden argumenter eller med én string; returnerer reply (eller null).
DBusMessage* call(const DbusApi& a, DBusConnection* conn, const char* dest, const char* path,
                  const char* iface, const char* method, const char* strArg) {
    DBusMessage* m = a.new_method_call(dest, path, iface, method);
    if (!m) return nullptr;
    if (strArg) {
        DBusMessageIter it;
        if (!a.iter_init_append(m, &it)) { a.msg_unref(m); return nullptr; }
        const char* s = strArg;
        if (!a.iter_append_basic(&it, kTypeString, &s)) { a.msg_unref(m); return nullptr; }
    }
    DBusError err;
    a.error_init(&err);
    DBusMessage* r = a.send_reply_block(conn, m, 5000, &err);
    if (a.error_is_set(&err)) {
        clog("WARN", std::string("D-Bus fejl ved ") + method + ": " +
                         (err.message ? err.message : "?"));
        a.error_free(&err);
        a.msg_unref(m);
        return nullptr;
    }
    a.msg_unref(m);
    return r;
}

// Læs første string-argument af et reply.
bool replyString(const DbusApi& a, DBusMessage* r, std::string& out) {
    if (!r) return false;
    DBusMessageIter it;
    if (!a.msg_iter_init(r, &it)) return false;
    if (a.iter_arg_type(&it) != kTypeString) return false;
    char* s = nullptr;
    a.iter_get_basic(&it, &s);
    if (s) out = s;
    return s != nullptr;
}

// Læs et string-array-argument (f.eks. ListNames -> "as").
void replyStringArray(const DbusApi& a, DBusMessage* r, std::vector<std::string>& out) {
    if (!r) return;
    DBusMessageIter it;
    if (!a.msg_iter_init(r, &it)) return;
    if (a.iter_arg_type(&it) != kTypeArray) return;
    DBusMessageIter arr;
    a.iter_recurse(&it, &arr);
    while (a.iter_arg_type(&arr) != 0) {
        if (a.iter_arg_type(&arr) == kTypeString) {
            char* s = nullptr;
            a.iter_get_basic(&arr, &s);
            if (s) out.push_back(s);
        }
        if (!a.iter_next(&arr)) break;
    }
}

std::string join(const std::vector<std::string>& v, const char* sep) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) r += sep;
        r += v[i];
    }
    return r;
}

// Læs første boolean-argument af et reply.
bool replyBool(const DbusApi& a, DBusMessage* r, bool& out) {
    if (!r) return false;
    DBusMessageIter it;
    if (!a.msg_iter_init(r, &it)) return false;
    if (a.iter_arg_type(&it) != kTypeBoolean) return false;
    int v = 0;
    a.iter_get_basic(&it, &v);
    out = v != 0;
    return true;
}

// Rekursiv udtrækning af doubles (håndterer av/a(d)/struct m.m.).
int extractDoubles(const DbusApi& a, DBusMessageIter* it, double* out, int max, int depth) {
    int n = 0;
    if (depth > 4) return 0;
    while (n < max) {
        const int t = a.iter_arg_type(it);
        if (t == 0) break;
        if (t == kTypeDouble) {
            double v = 0;
            a.iter_get_basic(it, &v);
            out[n++] = v;
        } else if (t == kTypeInt32 || t == kTypeUInt32 || t == kTypeBoolean) {
            int v = 0;
            a.iter_get_basic(it, &v);
            out[n++] = static_cast<double>(v);
        } else if (t == kTypeInt64 || t == kTypeUInt64) {
            long long v = 0;
            a.iter_get_basic(it, &v);
            out[n++] = static_cast<double>(v);
        } else if (t == kTypeArray || t == kTypeVariant || t == kTypeStruct) {
            DBusMessageIter sub;
            a.iter_recurse(it, &sub);
            n += extractDoubles(a, &sub, out + n, max - n, depth + 1);
        }
        if (!a.iter_next(it)) break;
    }
    return n;
}

struct SignalInfo {
    std::string iface;
    std::string member;
    int idxX = -1, idxY = -1, idxZ = -1;  // position i double-listen (-1 = brug 0,1,2)
};

// Parse Introspect-XML for sensor-objektet: vælg data-signal (navn indeholder
// "data", ellers første signal) og "start"-metoden; find aksenavne i signalet.
SignalInfo pickSignal(const std::string& xml, std::string& startIface) {
    SignalInfo info;
    info.iface = "local.Sensor";
    info.member = "DataReceived";
    startIface = "local.Sensor";
    std::string bestIface, bestMember;
    bool haveAny = false;
    size_t pos = 0;
    std::string curIface;
    while (pos < xml.size()) {
        const size_t itag = xml.find("<interface ", pos);
        const size_t stag = xml.find("<signal ", pos);
        const size_t mtag = xml.find("<method ", pos);
        size_t next = xml.size();
        char kind = 0;
        if (itag != std::string::npos) { next = itag; kind = 'i'; }
        if (stag != std::string::npos && stag < next) { next = stag; kind = 's'; }
        if (mtag != std::string::npos && mtag < next) { next = mtag; kind = 'm'; }
        if (kind == 0) break;
        const size_t tagEnd = xml.find('>', next);
        if (tagEnd == std::string::npos) break;
        const std::string tag = xml.substr(next, tagEnd - next + 1);
        if (kind == 'i') {
            curIface = attrOf(tag, "name");
        } else if (kind == 's') {
            const std::string member = attrOf(tag, "name");
            if (!member.empty()) {
                if (!haveAny || containsNoCase(member, "data")) {
                    haveAny = true;
                    bestIface = curIface;
                    bestMember = member;
                }
            }
        } else if (kind == 'm') {
            if (attrOf(tag, "name") == "start" && startIface == "local.Sensor") {
                startIface = curIface.empty() ? "local.Sensor" : curIface;
            }
        }
        pos = tagEnd + 1;
    }
    if (haveAny) {
        info.iface = bestIface.empty() ? "local.Sensor" : bestIface;
        info.member = bestMember;
    }
    // Aksenavne fra signal-blokken (valgfrit): <arg type="d" name="x"/> ...
    if (haveAny) {
        const size_t sigPos = xml.find("<signal name=\"" + info.member + "\"");
        if (sigPos != std::string::npos) {
            const size_t end = xml.find("</signal>", sigPos);
            const std::string block =
                xml.substr(sigPos, end == std::string::npos ? std::string::npos : end - sigPos);
            int dIdx = 0;
            size_t p = 0;
            while ((p = block.find("<arg ", p)) != std::string::npos) {
                const size_t e = block.find('>', p);
                if (e == std::string::npos) break;
                const std::string atag = block.substr(p, e - p + 1);
                if (attrOf(atag, "type") == "d") {
                    const std::string an = attrOf(atag, "name");
                    if (iequals(an.c_str(), "x")) info.idxX = dIdx;
                    else if (iequals(an.c_str(), "y")) info.idxY = dIdx;
                    else if (iequals(an.c_str(), "z")) info.idxZ = dIdx;
                    ++dIdx;
                }
                p = e + 1;
            }
        }
    }
    return info;
}

volatile sig_atomic_t g_stop = 0;
void onStopSignal(int) { g_stop = 1; }

double nowSec() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

struct ChildCtx {
    DbusApi api;
    int fd = -1;
    std::string member;
    int idxX = -1, idxY = -1, idxZ = -1;
    long long received = 0;
    detail::AutoScaler scaler;
    std::vector<std::string> pending;  // buffres indtil autokalibrering er klar
};

void writeLine(int fd, double t, double x, double y, double z) {
    char buf[160];
    const int n = std::snprintf(buf, sizeof buf, "%.6f %.6f %.6f %.6f\n", t, x, y, z);
    if (n > 0) {
        ssize_t off = 0;
        while (off < n) {
            const ssize_t w = ::write(fd, buf + off, static_cast<size_t>(n - off));
            if (w <= 0) return;
            off += w;
        }
    }
}

int filterCb(DBusConnection*, DBusMessage* msg, void* user) {
    ChildCtx* c = static_cast<ChildCtx*>(user);
    if (c->api.msg_type(msg) != kMsgSignal) return 0;
    const char* member = c->api.msg_member(msg);
    if (!member || !iequals(member, c->member.c_str())) return 0;
    DBusMessageIter it;
    if (!c->api.msg_iter_init(msg, &it)) return 0;
    double vals[8] = {0};
    const int n = extractDoubles(c->api, &it, vals, 8, 0);
    if (n < 3) return 0;
    // heuristik: hvis første double ligner et timestamp (µs/ns, meget stort) og
    // de næste tre ligner accelerometer-værdier, så spring timestamp over
    int base = 0;
    if (n >= 4 && vals[0] > 1.0e6 && std::fabs(vals[1]) < 100.0 && std::fabs(vals[2]) < 100.0 &&
        std::fabs(vals[3]) < 100.0)
        base = 1;
    const int jx = c->idxX >= 0 && c->idxX < n ? c->idxX : base;
    const int jy = c->idxY >= 0 && c->idxY < n ? c->idxY : base + 1;
    const int jz = c->idxZ >= 0 && c->idxZ < n ? c->idxZ : base + 2;
    const double x = vals[jx], y = vals[jy], z = vals[jz];
    const double mag = std::sqrt(x * x + y * y + z * z);
    if (!c->scaler.calibrated()) {
        c->scaler.add(mag);
        char buf[160];
        std::snprintf(buf, sizeof buf, "%.6f %.6f %.6f %.6f", nowSec(), x, y, z);
        c->pending.push_back(buf);
        if (c->scaler.calibrated()) {
            const double s = c->scaler.scale();
            char hdr[200];
            std::snprintf(hdr, sizeof hdr, "# autokalibrering median|v|=%.4f skala=%.8f (-> g)\n",
                          c->scaler.lastMedian(), s);
            ssize_t off = 0;
            while (off < static_cast<ssize_t>(std::strlen(hdr))) {
                const ssize_t w = ::write(c->fd, hdr + off, std::strlen(hdr) - off);
                if (w <= 0) break;
                off += w;
            }
            for (const std::string& p : c->pending) {
                double t, px, py, pz;
                if (std::sscanf(p.c_str(), "%lf %lf %lf %lf", &t, &px, &py, &pz) == 4)
                    writeLine(c->fd, t, px * s, py * s, pz * s);
            }
            c->pending.clear();
        }
        return 0;
    }
    const double s = c->scaler.scale();
    writeLine(c->fd, nowSec(), x * s, y * s, z * s);
    ++c->received;
    return 0;
}

int sensordChildMain(int fd) {
    ::signal(SIGPIPE, SIG_IGN);
    ::signal(SIGTERM, onStopSignal);
    ::signal(SIGINT, onStopSignal);

    void* h = nullptr;
    const char* kLibCandidates[] = {"libdbus-1.so.3", "/usr/lib64/libdbus-1.so.3",
                                    "/usr/lib/libdbus-1.so.3", "libdbus-1.so"};
    for (const char* c : kLibCandidates) {
        h = ::dlopen(c, RTLD_NOW | RTLD_LOCAL);
        if (h) break;
    }
    if (!h) {
        clog("WARN", std::string("libdbus ikke fundet: ") + ::dlerror());
        return 3;
    }
    clog("INFO", "libdbus indlæst");
    DbusApi a;
    if (!loadApi(h, a)) {
        clog("WARN", "libdbus-1.so.3 manglede symboler — sensord ikke brugbar her");
        return 3;
    }
    DBusError err;
    a.error_init(&err);
    DBusConnection* conn = a.bus_get(kBusSystem, &err);
    if (!conn || a.error_is_set(&err)) {
        clog("WARN", std::string("systembus ikke tilgængelig: ") +
                         (err.message ? err.message : "?"));
        a.error_free(&err);
        return 4;
    }
    a.set_exit_on_disconnect(conn, 0);

    // 1) Find sensor-service på systembussen: prøv det kendte navn først,
    //    ellers ListNames og vælg et navn der indeholder "sensor".
    std::string service = "com.nokia.SensorService";
    bool owned = false;
    if (DBusMessage* r = call(a, conn, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", "NameHasOwner", service.c_str())) {
        replyBool(a, r, owned);
        a.msg_unref(r);
    }
    if (!owned) {
        std::vector<std::string> names;
        if (DBusMessage* r = call(a, conn, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                  "org.freedesktop.DBus", "ListNames", nullptr)) {
            replyStringArray(a, r, names);
            a.msg_unref(r);
        }
        clog("INFO", "ListNames: " + std::to_string(names.size()) + " navne totalt; med 'sensor': " +
                         [&] {
                             std::vector<std::string> hits;
                             for (const std::string& n : names)
                                 if (containsNoCase(n, "sensor")) hits.push_back(n);
                             return hits.empty() ? std::string("(ingen)") : join(hits, ", ");
                         }());
        std::string best;
        for (const std::string& n : names) {
            if (!containsNoCase(n, "sensor")) continue;
            if (best.empty() || (containsNoCase(n, "nokia") && !containsNoCase(best, "nokia")))
                best = n;
        }
        if (best.empty()) {
            clog("WARN", "ingen sensor-service fundet på systembussen");
            a.conn_unref(conn);
            return 5;
        }
        service = best;
    }
    clog("INFO", "service=" + service + (owned ? " (kendt navn OK)" : " (fundet via ListNames)"));

    // 2) Find manager-objekt + accelerometer-node via Introspect.
    std::string manager = "/SensorManager";
    std::string managerXml;
    const char* kManagers[] = {"/SensorManager", "/"};
    for (const char* m : kManagers) {
        std::string x;
        if (DBusMessage* r = call(a, conn, service.c_str(), m,
                                  "org.freedesktop.DBus.Introspectable", "Introspect", nullptr)) {
            replyString(a, r, x);
            a.msg_unref(r);
        }
        if (!x.empty()) {
            manager = m;
            managerXml = x;
            break;
        }
    }
    std::string sensorId = "accelerometer";
    {
        size_t p = 0;
        while ((p = managerXml.find("<node name=\"", p)) != std::string::npos) {
            const size_t b = p + 12;
            const size_t e = managerXml.find('"', b);
            if (e == std::string::npos) break;
            const std::string node = managerXml.substr(b, e - b);
            if (containsNoCase(node, "accel")) {
                sensorId = node;
                break;
            }
            p = e + 1;
        }
    }
    const std::string sensorPath = manager + (manager == "/" ? "" : "/") + sensorId;
    clog("INFO", "manager=" + manager + " sensorId=" + sensorId + " path=" + sensorPath);

    // 3) loadPlugin/requestSensor — fejl her er ikke fatale (auto-load).
    const std::string kManagerIface = "local.SensorManager";
    const std::vector<std::string> plugins = {sensorId, sensorId + "adaptor", sensorId + "sensor"};
    for (const std::string& p : plugins) {
        bool ok = false;
        if (DBusMessage* r = call(a, conn, service.c_str(), manager.c_str(),
                                  kManagerIface.c_str(), "loadPlugin", p.c_str())) {
            replyBool(a, r, ok);
            a.msg_unref(r);
        }
        clog("INFO", "loadPlugin(" + p + ") -> " + (ok ? "true" : "false/fejl"));
        if (ok) break;
    }
    clog("INFO", "manager-API: " + summarizeXml(managerXml));
    // sensorfw: requestSensor(id, pid) har signatur "sx" og returnerer session-id (int)
    {
        int session = -1;
        if (DBusMessage* r = callStrInt64(a, conn, service.c_str(), manager.c_str(),
                                          kManagerIface.c_str(), "requestSensor",
                                          sensorId.c_str(), static_cast<long long>(::getpid()))) {
            replyInt(a, r, session);
            a.msg_unref(r);
        }
        clog("INFO", "requestSensor(" + sensorId + ", pid) -> session=" + std::to_string(session));
    }

    std::string xml;
    if (DBusMessage* r = call(a, conn, service.c_str(), sensorPath.c_str(),
                              "org.freedesktop.DBus.Introspectable", "Introspect", nullptr)) {
        replyString(a, r, xml);
        a.msg_unref(r);
    }
    clog("INFO", "sensor-API: " + summarizeXml(xml));
    std::string startIface;
    const SignalInfo sig = pickSignal(xml, startIface);

    if (DBusMessage* r = call(a, conn, service.c_str(), sensorPath.c_str(), startIface.c_str(),
                              "start", nullptr))
        a.msg_unref(r);

    const std::string rule = std::string("type='signal',path='") + sensorPath +
                             "',interface='" + sig.iface + "',member='" + sig.member + "'";
    a.error_init(&err);
    a.bus_add_match(conn, rule.c_str(), &err);  // void — fejl står i err
    if (a.error_is_set(&err)) {
        clog("WARN", std::string("add_match('") + rule + "') fejlede: " +
                         (err.message ? err.message : "?") + " — prøver bredere match");
        a.error_free(&err);
        a.error_init(&err);
        const std::string broad = std::string("type='signal',path='") + sensorPath + "'";
        a.bus_add_match(conn, broad.c_str(), &err);
        if (a.error_is_set(&err)) {
            clog("WARN", std::string("bred add_match fejlede: ") + (err.message ? err.message : "?"));
            a.error_free(&err);
        }
    } else {
        a.error_free(&err);
    }

    ChildCtx ctx;
    ctx.api = a;
    ctx.fd = fd;
    ctx.member = sig.member;
    ctx.idxX = sig.idxX;
    ctx.idxY = sig.idxY;
    ctx.idxZ = sig.idxZ;
    a.conn_add_filter(conn, reinterpret_cast<void*>(&filterCb), &ctx, nullptr);

    char hdr[256];
    std::snprintf(hdr, sizeof hdr, "# sensord service=%s path=%s signal=%s.%s\n",
                  service.c_str(), sensorPath.c_str(), sig.iface.c_str(), sig.member.c_str());
    ssize_t off = 0;
    while (off < static_cast<ssize_t>(std::strlen(hdr))) {
        const ssize_t w = ::write(fd, hdr + off, std::strlen(hdr) - off);
        if (w <= 0) break;
        off += w;
    }
    clog("INFO", std::string("lytter på ") + sig.iface + "." + sig.member + " på " + sensorPath);

    const double t0 = nowSec();
    double lastHb = t0;
    while (!g_stop) {
        if (!a.read_write_dispatch(conn, 200)) break;
        const double t = nowSec();
        if (t - lastHb >= 2.0) {
            lastHb = t;
            char m[160];
            std::snprintf(m, sizeof m, "dispatch kører — modtaget %lld prøver (%.0fs)",
                          ctx.received, t - t0);
            clog("INFO", m);
        }
    }
    a.conn_unref(conn);
    return 0;
}

// Læs én linje fra fd med poll-timeout; buffer overskydende bytes i buf.
// Returnerer true hvis en linje blev læst.
bool readLineBuffered(int fd, int timeoutMs, std::string& buf, std::string& out) {
    for (;;) {
        const size_t nl = buf.find('\n');
        if (nl != std::string::npos) {
            out = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            return true;
        }
        struct pollfd pfd { fd, POLLIN, 0 };
        const int r = ::poll(&pfd, 1, timeoutMs);
        if (r <= 0) return false;
        char tmp[4096];
        const ssize_t n = ::read(fd, tmp, sizeof tmp);
        if (n <= 0) return false;  // EOF eller fejl
        buf.append(tmp, static_cast<size_t>(n));
    }
}

class SensordSource : public IAccelSource {
public:
    std::string name() const override { return "sensord"; }
    std::string detail() const override { return detail_; }

    bool open() override {
        int fds[2];
        if (::pipe(fds) != 0) return false;
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(fds[0]);
            ::close(fds[1]);
            return false;
        }
        if (pid == 0) {
            ::close(fds[0]);
            const int rc = sensordChildMain(fds[1]);
            ::close(fds[1]);
            ::_exit(rc);
        }
        ::close(fds[1]);
        fd_ = fds[0];
        pid_ = pid;
        std::string header;
        if (readLineBuffered(fd_, 8000, buf_, header)) {
            if (!header.empty() && header[0] == '#')
                detail_ = header.substr(1);
            else
                buf_ = header + "\n" + buf_;  // var en datalinje — behold den
        } else {
            clog("WARN", "sensord-child svarede ikke (ingen systembus/sensord?)");
            close();
            return false;
        }
        if (detail_.empty()) detail_ = "sensord via system-D-Bus";
        return true;
    }

    bool read(AccelSample& out, int timeoutMs) override {
        if (fd_ < 0) return false;
        for (;;) {
            std::string line;
            if (!readLineBuffered(fd_, timeoutMs, buf_, line)) return false;
            if (line.empty() || line[0] == '#') continue;
            double t = 0, x = 0, y = 0, z = 0;
            if (std::sscanf(line.c_str(), "%lf %lf %lf %lf", &t, &x, &y, &z) == 4) {
                out = {t, x, y, z};
                return true;
            }
        }
    }

    void close() override {
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            int st = 0;
            ::waitpid(pid_, &st, 0);
            pid_ = -1;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    ~SensordSource() override { close(); }

private:
    int fd_ = -1;
    pid_t pid_ = -1;
    std::string detail_;
    std::string buf_;
};

}  // namespace

std::unique_ptr<IAccelSource> makeSensordSource() {
    return std::unique_ptr<IAccelSource>(new SensordSource());
}

}  // namespace skyggelund::sensors
