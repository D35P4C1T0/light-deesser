cmake_minimum_required(VERSION 3.25)
project(LightDeesser VERSION 1.0.0 LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()
set(CMAKE_CXX_STANDARD 20)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF)
set(SMTG_CREATE_PLUGIN_LINK OFF)
add_subdirectory(build/sdk sdk EXCLUDE_FROM_ALL)
smtg_enable_vst3_sdk()
smtg_add_vst3plugin(LightDeesser src/plugin.cpp)
target_link_libraries(LightDeesser PRIVATE sdk)
target_compile_options(LightDeesser PRIVATE -ffp-contract=off -fno-math-errno)

if(APPLE)
    target_sources(LightDeesser PRIVATE src/editor_mac.mm)
    target_link_libraries(LightDeesser PRIVATE "-framework Cocoa")

    add_library(LightDeesserAU MODULE src/au.mm src/editor_mac.mm)
    target_compile_options(LightDeesserAU PRIVATE -ffp-contract=off -fno-math-errno)
    target_link_libraries(LightDeesserAU PRIVATE
        "-framework AudioToolbox" "-framework CoreAudio" "-framework CoreFoundation" "-framework Cocoa")
    set_target_properties(LightDeesserAU PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "component"
        OUTPUT_NAME "LightDeesser"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/au/Info.plist"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/AU/$<CONFIG>")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LV2 REQUIRED IMPORTED_TARGET lv2)
    set(bundle "${CMAKE_CURRENT_BINARY_DIR}/lv2/LightDeesser.lv2")
    add_library(LightDeesserLV2 MODULE src/lv2.cpp)
    target_link_libraries(LightDeesserLV2 PRIVATE PkgConfig::LV2)
    target_compile_options(LightDeesserLV2 PRIVATE -ffp-contract=off -fno-math-errno)
    set_target_properties(LightDeesserLV2 PROPERTIES
        PREFIX "" OUTPUT_NAME LightDeesser LIBRARY_OUTPUT_DIRECTORY "${bundle}")
    pkg_check_modules(EDITOR REQUIRED IMPORTED_TARGET cairo-xlib x11)
    add_library(LightDeesserUI MODULE src/lv2_ui.cpp)
    set_target_properties(LightDeesserUI PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${bundle}")
    target_link_libraries(LightDeesserUI PRIVATE PkgConfig::LV2)
    foreach(target LightDeesser LightDeesserUI)
        target_sources(${target} PRIVATE src/editor.cpp)
        target_link_libraries(${target} PRIVATE PkgConfig::EDITOR)
    endforeach()
    foreach(file manifest.ttl LightDeesser.ttl)
        configure_file(lv2/${file} "${bundle}/${file}" COPYONLY)
    endforeach()
endif()

add_executable(vst_probe tools/vst_probe.cpp)
target_include_directories(vst_probe PRIVATE build/vst3_c_api)
if(NOT APPLE)
    target_link_libraries(vst_probe PRIVATE dl)
endif()

enable_testing()
add_test(NAME audio_regression
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/regression.py"
            $<TARGET_FILE:vst_probe> $<TARGET_FILE:LightDeesser>)

if(NOT APPLE)
    pkg_check_modules(LILV QUIET IMPORTED_TARGET lilv-0)
    if(LILV_FOUND)
        add_executable(lv2_probe tools/lv2_probe.cpp)
        target_include_directories(lv2_probe PRIVATE src)
        target_link_libraries(lv2_probe PRIVATE PkgConfig::LILV PkgConfig::LV2)
        add_test(NAME lv2_regression
            COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/regression.py"
                    $<TARGET_FILE:lv2_probe> "${bundle}/")
    endif()
endif()
