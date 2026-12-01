#define _DEFAULT_SOURCE

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "mypoll.h"

static int failures = 0;

/**
 * @brief 记录一条测试结果。
 */
static void Check(int ok, const char *what) {
    if (ok) {
        printf("OK   %s\n", what);
    } else {
        printf("FAIL %s\n", what);
        failures++;
    }
}

static void MakePipe(int fds[2]) {
    if (pipe(fds) != 0) {
        perror("pipe");
        exit(1);
    }
}

static void MakeSocketPair(int fds[2]) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        perror("socketpair");
        exit(1);
    }
}

static void WriteByte(int fd) {
    char ch = 'x';
    if (write(fd, &ch, 1) != 1) {
        perror("write");
        exit(1);
    }
}

/* 测试里最多只写一个字节，读一次即可，避免阻塞 fd 上循环读到 EOF。 */
static void ReadOne(int fd) {
    char buf[16];
    (void)read(fd, buf, sizeof(buf));
}

/**
 * @brief 通用观察者：记录回调次数、fd 和各个事件标志。
 */
typedef struct {
    int fd;
    int calls;
    int readable;
    int writable;
    int error;
    int hangup;
    int invalid;
} Observed;

static void Observe(Poller *poller, PollerEvent event, void *context) {
    (void)poller;
    Observed *observed = context;
    observed->calls++;
    observed->fd = event.fd;
    observed->readable += event.readable ? 1 : 0;
    observed->writable += event.writable ? 1 : 0;
    observed->error += event.error ? 1 : 0;
    observed->hangup += event.hangup ? 1 : 0;
    observed->invalid += event.invalid ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* 生命周期与非法参数                                                  */
/* ------------------------------------------------------------------ */

static void TestLifecycle(void) {
    errno = 0;
    Check(PollerCreate(0) == NULL && errno == EINVAL,
          "Create(0) returns NULL with EINVAL");

    errno = 0;
    Check(PollerAdd(NULL, 0, kPollerRead, Observe, NULL) == -1 &&
              errno == EINVAL,
          "Add(NULL) returns EINVAL");

    errno = 0;
    Check(PollerMod(NULL, 0, kPollerRead) == -1 && errno == EINVAL,
          "Mod(NULL) returns EINVAL");

    errno = 0;
    Check(PollerDel(NULL, 0) == -1 && errno == EINVAL,
          "Del(NULL) returns EINVAL");

    errno = 0;
    Check(PollerRun(NULL, 0) == -1 && errno == EINVAL,
          "Run(NULL) returns EINVAL");

    PollerDestroy(NULL);
    Check(1, "Destroy(NULL) is safe");
}

/* ------------------------------------------------------------------ */
/* Resize                                                             */
/* ------------------------------------------------------------------ */

static int resize_ret;
static int resize_errno;

static void ResizeInCallback(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    resize_ret = PollerResize(poller, 8);
    resize_errno = errno;
}

static void TestResize(void) {
    int p[2];
    int q[2];
    int r[2];
    MakePipe(p);
    MakePipe(q);
    MakePipe(r);

    Poller *poller = PollerCreate(2);
    Check(poller != NULL, "Create(2) succeeds");

    Check(PollerResize(poller, 4) == 0, "Resize grow to 4");
    Check(PollerResize(poller, 4) == 0, "Resize same capacity is no-op");

    errno = 0;
    Check(PollerResize(poller, 0) == -1 && errno == EINVAL,
          "Resize(0) returns EINVAL");

    Check(PollerAdd(poller, p[0], kPollerRead, Observe, NULL) == 0,
          "Add after resize");
    Check(PollerAdd(poller, q[0], kPollerRead, Observe, NULL) == 0,
          "Add second after resize");

    errno = 0;
    Check(PollerResize(poller, 1) == -1 && errno == EINVAL,
          "Resize below count returns EINVAL");

    Check(PollerResize(poller, 3) == 0, "Resize to count + 1");
    Check(PollerAdd(poller, r[0], kPollerRead, Observe, NULL) == 0,
          "Add third after resize");

    errno = 0;
    Check(PollerResize(poller, 2) == -1 && errno == EINVAL,
          "Shrink below count still EINVAL");

    PollerDestroy(poller);

    /* 回调内 Resize 必须返回 EBUSY */
    int a[2];
    MakePipe(a);
    poller = PollerCreate(4);
    Check(poller != NULL, "Create poller for resize-in-callback");
    Check(PollerAdd(poller, a[0], kPollerRead, ResizeInCallback, NULL) == 0,
          "Add resize callback");
    WriteByte(a[1]);

    resize_ret = 0;
    resize_errno = 0;
    Check(PollerRun(poller, 0) == 1, "Run for resize-in-callback");
    Check(resize_ret == -1 && resize_errno == EBUSY,
          "Resize in callback returns EBUSY");

    ReadOne(a[0]);
    PollerDestroy(poller);

    close(a[0]);
    close(a[1]);
    close(p[0]);
    close(p[1]);
    close(q[0]);
    close(q[1]);
    close(r[0]);
    close(r[1]);
}

/* ------------------------------------------------------------------ */
/* Add / Mod / Del                                                    */
/* ------------------------------------------------------------------ */

static void TestAddModDel(void) {
    int p[2];
    int q[2];
    int r[2];
    MakePipe(p);
    MakePipe(q);
    MakePipe(r);

    Poller *poller = PollerCreate(2);
    Check(poller != NULL, "Create for Add/Mod/Del");

    errno = 0;
    Check(PollerAdd(poller, -1, kPollerRead, Observe, NULL) == -1 &&
              errno == EINVAL,
          "Add negative fd returns EINVAL");

    errno = 0;
    Check(PollerAdd(poller, p[0], (PollerMode)0, Observe, NULL) == -1 &&
              errno == EINVAL,
          "Add bad mode returns EINVAL");

    errno = 0;
    Check(PollerAdd(poller, p[0], kPollerRead, NULL, NULL) == -1 &&
              errno == EINVAL,
          "Add NULL callback returns EINVAL");

    Check(PollerAdd(poller, p[0], kPollerRead, Observe, NULL) == 0,
          "Add read fd");
    Check(PollerAdd(poller, q[0], kPollerWrite, Observe, NULL) == 0,
          "Add write fd");

    errno = 0;
    Check(PollerAdd(poller, p[0], kPollerWrite, Observe, NULL) == -1 &&
              errno == EEXIST,
          "Duplicate fd returns EEXIST");

    errno = 0;
    Check(PollerAdd(poller, r[0], kPollerRead, Observe, NULL) == -1 &&
              errno == ENOSPC,
          "Full pool returns ENOSPC");

    Check(PollerMod(poller, p[0], kPollerReadWrite) == 0,
          "Mod read to read-write");
    Check(PollerMod(poller, p[0], kPollerRead) == 0, "Mod back to read");

    errno = 0;
    Check(PollerMod(poller, r[0], kPollerRead) == -1 && errno == ENOENT,
          "Mod unregistered fd returns ENOENT");

    errno = 0;
    Check(PollerMod(poller, -1, kPollerRead) == -1 && errno == EINVAL,
          "Mod negative fd returns EINVAL");

    errno = 0;
    Check(PollerMod(poller, p[0], (PollerMode)0) == -1 && errno == EINVAL,
          "Mod bad mode returns EINVAL");

    Check(PollerDel(poller, p[0]) == 0, "Del registered fd");

    errno = 0;
    Check(PollerDel(poller, p[0]) == -1 && errno == ENOENT,
          "Del twice returns ENOENT");

    errno = 0;
    Check(PollerDel(poller, -1) == -1 && errno == EINVAL,
          "Del negative fd returns EINVAL");

    Check(PollerAdd(poller, p[0], kPollerRead, Observe, NULL) == 0,
          "Re-add after Del reuses slot");

    PollerDestroy(poller);
    close(p[0]);
    close(p[1]);
    close(q[0]);
    close(q[1]);
    close(r[0]);
    close(r[1]);
}

/* ------------------------------------------------------------------ */
/* 基础分发、超时、读写同时就绪                                        */
/* ------------------------------------------------------------------ */

static void TestRunBasic(void) {
    int sv[2];
    MakeSocketPair(sv);

    Poller *poller = PollerCreate(8);
    Check(poller != NULL, "Create for basic Run");

    Observed observed = {0};
    Check(PollerAdd(poller, sv[0], kPollerRead, Observe, &observed) == 0,
          "Add readable socket");
    WriteByte(sv[1]);

    int ret = PollerRun(poller, 0);
    Check(ret == 1, "Run returns ready count 1");
    Check(observed.calls == 1 && observed.fd == sv[0],
          "Readable callback receives fd");
    Check(observed.readable == 1 && observed.writable == 0,
          "Readable flag is set");

    ReadOne(sv[0]);
    ret = PollerRun(poller, 10);
    Check(ret == 0 && observed.calls == 1, "Run timeout returns 0");

    Check(PollerMod(poller, sv[0], kPollerReadWrite) == 0,
          "Switch to read-write");
    ret = PollerRun(poller, 0);
    Check(ret == 1 && observed.calls == 2, "Read-write Run dispatches once");
    Check(observed.writable == 1, "Writable flag is set");

    Check(PollerMod(poller, sv[0], kPollerRead) == 0,
          "Switch back to read");
    Check(PollerDel(poller, sv[0]) == 0, "Del socket");

    PollerDestroy(poller);
    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------------ */
/* 回调里删除另一个就绪项并释放 context                                */
/* ------------------------------------------------------------------ */

static int delete_other_r_fd;
static int delete_other_q_calls;
static int delete_other_r_calls;
static int *delete_other_r_ctx;

static void DeleteOtherCb(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    delete_other_q_calls++;
    Check(PollerDel(poller, delete_other_r_fd) == 0,
          "Callback deletes other ready fd");
    free(delete_other_r_ctx);
    /* 故意不置 NULL：如果库错误回调 r，ASan 会在这里报 UAF。 */
}

static void DeletedCb(Poller *poller, PollerEvent event, void *context) {
    (void)poller;
    (void)event;
    (void)context;
    delete_other_r_calls++;
    (*delete_other_r_ctx)++;  /* 已释放则触发 UAF */
}

static void TestRunDeleteOther(void) {
    int q[2];
    int r[2];
    MakePipe(q);
    MakePipe(r);

    delete_other_r_fd = r[0];
    delete_other_r_ctx = malloc(sizeof(*delete_other_r_ctx));
    *delete_other_r_ctx = 0;

    Poller *poller = PollerCreate(8);
    Check(poller != NULL, "Create for delete-other");
    Check(PollerAdd(poller, q[0], kPollerRead, DeleteOtherCb, NULL) == 0,
          "Add deleting fd");
    Check(PollerAdd(poller, r[0], kPollerRead, DeletedCb,
                    delete_other_r_ctx) == 0,
          "Add deleted fd");

    WriteByte(q[1]);
    WriteByte(r[1]);

    delete_other_q_calls = 0;
    delete_other_r_calls = 0;
    int ret = PollerRun(poller, 0);
    Check(ret == 2, "Return value keeps poll ready count");
    Check(delete_other_q_calls == 1, "Deleting callback runs once");
    Check(delete_other_r_calls == 0, "Deleted ready fd is skipped");

    delete_other_r_ctx = NULL;
    Check(PollerDel(poller, q[0]) == 0, "Del deleting fd");

    PollerDestroy(poller);
    close(q[0]);
    close(q[1]);
    close(r[0]);
    close(r[1]);
}

/* ------------------------------------------------------------------ */
/* 回调里删除当前项并释放 context                                      */
/* ------------------------------------------------------------------ */

static int delete_current_calls;

static void DeleteCurrentCb(Poller *poller, PollerEvent event, void *context) {
    delete_current_calls++;
    Check(PollerDel(poller, event.fd) == 0, "Del current fd inside callback");
    free(context);
}

static void TestRunDeleteCurrent(void) {
    int p[2];
    MakePipe(p);

    int *context = malloc(sizeof(*context));
    *context = 7;

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for delete-current");
    Check(PollerAdd(poller, p[0], kPollerRead, DeleteCurrentCb, context) == 0,
          "Add delete-current fd");
    WriteByte(p[1]);

    delete_current_calls = 0;
    Check(PollerRun(poller, 0) == 1, "Delete-current Run dispatches once");
    Check(delete_current_calls == 1, "Delete-current callback runs once");

    errno = 0;
    Check(PollerDel(poller, p[0]) == -1 && errno == ENOENT,
          "Delete-current fd is already removed");

    PollerDestroy(poller);
    close(p[0]);
    close(p[1]);
}

/* ------------------------------------------------------------------ */
/* 嵌套 Run                                                            */
/* ------------------------------------------------------------------ */

static int nested_ret;
static int nested_errno;

static void NestedCb(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    nested_ret = PollerRun(poller, 0);
    nested_errno = errno;
}

static void TestRunNested(void) {
    int p[2];
    MakePipe(p);

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for nested Run");
    Check(PollerAdd(poller, p[0], kPollerRead, NestedCb, NULL) == 0,
          "Add nested callback");
    WriteByte(p[1]);

    nested_ret = 0;
    nested_errno = 0;
    Check(PollerRun(poller, 0) == 1, "Outer Run dispatches once");
    Check(nested_ret == -1 && nested_errno == EBUSY,
          "Nested Run returns EBUSY");

    ReadOne(p[0]);
    Check(PollerDel(poller, p[0]) == 0, "Del nested fd");
    PollerDestroy(poller);
    close(p[0]);
    close(p[1]);
}

/* ------------------------------------------------------------------ */
/* 回调里 Destroy                                                      */
/* ------------------------------------------------------------------ */

static int destroy_calls;
static int destroy_second_calls;

static void DestroyCb(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    destroy_calls++;
    PollerDestroy(poller);
}

static void SecondDestroyCb(Poller *poller, PollerEvent event, void *context) {
    (void)poller;
    (void)event;
    (void)context;
    destroy_second_calls++;
}

static void TestRunDestroy(void) {
    int a[2];
    int b[2];
    MakePipe(a);
    MakePipe(b);

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for Destroy in callback");
    Check(PollerAdd(poller, a[0], kPollerRead, DestroyCb, NULL) == 0,
          "Add Destroy callback");
    Check(PollerAdd(poller, b[0], kPollerRead, SecondDestroyCb, NULL) == 0,
          "Add second callback");

    WriteByte(a[1]);
    WriteByte(b[1]);

    destroy_calls = 0;
    destroy_second_calls = 0;
    int ret = PollerRun(poller, 0);
    Check(ret == 2, "Destroy Run returns ready count");
    Check(destroy_calls == 1, "Destroy callback runs once");
    Check(destroy_second_calls == 0, "Remaining callbacks stop after Destroy");

    /* poller 已在 PollerRun 返回前释放，不能再用 */
    close(a[0]);
    close(a[1]);
    close(b[0]);
    close(b[1]);
}

/* ------------------------------------------------------------------ */
/* invalid 自动移除；hangup 不自动移除                                 */
/* ------------------------------------------------------------------ */

static void TestRunInvalidAndHangup(void) {
    /* POLLNVAL：注册一个已经关闭的 fd */
    int p[2];
    MakePipe(p);
    int bad = p[0];
    close(bad);
    close(p[1]);

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for POLLNVAL");
    Observed invalid = {0};
    Check(PollerAdd(poller, bad, kPollerRead, Observe, &invalid) == 0,
          "Add closed fd");
    Check(PollerRun(poller, 0) == 1, "Run sees POLLNVAL");
    Check(invalid.invalid == 1, "Invalid flag is set");
    errno = 0;
    Check(PollerDel(poller, bad) == -1 && errno == ENOENT,
          "Invalid fd is auto-removed");
    PollerDestroy(poller);

    /* POLLHUP：对端关闭，但库不自动移除 */
    int q[2];
    MakePipe(q);
    poller = PollerCreate(4);
    Check(poller != NULL, "Create for POLLHUP");
    Observed hangup = {0};
    Check(PollerAdd(poller, q[0], kPollerRead, Observe, &hangup) == 0,
          "Add hangup fd");
    close(q[1]);

    Check(PollerRun(poller, 0) == 1, "Run sees POLLHUP");
    Check(hangup.hangup == 1, "Hangup flag is set");
    Check(PollerDel(poller, q[0]) == 0,
          "Hangup fd is not auto-removed");

    PollerDestroy(poller);
    close(q[0]);
}

/* ------------------------------------------------------------------ */
/* 回调里 Add：新项从下一轮开始参与                                    */
/* ------------------------------------------------------------------ */

static int add_during_b_fd;
static Observed add_during_a;
static Observed add_during_b;

static void AddDuringCb(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    add_during_a.calls++;
    Check(PollerAdd(poller, add_during_b_fd, kPollerRead, Observe,
                    &add_during_b) == 0,
          "Add new fd inside callback");
}

static void TestRunAddDuringCallback(void) {
    int a[2];
    int b[2];
    MakePipe(a);
    MakePipe(b);
    add_during_b_fd = b[0];
    memset(&add_during_a, 0, sizeof(add_during_a));
    memset(&add_during_b, 0, sizeof(add_during_b));

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for add-in-callback");
    Check(PollerAdd(poller, a[0], kPollerRead, AddDuringCb, NULL) == 0,
          "Add initiating fd");
    WriteByte(a[1]);

    Check(PollerRun(poller, 0) == 1, "First Run only sees initiating fd");
    Check(add_during_a.calls == 1, "Initiating callback runs");
    Check(add_during_b.calls == 0, "New fd waits for next Run");

    ReadOne(a[0]);  /* 读掉 a 的数据，避免第二轮再次触发 */
    WriteByte(b[1]);
    Check(PollerRun(poller, 0) == 1, "Second Run sees newly added fd");
    Check(add_during_b.calls == 1, "New fd callback runs next round");

    ReadOne(b[0]);
    Check(PollerDel(poller, a[0]) == 0, "Del initiating fd");
    Check(PollerDel(poller, b[0]) == 0, "Del added fd");
    PollerDestroy(poller);
    close(a[0]);
    close(a[1]);
    close(b[0]);
    close(b[1]);
}

/* ------------------------------------------------------------------ */
/* 多个独立 Poller                                                     */
/* ------------------------------------------------------------------ */

static void TestMultiplePollers(void) {
    int a[2];
    int b[2];
    MakePipe(a);
    MakePipe(b);

    Poller *p1 = PollerCreate(4);
    Poller *p2 = PollerCreate(4);
    Check(p1 != NULL && p2 != NULL, "Create two independent pollers");

    Observed o1 = {0};
    Observed o2 = {0};
    Check(PollerAdd(p1, a[0], kPollerRead, Observe, &o1) == 0, "Add to p1");
    Check(PollerAdd(p2, b[0], kPollerRead, Observe, &o2) == 0, "Add to p2");

    WriteByte(a[1]);
    WriteByte(b[1]);

    Check(PollerRun(p1, 0) == 1 && o1.calls == 1, "p1 dispatches its fd");
    Check(o2.calls == 0, "p1 does not dispatch p2 fd");
    Check(PollerRun(p2, 0) == 1 && o2.calls == 1, "p2 dispatches its fd");
    Check(o1.calls == 1, "p2 does not dispatch p1 fd");

    ReadOne(a[0]);
    ReadOne(b[0]);
    PollerDestroy(p1);
    PollerDestroy(p2);
    close(a[0]);
    close(a[1]);
    close(b[0]);
    close(b[1]);
}

/* ------------------------------------------------------------------ */
/* 回调里 Mod 另一个尚未分发的就绪项                                   */
/* ------------------------------------------------------------------ */

static int mod_other_q_fd;
static Observed mod_other_q_observed;

static void ModOtherCb(Poller *poller, PollerEvent event, void *context) {
    (void)event;
    (void)context;
    Check(PollerMod(poller, mod_other_q_fd, kPollerReadWrite) == 0,
          "Mod another ready fd inside callback");
}

static void TestRunModOtherReady(void) {
    int p[2];
    int q[2];
    MakePipe(p);
    MakePipe(q);
    mod_other_q_fd = q[0];
    memset(&mod_other_q_observed, 0, sizeof(mod_other_q_observed));

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for Mod-other-ready");
    Check(PollerAdd(poller, p[0], kPollerRead, ModOtherCb, NULL) == 0,
          "Add Mod initiating fd");
    Check(PollerAdd(poller, q[0], kPollerRead, Observe,
                    &mod_other_q_observed) == 0,
          "Add Mod target fd");

    WriteByte(p[1]);
    WriteByte(q[1]);

    int ret = PollerRun(poller, 0);
    Check(ret == 2, "Mod-other Run returns ready count 2");
    Check(mod_other_q_observed.calls == 1,
          "Mod does not skip the other ready fd");
    Check(mod_other_q_observed.readable == 1,
          "Mod does not clear the other fd's revents");

    ReadOne(p[0]);
    ReadOne(q[0]);
    Check(PollerDel(poller, p[0]) == 0, "Del Mod initiating fd");
    Check(PollerDel(poller, q[0]) == 0, "Del Mod target fd");
    PollerDestroy(poller);
    close(p[0]);
    close(p[1]);
    close(q[0]);
    close(q[1]);
}

/* ------------------------------------------------------------------ */
/* EINTR 重试                                                          */
/* ------------------------------------------------------------------ */

static void OnAlarm(int sig) { (void)sig; }

static void TestRunEintr(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = OnAlarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* 不设 SA_RESTART，让 poll 返回 EINTR */
    sigaction(SIGALRM, &sa, NULL);

    struct itimerval timer;
    memset(&timer, 0, sizeof(timer));
    timer.it_value.tv_usec = 5000; /* 5ms */
    setitimer(ITIMER_REAL, &timer, NULL);

    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for EINTR");
    int ret = PollerRun(poller, 50);
    Check(ret == 0, "Run retries EINTR and then times out");

    memset(&timer, 0, sizeof(timer));
    setitimer(ITIMER_REAL, &timer, NULL);
    PollerDestroy(poller);
}

/* ------------------------------------------------------------------ */
/* 空池与非法 timeout                                                  */
/* ------------------------------------------------------------------ */

static void TestRunEmptyAndTimeout(void) {
    Poller *poller = PollerCreate(4);
    Check(poller != NULL, "Create for empty/timeout");

    Check(PollerRun(poller, -1) == 0, "Empty pool with -1 returns 0");
    Check(PollerRun(poller, 5) == 0, "Empty pool with timeout returns 0");

    errno = 0;
    Check(PollerRun(poller, -2) == -1 && errno == EINVAL,
          "Timeout < -1 returns EINVAL");

    PollerDestroy(poller);
}

int main(void) {
    printf("=== mypoll tests ===\n");

    TestLifecycle();
    TestResize();
    TestAddModDel();
    TestRunBasic();
    TestRunDeleteOther();
    TestRunDeleteCurrent();
    TestRunNested();
    TestRunDestroy();
    TestRunInvalidAndHangup();
    TestRunAddDuringCallback();
    TestMultiplePollers();
    TestRunModOtherReady();
    TestRunEintr();
    TestRunEmptyAndTimeout();

    printf("====================\n");
    if (failures == 0) {
        printf("ALL TESTS PASSED\n");
        return 0;
    }
    printf("%d TEST(S) FAILED\n", failures);
    return 1;
}
