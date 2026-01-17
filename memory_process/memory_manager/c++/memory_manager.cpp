#include "memory_manager.hpp"
#include <cstring>
#include <cassert>
#include <sstream>
#include <fstream>
#include <iomanip>
#include <algorithm>
#include <random>

#ifdef __linux__
#include <dlfcn.h>
#include <execinfo.h>
#endif

namespace memory {

// ============ memory_manager 实现 ============

memory_manager::memory_manager(allocation_policy policy, bool thread_safe)
    : policy_(policy), thread_safe_(thread_safe) {
    
    // 初始化空闲链表大小分类
    free_list_sizes_.resize(64);
    free_lists_.resize(64, nullptr);
    
    for (int i = 0; i < 64; ++i) {
        free_list_sizes_[i] = static_cast<std::size_t>(1) << (4 + i);
        if (free_list_sizes_[i] > 4 * 1024 * 1024) {
            free_list_sizes_[i] = 4 * 1024 * 1024;
        }
    }
    
    initialized_ = true;
}

memory_manager::~memory_manager() {
    if (!initialized_) return;
    
    // 检测内存泄漏
    auto leaks = detect_leaks();
    if (!leaks.empty()) {
        std::cerr << "Warning: " << leaks.size() << " memory leaks detected" << std::endl;
        for (const auto& leak : leaks) {
            std::cerr << "  Leak at " << leak.address << " (" << leak.size 
                     << " bytes) from " << leak.file << ":" << leak.line 
                     << " in " << leak.function << std::endl;
        }
    }
    
    // 释放所有分配的内存
    block_header* current = allocated_list_;
    while (current) {
        block_header* next = current->next;
        
        // 如果有保护页，使用特殊释放
        if (current->is_guarded) {
            void* block_start = reinterpret_cast<void*>(
                reinterpret_cast<uintptr_t>(current) - current->guard_front);
            std::size_t total_size = sizeof(block_header) + current->size + 
                                   current->guard_front + current->guard_back;
            
#ifdef __linux__
            munmap(block_start, total_size);
#endif
        } else {
            free(current);
        }
        
        current = next;
    }
    
    // 清理空闲链表
    for (auto& node : free_lists_) {
        while (node) {
            free_node* next = node->next;
            delete node;
            node = next;
        }
    }
}

memory_manager::memory_manager(memory_manager&& other) noexcept
    : policy_(other.policy_),
      thread_safe_(other.thread_safe_),
      heap_limit_(other.heap_limit_),
      cache_size_(other.cache_size_),
      allocated_list_(other.allocated_list_),
      free_lists_(std::move(other.free_lists_)),
      free_list_sizes_(std::move(other.free_list_sizes_)),
      stats_(std::move(other.stats_)),
      error_callback_(std::move(other.error_callback_)),
      allocation_callback_(std::move(other.allocation_callback_)),
      free_callback_(std::move(other.free_callback_)),
      validate_callback_(std::move(other.validate_callback_)),
      last_allocated_(other.last_allocated_),
      initialized_(other.initialized_) {
    
    other.allocated_list_ = nullptr;
    other.last_allocated_ = nullptr;
    other.initialized_ = false;
}

memory_manager& memory_manager::operator=(memory_manager&& other) noexcept {
    if (this != &other) {
        // 清理当前对象
        this->~memory_manager();
        
        // 移动成员
        policy_ = other.policy_;
        thread_safe_ = other.thread_safe_;
        heap_limit_ = other.heap_limit_;
        cache_size_ = other.cache_size_;
        allocated_list_ = other.allocated_list_;
        free_lists_ = std::move(other.free_lists_);
        free_list_sizes_ = std::move(other.free_list_sizes_);
        stats_ = std::move(other.stats_);
        error_callback_ = std::move(other.error_callback_);
        allocation_callback_ = std::move(other.allocation_callback_);
        free_callback_ = std::move(other.free_callback_);
        validate_callback_ = std::move(other.validate_callback_);
        last_allocated_ = other.last_allocated_;
        initialized_ = other.initialized_;
        
        other.allocated_list_ = nullptr;
        other.last_allocated_ = nullptr;
        other.initialized_ = false;
    }
    return *this;
}

void* memory_manager::allocate(std::size_t size, std::size_t alignment, 
                              const char* file, int line, const char* function) {
    if (size == 0) return nullptr;
    
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 对齐检查
    if (alignment == 0) alignment = alignof(std::max_align_t);
    if ((alignment & (alignment - 1)) != 0) {
        call_error_callback("Invalid alignment", "Alignment must be power of two");
        return nullptr;
    }
    
    // 计算总大小
    std::size_t total_size = sizeof(block_header) + size + alignment - 1;
    
    // 检查内存限制
    if (heap_limit_ > 0 && stats_.current_used + total_size > heap_limit_) {
        call_error_callback("Out of memory", "Memory limit exceeded");
        return nullptr;
    }
    
    // 查找空闲块
    block_header* block = find_free_block(size, alignment);
    
    if (!block) {
        // 分配新内存
        block = static_cast<block_header*>(malloc(total_size));
        if (!block) {
            call_error_callback("Out of memory", "System malloc failed");
            return nullptr;
        }
        
        // 初始化块头
        block->size = size;
        block->actual_size = total_size;
        block->is_free = false;
        block->magic = block_header::MAGIC_NUMBER;
        block->allocation_time = std::chrono::system_clock::now();
        block->file = file;
        block->line = line;
        block->function = function;
        block->is_guarded = false;
        block->guard_front = 0;
        block->guard_back = 0;
        
        // 添加到分配链表
        add_to_allocated_list(block);
        
        // 更新统计
        update_stats_on_allocate(total_size);
    } else {
        // 分割块（如果需要）
        if (block->size > size + sizeof(block_header) + 16) {
            block = split_block(block, size);
        }
        
        // 标记为已使用
        block->is_free = false;
        block->allocation_time = std::chrono::system_clock::now();
        block->file = file;
        block->line = line;
        block->function = function;
        
        // 从空闲链表移除
        remove_from_free_list(block);
    }
    
    // 计算对齐地址
    uintptr_t data_start = reinterpret_cast<uintptr_t>(block->data());
    uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
    
    // 存储对齐偏移
    std::size_t offset = aligned_start - data_start;
    if (offset > 0) {
        *reinterpret_cast<std::size_t*>(aligned_start - sizeof(std::size_t)) = offset;
    }
    
    // 调用回调
    call_allocation_callback(reinterpret_cast<void*>(aligned_start), size, file, line);
    
    return reinterpret_cast<void*>(aligned_start);
}

void memory_manager::deallocate(void* ptr, const char* file, int line, const char* function) {
    if (!ptr) return;
    
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 找到块头
    uintptr_t aligned_start = reinterpret_cast<uintptr_t>(ptr);
    block_header* block = nullptr;
    
    // 检查是否有对齐偏移
    std::size_t* offset_ptr = reinterpret_cast<std::size_t*>(aligned_start - sizeof(std::size_t));
    if (aligned_start > sizeof(std::size_t) && *offset_ptr < alignment) {
        block = reinterpret_cast<block_header*>(
            aligned_start - *offset_ptr - sizeof(block_header));
    } else {
        block = reinterpret_cast<block_header*>(aligned_start - sizeof(block_header));
    }
    
    // 验证块
    validate_block(block);
    
    if (block->is_free) {
        call_error_callback("Double free", "Double free detected");
        return;
    }
    
    // 标记为已释放
    block->is_free = true;
    block->magic = block_header::FREE_MAGIC;
    
    // 更新统计
    update_stats_on_free(block->actual_size);
    
    // 合并相邻空闲块
    merge_free_blocks(block);
    
    // 添加到空闲链表
    add_to_free_list(block);
    
    // 调用回调
    call_free_callback(ptr, file, line);
}

void* memory_manager::reallocate(void* ptr, std::size_t new_size, 
                                const char* file, int line, const char* function) {
    if (!ptr) {
        return allocate(new_size, alignof(std::max_align_t), file, line, function);
    }
    
    if (new_size == 0) {
        deallocate(ptr, file, line, function);
        return nullptr;
    }
    
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 找到块头
    block_header* block = reinterpret_cast<block_header*>(
        reinterpret_cast<uintptr_t>(ptr) - sizeof(block_header));
    
    // 验证块
    validate_block(block);
    
    // 如果新大小小于等于当前大小，尝试分割
    if (new_size <= block->size) {
        if (block->size > new_size + sizeof(block_header) + 16) {
            block_header* new_block = split_block(block, new_size);
            if (new_block != block) {
                // 分割后，新块是空闲的
                new_block->is_free = true;
                add_to_free_list(new_block);
            }
        }
        return ptr;
    }
    
    // 需要重新分配
    void* new_ptr = allocate(new_size, alignof(std::max_align_t), file, line, function);
    if (!new_ptr) return nullptr;
    
    // 复制数据
    std::memcpy(new_ptr, ptr, block->size);
    
    // 释放旧内存
    deallocate(ptr, file, line, function);
    
    return new_ptr;
}

memory_stats memory_manager::get_stats() const {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    return stats_;
}

void memory_manager::reset_stats() {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    stats_ = memory_stats();
}

std::vector<allocation_info> memory_manager::get_allocations() const {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    std::vector<allocation_info> allocations;
    block_header* current = allocated_list_;
    
    while (current) {
        if (!current->is_free) {
            allocation_info info;
            info.address = current->data();
            info.size = current->size;
            info.actual_size = current->actual_size;
            info.allocation_time = current->allocation_time;
            if (current->file) info.file = current->file;
            info.line = current->line;
            if (current->function) info.function = current->function;
            info.is_freed = current->is_free;
            
            allocations.push_back(std::move(info));
        }
        current = current->next;
    }
    
    return allocations;
}

std::vector<leak_info> memory_manager::detect_leaks() const {
    auto allocations = get_allocations();
    std::vector<leak_info> leaks;
    
    for (const auto& alloc : allocations) {
        if (!alloc.is_freed) {
            leaks.emplace_back(alloc);
        }
    }
    
    return leaks;
}

bool memory_manager::validate_heap() const {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    block_header* current = allocated_list_;
    while (current) {
        if (current->magic != block_header::MAGIC_NUMBER &&
            current->magic != block_header::FREE_MAGIC) {
            return false;
        }
        
        if (current->actual_size != sizeof(block_header) + current->size) {
            return false;
        }
        
        if (call_validate_callback(current->data(), current->size)) {
            return false;
        }
        
        current = current->next;
    }
    
    return true;
}

bool memory_manager::validate_pointer(void* ptr) const {
    if (!ptr) return false;
    
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    block_header* current = allocated_list_;
    while (current) {
        void* data_start = current->data();
        void* data_end = reinterpret_cast<void*>(
            reinterpret_cast<uintptr_t>(data_start) + current->size);
        
        if (ptr >= data_start && ptr < data_end) {
            return true;
        }
        
        current = current->next;
    }
    
    return false;
}

void memory_manager::set_policy(allocation_policy policy) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    policy_ = policy;
}

