cmake_minimum_required(VERSION 3.20.0)
project(OverKey VERSION 0.1.0 LANGUAGES C CXX)

# C++20 就夠（程式沒有真正用到 C++23 語法）。GCC 10.4/11.2 完整支援，
# 老編譯器也不會卡在「不認得 -std=c++23」的錯誤上。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

# 未指定時預設最佳化建置：-O0 的逐格渲染撐不住 2ms 幀預算
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 僅剩 TUI 前端（終端機，無頭）：音訊用 miniaudio、影像用 stb，
# 完全不依賴 raylib/OpenGL/X11，可在叢集等無圖形環境建置。

include(FetchContent)

# ---- miniz（zip 解壓：.osz/.qp 壓縮圖譜包匯入用）----
# 只下載原始碼、自行編譯：SOURCE_SUBDIR 指向沒有 CMakeLists 的 examples/，
# 避免 MakeAvailable 把 miniz 自帶的 target/範例/安裝規則帶進來（同 miniaudio 手法）。
FetchContent_Declare(
    miniz
    GIT_REPOSITORY https://github.com/richgel999/miniz.git
    GIT_TAG 3.0.2
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR examples
)
FetchContent_MakeAvailable(miniz)

add_library(overkey_miniz STATIC
    ${miniz_SOURCE_DIR}/miniz.c
    ${miniz_SOURCE_DIR}/miniz_tinfl.c
    ${miniz_SOURCE_DIR}/miniz_tdef.c
    ${miniz_SOURCE_DIR}/miniz_zip.c
)
# miniz_export.h 平常由 CMake generate_export_header 產生；靜態連結給空定義即可，
# 用 src/vendor/miniz_shim/ 內的替身標頭補上。
target_include_directories(overkey_miniz PUBLIC
    ${miniz_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/vendor/miniz_shim)

# 難度計算須與官方 C# 程式逐位一致，禁止編譯器把乘加合併成 FMA。
if(NOT MSVC)
    set_source_files_properties(src/pp.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()

# 前端無關的遊玩 core。純邏輯 + 設定檔讀寫，不依賴任何圖形/音訊函式庫。
add_library(overkey_core STATIC
    src/map.cpp
    src/scroll.cpp
    src/play.cpp
    src/settings.cpp
    src/scores.cpp
    src/mods.cpp
    src/replay.cpp
    src/replay_store.cpp
    src/foreign_replay.cpp
    src/lzma.cpp
    src/ghost.cpp
    src/calibration.cpp
    src/hitsounds.cpp
    src/time_stretch.cpp
    src/practice.cpp
    src/favorites.cpp
    src/collections.cpp
    src/md5.cpp
    src/map_import.cpp
    src/pp.cpp
    src/rating_tracker.cpp
    src/library.cpp
    src/search.cpp
    src/stats.cpp
    src/metric_cache.cpp
)
target_include_directories(overkey_core PUBLIC ./include)
# map_import 需要 std::thread；miniz 供 zip 解壓（僅 core 內部用，故 PRIVATE）。
find_package(Threads REQUIRED)
target_link_libraries(overkey_core PUBLIC Threads::Threads)
target_link_libraries(overkey_core PRIVATE overkey_miniz)

# ---- TUI 前端（終端機，無頭）----
# miniaudio（音訊）與 stb（影像 + Ogg/Vorbis 解碼），皆為純 CPU 單檔函式庫。
FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.22
    GIT_SHALLOW TRUE
    # 只需要 miniaudio.h：把 SOURCE_SUBDIR 指向沒有 CMakeLists 的子目錄，
    # 讓 MakeAvailable 只下載、不編 miniaudio 自己那堆範例/節點 target。
    SOURCE_SUBDIR extras
)
# stb 沒有 release tag；master 上的 db69a22 把 stb_image_resize2.h 移進
# deprecated/（tui_compat 需要它），故釘在其前一個 commit 以保可重現建置。
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    # 注意：指定 commit hash 時不能加 GIT_SHALLOW TRUE（shallow clone
    # 只支援 branch/tag，抓不到任意 commit）。
    GIT_TAG 2b2e64bc4778df6a06fbea3a5dbe61f7a76ecf19
)
FetchContent_MakeAvailable(miniaudio stb)

