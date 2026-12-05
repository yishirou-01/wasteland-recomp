# Third-Party Notices & Copyright Disclaimer

## Non-Affiliation & Game Copyright Disclaimer

**Wasteland Recomp** is an independent, fan-made open-source static recompilation and modding toolkit. It is **not** affiliated with, endorsed by, or sponsored by Activision, Neversoft, Tony Hawk, or Microsoft Corporation.

- This repository and its GitHub Releases contain **zero** copyrighted game assets, executable code, or data from *Tony Hawk's American Wasteland*.
- Users must supply their own legally obtained Xbox 360 copy/ISO of the game; all extraction and static recompilation happen locally on the user's machine.

---

## ReXGlue SDK & Xenia (BSD 3-Clause License)

Wasteland Recomp uses and distributes prebuilt binaries of the patched **ReXGlue Native Vulkan SDK** (upstream: <https://github.com/rexglue/rexglue-sdk>, commit `c94f5ebdcb3c9d1a460ca48e04f9758448f8d518`, plus `sdk_patch/thaw-sdk-full.patch`). Neither Tom Clay, Ben Vanik, nor the ReXGlue/Xenia contributors endorse or sponsor this project.

```text
Copyright (c) 2026, Tom Clay <tomc@tctechstuff.com>

Portions of this software are derived from the Xenia project:
Copyright (c) 2022, Ben Vanik and Xenia project contributors
https://xenia.jp

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## Third-Party Libraries Bundled with Prebuilt SDK Releases

Prebuilt SDK archives (`rexglue-sdk-*.tar.xz` / `rexglue-sdk-*.zip`) include a `LICENSES/` directory containing the full license texts of all ReXGlue SDK submodules, including:

- **SDL3** — Zlib License (<https://github.com/libsdl-org/SDL>)
- **Dear ImGui** — MIT License (<https://github.com/ocornut/imgui>)
- **Vulkan-Headers / Vulkan-Loader / SPIRV-Tools / SPIRV-Headers / MoltenVK** — Apache-2.0 License
- **VulkanMemoryAllocator (VMA)** — MIT License
- **glslang** — BSD 3-Clause / Khronos Licenses
- **Tracy Profiler** — BSD 3-Clause License
- **spdlog / fmt / toml++ / inja / CLI11 / SIMDe / xxHash / utfcpp / o1heap** — MIT / BSD / BSL Licenses
- **libmspack** — LGPL-2.1 License (<https://github.com/kyz/libmspack>)
- **FFmpeg** — LGPL-2.1+ License (<https://ffmpeg.org>)

In accordance with **LGPL-2.1**, full source references, the exact SDK commit, `sdk_patch/thaw-sdk-full.patch`, and build instructions (including the *"Build SDK from source"* option in `thaw_launcher.py`) are provided so anyone may rebuild or relink the SDK from source at any time.

---

## Other Third-Party Components in This Repository

- **SDL_GameControllerDB (`gamecontrollerdb.txt`)** — Zlib License (<https://github.com/mdqinc/SDL_GameControllerDB>)
- **Three.js** (used in Mod Studio 3D preview) — MIT License (<https://threejs.org>)
