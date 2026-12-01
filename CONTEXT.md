# rkit

轻量级 C 工具箱的项目语境，约定领域术语与工程结构。首个工具模块是 `mypoll`（基于 `poll(2)` 的就绪通知池）。

## Language

**工具箱 (rkit)**：
本仓库整体，承载一组可独立使用的通用 C 工具模块。项目名 `rkit`，CMake 项目名与核心库目标同名。
_Avoid_: 框架、SDK

**工具模块 (module)**：
工具箱中的一个独立工具，包含公开头文件、实现、测试与文档。简单模块使用单个头文件，体量大时使用目录。
_Avoid_: 组件、插件

**模块头文件 (module header)**：
`include/` 下每个工具模块的公开头文件。简单模块命名为 `r<tool>.h`（如 `rio.h`）；体量大、需要多个头文件的模块放入 `include/<tool>/` 目录。统一带 `#ifndef` 防护符（形如 `RKIT_<TOOL>_H_`）与 `extern "C"` 守卫。
_Avoid_: 公共接口头、对外头文件

**io 模块 (io)**：
`rio.h` 提供的非阻塞 `read(2)` / `write(2)` 薄封装，由 `IoRead` / `IoWrite` 实现；`IoSetNonBlocking` 用于设置或清除 `O_NONBLOCK`。读写只做单次系统调用并对 `EINTR` 重试，不改变 fd 阻塞模式，也不做读写缓冲。
_Avoid_: 异步 I/O、I/O 框架

**部分读写 (partial I/O)**：
单次 read/write 成功但字节数小于请求长度的情形。io 模块不隐藏该行为，由调用方重试或累积。
_Avoid_: 短读、残包

**serial 模块 (serial)**：
`rserial.h` 提供的串口打开与配置封装，由 `SerialOpen` 实现，配置通过 `SerialConfig` 描述（数据位、校验位、停止位、流控、阻塞/非阻塞）。打开时先以非阻塞方式避免等待载波，配置为原始模式并丢弃残留输入；返回的 fd 交给调用方使用和关闭。运行时可用 `SerialConfigure` 重新配置。
_Avoid_: 串口驱动、串口框架

**监听池 (poller)**：
`mypoll` 模块的核心对象，由 `PollerCreate` 返回的不透明句柄。每个句柄独立保存注册项、回调和 context，不依赖全局状态；同一进程可以存在多个监听池。
_Avoid_: 全局单例、全局事件循环

**监听项 (registration)**：
监听池中的一个 fd 注册，包含 fd、读写模式、回调、context 和内部 id。一个 fd 在同一个池中只能注册一次；同时读写使用 `kPollerReadWrite`。
_Avoid_: 连接、注册表项

**注册模式 (mode)**：
`PollerMode`，取值为 `kPollerRead`、`kPollerWrite` 或 `kPollerReadWrite`。只影响关注的事件，不改变 fd 的阻塞模式。
_Avoid_: 事件掩码、POLLIN 组合

**就绪事件 (event)**：
`PollerEvent`，由 `PollerRun` 在分发时构造，包含 `fd` 以及 `readable`、`writable`、`error`、`hangup`、`invalid` 五个布尔标志。错误标志可以与普通读写同时为真。
_Avoid_: revents、返回事件

**事件回调 (callback / PollerCallback)**：
每个 fd 注册时绑定的用户函数，签名为 `void (*)(Poller *poller, PollerEvent event, void *context)`。事件触发时由 `PollerRun` 调用。
_Avoid_: 处理器、handler、全局回调

**上下文 (context)**：
注册 fd 时传入的 `void *`，事件触发时原样回传给回调。库只保存指针，不复制、不释放；调用方必须在 `PollerDel` 之后再释放它。
_Avoid_: user_data、私有数据

**内部注册 id (registration id)**：
监听池为每条注册分配的 `uint64_t` 标识，从 1 开始、只增不减、不对外暴露。`PollerRun` 用它做就绪快照，区分“删除后重新注册同一个 fd”的情况。
_Avoid_: fd、句柄

**容量 (capacity)**：
`PollerCreate` / `PollerResize` 指定的最大注册项数。达到上限后 `PollerAdd` 返回 `ENOSPC`。
_Avoid_: 最大 fd 数

**容量调整 (resize)**：
`PollerResize` 在保留已有注册、回调和 context 的前提下调整容量。禁止在回调内调用，也不会重新分配内部 id。
_Avoid_: 重建、重开

**错误事件 (error / hangup / invalid)**：
`POLLERR` / `POLLHUP` / `POLLNVAL` 对应的就绪标志。`error` 和 `hangup` 交给回调处理，库不自动移除；`invalid` 在回调后由库自动移除。
_Avoid_: 坏 fd、异常连接

**公开头文件 (public header)**：
`include/mypoll.h` 等模块对外暴露的接口。带 `#ifndef` 防护符与 `extern "C"` 守卫，`include/` 为搜索根。
_Avoid_: 对外头文件、公共接口头

**库目标 (library target)**：
由 `add_library` 定义的静态库 `rkit`（别名 `rkit::rkit`）。`include/` 通过 `PUBLIC` 传播，`src/` 通过 `PRIVATE` 仅自用。
_Avoid_: 模块

**测试目标 (test target)**：
由 `add_executable` + `add_test` 定义、通过 CTest 运行的测试程序。每个工具模块一个，命名为 `test_<tool>`（如 `test_poll`），源文件为 `tests/test_<tool>.c`。
_Avoid_: 用例
