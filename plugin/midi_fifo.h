/**
 * @file midi_fifo.h
 * @brief Shared FIFO opening policy for the HAL host and the user MIDI agent.
 */
#ifndef A8DJ_MIDI_FIFO_H
#define A8DJ_MIDI_FIFO_H
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/**
 * Creates (if needed) and opens a MIDI FIFO in /tmp.
 *
 * Opens O_RDWR | O_NONBLOCK so both ends always exist: no ENXIO while the
 * peer is not running and no SIGPIPE when it exits. Refuses symlinks and
 * anything that is not a FIFO, and makes the FIFO world read/writable only if
 * this process owns it.
 *
 * @param path FIFO path.
 * @return Open descriptor, or -1 with errno set (EINVAL if @p path is not a FIFO).
 */
static inline int A8DJ_OpenMidiFifo(const char *path)
{
    if (mkfifo(path, 0666) != 0 && errno != EEXIST) return -1;
    // Never follow a symlink or chmod an existing arbitrary file in /tmp.
    // O_RDWR keeps both FIFO ends open without changing process SIGPIPE state.
    int fd = open(path, O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISFIFO(info.st_mode)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    // Cross-user IPC is intentional: _coreaudiod and the GUI user differ.
    // Only the creator can undo its umask; never chmod another user's path.
    if (info.st_uid == geteuid() && fchmod(fd, 0666) != 0) {
        int error = errno;
        close(fd); errno = error;
        return -1;
    }
    return fd;
}
#endif
