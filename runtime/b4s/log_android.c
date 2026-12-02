/* Android implementation of pcport/log.h: every line goes to logcat (tag "B4S/<subsystem>")
 * and to stderr, so adb shell runs and the app share one log path. The PC port's ring
 * buffer and crash dump (log.cpp) are Windows-only and not needed here. */
#include "log.h"

#include <android/log.h>
#include <stdarg.h>
#include <stdio.h>

static const int android_priority[] = {ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN,
                                       ANDROID_LOG_ERROR, ANDROID_LOG_FATAL};
static const char *const level_name[] = {"DEBUG", "INFO ", "WARN ", "ERROR", "FATAL"};

void log_init(void) {}
void log_shutdown(void) {}
void log_dump_ring_buffer(const char *target_path) { (void)target_path; }

void log_write(LogLevel level, const char *subsystem, const char *fmt, ...) {
    if ((unsigned)level > LOG_LEVEL_FATAL) level = LOG_LEVEL_INFO;
    char line[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    char tag[48];
    snprintf(tag, sizeof tag, "B4S/%s", subsystem ? subsystem : "runtime");
    __android_log_write(android_priority[level], tag, line);
    fprintf(stderr, "[%s] [%-8s] %s\n", level_name[level], subsystem ? subsystem : "runtime", line);
}
