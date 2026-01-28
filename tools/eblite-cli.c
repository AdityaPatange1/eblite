/*
 * EBLite - Command Line Interface
 *
 * Interactive SQL shell and batch mode execution.
 */

#include "../include/eblite.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <signal.h>
#include <ctype.h>

/* ============================================================================
 * Configuration
 * ============================================================================ */

#define MAX_LINE_LENGTH     4096
#define MAX_SQL_LENGTH      65536
#define MAX_HISTORY_SIZE    1000

typedef struct {
    char *db_path;
    char *init_file;
    bool interactive;
    bool headers;
    bool timing;
    bool stats;
    char separator;
    char *output_file;
    char *mode;
} cli_config;

/* ============================================================================
 * Global State
 * ============================================================================ */

static eblite_db *db = NULL;
static bool running = true;
static cli_config config = {
    .interactive = true,
    .headers = true,
    .timing = false,
    .stats = false,
    .separator = '|',
    .mode = "column"
};

/* ============================================================================
 * Signal Handler
 * ============================================================================ */

static void signal_handler(int sig) {
    (void)sig;
    running = false;
    printf("\nInterrupted.\n");
}

/* ============================================================================
 * Output Formatting
 * ============================================================================ */

static void print_row_column(eblite_stmt *stmt, int col_count, int *widths) {
    printf("|");
    for (int i = 0; i < col_count; i++) {
        int type = eblite_column_type(stmt, i);
        const char *text = eblite_column_text(stmt, i);

        if (type == EBLITE_TYPE_NULL || !text) {
            printf(" %-*s |", widths[i], "NULL");
        } else if (type == EBLITE_TYPE_INTEGER) {
            printf(" %*lld |", widths[i], (long long)eblite_column_int(stmt, i));
        } else if (type == EBLITE_TYPE_FLOAT) {
            printf(" %*g |", widths[i], eblite_column_double(stmt, i));
        } else {
            printf(" %-*s |", widths[i], text);
        }
    }
    printf("\n");
}

static void print_separator(int col_count, int *widths) {
    printf("+");
    for (int i = 0; i < col_count; i++) {
        for (int j = 0; j < widths[i] + 2; j++) printf("-");
        printf("+");
    }
    printf("\n");
}

static void print_row_csv(eblite_stmt *stmt, int col_count) {
    for (int i = 0; i < col_count; i++) {
        if (i > 0) printf("%c", config.separator);

        int type = eblite_column_type(stmt, i);
        const char *text = eblite_column_text(stmt, i);

        if (type == EBLITE_TYPE_NULL || !text) {
            /* Empty for NULL */
        } else if (type == EBLITE_TYPE_INTEGER) {
            printf("%lld", (long long)eblite_column_int(stmt, i));
        } else if (type == EBLITE_TYPE_FLOAT) {
            printf("%g", eblite_column_double(stmt, i));
        } else {
            /* Quote if contains separator or quote */
            bool needs_quote = strchr(text, config.separator) ||
                              strchr(text, '"') || strchr(text, '\n');
            if (needs_quote) {
                printf("\"");
                for (const char *p = text; *p; p++) {
                    if (*p == '"') printf("\"\"");
                    else printf("%c", *p);
                }
                printf("\"");
            } else {
                printf("%s", text);
            }
        }
    }
    printf("\n");
}

/* ============================================================================
 * Command Handlers
 * ============================================================================ */

static int cmd_help(const char *args) {
    (void)args;
    printf("EBLite CLI Commands:\n");
    printf("  .help              Show this help\n");
    printf("  .tables            List all tables\n");
    printf("  .schema [table]    Show table schema\n");
    printf("  .indexes [table]   List indexes\n");
    printf("  .mode MODE         Set output mode (column, csv, line)\n");
    printf("  .headers on|off    Toggle column headers\n");
    printf("  .separator CHAR    Set CSV separator\n");
    printf("  .timing on|off     Toggle timing\n");
    printf("  .stats             Show database statistics\n");
    printf("  .dump [table]      Dump database or table as SQL\n");
    printf("  .read FILE         Execute SQL from file\n");
    printf("  .quit              Exit\n");
    printf("\n");
    printf("SQL statements should end with ;\n");
    return 0;
}

