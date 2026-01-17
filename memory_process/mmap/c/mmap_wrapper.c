#include "mmap_wrapper.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <assert.h>

// ============ 内部数据结构 ============

struct mmap_handle_t {
    void* addr;                     // 映射地址
    size_t size;                    // 映射大小
    size_t original_size;           // 原始大小
    int fd;                         // 文件描述符
    int prot;                       // 保护标志
    int flags;                      // 映射标志
    bool is_anonymous;              // 是否是匿名映射
    bool is_valid;                  // 句柄是否有效
    bool enable_stats;              // 是否启用统计
    
    // 统计信息
    mmap_stats_t stats;
    struct timeval create_time;
    
    // 线程安全
    pthread_rwlock_t lock;
    
    // 回调函数
    mmap_error_callback_t error_callback;
    mmap_access_callback_t access_callback;
    
    // 文件名（如果不是匿名映射）
    char filename[256];
};

// ============ 全局变量 ============

static pthread_mutex_t g_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool g_initialized = false;
static mmap_stats_t g_global_stats = {0};

// ============ 辅助函数 ============

static size_t get_system_page_size(void) {
    static size_t page_size = 0;
    if (page_size == 0) {
        page_size = sysconf(_SC_PAGESIZE);
        if (page_size == (size_t)-1) {
            page_size = 4096; // 默认值
        }
    }
    return page_size;
}

static void update_statistics(mmap_handle_t* handle, 
                             size_t size, 
                             bool is_write, 
                             double duration_ms) {
    if (!handle || !handle->enable_stats) return;
    
    if (is_write) {
        handle->stats.write_count++;
        handle->stats.used_size += size;
        handle->stats.avg_write_time_ms = 
            (handle->stats.avg_write_time_ms * (handle->stats.write_count - 1) + duration_ms) 
            / handle->stats.write_count;
    } else {
        handle->stats.read_count++;
        handle->stats.avg_read_time_ms = 
            (handle->stats.avg_read_time_ms * (handle->stats.read_count - 1) + duration_ms) 
            / handle->stats.read_count;
    }
    
    // 更新全局统计
    pthread_mutex_lock(&g_init_mutex);
    if (is_write) {
        g_global_stats.write_count++;
        g_global_stats.used_size += size;
    } else {
        g_global_stats.read_count++;
    }
    g_global_stats.total_size += size;
    pthread_mutex_unlock(&g_init_mutex);
}

static void call_error_callback(mmap_handle_t* handle, 
                               mmap_error_t error, 
                               const char* message) {
    if (handle && handle->error_callback) {
        handle->error_callback(handle, error, message);
    }
}

static void call_access_callback(mmap_handle_t* handle, 
                                size_t offset, 
                                size_t size, 
                                bool is_write) {
    if (handle && handle->access_callback) {
        handle->access_callback(handle, offset, size, is_write);
    }
}

static int convert_mmap_mode(mmap_mode_t mode, int* prot, int* flags) {
    if (!prot || !flags) return -1;
    
    // 转换保护标志
    *prot = 0;
    if (mode & MMAP_READ_ONLY) *prot |= PROT_READ;
    if (mode & MMAP_READ_WRITE) *prot |= (PROT_READ | PROT_WRITE);
    if (mode & MMAP_COPY_ON_WRITE) *prot |= (PROT_READ | PROT_WRITE);
    
    // 转换映射标志
    *flags = 0;
    if (mode & MMAP_SHARED) *flags |= MAP_SHARED;
    if (mode & MMAP_PRIVATE) *flags |= MAP_PRIVATE;
    if (mode & MMAP_ANONYMOUS) *flags |= MAP_ANONYMOUS;
    if (mode & MMAP_FIXED) *flags |= MAP_FIXED;
    if (mode & MMAP_NORESERVE) *flags |= MAP_NORESERVE;
    
    // 检查冲突
    if ((mode & MMAP_SHARED) && (mode & MMAP_PRIVATE)) {
        return -1; // 不能同时指定共享和私有
    }
    
    return 0;
}

static mmap_handle_t* create_handle(void) {
    mmap_handle_t* handle = calloc(1, sizeof(mmap_handle_t));
    if (!handle) return NULL;
    
    handle->addr = MAP_FAILED;
    handle->fd = -1;
    handle->is_valid = true;
    handle->enable_stats = true;
    
    if (pthread_rwlock_init(&handle->lock, NULL) != 0) {
        free(handle);
        return NULL;
    }
    
    gettimeofday(&handle->create_time, NULL);
    return handle;
}

static void destroy_handle(mmap_handle_t* handle) {
    if (!handle) return;
    
    pthread_rwlock_destroy(&handle->lock);
    free(handle);
}

