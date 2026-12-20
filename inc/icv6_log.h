/*
 * injciv6 v2 - logger. Never clobbers GetLastError()/WSAGetLastError(),
 * thread safe, keeps the file handle open (no fopen per line), UTF-8.
 */
#pragma once

#include <string>

namespace icv6 {

enum LogLevel { LOG_OFF = 0, LOG_ERROR = 1, LOG_INFO = 2, LOG_DEBUG = 3 };

typedef void (*LogSink)(const char *line);

void log_open(const std::wstring &path);
void log_close();
void log_set_level(int level);
int log_get_level();
void log_set_sink(LogSink sink); /* receives every formatted line (without newline) */
void logf(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

inline bool log_enabled(int level) { return level <= log_get_level(); }

} // namespace icv6

#define ICV6_LOG(level, ...)                                  \
    do {                                                      \
        if (icv6::log_enabled(level)) icv6::logf(level, __VA_ARGS__); \
    } while (0)
#define LOGE(...) ICV6_LOG(icv6::LOG_ERROR, __VA_ARGS__)
#define LOGI(...) ICV6_LOG(icv6::LOG_INFO, __VA_ARGS__)
#define LOGD(...) ICV6_LOG(icv6::LOG_DEBUG, __VA_ARGS__)
