#include "memory_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

// 错误回调函数
static void error_callback(mem_error_t error, 
                         const char* message, 
                         void* user_data) {
    fprintf(stderr, "Memory Error [%d]: %s - %s\n", 
            error, mem_error_string(error), message);
}

// 分配回调函数
static void alloc_callback(void* ptr, size_t size, 
                         const char* file, int line,
                         void* user_data) {
    printf("Allocated %zu bytes at %p from %s:%d\n", 
           size, ptr, file, line);
}

// 释放回调函数
static void free_callback(void* ptr, 
                        const char* file, int line,
                        void* user_data) {
    printf("Freed memory at %p from %s:%d\n", ptr, file, line);
}

// 示例1: 基础内存管理
void example_basic_memory_management(void) {
    printf("=== Example 1: Basic Memory Management ===\n");
    
    mem_error_t error;
    
    // 创建内存管理器
    mem_manager_t* manager = mem_manager_create(MEM_POLICY_FIRST_FIT, &error);
    if (!manager) {
        fprintf(stderr, "Failed to create memory manager: %s\n", 
                mem_error_string(error));
        return;
    }
    
    // 设置回调
    mem_set_error_callback(manager, error_callback, NULL, &error);
    mem_set_alloc_callback(manager, alloc_callback, NULL, &error);
    mem_set_free_callback(manager, free_callback, NULL, &error);
    
    // 分配内存
    int* numbers = MEM_ALLOC(manager, 100 * sizeof(int));
    if (!numbers) {
        fprintf(stderr, "Failed to allocate memory\n");
        return;
    }
    
    // 使用内存
    for (int i = 0; i < 100; i++) {
        numbers[i] = i * i;
    }
    
    // 重新分配
    numbers = MEM_REALLOC(manager, numbers, 200 * sizeof(int));
    if (!numbers) {
        fprintf(stderr, "Failed to reallocate memory\n");
        return;
    }
    
    // 对齐分配
    void* aligned_ptr = MEM_ALIGNED_ALLOC(manager, 4096, 4096);
    if (aligned_ptr) {
        printf("Aligned allocation at %p\n", aligned_ptr);
        MEM_FREE(manager, aligned_ptr);
    }
    
    // 分配并清零
    int* zeroed = MEM_CALLOC(manager, 50, sizeof(int));
    if (zeroed) {
        // 验证已经清零
        for (int i = 0; i < 50; i++) {
            if (zeroed[i] != 0) {
                printf("Error: memory not zeroed at index %d\n", i);
            }
        }
        MEM_FREE(manager, zeroed);
    }
    
    // 获取统计信息
    mem_stats_t stats;
    mem_get_stats(manager, &stats, &error);
    printf("\nStatistics:\n");
    printf("  Current usage: %zu bytes\n", stats.current_used);
    printf("  Peak usage: %zu bytes\n", stats.peak_used);
    printf("  Allocation count: %zu\n", stats.allocation_count);
    printf("  Fragmentation: %zu%%\n", stats.fragmentation);
    
    // 释放内存
    MEM_FREE(manager, numbers);
    
    // 验证堆完整性
    if (mem_validate_heap(manager, &error)) {
        printf("Heap validation passed\n");
    } else {
        printf("Heap validation failed: %s\n", mem_error_string(error));
    }
    
    // 销毁管理器
    mem_manager_destroy(manager, &error);
    
    printf("Example 1 completed successfully.\n");
}

