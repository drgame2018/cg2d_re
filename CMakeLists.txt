cmake_minimum_required(VERSION 3.25)

project(cg2d_re LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR
        NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "cg2d_re 仅支持 Windows/MSVC/x64 配置。")
endif()

enable_language(C RC)

option(TAOMOLI "启用 TAOMOLI 编译分支" OFF)
option(TMD "在非Debug配置中启用Themida保护标记" OFF)
option(CG2D_RANDOMIZE_FUNCTION_ORDER "每次客户端链接时随机排列可排序函数" OFF)

# VG01：vTag由构建者指定；版本头在配置与每次构建时更新，仅内容变化时改写。
set(vTag "" CACHE STRING "显示版本后缀，例如beta；留空表示无后缀")
if(NOT "${vTag}" MATCHES "^[A-Za-z0-9._+-]*$")
    message(FATAL_ERROR "vTag只允许英文数字及点、下划线、加号、减号。")
endif()
find_package(Git REQUIRED)
configure_file(src/platform/GenerateVersion.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/GenerateVersion.cmake" @ONLY)
include("${CMAKE_CURRENT_BINARY_DIR}/GenerateVersion.cmake")
add_custom_target(cg2d_re_version
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/GenerateVersion.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h"
    COMMENT "Updating client version header"
    VERBATIM)

# 用户提供的本地SDK；只向自有客户端目标传播，不影响第三方库构建缓存。
add_library(cg2d_re_tmd INTERFACE)
if(TMD)
    set(cg2d_re_tmd_directory "${CMAKE_CURRENT_SOURCE_DIR}/3rd/tmd")
    if(NOT EXISTS "${cg2d_re_tmd_directory}/SecureEngineSDK64.lib")
        message(FATAL_ERROR "启用TMD需要3rd/tmd/SecureEngineSDK64.lib。")
    endif()
    target_include_directories(cg2d_re_tmd SYSTEM INTERFACE
        "$<$<NOT:$<CONFIG:Debug>>:${cg2d_re_tmd_directory}>")
    target_compile_definitions(cg2d_re_tmd INTERFACE
        "$<$<NOT:$<CONFIG:Debug>>:TMD>")
    # 同时满足SDK头中的pragma comment(lib)及显式链接依赖。
    target_link_directories(cg2d_re_tmd INTERFACE
        "$<$<NOT:$<CONFIG:Debug>>:${cg2d_re_tmd_directory}>")
    target_link_libraries(cg2d_re_tmd INTERFACE
        "$<$<NOT:$<CONFIG:Debug>>:${cg2d_re_tmd_directory}/SecureEngineSDK64.lib>")
endif()

# 统一 Windows 头文件行为，覆盖本目录目标及后续子目录。
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)

# 固定本地源码及构建目录，保留依赖探测缓存和已有对象文件。
# 发布包的REVISION.txt避免宿主仓库提交变化触发SDL版本头重编。
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/3rd/SDL3/CMakeLists.txt")
    message(FATAL_ERROR "缺少3rd/SDL3源码，请恢复仓库中的SDL3 3.4.8依赖。")
endif()
set(SDL_SHARED OFF CACHE BOOL "不构建SDL动态库" FORCE)
set(SDL_STATIC ON CACHE BOOL "构建SDL静态库" FORCE)
set(SDL_LIBC ON CACHE BOOL "SDL使用宿主CRT" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "不构建SDL测试支持库" FORCE)
set(SDL_TESTS OFF CACHE BOOL "不构建SDL测试" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "不构建SDL示例" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "不生成SDL安装目标" FORCE)
block()
    # 所有配置沿客户端的/MT合同，覆盖SDL及其内部对象目标。
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
    add_subdirectory(3rd/SDL3 EXCLUDE_FROM_ALL)
endblock()

