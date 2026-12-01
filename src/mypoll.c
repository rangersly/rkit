#include "mypoll.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief 监听池的内部结构。
 *
 * fds、callbacks、contexts、ids 四个数组严格同下标，共同描述一条注册：
 *
 *   fds[i]        -> 传给 poll(2) 的 fd / events / revents
 *   callbacks[i]  -> 该 fd 的事件回调
 *   contexts[i]   -> 该 fd 的用户上下文
 *   ids[i]        -> 该注册的内部唯一 id
 *
 * ready_ids 是每轮 poll(2) 返回后的就绪快照，只记录 id，不复制 fd 和
 * revents。分发时按 id 重新定位当前项，因此回调内增删注册不会破坏遍历。
 *
 * running 用于阻止回调内嵌套调用 PollerRun；destroy_pending 用于把
 * 回调内的 PollerDestroy 延迟到本轮分发结束，避免 PollerRun 的栈帧
 * 访问已经释放的句柄。
 */
struct Poller {
    struct pollfd *fds;
    PollerCallback *callbacks;
    void **contexts;
    uint64_t *ids;

    size_t capacity;
    size_t count;
    uint64_t next_id;

    uint64_t *ready_ids;

    int running;
    int destroy_pending;
};

/**
 * @brief 释放监听池持有的全部数组以及句柄本身。
 *
 * @param[in] poller 待释放的监听池，可为 NULL。
 *
 * @note 该函数只释放内存，不关闭任何已注册的 fd，也不调用用户回调。
 * @note 仅由 PollerCreate 的失败路径和 PollerDestroy 调用；其他位置
 *       不应直接调用，避免误释放仍在使用的句柄。
 */
static void PollerFree(Poller *poller) {
    if (poller == NULL) {
        return;
    }

    free(poller->fds);
    free(poller->callbacks);
    free(poller->contexts);
    free(poller->ids);
    free(poller->ready_ids);
    free(poller);
}

/**
 * @brief 按 fd 查找当前注册项的下标。
 *
 * @param[in] poller 监听池。
 * @param[in] fd     要查找的 fd。
 *
 * @return 找到返回下标；找不到返回 SIZE_MAX。
 *
 * @note 一个 fd 最多注册一次，所以这里只需要找第一个匹配项。
 * @note 线性扫描，O(n)。max_items 较大时可以后续换成哈希表。
 */
static size_t FindIndexByFd(const Poller *poller, int fd) {
    for (size_t i = 0; i < poller->count; ++i) {
        if (poller->fds[i].fd == fd) {
            return i;
        }
    }
    return SIZE_MAX;
}

/**
 * @brief 按内部注册 id 查找当前下标。
 *
 * @param[in] poller 监听池。
 * @param[in] id     注册时分配的内部 id。
 *
 * @return 找到返回下标；找不到（该项已被删除）返回 SIZE_MAX。
 *
 * @note 分发快照只保存 id；回调内可能删除其它项，RemoveAt 会把末尾
 *       元素搬到空位，旧下标会失效。因此每次分发都必须按 id 重新定位。
 * @note 线性扫描，O(n)。和 FindIndexByFd 一样，规模大时可以换哈希表。
 */
static size_t FindIndexById(const Poller *poller, uint64_t id) {
    for (size_t i = 0; i < poller->count; ++i) {
        if (poller->ids[i] == id) {
            return i;
        }
    }
    return SIZE_MAX;
}

/**
 * @brief 判断注册模式是否合法。
 *
 * @param[in] mode 待检查的模式。
 *
 * @return 合法返回 true，否则返回 false。
 *
 * @note kPollerRead | kPollerWrite 的值正好等于 kPollerReadWrite，
 *       所以调用方写位或也能通过校验。
 */
static bool IsValidMode(PollerMode mode) {
    return mode == kPollerRead || mode == kPollerWrite ||
           mode == kPollerReadWrite;
}

/**
 * @brief 把公开的 PollerMode 转成 poll(2) 的事件位。
 *
 * @param[in] mode 合法的注册模式。
 *
 * @return POLLIN、POLLOUT 或 POLLIN | POLLOUT；非法模式返回 0。
 *
 * @note 调用方必须先通过 IsValidMode 校验，正常路径不会拿到 0。
 */
