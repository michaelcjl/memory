#ifndef MEMORY_MANAGER_HPP
#define MEMORY_MANAGER_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <functional>
#include <vector>
#include <string>
#include <chrono>
#include <mutex>
#include <atomic>
#include <type_traits>
#include <iostream>
#include <unordered_map>
#include <stack>
#include <algorithm>
#include <exception>
#include <stdexcept>

#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace memory {

// ============ 异常类定义 ============
class memory_exception : public std::runtime_error {
public:
    explicit memory_exception(const std::string& msg) : std::runtime_error(msg) {}
};

class out_of_memory_exception : public memory_exception {
public:
    explicit out_of_memory_exception(const std::string& msg = "Out of memory") 
        : memory_exception(msg) {}
};

class invalid_pointer_exception : public memory_exception {
public:
    explicit invalid_pointer_exception(const std::string& msg = "Invalid pointer") 
        : memory_exception(msg) {}
};

class double_free_exception : public memory_exception {
public:
    explicit double_free_exception(const std::string& msg = "Double free detected") 
        : memory_exception(msg) {}
};

class heap_corruption_exception : public memory_exception {
public:
    explicit heap_corruption_exception(const std::string& msg = "Heap corruption detected") 
        : memory_exception(msg) {}
};

// ============ 策略枚举 ============
enum class allocation_policy {
    first_fit,
    best_fit,
    worst_fit,
    next_fit,
    segregated_fit
};

// ============ 内存池配置 ============
struct memory_pool_config {
    std::size_t block_size = 256;
    std::size_t block_count = 1024;
    std::size_t alignment = alignof(std::max_align_t);
    bool thread_safe = true;
    bool zero_on_alloc = true;
    bool zero_on_free = false;
    bool use_guard_pages = false;
    bool can_grow = true;
    std::size_t grow_increment = 256;
    
    memory_pool_config() = default;
    
    memory_pool_config(std::size_t bs, std::size_t bc) 
        : block_size(bs), block_count(bc) {}
};

// ============ 统计信息 ============
struct memory_stats {
    std::size_t total_allocated = 0;
    std::size_t total_freed = 0;
    std::size_t current_used = 0;
    std::size_t peak_used = 0;
    std::size_t allocation_count = 0;
    std::size_t free_count = 0;
    std::size_t failed_allocations = 0;
    std::size_t fragmentation = 0;  // 0-100%
    std::size_t overhead_bytes = 0;
    std::chrono::system_clock::time_point start_time;
    std::chrono::system_clock::time_point last_reset_time;
    
    memory_stats() {
        start_time = std::chrono::system_clock::now();
        last_reset_time = start_time;
    }
};

// ============ 内存块信息 ============
struct allocation_info {
    void* address = nullptr;
    std::size_t size = 0;
    std::size_t actual_size = 0;
    std::size_t alignment = 0;
    std::chrono::system_clock::time_point allocation_time;
    std::string file;
    int line = 0;
    std::string function;
    bool is_freed = false;
    std::vector<void*> call_stack;
    
    allocation_info() = default;
    
    allocation_info(void* addr, std::size_t sz, const std::string& f, int l, const std::string& func)
        : address(addr), size(sz), file(f), line(l), function(func) {
        allocation_time = std::chrono::system_clock::now();
    }
};

// ============ 内存泄漏信息 ============
struct leak_info {
    void* address = nullptr;
    std::size_t size = 0;
    std::chrono::system_clock::time_point allocation_time;
    std::string file;
    int line = 0;
    std::string function;
    std::vector<void*> call_stack;
    
    leak_info() = default;
    
    leak_info(const allocation_info& info) 
        : address(info.address),
          size(info.size),
          allocation_time(info.allocation_time),
          file(info.file),
          line(info.line),
          function(info.function),
          call_stack(info.call_stack) {}
};

// ============ 回调函数类型 ============
using error_callback_t = std::function<void(const std::string&, const std::string&)>;
using allocation_callback_t = std::function<void(void*, std::size_t, const std::string&, int)>;
using free_callback_t = std::function<void(void*, const std::string&, int)>;
using validate_callback_t = std::function<bool(void*, std::size_t)>;

