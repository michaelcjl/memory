#include "MemoryMap.hpp"
#include <cstring>
#include <algorithm>
#include <stdexcept>
#include <sstream>
#include <iomanip>

#ifdef _WIN32
    #include <io.h>
    #include <tchar.h>
#else
    #include <sys/mman.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <unistd.h>
    #include <errno.h>
#endif

namespace mmap {

// ============ MemoryMapException ============

std::string MemoryMapException::error_string(ErrorCode code) {
    static const std::unordered_map<ErrorCode, std::string> error_strings = {
        {ErrorCode::Success, "Success"},
        {ErrorCode::FileOpenFailed, "Failed to open file"},
        {ErrorCode::FileStatFailed, "Failed to get file information"},
        {ErrorCode::FileTruncateFailed, "Failed to resize file"},
        {ErrorCode::MapFailed, "Failed to map memory"},
        {ErrorCode::UnmapFailed, "Failed to unmap memory"},
        {ErrorCode::SyncFailed, "Failed to synchronize with disk"},
        {ErrorCode::OutOfBounds, "Access out of bounds"},
        {ErrorCode::PermissionDenied, "Permission denied"},
        {ErrorCode::InvalidArgument, "Invalid argument"},
        {ErrorCode::InsufficientMemory, "Insufficient memory"},
        {ErrorCode::InternalError, "Internal error"},
        {ErrorCode::AlreadyMapped, "Already mapped"},
        {ErrorCode::NotMapped, "Not mapped"},
        {ErrorCode::PlatformError, "Platform-specific error"}
    };
    
    auto it = error_strings.find(code);
    if (it != error_strings.end()) {
        return it->second;
    }
    return "Unknown error";
}

// ============ MapOptions ============

bool MapOptions::validate() const {
    if (size == 0 && filename.empty()) {
        return false; // 需要指定大小或文件名
    }
    
    if (HasMode(mode, MapMode::Shared) && HasMode(mode, MapMode::Private)) {
        return false; // 不能同时指定共享和私有
    }
    
    if (HasMode(mode, MapMode::ReadOnly) && HasMode(mode, MapMode::ReadWrite)) {
        return false; // 不能同时指定只读和读写
    }
    
    if (custom_alignment != 0 && !utils::is_power_of_two(custom_alignment)) {
        return false; // 对齐必须是2的幂
    }
    
    return true;
}

// ============ MemoryMap ============

MemoryMap::MemoryMap() 
    : stats_()
    , create_time_(std::chrono::steady_clock::now()) {
    stats_.create_time = create_time_;
    stats_.last_access = create_time_;
}

MemoryMap::MemoryMap(const MapOptions& options) 
    : MemoryMap() {
    open(options);
}

MemoryMap::MemoryMap(const std::string& filename, size_t size, MapMode mode)
    : MemoryMap() {
    MapOptions options;
    options.filename = filename;
    options.size = size;
    options.mode = mode;
    open(options);
}

MemoryMap::~MemoryMap() {
    try {
        close();
    } catch (...) {
        // 析构函数不应该抛出异常
    }
}

MemoryMap::MemoryMap(MemoryMap&& other) noexcept
    : data_(other.data_)
    , size_(other.size_)
    , original_size_(other.original_size_)
    , capacity_(other.capacity_)
    , offset_(other.offset_)
    , filename_(std::move(other.filename_))
    , mode_(other.mode_)
    , options_(std::move(other.options_))
    , is_open_(other.is_open_)
    , is_readable_(other.is_readable_)
    , is_writable_(other.is_writable_)
    , is_shared_(other.is_shared_)
    , is_anonymous_(other.is_anonymous_)
    , stats_(std::move(other.stats_))
    , error_callback_(std::move(other.error_callback_))
    , access_callback_(std::move(other.access_callback_))
    , resize_callback_(std::move(other.resize_callback_))
#ifdef _WIN32
    , file_handle_(other.file_handle_)
    , mapping_handle_(other.mapping_handle_)
#else
    , file_descriptor_(other.file_descriptor_)
#endif
    , create_time_(other.create_time_) {
    
    // 清空源对象
    other.data_ = nullptr;
    other.size_ = 0;
    other.is_open_ = false;
    
#ifdef _WIN32
    other.file_handle_ = INVALID_HANDLE_VALUE;
    other.mapping_handle_ = INVALID_HANDLE_VALUE;
#else
    other.file_descriptor_ = -1;
#endif
}

MemoryMap& MemoryMap::operator=(MemoryMap&& other) noexcept {
    if (this != &other) {
        close();
        
        data_ = other.data_;
        size_ = other.size_;
        original_size_ = other.original_size_;
        capacity_ = other.capacity_;
        offset_ = other.offset_;
        filename_ = std::move(other.filename_);
        mode_ = other.mode_;
        options_ = std::move(other.options_);
        is_open_ = other.is_open_;
        is_readable_ = other.is_readable_;
        is_writable_ = other.is_writable_;
        is_shared_ = other.is_shared_;
        is_anonymous_ = other.is_anonymous_;
        stats_ = std::move(other.stats_);
        error_callback_ = std::move(other.error_callback_);
        access_callback_ = std::move(other.access_callback_);
        resize_callback_ = std::move(other.resize_callback_);
        create_time_ = other.create_time_;
        
#ifdef _WIN32
        file_handle_ = other.file_handle_;
        mapping_handle_ = other.mapping_handle_;
#else
        file_descriptor_ = other.file_descriptor_;
#endif
        
        // 清空源对象
        other.data_ = nullptr;
        other.size_ = 0;
        other.is_open_ = false;
        
#ifdef _WIN32
        other.file_handle_ = INVALID_HANDLE_VALUE;
        other.mapping_handle_ = INVALID_HANDLE_VALUE;
#else
        other.file_descriptor_ = -1;
#endif
    }
    return *this;
}

void MemoryMap::open(const MapOptions& options) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (is_open_) {
        handle_error(ErrorCode::AlreadyMapped, "Memory map is already open");
        throw MemoryMapException(ErrorCode::AlreadyMapped, "Memory map is already open");
    }
    