static int cmd_tables(const char *args) {
    (void)args;
    return eblite_exec(db, "SELECT name FROM sqlite_master WHERE type='table'");
}

static int cmd_schema(const char *args) {
    char sql[256];
    if (args && *args) {
        snprintf(sql, sizeof(sql),
            "SELECT sql FROM sqlite_master WHERE name='%s'", args);
    } else {
        snprintf(sql, sizeof(sql),
            "SELECT sql FROM sqlite_master WHERE sql IS NOT NULL");
    }
    return eblite_exec(db, sql);
}

static int cmd_mode(const char *args) {
    if (!args || !*args) {
        printf("Current mode: %s\n", config.mode);
        return 0;
    }

    if (strcmp(args, "column") == 0 || strcmp(args, "csv") == 0 ||
        strcmp(args, "line") == 0) {
        config.mode = strdup(args);
        printf("Mode set to %s\n", config.mode);
    } else {
        printf("Unknown mode: %s (use column, csv, or line)\n", args);
    }
    return 0;
}

static int cmd_headers(const char *args) {
    if (!args || !*args) {
        printf("Headers: %s\n", config.headers ? "on" : "off");
        return 0;
    }

    if (strcmp(args, "on") == 0) {
        config.headers = true;
    } else if (strcmp(args, "off") == 0) {
        config.headers = false;
    } else {
        printf("Use: .headers on|off\n");
    }
    return 0;
}

static int cmd_separator(const char *args) {
    if (!args || !*args) {
        printf("Separator: '%c'\n", config.separator);
        return 0;
    }
    config.separator = args[0];
    printf("Separator set to '%c'\n", config.separator);
    return 0;
}

static int cmd_timing(const char *args) {
    if (!args || !*args) {
        printf("Timing: %s\n", config.timing ? "on" : "off");
        return 0;
    }

    if (strcmp(args, "on") == 0) {
        config.timing = true;
    } else if (strcmp(args, "off") == 0) {
        config.timing = false;
    } else {
        printf("Use: .timing on|off\n");
    }
    return 0;
}

static int cmd_read(const char *args) {
    if (!args || !*args) {
        printf("Usage: .read FILENAME\n");
        return 1;
    }

    FILE *f = fopen(args, "r");
    if (!f) {
        printf("Cannot open file: %s\n", args);
        return 1;
    }

    char line[MAX_LINE_LENGTH];
    char sql[MAX_SQL_LENGTH] = {0};
    size_t sql_len = 0;

    while (fgets(line, sizeof(line), f)) {
        /* Skip comments and empty lines */
        char *p = line;
        while (*p && isspace(*p)) p++;
        if (*p == '-' && *(p + 1) == '-') continue;
        if (*p == '\0' || *p == '\n') continue;

        /* Append to SQL buffer */
        size_t len = strlen(line);
        if (sql_len + len >= MAX_SQL_LENGTH) {
            printf("SQL statement too long\n");
            fclose(f);
            return 1;
        }
        memcpy(sql + sql_len, line, len);
        sql_len += len;

        /* Check for statement terminator */
        if (strchr(line, ';')) {
            sql[sql_len] = '\0';
            int rc = eblite_exec(db, sql);
            if (rc != EBLITE_OK && rc != EBLITE_DONE) {
                printf("Error: %s\n", eblite_errmsg(db));
            }
            sql_len = 0;
            sql[0] = '\0';
        }
    }

    fclose(f);
    return 0;
}

static int cmd_quit(const char *args) {
    (void)args;
    running = false;
    return 0;
}

/* ============================================================================
 * Command Dispatch
 * ============================================================================ */

typedef struct {
    const char *name;
    int (*handler)(const char *args);
} command;