// ============ 内存管理器接口 ============
class memory_manager_base {
public:
    virtual ~memory_manager_base() = default;
    
    virtual void* allocate(std::size_t size, std::size_t alignment, 
                          const char* file, int line, const char* function) = 0;
    virtual void deallocate(void* ptr, const char* file, int line, const char* function) = 0;
    virtual void* reallocate(void* ptr, std::size_t new_size, 
                            const char* file, int line, const char* function) = 0;
    
    virtual memory_stats get_stats() const = 0;
    virtual void reset_stats() = 0;
    
    virtual std::vector<allocation_info> get_allocations() const = 0;
    virtual std::vector<leak_info> detect_leaks() const = 0;
    
    virtual bool validate_heap() const = 0;
    virtual bool validate_pointer(void* ptr) const = 0;
};

// ============ 通用内存管理器 ============
class memory_manager : public memory_manager_base {
private:
    // 内存块头
    struct block_header {
        static constexpr uint32_t MAGIC_NUMBER = 0xDEADC0DE;
        static constexpr uint32_t FREE_MAGIC = 0xFREED00D;
        
        block_header* next = nullptr;
        block_header* prev = nullptr;
        std::size_t size = 0;
        std::size_t actual_size = 0;
        uint32_t magic = MAGIC_NUMBER;
        bool is_free = false;
        bool is_guarded = false;
        std::chrono::system_clock::time_point allocation_time;
        const char* file = nullptr;
        int line = 0;
        const char* function = nullptr;
        std::size_t guard_front = 0;
        std::size_t guard_back = 0;
        
        block_header() = default;
        
        void* data() { return reinterpret_cast<void*>(this + 1); }
        const void* data() const { return reinterpret_cast<const void*>(this + 1); }
    };
    
    // 空闲链表节点
    struct free_node {
        block_header* block = nullptr;
        free_node* next = nullptr;
        
        free_node(block_header* blk) : block(blk) {}
    };
    
    // 线程安全包装
    template<typename T>
    class thread_safe_wrapper {
    private:
        mutable std::mutex mutex_;
        T value_;
        
    public:
        thread_safe_wrapper() = default;
        explicit thread_safe_wrapper(const T& value) : value_(value) {}
        
        template<typename F>
        auto lock(F&& func) -> decltype(func(value_)) {
            std::lock_guard<std::mutex> lock(mutex_);
            return func(value_);
        }
        
        template<typename F>
        auto lock(F&& func) const -> decltype(func(value_)) {
            std::lock_guard<std::mutex> lock(mutex_);
            return func(value_);
        }
        
        T get() const {
            return lock([](const T& v) { return v; });
        }
        
        void set(const T& value) {
            lock([&](T& v) { v = value; });
        }
    };

public:
    explicit memory_manager(allocation_policy policy = allocation_policy::segregated_fit,
                           bool thread_safe = true);
    ~memory_manager();
    
    // 删除拷贝构造和赋值
    memory_manager(const memory_manager&) = delete;
    memory_manager& operator=(const memory_manager&) = delete;
    
    // 移动构造和赋值
    memory_manager(memory_manager&& other) noexcept;
    memory_manager& operator=(memory_manager&& other) noexcept;
    
    // 核心接口实现
    void* allocate(std::size_t size, std::size_t alignment, 
                  const char* file, int line, const char* function) override;
    void deallocate(void* ptr, const char* file, int line, const char* function) override;
    void* reallocate(void* ptr, std::size_t new_size, 
                    const char* file, int line, const char* function) override;
    
    // 统计信息
    memory_stats get_stats() const override;
    void reset_stats() override;
    
    // 分配信息查询
    std::vector<allocation_info> get_allocations() const override;
    std::vector<leak_info> detect_leaks() const override;
    
    // 验证
    bool validate_heap() const override;
    bool validate_pointer(void* ptr) const override;
    
    // 配置
    void set_policy(allocation_policy policy);
    void set_limit(std::size_t limit);
    void set_cache_size(std::size_t size);
    