// ============ 公开API实现 ============

int mmap_init(void) {
    pthread_mutex_lock(&g_init_mutex);
    
    if (g_initialized) {
        pthread_mutex_unlock(&g_init_mutex);
        return MMAP_SUCCESS;
    }
    
    memset(&g_global_stats, 0, sizeof(g_global_stats));
    g_initialized = true;
    
    pthread_mutex_unlock(&g_init_mutex);
    return MMAP_SUCCESS;
}

void mmap_cleanup(void) {
    pthread_mutex_lock(&g_init_mutex);
    g_initialized = false;
    memset(&g_global_stats, 0, sizeof(g_global_stats));
    pthread_mutex_unlock(&g_init_mutex);
}

mmap_handle_t* mmap_create_file(const char* filename, 
                               size_t size, 
                               mmap_mode_t mode,
                               mmap_error_t* error) {
    if (!filename) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return NULL;
    }
    
    mmap_handle_t* handle = create_handle();
    if (!handle) {
        if (error) *error = MMAP_ERROR_INSUFFICIENT_MEMORY;
        return NULL;
    }
    
    // 转换模式
    int prot, flags;
    if (convert_mmap_mode(mode, &prot, &flags) != 0) {
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return NULL;
    }
    
    // 存储文件名
    strncpy(handle->filename, filename, sizeof(handle->filename) - 1);
    handle->filename[sizeof(handle->filename) - 1] = '\0';
    
    // 打开文件
    int open_flags = O_RDONLY;
    if (prot & PROT_WRITE) {
        open_flags = O_RDWR | O_CREAT;
    }
    
    handle->fd = open(filename, open_flags, 0644);
    if (handle->fd == -1) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Failed to open file: %s", filename);
        call_error_callback(handle, MMAP_ERROR_FILE_OPEN, msg);
        
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_FILE_OPEN;
        return NULL;
    }
    
    // 获取文件大小或设置大小
    struct stat st;
    if (fstat(handle->fd, &st) == -1) {
        call_error_callback(handle, MMAP_ERROR_FILE_STAT, "Failed to stat file");
        close(handle->fd);
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_FILE_STAT;
        return NULL;
    }
    
    if (S_ISREG(st.st_mode)) {
        handle->original_size = st.st_size;
        if (size == 0) {
            size = st.st_size;
        }
    }
    
    // 对齐到页面大小
    size_t page_size = get_system_page_size();
    handle->size = ((size + page_size - 1) / page_size) * page_size;
    
    // 如果是写模式且文件不够大，扩展文件
    if ((prot & PROT_WRITE) && handle->size > (size_t)st.st_size) {
        if (ftruncate(handle->fd, handle->size) == -1) {
            call_error_callback(handle, MMAP_ERROR_FILE_TRUNCATE, "Failed to truncate file");
            close(handle->fd);
            destroy_handle(handle);
            if (error) *error = MMAP_ERROR_FILE_TRUNCATE;
            return NULL;
        }
    }
    
    // 执行映射
    handle->addr = mmap(NULL, handle->size, prot, flags, handle->fd, 0);
    if (handle->addr == MAP_FAILED) {
        char msg[256];
        snprintf(msg, sizeof(msg), "mmap failed: %s", strerror(errno));
        call_error_callback(handle, MMAP_ERROR_MMAP_FAILED, msg);
        
        close(handle->fd);
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_MMAP_FAILED;
        return NULL;
    }
    
    handle->prot = prot;
    handle->flags = flags;
    handle->is_anonymous = false;
    handle->stats.total_size = handle->size;
    
    if (error) *error = MMAP_SUCCESS;
    return handle;
}

mmap_handle_t* mmap_create_anonymous(size_t size, 
                                    mmap_mode_t mode,
                                    mmap_error_t* error) {
    mmap_handle_t* handle = create_handle();
    if (!handle) {
        if (error) *error = MMAP_ERROR_INSUFFICIENT_MEMORY;
        return NULL;
    }
    
    // 转换模式，强制添加匿名标志
    int prot, flags;
    mode |= MMAP_ANONYMOUS;
    if (convert_mmap_mode(mode, &prot, &flags) != 0) {
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return NULL;
    }
    
    // 对齐到页面大小
    size_t page_size = get_system_page_size();
    handle->size = ((size + page_size - 1) / page_size) * page_size;
    handle->original_size = size;
    handle->fd = -1;
    
    // 执行映射
    handle->addr = mmap(NULL, handle->size, prot, flags, -1, 0);
    if (handle->addr == MAP_FAILED) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Anonymous mmap failed: %s", strerror(errno));
        call_error_callback(handle, MMAP_ERROR_MMAP_FAILED, msg);
        
        destroy_handle(handle);
        if (error) *error = MMAP_ERROR_MMAP_FAILED;
        return NULL;
    }
    
    handle->prot = prot;
    handle->flags = flags;
    handle->is_anonymous = true;
    handle->stats.total_size = handle->size;
    
    if (error) *error = MMAP_SUCCESS;
    return handle;
}