static short ModeToPoll(PollerMode mode) {
    switch (mode) {
        case kPollerRead:
            return POLLIN;
        case kPollerWrite:
            return POLLOUT;
        case kPollerReadWrite:
            return POLLIN | POLLOUT;
        default:
            return 0;
    }
}

/**
 * @brief 把 poll(2) 的 revents 转换成公开的 PollerEvent。
 *
 * @param[in] fd      触发事件的 fd。
 * @param[in] revents poll(2) 返回的事件位。
 *
 * @return 逐字段填好的 PollerEvent。
 *
 * @note poll(2) 的错误标志可以和普通事件同时出现，例如 POLLIN |
 *       POLLHUP。调用方应先处理 readable 数据，再根据 error/hangup
 *       决定是否 PollerDel 并 close。
 * @note invalid 表示 fd 已失效；库会在回调返回后自动移除该项。
 */
static PollerEvent MakeEvent(int fd, short revents) {
    return (PollerEvent){
        .fd = fd,
        .readable = (revents & POLLIN) != 0,
        .writable = (revents & POLLOUT) != 0,
        .error = (revents & POLLERR) != 0,
        .hangup = (revents & POLLHUP) != 0,
        .invalid = (revents & POLLNVAL) != 0,
    };
}

/**
 * @brief 删除指定下标的注册项。
 *
 * @param[in,out] poller 监听池。
 * @param[in]     index  要删除的下标，必须小于 poller->count。
 *
 * @note 采用“末尾元素填补”的方式：把最后一项搬到 index，再清空尾槽。
 *       删除是 O(1)，但剩余注册的顺序会改变。
 * @note fds / callbacks / contexts / ids 必须一起搬移，保证四个数组
 *       仍然严格同下标。
 * @note 只解除监听关系，不关闭 fd，也不释放 context。
 * @note 被搬移项的 revents 会跟着 struct pollfd 一起搬走；本轮就绪
 *       快照只存 id，按 id 重新定位时仍然能拿到正确的 revents。
 */
static void RemoveAt(Poller *poller, size_t index) {
    // 调用方（PollerDel 或 PollerRun 的 invalid 清理）已经保证 index
    // 是有效下标，因此这里可以直接取最后一项。
    size_t last = poller->count - 1;

    if (index != last) {
        // 四个数组同下标，必须成组搬移，不能只搬 fds。
        poller->fds[index] = poller->fds[last];
        poller->callbacks[index] = poller->callbacks[last];
        poller->contexts[index] = poller->contexts[last];
        poller->ids[index] = poller->ids[last];
    }

    // 清空尾槽，避免残留 fd、回调、上下文或 id 被后续误用。
    // fd 设成 0 即可；poll(2) 只看前 count 项，不会访问这个槽位。
    poller->fds[last] = (struct pollfd){0};
    poller->callbacks[last] = NULL;
    poller->contexts[last] = NULL;
    poller->ids[last] = 0;

    poller->count = last;
}

Poller *PollerCreate(size_t max_items) {
    // 容量为 0 没有任何意义，直接按非法参数处理。
    if (max_items == 0) {
        errno = EINVAL;
        return NULL;
    }

    // calloc 会把 running、destroy_pending、count 等字段清零。
    Poller *poller = calloc(1, sizeof(*poller));
    if (poller == NULL) {
        // calloc 失败时已设置 errno（通常是 ENOMEM），原样返回。
        return NULL;
    }

    // 四个主数组和就绪快照分开分配：结构简单，失败路径也容易处理。
    // 这些数组都按最大容量一次性分配，PollerRun 内不再动态申请内存。
    poller->fds = calloc(max_items, sizeof(*poller->fds));
    poller->callbacks = calloc(max_items, sizeof(*poller->callbacks));
    poller->contexts = calloc(max_items, sizeof(*poller->contexts));
    poller->ids = calloc(max_items, sizeof(*poller->ids));
    poller->ready_ids = calloc(max_items, sizeof(*poller->ready_ids));

    if (poller->fds == NULL || poller->callbacks == NULL ||
        poller->contexts == NULL || poller->ids == NULL ||
        poller->ready_ids == NULL) {
        // free 可能覆盖 errno，先保存 calloc 留下的真实原因（通常是
        // ENOMEM），清理完再恢复，方便调用方打印准确错误。
        int saved_errno = errno;
        PollerFree(poller);
        errno = saved_errno;
        return NULL;
    }

    poller->capacity = max_items;
    poller->count = 0;

    // id 从 1 开始，0 永远保留为无效 id，方便调试时区分“没有注册”。
    poller->next_id = 1;

    poller->running = 0;
    poller->destroy_pending = 0;

    return poller;
}

