#ifndef MMAP_WRAPPER_H
#define MMAP_WRAPPER_H

#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// 错误码定义
typedef enum {
    MMAP_SUCCESS = 0,
    MMAP_ERROR_FILE_OPEN = 1,
    MMAP_ERROR_FILE_STAT = 2,
    MMAP_ERROR_FILE_TRUNCATE = 3,
    MMAP_ERROR_MMAP_FAILED = 4,
    MMAP_ERROR_UNMAP_FAILED = 5,
    MMAP_ERROR_SYNC_FAILED = 6,
    MMAP_ERROR_OUT_OF_BOUNDS = 7,
    MMAP_ERROR_PERMISSION_DENIED = 8,
    MMAP_ERROR_INVALID_ARGUMENT = 9,
    MMAP_ERROR_INSUFFICIENT_MEMORY = 10,
    MMAP_ERROR_INTERNAL = 11
} mmap_error_t;

// 映射模式
typedef enum {
    MMAP_READ_ONLY = 0x01,      // 只读
    MMAP_READ_WRITE = 0x02,     // 读写
    MMAP_COPY_ON_WRITE = 0x04,  // 写时复制
    MMAP_SHARED = 0x08,         // 共享映射
    MMAP_PRIVATE = 0x10,        // 私有映射
    MMAP_ANONYMOUS = 0x20,      // 匿名映射
    MMAP_FIXED = 0x40,          // 固定地址
    MMAP_NORESERVE = 0x80       // 不预留交换空间
} mmap_mode_t;

// 同步策略
typedef enum {
    MMAP_SYNC_ASYNC = 0x01,     // 异步同步
    MMAP_SYNC_SYNC = 0x02,      // 同步写入
    MMAP_SYNC_INVALIDATE = 0x04 // 使其他映射无效
} mmap_sync_t;

// 内存映射句柄
typedef struct mmap_handle_t mmap_handle_t;

// 统计信息结构
typedef struct {
    size_t total_size;          // 总映射大小
    size_t used_size;           // 已使用大小
    size_t read_count;          // 读取次数
    size_t write_count;         // 写入次数
    size_t cache_hits;          // 缓存命中次数
    size_t cache_misses;        // 缓存未命中次数
    double avg_read_time_ms;    // 平均读取时间
    double avg_write_time_ms;   // 平均写入时间
} mmap_stats_t;

// 回调函数类型
typedef void (*mmap_error_callback_t)(mmap_handle_t* handle, 
                                      mmap_error_t error, 
                                      const char* message);
typedef void (*mmap_access_callback_t)(mmap_handle_t* handle, 
                                       size_t offset, 
                                       size_t size, 
                                       bool is_write);

// ============ 核心API ============

// 初始化内存映射库
int mmap_init(void);

// 清理内存映射库
void mmap_cleanup(void);

// 创建文件映射
mmap_handle_t* mmap_create_file(const char* filename, 
                               size_t size, 
                               mmap_mode_t mode,
                               mmap_error_t* error);

// 创建匿名映射
mmap_handle_t* mmap_create_anonymous(size_t size, 
                                    mmap_mode_t mode,
                                    mmap_error_t* error);

// 重新映射（调整大小）
int mmap_remap(mmap_handle_t* handle, 
              size_t new_size, 
              mmap_error_t* error);

// 获取映射地址
void* mmap_get_address(mmap_handle_t* handle);

// 获取映射大小
size_t mmap_get_size(mmap_handle_t* handle);

// 获取文件描述符
int mmap_get_fd(mmap_handle_t* handle);

// 设置错误回调
void mmap_set_error_callback(mmap_handle_t* handle, 
                            mmap_error_callback_t callback);

// 设置访问回调
void mmap_set_access_callback(mmap_handle_t* handle, 
                             mmap_access_callback_t callback);

// 启用/禁用统计
void mmap_enable_stats(mmap_handle_t* handle, bool enable);

// 获取统计信息
mmap_stats_t mmap_get_stats(mmap_handle_t* handle);

// ============ 数据访问API ============

// 读取数据（带边界检查）
int mmap_read(mmap_handle_t* handle, 
              void* buffer, 
              size_t offset, 
              size_t size,
              mmap_error_t* error);

// 写入数据（带边界检查）
int mmap_write(mmap_handle_t* handle, 
               const void* data, 
               size_t offset, 
               size_t size,
               mmap_error_t* error);

// 安全读取字符串
char* mmap_read_string(mmap_handle_t* handle, 
                      size_t offset, 
                      size_t max_len,
                      mmap_error_t* error);

// 安全写入字符串
int mmap_write_string(mmap_handle_t* handle, 
                     const char* str, 
                     size_t offset,
                     mmap_error_t* error);

// 批量读取
int mmap_bulk_read(mmap_handle_t* handle, 
                   void** buffers, 
                   size_t* offsets, 
                   size_t* sizes, 
                   size_t count,
                   mmap_error_t* error);

// 批量写入
int mmap_bulk_write(mmap_handle_t* handle, 
                    const void** datas, 
                    size_t* offsets, 
                    size_t* sizes, 
                    size_t count,
                    mmap_error_t* error);

// ============ 同步和缓存API ============

// 同步到磁盘
int mmap_sync(mmap_handle_t* handle, 
              size_t offset, 
              size_t size, 
              mmap_sync_t sync_flags,
              mmap_error_t* error);

// 建议内核释放缓存
int mmap_advise(mmap_handle_t* handle, 
                size_t offset, 
                size_t size, 
                int advice,
                mmap_error_t* error);

// 锁定内存页（防止交换）
int mmap_lock_pages(mmap_handle_t* handle, 
                    size_t offset, 
                    size_t size,
                    mmap_error_t* error);

// 解锁内存页
int mmap_unlock_pages(mmap_handle_t* handle, 
                      size_t offset, 
                      size_t size,
                      mmap_error_t* error);

// ============ 清理API ============

// 关闭映射
int mmap_close(mmap_handle_t* handle, mmap_error_t* error);

// 强制关闭（忽略错误）
void mmap_force_close(mmap_handle_t* handle);

// ============ 工具函数 ============

// 获取错误消息
const char* mmap_error_string(mmap_error_t error);

// 获取页面大小
size_t mmap_page_size(void);

// 对齐到页面大小
size_t mmap_align_to_page(size_t size);

// 检查是否页面对齐
bool mmap_is_page_aligned(size_t size);

// 获取当前内存映射统计
void mmap_global_stats(mmap_stats_t* stats);

#ifdef __cplusplus
}
#endif

#endif // MMAP_WRAPPER_H