int mmap_remap(mmap_handle_t* handle, 
              size_t new_size, 
              mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_wrlock(&handle->lock);
    
    // 对齐到页面大小
    size_t page_size = get_system_page_size();
    size_t aligned_size = ((new_size + page_size - 1) / page_size) * page_size;
    
    if (aligned_size == handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_SUCCESS;
        return 0;
    }
    
    // 对于文件映射，需要调整文件大小
    if (!handle->is_anonymous && (handle->prot & PROT_WRITE)) {
        if (ftruncate(handle->fd, aligned_size) == -1) {
            pthread_rwlock_unlock(&handle->lock);
            if (error) *error = MMAP_ERROR_FILE_TRUNCATE;
            return -1;
        }
    }
    
    // 使用 mremap 调整映射大小
    void* new_addr = mremap(handle->addr, handle->size, 
                           aligned_size, MREMAP_MAYMOVE);
    if (new_addr == MAP_FAILED) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_MMAP_FAILED;
        return -1;
    }
    
    handle->addr = new_addr;
    handle->size = aligned_size;
    handle->stats.total_size = aligned_size;
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

void* mmap_get_address(mmap_handle_t* handle) {
    if (!handle || !handle->is_valid) return NULL;
    
    pthread_rwlock_rdlock(&handle->lock);
    void* addr = handle->addr;
    pthread_rwlock_unlock(&handle->lock);
    
    return addr;
}

size_t mmap_get_size(mmap_handle_t* handle) {
    if (!handle || !handle->is_valid) return 0;
    
    pthread_rwlock_rdlock(&handle->lock);
    size_t size = handle->size;
    pthread_rwlock_unlock(&handle->lock);
    
    return size;
}

int mmap_get_fd(mmap_handle_t* handle) {
    if (!handle || !handle->is_valid) return -1;
    
    pthread_rwlock_rdlock(&handle->lock);
    int fd = handle->fd;
    pthread_rwlock_unlock(&handle->lock);
    
    return fd;
}

void mmap_set_error_callback(mmap_handle_t* handle, 
                            mmap_error_callback_t callback) {
    if (!handle) return;
    
    pthread_rwlock_wrlock(&handle->lock);
    handle->error_callback = callback;
    pthread_rwlock_unlock(&handle->lock);
}

void mmap_set_access_callback(mmap_handle_t* handle, 
                             mmap_access_callback_t callback) {
    if (!handle) return;
    
    pthread_rwlock_wrlock(&handle->lock);
    handle->access_callback = callback;
    pthread_rwlock_unlock(&handle->lock);
}

void mmap_enable_stats(mmap_handle_t* handle, bool enable) {
    if (!handle) return;
    
    pthread_rwlock_wrlock(&handle->lock);
    handle->enable_stats = enable;
    pthread_rwlock_unlock(&handle->lock);
}

mmap_stats_t mmap_get_stats(mmap_handle_t* handle) {
    mmap_stats_t stats = {0};
    
    if (!handle) return stats;
    
    pthread_rwlock_rdlock(&handle->lock);
    stats = handle->stats;
    pthread_rwlock_unlock(&handle->lock);
    
    return stats;
}

// ============ 数据访问API ============

int mmap_read(mmap_handle_t* handle, 
              void* buffer, 
              size_t offset, 
              size_t size,
              mmap_error_t* error) {
    if (!handle || !handle->is_valid || !buffer) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    struct timeval start, end;
    gettimeofday(&start, NULL);
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 权限检查
    if (!(handle->prot & PROT_READ)) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_PERMISSION_DENIED;
        return -1;
    }
    
    // 执行内存拷贝
    memcpy(buffer, (char*)handle->addr + offset, size);
    
    pthread_rwlock_unlock(&handle->lock);
    
    gettimeofday(&end, NULL);
    double duration_ms = (end.tv_sec - start.tv_sec) * 1000.0 +
                        (end.tv_usec - start.tv_usec) / 1000.0;
    
    // 更新统计
    update_statistics(handle, size, false, duration_ms);
    
    // 调用访问回调
    call_access_callback(handle, offset, size, false);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