void PollerDestroy(Poller *poller) {
    // 允许传 NULL，方便调用方在错误路径上直接销毁。
    if (poller == NULL) {
        return;
    }

    // 如果当前正在 PollerRun 的分发过程中（即从回调里调用），不能立刻
    // free：PollerRun 返回前还要读取句柄状态、决定是否继续分发。
    // 这里只打标记，由 PollerRun 在退出前统一释放。
    if (poller->running) {
        poller->destroy_pending = 1;
        return;
    }

    PollerFree(poller);
}

int PollerResize(Poller *poller, size_t max_items) {
    // 句柄为空或目标容量为 0 都属于非法参数。
    if (poller == NULL || max_items == 0) {
        errno = EINVAL;
        return -1;
    }

    // 回调内已经调用过 PollerDestroy，句柄正在等待本轮结束后释放，
    // 此时不应再对它做任何修改。这个判断要放在 running 之前，否则
    // 永远会被 EBUSY 抢先，调用方拿不到更准确的 ECANCELED。
    if (poller->destroy_pending) {
        errno = ECANCELED;
        return -1;
    }

    // 回调内不能调整容量：PollerRun 正在使用 fds / ready_ids，
    // 替换数组会让当前分发访问到已释放的内存。
    if (poller->running) {
        errno = EBUSY;
        return -1;
    }

    // 容量没变化，直接成功，避免无意义的分配和复制。
    if (max_items == poller->capacity) {
        return 0;
    }

    // 不能缩到比现有注册还小，否则会丢掉已经注册的 fd。
    if (max_items < poller->count) {
        errno = EINVAL;
        return -1;
    }

    // 用 PollerCreate 造一个临时池，避免在这里重复分配和失败回滚逻辑。
    // 失败时旧池完全不受影响。
    Poller *fresh = PollerCreate(max_items);
    if (fresh == NULL) {
        return -1;  /* errno 由 PollerCreate 设置 */
    }

    // 只复制前 count 项。四个主数组严格同下标，必须一起复制，
    // 保证 fds / callbacks / contexts / ids 的对应关系不变。
    if (poller->count > 0) {
        memcpy(fresh->fds, poller->fds, poller->count * sizeof(*fresh->fds));
        memcpy(fresh->callbacks, poller->callbacks,
               poller->count * sizeof(*fresh->callbacks));
        memcpy(fresh->contexts, poller->contexts,
               poller->count * sizeof(*fresh->contexts));
        memcpy(fresh->ids, poller->ids, poller->count * sizeof(*fresh->ids));
    }

    // count 和 next_id 必须从旧池继承：
    // - count 决定哪些槽位有效；
    // - next_id 保证后续新注册不会和现有 id 冲突。
    fresh->count = poller->count;
    fresh->next_id = poller->next_id;

    // ready_ids 只是 PollerRun 期间的临时快照；这里已经禁止 running，
    // 没有在途快照，使用 fresh 里 calloc 出来的新数组即可。

    // 交换两个结构体的内容，让调用方持有的 poller 地址保持不变。
    // 交换后 fresh 持有旧数组和旧字段，交给 PollerFree 统一释放。
    Poller old = *poller;
    *poller = *fresh;
    *fresh = old;
    PollerFree(fresh);

    return 0;
}

