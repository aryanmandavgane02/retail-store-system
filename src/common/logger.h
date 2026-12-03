/* logger.h - append-only log files shared by many processes (lecture: Files).
 *
 * Apache runs a separate CGI process per request, and the daemon writes too,
 * so several processes may append to the same file at once. Each line is
 * written with a single write(2) on an O_APPEND descriptor while holding an
 * exclusive flock(2), so lines never interleave.
 *
 * Rotation: when a file grows past the limit, the process holding the lock
 * rename()s it to <file>.1. A process that opened the old file just before the
 * rename notices, after taking the lock, that the inode behind its descriptor
 * (fstat) is no longer the inode the name points to (stat), and reopens.
 */
#ifndef RS_LOGGER_H
#define RS_LOGGER_H

#include "buf.h"

/* Appends "<timestamp> [pid] <message>\n" to <dir>/<file>. Returns 0 on success. */
int log_line(const char *dir, const char *file, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* Rotation threshold in bytes (default 1 MiB). */
void log_set_max_bytes(long long max);

/* Appends the last n lines of path to out, reading backwards from the end of the
 * file with lseek(2), so the cost does not depend on the file's size. */
int tail_lines(const char *path, int n, Buf *out);

#endif