int mmap_write(mmap_handle_t* handle, 
               const void* data, 
               size_t offset, 
               size_t size,
               mmap_error_t* error) {
    if (!handle || !handle->is_valid || !data) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    struct timeval start, end;
    gettimeofday(&start, NULL);
    
    pthread_rwlock_wrlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 权限检查
    if (!(handle->prot & PROT_WRITE)) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_PERMISSION_DENIED;
        return -1;
    }
    
    // 执行内存拷贝
    memcpy((char*)handle->addr + offset, data, size);
    
    pthread_rwlock_unlock(&handle->lock);
    
    gettimeofday(&end, NULL);
    double duration_ms = (end.tv_sec - start.tv_sec) * 1000.0 +
                        (end.tv_usec - start.tv_usec) / 1000.0;
    
    // 更新统计
    update_statistics(handle, size, true, duration_ms);
    
    // 调用访问回调
    call_access_callback(handle, offset, size, true);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

char* mmap_read_string(mmap_handle_t* handle, 
                      size_t offset, 
                      size_t max_len,
                      mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return NULL;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return NULL;
    }
    
    // 查找字符串结束符
    size_t available = handle->size - offset;
    size_t str_len = 0;
    char* str_start = (char*)handle->addr + offset;
    
    for (size_t i = 0; i < available && i < max_len; i++) {
        if (str_start[i] == '\0') {
            str_len = i + 1;
            break;
        }
    }
    
    if (str_len == 0) {
        // 没有找到结束符，使用最大长度
        str_len = (available < max_len) ? available : max_len;
    }
    
    // 分配内存并复制字符串
    char* result = malloc(str_len + 1);
    if (!result) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_INSUFFICIENT_MEMORY;
        return NULL;
    }
    
    memcpy(result, str_start, str_len);
    result[str_len] = '\0';
    
    pthread_rwlock_unlock(&handle->lock);
    
    // 更新统计
    update_statistics(handle, str_len, false, 0);
    call_access_callback(handle, offset, str_len, false);
    
    if (error) *error = MMAP_SUCCESS;
    return result;
}

int mmap_write_string(mmap_handle_t* handle, 
                     const char* str, 
                     size_t offset,
                     mmap_error_t* error) {
    if (!handle || !handle->is_valid || !str) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    size_t str_len = strlen(str) + 1; // 包括null终止符
    
    // 使用通用的写入函数
    int result = mmap_write(handle, str, offset, str_len, error);
    
    return result;
}