static command commands[] = {
    { "help", cmd_help },
    { "tables", cmd_tables },
    { "schema", cmd_schema },
    { "mode", cmd_mode },
    { "headers", cmd_headers },
    { "separator", cmd_separator },
    { "timing", cmd_timing },
    { "read", cmd_read },
    { "quit", cmd_quit },
    { "exit", cmd_quit },
    { NULL, NULL }
};

static int handle_command(const char *line) {
    /* Skip the dot */
    const char *cmd = line + 1;

    /* Find command and args */
    char cmd_name[32];
    const char *args = "";

    int i = 0;
    while (*cmd && !isspace(*cmd) && i < 31) {
        cmd_name[i++] = tolower(*cmd++);
    }
    cmd_name[i] = '\0';

    while (*cmd && isspace(*cmd)) cmd++;
    if (*cmd) args = cmd;

    /* Find and execute command */
    for (command *c = commands; c->name; c++) {
        if (strcmp(cmd_name, c->name) == 0) {
            return c->handler(args);
        }
    }

    printf("Unknown command: .%s\n", cmd_name);
    printf("Use .help for a list of commands\n");
    return 1;
}

/* ============================================================================
 * SQL Execution
 * ============================================================================ */

static int execute_sql(const char *sql) {
    struct timespec start, end;
    if (config.timing) {
        clock_gettime(CLOCK_MONOTONIC, &start);
    }

    eblite_stmt *stmt = eblite_prepare(db, sql);
    if (!stmt) {
        printf("Error preparing statement\n");
        return 1;
    }

    if (eblite_error(db) != EBLITE_OK) {
        printf("Error: %s\n", eblite_errmsg(db));
        eblite_finalize(stmt);
        return 1;
    }

    int col_count = eblite_column_count(stmt);
    int row_count = 0;

    /* Calculate column widths for column mode */
    int widths[128] = {0};
    if (strcmp(config.mode, "column") == 0 && col_count > 0) {
        for (int i = 0; i < col_count && i < 128; i++) {
            const char *name = eblite_column_name(stmt, i);
            widths[i] = name ? strlen(name) : 4;
            if (widths[i] < 4) widths[i] = 4;
            if (widths[i] > 40) widths[i] = 40;
        }
    }

    /* Print headers */
    if (config.headers && col_count > 0) {
        if (strcmp(config.mode, "column") == 0) {
            print_separator(col_count, widths);
            printf("|");
            for (int i = 0; i < col_count; i++) {
                const char *name = eblite_column_name(stmt, i);
                printf(" %-*s |", widths[i], name ? name : "?");
            }
            printf("\n");
            print_separator(col_count, widths);
        } else if (strcmp(config.mode, "csv") == 0) {
            for (int i = 0; i < col_count; i++) {
                if (i > 0) printf("%c", config.separator);
                printf("%s", eblite_column_name(stmt, i));
            }
            printf("\n");
        }
    }

    /* Print rows */
    int rc;
    while ((rc = eblite_step(stmt)) == EBLITE_ROW) {
        row_count++;

        if (strcmp(config.mode, "column") == 0) {
            print_row_column(stmt, col_count, widths);
        } else if (strcmp(config.mode, "csv") == 0) {
            print_row_csv(stmt, col_count);
        } else if (strcmp(config.mode, "line") == 0) {
            for (int i = 0; i < col_count; i++) {
                const char *name = eblite_column_name(stmt, i);
                const char *val = eblite_column_text(stmt, i);
                printf("%s = %s\n", name ? name : "?", val ? val : "NULL");
            }
            printf("\n");
        }
    }

    /* Print footer */
    if (strcmp(config.mode, "column") == 0 && col_count > 0 && row_count > 0) {
        print_separator(col_count, widths);
    }

    if (config.timing) {
        clock_gettime(CLOCK_MONOTONIC, &end);
        double elapsed = (end.tv_sec - start.tv_sec) +
                        (end.tv_nsec - start.tv_nsec) / 1e9;
        printf("Run time: %.3f seconds\n", elapsed);
    }

    if (row_count > 0 || col_count > 0) {
        printf("%d row(s) returned\n", row_count);
    }

    eblite_finalize(stmt);
    return 0;
}