    if (!options.validate()) {
        handle_error(ErrorCode::InvalidArgument, "Invalid map options");
        throw MemoryMapException(ErrorCode::InvalidArgument, "Invalid map options");
    }
    
    initialize(options);
    
    try {
        map_impl();
        is_open_ = true;
        
        if (options.track_statistics) {
            stats_.total_size = size_;
            stats_.create_time = std::chrono::steady_clock::now();
            stats_.last_access = stats_.create_time;
        }
        
    } catch (const std::exception& e) {
        cleanup();
        throw;
    }
}

void MemoryMap::open(const std::string& filename, size_t size, MapMode mode) {
    MapOptions options;
    options.filename = filename;
    options.size = size;
    options.mode = mode;
    open(options);
}

void MemoryMap::close() {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        return;
    }
    
    try {
        sync(SyncMode::Sync);
        unmap_impl();
        cleanup();
        is_open_ = false;
        
    } catch (const std::exception& e) {
        handle_error(ErrorCode::UnmapFailed, 
                    std::string("Failed to close memory map: ") + e.what());
        // 继续清理
        cleanup();
        is_open_ = false;
        throw;
    }
}

size_t MemoryMap::read(void* buffer, size_t offset, size_t size) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto start = std::chrono::steady_clock::now();
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return 0;
    }
    
    check_bounds(offset, size);
    check_permission(false);
    
    // 确保不会读取超过映射区
    size_t actual_size = std::min(size, size_ - offset);
    
    std::memcpy(buffer, static_cast<const char*>(data_) + offset, actual_size);
    
    auto end = std::chrono::steady_clock::now();
    double duration = std::chrono::duration<double, std::milli>(end - start).count();
    
    update_statistics(actual_size, false, duration);
    
    if (access_callback_) {
        access_callback_(*this, offset, actual_size, false);
    }
    
    return actual_size;
}

size_t MemoryMap::write(const void* data, size_t offset, size_t size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto start = std::chrono::steady_clock::now();
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return 0;
    }
    
    check_bounds(offset, size);
    check_permission(true);
    
    // 确保不会写入超过映射区
    size_t actual_size = std::min(size, size_ - offset);
    
    std::memcpy(static_cast<char*>(data_) + offset, data, actual_size);
    
    auto end = std::chrono::steady_clock::now();
    double duration = std::chrono::duration<double, std::milli>(end - start).count();
    
    update_statistics(actual_size, true, duration);
    
    if (access_callback_) {
        access_callback_(*this, offset, actual_size, true);
    }
    
    return actual_size;
}

std::string MemoryMap::read_string(size_t offset, size_t max_len) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return "";
    }
    
    check_bounds(offset, 1); // 至少检查一个字节
    
    const char* str_start = static_cast<const char*>(data_) + offset;
    size_t available = size_ - offset;
    
    // 如果指定了最大长度，使用较小的那个
    if (max_len > 0 && max_len < available) {
        available = max_len;
    }
    
    // 查找字符串结束符
    const char* end = static_cast<const char*>(std::memchr(str_start, '\0', available));
    size_t str_len = (end != nullptr) ? (end - str_start) : available;
    
    std::string result(str_start, str_len);
    
    update_statistics(str_len, false, 0.0);
    
    if (access_callback_) {
        access_callback_(*this, offset, str_len, false);
    }
    
    return result;
}