void memory_manager::set_limit(std::size_t limit) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    heap_limit_ = limit;
}

void memory_manager::set_cache_size(std::size_t size) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    cache_size_ = size;
}

void memory_manager::set_error_callback(error_callback_t callback) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    error_callback_ = std::move(callback);
}

void memory_manager::set_allocation_callback(allocation_callback_t callback) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    allocation_callback_ = std::move(callback);
}

void memory_manager::set_free_callback(free_callback_t callback) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    free_callback_ = std::move(callback);
}

void memory_manager::set_validate_callback(validate_callback_t callback) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    validate_callback_ = std::move(callback);
}

void memory_manager::dump_state(const std::string& filename) const {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    std::ofstream file(filename);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open file for dump");
    }
    
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    
    file << "=== Memory Manager State Dump ===" << std::endl;
    file << "Time: " << std::ctime(&time);
    file << "Policy: " << static_cast<int>(policy_) << std::endl;
    file << "Thread safe: " << (thread_safe_ ? "yes" : "no") << std::endl;
    file << std::endl;
    
    file << "=== Statistics ===" << std::endl;
    file << "Total allocated: " << stats_.total_allocated << " bytes" << std::endl;
    file << "Total freed: " << stats_.total_freed << " bytes" << std::endl;
    file << "Current used: " << stats_.current_used << " bytes" << std::endl;
    file << "Peak used: " << stats_.peak_used << " bytes" << std::endl;
    file << "Allocation count: " << stats_.allocation_count << std::endl;
    file << "Free count: " << stats_.free_count << std::endl;
    file << "Failed allocations: " << stats_.failed_allocations << std::endl;
    file << "Fragmentation: " << stats_.fragmentation << "%" << std::endl;
    file << "Overhead: " << stats_.overhead_bytes << " bytes" << std::endl;
    file << std::endl;
    
    file << "=== Allocated Blocks ===" << std::endl;
    block_header* current = allocated_list_;
    std::size_t count = 0;
    
    while (current) {
        if (!current->is_free) {
            file << "Block " << ++count << ":" << std::endl;
            file << "  Address: " << current->data() << std::endl;
            file << "  Size: " << current->size << " bytes" << std::endl;
            file << "  Actual size: " << current->actual_size << " bytes" << std::endl;
            
            auto alloc_time = std::chrono::system_clock::to_time_t(current->allocation_time);
            file << "  Allocated at: " << std::ctime(&alloc_time);
            
            if (current->file && current->function) {
                file << "  Location: " << current->file << ":" 
                     << current->line << " in " << current->function << std::endl;
            }
            
            file << std::endl;
        }
        current = current->next;
    }
    
    if (count == 0) {
        file << "No allocated blocks" << std::endl;
    }
    
    file << "=== Free Blocks ===" << std::endl;
    std::size_t free_count = 0;
    std::size_t free_memory = 0;
    
    for (const auto& list : free_lists_) {
        free_node* node = list;
        while (node) {
            if (node->block->is_free) {
                ++free_count;
                free_memory += node->block->size;
            }
            node = node->next;
        }
    }
    
    file << "Free blocks: " << free_count << std::endl;
    file << "Free memory: " << free_memory << " bytes" << std::endl;
}

