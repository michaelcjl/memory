#ifndef MEMORY_MANAGER_H
#define MEMORY_MANAGER_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============ 错误码定义 ============
typedef enum {
    MEM_SUCCESS = 0,
    MEM_ERROR_NULL_POINTER = 1,
    MEM_ERROR_OUT_OF_MEMORY = 2,
    MEM_ERROR_INVALID_SIZE = 3,
    MEM_ERROR_DOUBLE_FREE = 4,
    MEM_ERROR_CORRUPTED_BLOCK = 5,
    MEM_ERROR_UNINITIALIZED = 6,
    MEM_ERROR_ALREADY_INITIALIZED = 7,
    MEM_ERROR_INVALID_ALIGNMENT = 8,
    MEM_ERROR_HEAP_CORRUPTION = 9,
    MEM_ERROR_INVALID_POOL = 10,
    MEM_ERROR_POOL_FULL = 11,
    MEM_ERROR_POOL_EMPTY = 12,
    MEM_ERROR_INVALID_ARGUMENT = 13,
    MEM_ERROR_SYSTEM_CALL = 14,
    MEM_ERROR_NOT_IMPLEMENTED = 15,
    MEM_ERROR_INTERNAL = 16
} mem_error_t;

// ============ 内存管理策略 ============
typedef enum {
    MEM_POLICY_FIRST_FIT = 0,
    MEM_POLICY_BEST_FIT = 1,
    MEM_POLICY_WORST_FIT = 2,
    MEM_POLICY_NEXT_FIT = 3,
    MEM_POLICY_SEGREGATED_FIT = 4
} mem_policy_t;

// ============ 内存池配置 ============
typedef struct {
    size_t block_size;       // 块大小
    size_t block_count;      // 块数量
    size_t alignment;        // 对齐要求
    bool thread_safe;        // 是否线程安全
    bool zero_on_alloc;      // 分配时清零
    bool zero_on_free;       // 释放时清零
    bool guard_pages;        // 使用保护页
    bool can_grow;           // 池是否可以增长
    size_t grow_increment;   // 增长增量
} mem_pool_config_t;

// ============ 内存分配器统计 ============
typedef struct {
    size_t total_allocated;          // 总分配量
    size_t total_freed;              // 总释放量
    size_t current_used;             // 当前使用量
    size_t peak_used;                // 峰值使用量
    size_t allocation_count;         // 分配次数
    size_t free_count;               // 释放次数
    size_t failed_allocations;       // 失败分配次数
    size_t fragmentation;            // 碎片率（0-100）
    size_t overhead_bytes;           // 管理开销字节数
    time_t start_time;               // 启动时间
    time_t last_reset_time;          // 上次重置时间
} mem_stats_t;

// ============ 内存块信息 ============
typedef struct {
    void* address;                   // 地址
    size_t size;                     // 大小
    size_t actual_size;              // 实际大小（含开销）
    size_t alignment;                // 对齐
    time_t allocation_time;          // 分配时间
    const char* file;                // 分配文件
    int line;                        // 分配行号
    const char* function;            // 分配函数
    uint32_t magic_number;           // 魔数（用于检测损坏）
    bool is_freed;                   // 是否已释放
} mem_block_info_t;

// ============ 内存泄漏信息 ============
typedef struct {
    void* address;                   // 泄漏地址
    size_t size;                     // 泄漏大小
    time_t allocation_time;          // 分配时间
    const char* file;                // 分配文件
    int line;                        // 分配行号
    const char* function;            // 分配函数
    size_t call_stack_size;          // 调用栈大小
    void* call_stack[32];            // 调用栈
} mem_leak_info_t;

// ============ 回调函数类型 ============
typedef void (*mem_error_callback_t)(mem_error_t error, 
                                    const char* message, 
                                    void* user_data);
typedef void (*mem_alloc_callback_t)(void* ptr, size_t size, 
                                    const char* file, int line,
                                    void* user_data);
typedef void (*mem_free_callback_t)(void* ptr, 
                                   const char* file, int line,
                                   void* user_data);
typedef bool (*mem_validate_callback_t)(void* ptr, size_t size,
                                       void* user_data);

// ============ 内存管理器句柄 ============
typedef struct mem_manager_t mem_manager_t;
typedef struct mem_pool_t mem_pool_t;

// ============ 初始化/清理 ============

// 初始化内存管理器
mem_manager_t* mem_manager_create(mem_policy_t policy,
                                  mem_error_t* error);