size_t MemoryMap::write_string(size_t offset, const std::string& str, bool null_terminated) {
    size_t str_len = str.length() + (null_terminated ? 1 : 0);
    return write(str.data(), offset, str_len);
}

void MemoryMap::sync(SyncMode mode, size_t offset, size_t size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_ || !is_writable_ || !is_shared_) {
        return; // 只读或私有映射不需要同步
    }
    
    if (size == 0) {
        size = size_;
    }
    
    check_bounds(offset, size);
    
    try {
        sync_impl(offset, size, mode);
    } catch (const std::exception& e) {
        handle_error(ErrorCode::SyncFailed, 
                    std::string("Failed to sync memory map: ") + e.what());
        throw;
    }
}

void MemoryMap::flush() {
    sync(SyncMode::Sync);
}

void MemoryMap::advise(MapMode advice, size_t offset, size_t size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return;
    }
    
    if (size == 0) {
        size = size_;
    }
    
    check_bounds(offset, size);
    
    // 转换建议标志
    int advice_flags = 0;
    
#ifdef _WIN32
    // Windows 使用 VirtualAlloc 的建议
    DWORD win_advice = 0;
    if (HasMode(advice, MapMode::Sequential)) win_advice = MEMORY_MAPPING_GRANULARITY;
    if (HasMode(advice, MapMode::Random)) win_advice = MEMORY_MAPPING_GRANULARITY;
    if (HasMode(advice, MapMode::WillNeed)) win_advice = MEMORY_MAPPING_GRANULARITY;
    if (HasMode(advice, MapMode::DontNeed)) win_advice = MEMORY_MAPPING_GRANULARITY;
    
    if (win_advice != 0) {
        VirtualAlloc(static_cast<char*>(data_) + offset, size, 
                    MEM_RESERVE | MEM_COMMIT, win_advice);
    }
#else
    // POSIX 使用 madvise
    if (HasMode(advice, MapMode::Sequential)) advice_flags = MADV_SEQUENTIAL;
    else if (HasMode(advice, MapMode::Random)) advice_flags = MADV_RANDOM;
    else if (HasMode(advice, MapMode::WillNeed)) advice_flags = MADV_WILLNEED;
    else if (HasMode(advice, MapMode::DontNeed)) advice_flags = MADV_DONTNEED;
    
    if (advice_flags != 0) {
        advise_impl(offset, size, advice_flags);
    }
#endif
}

void MemoryMap::lock(size_t offset, size_t size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return;
    }
    
    if (size == 0) {
        size = size_;
    }
    
    check_bounds(offset, size);
    
    try {
        lock_impl(offset, size);
    } catch (const std::exception& e) {
        handle_error(ErrorCode::InternalError, 
                    std::string("Failed to lock memory: ") + e.what());
        throw;
    }
}

void MemoryMap::unlock(size_t offset, size_t size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return;
    }
    
    if (size == 0) {
        size = size_;
    }
    
    check_bounds(offset, size);
    
    try {
        unlock_impl(offset, size);
    } catch (const std::exception& e) {
        handle_error(ErrorCode::InternalError, 
                    std::string("Failed to unlock memory: ") + e.what());
        throw;
    }
}

void MemoryMap::resize(size_t new_size) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return;
    }
    
    if (new_size == size_) {
        return; // 大小未改变
    }
    
    // 调用回调（如果设置了）
    if (resize_callback_) {
        if (!resize_callback_(*this, size_, new_size)) {
            handle_error(ErrorCode::InvalidArgument, "Resize callback rejected the resize");
            throw MemoryMapException(ErrorCode::InvalidArgument, "Resize rejected by callback");
        }
    }
    
    // 对齐到页面大小
    size_t aligned_size = align_size(new_size, options_.alignment, options_.custom_alignment);
    
    try {
        resize_impl(aligned_size);
        size_ = aligned_size;
        original_size_ = new_size;
        
        if (options_.track_statistics) {
            stats_.total_size = size_;
        }
        
    } catch (const std::exception& e) {
        handle_error(ErrorCode::InternalError, 
                    std::string("Failed to resize memory map: ") + e.what());
        throw;
    }
}

const void* MemoryMap::data_at(size_t offset) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return nullptr;
    }
    
    check_bounds(offset, 1);
    
    return static_cast<const char*>(data_) + offset;
}

