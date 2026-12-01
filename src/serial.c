#define _DEFAULT_SOURCE

#include "rserial.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <termios.h>
#include <unistd.h>

/**
 * @brief 整数波特率与 termios speed_t 的映射项。
 */
struct BaudSpeed {
    int baud;
    speed_t speed;
};

/**
 * @brief 支持的整数波特率表。
 *
 * 不同平台提供的 B* 常量不完全相同，所以高速率用 #ifdef 保护；
 * 调用方传入表中没有的值时，SerialOpen / SerialConfigure 返回 EINVAL。
 */
static const struct BaudSpeed kBaudTable[] = {
    {1200, B1200},
    {2400, B2400},
    {4800, B4800},
    {9600, B9600},
    {19200, B19200},
    {38400, B38400},
    {57600, B57600},
    {115200, B115200},
#ifdef B230400
    {230400, B230400},
#endif
#ifdef B460800
    {460800, B460800},
#endif
#ifdef B500000
    {500000, B500000},
#endif
#ifdef B576000
    {576000, B576000},
#endif
#ifdef B921600
    {921600, B921600},
#endif
#ifdef B1000000
    {1000000, B1000000},
#endif
#ifdef B1152000
    {1152000, B1152000},
#endif
#ifdef B1500000
    {1500000, B1500000},
#endif
#ifdef B2000000
    {2000000, B2000000},
#endif
#ifdef B2500000
    {2500000, B2500000},
#endif
#ifdef B3000000
    {3000000, B3000000},
#endif
#ifdef B3500000
    {3500000, B3500000},
#endif
#ifdef B4000000
    {4000000, B4000000},
#endif
};

/**
 * @brief 把整数波特率转换成 termios 的 speed_t。
 *
 * @param[in]  baud  整数波特率。
 * @param[out] speed 转换结果，不可为 NULL。
 *
 * @return 找到返回 0；不支持返回 -1。
 */
static int BaudToSpeed(int baud, speed_t *speed) {
    for (size_t i = 0; i < sizeof(kBaudTable) / sizeof(kBaudTable[0]); ++i) {
        if (kBaudTable[i].baud == baud) {
            *speed = kBaudTable[i].speed;
            return 0;
        }
    }
    return -1;
}

/**
 * @brief 检查 SerialConfig 的字段是否合法。
 *
 * @param[in] config 待检查的配置。
 *
 * @return 合法返回 0；否则返回对应的 errno 值（不直接设置 errno）。
 */
static int ValidateConfig(const SerialConfig *config) {
    if (config == NULL) {
        return EINVAL;
    }

    // 目前只支持 5..8 数据位；9 位等特殊模式不在本模块范围内。
    if (config->data_bits < 5 || config->data_bits > 8) {
        return EINVAL;
    }

    if (config->parity != kSerialParityNone &&
        config->parity != kSerialParityEven &&
        config->parity != kSerialParityOdd) {
        return EINVAL;
    }

    if (config->stop_bits != kSerialStopOne &&
        config->stop_bits != kSerialStopTwo) {
        return EINVAL;
    }

    if (config->flow != kSerialFlowNone &&
        config->flow != kSerialFlowRtsCts &&
        config->flow != kSerialFlowXonXoff) {
        return EINVAL;
    }

    speed_t speed;
    if (BaudToSpeed(config->baud, &speed) < 0) {
        return EINVAL;
    }

    // 某些平台没有 CRTSCTS；如果调用方请求硬件流控，明确返回 ENOTSUP。
    if (config->flow == kSerialFlowRtsCts) {
#ifndef CRTSCTS
        return ENOTSUP;
#endif
    }

    return 0;
}

/**
 * @brief 把 SerialConfig 应用到已经打开的 fd。
 *
 * @param[in] fd     串口 fd。
 * @param[in] config 已通过 ValidateConfig 的配置。
 *
 * @return 成功返回 0；失败返回 -1 并保留 errno。
 *
 * @note 该函数只负责 termios 部分，不处理 O_NONBLOCK；阻塞模式由
 *       SerialOpen / SerialConfigure 在调用本函数后单独设置。
 */
static int ApplyConfig(int fd, const SerialConfig *config) {
    struct termios tty;
    if (tcgetattr(fd, &tty) < 0) {
        return -1;
    }

    // 先切到原始模式：关闭回显、行缓冲、信号字符和换行转换。
    cfmakeraw(&tty);

    // 数据位：先清空 CSIZE，再按 5..8 设置。
    tty.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB);
    switch (config->data_bits) {
        case 5:
            tty.c_cflag |= CS5;
            break;
        case 6:
            tty.c_cflag |= CS6;
            break;
        case 7:
            tty.c_cflag |= CS7;
            break;
        case 8:
            tty.c_cflag |= CS8;
            break;
        default:
            errno = EINVAL;
            return -1;
    }

    // 校验位：none 保持清除；even 只设 PARENB；odd 设 PARENB | PARODD。
    switch (config->parity) {
        case kSerialParityNone:
            break;
        case kSerialParityEven:
            tty.c_cflag |= PARENB;
            break;
        case kSerialParityOdd:
            tty.c_cflag |= (PARENB | PARODD);
            break;
        default:
            errno = EINVAL;
            return -1;
    }

    // 停止位：1 位保持清除，2 位设置 CSTOPB。
    if (config->stop_bits == kSerialStopTwo) {
        tty.c_cflag |= CSTOPB;
    }

    // 流控：先清空硬件和软件流控，再按配置打开。