void memory_manager::warmup(std::size_t iterations) {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    std::vector<void*> allocations;
    allocations.reserve(iterations);
    
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<> size_dist(64, 1024);
    
    for (std::size_t i = 0; i < iterations; ++i) {
        std::size_t size = size_dist(gen);
        void* ptr = allocate(size, alignof(std::max_align_t), nullptr, 0, nullptr);
        if (ptr) {
            allocations.push_back(ptr);
        }
    }
    
    for (void* ptr : allocations) {
        deallocate(ptr, nullptr, 0, nullptr);
    }
}

std::size_t memory_manager::defragment() {
    std::unique_lock<std::mutex> lock;
    if (thread_safe_) lock = std::unique_lock<std::mutex>(mutex_);
    
    std::size_t moves = 0;
    block_header* current = allocated_list_;
    
    while (current) {
        if (current->is_free) {
            merge_free_blocks(current);
            ++moves;
        }
        current = current->next;
    }
    
    return moves;
}

std::size_t memory_manager::page_size() {
#ifdef __linux__
    static std::size_t size = sysconf(_SC_PAGESIZE);
    return size;
#else
    return 4096;
#endif
}

std::size_t memory_manager::guard_page_size() {
    return page_size();
}

// ============ 私有方法实现 ============

memory_manager::block_header* memory_manager::find_free_block(std::size_t size, std::size_t alignment) {
    std::size_t index = get_free_list_index(size);
    
    switch (policy_) {
        case allocation_policy::first_fit: {
            for (std::size_t i = index; i < free_lists_.size(); ++i) {
                free_node* node = free_lists_[i];
                while (node) {
                    if (node->block->size >= size) {
                        uintptr_t data_start = reinterpret_cast<uintptr_t>(node->block->data());
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        std::size_t required = size + (aligned_start - data_start);
                        
                        if (node->block->size >= required) {
                            return node->block;
                        }
                    }
                    node = node->next;
                }
            }
            break;
        }
        
        case allocation_policy::best_fit: {
            block_header* best = nullptr;
            std::size_t best_size = std::numeric_limits<std::size_t>::max();
            
            for (std::size_t i = index; i < free_lists_.size(); ++i) {
                free_node* node = free_lists_[i];
                while (node) {
                    if (node->block->size >= size && node->block->size < best_size) {
                        uintptr_t data_start = reinterpret_cast<uintptr_t>(node->block->data());
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        std::size_t required = size + (aligned_start - data_start);
                        
                        if (node->block->size >= required) {
                            best = node->block;
                            best_size = node->block->size;
                        }
                    }
                    node = node->next;
                }
            }
            return best;
        }
        
        case allocation_policy::worst_fit: {
            block_header* worst = nullptr;
            std::size_t worst_size = 0;
            
            for (int i = free_lists_.size() - 1; i >= static_cast<int>(index); --i) {
                free_node* node = free_lists_[i];
                while (node) {
                    if (node->block->size >= size && node->block->size > worst_size) {
                        uintptr_t data_start = reinterpret_cast<uintptr_t>(node->block->data());
                        uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                        std::size_t required = size + (aligned_start - data_start);
                        
                        if (node->block->size >= required) {
                            worst = node->block;
                            worst_size = node->block->size;
                        }
                    }
                    node = node->next;
                }
            }
            return worst;
        }
        
        case allocation_policy::segregated_fit: {
            free_node* node = free_lists_[index];
            while (node) {
                if (node->block->size >= size) {
                    uintptr_t data_start = reinterpret_cast<uintptr_t>(node->block->data());
                    uintptr_t aligned_start = (data_start + alignment - 1) & ~(alignment - 1);
                    std::size_t required = size + (aligned_start - data_start);
                    
                    if (node->block->size >= required) {
                        return node->block;
                    }
                }
                node = node->next;
            }
            break;
        }
    }
    
    return nullptr;
}

