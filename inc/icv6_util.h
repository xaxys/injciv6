/*
 * injciv6 v2 - common utilities: endpoints, time, string helpers.
 * Header-only, Winsock based (no hooked functions are called here except
 * inet_ntop / inet_pton which are never hooked).
 */
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <string>

namespace icv6 {

inline uint64_t now_ms() { return GetTickCount64(); }

inline uint64_t unix_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t - 116444736000000000ULL) / 10000ULL;
}

/* A real (or virtual) UDP endpoint. family: 0 none, 1 IPv4, 2 IPv6 (wire encoding). */
struct Endpoint {
    uint8_t family = 0;
    uint16_t port = 0; /* host order */
    uint8_t addr[16] = {0};
    uint32_t scope_id = 0; /* IPv6 only, not compared */

    bool valid() const { return family == 1 || family == 2; }
    int addr_len() const { return family == 1 ? 4 : (family == 2 ? 16 : 0); }

    bool same_addr(const Endpoint &o) const {
        return family == o.family && memcmp(addr, o.addr, addr_len()) == 0;
    }
    bool operator==(const Endpoint &o) const { return same_addr(o) && port == o.port; }
    bool operator!=(const Endpoint &o) const { return !(*this == o); }
    bool operator<(const Endpoint &o) const {
        if (family != o.family) return family < o.family;
        int c = memcmp(addr, o.addr, 16);
        if (c != 0) return c < 0;
        return port < o.port;
    }

    /* IPv4 helpers: v4 is the big-endian u32 form (169.254.254.1 == 0xA9FEFE01) */
    static Endpoint v4(uint32_t ip_be_u32, uint16_t port) {
        Endpoint e;
        e.family = 1;
        e.port = port;
        e.addr[0] = (uint8_t)(ip_be_u32 >> 24);
        e.addr[1] = (uint8_t)(ip_be_u32 >> 16);
        e.addr[2] = (uint8_t)(ip_be_u32 >> 8);
        e.addr[3] = (uint8_t)ip_be_u32;
        return e;
    }
    uint32_t v4_u32() const {
        return ((uint32_t)addr[0] << 24) | ((uint32_t)addr[1] << 16) | ((uint32_t)addr[2] << 8) | addr[3];
    }

    static Endpoint from_sockaddr(const sockaddr *sa, int len) {
        Endpoint e;
        if (!sa) return e;
        if (sa->sa_family == AF_INET && len >= (int)sizeof(sockaddr_in)) {
            const sockaddr_in *s4 = (const sockaddr_in *)sa;
            e.family = 1;
            e.port = ntohs(s4->sin_port);
            memcpy(e.addr, &s4->sin_addr, 4);
        } else if (sa->sa_family == AF_INET6 && len >= (int)sizeof(sockaddr_in6)) {
            const sockaddr_in6 *s6 = (const sockaddr_in6 *)sa;
            /* Map v4-mapped IPv6 back to IPv4 */
            static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
            if (memcmp(&s6->sin6_addr, mapped, 12) == 0) {
                e.family = 1;
                memcpy(e.addr, ((const uint8_t *)&s6->sin6_addr) + 12, 4);
            } else {
                e.family = 2;
                memcpy(e.addr, &s6->sin6_addr, 16);
                e.scope_id = s6->sin6_scope_id;
            }
            e.port = ntohs(s6->sin6_port);
        }
        return e;
    }

    /* Returns sockaddr length, 0 when invalid */
    int to_sockaddr(sockaddr_storage *ss) const {
        memset(ss, 0, sizeof(*ss));
        if (family == 1) {
            sockaddr_in *s4 = (sockaddr_in *)ss;
            s4->sin_family = AF_INET;
            s4->sin_port = htons(port);
            memcpy(&s4->sin_addr, addr, 4);
            return (int)sizeof(sockaddr_in);
        }
        if (family == 2) {
            sockaddr_in6 *s6 = (sockaddr_in6 *)ss;
            s6->sin6_family = AF_INET6;
            s6->sin6_port = htons(port);
            memcpy(&s6->sin6_addr, addr, 16);
            s6->sin6_scope_id = scope_id;
            return (int)sizeof(sockaddr_in6);
        }
        return 0;
    }

