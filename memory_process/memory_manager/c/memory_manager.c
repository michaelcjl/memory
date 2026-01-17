#include "memory_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <execinfo.h>
#include <time.h>
#include <assert.h>

// ============ 内部常量定义 ============

// 魔数用于检测内存损坏
#define MEMORY_MAGIC_NUMBER 0xDEADC0DE
#define MEMORY_FREE_MAGIC   0xFREED00D

// 最小分配大小
#define MIN_ALLOC_SIZE      sizeof(void*)
#define MAX_ALIGNMENT       4096

// 内存块头部大小
#define BLOCK_HEADER_SIZE   (sizeof(memory_block_t))

// 保护页大小
#ifdef _SC_PAGESIZE
    #define GUARD_PAGE_SIZE sysconf(_SC_PAGESIZE)
#else
    #define GUARD_PAGE_SIZE 4096
#endif

// 调用栈最大深度
#define MAX_CALL_STACK_DEPTH 32

// ============ 内部数据结构 ============

// 内存块结构
typedef struct memory_block {
    struct memory_block* next;      // 下一个块（空闲链表）
    struct memory_block* prev;      // 上一个块（空闲链表）
    size_t size;                    // 块大小（不含头部）
    size_t actual_size;             // 实际大小（含头部）
    uint32_t magic;                 // 魔数
    bool is_free;                   // 是否空闲
    bool is_guarded;                // 是否有保护页
    time_t allocation_time;         // 分配时间
    const char* file;               // 分配文件
    int line;                       // 分配行号
    const char* function;           // 分配函数
    size_t call_stack_depth;        // 调用栈深度
    void* call_stack[MAX_CALL_STACK_DEPTH]; // 调用栈
    size_t guard_front;             // 前保护页大小
    size_t guard_back;              // 后保护页大小
    unsigned char data[];           // 数据开始
} memory_block_t;

// 内存池块
typedef struct pool_block {
    struct pool_block* next;
    bool is_free;
    size_t index;
    unsigned char data[];
} pool_block_t;

// 内存池
struct mem_pool_t {
    void* base_address;             // 池基地址
    size_t total_size;              // 总大小
    size_t block_size;              // 块大小
    size_t block_count;             // 块数量
    size_t free_count;              // 空闲块数量
    pool_block_t* free_list;        // 空闲链表
    pool_block_t* blocks;           // 块数组
    pthread_mutex_t mutex;          // 互斥锁
    mem_pool_config_t config;       // 配置
    bool is_initialized;            // 是否初始化
    uint32_t magic;                 // 魔数
};

// 内存分配器
struct mem_manager_t {
    // 空闲链表（按大小分组）
    memory_block_t* free_lists[64]; // 64个大小类别
    size_t free_list_sizes[64];     // 每个类别的大小限制
    
    // 已分配块链表
    memory_block_t* allocated_list;
    
    // 统计信息
    mem_stats_t stats;
    
    // 配置
    mem_policy_t policy;
    size_t total_heap_size;
    size_t heap_limit;
    size_t cache_size;
    
    // 回调函数
    mem_error_callback_t error_callback;
    mem_alloc_callback_t alloc_callback;
    mem_free_callback_t free_callback;
    mem_validate_callback_t validate_callback;
    void* error_user_data;
    void* alloc_user_data;
    void* free_user_data;
    void* validate_user_data;
    
    // 线程安全
    pthread_mutex_t mutex;
    bool thread_safe;
    
    // 状态
    bool is_initialized;
    uint32_t magic;
    
    // 内存区域
    void* heap_start;
    void* heap_end;
    size_t page_size;
    
    // 性能优化
    memory_block_t* last_allocated;
    memory_block_t* last_freed;
    size_t allocation_sequence;
};

// 全局内存管理器
static mem_manager_t* g_global_manager = NULL;
static pthread_mutex_t g_global_mutex = PTHREAD_MUTEX_INITIALIZER;

// ============ 内部函数声明 ============

static memory_block_t* find_free_block(mem_manager_t* manager, 
                                       size_t size, 
                                       size_t alignment);
static memory_block_t* split_block(mem_manager_t* manager, 
                                  memory_block_t* block, 
                                  size_t size);
static void merge_free_blocks(mem_manager_t* manager, 
                             memory_block_t* block);
static void add_to_free_list(mem_manager_t* manager, 
                            memory_block_t* block);
static void remove_from_free_list(mem_manager_t* manager, 
                                 memory_block_t* block);
static void add_to_allocated_list(mem_manager_t* manager, 
                                 memory_block_t* block);
static void remove_from_allocated_list(mem_manager_t* manager, 
                                      memory_block_t* block);
static void validate_block(mem_manager_t* manager, 
                          memory_block_t* block);
static void update_statistics_alloc(mem_manager_t* manager, 
                                   size_t size);
static void update_statistics_free(mem_manager_t* manager, 
                                  size_t size);
static void call_error_callback(mem_manager_t* manager, 
                               mem_error_t error, 
                               const char* message);
static void call_alloc_callback(mem_manager_t* manager, 
                               void* ptr, 
                               size_t size,
                               const char* file, 
                               int line);
static void call_free_callback(mem_manager_t* manager, 
                              void* ptr,
                              const char* file, 
                              int line);
static bool call_validate_callback(mem_manager_t* manager, 
                                  void* ptr, 
                                  size_t size);
static size_t calculate_fragmentation(mem_manager_t* manager);
static size_t align_size(size_t size, size_t alignment);
static size_t get_free_list_index(size_t size);
static void collect_call_stack(void** stack, size_t* depth);
static void* internal_alloc(mem_manager_t* manager, 
                           size_t size, 
                           size_t alignment,
                           const char* file, 
                           int line,
                           const char* function);
static void internal_free(mem_manager_t* manager, 
                         void* ptr,
                         const char* file, 
                         int line,
                         const char* function);
static void* internal_realloc(mem_manager_t* manager, 
                             void* ptr, 
                             size_t new_size,
                             const char* file, 
                             int line,
                             const char* function);

// ============ 工具函数实现 ============

const char* mem_error_string(mem_error_t error) {
    static const char* error_strings[] = {
        "Success",
        "Null pointer",
        "Out of memory",
        "Invalid size",
        "Double free",
        "Corrupted memory block",
        "Uninitialized memory manager",
        "Already initialized",
        "Invalid alignment",
        "Heap corruption detected",
        "Invalid memory pool",
        "Memory pool is full",
        "Memory pool is empty",
        "Invalid argument",
        "System call failed",
        "Not implemented",
        "Internal error"
    };
    
    if (error < 0 || error > MEM_ERROR_INTERNAL) {
        return "Unknown error";
    }
    
    return error_strings[error];
}

size_t mem_page_size(void) {
    static size_t page_size = 0;
    
    if (page_size == 0) {
        page_size = sysconf(_SC_PAGESIZE);
        if (page_size == (size_t)-1) {
            page_size = 4096;
        }
    }
    
    return page_size;
}

size_t mem_align_to_page(size_t size) {
    size_t page_size = mem_page_size();
    return ((size + page_size - 1) / page_size) * page_size;
}

