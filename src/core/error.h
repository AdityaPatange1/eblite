/*
 * EBLite - Error Handling
 *
 * Provides error codes, error messages, and logging functionality.
 */

#ifndef EBLITE_CORE_ERROR_H
#define EBLITE_CORE_ERROR_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

/* Error codes (matches public API) */
typedef enum eb_error {
    EB_OK = 0,
    EB_ERROR,               /* Generic error */
    EB_NOMEM,               /* Out of memory */
    EB_IOERR,               /* I/O error */
    EB_CORRUPT,             /* Database corruption */
    EB_NOTFOUND,            /* Not found */
    EB_EXISTS,              /* Already exists */
    EB_CONSTRAINT,          /* Constraint violation */
    EB_MISMATCH,            /* Type mismatch */
    EB_BUSY,                /* Resource busy */
    EB_LOCKED,              /* Resource locked */
    EB_READONLY,            /* Read-only */
    EB_INTERRUPT,           /* Interrupted */
    EB_FULL,                /* Storage full */
    EB_CANTOPEN,            /* Cannot open */
    EB_PROTOCOL,            /* Protocol error */
    EB_SCHEMA,              /* Schema error */
    EB_TOOBIG,              /* Value too big */
    EB_RANGE,               /* Out of range */
    EB_SYNTAX,              /* Syntax error */
    EB_ABORT,               /* Aborted */
    EB_DEADLOCK,            /* Deadlock detected */
    EB_TIMEOUT,             /* Timeout */
    EB_AUTH,                /* Authorization error */
    EB_NETWORK,             /* Network error */
    EB_CLUSTER,             /* Cluster error */
    EB_NOTLEADER,           /* Not cluster leader */
    EB_INTERNAL,            /* Internal error */
    EB_ASSERT,              /* Assertion failed */
} eb_error;

/* Log levels */
typedef enum eb_log_level {
    EB_LOG_TRACE = 0,
    EB_LOG_DEBUG,
    EB_LOG_INFO,
    EB_LOG_WARN,
    EB_LOG_ERROR,
    EB_LOG_FATAL,
    EB_LOG_OFF,             /* Disable all logging */
} eb_log_level;

/* ============================================================================
 * Error Context
 * ============================================================================ */

/* Error context for detailed error information */
typedef struct eb_error_ctx {
    eb_error code;
    char message[512];
    const char *file;
    int line;
    const char *func;
} eb_error_ctx;

/* Thread-local error context */
eb_error_ctx *eb_error_get_ctx(void);

/* Set error with context */
eb_error eb_error_set(eb_error code, const char *file, int line, const char *func,
                      const char *fmt, ...);

/* Set error with va_list */
eb_error eb_error_setv(eb_error code, const char *file, int line, const char *func,
                       const char *fmt, va_list args);

/* Clear error */
void eb_error_clear(void);

/* Get error code */
eb_error eb_error_code(void);

/* Get error message */
const char *eb_error_message(void);

/* Get error code name as string */
const char *eb_error_name(eb_error code);

/* Convenience macros for setting errors */
#define EB_ERROR(code, ...) \
    eb_error_set((code), __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_ERROR_OOM() \
    eb_error_set(EB_NOMEM, __FILE__, __LINE__, __func__, "Out of memory")

#define EB_ERROR_IO(msg) \
    eb_error_set(EB_IOERR, __FILE__, __LINE__, __func__, "%s", (msg))

/* ============================================================================
 * Logging
 * ============================================================================ */

/* Log callback type */
typedef void (*eb_log_callback)(eb_log_level level, const char *file, int line,
                                 const char *func, const char *message, void *ctx);

/* Set minimum log level */
void eb_log_set_level(eb_log_level level);

/* Get current log level */
eb_log_level eb_log_get_level(void);

/* Set log callback */
void eb_log_set_callback(eb_log_callback cb, void *ctx);

/* Set log output file */
void eb_log_set_file(const char *path);

/* Close log file */
void eb_log_close_file(void);

/* Log message */
void eb_log(eb_log_level level, const char *file, int line, const char *func,
            const char *fmt, ...);

/* Log message with va_list */
void eb_logv(eb_log_level level, const char *file, int line, const char *func,
             const char *fmt, va_list args);

/* Convenience macros for logging */
#define EB_LOG_TRACE(...) \
    eb_log(EB_LOG_TRACE, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_LOG_DEBUG(...) \
    eb_log(EB_LOG_DEBUG, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_LOG_INFO(...) \
    eb_log(EB_LOG_INFO, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_LOG_WARN(...) \
    eb_log(EB_LOG_WARN, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_LOG_ERROR(...) \
    eb_log(EB_LOG_ERROR, __FILE__, __LINE__, __func__, __VA_ARGS__)

#define EB_LOG_FATAL(...) \
    eb_log(EB_LOG_FATAL, __FILE__, __LINE__, __func__, __VA_ARGS__)

/* ============================================================================
 * Assertions and Debugging
 * ============================================================================ */

/* Debug assertion (only in debug builds) */
#ifdef DEBUG
#define EB_ASSERT(cond) \
    do { \
        if (!(cond)) { \
            eb_assert_fail(#cond, __FILE__, __LINE__, __func__); \
        } \
    } while (0)

#define EB_ASSERT_MSG(cond, ...) \
    do { \
        if (!(cond)) { \
            eb_assert_fail_msg(#cond, __FILE__, __LINE__, __func__, __VA_ARGS__); \
        } \
    } while (0)
#else
#define EB_ASSERT(cond) ((void)0)
#define EB_ASSERT_MSG(cond, ...) ((void)0)
#endif

/* Production assertion (always active) */
#define EB_VERIFY(cond) \
    do { \
        if (!(cond)) { \
            eb_assert_fail(#cond, __FILE__, __LINE__, __func__); \
        } \
    } while (0)

/* Assertion failure handlers */
void eb_assert_fail(const char *cond, const char *file, int line, const char *func);
void eb_assert_fail_msg(const char *cond, const char *file, int line, const char *func,
                        const char *fmt, ...);

/* Set custom assertion handler */
typedef void (*eb_assert_handler)(const char *cond, const char *file, int line,
                                   const char *func, const char *msg);
void eb_set_assert_handler(eb_assert_handler handler);

/* ============================================================================
 * Result Type Helper
 * ============================================================================ */

/* Result macro for early return on error */
#define EB_TRY(expr) \
    do { \
        eb_error _err = (expr); \
        if (_err != EB_OK) { \
            return _err; \
        } \
    } while (0)

/* Result macro with cleanup */
#define EB_TRY_GOTO(expr, label) \
    do { \
        eb_error _err = (expr); \
        if (_err != EB_OK) { \
            goto label; \
        } \
    } while (0)

/* Check and set error */
#define EB_CHECK(cond, code, ...) \
    do { \
        if (!(cond)) { \
            return EB_ERROR((code), __VA_ARGS__); \
        } \
    } while (0)

#define EB_CHECK_NULL(ptr, ...) \
    EB_CHECK((ptr) != NULL, EB_NOMEM, __VA_ARGS__)

#endif /* EBLITE_CORE_ERROR_H */