memory_manager::block_header* memory_manager::split_block(block_header* block, std::size_t size) {
    std::size_t remaining = block->size - size - sizeof(block_header);
    
    if (remaining < 16) {  // 剩余太小，不分割
        return block;
    }
    
    // 创建新块
    block_header* new_block = reinterpret_cast<block_header*>(
        reinterpret_cast<uintptr_t>(block->data()) + size);
    
    // 初始化新块
    new_block->size = remaining;
    new_block->actual_size = remaining + sizeof(block_header);
    new_block->is_free = true;
    new_block->magic = block_header::MAGIC_NUMBER;
    new_block->is_guarded = block->is_guarded;
    
    // 调整原块大小
    block->size = size;
    block->actual_size = size + sizeof(block_header);
    
    // 更新链表
    new_block->next = block->next;
    new_block->prev = block;
    
    if (block->next) {
        block->next->prev = new_block;
    }
    block->next = new_block;
    
    return block;
}

void memory_manager::merge_free_blocks(block_header* block) {
    // 向后合并
    block_header* next_block = block->next;
    while (next_block && next_block->is_free) {
        if (next_block->magic != block_header::MAGIC_NUMBER &&
            next_block->magic != block_header::FREE_MAGIC) {
            break;
        }
        
        // 合并
        block->size += sizeof(block_header) + next_block->size;
        block->actual_size = sizeof(block_header) + block->size;
        
        // 更新链表
        block->next = next_block->next;
        if (next_block->next) {
            next_block->next->prev = block;
        }
        
        // 从空闲链表移除
        remove_from_free_list(next_block);
        
        next_block = block->next;
    }
    
    // 向前合并
    block_header* prev_block = block->prev;
    while (prev_block && prev_block->is_free) {
        if (prev_block->magic != block_header::MAGIC_NUMBER &&
            prev_block->magic != block_header::FREE_MAGIC) {
            break;
        }
        
        // 合并到前一个块
        prev_block->size += sizeof(block_header) + block->size;
        prev_block->actual_size = sizeof(block_header) + prev_block->size;
        
        // 更新链表
        prev_block->next = block->next;
        if (block->next) {
            block->next->prev = prev_block;
        }
        
        // 从空闲链表移除当前块
        remove_from_free_list(block);
        
        block = prev_block;
        prev_block = block->prev;
    }
}