bool mem_is_page_aligned(size_t size) {
    return (size % mem_page_size()) == 0;
}

size_t mem_guard_page_size(void) {
    return GUARD_PAGE_SIZE;
}

// ============ 内存管理器创建和销毁 ============

mem_manager_t* mem_manager_create(mem_policy_t policy,
                                  mem_error_t* error) {
    mem_manager_t* manager = calloc(1, sizeof(mem_manager_t));
    if (!manager) {
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
        return NULL;
    }
    
    // 初始化管理器
    manager->policy = policy;
    manager->total_heap_size = 0;
    manager->heap_limit = 0; // 0表示无限制
    manager->cache_size = 1024 * 1024; // 默认1MB缓存
    
    // 初始化统计信息
    memset(&manager->stats, 0, sizeof(mem_stats_t));
    manager->stats.start_time = time(NULL);
    manager->stats.last_reset_time = manager->stats.start_time;
    
    // 初始化空闲链表大小限制
    // 使用指数增长：16, 32, 64, 128, ..., 4MB
    for (int i = 0; i < 64; i++) {
        manager->free_list_sizes[i] = (size_t)1 << (4 + i);
        if (manager->free_list_sizes[i] > 4 * 1024 * 1024) {
            manager->free_list_sizes[i] = 4 * 1024 * 1024;
        }
        manager->free_lists[i] = NULL;
    }
    
    // 初始化线程安全
    if (pthread_mutex_init(&manager->mutex, NULL) != 0) {
        free(manager);
        if (error) *error = MEM_ERROR_SYSTEM_CALL;
        return NULL;
    }
    manager->thread_safe = true;
    
    // 初始化堆边界
    manager->heap_start = NULL;
    manager->heap_end = NULL;
    manager->page_size = mem_page_size();
    
    // 设置状态
    manager->is_initialized = true;
    manager->magic = MEMORY_MAGIC_NUMBER;
    
    if (error) *error = MEM_SUCCESS;
    return manager;
}

