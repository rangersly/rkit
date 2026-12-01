#ifndef RKIT_MYPOLL_H_
#define RKIT_MYPOLL_H_

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file mypoll.h
 * @brief 基于 poll(2) 的轻量级就绪通知池。
 *
 * mypoll 只负责通知“哪些 fd 现在可读、可写或出错”，不替调用方执行
 * read(2) / write(2)，也不维护读写缓冲。每个 fd 注册时绑定自己的回调
 * 与上下文，事件触发时按 fd 分发。
 *
 * @warning 同一个 Poller 句柄不是线程安全的；不同句柄之间互不影响。
 */

/** 不透明监听池句柄。 */
typedef struct Poller Poller;

/**
 * @brief 注册模式。
 *
 * 一个 fd 只能注册一次；需要同时监听读写时使用 kPollerReadWrite，
 * 不要重复调用 PollerAdd。
 */
typedef enum {
    kPollerRead = 1,       /**< 只监听可读事件。 */
    kPollerWrite = 2,      /**< 只监听可写事件。 */
    kPollerReadWrite = 3,  /**< 同时监听可读与可写事件。 */
} PollerMode;

/**
 * @brief 本轮就绪结果。
 *
 * 对应 poll(2) 的 revents：可读与可写可能同时为 true，错误标志也可能
 * 与普通事件同时出现。
 */
typedef struct {
    int fd;         /**< 触发事件的 fd。 */
    bool readable;  /**< POLLIN：可读。 */
    bool writable;  /**< POLLOUT：可写。 */
    bool error;     /**< POLLERR：fd 出错。 */
    bool hangup;    /**< POLLHUP：对端挂断，可能仍有数据可读，应先读再关。 */
    bool invalid;   /**< POLLNVAL：fd 已失效，回调后库自动移除该项。 */
} PollerEvent;

/**
 * @brief 每 fd 事件回调。
 *
 * @param[in] poller  所属监听池。
 * @param[in] event   本轮就绪结果。
 * @param[in] context 注册该 fd 时传入的上下文，原样回传，可为 NULL。
 *
 * @note 回调内可调用 PollerAdd / PollerMod / PollerDel；已在本轮快照中
 *       但随后被删除的项不会再收到回调。
 * @note 回调内不要嵌套调用 PollerRun：未调用 PollerDestroy 时返回
 *       EBUSY，调用过 PollerDestroy 后返回 ECANCELED。
 * @note 回调内调用 PollerDestroy 会延迟到本轮 PollerRun 结束后释放。
 */
typedef void (*PollerCallback)(Poller *poller, PollerEvent event,
                               void *context);

/**
 * @brief 创建监听池。
 *
 * @param[in] max_items 最大注册项数，一个 fd 占一项，必须大于 0。
 *
 * @return 成功返回句柄；失败返回 NULL 并设置 errno：
 *         - EINVAL：max_items 为 0；
 *         - ENOMEM：内存不足。
 *
 * @note 不同句柄互相独立，可用于同一进程内的多个事件循环。
 */
Poller *PollerCreate(size_t max_items);

/**
 * @brief 销毁监听池并释放其资源。
 *
 * @param[in] poller 监听池，可为 NULL。
 *
 * @warning 仅释放监听池自身资源，不会关闭任何已注册的 fd，也不会释放
 *          任何 context。
 * @note 在回调内调用时，实际释放延迟到本轮 PollerRun 返回前完成；
 *       之后不得再使用该句柄。
 * @note 销毁后可用 PollerCreate 创建新的独立句柄。
 */
void PollerDestroy(Poller *poller);

/**
 * @brief 调整监听池的最大注册项数。
 *
 * @param[in] poller    监听池。
 * @param[in] max_items 新的最大注册项数，必须大于 0，且不小于当前注册数。
 *
 * @return 成功返回 0；失败返回 -1 并设置 errno：
 *         - EINVAL：poller 为 NULL、max_items 为 0，
 *                   或 max_items 小于当前已注册数量；
 *         - EBUSY：在回调内调用；
 *         - ECANCELED：回调内已经调用过 PollerDestroy；
 *         - ENOMEM：内存不足。
 *
 * @note 已注册 fd 的回调、context 和内部 id 全部保留，只调整容量。
 * @note max_items 与当前容量相同时直接返回 0。
 * @note 不会重新分配 id；需要全新的 id 空间请 PollerDestroy 后重新
 *       PollerCreate。
 */
int PollerResize(Poller *poller, size_t max_items);

