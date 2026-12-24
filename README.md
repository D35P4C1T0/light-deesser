# Light Deesser

A lightweight, transparent split-band de-esser for Linux (x86-64 and ARM64, as LV2 and VST3) and macOS (Apple Silicon and Intel, as AU and VST3). Light Deesser isolates the selected sibilance band with a phase-coherent 4th-order Linkwitz-Riley crossover and attenuates only that band using a stereo-linked lookahead RMS detector, leaving vocal body and top-end air untouched. It processes mono or stereo audio in 32-bit float with constant latency across quality modes (70 samples + 4 ms lookahead, e.g. 262 samples at 48 kHz).

<img src="editor.png" alt="Light Deesser editor showing 10.2 dB of gain reduction" width="520" />

## Editor

The 520 × 412 editor embeds in X11 hosts (including through XWayland) on Linux and native Cocoa (`NSView`) hosts on macOS. Drag a knob vertically (hold Shift for fine adjustment) or drag a slider, scroll for fine adjustments, or right-click / double-click to reset. Click the S-band curve to cycle bands. After clicking a control, use Tab to move, arrow keys to adjust, Space to cycle choices and Home to reset.

**S Reduction** shows how much gain reduction is applied to the selected S band, before Mix and Make Up. It falls at 30 dB per second so short consonants remain visible. The bar spans 0–24 dB and the numeric readout continues above 24 dB. Bypass clears the meter.

## Performance

The DSP runs a planar 128-sample block pipeline with architecture-specific SIMD optimizations and zero heap allocations on the audio thread:

- **ARM64 (macOS Apple Silicon & Linux aarch64)**: 128-bit NEON with hardware FMA, `ld2`/`st2` half-band interleave, and `FPCR` flush-to-zero.
- **x86-64 (Linux & macOS Intel)**: portable SSE2 baseline with automatic runtime dispatch to 256-bit AVX2+FMA (`MXCSR` FTZ/DAZ).
- **DSP design**: 6-biquad exact phase-coherent LR4 split-band crossover (`0.000 dB` unity sum, exact SVF state handoff during band ramps), stereo-linked 4 ms lookahead RMS detector with 8 ms hold and 2-stage triangular gain smoothing (zero onset overshoot, `< -145 dB` THD/IMD), oversampled S-band gain modulation (`1×–8×`) with exact quiet-block FIR skip, and silent-track auto-sleep.

Typical single-core CPU usage at 48 kHz on Apple M4: ~0.085% (vocal) / ~0.094% (continuous broadband noise) at default **Good** (2×) stereo, ~0.16% at **Ultra** (8×) stereo, and ~0.001% on silent tracks.

## Build and install

The first build downloads the Steinberg VST3 SDK and C API at tag `v3.8.1_build_84`. Steinberg's validator runs when the VST3 plugin links.

```sh
./build.sh
```

### Linux (LV2 and VST3)

Install Git, CMake 3.25 or newer, Ninja, a C++20 GCC or Clang toolchain, pkg-config and development headers for LV2, X11 and Cairo with Xlib support.

| Format | Build output | Install directory |
|---|---|---|
| LV2 | `build/native/lv2/LightDeesser.lv2` | `~/.lv2/` |
| VST3 | `build/native/VST3/Release/LightDeesser.vst3` | `~/.vst3/` |

```sh
mkdir -p ~/.lv2 ~/.vst3
cp -R build/native/lv2/LightDeesser.lv2 ~/.lv2/
cp -R build/native/VST3/Release/LightDeesser.vst3 ~/.vst3/
```

### macOS (AU and VST3)

Install Xcode Command Line Tools, Git, CMake 3.25 or newer, and Ninja.

| Format | Build output | Install directory |
|---|---|---|
| AU (AUv2) | `build/native/AU/Release/LightDeesser.component` | `~/Library/Audio/Plug-Ins/Components/` |
| VST3 | `build/native/VST3/Release/LightDeesser.vst3` | `~/Library/Audio/Plug-Ins/VST3/` |

```sh
mkdir -p ~/Library/Audio/Plug-Ins/Components ~/Library/Audio/Plug-Ins/VST3
cp -R build/native/AU/Release/LightDeesser.component ~/Library/Audio/Plug-Ins/Components/
cp -R build/native/VST3/Release/LightDeesser.vst3 ~/Library/Audio/Plug-Ins/VST3/
codesign --force --deep --sign - ~/Library/Audio/Plug-Ins/Components/LightDeesser.component
codesign --force --deep --sign - ~/Library/Audio/Plug-Ins/VST3/LightDeesser.vst3
```

Close your DAW before installing, then rescan plugins and open the editor. Your DAW's generic parameter editor is also available. LV2 hosts list **Light Deesser** for stereo tracks and **Light Deesser (Mono)** for mono tracks. AU and VST3 hosts select mono or stereo automatically.

## Dial in a vocal

1. Set **Monitor** to **Filter** and choose the **S band** that brings out the harsh consonants.
2. Switch to **Diff** and lower **Threshold** until you hear the sibilance you want to remove. If vowels come through clearly, raise the threshold or try another range.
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

On macOS, validate the installed Audio Unit with:

```sh
auval -v aufx LdEs LgDs
```

For the audio regression suite, install Python 3.10 or newer (and on Linux, the Lilv development package before running `./build.sh` to include LV2 tests):

```sh
ctest --test-dir build/native -V
```

The suite checks gain reduction on a 6 kHz tone, bypass, latency, output length and the SHA-256 digest of each raw float render across 63 cases covering mono and stereo, 32–192 kHz, all quality levels, monitoring modes, silence tails, automation, bypass and transport changes. LV2 samples the controls once per block and accepts optional transport events. VST3 applies the last automation point for each parameter at the start of each block.

The SHA-256 checksums in `tools/renders.sha256` are sensitive to 1–2 ULP floating-point rounding differences across SIMD instruction sets (SSE2, AVX2+FMA, NEON), compilers and math libraries (the SIMD pipeline matches the original scalar reference to roughly −127 dBFS RMS). Investigate any differences before updating `tools/renders.sha256`.

## Third-party notices

All plugin bundles include the SunPro notice for the logarithm routine adapted from musl. The VST3 bundle also includes the Steinberg SDK's MIT license. The test host uses Steinberg's VST3 C API under its own license.
