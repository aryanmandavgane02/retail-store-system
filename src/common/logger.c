#include "logger.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static long long g_max_bytes = 1024 * 1024;

void log_set_max_bytes(long long max)
{
    if (max > 0)
        g_max_bytes = max;
}

/* Opens path for appending and takes an exclusive lock on it, making sure the
 * locked descriptor still refers to the file currently named path. */
static int open_locked(const char *path)
{
    for (int attempt = 0; attempt < 5; attempt++) {
        int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0640);
        if (fd < 0)
            return -1;
        if (flock(fd, LOCK_EX) != 0) {
            close(fd);
            return -1;
        }
        struct stat by_fd, by_name;
        if (fstat(fd, &by_fd) == 0 && stat(path, &by_name) == 0 &&
            by_fd.st_ino == by_name.st_ino && by_fd.st_dev == by_name.st_dev)
            return fd;
        /* Someone rotated the file between our open() and flock(): our descriptor
         * points at the old inode (now <file>.1). Drop it and open the new file. */
        close(fd);
    }
    return -1;
}

int log_line(const char *dir, const char *file, const char *fmt, ...)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, file);

    char line[2048];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int n = (int)strftime(line, sizeof line, "%Y-%m-%d %H:%M:%S", &tm);
    n += snprintf(line + n, sizeof line - (size_t)n, " [%d] ", (int)getpid());

    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    n += m;
    if (n > (int)sizeof line - 2)
        n = (int)sizeof line - 2;
    /* Neutralise newlines in user-supplied text so one event = one line. */
    for (int i = 0; i < n; i++)
        if (line[i] == '\n' || line[i] == '\r')
            line[i] = ' ';
    line[n++] = '\n';

    int fd = open_locked(path);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size + n > g_max_bytes) {
        char old[520];
        snprintf(old, sizeof old, "%s.1", path);
        /* rename() is atomic: the name now points at a new, empty file as soon as we
         * reopen, and the previous contents keep their inode under the .1 name. */
        if (rename(path, old) == 0) {
            close(fd);   /* releases our lock on the old inode */
            fd = open_locked(path);
            if (fd < 0)
                return -1;
        }
    }

    int rc = write(fd, line, (size_t)n) == n ? 0 : -1;
    flock(fd, LOCK_UN);
    close(fd);
    return rc;
}

int tail_lines(const char *path, int n, Buf *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    off_t end = lseek(fd, 0, SEEK_END);   /* file size */
    if (end <= 0) {
        close(fd);
        return 0;
    }
    /* Walk backwards in 4 KiB blocks, counting newlines, until we have n lines. */
    char block[4096];
    off_t pos = end, start = 0;
    int newlines = 0;
    while (pos > 0 && !start) {
        size_t want = pos >= (off_t)sizeof block ? sizeof block : (size_t)pos;
        pos -= (off_t)want;
        if (lseek(fd, pos, SEEK_SET) < 0 || read(fd, block, want) != (ssize_t)want)
            break;
        for (size_t i = want; i-- > 0;) {
            /* The file's final newline ends the last line; it does not start a new one. */
            if (block[i] == '\n' && pos + (off_t)i != end - 1 && ++newlines == n) {
                start = pos + (off_t)i + 1;
                break;
            }
        }
    }
    lseek(fd, start, SEEK_SET);
    ssize_t r;
    while ((r = read(fd, block, sizeof block)) > 0)
        buf_putn(out, block, (size_t)r);
    close(fd);
    return 0;
}