void memory_manager::add_to_free_list(block_header* block) {
    std::size_t index = get_free_list_index(block->size);
    free_node* new_node = new free_node(block);
    
    new_node->next = free_lists_[index];
    free_lists_[index] = new_node;
}

void memory_manager::remove_from_free_list(block_header* block) {
    std::size_t index = get_free_list_index(block->size);
    free_node* prev = nullptr;
    free_node* current = free_lists_[index];
    
    while (current) {
        if (current->block == block) {
            if (prev) {
                prev->next = current->next;
            } else {
                free_lists_[index] = current->next;
            }
            delete current;
            return;
        }
        prev = current;
        current = current->next;
    }
}

void memory_manager::add_to_allocated_list(block_header* block) {
    block->next = allocated_list_;
    block->prev = nullptr;
    
    if (allocated_list_) {
        allocated_list_->prev = block;
    }
    
    allocated_list_ = block;
    last_allocated_ = block;
}

void memory_manager::remove_from_allocated_list(block_header* block) {
    if (block->prev) {
        block->prev->next = block->next;
    } else {
        // 是链表头
        if (allocated_list_ == block) {
            allocated_list_ = block->next;
        }
    }
    
    if (block->next) {
        block->next->prev = block->prev;
    }
    
    block->prev = nullptr;
    block->next = nullptr;
}

void memory_manager::validate_block(block_header* block) const {
    if (!block) {
        throw invalid_pointer_exception("Null block pointer");
    }
    
    if (block->magic != block_header::MAGIC_NUMBER &&
        block->magic != block_header::FREE_MAGIC) {
        throw heap_corruption_exception("Block magic number corrupted");
    }
    
    if (call_validate_callback(block->data(), block->size)) {
        throw heap_corruption_exception("Block validation failed");
    }
}

void memory_manager::update_stats_on_allocate(std::size_t size) {
    stats_.total_allocated += size;
    stats_.current_used += size;
    stats_.allocation_count++;
    
    if (stats_.current_used > stats_.peak_used) {
        stats_.peak_used = stats_.current_used;
    }
    
    stats_.fragmentation = calculate_fragmentation();
    stats_.overhead_bytes += sizeof(block_header);
}

void memory_manager::update_stats_on_free(std::size_t size) {
    stats_.total_freed += size;
    stats_.current_used -= size;
    stats_.free_count++;
    
    stats_.fragmentation = calculate_fragmentation();
    stats_.overhead_bytes -= sizeof(block_header);
}

std::size_t memory_manager::calculate_fragmentation() const {
    std::size_t free_memory = 0;
    std::size_t largest_free = 0;
    
    for (const auto& list : free_lists_) {
        free_node* node = list;
        while (node) {
            free_memory += node->block->size;
            if (node->block->size > largest_free) {
                largest_free = node->block->size;
            }
            node = node->next;
        }
    }
    
    if (free_memory == 0) return 0;
    return 100 - (largest_free * 100 / free_memory);
}