void* MemoryMap::data_at(size_t offset) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (!is_open_) {
        handle_error(ErrorCode::NotMapped, "Memory map is not open");
        return nullptr;
    }
    
    check_bounds(offset, 1);
    check_permission(true);
    
    return static_cast<char*>(data_) + offset;
}

// ============ 静态工具函数 ============

size_t MemoryMap::page_size() {
    static size_t cached_page_size = 0;
    
    if (cached_page_size == 0) {
#ifdef _WIN32
        SYSTEM_INFO sys_info;
        GetSystemInfo(&sys_info);
        cached_page_size = sys_info.dwPageSize;
#else
        cached_page_size = sysconf(_SC_PAGESIZE);
        if (cached_page_size == static_cast<size_t>(-1)) {
            cached_page_size = 4096; // 默认值
        }
#endif
    }
    
    return cached_page_size;
}

size_t MemoryMap::alignment_size(Alignment alignment, size_t custom) {
    switch (alignment) {
        case Alignment::Page:
            return page_size();
        case Alignment::CacheLine:
            return utils::get_cache_line_size();
        case Alignment::Custom:
            return custom;
        case Alignment::None:
        default:
            return 1;
    }
}

size_t MemoryMap::align_size(size_t size, Alignment alignment, size_t custom) {
    size_t align = alignment_size(alignment, custom);
    return ((size + align - 1) / align) * align;
}

// ============ 内部实现 ============

void MemoryMap::initialize(const MapOptions& options) {
    options_ = options;
    filename_ = options.filename;
    mode_ = options.mode;
    
    // 设置权限标志
    is_readable_ = HasMode(mode_, MapMode::ReadOnly) || 
                   HasMode(mode_, MapMode::ReadWrite) ||
                   HasMode(mode_, MapMode::CopyOnWrite);
    
    is_writable_ = HasMode(mode_, MapMode::ReadWrite) ||
                   HasMode(mode_, MapMode::CopyOnWrite);
    
    is_shared_ = HasMode(mode_, MapMode::Shared);
    is_anonymous_ = HasMode(mode_, MapMode::Anonymous);
    
    // 计算大小
    original_size_ = options.size;
    size_ = align_size(original_size_, options.alignment, options.custom_alignment);
    
    // 设置容量限制
    if (options.max_size > 0) {
        capacity_ = std::min(options.max_size, size_);
    } else {
        capacity_ = size_;
    }
    
    offset_ = options.offset;
}

void MemoryMap::cleanup() {
#ifdef _WIN32
    if (mapping_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(mapping_handle_);
        mapping_handle_ = INVALID_HANDLE_VALUE;
    }
    
    if (file_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_handle_);
        file_handle_ = INVALID_HANDLE_VALUE;
    }
#else
    if (file_descriptor_ != -1) {
        close(file_descriptor_);
        file_descriptor_ = -1;
    }
#endif
    
    data_ = nullptr;
    size_ = 0;
    original_size_ = 0;
    capacity_ = 0;
    
    is_open_ = false;
    is_readable_ = false;
    is_writable_ = false;
    is_shared_ = false;
    is_anonymous_ = false;
}

