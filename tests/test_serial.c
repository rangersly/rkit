#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 600

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "rserial.h"

static int failures = 0;

static void ShowTest(int test) {
    if (test) {
        printf("\033[32mOK!\033[0m\n");
    } else {
        printf("\033[31mERROR!\033[0m\n");
        failures++;
    }
}

/**
 * @brief 打开一个伪终端主端，并取得从端路径。
 *
 * 返回主端 fd；失败返回 -1。
 */
static int OpenPtyMaster(char *slave_path, size_t size) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        return -1;
    }
    if (grantpt(master) < 0 || unlockpt(master) < 0) {
        close(master);
        return -1;
    }
    const char *name = ptsname(master);
    if (name == NULL) {
        close(master);
        return -1;
    }
    snprintf(slave_path, size, "%s", name);
    return master;
}

static void InitConfig(SerialConfig *config, int baud) {
    if (SerialConfigInit(config, baud) != 0) {
        perror("SerialConfigInit");
        exit(1);
    }
}

/* ------------------------------------------------------------------ */
/* 配置默认值与参数校验                                                */
/* ------------------------------------------------------------------ */

static void TestConfigInitAndValidation(void) {
    errno = 0;
    printf("SerialConfigInit(NULL) 返回 EINVAL : ");
    ShowTest(SerialConfigInit(NULL, 9600) == -1 && errno == EINVAL);

    SerialConfig config;
    memset(&config, 0, sizeof(config));
    printf("SerialConfigInit 成功 : ");
    ShowTest(SerialConfigInit(&config, 115200) == 0);
    printf("默认值：115200 / 8 / N / 1 / 无流控 / 非阻塞 : ");
    ShowTest(config.baud == 115200 && config.data_bits == 8 &&
             config.parity == kSerialParityNone &&
             config.stop_bits == kSerialStopOne &&
             config.flow == kSerialFlowNone && config.nonblocking);

    errno = 0;
    printf("SerialOpen(NULL, config) 返回 EINVAL : ");
    ShowTest(SerialOpen(NULL, &config) == -1 && errno == EINVAL);

    errno = 0;
    printf("SerialOpen(path, NULL) 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", NULL) == -1 &&
             errno == EINVAL);

    SerialConfig bad;

    InitConfig(&bad, 12345);
    errno = 0;
    printf("不支持的波特率返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    bad.data_bits = 4;
    errno = 0;
    printf("data_bits=4 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    bad.data_bits = 9;
    errno = 0;
    printf("data_bits=9 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    bad.parity = (SerialParity)99;
    errno = 0;
    printf("非法 parity 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    bad.stop_bits = (SerialStopBits)99;
    errno = 0;
    printf("非法 stop_bits 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    bad.flow = (SerialFlow)99;
    errno = 0;
    printf("非法 flow 返回 EINVAL : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1 &&
             errno == EINVAL);

    InitConfig(&bad, 9600);
    printf("合法配置但设备不存在返回 -1 : ");
    ShowTest(SerialOpen("/nonexistent/rkit-no-such-device", &bad) == -1);

    errno = 0;
    printf("SerialConfigure(-1) 返回 EINVAL : ");
    ShowTest(SerialConfigure(-1, &config) == -1 && errno == EINVAL);

    errno = 0;
    printf("SerialConfigure(fd, NULL) 返回 EINVAL : ");
    ShowTest(SerialConfigure(0, NULL) == -1 && errno == EINVAL);

    errno = 0;
    printf("SerialFlush(-1) 返回 EINVAL : ");
    ShowTest(SerialFlush(-1, true, false) == -1 && errno == EINVAL);

    printf("SerialFlush(fd, false, false) 返回 0 : ");
    ShowTest(SerialFlush(0, false, false) == 0);
}

/* ------------------------------------------------------------------ */
/* 伪终端上的打开与配置                                                */
/* ------------------------------------------------------------------ */

static void TestOpenAndConfigure(void) {
    char path[128];
    int master = OpenPtyMaster(path, sizeof(path));
    printf("创建伪终端 : ");
    ShowTest(master >= 0);

    if (master < 0) {
        return;
    }

    SerialConfig config;
    InitConfig(&config, 9600);
    int fd = SerialOpen(path, &config);
    printf("SerialOpen 9600 8N1 非阻塞 : ");
    ShowTest(fd >= 0);

    if (fd >= 0) {
        struct termios tty;
        printf("tcgetattr 成功 : ");
        ShowTest(tcgetattr(fd, &tty) == 0);

        printf("数据位为 CS8 : ");
        ShowTest((tty.c_cflag & CSIZE) == CS8);
        printf("无校验 / 1 停止位 : ");
        ShowTest((tty.c_cflag & (PARENB | CSTOPB)) == 0);
#ifdef CRTSCTS
        printf("无硬件流控 : ");
        ShowTest((tty.c_cflag & CRTSCTS) == 0);
#endif
        printf("无软件流控 : ");
        ShowTest((tty.c_iflag & (IXON | IXOFF | IXANY)) == 0);
        printf("CLOCAL 与 CREAD 已设置 : ");
        ShowTest((tty.c_cflag & (CLOCAL | CREAD)) == (CLOCAL | CREAD));
        printf("输入输出波特率为 B9600 : ");
        ShowTest(cfgetispeed(&tty) == B9600 && cfgetospeed(&tty) == B9600);
        printf("原始模式（无 ICANON / ECHO） : ");
        ShowTest((tty.c_lflag & (ICANON | ECHO)) == 0);

        int flags = fcntl(fd, F_GETFL);
        printf("fd 带 O_NONBLOCK : ");
        ShowTest(flags >= 0 && (flags & O_NONBLOCK) != 0);
        printf("fd 带 FD_CLOEXEC : ");
        ShowTest((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);

        printf("SerialFlush 输入 : ");
        ShowTest(SerialFlush(fd, true, false) == 0);
        printf("SerialFlush 输出 : ");
        ShowTest(SerialFlush(fd, false, true) == 0);
        printf("SerialFlush 双向 : ");
        ShowTest(SerialFlush(fd, true, true) == 0);

        SerialConfig next;
        InitConfig(&next, 19200);
        next.data_bits = 8;
        next.stop_bits = kSerialStopTwo;
        next.flow = kSerialFlowXonXoff;

        printf("SerialConfigure 改为 19200 8N2 XON/XOFF : ");
        ShowTest(SerialConfigure(fd, &next) == 0);

        printf("重新读取 termios 成功 : ");
        ShowTest(tcgetattr(fd, &tty) == 0);
        printf("数据位仍为 CS8 : ");
        ShowTest((tty.c_cflag & CSIZE) == CS8);
        printf("无校验 : ");
        ShowTest((tty.c_cflag & (PARENB | PARODD)) == 0);
        printf("2 个停止位 : ");
        ShowTest((tty.c_cflag & CSTOPB) != 0);
        printf("软件流控已开启 : ");
        ShowTest((tty.c_iflag & (IXON | IXOFF)) == (IXON | IXOFF));
        printf("输入输出波特率为 B19200 : ");
        ShowTest(cfgetispeed(&tty) == B19200 && cfgetospeed(&tty) == B19200);

        next.nonblocking = false;
        printf("SerialConfigure 切换为阻塞模式 : ");
        ShowTest(SerialConfigure(fd, &next) == 0);
        flags = fcntl(fd, F_GETFL);
        printf("O_NONBLOCK 已清除 : ");
        ShowTest(flags >= 0 && (flags & O_NONBLOCK) == 0);

        close(fd);
    }

    SerialConfig blocking;
    InitConfig(&blocking, 9600);
    blocking.nonblocking = false;
    fd = SerialOpen(path, &blocking);
    printf("SerialOpen 阻塞模式成功 : ");
    ShowTest(fd >= 0);
    if (fd >= 0) {
        int flags = fcntl(fd, F_GETFL);
        printf("阻塞模式 fd 无 O_NONBLOCK : ");
        ShowTest(flags >= 0 && (flags & O_NONBLOCK) == 0);
        close(fd);
    }

    close(master);
}

int main(void) {
    printf("==================\n");
    printf("===Test serial====\n");
    printf("==================\n\n");

    TestConfigInitAndValidation();
    TestOpenAndConfigure();

    printf("\n==================\n");
    if (failures == 0) {
        printf("\033[32mALL TESTS PASSED\033[0m\n");
    } else {
        printf("\033[31m%d TEST(S) FAILED\033[0m\n", failures);
    }
    printf("==================\n");

    return failures == 0 ? 0 : 1;
}
