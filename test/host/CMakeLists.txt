# Tests der Regelung auf dem PC:
#   cmake -S test/host -B <build> -G Ninja && cmake --build <build> && ctest --test-dir <build> --output-on-failure
cmake_minimum_required(VERSION 3.20)
project(silvia_core_tests CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CORE ${CMAKE_CURRENT_SOURCE_DIR}/../../components/core)
file(GLOB CORE_SOURCES CONFIGURE_DEPENDS ${CORE}/*.cpp)
add_library(core STATIC ${CORE_SOURCES})
target_include_directories(core PUBLIC ${CORE}/include)
target_compile_options(core PUBLIC -Wall -Wextra -Werror)
target_compile_options(core PRIVATE -Wshadow -Wconversion -fno-exceptions -fno-rtti)

enable_testing()
foreach(name units modulator sequence scale grind thermal faults autotune compare)
    add_executable(test_${name} test_${name}.cpp)
    target_link_libraries(test_${name} PRIVATE core)
    if(MINGW)
        target_link_options(test_${name} PRIVATE -static)
    endif()
    add_test(NAME ${name} COMMAND test_${name})
endforeach()