/* ============================================================================
 * REPL
 * ============================================================================ */

static char *read_line(const char *prompt) {
    static char line[MAX_LINE_LENGTH];

    printf("%s", prompt);
    fflush(stdout);

    if (!fgets(line, sizeof(line), stdin)) {
        return NULL;
    }

    /* Remove trailing newline */
    size_t len = strlen(line);
    if (len > 0 && line[len - 1] == '\n') {
        line[len - 1] = '\0';
    }

    return line;
}

static void repl(void) {
    char sql[MAX_SQL_LENGTH] = {0};
    size_t sql_len = 0;
    bool in_statement = false;

    printf("EBLite version %s\n", eblite_version());
    printf("Enter \".help\" for usage hints.\n");

    while (running) {
        const char *prompt = in_statement ? "   ...> " : "eblite> ";
        char *line = read_line(prompt);

        if (!line) {
            break;
        }

        /* Skip empty lines */
        char *p = line;
        while (*p && isspace(*p)) p++;
        if (*p == '\0') continue;

        /* Handle dot commands */
        if (*p == '.' && !in_statement) {
            handle_command(p);
            continue;
        }

        /* Append to SQL buffer */
        size_t len = strlen(line);
        if (sql_len + len + 1 >= MAX_SQL_LENGTH) {
            printf("SQL statement too long\n");
            sql_len = 0;
            sql[0] = '\0';
            in_statement = false;
            continue;
        }

        if (sql_len > 0) {
            sql[sql_len++] = ' ';
        }
        memcpy(sql + sql_len, line, len);
        sql_len += len;
        sql[sql_len] = '\0';

        /* Check for statement terminator */
        if (strchr(line, ';')) {
            execute_sql(sql);
            sql_len = 0;
            sql[0] = '\0';
            in_statement = false;
        } else {
            in_statement = true;
        }
    }
}

/* ============================================================================
 * Main
 * ============================================================================ */

static void print_usage(const char *prog) {
    printf("Usage: %s [OPTIONS] [DATABASE]\n", prog);
    printf("\n");
    printf("Options:\n");
    printf("  -h, --help       Show this help\n");
    printf("  -version         Show version\n");
    printf("  -cmd CMD         Execute CMD before interactive\n");
    printf("  -csv             Set output mode to CSV\n");
    printf("  -column          Set output mode to column (default)\n");
    printf("  -line            Set output mode to line\n");
    printf("  -separator SEP   Set CSV separator (default: |)\n");
    printf("  -noheader        Don't show column headers\n");
    printf("  -stats           Show statistics on exit\n");
    printf("\n");
}

int main(int argc, char **argv) {
    /* Parse arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-version") == 0) {
            printf("EBLite version %s\n", eblite_version());
            return 0;
        }
        if (strcmp(argv[i], "-csv") == 0) {
            config.mode = "csv";
        } else if (strcmp(argv[i], "-column") == 0) {
            config.mode = "column";
        } else if (strcmp(argv[i], "-line") == 0) {
            config.mode = "line";
        } else if (strcmp(argv[i], "-noheader") == 0) {
            config.headers = false;
        } else if (strcmp(argv[i], "-separator") == 0 && i + 1 < argc) {
            config.separator = argv[++i][0];
        } else if (strcmp(argv[i], "-stats") == 0) {
            config.stats = true;
        } else if (argv[i][0] != '-') {
            config.db_path = argv[i];
        }
    }

    /* Default database path */
    if (!config.db_path) {
        config.db_path = ":memory:";
    }

    /* Open database */
    eblite_config db_config = eblite_default_config();
    db = eblite_open(config.db_path, &db_config);

    if (!db) {
        fprintf(stderr, "Failed to open database: %s\n", config.db_path);
        return 1;
    }

    /* Set up signal handler */
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    /* Run REPL */
    repl();

    /* Cleanup */
    eblite_close(db);

    printf("Goodbye!\n");
    return 0;
}