void memory_manager::call_error_callback(const std::string& error, const std::string& message) const {
    ++stats_.failed_allocations;
    
    if (error_callback_) {
        error_callback_(error, message);
    } else {
        std::cerr << "Memory Error: " << error << " - " << message << std::endl;
    }
}

void memory_manager::call_allocation_callback(void* ptr, std::size_t size, 
                                             const char* file, int line) const {
    if (allocation_callback_) {
        allocation_callback_(ptr, size, file ? file : "", line);
    }
}

void memory_manager::call_free_callback(void* ptr, const char* file, int line) const {
    if (free_callback_) {
        free_callback_(ptr, file ? file : "", line);
    }
}

bool memory_manager::call_validate_callback(void* ptr, std::size_t size) const {
    if (validate_callback_) {
        return !validate_callback_(ptr, size);
    }
    return false;
}

std::size_t memory_manager::align_size(std::size_t size, std::size_t alignment) {
    if (alignment == 0) {
        alignment = alignof(std::max_align_t);
    }
    
    return ((size + alignment - 1) / alignment) * alignment;
}

std::size_t memory_manager::get_free_list_index(std::size_t size) {
    for (std::size_t i = 0; i < 64; ++i) {
        if (size <= (static_cast<std::size_t>(1) << (4 + i))) {
            return i;
        }
    }
    return 63;
}

std::vector<void*> memory_manager::get_call_stack(std::size_t max_depth) {
    std::vector<void*> stack;
    
#ifdef __linux__
    stack.resize(max_depth);
    int depth = backtrace(stack.data(), max_depth);
    stack.resize(depth);
#else
    // 其他平台可能没有backtrace
    stack.clear();
#endif
    
    return stack;
}

// ============ memory_pool 实现 ============

memory_pool::memory_pool(const memory_pool_config& config) : config_(config) {
    // 验证配置
    if (config_.block_size == 0) {
        throw std::invalid_argument("Block size cannot be zero");
    }
    
    if (config_.block_count == 0) {
        throw std::invalid_argument("Block count cannot be zero");
    }
    
    // 对齐必须是2的幂
    if (config_.alignment != 0 && (config_.alignment & (config_.alignment - 1)) != 0) {
        throw std::invalid_argument("Alignment must be power of two");
    }
    
    // 计算总大小
    std::size_t block_actual_size = config_.block_size;
    if (config_.alignment > 0) {
        block_actual_size = ((block_actual_size + config_.alignment - 1) / config_.alignment) * config_.alignment;
    }
    
    total_size_ = config_.block_count * (sizeof(pool_block) + block_actual_size);
    
    // 对齐到页面
    std::size_t page_sz = memory_manager::page_size();
    total_size_ = ((total_size_ + page_sz - 1) / page_sz) * page_sz;
    
#ifdef __linux__
    // 分配内存
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    base_address_ = mmap(nullptr, total_size_, PROT_READ | PROT_WRITE, flags, -1, 0);
    
    if (base_address_ == MAP_FAILED) {
        throw out_of_memory_exception("Failed to allocate memory pool");
    }
#else
    base_address_ = std::aligned_alloc(page_sz, total_size_);
    if (!base_address_) {
        throw out_of_memory_exception("Failed to allocate memory pool");
    }
#endif
    
    // 初始化块数组
    blocks_ = static_cast<pool_block*>(base_address_);
    free_count_ = config_.block_count;
    free_list_ = nullptr;
    
    // 构建空闲链表
    for (std::size_t i = 0; i < config_.block_count; ++i) {
        pool_block* block = &blocks_[i];
        block->index = i;
        block->is_free = true;
        block->next = free_list_;
        free_list_ = block;
    }
    
    // 如果需要，清零内存
    if (config_.zero_on_alloc) {
        std::memset(base_address_, 0, total_size_);
    }
    
    initialized_ = true;
}

memory_pool::~memory_pool() {
    if (!initialized_) return;
    
    // 检查是否还有未释放的块
    if (free_count_ != config_.block_count) {
        std::cerr << "Warning: Memory pool destroyed with " 
                  << (config_.block_count - free_count_) 
                  << " blocks still in use" << std::endl;
    }
    
#ifdef __linux__
    munmap(base_address_, total_size_);
#else
    std::free(base_address_);
#endif
    
    initialized_ = false;
}

memory_pool::memory_pool(memory_pool&& other) noexcept
    : base_address_(other.base_address_),
      total_size_(other.total_size_),
      blocks_(other.blocks_),
      free_list_(other.free_list_),
      free_count_(other.free_count_),
      config_(std::move(other.config_)),
      initialized_(other.initialized_) {
    
    other.base_address_ = nullptr;
    other.blocks_ = nullptr;
    other.free_list_ = nullptr;
    other.initialized_ = false;
}

