cmake_minimum_required(VERSION 3.18)
project(r125_extreme_hills_finder LANGUAGES C CXX)

option(R125_BUILD_TESTS "Build the R1.2.5 correctness tests" ON)
option(R125_BUILD_HIP_BACKEND "Build the AMD HIP GPU backend (requires HIP SDK)" OFF)
option(R125_BUILD_CUDA_BACKEND "Build the NVIDIA CUDA GPU backend (requires CUDA Toolkit)" OFF)
option(R125_BUILD_GUI "Publish the Windows desktop GUI (requires .NET 8 SDK)" OFF)
set(R125_CUDA_ARCHITECTURES "75;86;89" CACHE STRING "CUDA GPU architectures for the CUDA backend")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cubiomes/generator.h")
    message(FATAL_ERROR "cubiomes is missing. Run: git clone https://github.com/Cubitect/cubiomes.git cubiomes")
endif()

add_subdirectory(cubiomes EXCLUDE_FROM_ALL)

add_executable(r125_island_finder r125_island_finder.cpp)
target_include_directories(r125_island_finder PRIVATE cubiomes)
target_link_libraries(r125_island_finder PRIVATE cubiomes_static)

# Frozen exhaustive behavior target used for differential/performance checks.
# Accelerated search paths must be opt-in and are excluded by this definition.
add_executable(r125_island_finder_reference r125_island_finder.cpp)
target_compile_definitions(r125_island_finder_reference PRIVATE R125_REFERENCE_BUILD=1)
target_include_directories(r125_island_finder_reference PRIVATE cubiomes)
target_link_libraries(r125_island_finder_reference PRIVATE cubiomes_static)

# Snapshot of the prior exact optimized hot loop, retained so performance
# claims compare identical workloads rather than only the scalar reference.
add_executable(r125_island_finder_previous r125_island_finder.cpp)
target_compile_definitions(r125_island_finder_previous PRIVATE R125_PREVIOUS_OPTIMIZED=1)
target_include_directories(r125_island_finder_previous PRIVATE cubiomes)
target_link_libraries(r125_island_finder_previous PRIVATE cubiomes_static)

if(MSVC)
    target_compile_options(r125_island_finder PRIVATE /O2 /fp:strict /W4 /EHsc)
    target_compile_options(r125_island_finder_reference PRIVATE /O2 /fp:strict /W4 /EHsc)
    target_compile_options(r125_island_finder_previous PRIVATE /O2 /fp:strict /W4 /EHsc)
else()
    target_compile_options(r125_island_finder PRIVATE -O2 -Wall -Wextra -Wpedantic -ffp-contract=off)
    target_compile_options(r125_island_finder_reference PRIVATE -O2 -Wall -Wextra -Wpedantic -ffp-contract=off)
    target_compile_options(r125_island_finder_previous PRIVATE -O2 -Wall -Wextra -Wpedantic -ffp-contract=off)
endif()

if(R125_BUILD_TESTS)
    enable_testing()
    add_executable(r125_tests tests/r125_tests.cpp)
    target_include_directories(r125_tests PRIVATE cubiomes)
    target_link_libraries(r125_tests PRIVATE cubiomes_static)
    if(MSVC)
        target_compile_options(r125_tests PRIVATE /O2 /fp:strict /W4 /EHsc)
    else()
        target_compile_options(r125_tests PRIVATE -O2 -Wall -Wextra -Wpedantic -ffp-contract=off)
    endif()
    add_test(NAME r125_reference_vectors COMMAND r125_tests)
endif()

if(R125_BUILD_HIP_BACKEND)
    if(NOT WIN32)
        message(FATAL_ERROR "The current HIP runtime loader is Windows-only")
    endif()
    find_program(R125_HIPCC hipcc.exe
        HINTS "C:/Program Files/AMD/ROCm/7.1/bin" "C:/Program Files/AMD/ROCm/bin")
    if(NOT R125_HIPCC)
        message(FATAL_ERROR "R125_BUILD_HIP_BACKEND requires hipcc.exe from the AMD HIP SDK")
    endif()
    set(R125_HIP_DLL "${CMAKE_CURRENT_BINARY_DIR}/r125_gpu_backend.dll")
    add_custom_command(OUTPUT "${R125_HIP_DLL}"
        COMMAND "${R125_HIPCC}" "${CMAKE_CURRENT_SOURCE_DIR}/gpu/r125_selector_noise.hip.cpp"
            -O3 --offload-arch=gfx1101 -ffp-contract=off -DR125_GPU_BACKEND=1 -shared -o "${R125_HIP_DLL}"
        DEPENDS gpu/r125_selector_noise.hip.cpp gpu/r125_gpu_backend.h
        VERBATIM)
    add_custom_target(r125_hip_backend DEPENDS "${R125_HIP_DLL}")
endif()

if(R125_BUILD_CUDA_BACKEND)
    enable_language(CUDA)
    add_library(r125_cuda_backend SHARED gpu/r125_selector_noise.hip.cpp)
    set_source_files_properties(gpu/r125_selector_noise.hip.cpp PROPERTIES LANGUAGE CUDA)
    target_compile_definitions(r125_cuda_backend PRIVATE R125_GPU_BACKEND=1 R125_CUDA_BACKEND=1)
    target_include_directories(r125_cuda_backend PRIVATE gpu)
    set_target_properties(r125_cuda_backend PROPERTIES
        OUTPUT_NAME r125_gpu_backend
        CUDA_STANDARD 17
        CUDA_STANDARD_REQUIRED ON
        CUDA_ARCHITECTURES "${R125_CUDA_ARCHITECTURES}"
        CUDA_SEPARABLE_COMPILATION ON)
    if(MSVC)
        target_compile_options(r125_cuda_backend PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:--fmad=false>)
    else()
        target_compile_options(r125_cuda_backend PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:--fmad=false>)
    endif()
endif()

if(R125_BUILD_GUI)
    if(NOT WIN32)
        message(FATAL_ERROR "The current desktop GUI is Windows-only")
    endif()
    find_program(R125_DOTNET dotnet REQUIRED)
    set(R125_GUI_DIR "${CMAKE_CURRENT_BINARY_DIR}/gui-win-x64")
    add_custom_command(OUTPUT "${R125_GUI_DIR}/R125SeedFinder.Gui.exe"
        COMMAND "${R125_DOTNET}" publish "${CMAKE_CURRENT_SOURCE_DIR}/gui/R125SeedFinder.Gui.csproj"
            -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -o "${R125_GUI_DIR}"
        DEPENDS gui/Program.cs gui/R125SeedFinder.Gui.csproj
        VERBATIM)
    add_custom_target(r125_gui DEPENDS "${R125_GUI_DIR}/R125SeedFinder.Gui.exe")
endif()