// 销毁内存管理器
void mem_manager_destroy(mem_manager_t* manager,
                         mem_error_t* error);

// 设置全局内存管理器
void mem_set_global_manager(mem_manager_t* manager);

// 获取全局内存管理器
mem_manager_t* mem_get_global_manager(void);

// ============ 配置管理 ============

// 设置内存策略
void mem_set_policy(mem_manager_t* manager, 
                   mem_policy_t policy,
                   mem_error_t* error);

// 设置错误回调
void mem_set_error_callback(mem_manager_t* manager,
                           mem_error_callback_t callback,
                           void* user_data,
                           mem_error_t* error);

// 设置分配回调
void mem_set_alloc_callback(mem_manager_t* manager,
                           mem_alloc_callback_t callback,
                           void* user_data,
                           mem_error_t* error);

// 设置释放回调
void mem_set_free_callback(mem_manager_t* manager,
                          mem_free_callback_t callback,
                          void* user_data,
                          mem_error_t* error);

// 设置验证回调
void mem_set_validate_callback(mem_manager_t* manager,
                              mem_validate_callback_t callback,
                              void* user_data,
                              mem_error_t* error);

// ============ 内存池操作 ============

// 创建内存池
mem_pool_t* mem_pool_create(const mem_pool_config_t* config,
                           mem_error_t* error);

// 销毁内存池
void mem_pool_destroy(mem_pool_t* pool,
                     mem_error_t* error);

// 从池中分配
void* mem_pool_alloc(mem_pool_t* pool,
                    size_t size,
                    const char* file,
                    int line,
                    mem_error_t* error);

// 释放到池中
void mem_pool_free(mem_pool_t* pool,
                  void* ptr,
                  const char* file,
                  int line,
                  mem_error_t* error);

// 重置内存池
void mem_pool_reset(mem_pool_t* pool,
                   bool zero_memory,
                   mem_error_t* error);

// ============ 核心分配函数 ============

// 分配内存（带调试信息）
void* mem_alloc_debug(mem_manager_t* manager,
                     size_t size,
                     size_t alignment,
                     const char* file,
                     int line,
                     const char* function,
                     mem_error_t* error);

// 重新分配内存
void* mem_realloc_debug(mem_manager_t* manager,
                       void* ptr,
                       size_t new_size,
                       const char* file,
                       int line,
                       const char* function,
                       mem_error_t* error);

// 释放内存
void mem_free_debug(mem_manager_t* manager,
                   void* ptr,
                   const char* file,
                   int line,
                   const char* function,
                   mem_error_t* error);

// 分配对齐内存
void* mem_aligned_alloc_debug(mem_manager_t* manager,
                             size_t size,
                             size_t alignment,
                             const char* file,
                             int line,
                             const char* function,
                             mem_error_t* error);

// 分配并清零内存
void* mem_calloc_debug(mem_manager_t* manager,
                      size_t num,
                      size_t size,
                      const char* file,
                      int line,
                      const char* function,
                      mem_error_t* error);

// ============ 简化宏 ============

// 调试宏（包含文件、行号、函数信息）
#ifdef MEMORY_DEBUG
    #define MEM_ALLOC(manager, size) \
        mem_alloc_debug(manager, size, 0, __FILE__, __LINE__, __func__, NULL)
    
    #define MEM_ALIGNED_ALLOC(manager, size, alignment) \
        mem_aligned_alloc_debug(manager, size, alignment, __FILE__, __LINE__, __func__, NULL)
    
    #define MEM_CALLOC(manager, num, size) \
        mem_calloc_debug(manager, num, size, __FILE__, __LINE__, __func__, NULL)
    
    #define MEM_REALLOC(manager, ptr, new_size) \
        mem_realloc_debug(manager, ptr, new_size, __FILE__, __LINE__, __func__, NULL)
    
    #define MEM_FREE(manager, ptr) \
        mem_free_debug(manager, ptr, __FILE__, __LINE__, __func__, NULL)
    
    #define MEM_POOL_ALLOC(pool, size) \
        mem_pool_alloc(pool, size, __FILE__, __LINE__, NULL)
    
    #define MEM_POOL_FREE(pool, ptr) \
        mem_pool_free(pool, ptr, __FILE__, __LINE__, NULL)