void MemoryMap::map_impl() {
#ifdef _WIN32
    // Windows 实现
    DWORD desired_access = 0;
    DWORD share_mode = 0;
    DWORD creation_disposition = 0;
    DWORD flags_and_attributes = 0;
    
    // 设置文件访问权限
    if (is_writable_) {
        desired_access = GENERIC_READ | GENERIC_WRITE;
        creation_disposition = OPEN_ALWAYS;
    } else {
        desired_access = GENERIC_READ;
        creation_disposition = OPEN_EXISTING;
    }
    
    // 打开文件
    if (!is_anonymous_) {
        file_handle_ = CreateFile(
            filename_.c_str(),
            desired_access,
            share_mode,
            nullptr,
            creation_disposition,
            flags_and_attributes,
            nullptr
        );
        
        if (file_handle_ == INVALID_HANDLE_VALUE) {
            throw MemoryMapException(ErrorCode::FileOpenFailed, 
                                   "Failed to open file on Windows");
        }
        
        // 获取文件大小
        LARGE_INTEGER file_size;
        if (!GetFileSizeEx(file_handle_, &file_size)) {
            CloseHandle(file_handle_);
            file_handle_ = INVALID_HANDLE_VALUE;
            throw MemoryMapException(ErrorCode::FileStatFailed, 
                                   "Failed to get file size on Windows");
        }
        
        if (size_ == 0) {
            size_ = static_cast<size_t>(file_size.QuadPart);
        } else if (static_cast<uint64_t>(size_) > static_cast<uint64_t>(file_size.QuadPart)) {
            // 扩展文件
            LARGE_INTEGER new_size;
            new_size.QuadPart = size_;
            
            if (!SetFilePointerEx(file_handle_, new_size, nullptr, FILE_BEGIN) ||
                !SetEndOfFile(file_handle_)) {
                CloseHandle(file_handle_);
                file_handle_ = INVALID_HANDLE_VALUE;
                throw MemoryMapException(ErrorCode::FileTruncateFailed, 
                                       "Failed to resize file on Windows");
            }
        }
    }
    
    // 创建文件映射
    DWORD protect = 0;
    if (is_writable_) {
        protect = PAGE_READWRITE;
    } else {
        protect = PAGE_READONLY;
    }
    
    mapping_handle_ = CreateFileMapping(
        file_handle_,
        nullptr,
        protect,
        static_cast<DWORD>(size_ >> 32),
        static_cast<DWORD>(size_ & 0xFFFFFFFF),
        nullptr
    );
    
    if (mapping_handle_ == nullptr) {
        if (file_handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_handle_);
            file_handle_ = INVALID_HANDLE_VALUE;
        }
        throw MemoryMapException(ErrorCode::MapFailed, 
                               "Failed to create file mapping on Windows");
    }
    
    // 映射视图
    DWORD view_access = 0;
    if (is_writable_) {
        view_access = FILE_MAP_WRITE;
    } else {
        view_access = FILE_MAP_READ;
    }
    
    if (HasMode(mode_, MapMode::CopyOnWrite)) {
        view_access |= FILE_MAP_COPY;
    }
    
    data_ = MapViewOfFile(
        mapping_handle_,
        view_access,
        static_cast<DWORD>(offset_ >> 32),
        static_cast<DWORD>(offset_ & 0xFFFFFFFF),
        size_
    );
    
    if (data_ == nullptr) {
        CloseHandle(mapping_handle_);
        mapping_handle_ = INVALID_HANDLE_VALUE;
        
        if (file_handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_handle_);
            file_handle_ = INVALID_HANDLE_VALUE;
        }
        
        throw MemoryMapException(ErrorCode::MapFailed, 
                               "Failed to map view of file on Windows");
    }
    
#else
    // POSIX 实现
    int open_flags = 0;
    int mmap_prot = 0;
    int mmap_flags = 0;
    
    // 设置打开标志
    if (is_anonymous_) {
        file_descriptor_ = -1;
        mmap_flags |= MAP_ANONYMOUS;
    } else {
        if (is_writable_) {
            open_flags = O_RDWR | O_CREAT;
        } else {
            open_flags = O_RDONLY;
        }
        
        file_descriptor_ = ::open(filename_.c_str(), open_flags, 0644);
        if (file_descriptor_ == -1) {
            throw MemoryMapException(ErrorCode::FileOpenFailed, 
                                   std::string("Failed to open file: ") + strerror(errno));
        }
        
        // 获取文件信息
        struct stat st;
        if (fstat(file_descriptor_, &st) == -1) {
            ::close(file_descriptor_);
            file_descriptor_ = -1;
            throw MemoryMapException(ErrorCode::FileStatFailed, 
                                   std::string("Failed to stat file: ") + strerror(errno));
        }
        
        if (S_ISREG(st.st_mode)) {
            original_size_ = st.st_size;
            if (size_ == 0) {
                size_ = original_size_;
            }
        }
        
        // 如果是写模式且文件不够大，扩展文件
        if (is_writable_ && size_ > static_cast<size_t>(st.st_size)) {
            if (ftruncate(file_descriptor_, size_) == -1) {
                ::close(file_descriptor_);
                file_descriptor_ = -1;
                throw MemoryMapException(ErrorCode::FileTruncateFailed, 
                                       std::string("Failed to truncate file: ") + strerror(errno));
            }
        }
    }
    
    // 设置映射保护标志
    if (is_readable_) mmap_prot |= PROT_READ;
    if (is_writable_) mmap_prot |= PROT_WRITE;
    
    // 设置映射标志
    if (is_shared_) {
        mmap_flags |= MAP_SHARED;
    } else {
        mmap_flags |= MAP_PRIVATE;
    }
    
    if (HasMode(mode_, MapMode::Fixed)) {
        mmap_flags |= MAP_FIXED;
    }
    
    if (HasMode(mode_, MapMode::NoReserve)) {
        mmap_flags |= MAP_NORESERVE;
    }
    
    // 执行映射
    data_ = ::mmap(nullptr, size_, mmap_prot, mmap_flags, file_descriptor_, offset_);
    
    if (data_ == MAP_FAILED) {
        if (file_descriptor_ != -1) {
            ::close(file_descriptor_);
            file_descriptor_ = -1;
        }
        throw MemoryMapException(ErrorCode::MapFailed, 
                               std::string("mmap failed: ") + strerror(errno));
    }
    
    // 预缺页（可选）
    if (options_.prefault && data_ != MAP_FAILED) {
        // 触摸每个页面以触发缺页
        volatile char* ptr = static_cast<volatile char*>(data_);
        for (size_t i = 0; i < size_; i += page_size()) {
            ptr[i] = ptr[i];
        }
    }
    
    // 锁定内存（可选）
    if (options_.lock_on_create) {
        if (mlock(data_, size_) == -1) {
            // 不是致命错误，只是记录警告
            if (error_callback_) {
                error_callback_(*this, ErrorCode::InternalError, 
                              std::string("Failed to lock memory: ") + strerror(errno));
            }
        }
    }