memory_pool& memory_pool::operator=(memory_pool&& other) noexcept {
    if (this != &other) {
        // 清理当前对象
        this->~memory_pool();
        
        // 移动成员
        base_address_ = other.base_address_;
        total_size_ = other.total_size_;
        blocks_ = other.blocks_;
        free_list_ = other.free_list_;
        free_count_ = other.free_count_;
        config_ = std::move(other.config_);
        initialized_ = other.initialized_;
        
        other.base_address_ = nullptr;
        other.blocks_ = nullptr;
        other.free_list_ = nullptr;
        other.initialized_ = false;
    }
    return *this;
}

void* memory_pool::allocate(std::size_t size, const char* file, int line) {
    if (size > config_.block_size) {
        throw std::invalid_argument("Requested size exceeds block size");
    }
    
    std::unique_lock<std::mutex> lock;
    if (config_.thread_safe) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 检查池是否已满
    if (free_count_ == 0) {
        if (config_.can_grow) {
            grow_pool();
        } else {
            throw out_of_memory_exception("Memory pool is full");
        }
    }
    
    // 从空闲链表获取块
    if (!free_list_) {
        throw out_of_memory_exception("No free blocks available");
    }
    
    pool_block* block = free_list_;
    free_list_ = block->next;
    block->is_free = false;
    --free_count_;
    
    // 如果需要，清零内存
    if (config_.zero_on_alloc) {
        std::memset(block->data(), 0, config_.block_size);
    }
    
    return block->data();
}

void memory_pool::deallocate(void* ptr, const char* file, int line) {
    if (!ptr) return;
    
    // 检查指针是否在池中
    if (!is_pointer_in_pool(ptr)) {
        throw invalid_pointer_exception("Pointer not in memory pool");
    }
    
    std::unique_lock<std::mutex> lock;
    if (config_.thread_safe) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 找到对应的块
    pool_block* block = find_block(ptr);
    if (!block) {
        throw invalid_pointer_exception("Failed to find block for pointer");
    }
    
    if (block->is_free) {
        throw double_free_exception("Block already freed");
    }
    
    // 标记为空闲
    block->is_free = true;
    
    // 如果需要，清零内存
    if (config_.zero_on_free) {
        std::memset(block->data(), 0, config_.block_size);
    }
    
    // 添加到空闲链表
    block->next = free_list_;
    free_list_ = block;
    ++free_count_;
}

void memory_pool::reset(bool zero_memory) {
    std::unique_lock<std::mutex> lock;
    if (config_.thread_safe) lock = std::unique_lock<std::mutex>(mutex_);
    
    // 重置所有块
    free_list_ = nullptr;
    free_count_ = config_.block_count;
    
    for (std::size_t i = 0; i < config_.block_count; ++i) {
        pool_block* block = &blocks_[i];
        block->is_free = true;
        block->next = free_list_;
        free_list_ = block;
    }
    
    // 如果需要，清零内存
    if (zero_memory) {
        std::memset(base_address_, 0, total_size_);
    }
}

void memory_pool::grow_pool() {
    // 计算新大小
    std::size_t new_block_count = config_.block_count + config_.grow_increment;
    std::size_t new_total_size = new_block_count * 
                                 (sizeof(pool_block) + config_.block_size);
    
    // 对齐到页面
    std::size_t page_sz = memory_manager::page_size();
    new_total_size = ((new_total_size + page_sz - 1) / page_sz) * page_sz;
    
#ifdef __linux__
    // 重新映射内存
    void* new_address = mremap(base_address_, total_size_, new_total_size, MREMAP_MAYMOVE);
    if (new_address == MAP_FAILED) {
        throw out_of_memory_exception("Failed to grow memory pool");
    }
    
    base_address_ = new_address;
#else
    // 重新分配内存
    void* new_address = std::aligned_alloc(page_sz, new_total_size);
    if (!new_address) {
        throw out_of_memory_exception("Failed to grow memory pool");
    }
    
    // 复制数据
    std::memcpy(new_address, base_address_, total_size_);
    std::free(base_address_);
    base_address_ = new_address;
#endif
    
    // 更新块数组
    blocks_ = static_cast<pool_block*>(base_address_);
    
    // 添加新块到空闲链表
    for (std::size_t i = config_.block_count; i < new_block_count; ++i) {
        pool_block* block = &blocks_[i];
        block->index = i;
        block->is_free = true;
        block->next = free_list_;
        free_list_ = block;
        ++free_count_;
    }
    
    // 更新配置
    config_.block_count = new_block_count;
    total_size_ = new_total_size;
}