void mem_manager_destroy(mem_manager_t* manager,
                         mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    // 检查魔数
    if (manager->magic != MEMORY_MAGIC_NUMBER) {
        if (error) *error = MEM_ERROR_CORRUPTED_BLOCK;
        return;
    }
    
    // 检测内存泄漏
    mem_leak_info_t* leaks = NULL;
    size_t leak_count = mem_detect_leaks(manager, &leaks, error);
    
    if (leak_count > 0) {
        fprintf(stderr, "Warning: %zu memory leaks detected\n", leak_count);
        for (size_t i = 0; i < leak_count; i++) {
            fprintf(stderr, "Leak %zu: %p (%zu bytes) at %s:%d in %s\n",
                   i + 1, leaks[i].address, leaks[i].size,
                   leaks[i].file ? leaks[i].file : "unknown",
                   leaks[i].line,
                   leaks[i].function ? leaks[i].function : "unknown");
        }
        mem_free_leaks_info(leaks);
    }
    
    // 释放所有分配的内存
    memory_block_t* current = manager->allocated_list;
    while (current) {
        memory_block_t* next = current->next;
        
        // 检查块完整性
        if (current->magic != MEMORY_MAGIC_NUMBER) {
            fprintf(stderr, "Warning: Corrupted block at %p during cleanup\n",
                   current);
        }
        
        // 如果有保护页，需要特殊处理
        if (current->is_guarded) {
            // 取消保护页保护
            void* block_start = (void*)((uintptr_t)current - current->guard_front);
            size_t total_size = BLOCK_HEADER_SIZE + current->size + 
                              current->guard_front + current->guard_back;
            
            if (munmap(block_start, total_size) == -1) {
                fprintf(stderr, "Warning: Failed to unmap guarded block at %p\n",
                       block_start);
            }
        } else {
            free(current);
        }
        
        current = next;
    }
    
    // 清理管理器
    pthread_mutex_destroy(&manager->mutex);
    manager->is_initialized = false;
    manager->magic = MEMORY_FREE_MAGIC;
    
    // 如果这是全局管理器，清除引用
    if (manager == g_global_manager) {
        pthread_mutex_lock(&g_global_mutex);
        g_global_manager = NULL;
        pthread_mutex_unlock(&g_global_mutex);
    }
    
    free(manager);
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_global_manager(mem_manager_t* manager) {
    pthread_mutex_lock(&g_global_mutex);
    g_global_manager = manager;
    pthread_mutex_unlock(&g_global_mutex);
}

mem_manager_t* mem_get_global_manager(void) {
    pthread_mutex_lock(&g_global_mutex);
    mem_manager_t* manager = g_global_manager;
    pthread_mutex_unlock(&g_global_mutex);
    return manager;
}

// ============ 配置管理 ============

void mem_set_policy(mem_manager_t* manager, 
                   mem_policy_t policy,
                   mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->policy = policy;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_error_callback(mem_manager_t* manager,
                           mem_error_callback_t callback,
                           void* user_data,
                           mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->error_callback = callback;
    manager->error_user_data = user_data;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_alloc_callback(mem_manager_t* manager,
                           mem_alloc_callback_t callback,
                           void* user_data,
                           mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->alloc_callback = callback;
    manager->alloc_user_data = user_data;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_free_callback(mem_manager_t* manager,
                          mem_free_callback_t callback,
                          void* user_data,
                          mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->free_callback = callback;
    manager->free_user_data = user_data;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_validate_callback(mem_manager_t* manager,
                              mem_validate_callback_t callback,
                              void* user_data,
                              mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->validate_callback = callback;
    manager->validate_user_data = user_data;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

// ============ 内存池实现 ============

mem_pool_t* mem_pool_create(const mem_pool_config_t* config,
                           mem_error_t* error) {
    if (!config) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    // 验证配置
    if (config->block_size == 0) {
        if (error) *error = MEM_ERROR_INVALID_SIZE;
        return NULL;
    }
    
    if (config->block_count == 0) {
        if (error) *error = MEM_ERROR_INVALID_SIZE;
        return NULL;
    }
    
    // 对齐必须是2的幂
    if (config->alignment != 0 && 
        (config->alignment & (config->alignment - 1)) != 0) {
        if (error) *error = MEM_ERROR_INVALID_ALIGNMENT;
        return NULL;
    }
    
    // 创建池结构
    mem_pool_t* pool = calloc(1, sizeof(mem_pool_t));
    if (!pool) {
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
        return NULL;
    }
    
    // 复制配置
    memcpy(&pool->config, config, sizeof(mem_pool_config_t));
    
    // 计算总大小
    size_t block_actual_size = config->block_size;
    if (config->alignment > 0) {
        block_actual_size = align_size(block_actual_size, config->alignment);
    }
    
    size_t total_size = config->block_count * (sizeof(pool_block_t) + block_actual_size);
    
    // 对齐到页面大小
    total_size = mem_align_to_page(total_size);
    
    // 分配内存
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (config->guard_pages) {
        // 为保护页增加空间
        total_size += 2 * GUARD_PAGE_SIZE;
        pool->base_address = mmap(NULL, total_size, 
                                 PROT_READ | PROT_WRITE,
                                 flags, -1, 0);
        
        if (pool->base_address == MAP_FAILED) {
            free(pool);
            if (error) *error = MEM_ERROR_SYSTEM_CALL;
            return NULL;
        }
        
        // 设置保护页
        if (mprotect(pool->base_address, GUARD_PAGE_SIZE, PROT_NONE) == -1 ||
            mprotect((char*)pool->base_address + total_size - GUARD_PAGE_SIZE, 
                    GUARD_PAGE_SIZE, PROT_NONE) == -1) {
            munmap(pool->base_address, total_size);
            free(pool);
            if (error) *error = MEM_ERROR_SYSTEM_CALL;
            return NULL;
        }
        
        // 调整可用地址
        pool->base_address = (char*)pool->base_address + GUARD_PAGE_SIZE;
        total_size -= 2 * GUARD_PAGE_SIZE;
    } else {
        pool->base_address = mmap(NULL, total_size,
                                 PROT_READ | PROT_WRITE,
                                 flags, -1, 0);
        if (pool->base_address == MAP_FAILED) {
            free(pool);
            if (error) *error = MEM_ERROR_SYSTEM_CALL;
            return NULL;
        }
    }
    
    // 初始化池
    pool->total_size = total_size;
    pool->block_size = block_actual_size;
    pool->block_count = config->block_count;
    pool->free_count = config->block_count;
    pool->free_list = NULL;
    pool->is_initialized = true;
    pool->magic = MEMORY_MAGIC_NUMBER;
    
    // 初始化块数组
    pool->blocks = (pool_block_t*)pool->base_address;
    
    // 构建空闲链表
    for (size_t i = 0; i < config->block_count; i++) {
        pool_block_t* block = &pool->blocks[i];
        block->is_free = true;
        block->index = i;
        block->next = pool->free_list;
        pool->free_list = block;
    }
    
    // 初始化互斥锁
    if (config->thread_safe) {
        if (pthread_mutex_init(&pool->mutex, NULL) != 0) {
            if (config->guard_pages) {
                munmap((char*)pool->base_address - GUARD_PAGE_SIZE, 
                      total_size + 2 * GUARD_PAGE_SIZE);
            } else {
                munmap(pool->base_address, total_size);
            }
            free(pool);
            if (error) *error = MEM_ERROR_SYSTEM_CALL;
            return NULL;
        }
    }
    
    // 如果需要，清零内存
    if (config->zero_on_alloc) {
        memset(pool->base_address, 0, total_size);
    }
    
    if (error) *error = MEM_SUCCESS;
    return pool;
}

void mem_pool_destroy(mem_pool_t* pool,
                     mem_error_t* error) {
    if (!pool) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!pool->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (pool->magic != MEMORY_MAGIC_NUMBER) {
        if (error) *error = MEM_ERROR_CORRUPTED_BLOCK;
        return;
    }
    
    // 检查是否还有未释放的块
    if (pool->free_count != pool->block_count) {
        fprintf(stderr, "Warning: Memory pool destroyed with %zu blocks still in use\n",
               pool->block_count - pool->free_count);
    }
    
    // 销毁互斥锁
    if (pool->config.thread_safe) {
        pthread_mutex_destroy(&pool->mutex);
    }
    
    // 释放内存
    void* unmap_address = pool->base_address;
    size_t unmap_size = pool->total_size;
    
    if (pool->config.guard_pages) {
        unmap_address = (char*)pool->base_address - GUARD_PAGE_SIZE;
        unmap_size += 2 * GUARD_PAGE_SIZE;
    }
    
    if (munmap(unmap_address, unmap_size) == -1) {
        fprintf(stderr, "Warning: Failed to unmap pool memory\n");
    }
    
    // 清理池结构
    pool->is_initialized = false;
    pool->magic = MEMORY_FREE_MAGIC;
    free(pool);
    
    if (error) *error = MEM_SUCCESS;
}

void* mem_pool_alloc(mem_pool_t* pool,
                    size_t size,
                    const char* file,
                    int line,
                    mem_error_t* error) {
    if (!pool) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    if (!pool->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return NULL;
    }
    
    if (size > pool->block_size) {
        if (error) *error = MEM_ERROR_INVALID_SIZE;
        return NULL;
    }
    
    // 线程安全锁定
    if (pool->config.thread_safe) {
        pthread_mutex_lock(&pool->mutex);
    }
    
    // 检查池是否已满
    if (pool->free_count == 0) {
        if (pool->config.can_grow) {
            // 池增长逻辑（简化实现）
            size_t new_block_count = pool->block_count + pool->config.grow_increment;
            size_t new_total_size = new_block_count * 
                                   (sizeof(pool_block_t) + pool->block_size);
            
            // 重新映射内存（实际实现需要更复杂的逻辑）
            // 这里简化处理，返回错误
            if (pool->config.thread_safe) {
                pthread_mutex_unlock(&pool->mutex);
            }
            if (error) *error = MEM_ERROR_POOL_FULL;
            return NULL;
        } else {
            if (pool->config.thread_safe) {
                pthread_mutex_unlock(&pool->mutex);
            }
            if (error) *error = MEM_ERROR_POOL_FULL;
            return NULL;
        }
    }
    
    // 从空闲链表获取块
    pool_block_t* block = pool->free_list;
    if (!block) {
        if (pool->config.thread_safe) {
            pthread_mutex_unlock(&pool->mutex);
        }
        if (error) *error = MEM_ERROR_POOL_EMPTY;
        return NULL;
    }
    
    // 从空闲链表移除
    pool->free_list = block->next;
    block->is_free = false;
    pool->free_count--;
    
    // 如果需要，清零内存
    if (pool->config.zero_on_alloc) {
        memset(block->data, 0, pool->block_size);
    }
    
    if (pool->config.thread_safe) {
        pthread_mutex_unlock(&pool->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return block->data;
}

void mem_pool_free(mem_pool_t* pool,
                  void* ptr,
                  const char* file,
                  int line,
                  mem_error_t* error) {
    if (!pool || !ptr) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!pool->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    // 检查指针是否在池范围内
    if (ptr < pool->base_address || 
        ptr >= (char*)pool->base_address + pool->total_size) {
        if (error) *error = MEM_ERROR_INVALID_POOL;
        return;
    }
    
    // 计算块指针
    uintptr_t offset = (uintptr_t)ptr - (uintptr_t)pool->base_address;
    if (offset % (sizeof(pool_block_t) + pool->block_size) != sizeof(pool_block_t)) {
        if (error) *error = MEM_ERROR_INVALID_POOL;
        return;
    }
    
    size_t index = (offset - sizeof(pool_block_t)) / 
                  (sizeof(pool_block_t) + pool->block_size);
    
    if (index >= pool->block_count) {
        if (error) *error = MEM_ERROR_INVALID_POOL;
        return;
    }
    
    pool_block_t* block = &pool->blocks[index];
    
    // 线程安全锁定
    if (pool->config.thread_safe) {
        pthread_mutex_lock(&pool->mutex);
    }
    
    // 检查是否已经释放
    if (block->is_free) {
        if (pool->config.thread_safe) {
            pthread_mutex_unlock(&pool->mutex);
        }
        if (error) *error = MEM_ERROR_DOUBLE_FREE;
        return;
    }
    
    // 标记为空闲
    block->is_free = true;
    
    // 如果需要，清零内存
    if (pool->config.zero_on_free) {
        memset(block->data, 0, pool->block_size);
    }
    
    // 添加到空闲链表
    block->next = pool->free_list;
    pool->free_list = block;
    pool->free_count++;
    
    if (pool->config.thread_safe) {
        pthread_mutex_unlock(&pool->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_pool_reset(mem_pool_t* pool,
                   bool zero_memory,
                   mem_error_t* error) {
    if (!pool) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!pool->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    // 线程安全锁定
    if (pool->config.thread_safe) {
        pthread_mutex_lock(&pool->mutex);
    }
    
    // 重置所有块为空闲
    pool->free_list = NULL;
    pool->free_count = pool->block_count;
    
    for (size_t i = 0; i < pool->block_count; i++) {
        pool_block_t* block = &pool->blocks[i];
        block->is_free = true;
        block->next = pool->free_list;
        pool->free_list = block;
    }
    
    // 如果需要，清零整个池
    if (zero_memory) {
        memset(pool->base_address, 0, pool->total_size);
    }
    
    if (pool->config.thread_safe) {
        pthread_mutex_unlock(&pool->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

// ============ 核心分配函数实现 ============

static size_t align_size(size_t size, size_t alignment) {
    if (alignment == 0) {
        alignment = sizeof(void*);
    }
    
    // 确保对齐是2的幂
    assert((alignment & (alignment - 1)) == 0);
    
    return ((size + alignment - 1) / alignment) * alignment;
}

static size_t get_free_list_index(size_t size) {
    for (int i = 0; i < 64; i++) {
        if (size <= (1 << (4 + i))) {
            return i;
        }
    }
    return 63;
}

static void* internal_alloc(mem_manager_t* manager, 
                           size_t size, 
                           size_t alignment,
                           const char* file, 
                           int line,
                           const char* function) {
    if (size == 0) {
        return NULL;
    }
    
    // 对齐处理
    if (alignment == 0) {
        alignment = sizeof(void*);
    }
    
    // 验证对齐
    if ((alignment & (alignment - 1)) != 0) {
        call_error_callback(manager, MEM_ERROR_INVALID_ALIGNMENT,
                          "Alignment must be power of two");
        return NULL;
    }
    
    if (alignment > MAX_ALIGNMENT) {
        call_error_callback(manager, MEM_ERROR_INVALID_ALIGNMENT,
                          "Alignment too large");
        return NULL;
    }
    
    // 计算总大小（包括头部和对齐填充）
    size_t total_size = BLOCK_HEADER_SIZE + size + alignment - 1;
    
    // 检查内存限制
    if (manager->heap_limit > 0 && 
        manager->stats.current_used + total_size > manager->heap_limit) {
        call_error_callback(manager, MEM_ERROR_OUT_OF_MEMORY,
                          "Memory limit exceeded");
        return NULL;
    }
    
    // 线程安全锁定
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 查找空闲块
    memory_block_t* block = find_free_block(manager, size, alignment);
    
    if (!block) {
        // 分配新内存
        block = (memory_block_t*)malloc(total_size);
        if (!block) {
            if (manager->thread_safe) {
                pthread_mutex_unlock(&manager->mutex);
            }
            call_error_callback(manager, MEM_ERROR_OUT_OF_MEMORY,
                              "System malloc failed");
            return NULL;
        }
        
        // 初始化块
        block->size = size;
        block->actual_size = total_size;
        block->is_free = false;
        block->magic = MEMORY_MAGIC_NUMBER;
        block->allocation_time = time(NULL);
        block->file = file;
        block->line = line;
        block->function = function;
        block->is_guarded = false;
        block->guard_front = 0;
        block->guard_back = 0;
        
        // 收集调用栈（如果启用调试）
#ifdef MEMORY_DEBUG
        collect_call_stack(block->call_stack, &block->call_stack_depth);
#else
        block->call_stack_depth = 0;
#endif
        
        // 添加到分配链表
        add_to_allocated_list(manager, block);
        
        // 更新统计
        update_statistics_alloc(manager, total_size);
    } else {
        // 分割块（如果需要）
        if (block->size > size + BLOCK_HEADER_SIZE + MIN_ALLOC_SIZE) {
            block = split_block(manager, block, size);
        }
        
        // 标记为已使用
        block->is_free = false;
        block->allocation_time = time(NULL);
        block->file = file;
        block->line = line;
        block->function = function;
        
        // 从空闲链表移除
        remove_from_free_list(manager, block);
    }
    
    // 计算对齐地址
    uintptr_t data_start = (uintptr_t)block->data;
    uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
    
    // 存储对齐偏移（用于释放时找到块头）
    size_t offset = aligned_start - data_start;
    if (offset > 0) {
        *((size_t*)(aligned_start - sizeof(size_t))) = offset;
    }
    
    // 线程安全解锁
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    // 调用分配回调
    call_alloc_callback(manager, (void*)aligned_start, size, file, line);
    
    // 清零内存（如果配置了）
    // 注意：实际应该根据配置决定
    
    return (void*)aligned_start;
}

static void internal_free(mem_manager_t* manager, 
                         void* ptr,
                         const char* file, 
                         int line,
                         const char* function) {
    if (!ptr) {
        return;
    }
    
    // 线程安全锁定
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 找到块头
    memory_block_t* block = NULL;
    uintptr_t aligned_start = (uintptr_t)ptr;
    
    // 检查是否有对齐偏移
    size_t* offset_ptr = (size_t*)(aligned_start - sizeof(size_t));
    if (aligned_start > sizeof(size_t) && 
        *offset_ptr < alignment) {
        // 有对齐偏移
        block = (memory_block_t*)(aligned_start - *offset_ptr - BLOCK_HEADER_SIZE);
    } else {
        // 没有对齐偏移
        block = (memory_block_t*)(aligned_start - BLOCK_HEADER_SIZE);
    }
    
    // 验证块
    validate_block(manager, block);
    
    if (block->is_free) {
        call_error_callback(manager, MEM_ERROR_DOUBLE_FREE,
                          "Double free detected");
        if (manager->thread_safe) {
            pthread_mutex_unlock(&manager->mutex);
        }
        return;
    }
    
    // 标记为已释放
    block->is_free = true;
    block->magic = MEMORY_FREE_MAGIC;
    
    // 更新统计
    update_statistics_free(manager, block->actual_size);
    
    // 合并相邻空闲块
    merge_free_blocks(manager, block);
    
    // 添加到空闲链表
    add_to_free_list(manager, block);
    
    // 线程安全解锁
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    // 调用释放回调
    call_free_callback(manager, ptr, file, line);
}

static void* internal_realloc(mem_manager_t* manager, 
                             void* ptr, 
                             size_t new_size,
                             const char* file, 
                             int line,
                             const char* function) {
    if (!ptr) {
        return internal_alloc(manager, new_size, 0, file, line, function);
    }
    
    if (new_size == 0) {
        internal_free(manager, ptr, file, line, function);
        return NULL;
    }
    
    // 线程安全锁定
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 找到块头
    memory_block_t* block = (memory_block_t*)((uintptr_t)ptr - BLOCK_HEADER_SIZE);
    
    // 验证块
    validate_block(manager, block);
    
    // 如果新大小小于等于当前大小，可以直接使用
    if (new_size <= block->size) {
        // 可以尝试分割块
        if (block->size > new_size + BLOCK_HEADER_SIZE + MIN_ALLOC_SIZE) {
            memory_block_t* new_block = split_block(manager, block, new_size);
            if (new_block != block) {
                // 分割后，新块是空闲的，添加到空闲链表
                add_to_free_list(manager, new_block);
            }
        }
        
        if (manager->thread_safe) {
            pthread_mutex_unlock(&manager->mutex);
        }
        return ptr;
    }
    
    // 需要重新分配
    void* new_ptr = internal_alloc(manager, new_size, 0, file, line, function);
    if (!new_ptr) {
        if (manager->thread_safe) {
            pthread_mutex_unlock(&manager->mutex);
        }
        return NULL;
    }
    
    // 复制数据
    memcpy(new_ptr, ptr, block->size);
    
    // 释放旧内存
    internal_free(manager, ptr, file, line, function);
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    return new_ptr;
}

void* mem_alloc_debug(mem_manager_t* manager,
                     size_t size,
                     size_t alignment,
                     const char* file,
                     int line,
                     const char* function,
                     mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return NULL;
    }
    
    void* ptr = internal_alloc(manager, size, alignment, file, line, function);
    
    if (ptr) {
        if (error) *error = MEM_SUCCESS;
    } else {
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
    }
    
    return ptr;
}

void* mem_aligned_alloc_debug(mem_manager_t* manager,
                             size_t size,
                             size_t alignment,
                             const char* file,
                             int line,
                             const char* function,
                             mem_error_t* error) {
    return mem_alloc_debug(manager, size, alignment, file, line, function, error);
}

void* mem_calloc_debug(mem_manager_t* manager,
                      size_t num,
                      size_t size,
                      const char* file,
                      int line,
                      const char* function,
                      mem_error_t* error) {
    size_t total_size = num * size;
    
    // 检查溢出
    if (size != 0 && total_size / size != num) {
        if (error) *error = MEM_ERROR_INVALID_SIZE;
        return NULL;
    }
    
    void* ptr = mem_alloc_debug(manager, total_size, 0, file, line, function, error);
    if (ptr) {
        memset(ptr, 0, total_size);
    }
    
    return ptr;
}

void* mem_realloc_debug(mem_manager_t* manager,
                       void* ptr,
                       size_t new_size,
                       const char* file,
                       int line,
                       const char* function,
                       mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return NULL;
    }
    
    void* new_ptr = internal_realloc(manager, ptr, new_size, file, line, function);
    
    if (new_ptr || new_size == 0) {
        if (error) *error = MEM_SUCCESS;
    } else {
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
    }
    
    return new_ptr;
}

void mem_free_debug(mem_manager_t* manager,
                   void* ptr,
                   const char* file,
                   int line,
                   const char* function,
                   mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    internal_free(manager, ptr, file, line, function);
    
    if (error) *error = MEM_SUCCESS;
}

// ============ 内部辅助函数 ============

static memory_block_t* find_free_block(mem_manager_t* manager, 
                                       size_t size, 
                                       size_t alignment) {
    size_t index = get_free_list_index(size);
    
    // 根据策略查找
    switch (manager->policy) {
        case MEM_POLICY_FIRST_FIT:
            for (int i = index; i < 64; i++) {
                memory_block_t* current = manager->free_lists[i];
                while (current) {
                    if (current->size >= size) {
                        // 检查对齐
                        uintptr_t data_start = (uintptr_t)current->data;
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        size_t required_size = size + (aligned_start - data_start);
                        
                        if (current->size >= required_size) {
                            return current;
                        }
                    }
                    current = current->next;
                }
            }
            break;
            
        case MEM_POLICY_BEST_FIT:
            memory_block_t* best = NULL;
            size_t best_size = SIZE_MAX;
            
            for (int i = index; i < 64; i++) {
                memory_block_t* current = manager->free_lists[i];
                while (current) {
                    if (current->size >= size && current->size < best_size) {
                        // 检查对齐
                        uintptr_t data_start = (uintptr_t)current->data;
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        size_t required_size = size + (aligned_start - data_start);
                        
                        if (current->size >= required_size) {
                            best = current;
                            best_size = current->size;
                        }
                    }
                    current = current->next;
                }
            }
            return best;
            
        case MEM_POLICY_WORST_FIT:
            memory_block_t* worst = NULL;
            size_t worst_size = 0;
            
            for (int i = 63; i >= index; i--) {
                memory_block_t* current = manager->free_lists[i];
                while (current) {
                    if (current->size >= size && current->size > worst_size) {
                        // 检查对齐
                        uintptr_t data_start = (uintptr_t)current->data;
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        size_t required_size = size + (aligned_start - data_start);
                        
                        if (current->size >= required_size) {
                            worst = current;
                            worst_size = current->size;
                        }
                    }
                    current = current->next;
                }
            }
            return worst;
            
        case MEM_POLICY_NEXT_FIT:
            // 从上次分配的位置开始查找
            static __thread memory_block_t* last_allocated = NULL;
            if (!last_allocated) {
                last_allocated = manager->allocated_list;
            }
            
            // 简化实现：从上次位置开始线性查找
            memory_block_t* current = last_allocated;
            while (current) {
                if (current->is_free && current->size >= size) {
                    // 检查对齐
                    uintptr_t data_start = (uintptr_t)current->data;
                    uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                    size_t required_size = size + (aligned_start - data_start);
                    
                    if (current->size >= required_size) {
                        last_allocated = current;
                        return current;
                    }
                }
                current = current->next;
                if (!current) {
                    current = manager->allocated_list; // 循环查找
                }
            }
            break;
            
        case MEM_POLICY_SEGREGATED_FIT:
            // 已经在按大小分类的链表中查找
            memory_block_t* seg_current = manager->free_lists[index];
            while (seg_current) {
                if (seg_current->size >= size) {
                    // 检查对齐
                    uintptr_t data_start = (uintptr_t)seg_current->data;
                    uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                    size_t required_size = size + (aligned_start - data_start);
                    
                    if (seg_current->size >= required_size) {
                        return seg_current;
                    }
                }
                seg_current = seg_current->next;
            }
            break;
    }
    
    return NULL;
}

static memory_block_t* split_block(mem_manager_t* manager, 
                                  memory_block_t* block, 
                                  size_t size) {
    // 计算分割后新块的大小
    size_t remaining_size = block->size - size - BLOCK_HEADER_SIZE;
    
    if (remaining_size < MIN_ALLOC_SIZE) {
        // 剩余空间太小，不分割
        return block;
    }
    
    // 创建新块
    memory_block_t* new_block = (memory_block_t*)((uintptr_t)block->data + size);
    
    // 初始化新块
    new_block->size = remaining_size;
    new_block->actual_size = remaining_size + BLOCK_HEADER_SIZE;
    new_block->is_free = true;
    new_block->magic = MEMORY_MAGIC_NUMBER;
    new_block->allocation_time = 0;
    new_block->file = NULL;
    new_block->line = 0;
    new_block->function = NULL;
    new_block->is_guarded = block->is_guarded;
    new_block->guard_front = 0;
    new_block->guard_back = block->guard_back;
    new_block->call_stack_depth = 0;
    
    // 调整原块大小
    block->size = size;
    block->actual_size = size + BLOCK_HEADER_SIZE;
    
    // 更新原块的保护页大小
    if (block->is_guarded) {
        block->guard_back = 0;
        new_block->guard_front = 0;
    }
    
    // 设置链表关系
    new_block->next = block->next;
    new_block->prev = block;
    
    if (block->next) {
        block->next->prev = new_block;
    }
    block->next = new_block;
    
    return block;
}

static void merge_free_blocks(mem_manager_t* manager, 
                             memory_block_t* block) {
    // 向后合并
    memory_block_t* next_block = block->next;
    while (next_block && next_block->is_free) {
        // 验证下一个块
        if (next_block->magic != MEMORY_MAGIC_NUMBER &&
            next_block->magic != MEMORY_FREE_MAGIC) {
            break;
        }
        
        // 合并
        block->size += BLOCK_HEADER_SIZE + next_block->size;
        block->actual_size = BLOCK_HEADER_SIZE + block->size;
        
        // 更新链表
        block->next = next_block->next;
        if (next_block->next) {
            next_block->next->prev = block;
        }
        
        // 从空闲链表移除下一个块
        remove_from_free_list(manager, next_block);
        
        next_block = block->next;
    }
    
    // 向前合并
    memory_block_t* prev_block = block->prev;
    while (prev_block && prev_block->is_free) {
        // 验证前一个块
        if (prev_block->magic != MEMORY_MAGIC_NUMBER &&
            prev_block->magic != MEMORY_FREE_MAGIC) {
            break;
        }
        
        // 合并到前一个块
        prev_block->size += BLOCK_HEADER_SIZE + block->size;
        prev_block->actual_size = BLOCK_HEADER_SIZE + prev_block->size;
        
        // 更新链表
        prev_block->next = block->next;
        if (block->next) {
            block->next->prev = prev_block;
        }
        
        // 从空闲链表移除当前块
        remove_from_free_list(manager, block);
        
        block = prev_block;
        prev_block = block->prev;
    }
}

static void add_to_free_list(mem_manager_t* manager, 
                            memory_block_t* block) {
    size_t index = get_free_list_index(block->size);
    
    // 插入到链表头部
    block->next = manager->free_lists[index];
    if (manager->free_lists[index]) {
        manager->free_lists[index]->prev = block;
    }
    manager->free_lists[index] = block;
    block->prev = NULL;
}

static void remove_from_free_list(mem_manager_t* manager, 
                                 memory_block_t* block) {
    if (block->prev) {
        block->prev->next = block->next;
    } else {
        // 是链表头
        size_t index = get_free_list_index(block->size);
        if (manager->free_lists[index] == block) {
            manager->free_lists[index] = block->next;
        }
    }
    
    if (block->next) {
        block->next->prev = block->prev;
    }
    
    block->prev = NULL;
    block->next = NULL;
}

static void add_to_allocated_list(mem_manager_t* manager, 
                                 memory_block_t* block) {
    block->next = manager->allocated_list;
    block->prev = NULL;
    
    if (manager->allocated_list) {
        manager->allocated_list->prev = block;
    }
    
    manager->allocated_list = block;
}

static void remove_from_allocated_list(mem_manager_t* manager, 
                                      memory_block_t* block) {
    if (block->prev) {
        block->prev->next = block->next;
    } else {
        // 是链表头
        if (manager->allocated_list == block) {
            manager->allocated_list = block->next;
        }
    }
    
    if (block->next) {
        block->next->prev = block->prev;
    }
    
    block->prev = NULL;
    block->next = NULL;
}

static void validate_block(mem_manager_t* manager, 
                          memory_block_t* block) {
    if (!block) {
        call_error_callback(manager, MEM_ERROR_NULL_POINTER,
                          "Null block pointer");
        return;
    }
    
    // 检查魔数
    if (block->magic != MEMORY_MAGIC_NUMBER &&
        block->magic != MEMORY_FREE_MAGIC) {
        call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                          "Block magic number corrupted");
    }
    
    // 调用验证回调
    if (manager->validate_callback) {
        if (!manager->validate_callback(block, block->size, 
                                       manager->validate_user_data)) {
            call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                              "Block validation failed");
        }
    }
}

static void update_statistics_alloc(mem_manager_t* manager, 
                                   size_t size) {
    manager->stats.total_allocated += size;
    manager->stats.current_used += size;
    manager->stats.allocation_count++;
    
    if (manager->stats.current_used > manager->stats.peak_used) {
        manager->stats.peak_used = manager->stats.current_used;
    }
    
    // 更新碎片率
    manager->stats.fragmentation = calculate_fragmentation(manager);
    
    // 更新管理开销
    manager->stats.overhead_bytes += BLOCK_HEADER_SIZE;
}

static void update_statistics_free(mem_manager_t* manager, 
                                  size_t size) {
    manager->stats.total_freed += size;
    manager->stats.current_used -= size;
    manager->stats.free_count++;
    
    // 更新碎片率
    manager->stats.fragmentation = calculate_fragmentation(manager);
    
    // 更新管理开销
    manager->stats.overhead_bytes -= BLOCK_HEADER_SIZE;
}

static size_t calculate_fragmentation(mem_manager_t* manager) {
    size_t free_memory = 0;
    size_t largest_free_block = 0;
    
    for (int i = 0; i < 64; i++) {
        memory_block_t* current = manager->free_lists[i];
        while (current) {
            free_memory += current->size;
            if (current->size > largest_free_block) {
                largest_free_block = current->size;
            }
            current = current->next;
        }
    }
    
    if (free_memory == 0) {
        return 0;
    }
    
    // 碎片率 = (1 - 最大空闲块 / 总空闲内存) * 100
    return 100 - (largest_free_block * 100 / free_memory);
}

static void call_error_callback(mem_manager_t* manager, 
                               mem_error_t error, 
                               const char* message) {
    manager->stats.failed_allocations++;
    
    if (manager->error_callback) {
        manager->error_callback(error, message, manager->error_user_data);
    }
}

static void call_alloc_callback(mem_manager_t* manager, 
                               void* ptr, 
                               size_t size,
                               const char* file, 
                               int line) {
    if (manager->alloc_callback) {
        manager->alloc_callback(ptr, size, file, line, manager->alloc_user_data);
    }
}

static void call_free_callback(mem_manager_t* manager, 
                              void* ptr,
                              const char* file, 
                              int line) {
    if (manager->free_callback) {
        manager->free_callback(ptr, file, line, manager->free_user_data);
    }
}

static bool call_validate_callback(mem_manager_t* manager, 
                                  void* ptr, 
                                  size_t size) {
    if (manager->validate_callback) {
        return manager->validate_callback(ptr, size, manager->validate_user_data);
    }
    return true;
}

static void collect_call_stack(void** stack, size_t* depth) {
#ifdef MEMORY_DEBUG
    *depth = backtrace(stack, MAX_CALL_STACK_DEPTH);
#else
    *depth = 0;
#endif
}

// ============ 统计和监控 ============

void mem_get_stats(mem_manager_t* manager,
                  mem_stats_t* stats,
                  mem_error_t* error) {
    if (!manager || !stats) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    memcpy(stats, &manager->stats, sizeof(mem_stats_t));
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_reset_stats(mem_manager_t* manager,
                    mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    memset(&manager->stats, 0, sizeof(mem_stats_t));
    manager->stats.start_time = time(NULL);
    manager->stats.last_reset_time = manager->stats.start_time;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

size_t mem_get_allocations(mem_manager_t* manager,
                          mem_block_info_t** blocks,
                          mem_error_t* error) {
    if (!manager || !blocks) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return 0;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 计算分配块数量
    size_t count = 0;
    memory_block_t* current = manager->allocated_list;
    while (current) {
        if (!current->is_free) {
            count++;
        }
        current = current->next;
    }
    
    // 分配数组
    *blocks = calloc(count, sizeof(mem_block_info_t));
    if (!*blocks) {
        if (manager->thread_safe) {
            pthread_mutex_unlock(&manager->mutex);
        }
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
        return 0;
    }
    
    // 填充信息
    current = manager->allocated_list;
    size_t index = 0;
    while (current && index < count) {
        if (!current->is_free) {
            mem_block_info_t* info = &(*blocks)[index];
            
            info->address = current->data;
            info->size = current->size;
            info->actual_size = current->actual_size;
            info->alignment = 0; // 需要计算
            info->allocation_time = current->allocation_time;
            info->file = current->file;
            info->line = current->line;
            info->function = current->function;
            info->magic_number = current->magic;
            info->is_freed = current->is_free;
            
            index++;
        }
        current = current->next;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return count;
}

void mem_free_allocations_info(mem_block_info_t* blocks) {
    free(blocks);
}

size_t mem_detect_leaks(mem_manager_t* manager,
                       mem_leak_info_t** leaks,
                       mem_error_t* error) {
    if (!manager || !leaks) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return 0;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 计算泄漏数量
    size_t count = 0;
    memory_block_t* current = manager->allocated_list;
    while (current) {
        if (!current->is_free) {
            count++;
        }
        current = current->next;
    }
    
    // 分配数组
    *leaks = calloc(count, sizeof(mem_leak_info_t));
    if (!*leaks) {
        if (manager->thread_safe) {
            pthread_mutex_unlock(&manager->mutex);
        }
        if (error) *error = MEM_ERROR_OUT_OF_MEMORY;
        return 0;
    }
    
    // 填充泄漏信息
    current = manager->allocated_list;
    size_t index = 0;
    while (current && index < count) {
        if (!current->is_free) {
            mem_leak_info_t* leak = &(*leaks)[index];
            
            leak->address = current->data;
            leak->size = current->size;
            leak->allocation_time = current->allocation_time;
            leak->file = current->file;
            leak->line = current->line;
            leak->function = current->function;
            
            // 复制调用栈
            leak->call_stack_size = current->call_stack_depth;
            for (size_t i = 0; i < current->call_stack_depth && i < 32; i++) {
                leak->call_stack[i] = current->call_stack[i];
            }
            
            index++;
        }
        current = current->next;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return count;
}

void mem_free_leaks_info(mem_leak_info_t* leaks) {
    free(leaks);
}

bool mem_validate_heap(mem_manager_t* manager,
                      mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return false;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return false;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    bool valid = true;
    
    // 检查所有块
    memory_block_t* current = manager->allocated_list;
    while (current) {
        if (current->magic != MEMORY_MAGIC_NUMBER &&
            current->magic != MEMORY_FREE_MAGIC) {
            call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                              "Invalid magic number");
            valid = false;
        }
        
        // 检查大小一致性
        if (current->actual_size != BLOCK_HEADER_SIZE + current->size) {
            call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                              "Size mismatch");
            valid = false;
        }
        
        current = current->next;
    }
    
    // 检查空闲链表
    for (int i = 0; i < 64; i++) {
        memory_block_t* free_block = manager->free_lists[i];
        while (free_block) {
            if (!free_block->is_free) {
                call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                                  "Non-free block in free list");
                valid = false;
            }
            
            if (free_block->magic != MEMORY_MAGIC_NUMBER &&
                free_block->magic != MEMORY_FREE_MAGIC) {
                call_error_callback(manager, MEM_ERROR_CORRUPTED_BLOCK,
                                  "Invalid magic in free list");
                valid = false;
            }
            
            free_block = free_block->next;
        }
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = valid ? MEM_SUCCESS : MEM_ERROR_HEAP_CORRUPTION;
    return valid;
}

bool mem_validate_pointer(mem_manager_t* manager,
                         void* ptr,
                         mem_error_t* error) {
    if (!manager || !ptr) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return false;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return false;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    bool found = false;
    
    // 查找指针
    memory_block_t* current = manager->allocated_list;
    while (current) {
        if (ptr >= current->data && 
            ptr < (void*)((uintptr_t)current->data + current->size)) {
            found = true;
            break;
        }
        current = current->next;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = found ? MEM_SUCCESS : MEM_ERROR_INVALID_ARGUMENT;
    return found;
}

void mem_dump_state(mem_manager_t* manager,
                   const char* filename,
                   mem_error_t* error) {
    if (!manager || !filename) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    FILE* file = fopen(filename, "w");
    if (!file) {
        if (error) *error = MEM_ERROR_SYSTEM_CALL;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 写入头部信息
    fprintf(file, "=== Memory Manager State Dump ===\n");
    fprintf(file, "Time: %s", ctime(&manager->stats.start_time));
    fprintf(file, "Policy: %d\n", manager->policy);
    fprintf(file, "Thread safe: %s\n", manager->thread_safe ? "yes" : "no");
    fprintf(file, "\n");
    
    // 写入统计信息
    fprintf(file, "=== Statistics ===\n");
    fprintf(file, "Total allocated: %zu bytes\n", manager->stats.total_allocated);
    fprintf(file, "Total freed: %zu bytes\n", manager->stats.total_freed);
    fprintf(file, "Current used: %zu bytes\n", manager->stats.current_used);
    fprintf(file, "Peak used: %zu bytes\n", manager->stats.peak_used);
    fprintf(file, "Allocation count: %zu\n", manager->stats.allocation_count);
    fprintf(file, "Free count: %zu\n", manager->stats.free_count);
    fprintf(file, "Failed allocations: %zu\n", manager->stats.failed_allocations);
    fprintf(file, "Fragmentation: %zu%%\n", manager->stats.fragmentation);
    fprintf(file, "Overhead: %zu bytes\n", manager->stats.overhead_bytes);
    fprintf(file, "\n");
    
    // 写入分配块信息
    fprintf(file, "=== Allocated Blocks ===\n");
    memory_block_t* current = manager->allocated_list;
    size_t block_count = 0;
    
    while (current) {
        if (!current->is_free) {
            fprintf(file, "Block %zu:\n", block_count + 1);
            fprintf(file, "  Address: %p\n", current->data);
            fprintf(file, "  Size: %zu bytes\n", current->size);
            fprintf(file, "  Actual size: %zu bytes\n", current->actual_size);
            fprintf(file, "  Allocated at: %s", ctime(&current->allocation_time));
            
            if (current->file && current->function) {
                fprintf(file, "  Location: %s:%d in %s\n", 
                       current->file, current->line, current->function);
            }
            
            fprintf(file, "\n");
            block_count++;
        }
        current = current->next;
    }
    
    if (block_count == 0) {
        fprintf(file, "No allocated blocks\n");
    }
    
    // 写入空闲块信息
    fprintf(file, "=== Free Blocks ===\n");
    size_t free_blocks = 0;
    size_t free_memory = 0;
    
    for (int i = 0; i < 64; i++) {
        memory_block_t* free_block = manager->free_lists[i];
        while (free_block) {
            if (free_block->is_free) {
                free_blocks++;
                free_memory += free_block->size;
            }
            free_block = free_block->next;
        }
    }
    
    fprintf(file, "Free blocks: %zu\n", free_blocks);
    fprintf(file, "Free memory: %zu bytes\n", free_memory);
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    fclose(file);
    
    if (error) *error = MEM_SUCCESS;
}

// ============ 高级特性 ============

void* mem_create_region(size_t size,
                       bool executable,
                       bool writable,
                       bool shared,
                       mem_error_t* error) {
    // 对齐到页面大小
    size = mem_align_to_page(size);
    
    // 设置保护标志
    int prot = 0;
    if (executable) prot |= PROT_EXEC;
    if (writable) prot |= PROT_WRITE;
    prot |= PROT_READ;
    
    // 设置映射标志
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (shared) flags = MAP_SHARED | MAP_ANONYMOUS;
    
    // 创建区域
    void* region = mmap(NULL, size, prot, flags, -1, 0);
    if (region == MAP_FAILED) {
        if (error) *error = MEM_ERROR_SYSTEM_CALL;
        return NULL;
    }
    
    if (error) *error = MEM_SUCCESS;
    return region;
}

void mem_destroy_region(void* region,
                       size_t size,
                       mem_error_t* error) {
    if (!region) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    // 对齐到页面大小
    size = mem_align_to_page(size);
    
    if (munmap(region, size) == -1) {
        if (error) *error = MEM_ERROR_SYSTEM_CALL;
        return;
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_protect_region(void* region,
                       size_t size,
                       bool executable,
                       bool writable,
                       mem_error_t* error) {
    if (!region) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    // 对齐到页面大小
    size = mem_align_to_page(size);
    
    // 设置保护标志
    int prot = 0;
    if (executable) prot |= PROT_EXEC;
    if (writable) prot |= PROT_WRITE;
    prot |= PROT_READ;
    
    if (mprotect(region, size, prot) == -1) {
        if (error) *error = MEM_ERROR_SYSTEM_CALL;
        return;
    }
    
    if (error) *error = MEM_SUCCESS;
}

void* mem_safe_copy(void* dest,
                   const void* src,
                   size_t size,
                   mem_error_t* error) {
    if (!dest || !src) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    // 检查重叠
    if ((dest > src && dest < (const char*)src + size) ||
        (src > dest && src < (char*)dest + size)) {
        // 有重叠，使用memmove
        memmove(dest, src, size);
    } else {
        // 无重叠，使用memcpy
        memcpy(dest, src, size);
    }
    
    if (error) *error = MEM_SUCCESS;
    return dest;
}

void* mem_safe_set(void* dest,
                  int value,
                  size_t size,
                  mem_error_t* error) {
    if (!dest) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return NULL;
    }
    
    memset(dest, value, size);
    
    if (error) *error = MEM_SUCCESS;
    return dest;
}

int mem_safe_cmp(const void* ptr1,
                const void* ptr2,
                size_t size,
                mem_error_t* error) {
    if (!ptr1 || !ptr2) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    int result = memcmp(ptr1, ptr2, size);
    
    if (error) *error = MEM_SUCCESS;
    return result;
}

// ============ 线程安全操作 ============

void mem_lock(mem_manager_t* manager,
             mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (!manager->thread_safe) {
        if (error) *error = MEM_ERROR_NOT_IMPLEMENTED;
        return;
    }
    
    pthread_mutex_lock(&manager->mutex);
    
    if (error) *error = MEM_SUCCESS;
}

void mem_unlock(mem_manager_t* manager,
               mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (!manager->thread_safe) {
        if (error) *error = MEM_ERROR_NOT_IMPLEMENTED;
        return;
    }
    
    pthread_mutex_unlock(&manager->mutex);
    
    if (error) *error = MEM_SUCCESS;
}

// ============ 性能优化 ============

void mem_warmup(mem_manager_t* manager,
               size_t iterations,
               mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    // 预热分配：分配和释放一些内存
    void** buffers = malloc(iterations * sizeof(void*));
    if (buffers) {
        for (size_t i = 0; i < iterations; i++) {
            size_t size = (rand() % 1024) + 64;
            buffers[i] = internal_alloc(manager, size, 0, NULL, 0, NULL);
        }
        
        for (size_t i = 0; i < iterations; i++) {
            if (buffers[i]) {
                internal_free(manager, buffers[i], NULL, 0, NULL);
            }
        }
        
        free(buffers);
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

size_t mem_defragment(mem_manager_t* manager,
                     mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return 0;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    size_t moves = 0;
    
    // 简化碎片整理：合并所有相邻的空闲块
    memory_block_t* current = manager->allocated_list;
    while (current) {
        if (current->is_free) {
            merge_free_blocks(manager, current);
        }
        current = current->next;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return moves;
}

void mem_set_cache_size(mem_manager_t* manager,
                       size_t cache_size,
                       mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->cache_size = cache_size;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

void mem_set_limit(mem_manager_t* manager,
                  size_t limit,
                  mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    manager->heap_limit = limit;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
}

size_t mem_get_current_usage(mem_manager_t* manager,
                            mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return 0;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    size_t usage = manager->stats.current_used;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return usage;
}

size_t mem_get_peak_usage(mem_manager_t* manager,
                         mem_error_t* error) {
    if (!manager) {
        if (error) *error = MEM_ERROR_NULL_POINTER;
        return 0;
    }
    
    if (!manager->is_initialized) {
        if (error) *error = MEM_ERROR_UNINITIALIZED;
        return 0;
    }
    
    if (manager->thread_safe) {
        pthread_mutex_lock(&manager->mutex);
    }
    
    size_t peak = manager->stats.peak_used;
    
    if (manager->thread_safe) {
        pthread_mutex_unlock(&manager->mutex);
    }
    
    if (error) *error = MEM_SUCCESS;
    return peak;
}