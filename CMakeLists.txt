cmake_minimum_required(VERSION 3.30)

project(1brc_in_c)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -march=native")

add_executable(1brc_dyn 03_1brc_chunked.cpp 1brc_utils.cpp)
add_executable(1brc_no_dyn 02_1brc_no_chunks.cpp 1brc_utils.cpp)
add_executable(1brc_simd 01_1brc_main_simd.cpp 1brc_utils.cpp)

target_compile_options(1brc_dyn PRIVATE
    -march=native -O3 -DNDEBUG -g
)

target_compile_options(1brc_simd PRIVATE
    -march=native -O3 -DNDEBUG -g
)

target_compile_options(1brc_no_dyn PRIVATE
    -march=native -O3 -DNDEBUG -g
)

add_executable(create_measurements scripts/create_measurements.cpp)

target_compile_options(create_measurements PRIVATE
    -O3 -DNDEBUG
)