#ifdef CRTSCTS
    tty.c_cflag &= ~CRTSCTS;
#endif
    tty.c_iflag &= ~(IXON | IXOFF | IXANY);

    switch (config->flow) {
        case kSerialFlowNone:
            break;
        case kSerialFlowRtsCts:
#ifdef CRTSCTS
            tty.c_cflag |= CRTSCTS;
            break;
#else
            errno = ENOTSUP;
            return -1;
#endif
        case kSerialFlowXonXoff:
            tty.c_iflag |= (IXON | IXOFF);
            break;
        default:
            errno = EINVAL;
            return -1;
    }

    // 串口通常需要 CLOCAL | CREAD；前者忽略调制解调器控制线，
    // 后者允许接收数据。
    tty.c_cflag |= (CLOCAL | CREAD);

    // 非阻塞模式下 VMIN/VTIME 由内核忽略；阻塞模式下表示至少读 1 字节。
    tty.c_cc[VMIN] = 1;
    tty.c_cc[VTIME] = 0;

    speed_t speed;
    if (BaudToSpeed(config->baud, &speed) < 0) {
        errno = EINVAL;
        return -1;
    }
    if (cfsetispeed(&tty, speed) < 0) {
        return -1;
    }
    if (cfsetospeed(&tty, speed) < 0) {
        return -1;
    }

    return tcsetattr(fd, TCSANOW, &tty);
}

/**
 * @brief 设置或清除 fd 的 O_NONBLOCK。
 *
 * @param[in] fd         串口 fd。
 * @param[in] nonblocking true 设置 O_NONBLOCK；false 清除。
 *
 * @return 成功返回 0；失败返回 -1 并保留 errno。
 */
static int SetBlockingMode(int fd, bool nonblocking) {
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) {
        return -1;
    }

    if (nonblocking) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }

    return fcntl(fd, F_SETFL, flags);
}

int SerialConfigInit(SerialConfig *config, int baud) {
    if (config == NULL) {
        errno = EINVAL;
        return -1;
    }

    config->baud = baud;
    config->data_bits = 8;
    config->parity = kSerialParityNone;
    config->stop_bits = kSerialStopOne;
    config->flow = kSerialFlowNone;
    config->nonblocking = true;
    return 0;
}

int SerialOpen(const char *path, const SerialConfig *config) {
    if (path == NULL || config == NULL) {
        errno = EINVAL;
        return -1;
    }

    int config_error = ValidateConfig(config);
    if (config_error != 0) {
        errno = config_error;
        return -1;
    }

    // 固定先用 O_NONBLOCK 打开，避免等待载波；如果调用方要阻塞模式，
    // 配置完成后再清除 O_NONBLOCK。
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    if (ApplyConfig(fd, config) < 0) {
        goto fail;
    }

    // 丢弃打开前残留的输入，避免读到上一次会话的脏数据。
    if (tcflush(fd, TCIFLUSH) < 0) {
        goto fail;
    }

    if (!config->nonblocking && SetBlockingMode(fd, false) < 0) {
        goto fail;
    }

    return fd;

fail: {
    // close 可能覆盖 errno，保存后恢复，方便调用方打印准确原因。
    int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return -1;
}
}

int SerialConfigure(int fd, const SerialConfig *config) {
    if (fd < 0 || config == NULL) {
        errno = EINVAL;
        return -1;
    }

    int config_error = ValidateConfig(config);
    if (config_error != 0) {
        errno = config_error;
        return -1;
    }

    // 保存旧状态，失败时尽量回滚，避免串口停留在半配置状态。
    struct termios old_tty;
    if (tcgetattr(fd, &old_tty) < 0) {
        return -1;
    }

    int old_flags = fcntl(fd, F_GETFL);
    if (old_flags < 0) {
        return -1;
    }

    if (ApplyConfig(fd, config) < 0) {
        int saved_errno = errno;
        (void)tcsetattr(fd, TCSANOW, &old_tty);
        errno = saved_errno;
        return -1;
    }

    if (SetBlockingMode(fd, config->nonblocking) < 0) {
        int saved_errno = errno;
        (void)tcsetattr(fd, TCSANOW, &old_tty);
        (void)fcntl(fd, F_SETFL, old_flags);
        errno = saved_errno;
        return -1;
    }

    return 0;
}

int SerialFlush(int fd, bool input, bool output) {
    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }

    int queue;
    if (input && output) {
        queue = TCIOFLUSH;
    } else if (input) {
        queue = TCIFLUSH;
    } else if (output) {
        queue = TCOFLUSH;
    } else {
        // 两个方向都不刷新，视为成功，不调用 tcflush。
        return 0;
    }

    return tcflush(fd, queue);
}
