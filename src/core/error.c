/*
 * EBLite - Error Handling Implementation
 */

#include "error.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

/* ============================================================================
 * Global State
 * ============================================================================ */

static eb_log_level g_log_level = EB_LOG_INFO;
static eb_log_callback g_log_callback = NULL;
static void *g_log_callback_ctx = NULL;
static FILE *g_log_file = NULL;
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static eb_assert_handler g_assert_handler = NULL;

/* Thread-local error context */
static __thread eb_error_ctx tl_error_ctx = {0};

/* Error code names */
static const char *error_names[] = {
    [EB_OK]         = "OK",
    [EB_ERROR]      = "ERROR",
    [EB_NOMEM]      = "NOMEM",
    [EB_IOERR]      = "IOERR",
    [EB_CORRUPT]    = "CORRUPT",
    [EB_NOTFOUND]   = "NOTFOUND",
    [EB_EXISTS]     = "EXISTS",
    [EB_CONSTRAINT] = "CONSTRAINT",
    [EB_MISMATCH]   = "MISMATCH",
    [EB_BUSY]       = "BUSY",
    [EB_LOCKED]     = "LOCKED",
    [EB_READONLY]   = "READONLY",
    [EB_INTERRUPT]  = "INTERRUPT",
    [EB_FULL]       = "FULL",
    [EB_CANTOPEN]   = "CANTOPEN",
    [EB_PROTOCOL]   = "PROTOCOL",
    [EB_SCHEMA]     = "SCHEMA",
    [EB_TOOBIG]     = "TOOBIG",
    [EB_RANGE]      = "RANGE",
    [EB_SYNTAX]     = "SYNTAX",
    [EB_ABORT]      = "ABORT",
    [EB_DEADLOCK]   = "DEADLOCK",
    [EB_TIMEOUT]    = "TIMEOUT",
    [EB_AUTH]       = "AUTH",
    [EB_NETWORK]    = "NETWORK",
    [EB_CLUSTER]    = "CLUSTER",
    [EB_NOTLEADER]  = "NOTLEADER",
    [EB_INTERNAL]   = "INTERNAL",
    [EB_ASSERT]     = "ASSERT",
};

/* Log level names */
static const char *level_names[] = {
    [EB_LOG_TRACE] = "TRACE",
    [EB_LOG_DEBUG] = "DEBUG",
    [EB_LOG_INFO]  = "INFO",
    [EB_LOG_WARN]  = "WARN",
    [EB_LOG_ERROR] = "ERROR",
    [EB_LOG_FATAL] = "FATAL",
};

/* Log level colors (ANSI) */
static const char *level_colors[] = {
    [EB_LOG_TRACE] = "\x1b[90m",      /* Gray */
    [EB_LOG_DEBUG] = "\x1b[36m",      /* Cyan */
    [EB_LOG_INFO]  = "\x1b[32m",      /* Green */
    [EB_LOG_WARN]  = "\x1b[33m",      /* Yellow */
    [EB_LOG_ERROR] = "\x1b[31m",      /* Red */
    [EB_LOG_FATAL] = "\x1b[35m",      /* Magenta */
};

#define ANSI_RESET "\x1b[0m"

/* ============================================================================
 * Error Context Implementation
 * ============================================================================ */

eb_error_ctx *eb_error_get_ctx(void) {
    return &tl_error_ctx;
}

eb_error eb_error_set(eb_error code, const char *file, int line, const char *func,
                      const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    eb_error result = eb_error_setv(code, file, line, func, fmt, args);
    va_end(args);
    return result;
}

eb_error eb_error_setv(eb_error code, const char *file, int line, const char *func,
                       const char *fmt, va_list args) {
    tl_error_ctx.code = code;
    tl_error_ctx.file = file;
    tl_error_ctx.line = line;
    tl_error_ctx.func = func;

    if (fmt) {
        vsnprintf(tl_error_ctx.message, sizeof(tl_error_ctx.message), fmt, args);
    } else {
        tl_error_ctx.message[0] = '\0';
    }

    /* Log errors at ERROR level or above */
    if (code != EB_OK && g_log_level <= EB_LOG_ERROR) {
        eb_log(EB_LOG_ERROR, file, line, func, "[%s] %s",
               eb_error_name(code), tl_error_ctx.message);
    }

    return code;
}

void eb_error_clear(void) {
    tl_error_ctx.code = EB_OK;
    tl_error_ctx.message[0] = '\0';
    tl_error_ctx.file = NULL;
    tl_error_ctx.line = 0;
    tl_error_ctx.func = NULL;
}

