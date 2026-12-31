# KILL EFEK RAWA RONTOK 3.0
EXTREME PREMIUM ASI EDITION — By Rawarontek

## Status
Scaffold ASI Windows x86 only. It writes a startup log; it does NOT render a GUI, detect kills, clone victim skins, or play effects. No compiled ASI included.

## Build
Visual Studio 2022 with Desktop development with C++, CMake.
Open a Developer Command Prompt for VS 2022:
cmake -S . -B build -A Win32
cmake --build build --config Release

## Planned integration
- Dear ImGui DX9 backend, with proper device reset and input handling.
- Verified GTA SA 1.0 US and SA-MP version-specific adapters.
- Local victim representation using verified skin model lookup; no network entity mutation.
- RenderWare assets and effect lifecycle.

Do not install this scaffold as a finished mod. No third-party source or binary is bundled.
