cmake_minimum_required(VERSION 3.20)
project(Luqri VERSION 1.0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

file(GLOB LUQRI_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB LUQRI_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp")

add_executable(Luqri WIN32
    ${LUQRI_SOURCES}
    ${LUQRI_HEADERS}
    "${CMAKE_CURRENT_SOURCE_DIR}/Luqri.rc"
    "${CMAKE_CURRENT_SOURCE_DIR}/app.manifest"
)

target_include_directories(Luqri PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_compile_definitions(Luqri PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    LUQRI_VERSION_STR="1.0.3"
    LUQRI_VERSION_WSTR=L"1.0.3"
)

if(MSVC)
    target_compile_options(Luqri PRIVATE
        /utf-8
        /W4
        /permissive-
        /EHsc
        /Zc:__cplusplus
        $<$<CONFIG:Release>:/O2 /GL /Gw /Gy>
    )
    target_link_options(Luqri PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
endif()

target_link_libraries(Luqri PRIVATE
    user32
    gdi32
    shell32
    ole32
    oleaut32
    uuid
    advapi32
    crypt32
    bcrypt
    winhttp
    d2d1
    dwrite
    windowscodecs
    dwmapi
    uxtheme
    comctl32
    shcore
    shlwapi
    imm32
    runtimeobject
)

# Standalone legacy v1.0.x cleanup & configuration migration tool (built on demand via scripts/build-migrate.ps1)
add_executable(LuqriMigrate WIN32 EXCLUDE_FROM_ALL
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/migrate/migrate_main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/json.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/migrate/migrate.rc"
    "${CMAKE_CURRENT_SOURCE_DIR}/app.manifest"
)

set_target_properties(LuqriMigrate PROPERTIES OUTPUT_NAME "Luqri-Migrate")
target_include_directories(LuqriMigrate PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_compile_definitions(LuqriMigrate PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    LUQRI_VERSION_STR="1.0.3"
    LUQRI_VERSION_WSTR=L"1.0.3"
)

if(MSVC)
    target_compile_options(LuqriMigrate PRIVATE
        /utf-8
        /W4
        /permissive-
        /EHsc
        /Zc:__cplusplus
        $<$<CONFIG:Release>:/O2 /GL /Gw /Gy>
    )
    target_link_options(LuqriMigrate PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
endif()

target_link_libraries(LuqriMigrate PRIVATE
    user32
    shell32
    ole32
    advapi32
    crypt32
    bcrypt
    comctl32
    shlwapi
)