int mmap_bulk_read(mmap_handle_t* handle, 
                   void** buffers, 
                   size_t* offsets, 
                   size_t* sizes, 
                   size_t count,
                   mmap_error_t* error) {
    if (!handle || !handle->is_valid || !buffers || !offsets || !sizes) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    for (size_t i = 0; i < count; i++) {
        // 检查每个操作的边界
        if (offsets[i] >= handle->size || 
            offsets[i] + sizes[i] > handle->size) {
            pthread_rwlock_unlock(&handle->lock);
            if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
            return -1;
        }
        
        // 执行内存拷贝
        memcpy(buffers[i], (char*)handle->addr + offsets[i], sizes[i]);
        
        // 更新统计
        update_statistics(handle, sizes[i], false, 0);
        call_access_callback(handle, offsets[i], sizes[i], false);
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

int mmap_bulk_write(mmap_handle_t* handle, 
                    const void** datas, 
                    size_t* offsets, 
                    size_t* sizes, 
                    size_t count,
                    mmap_error_t* error) {
    if (!handle || !handle->is_valid || !datas || !offsets || !sizes) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_wrlock(&handle->lock);
    
    for (size_t i = 0; i < count; i++) {
        // 检查每个操作的边界
        if (offsets[i] >= handle->size || 
            offsets[i] + sizes[i] > handle->size) {
            pthread_rwlock_unlock(&handle->lock);
            if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
            return -1;
        }
        
        // 执行内存拷贝
        memcpy((char*)handle->addr + offsets[i], datas[i], sizes[i]);
        
        // 更新统计
        update_statistics(handle, sizes[i], true, 0);
        call_access_callback(handle, offsets[i], sizes[i], true);
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

// ============ 同步和缓存API ============

int mmap_sync(mmap_handle_t* handle, 
              size_t offset, 
              size_t size, 
              mmap_sync_t sync_flags,
              mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    // 如果是匿名映射或只读映射，不需要同步
    if (handle->is_anonymous || !(handle->prot & PROT_WRITE)) {
        if (error) *error = MMAP_SUCCESS;
        return 0;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 转换同步标志
    int msync_flags = 0;
    if (sync_flags & MMAP_SYNC_ASYNC) msync_flags |= MS_ASYNC;
    if (sync_flags & MMAP_SYNC_SYNC) msync_flags |= MS_SYNC;
    if (sync_flags & MMAP_SYNC_INVALIDATE) msync_flags |= MS_INVALIDATE;
    
    // 执行同步
    if (msync((char*)handle->addr + offset, size, msync_flags) == -1) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_SYNC_FAILED;
        return -1;
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

int mmap_advise(mmap_handle_t* handle, 
                size_t offset, 
                size_t size, 
                int advice,
                mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 执行建议
    if (madvise((char*)handle->addr + offset, size, advice) == -1) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_INTERNAL;
        return -1;
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

int mmap_lock_pages(mmap_handle_t* handle, 
                    size_t offset, 
                    size_t size,
                    mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 锁定内存页
    if (mlock((char*)handle->addr + offset, size) == -1) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_INTERNAL;
        return -1;
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

int mmap_unlock_pages(mmap_handle_t* handle, 
                      size_t offset, 
                      size_t size,
                      mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_rdlock(&handle->lock);
    
    // 边界检查
    if (offset >= handle->size || offset + size > handle->size) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_OUT_OF_BOUNDS;
        return -1;
    }
    
    // 解锁内存页
    if (munlock((char*)handle->addr + offset, size) == -1) {
        pthread_rwlock_unlock(&handle->lock);
        if (error) *error = MMAP_ERROR_INTERNAL;
        return -1;
    }
    
    pthread_rwlock_unlock(&handle->lock);
    
    if (error) *error = MMAP_SUCCESS;
    return 0;
}

// ============ 清理API ============

int mmap_close(mmap_handle_t* handle, mmap_error_t* error) {
    if (!handle || !handle->is_valid) {
        if (error) *error = MMAP_ERROR_INVALID_ARGUMENT;
        return -1;
    }
    
    pthread_rwlock_wrlock(&handle->lock);
    
    mmap_error_t close_error = MMAP_SUCCESS;
    
    // 解除映射
    if (handle->addr != MAP_FAILED) {
        if (munmap(handle->addr, handle->size) == -1) {
            char msg[256];
            snprintf(msg, sizeof(msg), "munmap failed: %s", strerror(errno));
            call_error_callback(handle, MMAP_ERROR_UNMAP_FAILED, msg);
            close_error = MMAP_ERROR_UNMAP_FAILED;
        }
    }
    
    // 关闭文件描述符
    if (handle->fd != -1) {
        if (close(handle->fd) == -1) {
            // 文件关闭失败通常是次要错误，不覆盖主要错误
            if (close_error == MMAP_SUCCESS) {
                close_error = MMAP_ERROR_INTERNAL;
            }
        }
    }
    
    handle->is_valid = false;
    handle->addr = MAP_FAILED;
    handle->fd = -1;
    
    pthread_rwlock_unlock(&handle->lock);
    
    // 销毁句柄
    destroy_handle(handle);
    
    if (error) *error = close_error;
    return (close_error == MMAP_SUCCESS) ? 0 : -1;
}

void mmap_force_close(mmap_handle_t* handle) {
    if (!handle) return;
    
    // 忽略所有错误
    if (handle->addr != MAP_FAILED && handle->addr != NULL) {
        munmap(handle->addr, handle->size);
    }
    
    if (handle->fd != -1) {
        close(handle->fd);
    }
    
    destroy_handle(handle);
}

// ============ 工具函数 ============

const char* mmap_error_string(mmap_error_t error) {
    static const char* error_strings[] = {
        "Success",
        "Failed to open file",
        "Failed to stat file",
        "Failed to truncate file",
        "mmap system call failed",
        "munmap system call failed",
        "msync system call failed",
        "Access out of bounds",
        "Permission denied",
        "Invalid argument",
        "Insufficient memory",
        "Internal error"
    };
    
    if (error < 0 || error > MMAP_ERROR_INTERNAL) {
        return "Unknown error";
    }
    
    return error_strings[error];
}

size_t mmap_page_size(void) {
    return get_system_page_size();
}

size_t mmap_align_to_page(size_t size) {
    size_t page_size = get_system_page_size();
    return ((size + page_size - 1) / page_size) * page_size;
}

bool mmap_is_page_aligned(size_t size) {
    size_t page_size = get_system_page_size();
    return (size % page_size) == 0;
}

void mmap_global_stats(mmap_stats_t* stats) {
    if (!stats) return;
    
    pthread_mutex_lock(&g_init_mutex);
    *stats = g_global_stats;
    pthread_mutex_unlock(&g_init_mutex);
}