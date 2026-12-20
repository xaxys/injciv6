#include "icv6_log.h"
#include "icv6_util.h"

#include <stdarg.h>
#include <stdio.h>
#include <time.h>

namespace icv6 {

static CritSec g_log_cs;
static HANDLE g_log_file = INVALID_HANDLE_VALUE;
static volatile LONG g_log_level = LOG_INFO;
static LogSink g_log_sink = NULL;
static std::wstring g_log_path;
static const LONGLONG kMaxLogSize = 4 * 1024 * 1024;

void log_open(const std::wstring &path) {
    ErrorPreserver ep;
    CsGuard g(g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) CloseHandle(g_log_file);
    g_log_path = path;
    g_log_file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

void log_close() {
    ErrorPreserver ep;
    CsGuard g(g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) CloseHandle(g_log_file);
    g_log_file = INVALID_HANDLE_VALUE;
    g_log_sink = NULL;
}

void log_set_level(int level) { InterlockedExchange(&g_log_level, level); }
int log_get_level() { return (int)g_log_level; }

void log_set_sink(LogSink sink) {
    CsGuard g(g_log_cs);
    g_log_sink = sink;
}

static void rotate_if_needed() {
    LARGE_INTEGER sz;
    if (g_log_file == INVALID_HANDLE_VALUE || !GetFileSizeEx(g_log_file, &sz)) return;
    if (sz.QuadPart < kMaxLogSize) return;
    CloseHandle(g_log_file);
    g_log_file = CreateFileW(g_log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_file);
        g_log_file = CreateFileW(g_log_path.c_str(), FILE_APPEND_DATA,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
    }
}

void logf(int level, const char *fmt, ...) {
    if (level > (int)g_log_level || level <= LOG_OFF) return;
    ErrorPreserver ep; /* never clobber the caller's error codes */

    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    /* strip trailing newlines */
    size_t len = strlen(msg);
    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) msg[--len] = 0;

    SYSTEMTIME st;
    GetLocalTime(&st);
    const char *lv = level == LOG_ERROR ? "E" : (level == LOG_INFO ? "I" : "D");
    char line[1200];
    int ln = snprintf(line, sizeof(line), "[%04d-%02d-%02d %02d:%02d:%02d.%03d] [%s] [T%lu] %s", st.wYear, st.wMonth,
                      st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, lv, GetCurrentThreadId(), msg);
    if (ln < 0) return;
    if (ln >= (int)sizeof(line)) ln = (int)sizeof(line) - 1;

    CsGuard g(g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        rotate_if_needed();
        DWORD written = 0;
        WriteFile(g_log_file, line, (DWORD)ln, &written, NULL);
        WriteFile(g_log_file, "\r\n", 2, &written, NULL);
    }
    if (g_log_sink) {
        /* the sink gets a shorter form: time + level + message */
        char shortline[256];
        snprintf(shortline, sizeof(shortline), "%02d:%02d:%02d [%s] %s", st.wHour, st.wMinute, st.wSecond, lv, msg);
        g_log_sink(shortline);
    }
}

} // namespace icv6
