/*
 * EBLite - Date/Time Implementation
 */

#include "datetime.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

/* ============================================================================
 * Constants
 * ============================================================================ */

/* Days per month (non-leap year) */
static const int days_per_month[] = {
    0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

/* Month names */
static const char *month_names[] = {
    "", "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};

static const char *month_abbrev[] = {
    "", "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* Weekday names */
static const char *weekday_names[] = {
    "Sunday", "Monday", "Tuesday", "Wednesday",
    "Thursday", "Friday", "Saturday"
};

static const char *weekday_abbrev[] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

/* Microseconds per unit */
#define US_PER_SECOND   1000000LL
#define US_PER_MINUTE   (60LL * US_PER_SECOND)
#define US_PER_HOUR     (60LL * US_PER_MINUTE)
#define US_PER_DAY      (24LL * US_PER_HOUR)

/* Julian day offset for 2000-01-01 */
#define JD_2000_01_01   2451545

/* ============================================================================
 * Date Implementation
 * ============================================================================ */

bool eb_date_is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int eb_date_days_in_month(int year, int month) {
    if (month < 1 || month > 12) return 0;
    if (month == 2 && eb_date_is_leap_year(year)) return 29;
    return days_per_month[month];
}

/* Convert YMD to days since 2000-01-01 */
eb_date eb_date_from_ymd(int year, int month, int day) {
    /* Validate */
    if (month < 1 || month > 12) return EB_DATE_INVALID;
    if (day < 1 || day > eb_date_days_in_month(year, month)) {
        return EB_DATE_INVALID;
    }

    /* Algorithm from PostgreSQL */
    int y = year;
    int m = month;

    if (m > 2) {
        m += 1;
        y += 4800;
    } else {
        m += 13;
        y += 4799;
    }

    int century = y / 100;
    int julian = y * 365 - 32167;
    julian += y / 4 - century + century / 4;
    julian += 7834 * m / 256 + day;

    return julian - JD_2000_01_01;
}

eb_date eb_date_from_julian(int64_t julian) {
    return julian - JD_2000_01_01;
}

eb_date eb_date_from_unix(int64_t unix_time) {
    return EB_DATE_UNIX_EPOCH + (unix_time / 86400);
}

eb_date eb_date_today(void) {
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    return eb_date_from_ymd(tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
}

/* Convert days since 2000-01-01 to YMD */
void eb_date_to_parts(eb_date date, eb_date_parts *parts) {
    if (!parts) return;
    memset(parts, 0, sizeof(*parts));

    int64_t julian = date + JD_2000_01_01;

    /* Algorithm from PostgreSQL */
    int64_t j = julian + 32044;
    int64_t g = j / 146097;
    int64_t dg = j % 146097;
    int64_t c = (dg / 36524 + 1) * 3 / 4;
    int64_t dc = dg - c * 36524;
    int64_t b = dc / 1461;
    int64_t db = dc % 1461;
    int64_t a = (db / 365 + 1) * 3 / 4;
    int64_t da = db - a * 365;
    int64_t y = g * 400 + c * 100 + b * 4 + a;
    int64_t m = (da * 5 + 308) / 153 - 2;
    int64_t d = da - (m + 4) * 153 / 5 + 122;

    parts->year = y - 4800 + (m + 2) / 12;
    parts->month = (m + 2) % 12 + 1;
    parts->day = d + 1;

    /* Day of week (0 = Sunday) */
    parts->day_of_week = (julian + 1) % 7;

    /* Day of year */
    eb_date jan1 = eb_date_from_ymd(parts->year, 1, 1);
    parts->day_of_year = date - jan1 + 1;

    /* Quarter */
    parts->quarter = (parts->month - 1) / 3 + 1;

    /* ISO week number */
    int dow = parts->day_of_week == 0 ? 7 : parts->day_of_week;
    eb_date thursday = date - dow + 4;
    eb_date_parts thu_parts;
    eb_date_to_parts(thursday, &thu_parts);
    eb_date jan1_thu_year = eb_date_from_ymd(thu_parts.year, 1, 1);
    parts->week = (thursday - jan1_thu_year) / 7 + 1;
}

int eb_date_year(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.year;
}

int eb_date_month(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.month;
}

int eb_date_day(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.day;
}

int eb_date_day_of_week(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.day_of_week;
}

int eb_date_day_of_year(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.day_of_year;
}

int eb_date_week(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.week;
}

int eb_date_quarter(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return parts.quarter;
}

eb_date eb_date_add_days(eb_date date, int days) {
    return date + days;
}

eb_date eb_date_add_months(eb_date date, int months) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);

    parts.month += months;
    while (parts.month > 12) {
        parts.month -= 12;
        parts.year++;
    }
    while (parts.month < 1) {
        parts.month += 12;
        parts.year--;
    }

    /* Clamp day to valid range */
    int max_day = eb_date_days_in_month(parts.year, parts.month);
    if (parts.day > max_day) parts.day = max_day;

    return eb_date_from_ymd(parts.year, parts.month, parts.day);
}

eb_date eb_date_add_years(eb_date date, int years) {
    return eb_date_add_months(date, years * 12);
}

int eb_date_diff_days(eb_date d1, eb_date d2) {
    return d1 - d2;
}

int eb_date_diff_months(eb_date d1, eb_date d2) {
    eb_date_parts p1, p2;
    eb_date_to_parts(d1, &p1);
    eb_date_to_parts(d2, &p2);
    return (p1.year - p2.year) * 12 + (p1.month - p2.month);
}

int eb_date_diff_years(eb_date d1, eb_date d2) {
    return eb_date_diff_months(d1, d2) / 12;
}

eb_date eb_date_start_of_month(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return eb_date_from_ymd(parts.year, parts.month, 1);
}

eb_date eb_date_end_of_month(eb_date date) {
    eb_date_parts parts;
    eb_date_to_parts(date, &parts);
    return eb_date_from_ymd(parts.year, parts.month,
                            eb_date_days_in_month(parts.year, parts.month));
}

eb_date eb_date_start_of_year(eb_date date) {
    return eb_date_from_ymd(eb_date_year(date), 1, 1);
}

eb_date eb_date_end_of_year(eb_date date) {
    return eb_date_from_ymd(eb_date_year(date), 12, 31);
}

eb_date eb_date_start_of_week(eb_date date) {
    int dow = eb_date_day_of_week(date);
    return date - dow;
}

bool eb_date_is_valid(eb_date date) {
    return date != EB_DATE_INVALID;
}

eb_date eb_date_parse(const char *str) {
    if (!str) return EB_DATE_INVALID;

    int year, month, day;

    /* Try ISO format: YYYY-MM-DD */
    if (sscanf(str, "%d-%d-%d", &year, &month, &day) == 3) {
        return eb_date_from_ymd(year, month, day);
    }

    /* Try YYYYMMDD */
    if (strlen(str) == 8 && sscanf(str, "%4d%2d%2d", &year, &month, &day) == 3) {
        return eb_date_from_ymd(year, month, day);
    }

    return EB_DATE_INVALID;
}

char *eb_date_to_iso(eb_date date) {
    if (!eb_date_is_valid(date)) return strdup("Invalid");

    eb_date_parts parts;
    eb_date_to_parts(date, &parts);

    char *buf = malloc(11);
    if (buf) {
        snprintf(buf, 11, "%04d-%02d-%02d", parts.year, parts.month, parts.day);
    }
    return buf;
}

char *eb_date_format(eb_date date, const char *format) {
    if (!eb_date_is_valid(date) || !format) return NULL;

    eb_date_parts parts;
    eb_date_to_parts(date, &parts);

    char *buf = malloc(256);
    if (!buf) return NULL;

    size_t pos = 0;
    for (const char *p = format; *p && pos < 255; p++) {
        if (*p == '%' && *(p + 1)) {
            p++;
            switch (*p) {
                case 'Y':
                    pos += snprintf(buf + pos, 256 - pos, "%04d", parts.year);
                    break;
                case 'y':
                    pos += snprintf(buf + pos, 256 - pos, "%02d", parts.year % 100);
                    break;
                case 'm':
                    pos += snprintf(buf + pos, 256 - pos, "%02d", parts.month);
                    break;
                case 'd':
                    pos += snprintf(buf + pos, 256 - pos, "%02d", parts.day);
                    break;
                case 'j':
                    pos += snprintf(buf + pos, 256 - pos, "%03d", parts.day_of_year);
                    break;
                case 'w':
                    pos += snprintf(buf + pos, 256 - pos, "%d", parts.day_of_week);
                    break;
                case 'a':
                    pos += snprintf(buf + pos, 256 - pos, "%s",
                                   weekday_abbrev[parts.day_of_week]);
                    break;
                case 'A':
                    pos += snprintf(buf + pos, 256 - pos, "%s",
                                   weekday_names[parts.day_of_week]);
                    break;
                case 'b':
                    pos += snprintf(buf + pos, 256 - pos, "%s",
                                   month_abbrev[parts.month]);
                    break;
                case 'B':
                    pos += snprintf(buf + pos, 256 - pos, "%s",
                                   month_names[parts.month]);
                    break;
                case '%':
                    buf[pos++] = '%';
                    break;
                default:
                    buf[pos++] = '%';
                    buf[pos++] = *p;
                    break;
            }
        } else {
            buf[pos++] = *p;
        }
    }
    buf[pos] = '\0';
    return buf;
}

/* ============================================================================
 * Time Implementation
 * ============================================================================ */

eb_time eb_time_from_hms(int hour, int minute, int second) {
    return eb_time_from_hmsm(hour, minute, second, 0);
}

eb_time eb_time_from_hmsm(int hour, int minute, int second, int microsecond) {
    if (hour < 0 || hour > 23) return EB_TIME_INVALID;
    if (minute < 0 || minute > 59) return EB_TIME_INVALID;
    if (second < 0 || second > 59) return EB_TIME_INVALID;
    if (microsecond < 0 || microsecond > 999999) return EB_TIME_INVALID;

    return hour * US_PER_HOUR + minute * US_PER_MINUTE +
           second * US_PER_SECOND + microsecond;
}

eb_time eb_time_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm *tm = localtime(&ts.tv_sec);
    return eb_time_from_hmsm(tm->tm_hour, tm->tm_min, tm->tm_sec,
                             ts.tv_nsec / 1000);
}

void eb_time_to_parts(eb_time time, eb_time_parts *parts) {
    if (!parts || time < 0) return;

    parts->hour = (time / US_PER_HOUR) % 24;
    parts->minute = (time / US_PER_MINUTE) % 60;
    parts->second = (time / US_PER_SECOND) % 60;
    parts->microsecond = time % US_PER_SECOND;
}

int eb_time_hour(eb_time time) {
    return (time / US_PER_HOUR) % 24;
}

int eb_time_minute(eb_time time) {
    return (time / US_PER_MINUTE) % 60;
}

int eb_time_second(eb_time time) {
    return (time / US_PER_SECOND) % 60;
}

int eb_time_microsecond(eb_time time) {
    return time % US_PER_SECOND;
}

eb_time eb_time_add_seconds(eb_time time, int64_t seconds) {
    int64_t result = time + seconds * US_PER_SECOND;
    /* Wrap around */
    result = result % US_PER_DAY;
    if (result < 0) result += US_PER_DAY;
    return result;
}

eb_time eb_time_add_minutes(eb_time time, int64_t minutes) {
    return eb_time_add_seconds(time, minutes * 60);
}

eb_time eb_time_add_hours(eb_time time, int64_t hours) {
    return eb_time_add_seconds(time, hours * 3600);
}

int64_t eb_time_diff_seconds(eb_time t1, eb_time t2) {
    return (t1 - t2) / US_PER_SECOND;
}

bool eb_time_is_valid(eb_time time) {
    return time >= 0 && time < US_PER_DAY;
}

eb_time eb_time_parse(const char *str) {
    if (!str) return EB_TIME_INVALID;

    int hour, minute, second = 0;
    int microsecond = 0;

    /* Try HH:MM:SS.ffffff */
    if (sscanf(str, "%d:%d:%d.%d", &hour, &minute, &second, &microsecond) >= 2) {
        return eb_time_from_hmsm(hour, minute, second, microsecond);
    }

    return EB_TIME_INVALID;
}

char *eb_time_to_iso(eb_time time) {
    if (!eb_time_is_valid(time)) return strdup("Invalid");

    eb_time_parts parts;
    eb_time_to_parts(time, &parts);

    char *buf = malloc(16);
    if (buf) {
        if (parts.microsecond > 0) {
            snprintf(buf, 16, "%02d:%02d:%02d.%03d",
                    parts.hour, parts.minute, parts.second,
                    parts.microsecond / 1000);
        } else {
            snprintf(buf, 16, "%02d:%02d:%02d",
                    parts.hour, parts.minute, parts.second);
        }
    }
    return buf;
}

/* ============================================================================
 * Timestamp Implementation
 * ============================================================================ */

eb_timestamp eb_timestamp_from_date_time(eb_date date, eb_time time) {
    return (eb_timestamp)date * US_PER_DAY + time;
}

eb_timestamp eb_timestamp_from_parts(int year, int month, int day,
                                      int hour, int minute, int second,
                                      int microsecond) {
    eb_date date = eb_date_from_ymd(year, month, day);
    eb_time time = eb_time_from_hmsm(hour, minute, second, microsecond);
    return eb_timestamp_from_date_time(date, time);
}

eb_timestamp eb_timestamp_from_unix(int64_t unix_time) {
    return EB_TIMESTAMP_UNIX_EPOCH + unix_time * US_PER_SECOND;
}

eb_timestamp eb_timestamp_from_unix_ms(int64_t unix_time_ms) {
    return EB_TIMESTAMP_UNIX_EPOCH + unix_time_ms * 1000;
}

eb_timestamp eb_timestamp_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return EB_TIMESTAMP_UNIX_EPOCH +
           ts.tv_sec * US_PER_SECOND +
           ts.tv_nsec / 1000;
}