// 示例2: 内存池使用
void example_memory_pool(void) {
    printf("\n=== Example 2: Memory Pool ===\n");
    
    mem_error_t error;
    
    // 配置内存池
    mem_pool_config_t config;
    config.block_size = 256;
    config.block_count = 100;
    config.alignment = 16;
    config.thread_safe = true;
    config.zero_on_alloc = true;
    config.zero_on_free = true;
    config.guard_pages = false;
    config.can_grow = true;
    config.grow_increment = 50;
    
    // 创建内存池
    mem_pool_t* pool = mem_pool_create(&config, &error);
    if (!pool) {
        fprintf(stderr, "Failed to create memory pool: %s\n", 
                mem_error_string(error));
        return;
    }
    
    // 从池中分配
    void* blocks[10];
    for (int i = 0; i < 10; i++) {
        blocks[i] = MEM_POOL_ALLOC(pool, 256);
        if (!blocks[i]) {
            fprintf(stderr, "Failed to allocate from pool\n");
            break;
        }
        
        // 使用内存
        memset(blocks[i], i, 256);
    }
    
    // 释放一些块
    for (int i = 0; i < 5; i++) {
        MEM_POOL_FREE(pool, blocks[i]);
    }
    
    // 重新分配
    for (int i = 0; i < 5; i++) {
        blocks[i] = MEM_POOL_ALLOC(pool, 256);
    }
    
    // 重置池
    mem_pool_reset(pool, true, &error);
    
    // 销毁池
    mem_pool_destroy(pool, &error);
    
    printf("Example 2 completed successfully.\n");
}

// 示例3: 多线程内存管理
static mem_manager_t* g_thread_manager = NULL;

void* thread_func(void* arg) {
    int thread_id = *(int*)arg;
    
    // 每个线程分配一些内存
    void* buffers[10];
    for (int i = 0; i < 10; i++) {
        size_t size = (rand() % 1024) + 64;
        buffers[i] = MEM_ALLOC(g_thread_manager, size);
        
        if (buffers[i]) {
            memset(buffers[i], thread_id, size);
        }
        
        // 随机释放一些内存
        if (rand() % 3 == 0 && i > 0) {
            MEM_FREE(g_thread_manager, buffers[i-1]);
        }
    }
    
    // 释放剩余内存
    for (int i = 0; i < 10; i++) {
        if (buffers[i]) {
            MEM_FREE(g_thread_manager, buffers[i]);
        }
    }
    
    return NULL;
}

void example_thread_safety(void) {
    printf("\n=== Example 3: Thread Safety ===\n");
    
    mem_error_t error;
    
    // 创建线程安全的内存管理器
    g_thread_manager = mem_manager_create(MEM_POLICY_FIRST_FIT, &error);
    if (!g_thread_manager) {
        fprintf(stderr, "Failed to create memory manager\n");
        return;
    }
    
    // 创建多个线程
    pthread_t threads[5];
    int thread_ids[5] = {1, 2, 3, 4, 5};
    
    for (int i = 0; i < 5; i++) {
        if (pthread_create(&threads[i], NULL, thread_func, &thread_ids[i]) != 0) {
            fprintf(stderr, "Failed to create thread %d\n", i);
        }
    }
    
    // 等待所有线程完成
    for (int i = 0; i < 5; i++) {
        pthread_join(threads[i], NULL);
    }
    
    // 检查内存泄漏
    mem_leak_info_t* leaks = NULL;
    size_t leak_count = mem_detect_leaks(g_thread_manager, &leaks, &error);
    
    if (leak_count > 0) {
        printf("Found %zu memory leaks:\n", leak_count);
        for (size_t i = 0; i < leak_count; i++) {
            printf("  Leak %zu: %p (%zu bytes)\n", 
                   i + 1, leaks[i].address, leaks[i].size);
        }
        mem_free_leaks_info(leaks);
    } else {
        printf("No memory leaks detected\n");
    }
    
    // 获取统计信息
    mem_stats_t stats;
    mem_get_stats(g_thread_manager, &stats, &error);
    printf("Total allocations: %zu\n", stats.allocation_count);
    printf("Total frees: %zu\n", stats.free_count);
    
    // 清理
    mem_manager_destroy(g_thread_manager, &error);
    g_thread_manager = NULL;
    
    printf("Example 3 completed successfully.\n");
}

