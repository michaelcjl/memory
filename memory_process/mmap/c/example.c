#include "mmap_wrapper.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 错误回调函数
static void on_mmap_error(mmap_handle_t* handle, 
                         mmap_error_t error, 
                         const char* message) {
    fprintf(stderr, "MMAP Error [%d]: %s - %s\n", 
            error, mmap_error_string(error), message);
}

// 访问回调函数
static void on_mmap_access(mmap_handle_t* handle, 
                          size_t offset, 
                          size_t size, 
                          bool is_write) {
    printf("MMAP Access: %s at offset %zu, size %zu\n",
           is_write ? "WRITE" : "READ", offset, size);
}

// 示例1：文件映射
void example_file_mapping(void) {
    printf("=== Example 1: File Mapping ===\n");
    
    mmap_error_t error;
    
    // 初始化库
    mmap_init();
    
    // 创建文件映射
    mmap_handle_t* handle = mmap_create_file(
        "test_data.bin", 
        1024 * 1024,  // 1MB
        MMAP_READ_WRITE | MMAP_SHARED,
        &error
    );
    
    if (!handle) {
        fprintf(stderr, "Failed to create mapping: %s\n", 
                mmap_error_string(error));
        return;
    }
    
    // 设置回调
    mmap_set_error_callback(handle, on_mmap_error);
    mmap_set_access_callback(handle, on_mmap_access);
    
    // 写入数据
    const char* data1 = "Hello, Memory Mapping!";
    if (mmap_write_string(handle, data1, 0, &error) != 0) {
        fprintf(stderr, "Failed to write string: %s\n", 
                mmap_error_string(error));
    }
    
    // 写入更多数据
    const char* data2 = "This is a test of memory mapped files.";
    if (mmap_write_string(handle, data2, 256, &error) != 0) {
        fprintf(stderr, "Failed to write string: %s\n", 
                mmap_error_string(error));
    }
    
    // 读取数据
    char* read_str1 = mmap_read_string(handle, 0, 100, &error);
    if (read_str1) {
        printf("Read from offset 0: %s\n", read_str1);
        free(read_str1);
    }
    
    char* read_str2 = mmap_read_string(handle, 256, 100, &error);
    if (read_str2) {
        printf("Read from offset 256: %s\n", read_str2);
        free(read_str2);
    }
    
    // 批量操作示例
    void* buffers[2];
    size_t offsets[2] = {0, 256};
    size_t sizes[2] = {strlen(data1) + 1, strlen(data2) + 1};
    
    buffers[0] = malloc(sizes[0]);
    buffers[1] = malloc(sizes[1]);
    
    if (mmap_bulk_read(handle, buffers, offsets, sizes, 2, &error) == 0) {
        printf("Bulk read successful\n");
        printf("Buffer 0: %s\n", (char*)buffers[0]);
        printf("Buffer 1: %s\n", (char*)buffers[1]);
    }
    
    free(buffers[0]);
    free(buffers[1]);
    
    // 同步到磁盘
    if (mmap_sync(handle, 0, mmap_get_size(handle), 
                 MMAP_SYNC_SYNC, &error) != 0) {
        fprintf(stderr, "Failed to sync: %s\n", 
                mmap_error_string(error));
    }
    
    // 获取统计信息
    mmap_stats_t stats = mmap_get_stats(handle);
    printf("\nStatistics:\n");
    printf("  Total size: %zu bytes\n", stats.total_size);
    printf("  Used size: %zu bytes\n", stats.used_size);
    printf("  Read count: %zu\n", stats.read_count);
    printf("  Write count: %zu\n", stats.write_count);
    
    // 关闭映射
    if (mmap_close(handle, &error) != 0) {
        fprintf(stderr, "Failed to close mapping: %s\n", 
                mmap_error_string(error));
    }
    
    mmap_cleanup();
}

// 示例2：匿名映射（进程间通信）
void example_anonymous_mapping(void) {
    printf("\n=== Example 2: Anonymous Mapping ===\n");
    
    mmap_error_t error;
    mmap_init();
    
    // 创建匿名映射
    mmap_handle_t* handle = mmap_create_anonymous(
        4096,  // 4KB
        MMAP_READ_WRITE | MMAP_SHARED,
        &error
    );
    
    if (!handle) {
        fprintf(stderr, "Failed to create anonymous mapping: %s\n", 
                mmap_error_string(error));
        return;
    }
    
    // 写入数据
    const char* data = "Shared anonymous memory";
    if (mmap_write(handle, data, 0, strlen(data) + 1, &error) != 0) {
        fprintf(stderr, "Failed to write: %s\n", 
                mmap_error_string(error));
    }
    
    // 读取并验证
    char buffer[256];
    if (mmap_read(handle, buffer, 0, strlen(data) + 1, &error) == 0) {
        printf("Anonymous mapping test: %s\n", buffer);
    }
    
    // 建议内核优化
    if (mmap_advise(handle, 0, mmap_get_size(handle), 
                   MADV_SEQUENTIAL, &error) != 0) {
        fprintf(stderr, "Failed to advise: %s\n", 
                mmap_error_string(error));
    }
    
    mmap_close(handle, &error);
    mmap_cleanup();
}

// 示例3：高级功能演示
void example_advanced_features(void) {
    printf("\n=== Example 3: Advanced Features ===\n");
    
    mmap_error_t error;
    mmap_init();
    
    // 创建映射
    mmap_handle_t* handle = mmap_create_file(
        "advanced_test.bin",
        8192,  // 8KB
        MMAP_READ_WRITE | MMAP_SHARED,
        &error
    );
    
    if (!handle) {
        fprintf(stderr, "Failed to create mapping: %s\n", 
                mmap_error_string(error));
        return;
    }
    
    // 锁定内存页（防止交换）
    if (mmap_lock_pages(handle, 0, 4096, &error) == 0) {
        printf("Successfully locked first 4KB pages\n");
    }
    
    // 调整映射大小
    printf("Original size: %zu bytes\n", mmap_get_size(handle));
    if (mmap_remap(handle, 16384, &error) == 0) {
        printf("Resized to: %zu bytes\n", mmap_get_size(handle));
    }
    
    // 测试边界检查
    const char* test_data = "Boundary test";
    if (mmap_write(handle, test_data, 
                  mmap_get_size(handle) - 10, 
                  strlen(test_data) + 1, 
                  &error) != 0) {
        printf("Boundary check works: %s\n", mmap_error_string(error));
    }
    
    // 获取全局统计
    mmap_stats_t global_stats;
    mmap_global_stats(&global_stats);
    printf("\nGlobal Statistics:\n");
    printf("  Total mapped: %zu bytes\n", global_stats.total_size);
    printf("  Total reads: %zu\n", global_stats.read_count);
    printf("  Total writes: %zu\n", global_stats.write_count);
    
    // 清理
    mmap_force_close(handle);
    mmap_cleanup();
}

int main(int argc, char* argv[]) {
    printf("Memory Mapping Wrapper Library Demo\n");
    printf("===================================\n\n");
    
    example_file_mapping();
    example_anonymous_mapping();
    example_advanced_features();
    
    return 0;
}