# serial 模块 API 参考

`rkit` 工具箱中的串口模块：以可配置方式打开串口，支持数据位、校验位、停止位、流控和阻塞/非阻塞模式。

## 概述

`rserial.h` 把“打开串口 + 读取旧配置 + 原始模式 + 设置波特率/数据位/校验/停止位/流控”封装成一次调用。返回的 fd 可以直接配合 `rio.h` 的 `IoRead` / `IoWrite` 以及 `mypoll.h` 的监听池使用。

库只负责打开和配置，不维护读写缓冲，也不解析协议。

## 头文件与包含

```c
#include "rserial.h"
```

公开头文件带 `#ifndef` 防护符与 `extern "C"` 守卫，可直接被 C 与 C++ 调用。

## 数据结构

### SerialParity

```c
typedef enum {
    kSerialParityNone,
    kSerialParityEven,
    kSerialParityOdd,
} SerialParity;
```

### SerialStopBits

```c
typedef enum {
    kSerialStopOne,
    kSerialStopTwo,
} SerialStopBits;
```

### SerialFlow

```c
typedef enum {
    kSerialFlowNone,
    kSerialFlowRtsCts,
    kSerialFlowXonXoff,
} SerialFlow;
```

### SerialConfig

```c
typedef struct {
    int baud;
    int data_bits;
    SerialParity parity;
    SerialStopBits stop_bits;
    SerialFlow flow;
    bool nonblocking;
} SerialConfig;
```

| 字段 | 说明 |
|---|---|
| `baud` | 整数波特率，如 9600、115200 |
| `data_bits` | 数据位，取值 5..8 |
| `parity` | 无校验 / 偶校验 / 奇校验 |
| `stop_bits` | 1 或 2 个停止位 |
| `flow` | 无流控 / RTS-CTS / XON-XOFF |
| `nonblocking` | `true` 保留 `O_NONBLOCK`；`false` 改回阻塞 |

## API 参考

### SerialConfigInit

```c
int SerialConfigInit(SerialConfig *config, int baud);
```

用默认值填充配置：

- `data_bits = 8`
- `parity = kSerialParityNone`
- `stop_bits = kSerialStopOne`
- `flow = kSerialFlowNone`
- `nonblocking = true`

`config` 为 `NULL` 时返回 `-1`，`errno = EINVAL`。`baud` 只写入字段，不在这里校验。

### SerialOpen

```c
int SerialOpen(const char *path, const SerialConfig *config);
```

打开并配置串口。

- `path`：设备路径，如 `/dev/ttyUSB0`，不可为 `NULL`。
- `config`：配置，不可为 `NULL`，通常先用 `SerialConfigInit` 初始化。
- 成功返回 fd；失败返回 `-1` 并保留 `errno`。

内部行为：

| 步骤 | 说明 |
|---|---|
| 打开 | `O_RDWR \| O_NOCTTY \| O_NONBLOCK \| O_CLOEXEC` |
| 原始模式 | `cfmakeraw` |
| 数据位 | 5..8 映射为 `CS5..CS8` |
| 校验 | 无 / 偶 / 奇 |
| 停止位 | 1 或 2 |
| 流控 | 无 / `CRTSCTS` / `IXON \| IXOFF` |
| 波特率 | 整数映射为 `B*` 常量 |
| 阻塞模式 | 先非阻塞打开，配置完成后再按 `nonblocking` 决定是否清除 `O_NONBLOCK` |
| 清理 | `tcflush(fd, TCIFLUSH)` 丢弃打开前残留输入 |

错误码：

- `EINVAL`：`path` / `config` 为 `NULL`、`data_bits` 越界、枚举值非法、波特率不支持。
- `ENOTSUP`：请求的流控在当前平台不可用。
- 其它：`open` / `tcgetattr` / `tcsetattr` / `fcntl` 的系统错误。

### SerialConfigure

```c
int SerialConfigure(int fd, const SerialConfig *config);
```

对已打开的串口重新配置。

- 只修改 termios 参数和 `O_NONBLOCK` 状态，不关闭 fd。
- 不自动刷新输入/输出队列；需要时调用 `SerialFlush`。
- 失败时会尽量恢复调用前的 termios 和 `O_NONBLOCK` 状态。

### SerialFlush

```c
int SerialFlush(int fd, bool input, bool output);
```

- `input == true`：刷新输入队列。
- `output == true`：刷新输出队列。
- 两者都为 `true`：双向刷新。
- 两者都为 `false`：直接返回 `0`。

## 支持的波特率

当前支持以下整数波特率；不同平台提供的高速常量可能不同，不支持的波特率返回 `EINVAL`：

```text
1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200,
230400, 460800, 500000, 576000, 921600,
1000000, 1152000, 1500000, 2000000,
2500000, 3000000, 3500000, 4000000
```

暂不支持任意非标准波特率（Linux `BOTHER` / `termios2`）。

## 使用示例

以 115200、8 数据位、偶校验、1 停止位、无流控、非阻塞方式打开：

```c
#include "mypoll.h"
#include "rio.h"
#include "rserial.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int running = 1;

static void OnReadable(Poller *poller, PollerEvent event, void *context) {
    (void)context;

    if (event.invalid) {
        running = 0;
        return;
    }

    if (event.error || event.hangup) {
        PollerDel(poller, event.fd);
        running = 0;
        return;
    }

    if (!event.readable) {
        return;
    }

    char buf[256];
    ssize_t n = IoRead(event.fd, buf, sizeof(buf));
    if (n > 0) {
        write(STDOUT_FILENO, buf, (size_t)n);
    } else if (n == 0 ||
               (errno != EAGAIN && errno != EWOULDBLOCK)) {
        PollerDel(poller, event.fd);
        running = 0;
    }
}

int main(void) {
    SerialConfig config;
    if (SerialConfigInit(&config, 115200) != 0) {
        return 1;
    }
    config.parity = kSerialParityEven;

    int fd = SerialOpen("/dev/ttyUSB0", &config);
    if (fd < 0) {
        fprintf(stderr, "open serial failed: %s\n", strerror(errno));
        return 1;
    }

    Poller *poller = PollerCreate(16);
    if (poller == NULL ||
        PollerAdd(poller, fd, kPollerRead, OnReadable, NULL) != 0) {
        close(fd);
        PollerDestroy(poller);
        return 1;
    }

    while (running) {
        if (PollerRun(poller, -1) < 0) {
            break;
        }
    }

    PollerDestroy(poller);
    close(fd);
    return 0;
}
```

## 注意事项

- **fd 所有权**：`SerialOpen` 不负责关闭返回的 fd，调用方需自行 `close`。
- **非阻塞模式**：默认 `config.nonblocking = true`，读写可能返回 `EAGAIN` / `EWOULDBLOCK`，适合配合监听池。
- **阻塞模式**：`config.nonblocking = false` 时，`IoRead` / `IoWrite` 可能阻塞调用线程。
- **不支持任意波特率**：当前只支持上表；需要非标准速率时要自行使用 `termios2`。
- **流控**：`kSerialFlowRtsCts` 依赖平台提供 `CRTSCTS`；不可用时返回 `ENOTSUP`。
- **不缓冲、不解析协议**：读写缓冲、粘包/拆包由调用方处理。
- **平台相关**：依赖 POSIX termios，目前面向 Linux/类 Unix 系统。