// 示例4: 高级特性
void example_advanced_features(void) {
    printf("\n=== Example 4: Advanced Features ===\n");
    
    mem_error_t error;
    
    // 创建管理器
    mem_manager_t* manager = mem_manager_create(MEM_POLICY_BEST_FIT, &error);
    if (!manager) {
        fprintf(stderr, "Failed to create memory manager\n");
        return;
    }
    
    // 设置内存限制
    mem_set_limit(manager, 10 * 1024 * 1024, &error); // 10MB限制
    
    // 预热分配器
    mem_warmup(manager, 1000, &error);
    
    // 创建内存区域（使用mmap）
    size_t region_size = 1024 * 1024; // 1MB
    void* region = mem_create_region(region_size, false, true, false, &error);
    if (region) {
        printf("Created memory region at %p, size %zu\n", region, region_size);
        
        // 使用区域
        memset(region, 0xAA, region_size);
        
        // 改变保护
        mem_protect_region(region, region_size, false, false, &error);
        
        // 销毁区域
        mem_destroy_region(region, region_size, &error);
    }
    
    // 安全内存操作
    char buffer1[100] = "Hello, World!";
    char buffer2[100];
    
    mem_safe_copy(buffer2, buffer1, sizeof(buffer1), &error);
    printf("Safe copy: %s\n", buffer2);
    
    mem_safe_set(buffer1, 0, sizeof(buffer1), &error);
    
    // 整理碎片
    size_t moves = mem_defragment(manager, &error);
    printf("Defragmentation moved %zu blocks\n", moves);
    
    // 转储状态到文件
    mem_dump_state(manager, "memory_state.txt", &error);
    
    // 清理
    mem_manager_destroy(manager, &error);
    
    printf("Example 4 completed successfully.\n");
}

// 示例5: 性能测试
void example_performance_test(void) {
    printf("\n=== Example 5: Performance Test ===\n");
    
    mem_error_t error;
    
    // 创建管理器
    mem_manager_t* manager = mem_manager_create(MEM_POLICY_SEGREGATED_FIT, &error);
    if (!manager) {
        fprintf(stderr, "Failed to create memory manager\n");
        return;
    }
    
    // 测试不同分配策略的性能
    const size_t ITERATIONS = 10000;
    const size_t MAX_SIZE = 4096;
    
    clock_t start = clock();
    
    // 随机分配和释放
    void* allocations[ITERATIONS];
    
    for (size_t i = 0; i < ITERATIONS; i++) {
        size_t size = (rand() % MAX_SIZE) + 1;
        allocations[i] = MEM_ALLOC(manager, size);
        
        // 随机释放旧分配
        if (i > 100 && rand() % 3 == 0) {
            size_t idx = rand() % i;
            if (allocations[idx]) {
                MEM_FREE(manager, allocations[idx]);
                allocations[idx] = NULL;
            }
        }
    }
    
    // 释放所有剩余分配
    for (size_t i = 0; i < ITERATIONS; i++) {
        if (allocations[i]) {
            MEM_FREE(manager, allocations[i]);
        }
    }
    
    clock_t end = clock();
    double duration = (double)(end - start) / CLOCKS_PER_SEC;
    
    printf("Performance test completed in %.3f seconds\n", duration);
    printf("Operations per second: %.0f\n", ITERATIONS / duration);
    
    // 获取性能统计
    mem_stats_t stats;
    mem_get_stats(manager, &stats, &error);
    printf("\nFinal statistics:\n");
    printf("  Total allocations: %zu\n", stats.allocation_count);
    printf("  Total frees: %zu\n", stats.free_count);
    printf("  Failed allocations: %zu\n", stats.failed_allocations);
    printf("  Fragmentation: %zu%%\n", stats.fragmentation);
    
    // 清理
    mem_manager_destroy(manager, &error);
    
    printf("Example 5 completed successfully.\n");
}

int main(void) {
    printf("Production Memory Management Library Demo\n");
    printf("========================================\n\n");
    
    // 设置随机种子
    srand(time(NULL));
    
    example_basic_memory_management();
    example_memory_pool();
    example_thread_safety();
    example_advanced_features();
    example_performance_test();
    
    printf("\nAll examples completed.\n");
    
    // 清理测试文件
    remove("memory_state.txt");
    
    return 0;
}

