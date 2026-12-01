# mypoll 模块 API 参考

`rkit` 工具箱中的就绪通知模块：基于 `poll(2)` 的轻量级就绪通知池（C17，无第三方依赖）。

## 概述

`mypoll` 只负责回答“哪些 fd 现在可读、可写或出错”，不替调用方执行 `read(2)` / `write(2)`，也不维护收发缓冲。

- 每个 fd 注册一次，绑定自己的回调和 context。
- 用 `PollerAdd` / `PollerMod` / `PollerDel` 管理注册。
- 用 `PollerRun` 等待并分发就绪事件。
- 用 `PollerResize` 调整最大注册项数。
- 用 `PollerDestroy` 释放整个监听池。

同一进程可以有多个互相独立的 `Poller` 句柄；同一个句柄不是线程安全的。

## 头文件与包含

```c
#include "mypoll.h"
```

公开头文件带 `#ifndef` 防护符与 `extern "C"` 守卫，可直接被 C 与 C++ 调用。

## 错误码约定

除 `PollerCreate` 返回指针、`PollerDestroy` 返回 `void` 外，其余接口统一：

- 成功返回 `0`（`PollerRun` 返回就绪项数）；
- 失败返回 `-1`，并设置 `errno`。

| 函数 | 失败时常见 `errno` |
|---|---|
| `PollerCreate` | `EINVAL`（容量为 0）、`ENOMEM` |
| `PollerResize` | `EINVAL`、`EBUSY`、`ECANCELED`、`ENOMEM` |
| `PollerAdd` | `EINVAL`、`EEXIST`、`ENOSPC`、`EOVERFLOW`、`ECANCELED` |
| `PollerMod` | `EINVAL`、`ENOENT`、`ECANCELED` |
| `PollerDel` | `EINVAL`、`ENOENT`、`ECANCELED` |
| `PollerRun` | `EINVAL`、`EBUSY`、`ECANCELED`、`poll(2)` 的错误 |

`ECANCELED` 只会在回调内已经调用过 `PollerDestroy` 后出现。

## 数据结构

### PollerMode

```c
typedef enum {
    kPollerRead = 1,
    kPollerWrite = 2,
    kPollerReadWrite = 3,
} PollerMode;
```

一个 fd 只能注册一次；需要同时监听读写时使用 `kPollerReadWrite`，不要重复调用 `PollerAdd`。

### PollerEvent

```c
typedef struct {
    int fd;
    bool readable;
    bool writable;
    bool error;
    bool hangup;
    bool invalid;
} PollerEvent;
```

| 字段 | 对应 `poll(2)` | 说明 |
|---|---|---|
| `fd` | — | 触发事件的 fd |
| `readable` | `POLLIN` | 可读 |
| `writable` | `POLLOUT` | 可写 |
| `error` | `POLLERR` | fd 出错 |
| `hangup` | `POLLHUP` | 对端挂断，可能仍有数据可读 |
| `invalid` | `POLLNVAL` | fd 已失效，回调后库自动移除该项 |

`error` / `hangup` 可以和 `readable` / `writable` 同时为 `true`。例如 `POLLIN | POLLHUP` 时应先读走剩余数据，再决定关闭。

### PollerCallback

```c
typedef void (*PollerCallback)(Poller *poller, PollerEvent event,
                               void *context);
```

`context` 是注册该 fd 时传入的每 fd 上下文，库只保存指针，不复制、不释放。

## API 参考

### PollerCreate

```c
Poller *PollerCreate(size_t max_items);
```

创建独立监听池。

- `max_items`：最大注册项数，一个 fd 占一项，必须大于 0。
- 成功返回句柄；失败返回 `NULL`，并设置 `errno`：
  - `EINVAL`：`max_items == 0`；
  - `ENOMEM`：内存不足。
- 不同句柄互相独立，可用于同一进程内的多个事件循环。

### PollerDestroy

```c
void PollerDestroy(Poller *poller);
```

销毁监听池并释放资源。

- 传 `NULL` 安全。
- 不关闭任何已注册的 fd，也不释放任何 context。
- 在回调内调用时，实际释放延迟到本轮 `PollerRun` 返回前完成；之后不得再使用该句柄。

### PollerResize

```c
int PollerResize(Poller *poller, size_t max_items);
```

调整监听池的最大注册项数，保留已有注册、回调和 context。

- `max_items` 必须大于 0，且不能小于当前注册数。
- 与当前容量相同时直接返回 `0`。
- 失败返回 `-1`：
  - `EINVAL`：参数非法或小于当前注册数；
  - `EBUSY`：在回调内调用；
  - `ECANCELED`：回调内已经调用过 `PollerDestroy`；
  - `ENOMEM`：内存不足，旧池保持原样。
- 不重新分配内部 id；需要全新的 id 空间请 `PollerDestroy` 后重新 `PollerCreate`。

### PollerAdd

```c
int PollerAdd(Poller *poller, int fd, PollerMode mode,
              PollerCallback callback, void *context);
```

注册一个 fd 及其回调。

