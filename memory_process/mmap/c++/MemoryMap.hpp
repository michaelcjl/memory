#ifndef MEMORY_MAP_HPP
#define MEMORY_MAP_HPP

#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <chrono>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <system_error>
#include <optional>
#include <iostream>

#ifdef _WIN32
    #include <windows.h>
    #include <memoryapi.h>
#else
    #include <sys/mman.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <unistd.h>
#endif

namespace mmap {

// 前向声明
class MemoryMap;
class MemoryMapView;

// 错误码枚举
enum class ErrorCode {
    Success = 0,
    FileOpenFailed,
    FileStatFailed,
    FileTruncateFailed,
    MapFailed,
    UnmapFailed,
    SyncFailed,
    OutOfBounds,
    PermissionDenied,
    InvalidArgument,
    InsufficientMemory,
    InternalError,
    AlreadyMapped,
    NotMapped,
    PlatformError
};

// 映射模式标志
enum class MapMode : uint32_t {
    None = 0,
    ReadOnly = 1 << 0,
    ReadWrite = 1 << 1,
    CopyOnWrite = 1 << 2,
    Shared = 1 << 3,
    Private = 1 << 4,
    Anonymous = 1 << 5,
    Fixed = 1 << 6,
    NoReserve = 1 << 7,
    Sequential = 1 << 8,
    Random = 1 << 9,
    WillNeed = 1 << 10,
    DontNeed = 1 << 11,
    Locked = 1 << 12
};

// 支持位运算
inline MapMode operator|(MapMode a, MapMode b) {
    return static_cast<MapMode>(
        static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline MapMode operator&(MapMode a, MapMode b) {
    return static_cast<MapMode>(
        static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

inline bool HasMode(MapMode flags, MapMode mode) {
    return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(mode)) != 0;
}

// 同步标志
enum class SyncMode : uint32_t {
    None = 0,
    Async = 1 << 0,
    Sync = 1 << 1,
    Invalidate = 1 << 2
};

// 对齐方式
enum class Alignment {
    None,
    Page,
    CacheLine,
    Custom
};

// 统计信息
struct Statistics {
    size_t total_size = 0;
    size_t used_size = 0;
    size_t peak_size = 0;
    size_t read_count = 0;
    size_t write_count = 0;
    size_t cache_hits = 0;
    size_t cache_misses = 0;
    double avg_read_time_ms = 0.0;
    double avg_write_time_ms = 0.0;
    std::chrono::steady_clock::time_point create_time;
    std::chrono::steady_clock::time_point last_access;
    
    void update_read(size_t size, double duration_ms);
    void update_write(size_t size, double duration_ms);
    void reset();
};

// 配置选项
struct MapOptions {
    std::string filename;
    size_t size = 0;
    size_t offset = 0;
    MapMode mode = MapMode::ReadWrite | MapMode::Shared;
    Alignment alignment = Alignment::Page;
    size_t custom_alignment = 0;
    bool prefault = false;
    bool track_statistics = true;
    bool lock_on_create = false;
    size_t max_size = 0; // 0 = unlimited
    
    // 验证选项
    bool validate() const;
};

// 回调类型
using ErrorCallback = std::function<void(const MemoryMap&, ErrorCode, const std::string&)>;
using AccessCallback = std::function<void(const MemoryMap&, size_t, size_t, bool)>;
using ResizeCallback = std::function<bool(const MemoryMap&, size_t, size_t)>;

// 异常类
class MemoryMapException : public std::runtime_error {
private:
    ErrorCode error_code_;
    
public:
    MemoryMapException(ErrorCode code, const std::string& message)
        : std::runtime_error(message), error_code_(code) {}
    
    ErrorCode error_code() const { return error_code_; }
    
    static std::string error_string(ErrorCode code);
};

// 内存映射基类（RAII封装）
class MemoryMap {
public:
    // 构造函数/析构函数
    MemoryMap();
    explicit MemoryMap(const MapOptions& options);
    MemoryMap(const std::string& filename, size_t size = 0, 
              MapMode mode = MapMode::ReadWrite | MapMode::Shared);
    virtual ~MemoryMap();
    
    // 禁止拷贝
    MemoryMap(const MemoryMap&) = delete;
    MemoryMap& operator=(const MemoryMap&) = delete;
    
    // 允许移动
    MemoryMap(MemoryMap&& other) noexcept;
    MemoryMap& operator=(MemoryMap&& other) noexcept;
    
    // 映射操作
    void open(const MapOptions& options);
    void open(const std::string& filename, size_t size = 0, 
              MapMode mode = MapMode::ReadWrite | MapMode::Shared);
    void close();
    
    // 状态查询
    bool is_open() const noexcept { return is_open_; }
    bool is_readable() const noexcept { return is_readable_; }
    bool is_writable() const noexcept { return is_writable_; }
    bool is_shared() const noexcept { return is_shared_; }
    bool is_anonymous() const noexcept { return is_anonymous_; }
    
    // 属性获取
    size_t size() const noexcept { return size_; }
    size_t original_size() const noexcept { return original_size_; }
    size_t capacity() const noexcept { return capacity_; }
    const std::string& filename() const noexcept { return filename_; }
    MapMode mode() const noexcept { return mode_; }
    
    // 数据访问（带边界检查）
    template<typename T>
    T read(size_t offset) const;
    
    template<typename T>
    void write(size_t offset, const T& value);
    
    // 原始数据访问
    const void* data() const noexcept { return data_; }
    void* data() noexcept { return data_; }
    
    const void* data_at(size_t offset) const;
    void* data_at(size_t offset);
    
    // 批量操作
    size_t read(void* buffer, size_t offset, size_t size) const;
    size_t write(const void* data, size_t offset, size_t size);
    
    // 字符串操作
    std::string read_string(size_t offset, size_t max_len = 0) const;
    size_t write_string(size_t offset, const std::string& str, 
                       bool null_terminated = true);
    
    // 同步操作
    void sync(SyncMode mode = SyncMode::Sync, size_t offset = 0, size_t size = 0);
    void flush();
    
    // 内存建议
    void advise(MapMode advice, size_t offset = 0, size_t size = 0);
    
    // 锁定/解锁
    void lock(size_t offset = 0, size_t size = 0);
    void unlock(size_t offset = 0, size_t size = 0);
    
    // 调整大小
    void resize(size_t new_size);
    
    // 回调设置
    void set_error_callback(ErrorCallback callback) { error_callback_ = std::move(callback); }
    void set_access_callback(AccessCallback callback) { access_callback_ = std::move(callback); }
    void set_resize_callback(ResizeCallback callback) { resize_callback_ = std::move(callback); }
    
    // 统计信息
    const Statistics& statistics() const { return stats_; }
    void enable_statistics(bool enable = true) { options_.track_statistics = enable; }
    void reset_statistics() { stats_.reset(); }
    
    // 工具函数
    static size_t page_size();
    static size_t alignment_size(Alignment alignment, size_t custom = 0);
    static size_t align_size(size_t size, Alignment alignment, size_t custom = 0);
    
protected:
    // 内部实现
    virtual void map_impl();
    virtual void unmap_impl();
    virtual void sync_impl(size_t offset, size_t size, SyncMode mode);
    virtual void advise_impl(size_t offset, size_t size, int advice);
    virtual void lock_impl(size_t offset, size_t size);
    virtual void unlock_impl(size_t offset, size_t size);
    virtual void resize_impl(size_t new_size);
    
    // 平台特定实现
#ifdef _WIN32
    HANDLE file_handle_ = INVALID_HANDLE_VALUE;
    HANDLE mapping_handle_ = INVALID_HANDLE_VALUE;
#else
    int file_descriptor_ = -1;
#endif
    
    void* data_ = nullptr;
    size_t size_ = 0;
    size_t original_size_ = 0;
    size_t capacity_ = 0;
    size_t offset_ = 0;
    
    std::string filename_;
    MapMode mode_ = MapMode::None;
    MapOptions options_;
    
    bool is_open_ = false;
    bool is_readable_ = false;
    bool is_writable_ = false;
    bool is_shared_ = false;
    bool is_anonymous_ = false;
    
    Statistics stats_;
    
    // 回调函数
    ErrorCallback error_callback_;
    AccessCallback access_callback_;
    ResizeCallback resize_callback_;
    
    // 线程安全
    mutable std::shared_timed_mutex mutex_;
    
    // 错误处理
    void handle_error(ErrorCode code, const std::string& message) const;
    void check_bounds(size_t offset, size_t size) const;
    void check_permission(bool write) const;
    
    // 统计更新
    void update_statistics(size_t size, bool is_write, double duration_ms) const;
    
private:
    // 内部初始化
    void initialize(const MapOptions& options);
    void cleanup();
};

// 内存映射视图（只读或部分映射）
class MemoryMapView : public MemoryMap {
public:
    MemoryMapView() = default;
    MemoryMapView(const MemoryMap& parent, size_t offset, size_t size);
    MemoryMapView(const MemoryMapView&) = delete;
    MemoryMapView& operator=(const MemoryMapView&) = delete;
    MemoryMapView(MemoryMapView&&) noexcept = default;
    MemoryMapView& operator=(MemoryMapView&&) noexcept = default;
    
    ~MemoryMapView() override;
    
    // 重新映射视图
    void remap(const MemoryMap& parent, size_t offset, size_t size);
    
private:
    const MemoryMap* parent_ = nullptr;
    
    void map_impl() override;
    void unmap_impl() override;
};

// 内存映射管理器（用于管理多个映射）
class MemoryMapManager {
public:
    MemoryMapManager() = default;
    ~MemoryMapManager();
    
    // 添加/移除映射
    void add(const std::string& name, std::unique_ptr<MemoryMap> map);
    void remove(const std::string& name);
    MemoryMap* get(const std::string& name);
    const MemoryMap* get(const std::string& name) const;
    
    // 批量操作
    void sync_all(SyncMode mode = SyncMode::Sync);
    void close_all();
    void clear();
    
    // 统计信息
    Statistics global_statistics() const;
    
    // 查找
    std::vector<std::string> names() const;
    bool exists(const std::string& name) const;
    
private:
    std::unordered_map<std::string, std::unique_ptr<MemoryMap>> maps_;
    mutable std::shared_timed_mutex mutex_;
};

// 工具函数
namespace utils {
    std::string mode_to_string(MapMode mode);
    MapMode string_to_mode(const std::string& str);
    size_t get_system_page_size();
    size_t get_cache_line_size();
    bool is_power_of_two(size_t n);
    size_t next_power_of_two(size_t n);
    size_t align_up(size_t value, size_t alignment);
    size_t align_down(size_t value, size_t alignment);
}

// 内联函数实现
inline void Statistics::update_read(size_t size, double duration_ms) {
    read_count++;
    used_size += size;
    if (used_size > peak_size) peak_size = used_size;
    
    avg_read_time_ms = (avg_read_time_ms * (read_count - 1) + duration_ms) / read_count;
    last_access = std::chrono::steady_clock::now();
}

inline void Statistics::update_write(size_t size, double duration_ms) {
    write_count++;
    used_size += size;
    if (used_size > peak_size) peak_size = used_size;
    
    avg_write_time_ms = (avg_write_time_ms * (write_count - 1) + duration_ms) / write_count;
    last_access = std::chrono::steady_clock::now();
}

inline void Statistics::reset() {
    total_size = 0;
    used_size = 0;
    peak_size = 0;
    read_count = 0;
    write_count = 0;
    cache_hits = 0;
    cache_misses = 0;
    avg_read_time_ms = 0.0;
    avg_write_time_ms = 0.0;
    create_time = std::chrono::steady_clock::now();
    last_access = create_time;
}

// 模板函数实现
template<typename T>
inline T MemoryMap::read(size_t offset) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto start = std::chrono::steady_clock::now();
    
    check_bounds(offset, sizeof(T));
    check_permission(false);
    
    const T* ptr = reinterpret_cast<const T*>(static_cast<const char*>(data_) + offset);
    T value = *ptr;
    
    auto end = std::chrono::steady_clock::now();
    double duration = std::chrono::duration<double, std::milli>(end - start).count();
    
    update_statistics(sizeof(T), false, duration);
    
    if (access_callback_) {
        access_callback_(*this, offset, sizeof(T), false);
    }
    
    return value;
}

template<typename T>
inline void MemoryMap::write(size_t offset, const T& value) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto start = std::chrono::steady_clock::now();
    
    check_bounds(offset, sizeof(T));
    check_permission(true);
    
    T* ptr = reinterpret_cast<T*>(static_cast<char*>(data_) + offset);
    *ptr = value;
    
    auto end = std::chrono::steady_clock::now();
    double duration = std::chrono::duration<double, std::milli>(end - start).count();
    
    update_statistics(sizeof(T), true, duration);
    
    if (access_callback_) {
        access_callback_(*this, offset, sizeof(T), true);
    }
}

} // namespace mmap

#endif // MEMORY_MAP_HPP

