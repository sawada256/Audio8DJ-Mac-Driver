/**
 * @file status_file.h
 * @brief Safe opening of the diagnostic status and log files in shared directories.
 */
#ifndef A8DJ_STATUS_FILE_H
#define A8DJ_STATUS_FILE_H
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/**
 * Opens a status file for rewriting (truncated to zero length).
 *
 * The file must be a regular file with one link, owned by this process's
 * effective user; symlinks are not followed. Created with mode 0644.
 *
 * @param path File path.
 * @return Stream opened for writing, or NULL if any check fails.
 */
static inline FILE *A8DJ_OpenStatusFile(const char *path)
{
    // Check the opened inode before truncating. A symlink, FIFO or hard link
    // planted at the public diagnostic path must not redirect/capture writes.
    int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_nlink != 1 || info.st_uid != geteuid() || ftruncate(fd, 0) != 0) {
        close(fd);
        return NULL;
    }
    FILE *file = fdopen(fd, "w");
    if (!file) close(fd);
    return file;
}

/**
 * Opens a log file for appending, with the same checks as A8DJ_OpenStatusFile.
 *
 * Starts over once the log passes maxBytes so a long-running session cannot
 * fill /tmp.
 *
 * @param path     File path.
 * @param maxBytes Size above which the file is truncated before appending.
 * @return Stream opened for appending, or NULL if any check fails.
 */
static inline FILE *A8DJ_OpenLogFile(const char *path, off_t maxBytes)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_nlink != 1 || info.st_uid != geteuid() ||
        (info.st_size > maxBytes && ftruncate(fd, 0) != 0)) {
        close(fd);
        return NULL;
    }
    FILE *file = fdopen(fd, "a");
    if (!file) close(fd);
    return file;
}
#endif