#endif
}

void MemoryMap::unmap_impl() {
    if (data_ == nullptr) {
        return;
    }
    
#ifdef _WIN32
    if (!UnmapViewOfFile(data_)) {
        throw MemoryMapException(ErrorCode::UnmapFailed, 
                               "Failed to unmap view on Windows");
    }
#else
    if (munmap(data_, size_) == -1) {
        throw MemoryMapException(ErrorCode::UnmapFailed, 
                               std::string("munmap failed: ") + strerror(errno));
    }
#endif
    
    data_ = nullptr;
}

void MemoryMap::sync_impl(size_t offset, size_t size, SyncMode mode) {
#ifdef _WIN32
    if (!FlushViewOfFile(static_cast<char*>(data_) + offset, size)) {
        throw MemoryMapException(ErrorCode::SyncFailed, 
                               "Failed to flush view on Windows");
    }
    
    if (HasMode(mode, SyncMode::Sync) && file_handle_ != INVALID_HANDLE_VALUE) {
        if (!FlushFileBuffers(file_handle_)) {
            throw MemoryMapException(ErrorCode::SyncFailed, 
                                   "Failed to flush file buffers on Windows");
        }
    }
#else
    int flags = 0;
    if (HasMode(mode, SyncMode::Async)) flags |= MS_ASYNC;
    if (HasMode(mode, SyncMode::Sync)) flags |= MS_SYNC;
    if (HasMode(mode, SyncMode::Invalidate)) flags |= MS_INVALIDATE;
    
    if (msync(static_cast<char*>(data_) + offset, size, flags) == -1) {
        throw MemoryMapException(ErrorCode::SyncFailed, 
                               std::string("msync failed: ") + strerror(errno));
    }
#endif
}

void MemoryMap::advise_impl(size_t offset, size_t size, int advice) {
#ifndef _WIN32
    if (madvise(static_cast<char*>(data_) + offset, size, advice) == -1) {
        throw MemoryMapException(ErrorCode::InternalError, 
                               std::string("madvise failed: ") + strerror(errno));
    }
#endif
}

void MemoryMap::lock_impl(size_t offset, size_t size) {
#ifndef _WIN32
    if (mlock(static_cast<char*>(data_) + offset, size) == -1) {
        throw MemoryMapException(ErrorCode::InternalError, 
                               std::string("mlock failed: ") + strerror(errno));
    }
#endif
}

void MemoryMap::unlock_impl(size_t offset, size_t size) {
#ifndef _WIN32
    if (munlock(static_cast<char*>(data_) + offset, size) == -1) {
        throw MemoryMapException(ErrorCode::InternalError, 
                               std::string("munlock failed: ") + strerror(errno));
    }
#endif
}

void MemoryMap::resize_impl(size_t new_size) {
#ifdef _WIN32
    // Windows: 需要重新创建映射
    throw MemoryMapException(ErrorCode::InternalError, 
                           "Resize not implemented for Windows");
#else
    // Linux: 使用 mremap
    void* new_data = mremap(data_, size_, new_size, MREMAP_MAYMOVE);
    if (new_data == MAP_FAILED) {
        throw MemoryMapException(ErrorCode::InternalError, 
                               std::string("mremap failed: ") + strerror(errno));
    }
    
    data_ = new_data;
    size_ = new_size;
    
    // 调整文件大小（如果不是匿名映射）
    if (!is_anonymous_ && file_descriptor_ != -1 && is_writable_) {
        if (ftruncate(file_descriptor_, new_size) == -1) {
            throw MemoryMapException(ErrorCode::FileTruncateFailed, 
                                   std::string("Failed to truncate file: ") + strerror(errno));
        }
    }
#endif
}