- `fd` 必须为非负，且在当前池中未注册。
- `callback` 不能为 `NULL`；`context` 可以为 `NULL`。
- 失败返回 `-1`：
  - `EINVAL`：参数非法；
  - `EEXIST`：fd 已注册；
  - `ENOSPC`：达到 `max_items`；
  - `EOVERFLOW`：内部 64 位 id 空间耗尽（实际不可达）；
  - `ECANCELED`：回调内已经调用过 `PollerDestroy`。
- 可在回调内调用；新项从下一轮 `PollerRun` 开始参与分发。

### PollerMod

```c
int PollerMod(Poller *poller, int fd, PollerMode mode);
```

修改已注册 fd 的读写兴趣。

- 只修改 `events`，保留回调、context 和内部 id。
- 可在回调内调用，新模式从下一轮 `PollerRun` 生效。
- 不会清除本轮已经就绪的状态。
- 失败返回 `-1`：
  - `EINVAL`：参数非法；
  - `ENOENT`：fd 未注册；
  - `ECANCELED`：回调内已经调用过 `PollerDestroy`。

### PollerDel

```c
int PollerDel(Poller *poller, int fd);
```

注销一个 fd。

- 只解除监听关系，不关闭 fd，也不释放 context。
- 可在回调内调用；已在本轮快照中但被删除的项不会再收到回调。
- 删除采用末尾元素填补，不保证剩余注册的顺序。
- 失败返回 `-1`：
  - `EINVAL`：参数非法；
  - `ENOENT`：fd 未注册；
  - `ECANCELED`：回调内已经调用过 `PollerDestroy`。

### PollerRun

```c
int PollerRun(Poller *poller, int timeout_ms);
```

等待并分发就绪事件。

- `timeout_ms`：
  - `-1`：无限等待；
  - `0`：立即返回；
  - `>0`：最多等待指定毫秒；
  - `< -1`：返回 `EINVAL`。
- 返回值：
  - `>=0`：本轮 `poll(2)` 报告的就绪项数，`0` 表示超时；
  - `-1`：失败，`errno` 为 `EINVAL`、`EBUSY`、`ECANCELED` 或 `poll(2)` 的错误。
- 返回值是就绪项数，不等于回调次数：前面的回调可能删除后面的就绪项，被删除的项会被跳过。
- `poll(2)` 被信号打断（`EINTR`）时内部自动重试；重试使用原 `timeout_ms`，实际等待时间可能因此超过指定值。
- 回调内嵌套调用 `PollerRun` 通常返回 `EBUSY`；如果回调内已经调用过 `PollerDestroy`，返回 `ECANCELED`。
- 回调内调用 `PollerDestroy` 会立即停止本轮剩余分发，并在 `PollerRun` 返回前释放句柄。
- `POLLERR` / `POLLHUP` 会正常回调，库不自动移除；`POLLNVAL` 在回调后由库自动移除。
- 空池且 `timeout_ms < 0` 时立即返回 `0`；调用方应避免在无注册项时无条件循环调用，否则会忙等。

## 使用示例

从标准输入读取并回显：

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

编译（假设已构建静态库 `librkit.a`）：

```bash
cc -Iinclude example.c -Lbuild -lrkit -o example
```

## 回调安全与事件分发

`PollerRun` 在 `poll(2)` 返回后先按内部 id 记录本轮就绪项，再逐个回调。因此：

- 回调内 `PollerAdd` / `PollerMod` / `PollerDel` 都是安全的；
- 删除另一个已就绪项后，该项不会再收到回调，可以安全释放它的 context；
- 删除当前项并释放 context 后，回调返回时库不会再访问该 context；
- 删除后重新 `PollerAdd` 同一个 fd 会得到新 id，旧快照不会命中；
- 回调内 `PollerAdd` 的新项本轮不参与分发，下一轮才开始。

## 注意事项

- **一个 fd 只能注册一次**：需要同时读写用 `kPollerReadWrite`；改模式用 `PollerMod`；换回调或 context 用 `PollerDel` + `PollerAdd`。
- **context 生命周期**：库不复制、不释放 context。释放 context 或关闭 fd 之前必须先 `PollerDel`，否则后续分发可能访问已释放的对象。
- **fd 所有权**：库只维护监听关系，不负责打开或关闭 fd。
- **水平触发**：`POLLIN` / `POLLOUT` 都是水平触发。读不干净会继续回调；写兴趣一直保留会在可写时每轮回调。写缓冲冲完后应及时 `PollerMod(..., kPollerRead)`。
- **错误事件**：`POLLERR` / `POLLHUP` 不自动移除，由调用方决定是否 `PollerDel` + `close`；`POLLNVAL` 会自动移除。
- **空池忙等**：空池 + `timeout_ms < 0` 立即返回 `0`，调用方应自行退出循环或休眠。
- **id 空间**：内部 id 为 `uint64_t`，从 1 开始且不复用；实际运行中几乎不会耗尽。耗尽时 `PollerAdd` 返回 `EOVERFLOW`。
- **不支持的事件**：注册兴趣只支持读、写、读写；`POLLPRI` / `POLLRDHUP` 不在公开 API 中。
- **线程安全**：同一个 `Poller` 句柄不能被多个线程同时使用；不同句柄之间互不影响。