bool memory_pool::is_pointer_in_pool(void* ptr) const {
    uintptr_t ptr_val = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t base_val = reinterpret_cast<uintptr_t>(base_address_);
    uintptr_t end_val = base_val + total_size_;
    
    return ptr_val >= base_val && ptr_val < end_val;
}

memory_pool::pool_block* memory_pool::find_block(void* ptr) const {
    uintptr_t ptr_val = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t base_val = reinterpret_cast<uintptr_t>(base_address_);
    
    // 计算偏移
    std::size_t offset = ptr_val - base_val;
    
    // 检查是否指向数据区域
    if (offset % (sizeof(pool_block) + config_.block_size) < sizeof(pool_block)) {
        return nullptr;
    }
    
    // 计算块索引
    std::size_t block_index = offset / (sizeof(pool_block) + config_.block_size);
    
    if (block_index >= config_.block_count) {
        return nullptr;
    }
    
    return &blocks_[block_index];
}

// ============ 全局管理器 ============

namespace global {
    namespace {
        memory_manager* global_manager = nullptr;
        std::mutex global_mutex;
        
        // 默认错误回调
        void default_error_callback(const std::string& error, const std::string& message) {
            std::cerr << "Memory Error: " << error << " - " << message << std::endl;
        }
    }
    
    void set_manager(memory_manager* manager) {
        std::lock_guard<std::mutex> lock(global_mutex);
        global_manager = manager;
        
        if (global_manager) {
            global_manager->set_error_callback(default_error_callback);
        }
    }
    
    memory_manager* get_manager() {
        std::lock_guard<std::mutex> lock(global_mutex);
        return global_manager;
    }
    
    void* allocate(std::size_t size, std::size_t alignment,
                  const char* file, int line, const char* function) {
        memory_manager* manager = get_manager();
        if (manager) {
            return manager->allocate(size, alignment, file, line, function);
        } else {
            // 使用系统分配器
            return aligned_allocate(size, alignment);
        }
    }
    
    void deallocate(void* ptr, const char* file, int line, const char* function) {
        if (!ptr) return;
        
        memory_manager* manager = get_manager();
        if (manager) {
            manager->deallocate(ptr, file, line, function);
        } else {
            // 使用系统释放器
            std::free(ptr);
        }
    }
    
    void* reallocate(void* ptr, std::size_t new_size,
                    const char* file, int line, const char* function) {
        memory_manager* manager = get_manager();
        if (manager) {
            return manager->reallocate(ptr, new_size, file, line, function);
        } else {
            // 使用系统重新分配
            void* new_ptr = std::realloc(ptr, new_size);
            if (!new_ptr && new_size > 0) {
                throw out_of_memory_exception("System realloc failed");
            }
            return new_ptr;
        }
    }
}

// ============ 对齐分配工具函数 ============

void* aligned_allocate(std::size_t size, std::size_t alignment) {
    if (alignment == 0) {
        alignment = alignof(std::max_align_t);
    }
    
    // 检查对齐是否是2的幂
    if ((alignment & (alignment - 1)) != 0) {
        throw std::invalid_argument("Alignment must be power of two");
    }
    
    void* ptr = nullptr;
    
#ifdef _MSC_VER
    ptr = _aligned_malloc(size, alignment);
#elif defined(__linux__)
    if (posix_memalign(&ptr, alignment, size) != 0) {
        ptr = nullptr;
    }
#else
    // 通用实现
    std::size_t total_size = size + alignment + sizeof(void*);
    void* raw_ptr = std::malloc(total_size);
    if (!raw_ptr) return nullptr;
    
    uintptr_t raw_addr = reinterpret_cast<uintptr_t>(raw_ptr);
    uintptr_t aligned_addr = (raw_addr + alignment + sizeof(void*) - 1) & ~(alignment - 1);
    void** header = reinterpret_cast<void**>(aligned_addr - sizeof(void*));
    *header = raw_ptr;
    
    ptr = reinterpret_cast<void*>(aligned_addr);
#endif
    
    if (!ptr) {
        throw out_of_memory_exception("Aligned allocation failed");
    }
    
    return ptr;
}

void aligned_deallocate(void* ptr, std::size_t size, std::size_t alignment) {
    if (!ptr) return;
    
#ifdef _MSC_VER
    _aligned_free(ptr);
#elif defined(__linux__)
    std::free(ptr);
#else
    // 通用实现
    uintptr_t aligned_addr = reinterpret_cast<uintptr_t>(ptr);
    void** header = reinterpret_cast<void**>(aligned_addr - sizeof(void*));
    void* raw_ptr = *header;
    std::free(raw_ptr);
#endif
}

} // namespace memory