eb_timestamp eb_timestamp_now_utc(void) {
    return eb_timestamp_now();  /* Already UTC internally */
}

void eb_timestamp_to_parts(eb_timestamp ts, eb_timestamp_parts *parts) {
    if (!parts) return;

    eb_date date = ts / US_PER_DAY;
    eb_time time = ts % US_PER_DAY;
    if (time < 0) {
        time += US_PER_DAY;
        date--;
    }

    eb_date_to_parts(date, &parts->date);
    eb_time_to_parts(time, &parts->time);
    parts->tz_offset_sec = 0;
}

eb_date eb_timestamp_date(eb_timestamp ts) {
    eb_date date = ts / US_PER_DAY;
    if (ts < 0 && ts % US_PER_DAY != 0) date--;
    return date;
}

eb_time eb_timestamp_time(eb_timestamp ts) {
    eb_time time = ts % US_PER_DAY;
    if (time < 0) time += US_PER_DAY;
    return time;
}

eb_timestamp eb_timestamp_add_microseconds(eb_timestamp ts, int64_t us) {
    return ts + us;
}

eb_timestamp eb_timestamp_add_milliseconds(eb_timestamp ts, int64_t ms) {
    return ts + ms * 1000;
}

eb_timestamp eb_timestamp_add_seconds(eb_timestamp ts, int64_t seconds) {
    return ts + seconds * US_PER_SECOND;
}

