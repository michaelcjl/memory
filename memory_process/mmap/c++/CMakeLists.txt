cmake_minimum_required(VERSION 3.14)
project(MemoryMap VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 编译器选项
if(MSVC)
    add_compile_options(/W4 /WX /EHsc)
else()
    add_compile_options(-Wall -Wextra -Werror -pedantic)
endif()

# 创建库
add_library(MemoryMap STATIC
    MemoryMap.cpp
)

target_include_directories(MemoryMap PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# 创建示例程序
add_executable(MemoryMapExample
    Example.cpp
)

target_link_libraries(MemoryMapExample
    MemoryMap
    ${CMAKE_THREAD_LIBS_INIT}
)

# 安装目标
install(TARGETS MemoryMap
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)

install(FILES MemoryMap.hpp
    DESTINATION include
)

# 测试目标
enable_testing()

add_test(NAME MemoryMapBasicTest
    COMMAND MemoryMapExample
)

# 可选：配置选项
option(BUILD_TESTS "Build tests" ON)
option(BUILD_EXAMPLES "Build examples" ON)

if(BUILD_TESTS)
    # 添加更多测试...
endif()

# 包配置
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/MemoryMapConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion
)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/MemoryMapConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/MemoryMapConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/MemoryMap
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/MemoryMapConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/MemoryMapConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/MemoryMap
)

# 导出目标
export(EXPORT MemoryMapTargets
    FILE "${CMAKE_CURRENT_BINARY_DIR}/MemoryMapTargets.cmake"
)

install(EXPORT MemoryMapTargets
    FILE MemoryMapTargets.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/MemoryMap
)