# LBG01：固定本地SDL3_mixer及Vorbis依赖，仅静态构建WAV/MP3/Ogg Vorbis。
block()
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(INSTALL_DOCS OFF)
    set(INSTALL_PKG_CONFIG_MODULE OFF)
    set(INSTALL_CMAKE_PACKAGE_MODULE OFF)
    set(SDLMIXER_VENDORED ON CACHE BOOL "" FORCE)
    set(SDLMIXER_STRICT ON CACHE BOOL "" FORCE)
    set(SDLMIXER_DEPS_SHARED OFF CACHE BOOL "" FORCE)
    foreach(feature INSTALL TESTS EXAMPLES AIFF AU VOC FLAC GME MOD MIDI OPUS
            WAVPACK MP3_MPG123 VORBIS_STB VORBIS_TREMOR)
        set(SDLMIXER_${feature} OFF CACHE BOOL "" FORCE)
    endforeach()
    foreach(feature WAVE MP3 MP3_DRMP3 VORBIS_VORBISFILE)
        set(SDLMIXER_${feature} ON CACHE BOOL "" FORCE)
    endforeach()
    add_subdirectory(3rd/SDL3_mixer EXCLUDE_FROM_ALL)
    foreach(feature WAVE MP3_DRMP3 VORBIS_VORBISFILE)
        get_directory_property(bgm_decoder_enabled DIRECTORY 3rd/SDL3_mixer
            DEFINITION SDLMIXER_${feature}_ENABLED)
        if(NOT bgm_decoder_enabled)
            message(FATAL_ERROR "LBG01缺少必要解码后端：${feature}。")
        endif()
    endforeach()
endblock()

