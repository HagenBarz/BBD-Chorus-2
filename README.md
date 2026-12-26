# BBD Chorus 2

![BBD Chorus 2 User Interface](docs/screenshot.png)

---

True-stereo analog bucket-brigade (BBD) chorus audio plugin inspired by classic 1024-stage MN3007 / MN3101 chorus pedals.

## Features

- **Dual-BBD True Stereo Engine**: Independent left and right BBD processing chains with subtle per-channel clock drift and power-supply sag.
- **Clocked 1024-Stage BBD Model**: Discrete clocked bucket-brigade simulation running internally at 176.4–192 kHz oversampling, featuring inter-bucket charge sharing, secondary comb tap, and sample-and-hold switching artifacts.
- **Analog Signal Conditioning**: +14 dB / -14 dB high-shelf pre-/de-emphasis at ~2.3 kHz, soft companding with 14 dB headroom, RC S&H edge smoothing, allpass phase dispersion, and subtle op-amp warmth.
- **Triangle LFO**: Concave-shaped triangle modulation (0.1–3.6 Hz) modeled after Schmitt-trigger / exponential VCO chorus LFOs.
- **Controls**: **Rate**, **Depth**, **Dry/Wet** (double-click any knob to reset to center), and click-free LED **Bypass**.

## Formats

- VST3 (Linux, macOS, Windows)
- LV2 (Linux, macOS, Windows)
- AU (macOS)
- Standalone (Linux, macOS, Windows)

## Building

### CMake (Recommended, Cross-Platform)

Requirements:

- CMake 3.22+
- A C++17 compiler (GCC/Clang on Linux, Xcode/Clang on macOS, MSVC on Windows)
- JUCE 9 (fetched automatically via CMake `FetchContent`, or pass a local checkout via `-DJUCE_DIR=/path/to/JUCE`)

Configure and build (Release):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

The built plugins are written to `build/BBDChorus2_artefacts/Release/`. To automatically copy plugins to your user plugin directory after building, add `-DPLUGIN_COPY_AFTER_BUILD=ON`.

---

## Credits & Third-Party Libraries

- **[JUCE Framework](https://juce.com/) ([GitHub](https://github.com/juce-framework/JUCE))**  
  Cross-platform C++ audio plugin and GUI framework by Raw Material Software Limited.  
  *License: GNU General Public License v3.0 (GPL-3.0) / JUCE Commercial License.*

- **[Steinberg VST3 Interface](https://www.steinberg.net/)**  
  VST is a registered trademark of Steinberg Media Technologies GmbH.

---

## License

Because this project uses the open-source edition of the **JUCE** framework,
it is distributed under the **[GNU General Public License v3.0 (GPL-3.0)](https://www.gnu.org/licenses/gpl-3.0.html)**.

---

## Author

**Hagen Barz** – [hagenbarz.de](https://hagenbarz.de)