int PollerAdd(Poller *poller, int fd, PollerMode mode, PollerCallback callback,
              void *context) {
    // 句柄为空时无法判断任何状态，直接按非法参数处理。
    if (poller == NULL) {
        errno = EINVAL;
        return -1;
    }

    // 回调内已经调用过 PollerDestroy，句柄正在等待本轮结束后释放，
    // 不允许再注册新项。
    if (poller->destroy_pending) {
        errno = ECANCELED;
        return -1;
    }

    // 负数 fd 对 poll(2) 没有意义（-1 表示忽略该 pollfd），
    // 这里提前拒绝，避免调用方误以为注册成功。
    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }

    if (!IsValidMode(mode)) {
        errno = EINVAL;
        return -1;
    }

    // 没有回调就无法分发事件，必须在注册阶段拦住。
    if (callback == NULL) {
        errno = EINVAL;
        return -1;
    }

    // 一个 fd 只允许一条注册。需要改模式用 PollerMod；
    // 需要换回调或 context 就先 PollerDel 再 PollerAdd。
    if (FindIndexByFd(poller, fd) != SIZE_MAX) {
        errno = EEXIST;
        return -1;
    }

    // 容量在 PollerCreate 或 PollerResize 时确定，满了就明确失败，
    // 由调用方决定是否先扩容。
    if (poller->count >= poller->capacity) {
        errno = ENOSPC;
        return -1;
    }

    // next_id 从 1 开始，0 保留为无效 id。分配完 UINT64_MAX 后
    // next_id 会回绕到 0；此时不再发放新 id，避免和仍在池中的
    // 老注册撞号。实际运行中不可能到达这个分支。
    if (poller->next_id == 0) {
        errno = EOVERFLOW;
        return -1;
    }

    // 该函数允许在回调中调用（只要没有先 PollerDestroy）：新项追加
    // 到末尾，本轮 ready_ids 快照已经生成，不会影响当前分发；新项
    // 从下一轮 poll 开始参与。
    size_t slot = poller->count;

    poller->fds[slot] = (struct pollfd){
        .fd = fd,
        .events = ModeToPoll(mode),
        .revents = 0,
    };
    poller->callbacks[slot] = callback;
    poller->contexts[slot] = context;
    poller->ids[slot] = poller->next_id++;

    // 最后再更新 count：保证 count 增长时，该槽位的四个数组
    // 已经全部写完，不会出现“半初始化”的可见状态。
    poller->count = slot + 1;

    return 0;
}

int PollerMod(Poller *poller, int fd, PollerMode mode) {
    // 句柄为空时无法定位任何注册项。
    if (poller == NULL) {
        errno = EINVAL;
        return -1;
    }

    // 回调内已经调用过 PollerDestroy，句柄正在等待本轮结束后释放，
    // 不允许再修改任何状态。
    if (poller->destroy_pending) {
        errno = ECANCELED;
        return -1;
    }

    // 负数 fd 不可能是有效注册项，提前按非法参数拒绝。
    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }

    // 只允许读、写、读写三种模式。
    if (!IsValidMode(mode)) {
        errno = EINVAL;
        return -1;
    }

    size_t index = FindIndexByFd(poller, fd);
    if (index == SIZE_MAX) {
        errno = ENOENT;
        return -1;
    }

    // 只更新 events。callbacks / contexts / ids 全部保持不变，
    // 因此 Mod 不会影响已经绑定的回调和上下文。
    //
    // 这里绝对不能清 revents：本轮 ready_ids 快照已经生成，分发时
    // 会按 id 回到这里读取 revents。如果前面的回调 Mod 了一个尚未
    // 分发的就绪项并清掉 revents，轮到它时事件就会被吞掉。
    // revents 由下一轮 poll(2) 自然覆盖，不需要手动清零。
    poller->fds[index].events = ModeToPoll(mode);

    // 当前这一轮已经就绪的项仍按本轮 revents 分发；新的 events
    // 从下一次 PollerRun 的 poll(2) 开始生效。
    return 0;
}

int PollerDel(Poller *poller, int fd) {
    // 句柄为空时无法定位任何注册项。
    if (poller == NULL) {
        errno = EINVAL;
        return -1;
    }

    // 回调内已经调用过 PollerDestroy，句柄正在等待本轮结束后释放，
    // 不允许再修改任何状态。
    if (poller->destroy_pending) {
        errno = ECANCELED;
        return -1;
    }

    // 负数 fd 不可能是有效注册项，提前按非法参数拒绝。
    if (fd < 0) {
        errno = EINVAL;
        return -1;
    }

    size_t index = FindIndexByFd(poller, fd);
    if (index == SIZE_MAX) {
        errno = ENOENT;
        return -1;
    }

    // RemoveAt 只做三件事：
    // 1. 把末尾项搬到 index；
    // 2. 清空尾槽；
    // 3. count 减一。
    //
    // 它不关闭 fd，也不 free context。调用方可以在 Del 返回后自行
    // close(fd) 并释放 context。
    //
    // 回调内 Del 是安全的：
    // - Del 别的就绪项：它的 id 从 ids 中消失，本轮快照分发到它时
    //   FindIndexById 找不到，直接跳过；
    // - Del 当前项：当前回调已经在执行，返回后库不会再访问它的
    //   callback/context；
    // - Del 后重新 Add 同一个 fd：新项拿到新 id，旧快照不会命中。
    RemoveAt(poller, index);

    return 0;
}

