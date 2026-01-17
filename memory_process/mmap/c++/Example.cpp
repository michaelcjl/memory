#include "MemoryMap.hpp"
#include <iostream>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>

using namespace mmap;
using namespace std::chrono_literals;

// 示例1: 基础文件映射
void example_basic_file_mapping() {
    std::cout << "=== Example 1: Basic File Mapping ===\n";
    
    try {
        // 创建内存映射文件
        MemoryMap map("test_data.bin", 1024 * 1024); // 1MB
        
        std::cout << "Map size: " << map.size() << " bytes\n";
        std::cout << "Is readable: " << map.is_readable() << "\n";
        std::cout << "Is writable: " << map.is_writable() << "\n";
        std::cout << "Is shared: " << map.is_shared() << "\n";
        
        // 写入数据
        std::string message = "Hello, Memory Mapping World!";
        map.write_string(0, message);
        
        // 读取数据
        std::string read_message = map.read_string(0);
        std::cout << "Read message: " << read_message << "\n";
        
        // 使用模板函数
        int value = 42;
        map.write(256, value);
        
        int read_value = map.read<int>(256);
        std::cout << "Read integer: " << read_value << "\n";
        
        // 批量操作
        std::vector<char> buffer(100);
        map.read(buffer.data(), 0, buffer.size());
        
        // 同步到磁盘
        map.sync();
        
        std::cout << "Example 1 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() 
                  << " (code: " << static_cast<int>(e.error_code()) << ")\n";
    }
}

