/*
 * EBLite - Date/Time Types
 *
 * Date, time, timestamp, and interval handling.
 */

#ifndef EBLITE_TYPES_DATETIME_H
#define EBLITE_TYPES_DATETIME_H

#include <stdint.h>
#include <stdbool.h>
#include <time.h>

/* ============================================================================
 * Date Type
 *
 * Stored as days since 2000-01-01 (Julian day offset)
 * Range: ~4713 BC to ~5874897 AD
 * ============================================================================ */

typedef int32_t eb_date;

#define EB_DATE_INVALID     INT32_MIN
#define EB_DATE_EPOCH       0           /* 2000-01-01 */
#define EB_DATE_UNIX_EPOCH  (-10957)    /* 1970-01-01 */

/* Date components */
typedef struct eb_date_parts {
    int year;       /* -4712 to 294276 */
    int month;      /* 1-12 */
    int day;        /* 1-31 */
    int day_of_year;/* 1-366 */
    int day_of_week;/* 0=Sunday, 1=Monday, ... 6=Saturday */
    int week;       /* ISO week number 1-53 */
    int quarter;    /* 1-4 */
} eb_date_parts;

/* Create date */
eb_date eb_date_from_ymd(int year, int month, int day);
eb_date eb_date_from_julian(int64_t julian);
eb_date eb_date_from_unix(int64_t unix_time);
eb_date eb_date_today(void);

/* Parse date string */
eb_date eb_date_parse(const char *str);
eb_date eb_date_parse_format(const char *str, const char *format);

/* Format date */
char *eb_date_format(eb_date date, const char *format);
char *eb_date_to_iso(eb_date date);  /* YYYY-MM-DD */

/* Extract parts */
void eb_date_to_parts(eb_date date, eb_date_parts *parts);
int eb_date_year(eb_date date);
int eb_date_month(eb_date date);
int eb_date_day(eb_date date);
int eb_date_day_of_week(eb_date date);
int eb_date_day_of_year(eb_date date);
int eb_date_week(eb_date date);
int eb_date_quarter(eb_date date);

/* Date arithmetic */
eb_date eb_date_add_days(eb_date date, int days);
eb_date eb_date_add_months(eb_date date, int months);
eb_date eb_date_add_years(eb_date date, int years);
int eb_date_diff_days(eb_date d1, eb_date d2);
int eb_date_diff_months(eb_date d1, eb_date d2);
int eb_date_diff_years(eb_date d1, eb_date d2);

/* Date boundaries */
eb_date eb_date_start_of_month(eb_date date);
eb_date eb_date_end_of_month(eb_date date);
eb_date eb_date_start_of_year(eb_date date);
eb_date eb_date_end_of_year(eb_date date);
eb_date eb_date_start_of_week(eb_date date);

/* Validation */
bool eb_date_is_valid(eb_date date);
bool eb_date_is_leap_year(int year);
int eb_date_days_in_month(int year, int month);

/* ============================================================================
 * Time Type
 *
 * Stored as microseconds since midnight (00:00:00.000000)
 * Range: 00:00:00.000000 to 23:59:59.999999
 * ============================================================================ */

typedef int64_t eb_time;

#define EB_TIME_INVALID     INT64_MIN
#define EB_TIME_MIDNIGHT    0
#define EB_TIME_NOON        (12LL * 3600 * 1000000)

/* Time components */
typedef struct eb_time_parts {
    int hour;           /* 0-23 */
    int minute;         /* 0-59 */
    int second;         /* 0-59 */
    int microsecond;    /* 0-999999 */
} eb_time_parts;

/* Create time */
eb_time eb_time_from_hms(int hour, int minute, int second);
eb_time eb_time_from_hmsm(int hour, int minute, int second, int microsecond);
eb_time eb_time_now(void);

/* Parse time string */
eb_time eb_time_parse(const char *str);
eb_time eb_time_parse_format(const char *str, const char *format);

/* Format time */
char *eb_time_format(eb_time time, const char *format);
char *eb_time_to_iso(eb_time time);  /* HH:MM:SS.mmm */

/* Extract parts */
void eb_time_to_parts(eb_time time, eb_time_parts *parts);
int eb_time_hour(eb_time time);
int eb_time_minute(eb_time time);
int eb_time_second(eb_time time);
int eb_time_microsecond(eb_time time);

/* Time arithmetic */
eb_time eb_time_add_seconds(eb_time time, int64_t seconds);
eb_time eb_time_add_minutes(eb_time time, int64_t minutes);
eb_time eb_time_add_hours(eb_time time, int64_t hours);
int64_t eb_time_diff_seconds(eb_time t1, eb_time t2);

/* Validation */
bool eb_time_is_valid(eb_time time);

/* ============================================================================
 * Timestamp Type
 *
 * Stored as microseconds since 2000-01-01 00:00:00 UTC
 * Range: ~4713 BC to ~294276 AD with microsecond precision
 * ============================================================================ */

typedef int64_t eb_timestamp;

#define EB_TIMESTAMP_INVALID    INT64_MIN
#define EB_TIMESTAMP_EPOCH      0           /* 2000-01-01 00:00:00 UTC */
#define EB_TIMESTAMP_UNIX_EPOCH (-946684800000000LL)  /* 1970-01-01 UTC */

/* Timestamp components */
typedef struct eb_timestamp_parts {
    eb_date_parts date;
    eb_time_parts time;
    int tz_offset_sec;  /* Timezone offset in seconds (for timestamptz) */
} eb_timestamp_parts;

/* Create timestamp */
eb_timestamp eb_timestamp_from_date_time(eb_date date, eb_time time);
eb_timestamp eb_timestamp_from_parts(int year, int month, int day,
                                      int hour, int minute, int second,
                                      int microsecond);