    std::string addr_str() const {
        char buf[INET6_ADDRSTRLEN + 1] = {0};
        if (family == 1) inet_ntop(AF_INET, (void *)addr, buf, sizeof(buf));
        else if (family == 2) inet_ntop(AF_INET6, (void *)addr, buf, sizeof(buf));
        else return "none";
        return buf;
    }

    std::string str() const {
        if (family == 2) return "[" + addr_str() + "]:" + std::to_string(port);
        if (family == 1) return addr_str() + ":" + std::to_string(port);
        return "none";
    }
};

inline bool is_limited_broadcast(const Endpoint &e) {
    return e.family == 1 && e.v4_u32() == 0xFFFFFFFFu;
}

/* Parse "1.2.3.4", "1.2.3.4:5", "::1", "[::1]", "[::1]:5", "name", "name:5".
 * Fills host (without brackets) and port (0 if absent). Returns false on syntax error. */
inline bool split_host_port(const std::string &in, std::string &host, uint16_t &port) {
    std::string s = in;
    /* trim */
    size_t b = s.find_first_not_of(" \t\r\n");
    size_t e = s.find_last_not_of(" \t\r\n");
    if (b == std::string::npos) { host.clear(); port = 0; return true; }
    s = s.substr(b, e - b + 1);
    port = 0;
    if (s[0] == '[') {
        size_t close = s.find(']');
        if (close == std::string::npos) return false;
        host = s.substr(1, close - 1);
        std::string rest = s.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':' || rest.size() < 2) return false;
            char *endp = NULL;
            long p = strtol(rest.c_str() + 1, &endp, 10);
            if (*endp != 0 || p <= 0 || p > 65535) return false;
            port = (uint16_t)p;
        }
        return !host.empty();
    }
    size_t first = s.find(':');
    size_t last = s.rfind(':');
    if (first != std::string::npos && first == last) {
        /* exactly one colon: host:port */
        host = s.substr(0, first);
        char *endp = NULL;
        long p = strtol(s.c_str() + first + 1, &endp, 10);
        if (*endp != 0 || p <= 0 || p > 65535) return false;
        port = (uint16_t)p;
        return !host.empty();
    }
    host = s; /* bare IPv6 or name */
    return true;
}

/* Safe UTF-8 copy into fixed buffer (always NUL terminated, never splits a UTF-8 sequence) */
inline void copy_utf8(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) n--; /* back to lead byte */
    }
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

inline std::string wide_to_utf8(const std::wstring &w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

inline std::wstring utf8_to_wide(const std::string &s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

/* Saves and restores GetLastError / WSAGetLastError around a scope. */
struct ErrorPreserver {
    DWORD last;
    int wsa;
    ErrorPreserver() : last(GetLastError()), wsa(WSAGetLastError()) {}
    ~ErrorPreserver() { WSASetLastError(wsa); SetLastError(last); }
};

/* Small RAII wrappers */
struct CritSec {
    CRITICAL_SECTION cs;
    CritSec() { InitializeCriticalSectionAndSpinCount(&cs, 1000); }
    ~CritSec() { DeleteCriticalSection(&cs); }
    void lock() { EnterCriticalSection(&cs); }
    void unlock() { LeaveCriticalSection(&cs); }
    CritSec(const CritSec &) = delete;
    CritSec &operator=(const CritSec &) = delete;
};

struct CsGuard {
    CritSec &c;
    explicit CsGuard(CritSec &c_) : c(c_) { c.lock(); }
    ~CsGuard() { c.unlock(); }
};

struct SrwShared {
    SRWLOCK *l;
    explicit SrwShared(SRWLOCK *l_) : l(l_) { AcquireSRWLockShared(l); }
    ~SrwShared() { ReleaseSRWLockShared(l); }
};

struct SrwExclusive {
    SRWLOCK *l;
    explicit SrwExclusive(SRWLOCK *l_) : l(l_) { AcquireSRWLockExclusive(l); }
    ~SrwExclusive() { ReleaseSRWLockExclusive(l); }
};

} // namespace icv6