# 開場可選 headless Vulkan compute。缺 glslc 時仍然建置 CPU backend；執行期
# 以 dlopen 尋找 loader，所以釋出的 binary 在無 Vulkan 機器上也能正常退回 CPU。
option(OVERKEY_ENABLE_VULKAN "Build the Vulkan startup renderer when glslc is available" ON)
find_program(OVERKEY_GLSLC_EXECUTABLE NAMES glslc)
set(OVERKEY_VULKAN_AVAILABLE OFF)
if(OVERKEY_ENABLE_VULKAN AND OVERKEY_GLSLC_EXECUTABLE)
    FetchContent_Declare(
        vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG v1.4.304
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR include
    )
    FetchContent_MakeAvailable(vulkan_headers)
    set(OVERKEY_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
    file(MAKE_DIRECTORY ${OVERKEY_GENERATED_DIR})
    set(OVERKEY_INTRO_SHADER_HEADER ${OVERKEY_GENERATED_DIR}/intro_shader.h)
    add_custom_command(
        OUTPUT ${OVERKEY_INTRO_SHADER_HEADER}
        COMMAND ${OVERKEY_GLSLC_EXECUTABLE} -O --target-env=vulkan1.1 -mfmt=c
                ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/intro.comp
                -o ${OVERKEY_INTRO_SHADER_HEADER}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/intro.comp
        COMMENT "Compiling the 4K Vulkan startup compute shader"
        VERBATIM)
    set(OVERKEY_VULKAN_AVAILABLE ON)
endif()

# raylib 相容層：把 TUI 用到的 raylib 音訊/影像 API 以 miniaudio + stb 重新實作。
add_library(overkey_tui_compat STATIC
    src/vendor/impl_miniaudio.c
    src/vendor/impl_stb.c
    src/vendor/impl_stb_vorbis.c
    src/rl_compat.cpp
)
# ./include 對外（tui_main 用 rl_compat.h）；miniaudio/stb 標頭僅本函式庫內部需要。
target_include_directories(overkey_tui_compat
    PUBLIC ./include
    PRIVATE ${miniaudio_SOURCE_DIR} ${stb_SOURCE_DIR})
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
target_link_libraries(overkey_tui_compat
    PUBLIC overkey_core Threads::Threads ${CMAKE_DL_LIBS} m
    PRIVATE ZLIB::ZLIB)
if(APPLE)  # 讀取每塊音訊的實際播出時刻與裝置延遲
    target_link_libraries(overkey_tui_compat PRIVATE "-framework AudioToolbox" "-framework CoreAudio")
endif()

add_executable(overkey-tui
    src/tui_main.cpp
    src/app/collections_screen.cpp
    src/app/entry.cpp
    src/app/foreign_screen.cpp
    src/app/graphics.cpp
    src/app/help_screen.cpp
    src/app/history_screen.cpp
    src/app/hit_sound_bank.cpp
    src/app/intro_audio.cpp
    src/app/intro_screen.cpp
    src/app/map_preview.cpp
    src/app/menu.cpp
    src/app/menu_info.cpp
    src/app/metric_worker.cpp
    src/app/note_renderer.cpp
    src/app/play_hud.cpp
    src/app/play_result.cpp
    src/app/play_screen.cpp
    src/app/practice_screen.cpp
    src/app/result_screen.cpp
    src/app/settings_screen.cpp
    src/app/song_list.cpp
    src/app/stats_screen.cpp
    src/app/ui_common.cpp
    src/tui.cpp
    src/kitty_gfx.cpp
    src/frame_pacer.cpp
)
# OVERKEY_HEADLESS：讓 raii.h 改用 rl_compat.h 而非 raylib。
target_compile_definitions(overkey-tui PRIVATE OVERKEY_HEADLESS)
target_link_libraries(overkey-tui PRIVATE overkey_tui_compat)
if(OVERKEY_VULKAN_AVAILABLE)
    target_sources(overkey-tui PRIVATE
        src/app/vulkan_intro.cpp
        src/shaders/intro.comp
        ${OVERKEY_INTRO_SHADER_HEADER})
    target_include_directories(overkey-tui PRIVATE
        ${vulkan_headers_SOURCE_DIR}/include
        ${OVERKEY_GENERATED_DIR})
    target_compile_definitions(overkey-tui PRIVATE OVERKEY_HAS_VULKAN=1)
endif()

# ---- 安裝 ----
install(TARGETS overkey-tui)
if(APPLE)  # strip 會使簽章失效；Apple Silicon 拒絕執行未簽章的程式，故重新 ad-hoc 簽署
    install(CODE [[execute_process(COMMAND codesign --force --sign -
        "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/overkey-tui")]])
endif()
install(FILES README.md DESTINATION share/doc/OverKey)

# 測試：只編 core 原始碼，headless 可跑
enable_testing()
# test_core 加 src/tui.cpp：PixelCanvas（UTF-8 排版/背景色）的 headless 單元測試
add_executable(test_core tests/test_core.cpp src/settings.cpp src/map.cpp src/scroll.cpp src/play.cpp src/scores.cpp src/mods.cpp src/replay.cpp src/replay_store.cpp src/foreign_replay.cpp src/lzma.cpp src/ghost.cpp src/calibration.cpp src/hitsounds.cpp src/time_stretch.cpp src/practice.cpp src/favorites.cpp src/collections.cpp src/md5.cpp src/pp.cpp src/rating_tracker.cpp src/library.cpp src/search.cpp src/stats.cpp src/metric_cache.cpp src/tui.cpp src/kitty_gfx.cpp src/frame_pacer.cpp)
target_include_directories(test_core PRIVATE ./include)
target_link_libraries(test_core PRIVATE Threads::Threads)
add_test(NAME core COMMAND test_core)
add_executable(test_intro_audio tests/test_intro_audio.cpp src/app/intro_audio.cpp)
target_include_directories(test_intro_audio PRIVATE ./src/app)
add_test(NAME intro_audio COMMAND test_intro_audio)
# 在虛擬終端機裡實際執行遊戲；只要排除可用 ctest -LE smoke
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME smoke COMMAND Python3::Interpreter
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke.py $<TARGET_FILE:overkey-tui>)
    set_tests_properties(smoke PROPERTIES LABELS smoke TIMEOUT 300)
endif()

# ---- 打包（CPack）----
set(CPACK_PACKAGE_NAME "OverKey")
set(CPACK_PACKAGE_VENDOR "Young-TW")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Falling-rhythm game (osu!mania / Quaver) in the terminal (TUI)")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_CONTACT "Young-TW")
set(CPACK_STRIP_FILES ON)
if(APPLE)
    set(CPACK_GENERATOR "TGZ;ZIP")
    set(CPACK_SYSTEM_NAME "macOS")
else()
    set(CPACK_GENERATOR "TGZ;ZIP;DEB")
endif()
# 執行檔動態連結 libc/libstdc++（ALSA/Pulse 由 miniaudio 於執行期 dlopen）：
# 交給 dpkg-shlibdeps 自動推導 .deb 相依
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Young-TW")
set(CPACK_DEBIAN_PACKAGE_SECTION "games")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
include(CPack)