int PollerRun(Poller *poller, int timeout_ms) {
    // 句柄为空时无法等待任何事件。
    if (poller == NULL) {
        errno = EINVAL;
        return -1;
    }

    // 只接受 -1（无限等待）或 >= 0 的毫秒数。其它负值直接报错，
    // 避免 -2 之类被 poll(2) 静默当作无限等待。
    if (timeout_ms < -1) {
        errno = EINVAL;
        return -1;
    }

    // 回调内已经调用过 PollerDestroy，句柄正在等待本轮结束后释放。
    // 放在 running 之前，和 Add/Mod/Del 的优先级保持一致。
    if (poller->destroy_pending) {
        errno = ECANCELED;
        return -1;
    }

    // 防止回调内嵌套 PollerRun 覆盖 ready_ids 快照。
    if (poller->running) {
        errno = EBUSY;
        return -1;
    }

    // 空池 + 无限等待会永远阻塞，而且 EINTR 会被重试，实际上无法
    // 被信号唤醒。这里直接返回 0；调用方应据此退出循环或休眠，
    // 避免在 for (;;) 里反复调用造成忙等。
    if (poller->count == 0 && timeout_ms < 0) {
        return 0;
    }

    // 从进入 poll 到分发结束都标记 running：后续回调里的嵌套 Run
    // 会拿到 EBUSY，PollerResize 也会被拒绝。
    poller->running = 1;

    int n;
    do {
        n = poll(poller->fds, (nfds_t)poller->count, timeout_ms);
    } while (n < 0 && errno == EINTR);

    if (n < 0) {
        // 真正的 poll 错误；保留 errno 给调用方。
        poller->running = 0;
        return -1;
    }

    if (n == 0) {
        // 超时，没有任何就绪项。
        poller->running = 0;
        return 0;
    }

    // 快照本轮就绪项的 id。只存 id，不复制 fd/revents：
    // - id 永不重用，能区分“删掉后重新 Add 同一个 fd”；
    // - 回调内 Del 会搬移数组，旧下标不可靠，id 是稳定标识。
    size_t nready = 0;
    for (size_t i = 0; i < poller->count; ++i) {
        if (poller->fds[i].revents != 0) {
            poller->ready_ids[nready++] = poller->ids[i];
        }
    }

    for (size_t i = 0; i < nready; ++i) {
        size_t index = FindIndexById(poller, poller->ready_ids[i]);
        if (index == SIZE_MAX) {
            // 该项已经在之前的回调里被删除，跳过。
            continue;
        }

        // 回调前把 fd 和 revents 取到局部变量。回调里可能 Del 别的
        // 项，RemoveAt 会把末尾元素搬到 index；回调返回后旧下标可能
        // 已经指向另一个 fd，不能再用它读 revents。
        int fd = poller->fds[index].fd;
        short revents = poller->fds[index].revents;

        PollerEvent event = MakeEvent(fd, revents);
        poller->callbacks[index](poller, event, poller->contexts[index]);

        // 回调内 Destroy 只设置 pending，不会立刻释放；这里立即停止
        // 分发剩余事件，等函数退出前统一释放。
        if (poller->destroy_pending) {
            break;
        }

        // POLLNVAL 表示 fd 已失效：回调仍然收到 invalid=true，方便
        // 清理 context；回调返回后按 id 重新定位并移除，避免下一轮
        // 继续空转。
        //
        // error/hangup 不自动移除：fd 上可能还有数据要读，由调用方
        // 决定是否 PollerDel + close。
        if ((revents & POLLNVAL) != 0) {
            size_t current = FindIndexById(poller, poller->ready_ids[i]);
            if (current != SIZE_MAX) {
                RemoveAt(poller, current);
            }
        }
    }

    poller->running = 0;

    if (poller->destroy_pending) {
        // 回调里调用过 PollerDestroy。此时可以安全释放：本轮分发已经
        // 结束，不会再访问 poller。n 是局部变量，不受影响。
        PollerFree(poller);
    }

    // 返回本轮 poll(2) 报告的就绪项数，而不是实际回调次数：
    // 前面的回调可能删掉后面的就绪项，导致回调次数小于该值。
    return n;
}
