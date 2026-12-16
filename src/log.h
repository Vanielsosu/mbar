/* log.h — optional file logging for mbar: warnings + memory reports.
 *
 * log_warn() always prints to stderr (unchanged behaviour) and, when a
 * log file is open via log_open(), additionally appends a timestamped
 * line to it. log_info()/log_mem() only write to the file. The log file
 * is rotated to <path>.1 once it exceeds 2 MiB. */
#ifndef MP_LOG_H
#define MP_LOG_H

#include <stdbool.h>

/* Open `path` for appending (created if missing; directories are not
 * created). NULL or "" disables file logging. On fopen failure an error
 * is printed to stderr and file logging stays disabled. */
void log_open(const char *path);

/* Close the log file (no-op when logging is disabled). */
void log_close(void);

/* True while a log file is open. */
bool log_enabled(void);

/* Print to stderr (exactly like fprintf(stderr, ...)) and, when the log
 * file is open, append "YYYY-MM-DD HH:MM:SS [WARN] <message>". */
void log_warn(const char *fmt, ...);

/* Append "YYYY-MM-DD HH:MM:SS [INFO] <message>" to the log file only
 * (no stderr output); no-op when logging is disabled. */
void log_info(const char *fmt, ...);

/* Append a memory report line to the log file (no-op when disabled):
 * "YYYY-MM-DD HH:MM:SS [MEM] <source>: rss=<N> kB data=<N> kB", read
 * from /proc/self/statm and /proc/self/status (0 on failure). */
void log_mem(const char *source);

#endif /* MP_LOG_H */
