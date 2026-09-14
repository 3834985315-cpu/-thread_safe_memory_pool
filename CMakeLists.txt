cmake_minimum_required(VERSION 3.15)
project(thread_safe_memory_pool LANGUAGES CXX)

add_library(thread_safe_memory_pool INTERFACE)
target_compile_features(thread_safe_memory_pool INTERFACE cxx_std_17)
target_include_directories(thread_safe_memory_pool INTERFACE 
 ${CMAKE_CURRENT_SOURCE_DIR}/include
)


find_package(Threads REQUIRED)

add_executable(memory_pool_demo
    src/main.cpp
)
target_link_libraries(memory_pool_demo PRIVATE
    thread_safe_memory_pool
    Threads::Threads
)


if(MSVC)
    target_compile_options(memory_pool_demo PRIVATE
        /W4
        /permissive-
        /utf-8
    )
else()
    target_compile_options(memory_pool_demo PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()
enable_testing()
add_test(NAME memory_pool_concurrency COMMAND memory_pool_demo)