    // 回调设置
    void set_error_callback(error_callback_t callback);
    void set_allocation_callback(allocation_callback_t callback);
    void set_free_callback(free_callback_t callback);
    void set_validate_callback(validate_callback_t callback);
    
    // 高级功能
    void dump_state(const std::string& filename) const;
    void warmup(std::size_t iterations);
    std::size_t defragment();
    
    // 工具函数
    static std::size_t page_size();
    static std::size_t guard_page_size();
    
private:
    // 内部实现函数
    block_header* find_free_block(std::size_t size, std::size_t alignment);
    block_header* split_block(block_header* block, std::size_t size);
    void merge_free_blocks(block_header* block);
    void add_to_free_list(block_header* block);
    void remove_from_free_list(block_header* block);
    void add_to_allocated_list(block_header* block);
    void remove_from_allocated_list(block_header* block);
    
    void validate_block(block_header* block) const;
    void update_stats_on_allocate(std::size_t size);
    void update_stats_on_free(std::size_t size);
    std::size_t calculate_fragmentation() const;
    
    void call_error_callback(const std::string& error, const std::string& message) const;
    void call_allocation_callback(void* ptr, std::size_t size, 
                                 const char* file, int line) const;
    void call_free_callback(void* ptr, const char* file, int line) const;
    bool call_validate_callback(void* ptr, std::size_t size) const;
    
    static std::size_t align_size(std::size_t size, std::size_t alignment);
    static std::size_t get_free_list_index(std::size_t size);
    static std::vector<void*> get_call_stack(std::size_t max_depth = 32);
    
    // 成员变量
    allocation_policy policy_ = allocation_policy::segregated_fit;
    bool thread_safe_ = true;
    std::size_t heap_limit_ = 0;
    std::size_t cache_size_ = 1024 * 1024;
    
    // 链表
    block_header* allocated_list_ = nullptr;
    std::vector<free_node*> free_lists_;
    std::vector<std::size_t> free_list_sizes_;
    
    // 统计
    memory_stats stats_;
    
    // 回调
    error_callback_t error_callback_;
    allocation_callback_t allocation_callback_;
    free_callback_t free_callback_;
    validate_callback_t validate_callback_;
    
    // 线程安全
    mutable std::mutex mutex_;
    
    // 性能优化
    block_header* last_allocated_ = nullptr;
    
    // 内部状态
    bool initialized_ = false;
};

// ============ 内存池 ============
class memory_pool {
private:
    struct pool_block {
        pool_block* next = nullptr;
        bool is_free = true;
        std::size_t index = 0;
        
        void* data() { return reinterpret_cast<void*>(this + 1); }
        const void* data() const { return reinterpret_cast<const void*>(this + 1); }
    };

public:
    explicit memory_pool(const memory_pool_config& config = memory_pool_config());
    ~memory_pool();
    
    // 删除拷贝构造和赋值
    memory_pool(const memory_pool&) = delete;
    memory_pool& operator=(const memory_pool&) = delete;
    
    // 移动构造和赋值
    memory_pool(memory_pool&& other) noexcept;
    memory_pool& operator=(memory_pool&& other) noexcept;
    
    // 接口
    void* allocate(std::size_t size, const char* file, int line);
    void deallocate(void* ptr, const char* file, int line);
    void reset(bool zero_memory = true);
    
    // 统计
    std::size_t free_count() const { return free_count_; }
    std::size_t total_count() const { return config_.block_count; }
    std::size_t used_count() const { return config_.block_count - free_count_; }
    
    const memory_pool_config& config() const { return config_; }

private:
    void* base_address_ = nullptr;
    std::size_t total_size_ = 0;
    pool_block* blocks_ = nullptr;
    pool_block* free_list_ = nullptr;
    std::size_t free_count_ = 0;
    memory_pool_config config_;
    mutable std::mutex mutex_;
    bool initialized_ = false;
    
    void grow_pool();
    bool is_pointer_in_pool(void* ptr) const;
    pool_block* find_block(void* ptr) const;
};

