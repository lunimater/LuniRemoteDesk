cmake_minimum_required(VERSION 3.20)
project(LuniRemoteDesk VERSION 0.9.27 LANGUAGES C CXX)

if(NOT WIN32)
  message(FATAL_ERROR "LuniRemoteDesk is a Windows application.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)

# --- SDL2 (window, input, audio output) -------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL2
  GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
  GIT_TAG release-2.30.10
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(SDL2)

# --- Dear ImGui (UI) ---------------------------------------------------------
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.91.5
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer2.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL2::SDL2-static)

# --- ViGEmClient (virtual Xbox controllers via the ViGEmBus driver) --------
FetchContent_Declare(ViGEmClient
  GIT_REPOSITORY https://github.com/nefarius/ViGEmClient.git
  GIT_TAG master
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(ViGEmClient)

# --- FFmpeg (prebuilt shared build; scripts/setup-deps.ps1 downloads it) ----
set(FFMPEG_DIR "${CMAKE_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg dev+shared build root")
if(NOT EXISTS "${FFMPEG_DIR}/include/libavcodec/avcodec.h")
  message(FATAL_ERROR "FFmpeg not found in ${FFMPEG_DIR}. Run: powershell -ExecutionPolicy Bypass -File scripts/setup-deps.ps1")
endif()
add_library(ffmpeg INTERFACE)
target_include_directories(ffmpeg INTERFACE "${FFMPEG_DIR}/include")
foreach(lib avformat avcodec avutil swscale swresample)
  find_library(FFMPEG_${lib}_LIB NAMES ${lib} lib${lib}.dll.a PATHS "${FFMPEG_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
  target_link_libraries(ffmpeg INTERFACE ${FFMPEG_${lib}_LIB})
endforeach()

# --- LuniRemoteDesk ----------------------------------------------------------------
add_executable(LuniRemoteDesk WIN32
  src/main.cpp
  src/app/app.cpp
  src/app/app_ui.cpp
  src/app/guide.cpp
  src/app/startup.cpp
  src/app/tray.cpp
  src/app/ui/ui_kit.cpp
  src/third_party/qrcodegen/qrcodegen.cpp
  src/app/updater.cpp
  src/app/installer.cpp
  src/app/selftest.cpp
  src/common/config.cpp
  src/common/crypto.cpp
  src/common/firewall.cpp
  src/common/net.cpp
  src/common/paths.cpp
  src/common/tailscale.cpp
  src/common/util.cpp
  src/client/mic_capture.cpp
  src/client/recorder.cpp
  src/common/clipboard.cpp
  src/common/fec.cpp
  src/common/reliable.cpp
  src/common/voice.cpp
  src/common/wol.cpp
  src/common/upnp.cpp
  src/host/app_filter.cpp
  src/host/audio_capture.cpp
  src/host/cursor_shape.cpp
  src/host/default_mic.cpp
  src/host/display_mode.cpp
  src/host/file_receiver.cpp
  src/host/mic_player.cpp
  src/host/capture_dxgi.cpp
  src/host/gpu_scaler.cpp
  src/host/host_server.cpp
  src/host/input_injector.cpp
  src/host/privacy_mode.cpp
  src/host/service.cpp
  src/host/speaker_mute.cpp
  src/host/virtual_gamepads.cpp
  src/host/video_encoder.cpp
  src/host/web_server.cpp
  src/client/audio_player.cpp
  src/client/client_session.cpp
  src/client/video_decoder.cpp
  resources/luniremotedesk.rc)
target_compile_definitions(LuniRemoteDesk PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
  _WIN32_WINNT=0x0A00 WINVER=0x0A00)
if(MSVC)
  target_compile_options(LuniRemoteDesk PRIVATE /W3 /utf-8 /permissive-)
  target_link_options(LuniRemoteDesk PRIVATE /MANIFEST:NO)  # manifest comes from luniremotedesk.rc
endif()
target_link_libraries(LuniRemoteDesk PRIVATE imgui ffmpeg SDL2::SDL2main ViGEmClient::ViGEmClient setupapi
  d3d11 dxgi ws2_32 iphlpapi bcrypt crypt32 winmm ole32 user32 gdi32 shell32 advapi32 wtsapi32 comdlg32 version windowscodecs winhttp)

# Copy FFmpeg DLLs next to the exe.
file(GLOB FFMPEG_DLLS "${FFMPEG_DIR}/bin/*.dll")
add_custom_command(TARGET LuniRemoteDesk POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DLLS} $<TARGET_FILE_DIR:LuniRemoteDesk>)

install(TARGETS LuniRemoteDesk RUNTIME DESTINATION .)
install(FILES ${FFMPEG_DLLS} DESTINATION .)
