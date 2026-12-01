#include "rio.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int IoSetNonBlocking(int fd, bool enable) {
    // 先读出当前 flags，避免覆盖 O_APPEND、O_CLOEXEC 等其它状态标志。
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) {
        return -1;
    }

    if (enable) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }

    // fcntl 失败时保留 errno（例如 EBADF），交给调用方处理。
    return fcntl(fd, F_SETFL, flags);
}

ssize_t IoRead(int fd, void *buf, size_t len) {
    ssize_t n;
    do {
        n = read(fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n;
}

ssize_t IoWrite(int fd, const void *buf, size_t len) {
    ssize_t n;
    do {
        n = write(fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n;
}
