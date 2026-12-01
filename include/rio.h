#ifndef RKIT_IO_H_
#define RKIT_IO_H_

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/**
 * @file rio.h
 * @brief 非阻塞 read(2) / write(2) 的薄封装。
 *
 * IoRead / IoWrite 只做单次系统调用，并在内部对 EINTR 自动重试；它们不修改
 * fd 的阻塞模式，也不保证写完或读满。调用方可以根据返回值处理部分读写与
 * EAGAIN/EWOULDBLOCK。IoSetNonBlocking 用于显式设置或清除 O_NONBLOCK。
 *
 * @warning 对阻塞 fd 调用 IoRead / IoWrite 时会阻塞，与非阻塞语义不符。
 */

/**
 * @brief 设置或清除 fd 的 O_NONBLOCK 标志。
 *
 * @param[in] fd     文件描述符。
 * @param[in] enable true 设为非阻塞，false 改回阻塞。
 *
 * @return 成功返回 0；失败返回 -1 并保留 errno。
 *
 * @note 只修改 O_NONBLOCK，不影响其它文件状态标志。
 * @note 幂等；fd 无效时由 fcntl(2) 返回 EBADF。
 */
int IoSetNonBlocking(int fd, bool enable);

/**
 * @brief 从 fd 读取数据,单次 read(2),遇到 EINTR 自动重试。
 *
 * @param[in]  fd  待读取的文件描述符。
 * @param[out] buf 接收数据的缓冲区。
 * @param[in]  len 缓冲区长度。
 *
 * @return 读取结果。
 * @retval >0 实际读到的字节数。
 * @retval  0 对端已关闭(EOF)。
 * @retval -1 读取失败或当前不可读,errno 保留原值;当 errno 为 EAGAIN 或
 *            EWOULDBLOCK 时表示非阻塞 fd 暂时无数据可读。
 *
 * @note 不做循环读满;一次调用最多返回 len 字节。
 * @see IoWrite
 */
ssize_t IoRead(int fd, void *buf, size_t len);

/**
 * @brief 向 fd 写入数据,单次 write(2),遇到 EINTR 自动重试。
 *
 * @param[in] fd  待写入的文件描述符。
 * @param[in] buf 待写入的数据。
 * @param[in] len 待写入的字节数。
 *
 * @return 写入结果。
 * @retval >0 实际写入的字节数,可能小于 len。
 * @retval -1 写入失败或当前不可写,errno 保留原值;当 errno 为 EAGAIN 或
 *            EWOULDBLOCK 时表示非阻塞 fd 暂时不可写。
 *
 * @note 不做 write-all;调用方需自行处理部分写入。
 * @see IoRead
 */
ssize_t IoWrite(int fd, const void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif
