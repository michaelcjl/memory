#include "memory_manager.hpp"
#include <iostream>
#include <vector>
#include <string>
#include <thread>
#include <chrono>
#include <random>
#include <memory>

using namespace memory;

// 示例1: 基础内存管理
void example_basic_memory_management() {
    std::cout << "=== Example 1: Basic Memory Management ===" << std::endl;
    
    try {
        // 创建内存管理器
        memory_manager manager(allocation_policy::best_fit);
        
        // 设置回调
        manager.set_error_callback([](const std::string& error, const std::string& msg) {
            std::cerr << "Error: " << error << " - " << msg << std::endl;
        });
        
        // 分配内存
        int* numbers = static_cast<int*>(
            manager.allocate(100 * sizeof(int), alignof(int), __FILE__, __LINE__, __func__));
        
        // 使用内存
        for (int i = 0; i < 100; ++i) {
            numbers[i] = i * i;
        }
        
        // 重新分配
        numbers = static_cast<int*>(
            manager.reallocate(numbers, 200 * sizeof(int), __FILE__, __LINE__, __func__));
        
        // 对齐分配
        void* aligned_ptr = manager.allocate(4096, 4096, __FILE__, __LINE__, __func__);
        if (aligned_ptr) {
            std::cout << "Aligned allocation at " << aligned_ptr << std::endl;
            manager.deallocate(aligned_ptr, __FILE__, __LINE__, __func__);
        }
        
        // 获取统计信息
        auto stats = manager.get_stats();
        std::cout << "\nStatistics:" << std::endl;
        std::cout << "  Current usage: " << stats.current_used << " bytes" << std::endl;
        std::cout << "  Peak usage: " << stats.peak_used << " bytes" << std::endl;
        std::cout << "  Allocation count: " << stats.allocation_count << std::endl;
        std::cout << "  Fragmentation: " << stats.fragmentation << "%" << std::endl;
        
        // 验证堆完整性
        if (manager.validate_heap()) {
            std::cout << "Heap validation passed" << std::endl;
        } else {
            std::cout << "Heap validation failed" << std::endl;
        }
        
        // 释放内存
        manager.deallocate(numbers, __FILE__, __LINE__, __func__);
        
    } catch (const memory_exception& e) {
        std::cerr << "Memory exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 1 completed successfully." << std::endl;
}

// 示例2: 内存池使用
void example_memory_pool() {
    std::cout << "\n=== Example 2: Memory Pool ===" << std::endl;
    
    try {
        // 配置内存池
        memory_pool_config config;
        config.block_size = 256;
        config.block_count = 100;
        config.thread_safe = true;
        config.zero_on_alloc = true;
        
        // 创建内存池
        memory_pool pool(config);
        
        // 分配多个块
        std::vector<void*> blocks;
        for (int i = 0; i < 10; ++i) {
            void* block = pool.allocate(256, __FILE__, __LINE__);
            if (block) {
                blocks.push_back(block);
                std::memset(block, i, 256);
            }
        }
        
        std::cout << "Pool usage: " << pool.used_count() << "/" << pool.total_count() 
                  << " blocks used" << std::endl;
        
        // 释放一些块
        for (int i = 0; i < 5; ++i) {
            pool.deallocate(blocks[i], __FILE__, __LINE__);
        }
        
        // 重新分配
        for (int i = 0; i < 5; ++i) {
            blocks[i] = pool.allocate(256, __FILE__, __LINE__);
        }
        
        // 重置池
        pool.reset(true);
        
        std::cout << "After reset: " << pool.free_count() << " blocks free" << std::endl;
        
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 2 completed successfully." << std::endl;
}

// 示例3: 智能指针和分配器
void example_smart_pointers_and_allocators() {
    std::cout << "\n=== Example 3: Smart Pointers and Allocators ===" << std::endl;
    
    try {
        // 创建内存管理器
        memory_manager manager;
        
        // 使用智能指针
        {
            managed_ptr<int> ptr(&manager, 100);
            for (int i = 0; i < 100; ++i) {
                ptr.get()[i] = i * 2;
            }
            std::cout << "Managed pointer created with " << 100 * sizeof(int) 
                      << " bytes" << std::endl;
        }
        
        // 使用分配器
        {
            allocator<int> alloc(&manager);
            vector<int, allocator<int>> numbers(alloc);
            
            numbers.reserve(1000);
            for (int i = 0; i < 1000; ++i) {
                numbers.push_back(i * i);
            }
            
            std::cout << "Vector with custom allocator created: " 
                      << numbers.size() << " elements" << std::endl;
        }
        
        // 使用scoped_allocation
        {
            scoped_allocation<double> scoped_alloc(&manager, 50);
            for (int i = 0; i < 50; ++i) {
                scoped_alloc[i] = i * 3.14;
            }
            std::cout << "Scoped allocation automatically freed" << std::endl;
        }
        
        // 检查泄漏
        auto leaks = manager.detect_leaks();
        std::cout << "Memory leaks detected: " << leaks.size() << std::endl;
        
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 3 completed successfully." << std::endl;
}

// 示例4: 多线程内存管理
void thread_worker(memory_manager* manager, int thread_id, int iterations) {
    std::vector<void*> allocations;
    allocations.reserve(iterations);
    
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<> size_dist(64, 1024);
    std::uniform_int_distribution<> free_dist(0, 3);
    
    for (int i = 0; i < iterations; ++i) {
        std::size_t size = size_dist(gen);
        void* ptr = manager->allocate(size, alignof(std::max_align_t), 
                                     __FILE__, __LINE__, __func__);
        
        if (ptr) {
            allocations.push_back(ptr);
            std::memset(ptr, thread_id, size);
        }
        
        // 随机释放一些内存
        if (free_dist(gen) == 0 && !allocations.empty()) {
            void* to_free = allocations.back();
            allocations.pop_back();
            manager->deallocate(to_free, __FILE__, __LINE__, __func__);
        }
    }
    
    // 释放剩余内存
    for (void* ptr : allocations) {
        manager->deallocate(ptr, __FILE__, __LINE__, __func__);
    }
}

void example_thread_safety() {
    std::cout << "\n=== Example 4: Thread Safety ===" << std::endl;
    
    try {
        // 创建线程安全的内存管理器
        memory_manager manager(allocation_policy::segregated_fit, true);
        
        // 创建多个线程
        constexpr int num_threads = 5;
        constexpr int iterations = 1000;
        
        std::vector<std::thread> threads;
        for (int i = 0; i < num_threads; ++i) {
            threads.emplace_back(thread_worker, &manager, i, iterations);
        }
        
        // 等待所有线程完成
        for (auto& thread : threads) {
            thread.join();
        }
        
        // 检查统计信息
        auto stats = manager.get_stats();
        std::cout << "Total allocations: " << stats.allocation_count << std::endl;
        std::cout << "Total frees: " << stats.free_count << std::endl;
        std::cout << "Current usage: " << stats.current_used << " bytes" << std::endl;
        
        // 检查泄漏
        auto leaks = manager.detect_leaks();
        if (leaks.empty()) {
            std::cout << "No memory leaks detected" << std::endl;
        } else {
            std::cout << "Found " << leaks.size() << " memory leaks" << std::endl;
        }
        
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 4 completed successfully." << std::endl;
}

// 示例5: 高级特性
void example_advanced_features() {
    std::cout << "\n=== Example 5: Advanced Features ===" << std::endl;
    
    try {
        // 创建管理器
        memory_manager manager;
        
        // 设置内存限制
        manager.set_limit(10 * 1024 * 1024); // 10MB
        
        // 预热
        std::cout << "Warming up memory manager..." << std::endl;
        manager.warmup(1000);
        
        // 性能测试
        constexpr std::size_t iterations = 10000;
        constexpr std::size_t max_size = 4096;
        
        std::vector<void*> allocations;
        allocations.reserve(iterations);
        
        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<> size_dist(1, max_size);
        std::uniform_int_distribution<> free_dist(0, 3);
        
        auto start = std::chrono::high_resolution_clock::now();
        
        for (std::size_t i = 0; i < iterations; ++i) {
            std::size_t size = size_dist(gen);
            void* ptr = manager.allocate(size, alignof(std::max_align_t),
                                       __FILE__, __LINE__, __func__);
            allocations.push_back(ptr);
            
            // 随机释放
            if (free_dist(gen) == 0 && !allocations.empty()) {
                std::size_t idx = std::uniform_int_distribution<>(0, allocations.size() - 1)(gen);
                manager.deallocate(allocations[idx], __FILE__, __LINE__, __func__);
                allocations[idx] = allocations.back();
                allocations.pop_back();
            }
        }
        
        // 释放剩余
        for (void* ptr : allocations) {
            manager.deallocate(ptr, __FILE__, __LINE__, __func__);
        }
        
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
        
        std::cout << "Performance test completed in " << duration.count() << " ms" << std::endl;
        std::cout << "Operations per second: " 
                  << (iterations * 1000.0 / duration.count()) << std::endl;
        
        // 整理碎片
        std::cout << "Defragmenting..." << std::endl;
        std::size_t moves = manager.defragment();
        std::cout << "Defragmentation moved " << moves << " blocks" << std::endl;
        
        // 转储状态
        manager.dump_state("memory_state.txt");
        std::cout << "Memory state dumped to memory_state.txt" << std::endl;
        
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 5 completed successfully." << std::endl;
}

// 示例6: 全局管理器
void example_global_manager() {
    std::cout << "\n=== Example 6: Global Manager ===" << std::endl;
    
    try {
        // 设置全局管理器
        auto manager = std::make_unique<memory_manager>();
        global::set_manager(manager.get());
        
        // 使用全局分配函数
        int* global_ptr = static_cast<int*>(MEM_ALLOC(100 * sizeof(int)));
        
        // 使用MEM_NEW
        std::string* str = MEM_NEW(std::string)("Hello, World!");
        std::cout << *str << std::endl;
        
        // 使用STL适配器
        vector<int> vec;
        for (int i = 0; i < 100; ++i) {
            vec.push_back(i);
        }
        
        unordered_map<std::string, int> map;
        map["one"] = 1;
        map["two"] = 2;
        
        // 清理
        MEM_FREE(global_ptr);
        MEM_DELETE(str);
        
        // 检查泄漏
        auto leaks = manager->detect_leaks();
        std::cout << "Leaks after cleanup: " << leaks.size() << std::endl;
        
        // 重置全局管理器
        global::set_manager(nullptr);
        
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << std::endl;
    }
    
    std::cout << "Example 6 completed successfully." << std::endl;
}

int main() {
    std::cout << "C++ Memory Management Library Demo" << std::endl;
    std::cout << "==================================" << std::endl << std::endl;
    
    example_basic_memory_management();
    example_memory_pool();
    example_smart_pointers_and_allocators();
    example_thread_safety();
    example_advanced_features();
    example_global_manager();
    
    std::cout << "\nAll examples completed." << std::endl;
    
    // 清理测试文件
    std::remove("memory_state.txt");
    
    return 0;
}


