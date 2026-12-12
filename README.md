# Light Deesser

A lightweight de-esser for Linux x86-64, available as LV2 and VST3. Light Deesser listens for energy in a selected frequency band and reduces the level of the full signal when sibilance crosses the threshold. It processes mono or stereo audio in 32-bit float with a fixed latency of 70 samples.

## Build and install

Install Git, CMake 3.25 or newer, Ninja, a C++20 GCC toolchain, pkg-config and the LV2 development headers. The first build downloads the Steinberg VST3 SDK and C API at tag `v3.8.1_build_84`. Steinberg's validator runs when the VST3 plugin links.

```sh
./build.sh
```

Copy the complete bundle for each format you use.

| Format | Build output | Install directory |
|---|---|---|
| LV2 | `build/native/lv2/LightDeesser.lv2` | `~/.lv2/` |
| VST3 | `build/native/VST3/Release/LightDeesser.vst3` | `~/.vst3/` |

To install both from the project directory, close your DAW and run

```sh
mkdir -p ~/.lv2 ~/.vst3
cp -R build/native/lv2/LightDeesser.lv2 ~/.lv2/
cp -R build/native/VST3/Release/LightDeesser.vst3 ~/.vst3/
```

Rescan plugins and use your DAW's parameter editor. LV2 hosts list **Light Deesser** for stereo tracks and **Light Deesser (Mono)** for mono tracks. VST3 hosts select the channel layout automatically.

## Dial in a vocal

1. Set **Output Mode** to **Filter** and choose the **Frequency Range** that brings out the harsh consonants.
2. Switch to **Diff** and lower **Processing** until you hear the sibilance you want to remove. If vowels come through clearly, raise the threshold or try another range.
3. Return to **Normal**. Adjust **Intensity** for the amount of reduction and **Sharpness** for how gradually compression begins.
4. Use **Mix** to blend in the dry signal and **Make Up** to match levels. Toggle **On** to compare.

| Frequency Range | Detector band |
|---|---:|
| Low-Hi | 700 Hz – 6.4 kHz |
| Mid-Hi | 1.2 – 6.4 kHz |
| High (default) | 3 – 13.5 kHz |
| Hi-End | 3 – 20 kHz |

The upper cutoff is limited to 47.5% of the sample rate. **Good** (2×) is the default quality. **Standard** (1×) uses the least CPU. **Great** (4×) and **Ultra** (8×) increase oversampling and CPU use. Latency stays constant when switching quality.

## Test

Install Python 3.10 or newer. To include LV2 tests, install the Lilv development package before running `./build.sh`. CMake detects it through `pkg-config lilv-0`.

```sh
ctest --test-dir build/native -V
```

Both formats use the same checksums. The LV2 test loads each plugin through Lilv and runs in place. The suite checks latency, output length and the SHA-256 digest of each raw float render. Its 63 cases cover mono and stereo, 32–192 kHz, all quality levels, monitoring modes, silence tails, automation, bypass and transport changes. LV2 samples the controls once per block and accepts optional transport events. VST3 applies the last automation point for each parameter at the start of each block.

The checksums are sensitive to floating-point rounding. Keep contraction disabled and investigate any differences before updating `tools/renders.sha256`. Changes in the compiler, math library or test signal generator can affect the results.

## Third-party notices

Both bundles include the SunPro notice for the logarithm routine adapted from musl. The VST3 bundle also includes the Steinberg SDK's MIT license. The test host uses Steinberg's VST3 C API under its own license.