# BLM01：使用仓库内的 yaml-cpp 源码。
set(YAML_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_FORMAT_SOURCE OFF CACHE BOOL "" FORCE)
set(YAML_CPP_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(3rd/yaml-cpp EXCLUDE_FROM_ALL)
target_compile_options(yaml-cpp PRIVATE /GR- /utf-8)

# NHM01：只使用仓库已带的LZ4块库，不启用第三方工具或测试。
add_library(cg2d_re_lz4 STATIC 3rd/lz4/lib/lz4.c)
target_include_directories(cg2d_re_lz4 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/3rd/lz4/lib")
target_compile_options(cg2d_re_lz4 PRIVATE /utf-8)

# LUM01：用户提供的x64预编译静态库直接链接进客户端，不构建LuaJIT源码。
add_library(cg2d_re_luajit_prebuilt STATIC IMPORTED)
set_target_properties(cg2d_re_luajit_prebuilt PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/3rd/luajit/lua51.lib")
target_include_directories(cg2d_re_luajit_prebuilt INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/3rd/luajit")

set(cg2d_re_core_sources
    src/text/Encoding.cpp
        src/resource/ResourcePaths.cpp
    src/resource/GraphicDecode.cpp
    src/resource/GraphicInfo.cpp
    src/resource/AnimationRuntime.cpp
    src/resource/AnimationCleanup.cpp
    src/resource/AnimationList.cpp
    src/resource/GraphicAlloc.cpp
    src/resource/GraphicRead.cpp
    src/render/Palette.cpp
    src/render/Font.cpp
    src/render/GraphicCacheState.cpp
    src/render/GraphicDxCache.cpp
    src/render/PngImage.cpp
    src/render/Canvas.cpp
    src/render/GraphicPaletteCache.cpp
    src/render/RendererResources.cpp
    src/render/SurfaceState.cpp
    src/platform/LegacyWindow.cpp
)

# 真实业务链由客户端目标承接；缺失依赖按原合同实现，不以占位体消除链接缺口。
set(cg2d_re_startup_sources
    src/script/LuaRuntime.cpp
    src/script/LuaData.cpp
    src/ui/WindowComponents.cpp
    src/ui/WindowElements.cpp
    src/ui/WindowExtension.cpp
    src/script/LuaUIProxy.cpp
    src/script/LuaControlEvents.cpp
    src/script/LuaUI.cpp
    src/script/LuaWindowRuntime.cpp
    src/script/LuaIO.cpp
    src/script/LuaAudio.cpp
    src/script/LuaConstants.cpp
    src/script/AutoBattle.cpp
    src/script/BigMapSurface.cpp
    src/script/Copilot.cpp
    src/ui/controls/UIControl.cpp
    src/ui/controls/ImageControl.cpp
    src/ui/controls/AnimeControl.cpp
    src/ui/controls/TextControl.cpp
    src/ui/controls/PngImageControl.cpp
    src/ui/controls/TextInputControl.cpp
    src/ui/controls/ScrollViewControl.cpp
    src/ui/controls/MapExControl.cpp
    src/ui/controls/CanvasControl.cpp
    src/platform/ClientInitialization.cpp
    src/platform/LoadingScreen.cpp
    src/render/RendererRebuild.cpp
    src/platform/StartupState.cpp
    src/platform/StartupCommon.cpp
        src/platform/CommandOptions.cpp
    src/platform/WindowLifecycle.cpp
    src/platform/AssistantWindow.cpp
    src/platform/ExternalChatWindow.cpp
    src/platform/PanelWindow.cpp
    src/platform/WindowProcedure.cpp
    src/platform/imeImpl.cpp
    src/platform/ClientShutdown.cpp
    src/platform/MainLoop.cpp
    src/platform/MainLoopSupport.cpp
    src/platform/LegacyCryptInt.cpp
    src/platform/LegacyModuleDigest.cpp
    src/platform/platformTool.cpp
    src/platform/SdlAudioBackend.cpp
    src/platform/FileBgmBackend.cpp
    src/platform/CgTransport.cpp
    src/platform/ServerAddressPolicy.cpp
    src/platform/LegacyWavesReverb.cpp
    src/platform/LegacyAudioMath.cpp
    src/platform/RuntimeInitialization.cpp
    src/platform/LegacyMouse.cpp
    src/platform/LegacyCursor.cpp
    src/platform/MapEffectMath.cpp
    # 用户排除屏幕键盘；LegacyExternalKeyboard*.cpp仅保留为历史源码。
    src/ui/HitTest.cpp
    src/ui/LegacyUiRecord.cpp
    src/world/GuildState.cpp
    src/audio/LegacyAudio.cpp
    src/audio/FileBgm.cpp
    src/world/Blacklist.cpp
    src/world/ChatHistory.cpp
    src/input/Input.cpp
    src/input/InputKeyDispatch.cpp
    src/input/InputCaret.cpp
    src/scene/login/LoginConnection.cpp
    src/scene/login/LoginInput.cpp
    src/scene/login/LoginSavedState.cpp
    src/scene/login/LoginInputController.cpp
    src/scene/login/LoginCapability3InputController.cpp
    src/scene/login/LoginCapability3Scene.cpp
    src/scene/login/LoginCapability4Modal.cpp
    src/scene/login/LoginCapability4Scene.cpp
    src/render/DrawGraphic.cpp
    src/render/DrawGraphicHover.cpp
    src/Yobi/base.cpp
    src/Yobi/animation.cpp
    src/Yobi/window.cpp
    src/Yobi/preview.cpp
    src/Yobi/map_actor.cpp
    src/world/WorldActor.cpp
    src/Yobi/map_observation.cpp
    src/Yobi/map_transition.cpp
    src/Yobi/map_render.cpp
    src/world/WorldActorDrawing.cpp
    src/Yobi/environment.cpp
    src/Yobi/battle_base.cpp
    src/Yobi/battle_scene.cpp
    src/Yobi/battle_message.cpp
    src/Yobi/battle_skill.cpp
    src/Yobi/battle_skill_effect.cpp
    src/Yobi/battle_skill_attack.cpp
    src/Yobi/battle_skill_status.cpp
    src/Yobi/battle_skill_special.cpp
    src/Yobi/battle_actor.cpp
    src/Yobi/battle_attack.cpp
    src/Yobi/battle_cast.cpp
    src/Yobi/battle_status.cpp
    src/Yobi/battle_ride.cpp
    src/Yobi/battle_effect.cpp
    src/Yobi/battle_impact.cpp
    src/Yobi/battle_attachment.cpp
    src/Yobi/battle_display.cpp
    src/ui/WindowRuntime.cpp
    src/ui/windows/WindowAdventureLog.cpp
    src/ui/windows/WindowAlbumDetail.cpp
    src/ui/windows/WindowAlbumList.cpp
    src/ui/windows/WindowAppearance.cpp
    src/ui/windows/WindowAttributeTarget.cpp
    src/ui/windows/WindowBank.cpp
    src/ui/windows/WindowBattleCommand.cpp
    src/ui/windows/WindowBattleItems.cpp
    src/ui/windows/WindowBattlePets.cpp
    src/ui/windows/WindowBattleResult.cpp
    src/ui/windows/WindowBattleStateNotice.cpp
    src/ui/windows/WindowBigMap.cpp
    src/ui/windows/WindowBlacklist.cpp
    src/ui/windows/WindowBottomBar.cpp
    src/ui/windows/WindowChat.cpp
    src/ui/windows/WindowConfirmation.cpp
    src/ui/windows/WindowContacts.cpp
    src/ui/windows/WindowCraft.cpp
    src/ui/windows/WindowCrystalExchangeShop.cpp
    src/ui/windows/WindowCrystalShop.cpp
    src/ui/windows/WindowCrystalTrade.cpp
    src/ui/windows/WindowDialog.cpp
    src/ui/windows/WindowEmote.cpp
    src/ui/windows/WindowGather.cpp
    src/ui/windows/WindowGroupSelect.cpp
    src/ui/windows/WindowGuildDetails.cpp
    src/ui/windows/WindowGuildRank.cpp
    src/ui/windows/WindowHotkeys.cpp
    src/ui/windows/WindowInventory.cpp
    src/ui/windows/WindowItemStorage.cpp
    src/ui/windows/WindowItemUse.cpp
    src/ui/windows/WindowMail.cpp
    src/ui/windows/WindowMailCompose.cpp
    src/ui/windows/WindowMailRead.cpp
    src/ui/windows/WindowMessageBoard.cpp
    src/ui/windows/WindowMiniMail.cpp
    src/ui/windows/WindowMiniMap.cpp
    src/ui/windows/WindowOwnProfile.cpp
    src/ui/windows/WindowOwnProfileCategory.cpp
    src/ui/windows/WindowPetAttributes.cpp
    src/ui/windows/WindowPetDetail.cpp
    src/ui/windows/WindowPetEquipment.cpp
    src/ui/windows/WindowPetList.cpp
    src/ui/windows/WindowPetMailCompose.cpp
    src/ui/windows/WindowPetSkillChoice.cpp
    src/ui/windows/WindowPetSkills.cpp
    src/ui/windows/WindowPlayerAttributes.cpp
    src/ui/windows/WindowPlayerProfile.cpp
    src/ui/windows/WindowPlayerTitles.cpp
    src/ui/windows/WindowProfile.cpp
    src/ui/windows/WindowProfileCategory.cpp
    src/ui/windows/WindowProfileReply.cpp
    src/ui/windows/WindowProfileSearch.cpp
    src/ui/windows/WindowProfileView.cpp
    src/ui/windows/WindowQuantity.cpp
    src/ui/windows/WindowSettings.cpp
    src/ui/windows/WindowShop.cpp
    src/ui/windows/WindowShopChoice.cpp
    src/ui/windows/WindowShortcutBar.cpp
    src/ui/windows/WindowSkill.cpp
    src/ui/windows/WindowSkillResult.cpp
    src/ui/windows/WindowSpectator.cpp
    src/ui/windows/WindowStall.cpp
    src/ui/windows/WindowStatusBar.cpp
    src/ui/windows/WindowTextList.cpp
    src/ui/windows/WindowTextTarget.cpp
    src/ui/windows/WindowTimerNotice.cpp
    src/ui/windows/WindowTrade.cpp
    src/ui/windows/WindowTradeTarget.cpp
    src/ui/windows/WindowWorkResult.cpp
    src/ui/WindowPrototypes.cpp
    src/network/NetworkRuntime.cpp
    src/network/CgConnection.cpp
    src/render/GraphicPendingQueue.cpp
    src/platform/MouseDispatch.cpp
    src/render/DrawAllQueued.cpp
    src/render/LegacyTextureDrawing.cpp
    src/render/InputText.cpp
    src/render/TextPendingQueue.cpp
    src/scene/login/LoginMessage.cpp
    src/scene/login/LoginRequest.cpp
    src/scene/login/CharacterListRequest.cpp
    src/scene/login/CharacterDeletionRequest.cpp
    src/scene/login/CharacterCreationRequest.cpp
    src/scene/login/LoginModeScene.cpp
    src/scene/login/LoginOuterScene.cpp
    src/scene/login/LoginScene.cpp
    src/scene/character_select/CharacterSelectScene.cpp
    src/scene/character_select/CharacterListProgress.cpp
    src/scene/character_select/CharacterAuthenticationFailure.cpp
    src/scene/character_select/CharacterDeletionProgress.cpp
    src/scene/character_select/CharacterDeletionConfirmation.cpp
    src/scene/character_select/CharacterModalButton.cpp
    src/scene/character_select/CharacterSelectModal.cpp
    src/scene/character_select/CharacterVersionUpgrade.cpp
    src/scene/character_select/CharacterSelectPreview.cpp
    src/scene/character_select/CharacterSelectSlot.cpp
    src/scene/login/LoginState.cpp
    src/world/GameTime.cpp
    src/world/MailState.cpp
    src/world/SceneState.cpp
    src/world/WorldObjectState.cpp
    src/world/MapDrawCache.cpp
    src/world/MapSceneDrawing.cpp
    src/world/RenderInput.cpp
    src/world/WorldUpdate.cpp
)

# BRS01/D03：由宿主 Windows CRT 进入唯一真实 WinMain，不设置私有 /ENTRY。
configure_file(src/platform/FixedMusic.rc.in "${CMAKE_CURRENT_BINARY_DIR}/FixedMusic.rc" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/FixedMusic.rc" PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/app.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/audio/fixed_0.wav;${CMAKE_CURRENT_SOURCE_DIR}/src/audio/fixed_1.wav")
add_executable(cg2d_re_client WIN32
    ${cg2d_re_core_sources}
    ${cg2d_re_startup_sources}
    src/render/SdlPresenter.cpp
    src/platform/ClientEntry.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/FixedMusic.rc"
)

set_target_properties(cg2d_re_client PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME cg2d_re)
add_dependencies(cg2d_re_client cg2d_re_version)
target_include_directories(cg2d_re_client PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
# 版本只由登录模块消费，避免生成目录变化影响其他源文件的编译命令。
set_property(SOURCE src/scene/login/LoginScene.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(cg2d_re_client PRIVATE cxx_std_20)
target_compile_options(cg2d_re_client PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:/GR-;/utf-8;/W4;/arch:AVX2>")
# 保持原startup及入口的浮点设置，不扩大到原core／render源码。
set_source_files_properties(${cg2d_re_startup_sources} src/platform/ClientEntry.cpp
    PROPERTIES COMPILE_OPTIONS /fp:strict)
# 保留原 sprintf/fopen 的行为；有效缓冲区等调用前提在各还原接口中记录。
target_compile_definitions(cg2d_re_client PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(cg2d_re_client PRIVATE
    cg2d_re_lz4 cg2d_re_luajit_prebuilt cg2d_re_tmd
    SDL3::SDL3-static SDL3_mixer::SDL3_mixer-static yaml-cpp::yaml-cpp
    user32 shell32 gdi32 gdiplus windowscodecs shlwapi imm32
    ws2_32 winmm iphlpapi ole32 bcrypt dbghelp wininet dnsapi)
# LUM01：预编译LuaJIT使用Release静态CRT；参与客户端链接的源码目标在Debug也须匹配/MT。
# 保留各配置的调试信息与优化设置；SDL静态目标已在其子目录作用域匹配/MT。
set_target_properties(cg2d_re_client cg2d_re_lz4 yaml-cpp
    PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
# 保留链接映射及EXE导出符号，仅停止生成额外的导入库／导出描述文件。
target_link_options(cg2d_re_client PRIVATE /NOIMPLIB /NOEXP
    "/MAP:$<TARGET_FILE_DIR:cg2d_re_client>/cg2d_re.map")

if(CG2D_RANDOMIZE_FUNCTION_ORDER)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    if(CMAKE_GENERATOR MATCHES "^Visual Studio")
        set(cg2d_re_object_args
            --object-dir "${CMAKE_CURRENT_BINARY_DIR}/cg2d_re_client.dir/$<CONFIG>")
    elseif(CMAKE_GENERATOR STREQUAL "Ninja" OR
            CMAKE_GENERATOR STREQUAL "Ninja Multi-Config")
        if(NOT IS_ABSOLUTE "${CMAKE_MAKE_PROGRAM}")
            message(FATAL_ERROR "无法确定Ninja的绝对路径。")
        endif()
        if(CMAKE_GENERATOR STREQUAL "Ninja Multi-Config")
            set(cg2d_re_ninja_file "build-$<CONFIG>.ninja")
        else()
            set(cg2d_re_ninja_file "build.ninja")
        endif()
        set(cg2d_re_object_args
            --ninja "${CMAKE_MAKE_PROGRAM}"
            --ninja-build-file "${cg2d_re_ninja_file}"
            --binary-dir "${CMAKE_CURRENT_BINARY_DIR}"
            --target-file "$<TARGET_FILE:cg2d_re_client>")
    else()
        message(FATAL_ERROR "函数顺序随机化仅支持Visual Studio或Ninja生成器。")
    endif()
    if(NOT IS_ABSOLUTE "${CMAKE_LINKER}")
        message(FATAL_ERROR "无法确定当前MSVC链接器的绝对路径。")
    endif()
    get_filename_component(cg2d_re_linker_dir "${CMAKE_LINKER}" DIRECTORY)
    set(cg2d_re_dumpbin "${cg2d_re_linker_dir}/dumpbin.exe")
    if(NOT EXISTS "${cg2d_re_dumpbin}")
        message(FATAL_ERROR "当前MSVC工具链缺少dumpbin.exe：${cg2d_re_dumpbin}")
    endif()
    set(cg2d_re_order_file
        "${CMAKE_CURRENT_BINARY_DIR}/cg2d_re_client.$<CONFIG>.order")
    target_compile_options(cg2d_re_client PRIVATE
        "$<$<COMPILE_LANGUAGE:CXX>:/Gy>")
    set_property(TARGET cg2d_re_client PROPERTY MSVC_DEBUG_INFORMATION_FORMAT
        "$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>")
    target_link_options(cg2d_re_client PRIVATE /INCREMENTAL:NO /WX:4037,4075
        "/ORDER:@${cg2d_re_order_file}")
    add_custom_command(TARGET cg2d_re_client PRE_LINK
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/GenerateFunctionOrder.py"
            ${cg2d_re_object_args}
            --order-file "${cg2d_re_order_file}"
            --dumpbin "${cg2d_re_dumpbin}"
        BYPRODUCTS "${cg2d_re_order_file}"
        VERBATIM)
endif()

# 用户要求一次性转换固定MIDI；本工具不参与默认构建或客户端链接。
add_executable(cg2d_re_midi_to_wav EXCLUDE_FROM_ALL
    src/tools/MidiToWav.cpp src/tools/LegacyMidiSynth.cpp)
target_include_directories(cg2d_re_midi_to_wav PRIVATE src/tools)
target_compile_features(cg2d_re_midi_to_wav PRIVATE cxx_std_20)
target_compile_options(cg2d_re_midi_to_wav PRIVATE /GR- /utf-8 /W4)
target_link_libraries(cg2d_re_midi_to_wav PRIVATE SDL3::SDL3-static)
set_target_properties(cg2d_re_midi_to_wav PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)

# 业务开关覆盖全部自有目标，不传播至SDL、yaml-cpp和LZ4，避免切换时重编依赖。
foreach(cg2d_re_target IN ITEMS cg2d_re_client cg2d_re_midi_to_wav)
    target_compile_definitions(${cg2d_re_target} PRIVATE
        "$<$<BOOL:${TAOMOLI}>:TAOMOLI>"
        "$<$<CONFIG:Debug>:MY_DEBUG>")
endforeach()