eb_timestamp eb_timestamp_add_minutes(eb_timestamp ts, int64_t minutes) {
    return ts + minutes * US_PER_MINUTE;
}

eb_timestamp eb_timestamp_add_hours(eb_timestamp ts, int64_t hours) {
    return ts + hours * US_PER_HOUR;
}

eb_timestamp eb_timestamp_add_days(eb_timestamp ts, int days) {
    return ts + (int64_t)days * US_PER_DAY;
}

eb_timestamp eb_timestamp_add_months(eb_timestamp ts, int months) {
    eb_date date = eb_timestamp_date(ts);
    eb_time time = eb_timestamp_time(ts);
    date = eb_date_add_months(date, months);
    return eb_timestamp_from_date_time(date, time);
}

eb_timestamp eb_timestamp_add_years(eb_timestamp ts, int years) {
    return eb_timestamp_add_months(ts, years * 12);
}

int64_t eb_timestamp_diff_microseconds(eb_timestamp t1, eb_timestamp t2) {
    return t1 - t2;
}

int64_t eb_timestamp_diff_seconds(eb_timestamp t1, eb_timestamp t2) {
    return (t1 - t2) / US_PER_SECOND;
}

int64_t eb_timestamp_diff_days(eb_timestamp t1, eb_timestamp t2) {
    return (t1 - t2) / US_PER_DAY;
}