#else
    // 生产环境宏（不包含调试信息）
    #define MEM_ALLOC(manager, size) \
        mem_alloc_debug(manager, size, 0, NULL, 0, NULL, NULL)
    
    #define MEM_ALIGNED_ALLOC(manager, size, alignment) \
        mem_aligned_alloc_debug(manager, size, alignment, NULL, 0, NULL, NULL)
    
    #define MEM_CALLOC(manager, num, size) \
        mem_calloc_debug(manager, num, size, NULL, 0, NULL, NULL)
    
    #define MEM_REALLOC(manager, ptr, new_size) \
        mem_realloc_debug(manager, ptr, new_size, NULL, 0, NULL, NULL)
    
    #define MEM_FREE(manager, ptr) \
        mem_free_debug(manager, ptr, NULL, 0, NULL, NULL)
    
    #define MEM_POOL_ALLOC(pool, size) \
        mem_pool_alloc(pool, size, NULL, 0, NULL)
    
    #define MEM_POOL_FREE(pool, ptr) \
        mem_pool_free(pool, ptr, NULL, 0, NULL)
#endif

// ============ 统计和监控 ============

// 获取统计信息
void mem_get_stats(mem_manager_t* manager,
                  mem_stats_t* stats,
                  mem_error_t* error);

// 重置统计信息
void mem_reset_stats(mem_manager_t* manager,
                    mem_error_t* error);

// 获取所有分配块信息
size_t mem_get_allocations(mem_manager_t* manager,
                          mem_block_info_t** blocks,
                          mem_error_t* error);

// 释放分配块信息数组
void mem_free_allocations_info(mem_block_info_t* blocks);

// 检测内存泄漏
size_t mem_detect_leaks(mem_manager_t* manager,
                       mem_leak_info_t** leaks,
                       mem_error_t* error);

// 释放泄漏信息数组
void mem_free_leaks_info(mem_leak_info_t* leaks);

// 验证堆完整性
bool mem_validate_heap(mem_manager_t* manager,
                      mem_error_t* error);

// 检查指定指针有效性
bool mem_validate_pointer(mem_manager_t* manager,
                         void* ptr,
                         mem_error_t* error);

// 转储内存状态到文件
void mem_dump_state(mem_manager_t* manager,
                   const char* filename,
                   mem_error_t* error);

// ============ 工具函数 ============

// 获取错误字符串
const char* mem_error_string(mem_error_t error);

// 获取页面大小
size_t mem_page_size(void);

// 对齐到页面大小
size_t mem_align_to_page(size_t size);

// 检查是否页面对齐
bool mem_is_page_aligned(size_t size);

// 获取内存保护页大小
size_t mem_guard_page_size(void);

// 设置内存限制
void mem_set_limit(mem_manager_t* manager,
                  size_t limit,
                  mem_error_t* error);

// 获取当前内存使用量
size_t mem_get_current_usage(mem_manager_t* manager,
                            mem_error_t* error);

// 获取峰值内存使用量
size_t mem_get_peak_usage(mem_manager_t* manager,
                         mem_error_t* error);

// ============ 高级特性 ============

// 创建内存区域（使用mmap）
void* mem_create_region(size_t size,
                       bool executable,
                       bool writable,
                       bool shared,
                       mem_error_t* error);

// 销毁内存区域
void mem_destroy_region(void* region,
                       size_t size,
                       mem_error_t* error);

// 保护内存区域
void mem_protect_region(void* region,
                       size_t size,
                       bool executable,
                       bool writable,
                       mem_error_t* error);

// 内存复制（带边界检查）
void* mem_safe_copy(void* dest,
                   const void* src,
                   size_t size,
                   mem_error_t* error);

// 内存设置（带边界检查）
void* mem_safe_set(void* dest,
                  int value,
                  size_t size,
                  mem_error_t* error);

// 内存比较（带边界检查）
int mem_safe_cmp(const void* ptr1,
                const void* ptr2,
                size_t size,
                mem_error_t* error);

// ============ 线程安全操作 ============

// 锁定内存管理器（用于手动控制）
void mem_lock(mem_manager_t* manager,
             mem_error_t* error);

// 解锁内存管理器
void mem_unlock(mem_manager_t* manager,
               mem_error_t* error);

// ============ 性能优化 ============

// 预热内存管理器
void mem_warmup(mem_manager_t* manager,
               size_t iterations,
               mem_error_t* error);

// 整理内存碎片
size_t mem_defragment(mem_manager_t* manager,
                     mem_error_t* error);

// 设置分配器缓存大小
void mem_set_cache_size(mem_manager_t* manager,
                       size_t cache_size,
                       mem_error_t* error);

#ifdef __cplusplus
}
#endif

#endif // MEMORY_MANAGER_H