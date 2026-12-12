cmake_minimum_required(VERSION 3.25)
project(LightDeesser VERSION 1.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF)
set(SMTG_CREATE_PLUGIN_LINK OFF)
add_subdirectory(build/sdk sdk EXCLUDE_FROM_ALL)
smtg_enable_vst3_sdk()
smtg_add_vst3plugin(LightDeesser src/plugin.cpp)
target_link_libraries(LightDeesser PRIVATE sdk)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LV2 REQUIRED IMPORTED_TARGET lv2)
set(bundle "${CMAKE_CURRENT_BINARY_DIR}/lv2/LightDeesser.lv2")
add_library(LightDeesserLV2 MODULE src/lv2.cpp)
target_link_libraries(LightDeesserLV2 PRIVATE PkgConfig::LV2)
set_target_properties(LightDeesserLV2 PROPERTIES
    PREFIX "" OUTPUT_NAME LightDeesser LIBRARY_OUTPUT_DIRECTORY "${bundle}")
foreach(file manifest.ttl LightDeesser.ttl)
    configure_file(lv2/${file} "${bundle}/${file}" COPYONLY)
endforeach()
foreach(plugin LightDeesser LightDeesserLV2)
    target_compile_options(${plugin} PRIVATE -ffp-contract=off -fno-math-errno)
endforeach()

add_executable(vst_probe tools/vst_probe.cpp)
target_include_directories(vst_probe PRIVATE build/vst3_c_api)
target_link_libraries(vst_probe PRIVATE dl)

enable_testing()
add_test(NAME audio_regression
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/regression.py"
            $<TARGET_FILE:vst_probe> $<TARGET_FILE:LightDeesser>)

pkg_check_modules(LILV QUIET IMPORTED_TARGET lilv-0)
if(LILV_FOUND)
    add_executable(lv2_probe tools/lv2_probe.cpp)
    target_include_directories(lv2_probe PRIVATE src)
    target_link_libraries(lv2_probe PRIVATE PkgConfig::LILV PkgConfig::LV2)
    add_test(NAME lv2_regression
        COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/regression.py"
                $<TARGET_FILE:lv2_probe> "${bundle}/")
endif()
