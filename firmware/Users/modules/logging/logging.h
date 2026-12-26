#ifndef INC_4PI_LOGGING_H
#define INC_4PI_LOGGING_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// 写入方不等待 UART，仅由 Shell 任务取出文本队列中的数据。
void log_service(void);
void log_stream_mode(int enabled);
int log_stream_acquire(void);
void log_stream_release(void);
unsigned log_dropped(void);
void log_raw(const char* str, int len);

void log_inf(const char* fmt, ...);
void log_wrn(const char* fmt, ...);
void log_err(const char* fmt, ...);
void log_dbg(const char* fmt, ...);

/**
 * @brief 读取环形日志缓冲区的全部日志，以换行符分隔后写入 buf。
 *        仅在 ROTATE_LOG_BUFFER 启用时有效，否则 out_len=0。
 * @param buf     输出缓冲区
 * @param buf_size 缓冲区大小
 * @param out_len 实际写入的字节数
 */
void log_dump_all(char* buf, size_t buf_size, size_t* out_len);

#ifdef __cplusplus
}
#endif

#endif //INC_4PI_LOGGING_H