eb_timestamp eb_timestamp_to_utc(eb_timestamp ts, int tz_offset_sec) {
    return ts - tz_offset_sec * US_PER_SECOND;
}

eb_timestamp eb_timestamp_from_utc(eb_timestamp ts_utc, int tz_offset_sec) {
    return ts_utc + tz_offset_sec * US_PER_SECOND;
}

eb_timestamp eb_timestamp_trunc_second(eb_timestamp ts) {
    return ts - (ts % US_PER_SECOND);
}

eb_timestamp eb_timestamp_trunc_minute(eb_timestamp ts) {
    return ts - (ts % US_PER_MINUTE);
}

eb_timestamp eb_timestamp_trunc_hour(eb_timestamp ts) {
    return ts - (ts % US_PER_HOUR);
}

eb_timestamp eb_timestamp_trunc_day(eb_timestamp ts) {
    return eb_timestamp_date(ts) * US_PER_DAY;
}

eb_timestamp eb_timestamp_trunc_week(eb_timestamp ts) {
    eb_date date = eb_timestamp_date(ts);
    date = eb_date_start_of_week(date);
    return (eb_timestamp)date * US_PER_DAY;
}

eb_timestamp eb_timestamp_trunc_month(eb_timestamp ts) {
    eb_date date = eb_timestamp_date(ts);
    date = eb_date_start_of_month(date);
    return (eb_timestamp)date * US_PER_DAY;
}