eb_error eb_error_code(void) {
    return tl_error_ctx.code;
}

const char *eb_error_message(void) {
    return tl_error_ctx.message;
}

const char *eb_error_name(eb_error code) {
    if (code >= 0 && code <= EB_ASSERT) {
        return error_names[code];
    }
    return "UNKNOWN";
}

/* ============================================================================
 * Logging Implementation
 * ============================================================================ */

void eb_log_set_level(eb_log_level level) {
    g_log_level = level;
}

eb_log_level eb_log_get_level(void) {
    return g_log_level;
}

void eb_log_set_callback(eb_log_callback cb, void *ctx) {
    g_log_callback = cb;
    g_log_callback_ctx = ctx;
}

void eb_log_set_file(const char *path) {
    pthread_mutex_lock(&g_log_mutex);

    if (g_log_file && g_log_file != stderr) {
        fclose(g_log_file);
    }

    if (path) {
        g_log_file = fopen(path, "a");
        if (!g_log_file) {
            g_log_file = stderr;
        }
    } else {
        g_log_file = NULL;
    }

    pthread_mutex_unlock(&g_log_mutex);
}

void eb_log_close_file(void) {
    pthread_mutex_lock(&g_log_mutex);

    if (g_log_file && g_log_file != stderr) {
        fclose(g_log_file);
        g_log_file = NULL;
    }

    pthread_mutex_unlock(&g_log_mutex);
}

static void format_timestamp(char *buf, size_t len) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);

    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);

    size_t written = strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm);
    if (written < len) {
        snprintf(buf + written, len - written, ".%03ld",
                 ts.tv_nsec / 1000000);
    }
}

static const char *extract_filename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void eb_log(eb_log_level level, const char *file, int line, const char *func,
            const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    eb_logv(level, file, line, func, fmt, args);
    va_end(args);
}

void eb_logv(eb_log_level level, const char *file, int line, const char *func,
             const char *fmt, va_list args) {
    /* Check log level */
    if (level < g_log_level) {
        return;
    }

    /* Format message */
    char message[1024];
    vsnprintf(message, sizeof(message), fmt, args);

    /* Call custom callback if set */
    if (g_log_callback) {
        g_log_callback(level, file, line, func, message, g_log_callback_ctx);
        return;
    }

    /* Format timestamp */
    char timestamp[32];
    format_timestamp(timestamp, sizeof(timestamp));

    /* Extract filename from path */
    const char *filename = extract_filename(file);

    pthread_mutex_lock(&g_log_mutex);

    FILE *out = g_log_file ? g_log_file : stderr;
    bool use_color = (out == stderr) && isatty(fileno(stderr));

    if (use_color) {
        fprintf(out, "%s%s %s%-5s%s %s:%d %s(): %s\n",
                "\x1b[90m", timestamp, ANSI_RESET,
                level_colors[level], level_names[level],
                ANSI_RESET,
                filename, line, func, message);
    } else {
        fprintf(out, "%s %-5s %s:%d %s(): %s\n",
                timestamp, level_names[level],
                filename, line, func, message);
    }

    fflush(out);

    pthread_mutex_unlock(&g_log_mutex);
}

/* ============================================================================
 * Assertions Implementation
 * ============================================================================ */

void eb_assert_fail(const char *cond, const char *file, int line, const char *func) {
    eb_assert_fail_msg(cond, file, line, func, NULL);
}

void eb_assert_fail_msg(const char *cond, const char *file, int line, const char *func,
                        const char *fmt, ...) {
    char message[512] = {0};

    if (fmt) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(message, sizeof(message), fmt, args);
        va_end(args);
    }

    /* Call custom handler if set */
    if (g_assert_handler) {
        g_assert_handler(cond, file, line, func, message);
        return;
    }

    /* Default behavior: log and abort */
    eb_log(EB_LOG_FATAL, file, line, func,
           "Assertion failed: %s%s%s",
           cond,
           message[0] ? " - " : "",
           message);

    /* Print stack trace if available (platform-specific) */
#ifdef __GLIBC__
    void *array[32];
    int size = backtrace(array, 32);
    char **strings = backtrace_symbols(array, size);
    if (strings) {
        fprintf(stderr, "Stack trace:\n");
        for (int i = 0; i < size; i++) {
            fprintf(stderr, "  %s\n", strings[i]);
        }
        free(strings);
    }
#endif

    abort();
}

void eb_set_assert_handler(eb_assert_handler handler) {
    g_assert_handler = handler;
}