void MemoryMap::handle_error(ErrorCode code, const std::string& message) const {
    if (error_callback_) {
        error_callback_(*this, code, message);
    }
}

void MemoryMap::check_bounds(size_t offset, size_t size) const {
    if (offset >= size_ || offset + size > size_) {
        std::stringstream ss;
        ss << "Access out of bounds: offset=" << offset 
           << ", size=" << size << ", map_size=" << size_;
        handle_error(ErrorCode::OutOfBounds, ss.str());
        throw MemoryMapException(ErrorCode::OutOfBounds, ss.str());
    }
}

void MemoryMap::check_permission(bool write) const {
    if (write && !is_writable_) {
        handle_error(ErrorCode::PermissionDenied, "Write permission denied");
        throw MemoryMapException(ErrorCode::PermissionDenied, "Write permission denied");
    }
    
    if (!write && !is_readable_) {
        handle_error(ErrorCode::PermissionDenied, "Read permission denied");
        throw MemoryMapException(ErrorCode::PermissionDenied, "Read permission denied");
    }
}

void MemoryMap::update_statistics(size_t size, bool is_write, double duration_ms) const {
    if (!options_.track_statistics) {
        return;
    }
    
    // 使用 mutable 统计对象
    if (is_write) {
        stats_.update_write(size, duration_ms);
    } else {
        stats_.update_read(size, duration_ms);
    }
}

// ============ MemoryMapView ============

MemoryMapView::MemoryMapView(const MemoryMap& parent, size_t offset, size_t size)
    : parent_(&parent) {
    
    MapOptions options;
    options.filename = parent.filename();
    options.size = size;
    options.offset = offset;
    options.mode = parent.mode();
    
    open(options);
}

MemoryMapView::~MemoryMapView() {
    // 视图不应该解除映射，因为它只是父映射的一部分
    data_ = nullptr;
    is_open_ = false;
}

void MemoryMapView::remap(const MemoryMap& parent, size_t offset, size_t size) {
    if (is_open_) {
        close();
    }
    
    parent_ = &parent;
    
    MapOptions options;
    options.filename = parent.filename();
    options.size = size;
    options.offset = offset;
    options.mode = parent.mode();
    
    open(options);
}

void MemoryMapView::map_impl() {
    if (!parent_ || !parent_->is_open()) {
        throw MemoryMapException(ErrorCode::NotMapped, "Parent memory map is not open");
    }
    
    // 视图只是引用父映射的一部分
    data_ = static_cast<char*>(parent_->data()) + offset_;
    
    // 检查边界
    if (offset_ + size_ > parent_->size()) {
        throw MemoryMapException(ErrorCode::OutOfBounds, 
                               "View extends beyond parent map bounds");
    }
}

void MemoryMapView::unmap_impl() {
    // 视图不应该解除映射
    data_ = nullptr;
}

// ============ MemoryMapManager ============

MemoryMapManager::~MemoryMapManager() {
    close_all();
}

void MemoryMapManager::add(const std::string& name, std::unique_ptr<MemoryMap> map) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    if (maps_.find(name) != maps_.end()) {
        throw MemoryMapException(ErrorCode::AlreadyMapped, 
                               "Map with name '" + name + "' already exists");
    }
    
    maps_[name] = std::move(map);
}

void MemoryMapManager::remove(const std::string& name) {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto it = maps_.find(name);
    if (it != maps_.end()) {
        it->second->close();
        maps_.erase(it);
    }
}

MemoryMap* MemoryMapManager::get(const std::string& name) {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto it = maps_.find(name);
    return (it != maps_.end()) ? it->second.get() : nullptr;
}

const MemoryMap* MemoryMapManager::get(const std::string& name) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    auto it = maps_.find(name);
    return (it != maps_.end()) ? it->second.get() : nullptr;
}

void MemoryMapManager::sync_all(SyncMode mode) {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    for (auto& pair : maps_) {
        if (pair.second->is_open() && pair.second->is_writable()) {
            pair.second->sync(mode);
        }
    }
}

void MemoryMapManager::close_all() {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    
    for (auto& pair : maps_) {
        pair.second->close();
    }
    
    maps_.clear();
}

void MemoryMapManager::clear() {
    std::unique_lock<std::shared_timed_mutex> lock(mutex_);
    maps_.clear();
}

