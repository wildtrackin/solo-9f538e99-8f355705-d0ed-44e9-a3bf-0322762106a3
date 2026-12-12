cmake_minimum_required(VERSION 3.16)
project(vacsolve VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(vacsolve src/vacsolve.cpp)
target_include_directories(vacsolve PUBLIC include)
set_target_properties(vacsolve PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ASan+UBSan 验收测试：两档精度对照、细档误差 <= 0.001、工作区 <= 16 MiB
add_executable(test_solver tests/test_solver.cpp)
target_link_libraries(test_solver PRIVATE vacsolve)
target_compile_options(test_solver PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
target_link_options(test_solver PRIVATE -fsanitize=address,undefined)

add_executable(refgen tests/refgen.cpp)
target_link_libraries(refgen PRIVATE vacsolve)

enable_testing()
add_test(NAME solver_acceptance COMMAND test_solver)