/**
 * @brief 注册一个 fd 及其回调。
 *
 * @param[in] poller   监听池。
 * @param[in] fd       待监听的 fd。
 * @param[in] mode     读、写或读写。
 * @param[in] callback 事件回调，不可为 NULL。
 * @param[in] context  每 fd 上下文；库只保存指针，不复制、不释放。
 *
 * @return 成功返回 0；失败返回 -1 并设置 errno：
 *         - EINVAL：poller 为 NULL、fd 为负、mode 非法或 callback 为 NULL；
 *         - EEXIST：该 fd 已注册；
 *         - ENOSPC：注册项已达 max_items；
 *         - EOVERFLOW：内部 64 位 id 空间耗尽（实际不可达）；
 *         - ECANCELED：回调内已经调用过 PollerDestroy。
 *
 * @note context 的生命周期必须覆盖到 PollerDel 之后。
 * @note 同一个 fd 只能注册一次；要修改模式请用 PollerMod。
 * @note 可在回调内调用（除非已经 PollerDestroy）；新项从下一轮
 *       PollerRun 开始参与分发。
 */
int PollerAdd(Poller *poller, int fd, PollerMode mode, PollerCallback callback,
              void *context);

/**
 * @brief 修改已注册 fd 的读写模式。
 *
 * @param[in] poller 监听池。
 * @param[in] fd     已注册的 fd。
 * @param[in] mode   新的读写模式。
 *
 * @return 成功返回 0；失败返回 -1 并设置 errno：
 *         - EINVAL：poller 为 NULL、fd 为负或 mode 非法；
 *         - ECANCELED：回调内已经调用过 PollerDestroy；
 *         - ENOENT：fd 未注册。
 *
 * @note 不会修改注册时绑定的回调和 context，也不改变内部 id。
 * @note 可在回调内调用，新的读写模式从下一轮 PollerRun 生效。
 * @note 不会清除本轮已经就绪的状态。
 */
int PollerMod(Poller *poller, int fd, PollerMode mode);

/**
 * @brief 注销一个 fd。
 *
 * @param[in] poller 监听池。
 * @param[in] fd     要注销的 fd。
 *
 * @return 成功返回 0；失败返回 -1 并设置 errno：
 *         - EINVAL：poller 为 NULL 或 fd 为负；
 *         - ECANCELED：回调内已经调用过 PollerDestroy；
 *         - ENOENT：fd 未注册。
 *
 * @note 只解除监听关系，不关闭 fd，也不释放 context；context 由调用方负责。
 * @note 可在回调内调用；已在本轮快照中但被删除的项不会再收到回调。
 * @note 删除采用末尾元素填补，不保证剩余注册的顺序。
 */
int PollerDel(Poller *poller, int fd);

/**
 * @brief 等待并分发就绪事件。
 *
 * @param[in] poller     监听池。
 * @param[in] timeout_ms 等待超时（毫秒）：-1 表示无限等待，
 *                       0 表示立即返回，大于 0 表示最多等待指定毫秒。
 *
 * @return 大于等于 0 表示本轮 poll(2) 报告的就绪项数（0 表示超时）；
 *         失败返回 -1 并设置 errno：
 *         - EINVAL：poller 为 NULL 或 timeout_ms 小于 -1；
 *         - ECANCELED：回调内已经调用过 PollerDestroy；
 *         - EBUSY：在回调内嵌套调用 PollerRun；
 *         - 其它：poll(2) 的错误，errno 保留原值。
 *
 * @note 返回值是就绪项数，不等同于回调次数：前面的回调可能删除后面
 *       的就绪项，被删除的项会被跳过。
 * @note 空池且 timeout_ms 小于 0 时立即返回 0。调用方应避免在无注册项
 *       时无条件循环调用，否则会忙等。
 * @note poll(2) 被信号打断（EINTR）时内部自动重试；重试使用原
 *       timeout_ms，实际等待时间可能因此超过指定值。
 * @note error / hangup 事件会正常回调，库不自动移除，由调用方决定
 *       是否 PollerDel 并 close；invalid 事件在回调后由库自动移除。
 * @note hangup 可能与 readable 同时为 true；应先读走剩余数据，再关闭。
 * @note 本轮就绪项在分发前已按 id 快照，回调内增删其它 fd 不会破坏
 *       遍历；已被删除的项不会再收到回调。
 * @warning 释放 context 或 close(fd) 之前必须先 PollerDel，否则后续
 *          分发可能访问已释放的 context。
 * @note POLLIN / POLLOUT 都是水平触发：写兴趣应按需开启，缓冲冲完后
 *       及时 PollerMod 回只读，避免 POLLOUT 每轮空转。
 */
int PollerRun(Poller *poller, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif  // RKIT_MYPOLL_H_