// 示例2: 高级配置
void example_advanced_configuration() {
    std::cout << "\n=== Example 2: Advanced Configuration ===\n";
    
    try {
        MapOptions options;
        options.filename = "advanced_test.bin";
        options.size = 4096; // 4KB
        options.mode = MapMode::ReadWrite | MapMode::Shared | MapMode::Sequential;
        options.alignment = Alignment::Page;
        options.prefault = true;
        options.track_statistics = true;
        
        // 设置错误回调
        auto error_callback = [](const MemoryMap& map, ErrorCode code, const std::string& msg) {
            std::cerr << "Map Error: " << MemoryMapException::error_string(code) 
                      << " - " << msg << "\n";
        };
        
        // 设置访问回调
        auto access_callback = [](const MemoryMap& map, size_t offset, size_t size, bool is_write) {
            std::cout << "Access: " << (is_write ? "WRITE" : "READ")
                      << " at offset " << offset << ", size " << size << "\n";
        };
        
        MemoryMap map(options);
        map.set_error_callback(error_callback);
        map.set_access_callback(access_callback);
        
        // 写入结构化数据
        struct TestData {
            int id;
            double value;
            char name[32];
        };
        
        TestData data{1, 3.14159, "Test Struct"};
        map.write(0, data);
        
        // 读取结构化数据
        TestData read_data = map.read<TestData>(0);
        std::cout << "Read struct: id=" << read_data.id 
                  << ", value=" << read_data.value 
                  << ", name=" << read_data.name << "\n";
        
        // 使用内存建议
        map.advise(MapMode::Sequential);
        
        // 锁定内存页
        map.lock();
        
        // 获取统计信息
        const Statistics& stats = map.statistics();
        std::cout << "Statistics:\n";
        std::cout << "  Total size: " << stats.total_size << "\n";
        std::cout << "  Used size: " << stats.used_size << "\n";
        std::cout << "  Read count: " << stats.read_count << "\n";
        std::cout << "  Write count: " << stats.write_count << "\n";
        
        std::cout << "Example 2 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
}

// 示例3: 匿名映射和进程间通信模拟
void example_anonymous_mapping() {
    std::cout << "\n=== Example 3: Anonymous Mapping ===\n";
    
    try {
        // 创建匿名共享内存
        MapOptions options;
        options.size = 4096;
        options.mode = MapMode::ReadWrite | MapMode::Shared | MapMode::Anonymous;
        
        MemoryMap shared_memory(options);
        
        // 模拟进程间通信
        std::atomic<bool> stop{false};
        
        // 写入线程
        std::thread writer([&shared_memory, &stop]() {
            int counter = 0;
            while (!stop) {
                shared_memory.write(0, counter);
                counter++;
                std::this_thread::sleep_for(10ms);
            }
        });
        
        // 读取线程
        std::thread reader([&shared_memory, &stop]() {
            int last_value = -1;
            for (int i = 0; i < 10; ++i) {
                int current_value = shared_memory.read<int>(0);
                if (current_value != last_value) {
                    std::cout << "Reader: value changed to " << current_value << "\n";
                    last_value = current_value;
                }
                std::this_thread::sleep_for(20ms);
            }
            stop = true;
        });
        
        writer.join();
        reader.join();
        
        std::cout << "Example 3 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
}

// 示例4: 内存映射视图
void example_memory_map_view() {
    std::cout << "\n=== Example 4: Memory Map View ===\n";
    
    try {
        // 创建父映射
        MemoryMap parent("view_test.bin", 8192);
        
        // 写入测试数据
        for (size_t i = 0; i < parent.size(); ++i) {
            parent.write(i, static_cast<uint8_t>(i % 256));
        }
        
        // 创建视图（只映射一部分）
        MemoryMapView view(parent, 1024, 2048); // 从偏移1024开始，大小2048
        
        std::cout << "View size: " << view.size() << " bytes\n";
        std::cout << "View offset in parent: 1024\n";
        
        // 通过视图读取数据
        uint8_t value = view.read<uint8_t>(0);
        std::cout << "Value at view offset 0: " << static_cast<int>(value) << "\n";
        
        // 验证这对应父映射中的正确位置
        uint8_t parent_value = parent.read<uint8_t>(1024);
        std::cout << "Value at parent offset 1024: " << static_cast<int>(parent_value) << "\n";
        
        // 通过视图修改数据
        view.write(0, static_cast<uint8_t>(255));
        
        // 验证修改传播到父映射
        parent_value = parent.read<uint8_t>(1024);
        std::cout << "Modified value at parent offset 1024: " 
                  << static_cast<int>(parent_value) << "\n";
        
        // 重新映射视图
        view.remap(parent, 2048, 1024);
        std::cout << "View remapped to offset 2048, size 1024\n";
        
        std::cout << "Example 4 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
}

// 示例5: 内存映射管理器
void example_memory_map_manager() {
    std::cout << "\n=== Example 5: Memory Map Manager ===\n";
    
    try {
        MemoryMapManager manager;
        
        // 添加多个映射
        manager.add("config", 
                   std::make_unique<MemoryMap>("config.bin", 4096));
        
        manager.add("data", 
                   std::make_unique<MemoryMap>("data.bin", 1024 * 1024));
        
        manager.add("cache", 
                   std::make_unique<MemoryMap>("cache.bin", 512 * 1024));
        
        // 使用映射
        MemoryMap* config_map = manager.get("config");
        if (config_map) {
            config_map->write_string(0, "Server configuration");
        }
        
        MemoryMap* data_map = manager.get("data");
        if (data_map) {
            std::vector<int> data(100, 42);
            data_map->write(0, data.data(), data.size() * sizeof(int));
        }
        
        // 列出所有映射
        std::cout << "Managed maps:\n";
        for (const auto& name : manager.names()) {
            const MemoryMap* map = manager.get(name);
            std::cout << "  " << name << ": " << map->size() << " bytes\n";
        }
        
        // 同步所有映射
        manager.sync_all();
        
        // 获取全局统计
        Statistics global_stats = manager.global_statistics();
        std::cout << "Global statistics:\n";
        std::cout << "  Total mapped: " << global_stats.total_size << " bytes\n";
        std::cout << "  Total writes: " << global_stats.write_count << "\n";
        
        // 清理
        manager.close_all();
        
        std::cout << "Example 5 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
}

// 示例6: 性能测试和基准测试
void example_performance_test() {
    std::cout << "\n=== Example 6: Performance Test ===\n";
    
    const size_t SIZE = 100 * 1024 * 1024; // 100MB
    const size_t ITERATIONS = 1000;
    
    try {
        // 创建测试文件
        MemoryMap map("performance_test.bin", SIZE);
        
        // 测试顺序写入性能
        auto start = std::chrono::high_resolution_clock::now();
        
        std::vector<char> buffer(4096, 'X');
        for (size_t i = 0; i < ITERATIONS; ++i) {
            size_t offset = (i * buffer.size()) % (SIZE - buffer.size());
            map.write(offset, buffer.data(), buffer.size());
        }
        
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
        
        std::cout << "Sequential write: " << ITERATIONS << " iterations in " 
                  << duration.count() << " ms\n";
        std::cout << "Throughput: " 
                  << (ITERATIONS * buffer.size() * 1000.0 / duration.count() / (1024 * 1024))
                  << " MB/s\n";
        
        // 测试随机读取性能
        start = std::chrono::high_resolution_clock::now();
        
        std::vector<char> read_buffer(4096);
        for (size_t i = 0; i < ITERATIONS; ++i) {
            size_t offset = rand() % (SIZE - read_buffer.size());
            map.read(read_buffer.data(), offset, read_buffer.size());
        }
        
        end = std::chrono::high_resolution_clock::now();
        duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
        
        std::cout << "Random read: " << ITERATIONS << " iterations in " 
                  << duration.count() << " ms\n";
        std::cout << "Throughput: " 
                  << (ITERATIONS * read_buffer.size() * 1000.0 / duration.count() / (1024 * 1024))
                  << " MB/s\n";
        
        // 显示统计信息
        const Statistics& stats = map.statistics();
        std::cout << "\nFinal statistics:\n";
        std::cout << "  Read count: " << stats.read_count << "\n";
        std::cout << "  Write count: " << stats.write_count << "\n";
        std::cout << "  Avg read time: " << stats.avg_read_time_ms << " ms\n";
        std::cout << "  Avg write time: " << stats.avg_write_time_ms << " ms\n";
        
        std::cout << "Example 6 completed successfully.\n";
        
    } catch (const MemoryMapException& e) {
        std::cerr << "Error: " << e.what() << "\n";
    }
}

// 主函数
int main() {
    std::cout << "C++ Memory Mapping Library Examples\n";
    std::cout << "===================================\n\n";
    
    example_basic_file_mapping();
    example_advanced_configuration();
    example_anonymous_mapping();
    example_memory_map_view();
    example_memory_map_manager();
    example_performance_test();
    
    // 清理测试文件
    std::remove("test_data.bin");
    std::remove("advanced_test.bin");
    std::remove("view_test.bin");
    std::remove("config.bin");
    std::remove("data.bin");
    std::remove("cache.bin");
    std::remove("performance_test.bin");
    
    std::cout << "\nAll examples completed.\n";
    return 0;
}