eb_timestamp eb_timestamp_from_unix(int64_t unix_time);
eb_timestamp eb_timestamp_from_unix_ms(int64_t unix_time_ms);
eb_timestamp eb_timestamp_now(void);
eb_timestamp eb_timestamp_now_utc(void);

/* Parse timestamp string */
eb_timestamp eb_timestamp_parse(const char *str);
eb_timestamp eb_timestamp_parse_format(const char *str, const char *format);

/* Format timestamp */
char *eb_timestamp_format(eb_timestamp ts, const char *format);
char *eb_timestamp_to_iso(eb_timestamp ts);  /* YYYY-MM-DDTHH:MM:SS.mmmZ */

/* Extract components */
void eb_timestamp_to_parts(eb_timestamp ts, eb_timestamp_parts *parts);
eb_date eb_timestamp_date(eb_timestamp ts);
eb_time eb_timestamp_time(eb_timestamp ts);

/* Timestamp arithmetic */
eb_timestamp eb_timestamp_add_microseconds(eb_timestamp ts, int64_t us);
eb_timestamp eb_timestamp_add_milliseconds(eb_timestamp ts, int64_t ms);
eb_timestamp eb_timestamp_add_seconds(eb_timestamp ts, int64_t seconds);
eb_timestamp eb_timestamp_add_minutes(eb_timestamp ts, int64_t minutes);
eb_timestamp eb_timestamp_add_hours(eb_timestamp ts, int64_t hours);
eb_timestamp eb_timestamp_add_days(eb_timestamp ts, int days);
eb_timestamp eb_timestamp_add_months(eb_timestamp ts, int months);
eb_timestamp eb_timestamp_add_years(eb_timestamp ts, int years);

int64_t eb_timestamp_diff_microseconds(eb_timestamp t1, eb_timestamp t2);
int64_t eb_timestamp_diff_seconds(eb_timestamp t1, eb_timestamp t2);
int64_t eb_timestamp_diff_days(eb_timestamp t1, eb_timestamp t2);

/* Timezone handling */
eb_timestamp eb_timestamp_to_utc(eb_timestamp ts, int tz_offset_sec);
eb_timestamp eb_timestamp_from_utc(eb_timestamp ts_utc, int tz_offset_sec);
int eb_timezone_offset(const char *tz_name);

/* Truncation */
eb_timestamp eb_timestamp_trunc_second(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_minute(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_hour(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_day(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_week(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_month(eb_timestamp ts);
eb_timestamp eb_timestamp_trunc_year(eb_timestamp ts);

/* Validation */
bool eb_timestamp_is_valid(eb_timestamp ts);

/* ============================================================================
 * Interval Type
 *
 * Represents a span of time (months, days, microseconds)
 * ============================================================================ */

typedef struct eb_interval {
    int32_t months;         /* Total months (years * 12 + months) */
    int32_t days;           /* Total days */
    int64_t microseconds;   /* Remaining microseconds */
} eb_interval;

#define EB_INTERVAL_ZERO    ((eb_interval){0, 0, 0})

/* Create interval */
eb_interval eb_interval_from_years(int years);
eb_interval eb_interval_from_months(int months);
eb_interval eb_interval_from_days(int days);
eb_interval eb_interval_from_hours(int hours);
eb_interval eb_interval_from_minutes(int minutes);
eb_interval eb_interval_from_seconds(int64_t seconds);
eb_interval eb_interval_from_microseconds(int64_t microseconds);

eb_interval eb_interval_create(int years, int months, int days,
                                int hours, int minutes, int seconds,
                                int microseconds);

/* Parse interval string */
eb_interval eb_interval_parse(const char *str);  /* ISO 8601 duration */

/* Format interval */
char *eb_interval_format(eb_interval interval);
char *eb_interval_to_iso(eb_interval interval);  /* P1Y2M3DT4H5M6S */

/* Interval arithmetic */
eb_interval eb_interval_add(eb_interval a, eb_interval b);
eb_interval eb_interval_subtract(eb_interval a, eb_interval b);
eb_interval eb_interval_multiply(eb_interval interval, double factor);
eb_interval eb_interval_negate(eb_interval interval);

/* Apply interval to timestamp */
eb_timestamp eb_timestamp_add_interval(eb_timestamp ts, eb_interval interval);
eb_timestamp eb_timestamp_subtract_interval(eb_timestamp ts, eb_interval interval);

/* Comparison */
int eb_interval_compare(eb_interval a, eb_interval b);
bool eb_interval_equals(eb_interval a, eb_interval b);
bool eb_interval_is_zero(eb_interval interval);

/* Normalize interval */
eb_interval eb_interval_normalize(eb_interval interval);

/* ============================================================================
 * Format Specifiers (strftime-like)
 * ============================================================================
 *
 * %Y - 4-digit year
 * %y - 2-digit year
 * %m - Month (01-12)
 * %d - Day of month (01-31)
 * %H - Hour (00-23)
 * %I - Hour (01-12)
 * %M - Minute (00-59)
 * %S - Second (00-59)
 * %f - Microseconds (000000-999999)
 * %p - AM/PM
 * %j - Day of year (001-366)
 * %U - Week number (Sunday start)
 * %W - Week number (Monday start)
 * %w - Day of week (0=Sunday)
 * %a - Abbreviated weekday name
 * %A - Full weekday name
 * %b - Abbreviated month name
 * %B - Full month name
 * %z - Timezone offset (+HHMM)
 * %Z - Timezone name
 * %% - Literal %
 */

#endif /* EBLITE_TYPES_DATETIME_H */