Statistics MemoryMapManager::global_statistics() const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    Statistics global;
    
    for (const auto& pair : maps_) {
        const Statistics& stats = pair.second->statistics();
        global.total_size += stats.total_size;
        global.used_size += stats.used_size;
        global.peak_size += stats.peak_size;
        global.read_count += stats.read_count;
        global.write_count += stats.write_count;
        global.cache_hits += stats.cache_hits;
        global.cache_misses += stats.cache_misses;
    }
    
    // 计算平均值
    size_t count = maps_.size();
    if (count > 0) {
        global.avg_read_time_ms /= count;
        global.avg_write_time_ms /= count;
    }
    
    return global;
}

std::vector<std::string> MemoryMapManager::names() const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    
    std::vector<std::string> result;
    result.reserve(maps_.size());
    
    for (const auto& pair : maps_) {
        result.push_back(pair.first);
    }
    
    return result;
}

bool MemoryMapManager::exists(const std::string& name) const {
    std::shared_lock<std::shared_timed_mutex> lock(mutex_);
    return maps_.find(name) != maps_.end();
}

// ============ 工具函数 ============

namespace utils {

std::string mode_to_string(MapMode mode) {
    std::vector<std::string> parts;
    
    if (HasMode(mode, MapMode::ReadOnly)) parts.push_back("ReadOnly");
    if (HasMode(mode, MapMode::ReadWrite)) parts.push_back("ReadWrite");
    if (HasMode(mode, MapMode::CopyOnWrite)) parts.push_back("CopyOnWrite");
    if (HasMode(mode, MapMode::Shared)) parts.push_back("Shared");
    if (HasMode(mode, MapMode::Private)) parts.push_back("Private");
    if (HasMode(mode, MapMode::Anonymous)) parts.push_back("Anonymous");
    if (HasMode(mode, MapMode::Fixed)) parts.push_back("Fixed");
    if (HasMode(mode, MapMode::NoReserve)) parts.push_back("NoReserve");
    if (HasMode(mode, MapMode::Sequential)) parts.push_back("Sequential");
    if (HasMode(mode, MapMode::Random)) parts.push_back("Random");
    if (HasMode(mode, MapMode::WillNeed)) parts.push_back("WillNeed");
    if (HasMode(mode, MapMode::DontNeed)) parts.push_back("DontNeed");
    if (HasMode(mode, MapMode::Locked)) parts.push_back("Locked");
    
    if (parts.empty()) return "None";
    
    std::string result;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) result += "|";
        result += parts[i];
    }
    
    return result;
}

MapMode string_to_mode(const std::string& str) {
    MapMode mode = MapMode::None;
    std::string token;
    std::istringstream stream(str);
    
    while (std::getline(stream, token, '|')) {
        if (token == "ReadOnly") mode = mode | MapMode::ReadOnly;
        else if (token == "ReadWrite") mode = mode | MapMode::ReadWrite;
        else if (token == "CopyOnWrite") mode = mode | MapMode::CopyOnWrite;
        else if (token == "Shared") mode = mode | MapMode::Shared;
        else if (token == "Private") mode = mode | MapMode::Private;
        else if (token == "Anonymous") mode = mode | MapMode::Anonymous;
        else if (token == "Fixed") mode = mode | MapMode::Fixed;
        else if (token == "NoReserve") mode = mode | MapMode::NoReserve;
        else if (token == "Sequential") mode = mode | MapMode::Sequential;
        else if (token == "Random") mode = mode | MapMode::Random;
        else if (token == "WillNeed") mode = mode | MapMode::WillNeed;
        else if (token == "DontNeed") mode = mode | MapMode::DontNeed;
        else if (token == "Locked") mode = mode | MapMode::Locked;
    }
    
    return mode;
}

size_t get_system_page_size() {
    return MemoryMap::page_size();
}

size_t get_cache_line_size() {
    static size_t cache_line_size = 0;
    
    if (cache_line_size == 0) {
        // 尝试从系统获取缓存行大小
#ifdef _SC_LEVEL1_DCACHE_LINESIZE
        long size = sysconf(_SC_LEVEL1_DCACHE_LINESIZE);
        if (size > 0) {
            cache_line_size = static_cast<size_t>(size);
        }
#endif
        
        // 如果无法获取，使用常见值
        if (cache_line_size == 0) {
            cache_line_size = 64; // 大多数现代CPU的缓存行大小
        }
    }
    
    return cache_line_size;
}

bool is_power_of_two(size_t n) {
    return n > 0 && (n & (n - 1)) == 0;
}

size_t next_power_of_two(size_t n) {
    if (n == 0) return 1;
    
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n |= n >> 32;
    return n + 1;
}

size_t align_up(size_t value, size_t alignment) {
    return ((value + alignment - 1) / alignment) * alignment;
}

size_t align_down(size_t value, size_t alignment) {
    return (value / alignment) * alignment;
}

} // namespace utils

} // namespace mmap