#ifndef RKIT_SERIAL_H_
#define RKIT_SERIAL_H_

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file rserial.h
 * @brief 串口打开与配置封装。
 *
 * SerialOpen 先以非阻塞方式打开设备，避免等待载波；随后按 SerialConfig
 * 配置为原始模式，并根据 config->nonblocking 决定最终是否保留 O_NONBLOCK。
 *
 * 返回的 fd 可直接配合 rio.h 的 IoRead / IoWrite 以及 mypoll.h 的监听池
 * 使用。库不负责关闭 fd，调用方需要自行 close。
 */

/**
 * @brief 校验位。
 */
typedef enum {
    kSerialParityNone, /**< 无校验。 */
    kSerialParityEven, /**< 偶校验。 */
    kSerialParityOdd,  /**< 奇校验。 */
} SerialParity;

/**
 * @brief 停止位。
 */
typedef enum {
    kSerialStopOne, /**< 1 个停止位。 */
    kSerialStopTwo, /**< 2 个停止位。 */
} SerialStopBits;

/**
 * @brief 流控方式。
 */
typedef enum {
    kSerialFlowNone,    /**< 无流控。 */
    kSerialFlowRtsCts,  /**< 硬件 RTS/CTS 流控。 */
    kSerialFlowXonXoff, /**< 软件 XON/XOFF 流控。 */
} SerialFlow;

/**
 * @brief 串口配置。
 *
 * 建议先调用 SerialConfigInit 填充默认值，再按需修改字段：
 *
 * @code
 * SerialConfig config;
 * SerialConfigInit(&config, 115200);
 * config.parity = kSerialParityEven;
 * config.stop_bits = kSerialStopTwo;
 * @endcode
 */
typedef struct {
    int baud;               /**< 整数波特率，如 9600、115200。 */
    int data_bits;          /**< 数据位，取值 5、6、7、8。 */
    SerialParity parity;    /**< 校验位。 */
    SerialStopBits stop_bits; /**< 停止位。 */
    SerialFlow flow;        /**< 流控方式。 */
    bool nonblocking;       /**< true 保留 O_NONBLOCK；false 改回阻塞。 */
} SerialConfig;

/**
 * @brief 用默认值填充串口配置。
 *
 * @param[out] config 待填充的配置，不可为 NULL。
 * @param[in]  baud   整数波特率，只写入字段，不在此处校验。
 *
 * @return 成功返回 0；config 为 NULL 时返回 -1 并设置 errno=EINVAL。
 *
 * @note 默认值：8 数据位、无校验、1 停止位、无流控、非阻塞。
 */
int SerialConfigInit(SerialConfig *config, int baud);

/**
 * @brief 打开并配置串口。
 *
 * @param[in] path   串口设备路径，如 "/dev/ttyUSB0"；不可为 NULL。
 * @param[in] config 串口配置，不可为 NULL；可用 SerialConfigInit 初始化。
 *
 * @return 成功返回文件描述符；失败返回 -1 并保留 errno。
 *
 * @retval -1 EINVAL：path/config 为 NULL、data_bits 越界、枚举值非法、
 *             或波特率不在支持表中。
 * @retval -1 ENOTSUP：请求了当前平台不支持的流控方式。
 * @retval -1 其它：open/tcgetattr/tcsetattr/fcntl 等系统调用失败。
 *
 * @note 打开时固定使用 O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC；
 *       若 config->nonblocking 为 false，配置完成后再清除 O_NONBLOCK。
 * @note 配置为原始模式，丢弃打开前残留的输入数据。
 * @warning 本函数不负责关闭返回的 fd，调用方需自行 close。
 */
int SerialOpen(const char *path, const SerialConfig *config);

/**
 * @brief 重新配置一个已经打开的串口。
 *
 * @param[in] fd     已打开的串口文件描述符。
 * @param[in] config 新配置，不可为 NULL。
 *
 * @return 成功返回 0；失败返回 -1 并保留 errno。
 *
 * @note 只修改 termios 参数和 O_NONBLOCK 状态，不关闭 fd。
 * @note 失败时会尽量恢复调用前的 termios 和 O_NONBLOCK 状态。
 * @note 不会自动刷新输入/输出队列；需要时调用 SerialFlush。
 */
int SerialConfigure(int fd, const SerialConfig *config);

/**
 * @brief 刷新串口输入/输出队列。
 *
 * @param[in] fd     串口文件描述符。
 * @param[in] input  true 刷新输入队列。
 * @param[in] output true 刷新输出队列。
 *
 * @return 成功返回 0；失败返回 -1 并保留 errno。
 *
 * @note input 和 output 都为 false 时直接返回 0，不调用 tcflush。
 */
int SerialFlush(int fd, bool input, bool output);

#ifdef __cplusplus
}
#endif

#endif  // RKIT_SERIAL_H_