eb_timestamp eb_timestamp_trunc_year(eb_timestamp ts) {
    eb_date date = eb_timestamp_date(ts);
    date = eb_date_start_of_year(date);
    return (eb_timestamp)date * US_PER_DAY;
}

bool eb_timestamp_is_valid(eb_timestamp ts) {
    return ts != EB_TIMESTAMP_INVALID;
}

eb_timestamp eb_timestamp_parse(const char *str) {
    if (!str) return EB_TIMESTAMP_INVALID;

    int year, month, day, hour = 0, minute = 0, second = 0, usec = 0;

    /* Try ISO format: YYYY-MM-DDTHH:MM:SS.ffffff */
    int n = sscanf(str, "%d-%d-%dT%d:%d:%d.%d",
                   &year, &month, &day, &hour, &minute, &second, &usec);
    if (n >= 3) {
        return eb_timestamp_from_parts(year, month, day,
                                       hour, minute, second, usec);
    }

    /* Try space separator: YYYY-MM-DD HH:MM:SS */
    n = sscanf(str, "%d-%d-%d %d:%d:%d.%d",
               &year, &month, &day, &hour, &minute, &second, &usec);
    if (n >= 3) {
        return eb_timestamp_from_parts(year, month, day,
                                       hour, minute, second, usec);
    }

    return EB_TIMESTAMP_INVALID;
}

char *eb_timestamp_to_iso(eb_timestamp ts) {
    if (!eb_timestamp_is_valid(ts)) return strdup("Invalid");

    eb_timestamp_parts parts;
    eb_timestamp_to_parts(ts, &parts);

    char *buf = malloc(32);
    if (buf) {
        if (parts.time.microsecond > 0) {
            snprintf(buf, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                    parts.date.year, parts.date.month, parts.date.day,
                    parts.time.hour, parts.time.minute, parts.time.second,
                    parts.time.microsecond / 1000);
        } else {
            snprintf(buf, 32, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                    parts.date.year, parts.date.month, parts.date.day,
                    parts.time.hour, parts.time.minute, parts.time.second);
        }
    }
    return buf;
}

/* ============================================================================
 * Interval Implementation
 * ============================================================================ */

eb_interval eb_interval_from_years(int years) {
    return (eb_interval){.months = years * 12};
}

eb_interval eb_interval_from_months(int months) {
    return (eb_interval){.months = months};
}

eb_interval eb_interval_from_days(int days) {
    return (eb_interval){.days = days};
}

eb_interval eb_interval_from_hours(int hours) {
    return (eb_interval){.microseconds = hours * US_PER_HOUR};
}

eb_interval eb_interval_from_minutes(int minutes) {
    return (eb_interval){.microseconds = minutes * US_PER_MINUTE};
}

eb_interval eb_interval_from_seconds(int64_t seconds) {
    return (eb_interval){.microseconds = seconds * US_PER_SECOND};
}

eb_interval eb_interval_from_microseconds(int64_t microseconds) {
    return (eb_interval){.microseconds = microseconds};
}

