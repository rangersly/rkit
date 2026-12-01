# rkit

轻量级 C 工具箱。以模块化方式提供一组可独立使用的通用工具，首个模块是基于 `poll(2)` 的就绪通知池 `mypoll`。C17，无第三方依赖，并附带 CTest 测试。

## 模块

| 模块 | 公开头文件 | 文档 | 说明 |
|---|---|---|---|
| mypoll | [`include/mypoll.h`](include/mypoll.h) | [`docs/mypoll.md`](docs/mypoll.md) | 基于 `poll(2)` 的就绪通知池 |
| io | [`include/rio.h`](include/rio.h) | [`docs/io.md`](docs/io.md) | 非阻塞 `read(2)` / `write(2)` 薄封装 |
| serial | [`include/rserial.h`](include/rserial.h) | [`docs/serial.md`](docs/serial.md) | 串口打开与可配置参数封装 |

新增工具按 [新增工具约定](#新增工具约定) 接入,并在此表登记。

## mypoll 特性

- 基于 `poll(2)` 的就绪通知池，每个 fd 注册一次并绑定自己的回调与 context
- 读 / 写 / 读写三种模式，`PollerMod` 可在运行中切换兴趣
- 就绪项按内部 id 快照分发，回调内可安全 `PollerAdd` / `PollerMod` / `PollerDel`
- `POLLERR` / `POLLHUP` 交给回调处理；`POLLNVAL` 在回调后自动移除
- 多个独立句柄，不依赖全局状态；同一句柄非线程安全
- 不做读写缓冲，库内不输出日志
- C 静态库 + CTest 测试，内置 clang-format / clang-tidy / clangd 配置

## 目录结构

```text
.
├── .clang-format              # clang-format 风格配置
├── .clang-tidy                # clang-tidy 静态检查配置
├── .clangd                    # clangd 配置(指向 build/ 的编译数据库)
├── CMakeLists.txt             # 根构建文件
├── CONTEXT.md                 # 项目词汇表
├── LICENSE                    # MIT
├── README.md
├── docs/
│   ├── io.md                  # io 模块 API 参考
│   ├── mypoll.md              # mypoll 模块 API 参考
│   └── serial.md              # serial 模块 API 参考
├── include/
│   ├── mypoll.h               # mypoll 公开头文件(extern "C" 守卫)
│   ├── rio.h                  # io 公开头文件(extern "C" 守卫)
│   └── rserial.h              # serial 公开头文件(extern "C" 守卫)
├── src/
│   ├── io.c                   # io 实现
│   ├── mypoll.c               # mypoll 实现
│   └── serial.c               # serial 实现
└── tests/
    ├── test_io.c              # io 的 CTest 测试
    ├── test_poll.c            # mypoll 的 CTest 测试
    └── test_serial.c          # serial 的 CTest 测试
```

约定:`include/` 只放公开头文件,`src/` 放实现,`tests/` 放测试;公开头文件统一用 `#ifndef` 防护符 + `extern "C"` 守卫以便 C++ 调用。

## 构建与运行

需要 CMake 3.21 及以上。

```bash
# 配置(默认 Release)
cmake -B build -S .

# 构建
cmake --build build

# 运行测试
ctest --test-dir build
```

### 常用选项

```bash
# Debug 构建
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug

# 关闭测试
cmake -B build -S . -DBUILD_TESTING=OFF

# 只构建某个目标
cmake --build build --target test_poll
```

## 快速上手

从标准输入读取并回显，遇到关闭或错误则退出：

```c
#include "mypoll.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

static int running = 1;

static void OnEvent(Poller *poller, PollerEvent event, void *context) {
    (void)context;
    char buf[256];

    if (event.invalid) {
        /* fd 已失效，库会在回调后自动移除该项 */
        running = 0;
        return;
    }

    if (event.error) {
        PollerDel(poller, event.fd);
        close(event.fd);
        running = 0;
        return;
    }

    if (event.readable) {
        ssize_t n = read(event.fd, buf, sizeof(buf));
        if (n > 0) {
            write(STDOUT_FILENO, buf, (size_t)n);
        } else if (n == 0 ||
                   (errno != EAGAIN && errno != EWOULDBLOCK)) {
            PollerDel(poller, event.fd);
            close(event.fd);
            running = 0;
            return;
        }
    }

    if (event.hangup) {
        PollerDel(poller, event.fd);
        close(event.fd);
        running = 0;
    }
}

int main(void) {
    Poller *poller = PollerCreate(16);
    if (poller == NULL) {
        return 1;
    }
    if (PollerAdd(poller, STDIN_FILENO, kPollerRead, OnEvent, NULL) != 0) {
        PollerDestroy(poller);
        return 1;
    }

    while (running) {
        if (PollerRun(poller, -1) < 0) {
            break;
        }
    }

    PollerDestroy(poller);
    return 0;
}
```

## 作为库使用(FetchContent)

消费方只需在 CMake 中通过 FetchContent 引入本仓库，链接 `rkit::rkit`。本仓库被引入时只构建核心静态库,不会构建测试。

### 从 GitHub 获取(推荐)

消费方 CMakeLists.txt:

```cmake
cmake_minimum_required(VERSION 3.21)
project(myapp LANGUAGES C)

include(FetchContent)
FetchContent_Declare(rkit
    GIT_REPOSITORY git@github.com:rangersly/rkit.git
    GIT_TAG main
)
FetchContent_MakeAvailable(rkit)

add_executable(myapp main.c)
target_link_libraries(myapp PRIVATE rkit::rkit)
```

消费方 main.c:

```c
#include <mypoll.h>

int main(void) {
    Poller *poller = PollerCreate(16);
    if (poller == NULL) {
        return 1;
    }
    PollerDestroy(poller);
    return 0;
}
```

配置与构建:

```bash
cmake -S . -B build
cmake --build build
./build/myapp
```

确认消费方没有构建示例和测试:

```bash
cmake --build build --target help
```

目标列表中应只有 `myapp`、`rkit` 等，不应出现 `test_poll`、`test_io` 或 `test_serial`。

### 固定版本

需要可复现构建时用发布 tag 或提交哈希：

```cmake
GIT_TAG <commit-hash>
```

上面的 `GIT_TAG main` 只用于跟随最新代码；生产环境建议固定到 tag 或 commit。

修改本仓库并提交后，如果消费方没有自动更新，删除缓存再重新配置:

```bash
rm -rf build/_deps/rkit-*
cmake -S . -B build
```

### 从本地仓库引用(备用)

无需联网时，用 `FETCHCONTENT_SOURCE_DIR_RKIT` 直接指向本仓库的工作区，跳过 `git clone` 且包含未提交的改动。

消费方 CMakeLists.txt:

```cmake
cmake_minimum_required(VERSION 3.21)
project(myapp LANGUAGES C)

include(FetchContent)
FetchContent_Declare(rkit
    GIT_REPOSITORY /home/rangersly/rkit
    GIT_TAG main
)
FetchContent_MakeAvailable(rkit)

add_executable(myapp main.c)
target_link_libraries(myapp PRIVATE rkit::rkit)
```

配置时传入工作区路径:

```bash
cmake -S . -B build -DFETCHCONTENT_SOURCE_DIR_RKIT=/home/rangersly/rkit
```

`GIT_REPOSITORY` 指向本地仓库时不会联网，但它执行的是 `git clone`，只能看到**已提交**的内容。如果本仓库还有未提交的改动，消费方拿到的仍是上一次提交的版本。需要先提交；或者直接用上面的 `FETCHCONTENT_SOURCE_DIR_RKIT` 指向工作区以拿到最新状态。

确认消费方没有构建示例和测试:

```bash
cmake --build build --target help
```

目标列表中应只有 `myapp`、`rkit` 等，不应出现 `test_poll`、`test_io` 或 `test_serial`。

## mypoll API 概览

完整说明见 [`docs/mypoll.md`](docs/mypoll.md) 与头文件 [`include/mypoll.h`](include/mypoll.h)。

| 接口 | 说明 |
|---|---|
| `Poller *PollerCreate(size_t max_items)` | 创建独立监听池 |
| `void PollerDestroy(Poller *poller)` | 销毁监听池；回调内调用会延迟释放 |
| `int PollerResize(Poller *poller, size_t max_items)` | 调整最大注册项数，保留已有注册和 id |
| `int PollerAdd(Poller *poller, int fd, PollerMode mode, PollerCallback callback, void *context)` | 注册 fd、模式和每 fd 回调 |
| `int PollerMod(Poller *poller, int fd, PollerMode mode)` | 修改 fd 的读写兴趣 |
| `int PollerDel(Poller *poller, int fd)` | 注销 fd，不关闭 fd、不释放 context |
| `int PollerRun(Poller *poller, int timeout_ms)` | 等待并分发就绪事件，返回就绪项数 |

### 返回码

统一采用 `0` 成功、`-1` 失败并设置 `errno` 的风格：

| 函数 | 返回 | 常见 `errno` |
|---|---|---|
| `PollerCreate` | `NULL` | `EINVAL` / `ENOMEM` |
| `PollerResize` | `0` / `-1` | `EINVAL` / `EBUSY` / `ECANCELED` / `ENOMEM` |
| `PollerAdd` | `0` / `-1` | `EINVAL` / `EEXIST` / `ENOSPC` / `EOVERFLOW` / `ECANCELED` |
| `PollerMod` | `0` / `-1` | `EINVAL` / `ENOENT` / `ECANCELED` |
| `PollerDel` | `0` / `-1` | `EINVAL` / `ENOENT` / `ECANCELED` |
| `PollerRun` | `>=0` 就绪项数 / `-1` | `EINVAL` / `EBUSY` / `ECANCELED` / `poll(2)` 的错误 |

`PollerRun` 返回的是本轮 `poll(2)` 报告的就绪项数，不等于回调次数；被前面回调删除的项会被跳过。

## io API 概览

完整说明见 [`docs/io.md`](docs/io.md) 与头文件 [`include/rio.h`](include/rio.h)。

| 接口 | 说明 |
|---|---|
| `int IoSetNonBlocking(int fd, bool enable)` | 设置或清除 `O_NONBLOCK` |
| `ssize_t IoRead(int fd, void *buf, size_t len)` | 单次 `read(2)`,EINTR 自动重试 |
| `ssize_t IoWrite(int fd, const void *buf, size_t len)` | 单次 `write(2)`,EINTR 自动重试 |

`IoRead` / `IoWrite` 成功返回字节数,失败返回 `-1` 并保留 `errno`;`errno` 为 `EAGAIN` / `EWOULDBLOCK` 表示非阻塞 fd 暂时不可读/可写。封装不自动设置 `O_NONBLOCK`,也不保证读满或写完。

## serial API 概览

完整说明见 [`docs/serial.md`](docs/serial.md) 与头文件 [`include/rserial.h`](include/rserial.h)。

| 接口 | 说明 |
|---|---|
| `int SerialConfigInit(SerialConfig *config, int baud)` | 填充默认配置 |
| `int SerialOpen(const char *path, const SerialConfig *config)` | 打开并配置串口 |
| `int SerialConfigure(int fd, const SerialConfig *config)` | 运行时重新配置 |
| `int SerialFlush(int fd, bool input, bool output)` | 刷新输入/输出队列 |

`SerialConfig` 支持数据位、校验位、停止位、流控和阻塞/非阻塞模式。默认配置为 8N1、无流控、非阻塞。支持的整数波特率包括 9600、19200、38400、57600、115200、230400、460800、921600 等；不支持的速率返回 `EINVAL`。返回的 fd 可直接配合 `IoRead` / `IoWrite` 与监听池使用。

## 新增工具约定

新增一个工具时,按以下模板接入:

| 项目 | 约定 |
|---|---|
| 公开头文件 | 简单工具:`include/r<tool>.h`(如 `rarray.h`);体量大时:`include/<tool>/` 多文件 |
| 头文件守卫 | `RKIT_<TOOL>_H_` |
| extern "C" | 公开头文件统一加守卫 |
| 符号前缀 | 语义前缀,如 `Array_` / `Queue_` / `Map_` / `Log_` / `Pool_` |
| 实现 | `src/<tool>.c` |
| 测试 | `tests/test_<tool>.c` + CTest 目标 `test_<tool>` |
| 文档 | `docs/<tool>.md`,并在上方[模块](#模块)表登记 |
| 构建 | 显式加入 `rkit` 目标源列表 |

## 代码规范

格式化(需安装 clang-format):

```bash
clang-format -i include/*.h src/*.c tests/*.c
```

静态检查(需安装 clang-tidy;本项目不把 clang-tidy 集成进构建,按需手动运行):

```bash
clang-tidy -p build src/mypoll.c src/io.c src/serial.c tests/test_poll.c tests/test_io.c tests/test_serial.c
```

### 命名约定速查(Google 风格)

| 元素 | 风格 | 示例 |
|---|---|---|
| 类型 / 结构体 / typedef | `CamelCase` | `Poller` |
| 函数 | `CamelCase` | `PollerCreate` |
| 变量 / 参数 / 成员 | `snake_case` | `context`, `count` |
| 宏 | `UPPER_CASE` | `RKIT_MYPOLL_H_`, `RKIT_ARRAY_H_` |
| 文件 | `lower_snake_case` | `mypoll.h`, `rarray.h` |

具体规则以 [`.clang-tidy`](.clang-tidy) 与 [`.clang-format`](.clang-format) 为准。

## 设计约束

- **独立句柄**：每个 `PollerCreate` 返回独立监听池，同一进程可以有多个互不影响的事件循环。
- **非线程安全**：同一个 `Poller` 不应被多个线程同时使用；不同句柄之间互不共享状态。
- **fd 所有权**：库只维护监听关系，不负责打开或关闭 fd。关闭 fd 前必须先 `PollerDel`。
- **context 所有权**：库只保存 `context` 指针，不复制、不释放。释放 context 前必须先 `PollerDel`。
- **水平触发**：`POLLIN` / `POLLOUT` 都是水平触发。写兴趣按需开启，缓冲冲完后及时 `PollerMod` 回只读。
- **不缓冲**：库不替调用方读写数据，也不维护收发缓冲。
- **错误事件**：`POLLERR` / `POLLHUP` 交给回调处理；`POLLNVAL` 在回调后自动移除。
- **空池**：`PollerRun(poller, -1)` 在没有任何注册项时立即返回 `0`，调用方应避免无条件循环造成忙等。

## 编辑器支持(clangd)

本仓库自带 `.clangd`,让 clangd 到 `build/` 读取 `compile_commands.json`,以正确解析 `include/` 与 `src/` 的头文件路径。先生成编译数据库即可:

```bash
cmake -B build -S .
```

## 许可证

[MIT](LICENSE)
