#!/bin/sh
set -eu
cd "$(dirname "$0")"
version=v3.8.1_build_84
if [ ! -d build/sdk ]; then
    git clone --depth 1 --branch "$version" https://github.com/steinbergmedia/vst3sdk build/sdk
fi
git -C build/sdk submodule update --init --depth 1 base cmake pluginterfaces public.sdk
if [ ! -d build/vst3_c_api ]; then
    git clone --depth 1 --branch "$version" https://github.com/steinbergmedia/vst3_c_api build/vst3_c_api
fi
cmake -S . -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native
resources=build/native/VST3/Release/LightDeesser.vst3/Contents/Resources
mkdir -p "$resources"
cp build/sdk/LICENSE.txt "$resources/Steinberg-MIT.txt"
sed -n '1,/^ \*\//p' src/detector_log.h > "$resources/SunPro.txt"
if [ -d build/native/lv2/LightDeesser.lv2 ]; then
    cp "$resources/SunPro.txt" build/native/lv2/LightDeesser.lv2/
fi
if [ -d build/native/AU/Release/LightDeesser.component ]; then
    mkdir -p build/native/AU/Release/LightDeesser.component/Contents/Resources
    cp "$resources/SunPro.txt" build/native/AU/Release/LightDeesser.component/Contents/Resources/
fi