eb_interval eb_interval_create(int years, int months, int days,
                                int hours, int minutes, int seconds,
                                int microseconds) {
    return (eb_interval){
        .months = years * 12 + months,
        .days = days,
        .microseconds = hours * US_PER_HOUR + minutes * US_PER_MINUTE +
                       seconds * US_PER_SECOND + microseconds
    };
}

eb_interval eb_interval_add(eb_interval a, eb_interval b) {
    return (eb_interval){
        .months = a.months + b.months,
        .days = a.days + b.days,
        .microseconds = a.microseconds + b.microseconds
    };
}

eb_interval eb_interval_subtract(eb_interval a, eb_interval b) {
    return (eb_interval){
        .months = a.months - b.months,
        .days = a.days - b.days,
        .microseconds = a.microseconds - b.microseconds
    };
}

eb_interval eb_interval_multiply(eb_interval interval, double factor) {
    return (eb_interval){
        .months = (int32_t)(interval.months * factor),
        .days = (int32_t)(interval.days * factor),
        .microseconds = (int64_t)(interval.microseconds * factor)
    };
}

eb_interval eb_interval_negate(eb_interval interval) {
    return (eb_interval){
        .months = -interval.months,
        .days = -interval.days,
        .microseconds = -interval.microseconds
    };
}

eb_timestamp eb_timestamp_add_interval(eb_timestamp ts, eb_interval interval) {
    /* Add months first */
    ts = eb_timestamp_add_months(ts, interval.months);
    /* Add days */
    ts = eb_timestamp_add_days(ts, interval.days);
    /* Add microseconds */
    ts = eb_timestamp_add_microseconds(ts, interval.microseconds);
    return ts;
}

eb_timestamp eb_timestamp_subtract_interval(eb_timestamp ts, eb_interval interval) {
    return eb_timestamp_add_interval(ts, eb_interval_negate(interval));
}

int eb_interval_compare(eb_interval a, eb_interval b) {
    /* Convert to total microseconds for comparison (approximate) */
    int64_t a_us = a.months * 30LL * US_PER_DAY +
                   a.days * US_PER_DAY + a.microseconds;
    int64_t b_us = b.months * 30LL * US_PER_DAY +
                   b.days * US_PER_DAY + b.microseconds;

    if (a_us < b_us) return -1;
    if (a_us > b_us) return 1;
    return 0;
}

bool eb_interval_equals(eb_interval a, eb_interval b) {
    return a.months == b.months &&
           a.days == b.days &&
           a.microseconds == b.microseconds;
}

bool eb_interval_is_zero(eb_interval interval) {
    return interval.months == 0 &&
           interval.days == 0 &&
           interval.microseconds == 0;
}

eb_interval eb_interval_normalize(eb_interval interval) {
    /* Normalize microseconds to days */
    if (interval.microseconds >= US_PER_DAY) {
        interval.days += interval.microseconds / US_PER_DAY;
        interval.microseconds %= US_PER_DAY;
    } else if (interval.microseconds <= -US_PER_DAY) {
        interval.days += interval.microseconds / US_PER_DAY;
        interval.microseconds = -((-interval.microseconds) % US_PER_DAY);
    }
    return interval;
}

char *eb_interval_to_iso(eb_interval interval) {
    char *buf = malloc(64);
    if (!buf) return NULL;

    int years = interval.months / 12;
    int months = interval.months % 12;
    int hours = interval.microseconds / US_PER_HOUR;
    int minutes = (interval.microseconds % US_PER_HOUR) / US_PER_MINUTE;
    int seconds = (interval.microseconds % US_PER_MINUTE) / US_PER_SECOND;

    char *p = buf;
    *p++ = 'P';

    if (years) p += sprintf(p, "%dY", years);
    if (months) p += sprintf(p, "%dM", months);
    if (interval.days) p += sprintf(p, "%dD", interval.days);

    if (hours || minutes || seconds) {
        *p++ = 'T';
        if (hours) p += sprintf(p, "%dH", hours);
        if (minutes) p += sprintf(p, "%dM", minutes);
        if (seconds) p += sprintf(p, "%dS", seconds);
    }

    if (p == buf + 1) {
        strcpy(buf, "P0D");
    }

    return buf;
}
