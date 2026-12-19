# Simple Piano

A desktop piano app built with JUCE.

![Simple Piano](assets/screenshot.png)

## Build on Windows

Requires CMake 3.22 or later, a C++20 compiler, and JUCE. The project expects JUCE in `third_party/JUCE`; the local build used JUCE 8.0.5.

```sh
git clone --branch 8.0.5 https://github.com/juce-framework/JUCE.git third_party/JUCE
cmake -S . -B build
cmake --build build --config Release
```

The executable is at `build/SimplePiano_artefacts/Release/SimplePiano.exe`.

## Piano samples

`assets/piano.pack` contains a trimmed, encoded subset of Salamander Grand Piano V3 by Alexander Holm (CC BY). See https://github.com/sfzinstruments/SalamanderGrandPiano and `tools/build_piano_pack.py`.