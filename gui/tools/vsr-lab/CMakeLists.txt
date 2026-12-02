cmake_minimum_required(VERSION 3.18)
project(chiaki-vsr-lab LANGUAGES CXX)

# Standalone research tools. Deliberately not part of the application build.
if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "The VSR lab requires Windows x64 with MSVC or clang-cl")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The VSR lab requires an x64 build")
endif()

set(CHIAKI_NGX_SDK_DIR "" CACHE PATH "NVIDIA DLSS/NGX SDK root")
set(CHIAKI_VFX_SDK_DIR "" CACHE PATH "NVIDIA Video Effects SDK root (contains nvvfx/include or include)")
set(CHIAKI_VULKAN_HEADERS_DIR "" CACHE PATH "Vulkan-Headers root")
set(CHIAKI_VSR_LAB_RUNTIME_DIR "" CACHE PATH "Optional local nvngx_vsr.dll folder for the NGX probe")

find_path(NGX_INCLUDE_DIR nvsdk_ngx_vk.h HINTS "${CHIAKI_NGX_SDK_DIR}/include" REQUIRED)
find_library(NGX_LIBRARY nvsdk_ngx_d HINTS "${CHIAKI_NGX_SDK_DIR}/lib/Windows_x86_64/x64" REQUIRED)
find_path(VULKAN_INCLUDE_DIR vulkan/vulkan.h HINTS "${CHIAKI_VULKAN_HEADERS_DIR}/include" REQUIRED)
find_path(VFX_INCLUDE_DIR nvVideoEffects.h HINTS "${CHIAKI_VFX_SDK_DIR}/nvvfx/include" "${CHIAKI_VFX_SDK_DIR}/include" REQUIRED)

add_executable(vsr-ngx-lab ngxprobe.cpp)
target_include_directories(vsr-ngx-lab PRIVATE "${NGX_INCLUDE_DIR}" "${VULKAN_INCLUDE_DIR}")
target_link_libraries(vsr-ngx-lab PRIVATE "${NGX_LIBRARY}" advapi32 user32 setupapi version shell32 ole32 psapi bcrypt)

add_executable(vfx-strength-probe vfxprobe.cpp)
target_include_directories(vfx-strength-probe PRIVATE "${VFX_INCLUDE_DIR}")
target_link_libraries(vfx-strength-probe PRIVATE version psapi)

foreach(probe IN ITEMS vsr-ngx-lab vfx-strength-probe)
    target_compile_features(${probe} PRIVATE cxx_std_17)
    target_compile_options(${probe} PRIVATE /W3 /EHsc)
endforeach()

if(CHIAKI_VSR_LAB_RUNTIME_DIR)
    if(NOT EXISTS "${CHIAKI_VSR_LAB_RUNTIME_DIR}/nvngx_vsr.dll")
        message(FATAL_ERROR "CHIAKI_VSR_LAB_RUNTIME_DIR lacks nvngx_vsr.dll")
    endif()
    add_custom_command(TARGET vsr-ngx-lab POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CHIAKI_VSR_LAB_RUNTIME_DIR}/nvngx_vsr.dll" "$<TARGET_FILE_DIR:vsr-ngx-lab>"
        VERBATIM)
endif()
