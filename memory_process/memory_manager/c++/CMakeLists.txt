cmake_minimum_required(VERSION 3.14)
project(MemoryManager VERSION 1.0.0 LANGUAGES CXX)

# 设置C++标准
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 配置选项
option(MEMORY_DEBUG "Enable memory debugging" OFF)
option(MEMORY_TEST "Build tests" ON)
option(MEMORY_EXAMPLES "Build examples" ON)

# 设置编译选项
if(MSVC)
    add_compile_options(/W4 /WX /EHsc)
else()
    add_compile_options(-Wall -Wextra -Werror -pedantic)
endif()

# 调试选项
if(MEMORY_DEBUG)
    add_definitions(-DMEMORY_DEBUG)
    if(MSVC)
        add_compile_options(/Zi /DEBUG)
    else()
        add_compile_options(-g -O0 -fno-omit-frame-pointer)
    endif()
else()
    if(MSVC)
        add_compile_options(/O2)
    else()
        add_compile_options(-O3 -flto)
    endif()
endif()

# 主库
add_library(memory_manager STATIC
    memory_manager.cpp
)

target_include_directories(memory_manager PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if(UNIX AND NOT APPLE)
    target_link_libraries(memory_manager pthread dl)
endif()

# 示例程序
if(MEMORY_EXAMPLES)
    add_executable(memory_demo
        example.cpp
    )
    
    target_link_libraries(memory_demo memory_manager)
    
    if(UNIX AND NOT APPLE)
        target_link_libraries(memory_demo pthread dl)
    endif()
endif()

# 测试
if(MEMORY_TEST)
    enable_testing()
    
    # 单元测试
    add_executable(memory_test
        test/memory_test.cpp
    )
    
    target_link_libraries(memory_test memory_manager)
    
    if(UNIX AND NOT APPLE)
        target_link_libraries(memory_test pthread dl)
    endif()
    
    add_test(NAME memory_test COMMAND memory_test)
    
    # 性能测试
    add_executable(memory_benchmark
        test/benchmark.cpp
    )
    
    target_link_libraries(memory_benchmark memory_manager)
    
    if(UNIX AND NOT APPLE)
        target_link_libraries(memory_benchmark pthread dl)
    endif()
endif()

# 安装配置
include(GNUInstallDirs)

install(TARGETS memory_manager
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(FILES memory_manager.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/memory
)

# 包配置
include(CMakePackageConfigHelpers)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/memory-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/memory-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/memory
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/memory-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/memory-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/memory-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/memory
)

export(TARGETS memory_manager
    FILE ${CMAKE_CURRENT_BINARY_DIR}/memory-targets.cmake
)

# 导出包
export(PACKAGE MemoryManager)