// ============ 智能分配器 ============
template<typename T>
class allocator {
private:
    memory_manager* manager_ = nullptr;
    memory_pool* pool_ = nullptr;
    
public:
    using value_type = T;
    using pointer = T*;
    using const_pointer = const T*;
    using reference = T&;
    using const_reference = const T&;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    
    template<typename U>
    struct rebind {
        using other = allocator<U>;
    };
    
    allocator(memory_manager* manager = nullptr) : manager_(manager) {}
    allocator(memory_pool* pool) : pool_(pool) {}
    allocator(const allocator& other) = default;
    
    template<typename U>
    allocator(const allocator<U>& other) 
        : manager_(other.manager()), pool_(other.pool()) {}
    
    pointer allocate(size_type n) {
        if (n == 0) return nullptr;
        
        std::size_t size = n * sizeof(T);
        void* ptr = nullptr;
        
        if (pool_) {
            ptr = pool_->allocate(size, __FILE__, __LINE__);
        } else if (manager_) {
            ptr = manager_->allocate(size, alignof(T), __FILE__, __LINE__, __func__);
        } else {
            // 使用系统分配器
            ptr = std::allocator<T>().allocate(n);
        }
        
        if (!ptr) {
            throw out_of_memory_exception("Failed to allocate memory");
        }
        
        return static_cast<pointer>(ptr);
    }
    
    void deallocate(pointer p, size_type n) {
        if (!p) return;
        
        if (pool_) {
            pool_->deallocate(p, __FILE__, __LINE__);
        } else if (manager_) {
            manager_->deallocate(p, __FILE__, __LINE__, __func__);
        } else {
            std::allocator<T>().deallocate(p, n);
        }
    }
    
    template<typename U, typename... Args>
    void construct(U* p, Args&&... args) {
        new(p) U(std::forward<Args>(args)...);
    }
    
    template<typename U>
    void destroy(U* p) {
        p->~U();
    }
    
    memory_manager* manager() const { return manager_; }
    memory_pool* pool() const { return pool_; }
    
    bool operator==(const allocator& other) const {
        return manager_ == other.manager_ && pool_ == other.pool_;
    }
    
    bool operator!=(const allocator& other) const {
        return !(*this == other);
    }
};

// ============ 智能指针 ============
template<typename T>
class managed_ptr {
private:
    T* ptr_ = nullptr;
    memory_manager* manager_ = nullptr;
    
public:
    managed_ptr() = default;
    
    explicit managed_ptr(memory_manager* manager, std::size_t count = 1)
        : manager_(manager) {
        if (count > 0) {
            ptr_ = static_cast<T*>(manager_->allocate(
                count * sizeof(T), alignof(T), __FILE__, __LINE__, __func__));
        }
    }
    
    ~managed_ptr() {
        reset();
    }
    
    managed_ptr(const managed_ptr&) = delete;
    managed_ptr& operator=(const managed_ptr&) = delete;
    
    managed_ptr(managed_ptr&& other) noexcept 
        : ptr_(other.ptr_), manager_(other.manager_) {
        other.ptr_ = nullptr;
        other.manager_ = nullptr;
    }
    
    managed_ptr& operator=(managed_ptr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            manager_ = other.manager_;
            other.ptr_ = nullptr;
            other.manager_ = nullptr;
        }
        return *this;
    }
    
    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    T& operator*() const { return *ptr_; }
    
    explicit operator bool() const { return ptr_ != nullptr; }
    
    void reset() {
        if (ptr_ && manager_) {
            manager_->deallocate(ptr_, __FILE__, __LINE__, __func__);
        }
        ptr_ = nullptr;
        manager_ = nullptr;
    }
    
    T* release() {
        T* temp = ptr_;
        ptr_ = nullptr;
        manager_ = nullptr;
        return temp;
    }
};

// ============ 全局管理器 ============
namespace global {
    void set_manager(memory_manager* manager);
    memory_manager* get_manager();
    
