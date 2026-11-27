cmake_minimum_required(VERSION 3.31)
project(DirectX12CustomLib LANGUAGES CXX)

# add_executable(DirectX12CustomLib)
add_executable(DirectX12CustomLib WIN32)

# Modern C++
set_target_properties(DirectX12CustomLib PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
)

# MSVC warnings + utf-8
if (MSVC)
    target_compile_options(DirectX12CustomLib PRIVATE /W4 /permissive- /utf-8)
endif()

# Unicode (лучше так, чем add_definitions)
target_compile_definitions(DirectX12CustomLib PRIVATE UNICODE _UNICODE)

# --- 1) Источники: берём только из src/ (и при желании include/) ---
file(GLOB_RECURSE PROJECT_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.inl"
)



target_sources(DirectX12CustomLib PRIVATE ${PROJECT_SOURCES})

# DirectX 12 libs (из Windows SDK)
target_link_libraries(DirectX12CustomLib PRIVATE
        d3d12 dxgi dxguid d3dcompiler winmm windowscodecs ole32
)

# DirectXTex (NuGet: directxtex_desktop_win10), как в kg26-27 Lab1
set(DXTEX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/packages/directxtex_desktop_win10.2025.10.28.1")
if (EXISTS "${DXTEX_ROOT}/include/DirectXTex.h")
    target_include_directories(DirectX12CustomLib PRIVATE "${DXTEX_ROOT}/include")
    target_compile_definitions(DirectX12CustomLib PRIVATE HAS_DIRECTXTEX)
    target_link_libraries(DirectX12CustomLib PRIVATE
            debug "${DXTEX_ROOT}/native/lib/x64/Debug/DirectXTex.lib"
            optimized "${DXTEX_ROOT}/native/lib/x64/Release/DirectXTex.lib"
    )
else ()
    message(FATAL_ERROR "DirectXTex NuGet package not found under ${DXTEX_ROOT}. Run: nuget restore packages.config -PackagesDirectory packages")
endif ()

# --- 2) Копирование content в папку билда рядом с exe ---
set(CONTENT_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/content")
set(CONTENT_DST_DIR "$<TARGET_FILE_DIR:DirectX12CustomLib>/content")

add_custom_command(TARGET DirectX12CustomLib POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "Copying content/ to build output directory"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CONTENT_DST_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CONTENT_SRC_DIR}" "${CONTENT_DST_DIR}"
        VERBATIM
)

# --- 3) Lab 4: DXC runtime (SM 6.5 / Inline Ray Tracing) рядом с exe ---
# Ищем dxcompiler.dll и dxil.dll в Windows SDK; при отсутствии приложение
# само попробует найти их в SDK во время запуска (DxcShaderCompiler.cpp).
file(GLOB _DXC_CANDIDATES "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/dxcompiler.dll")
list(SORT _DXC_CANDIDATES ORDER DESCENDING)
list(GET _DXC_CANDIDATES 0 _DXC_DLL)
set(_DXIL_DLL "C:/Program Files (x86)/Windows Kits/10/Redist/D3D/x64/dxil.dll")
if (_DXC_DLL)
    add_custom_command(TARGET DirectX12CustomLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_DXC_DLL}" "$<TARGET_FILE_DIR:DirectX12CustomLib>"
            VERBATIM)
endif ()
if (EXISTS "${_DXIL_DLL}")
    add_custom_command(TARGET DirectX12CustomLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_DXIL_DLL}" "$<TARGET_FILE_DIR:DirectX12CustomLib>"
            VERBATIM)
endif ()