    // 全局分配函数
    void* allocate(std::size_t size, std::size_t alignment = alignof(std::max_align_t),
                  const char* file = __FILE__, int line = __LINE__, 
                  const char* function = __func__);
    void deallocate(void* ptr, const char* file = __FILE__, int line = __LINE__,
                   const char* function = __func__);
    void* reallocate(void* ptr, std::size_t new_size,
                    const char* file = __FILE__, int line = __LINE__,
                    const char* function = __func__);
}

// ============ 工具函数 ============
void* aligned_allocate(std::size_t size, std::size_t alignment);
void aligned_deallocate(void* ptr, std::size_t size, std::size_t alignment);

template<typename T>
T* allocate_aligned(std::size_t count, std::size_t alignment = alignof(T)) {
    return static_cast<T*>(aligned_allocate(count * sizeof(T), alignment));
}

template<typename T>
void deallocate_aligned(T* ptr, std::size_t count, std::size_t alignment = alignof(T)) {
    aligned_deallocate(ptr, count * sizeof(T), alignment);
}

// ============ RAII包装器 ============
template<typename T>
class scoped_allocation {
private:
    T* ptr_ = nullptr;
    memory_manager* manager_ = nullptr;
    
public:
    scoped_allocation(memory_manager* manager, std::size_t count = 1)
        : manager_(manager) {
        if (count > 0) {
            ptr_ = static_cast<T*>(manager_->allocate(
                count * sizeof(T), alignof(T), __FILE__, __LINE__, __func__));
        }
    }
    
    ~scoped_allocation() {
        if (ptr_ && manager_) {
            manager_->deallocate(ptr_, __FILE__, __LINE__, __func__);
        }
    }
    
    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    T& operator*() const { return *ptr_; }
    T& operator[](std::size_t index) const { return ptr_[index]; }
    
    explicit operator bool() const { return ptr_ != nullptr; }
    
    // 禁止拷贝
    scoped_allocation(const scoped_allocation&) = delete;
    scoped_allocation& operator=(const scoped_allocation&) = delete;
};

// ============ 调试宏 ============
#ifdef MEMORY_DEBUG
    #define MEM_ALLOC(size) \
        memory::global::allocate(size, alignof(std::max_align_t), __FILE__, __LINE__, __func__)
    
    #define MEM_FREE(ptr) \
        memory::global::deallocate(ptr, __FILE__, __LINE__, __func__)
    
    #define MEM_REALLOC(ptr, new_size) \
        memory::global::reallocate(ptr, new_size, __FILE__, __LINE__, __func__)
    
    #define MEM_NEW(T) \
        static_cast<T*>(memory::global::allocate(sizeof(T), alignof(T), __FILE__, __LINE__, __func__))
    
    #define MEM_DELETE(ptr) \
        do { \
            if (ptr) { \
                ptr->~T(); \
                memory::global::deallocate(ptr, __FILE__, __LINE__, __func__); \
            } \
        } while(0)
#else
    #define MEM_ALLOC(size) \
        memory::global::allocate(size)
    
    #define MEM_FREE(ptr) \
        memory::global::deallocate(ptr)
    
    #define MEM_REALLOC(ptr, new_size) \
        memory::global::reallocate(ptr, new_size)
    
    #define MEM_NEW(T) \
        static_cast<T*>(memory::global::allocate(sizeof(T), alignof(T)))
    
    #define MEM_DELETE(ptr) \
        do { \
            if (ptr) { \
                ptr->~T(); \
                memory::global::deallocate(ptr); \
            } \
        } while(0)
#endif

// ============ STL适配器 ============
template<typename T>
using vector = std::vector<T, allocator<T>>;

template<typename K, typename V, typename Hash = std::hash<K>, 
         typename KeyEqual = std::equal_to<K>>
using unordered_map = std::unordered_map<K, V, Hash, KeyEqual, allocator<std::pair<const K, V>>>;

template<typename T>
using basic_string = std::basic_string<T, std::char_traits<T>, allocator<T>>;

using string = basic_string<char>;
using wstring = basic_string<wchar_t>;

} // namespace memory

#endif // MEMORY_MANAGER_HPP

