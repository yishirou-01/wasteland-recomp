# Wasteland Recomp

<img width="2752" height="1003" alt="mindybannermid" src="https://github.com/user-attachments/assets/1d3adf99-2e82-461b-a687-645b0272c158" />




<p align="center">
  <strong><a href="#english">🇬🇧 English</a></strong> &nbsp;|&nbsp; <strong><a href="#espanol">🇪🇸 Español</a></strong>
</p>

---

<a id="english"></a>

## 🇬🇧 English

> [!IMPORTANT]
> **Platform:** **Linux (`x86_64`) ONLY.** Windows and macOS are **not** currently supported.
>
> **Legal & Copyright Notice:** This repository contains **zero** copyrighted game files, binaries, assets, models, textures, audio, or recompiled code belonging to **Neversoft** or **Activision**. You must supply your own legal copy of the Xbox 360 game to extract data and recompile locally on your machine.

A native Linux (`x86_64`) static recompilation port of **Tony Hawk's American Wasteland (Xbox 360)** powered by **[ReXGlue](https://github.com/rexglue/rexglue-sdk)** and a custom **Native Vulkan 3D Renderer**, featuring up to **4K / 120+ FPS**, modern post-processing, ultrawide support, and a built-in web-based **Mod Studio**.

### Screenshots & Mod Showcase


| 4K / 120 FPS Native Vulkan Gameplay | In-Game `F1` Settings Menu |
| :---: | :---: |
| ![4K Native Vulkan Gameplay](docs/images/gameplay_4k.png) | ![F1 Settings Menu](docs/images/f1_menu.png) |

| Visual Preset Showcase (Post-Processing & God Rays) | Visual Preset Showcase  |
| :---: | :---: |
| ![Visual Preset 1](docs/images/preset_1.png) | ![Visual Preset 2](docs/images/preset_2.png) |

| Modded Characters (High-Poly `.glb` + PBR) | Custom Skateboard Decks |
| :---: | :---: |
| ![Modded Character Showcase](docs/images/modded_character.png) | ![Custom Skateboard Deck Showcase](docs/images/modded_deck.png) |

| THAW Mod Studio Web UI |
| :---: |
| ![THAW Mod Studio](docs/images/mod_studio.png) |

### Requirements

#### 1. Legal Game Copy (Xbox 360)

You must own and provide your own Xbox 360 disc dump (`.iso`):

| Field | Required Value |
| :--- | :--- |
| **Game Title** | `Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It)` |
| **Platform** | Xbox 360 (Redump XGD2 `.iso` or stripped XISO) |
| **Xbox 360 Title ID** | `415607D4` (`0x415607D4`) |
| **`default.xex` SHA-256** | `83f1f335eaf616a1df08f678b5bde6e8044baec9fbbe5d1533fbda6279bbb549` |

> The installer verifies `default.xex` against this exact SHA-256 hash **once**. Once verified, you can safely delete or archive the `.iso` file.

#### 2. Operating System & Hardware

- **OS:** Linux (`x86_64`) & **Steam Deck (SteamOS)** — *Linux only; Windows is not supported.*
- **GPU:** Vulkan 1.2+ capable GPU (AMD, NVIDIA, or Intel) with up-to-date Vulkan drivers.
- **Disk Space:** ~5–6 GB free during initial setup (extracted game data + prebuilt SDK + portable toolchain + recompiled executable).

### Quick Start Guide (Zero-Sudo Portable Install — Recommended)

> [!TIP]
> **No `sudo`, no `steamos-readonly disable`, no system packages required!**
> The portable **AppImage** and **`.tar.zst`** releases bundle Python 3.12 (with Tkinter, Pillow & NumPy for Mod Studio) and automatically download the prebuilt **ReXGlue Native Vulkan SDK** (`glibc 2.35`) and **portable C++23 toolchain** when your OS doesn't have build tools installed. Your compiled `thaw` executable carries its own runtime libraries so it survives SteamOS updates intact.

#### Option A: AppImage (Steam Deck & Linux Desktops — Easiest)

1. Download **`WastelandRecomp-<version>-linux-x86_64.AppImage`** from **[GitHub Releases](https://github.com/yishirou-01/wasteland-recomp/releases/latest)**.
2. Mark it executable (*Properties → Permissions → Is executable*, or `chmod +x WastelandRecomp-*.AppImage`).
3. Double-click it to open the launcher, select your Xbox 360 `.iso` via **Browse ISO...**, and click **Install & Setup THAW** (one-time ~1–2 min local recompilation).
4. **Steam Deck / Steam / Lutris / Heroic:**
   - **Steam Deck:** In Desktop Mode, *Steam → Games → Add a Non-Steam Game → Browse* and pick the AppImage. In **Game Mode**, once installed, it automatically skips the launcher UI and boots straight into THAW!
   - **Steam (Desktop), Lutris, or Heroic:** Pass **`game`** as a launch argument to skip the launcher UI and start the game directly:
     ```bash
     ./WastelandRecomp-<version>-linux-x86_64.AppImage game
     ```
   - Other CLI modes: `launcher` (force launcher window) or `mod-studio` (open THAW Mod Studio directly).

#### Option B: `.tar.zst` Archive with Atomic Installer (`./install.sh`)

1. Download and extract **`WastelandRecomp-<version>-linux-x86_64.tar.zst`** from **[GitHub Releases](https://github.com/yishirou-01/wasteland-recomp/releases/latest)**.
2. Double-click **`install.sh`** (shows a confirmation dialog) or run `./install.sh` from a terminal:
   - Installs atomically into `~/.local/opt/wasteland-recomp/` and creates a **"Wasteland Recomp"** desktop menu entry (which you can also tick in *Steam → Add a Non-Steam Game*).
   - Supports `./install.sh --rollback` (revert to previous version) and `./install.sh --uninstall` (removes the program while keeping your game data, saves, and mods safe).

#### Where Your Files Are Stored (and How to Uninstall Completely)

- **Game data, compiled `thaw`, saves, settings & mods:** `~/.local/share/wasteland-recomp/` *(click **📁 Data Folder** in the launcher to open it directly).*
- **Program, SDK & portable toolchain:** `~/.local/opt/wasteland-recomp/`.
- To completely remove everything from your PC/Steam Deck, delete those two folders and the AppImage.

<details>
<summary><strong>Option C: Install from Git Clone (Developers / Advanced)</strong></summary>

```bash
git clone https://github.com/yishirou-01/wasteland-recomp.git
cd wasteland-recomp
./install_and_play.sh
```

If your system lacks build packages, the launcher will automatically download the portable C++23 toolchain (or you can install native packages for faster builds):
- **Fedora:** `sudo dnf install cmake ninja-build clang gcc-c++ pkgconf-pkg-config python3 python3-tkinter python3-pillow python3-numpy ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel`
- **Ubuntu / Debian:** `sudo apt install cmake ninja-build clang build-essential pkg-config python3 python3-tk python3-pil python3-numpy libavformat-dev libavcodec-dev libswresample-dev libavutil-dev libssl-dev zlib1g-dev libvulkan-dev`
- **Arch Linux / CachyOS:** `sudo pacman -S cmake ninja clang base-devel pkgconf python tk python-pillow python-numpy ffmpeg openssl zlib vulkan-icd-loader`
- **Headless / Terminal Mode:** `./install_and_play.sh --cli`

</details>

### In-Game `F1` Menu, Hotkeys & Gamepad Controls

By default, the game starts with **authentic Xbox 360 vanilla settings** (720p, 60 FPS, MSAA 2x, intro movies enabled) so you experience the faithful baseline first and enable modern upgrades whenever you want.

| Keyboard / Gamepad | Action |
| :---: | :--- |
| **`F1`** or **`Select (Back) + Y`** *(or `LB + RB + Select`)* | Open / close the live **Wasteland Recomp** settings menu (cleanly pauses gameplay & audio) |
| **`D-Pad` / `Left Stick`** *(in menu)* | Navigate presets, checkboxes, sliders & buttons |
| **`A` / `B` / `X`** *(in menu)* | Select (`A`), Close/Back (`B`), Save (`X`) |
| **`LB` / `RB`** & **`Right Stick`** *(in menu)* | Switch tabs (`LB`/`RB`) & smooth-scroll (`Right Stick`) |
| **`F2`** | Toggle the live FPS & frame-time overlay |
| **`F8`** | Cycle internal rendering resolution live (720p → 1440p → 4K) |

#### What You Can Configure in `F1` (All Live, No Restart Required)

- **1-Click Visual Presets:** **Xbox 360 Vanilla**, **California Sunset**, **Urban Night**, **90s Skate Video**, and **Jet Set / Comic**.
- **Internal Resolution Scale:** `1x` (720p Xbox 360), `1.5x` (1080p), `2x` (1440p), or `3x` (**4K / 2160p**).
- **Frame Rate Cap:** `30 FPS`, `60 FPS`, **`120 FPS`**, or **`144 FPS`**.
- **Anti-Aliasing & Filtering:** Hardware **MSAA** (`1x` / `2x` / `4x`) and **Anisotropic Filtering** (up to `16x`).
- **Shadows & Ambient Occlusion:** High-resolution shadow maps (`1x`–`4x` / 4K shadows), **Horizon-Based GTAO**, and **Screen-Space Contact Shadows** (grounds skaters, wheels, boards, and rails).
- **Modern Post-Processing (Vulkan Compute):**
  - **ACES Filmic Tonemapping** + **Color Grading** (Exposure, Contrast, Saturation, Color Temperature, Vignette)
  - **Cinematic Compute Bloom** (soft-knee LDR extraction + 2-pass wide Gaussian halo)
  - **Atmospheric Distance Haze** (*LA Golden Hour*, *Coastal Mist*, *Sunset Dusk*)
  - **Volumetric Sun Shafts (God Rays)** (half-res compute pass with bilinear composite for high 4K FPS) & **Cinematic Bokeh Depth of Field (DoF)**
  - **Cel-Shading / Comic-Book Mode** (depth/normal ink outlines + stepped shading)
  - **Animated Film Grain** & **Radial Chromatic Aberration**
- **Camera & Display:** **FOV** slider, **Ultrawide Hor+** aspect ratios (`16:9`, `16:10`, `21:9`, `32:9`), **Object & NPC Draw Distance** (`1x`–`10x` live), and Fullscreen toggle.
- **Quality of Life:** Skip Intro Movies toggle, live **`EN | ES`** menu language switch, Keyboard/Mouse & Gamepad keybind editor, and a full **Reset to Xbox 360 Defaults** button.

### THAW Mod Studio

**THAW Mod Studio** is a built-in web application with a live 3D preview for customizing the vanilla game with your own content.

#### How to Open

- Click the **Mod Studio** button in the launcher — it starts the local server and **automatically opens `http://127.0.0.1:8765` in your default web browser** (and cleanly shuts down the server when you close the launcher or start the game).
- Or run it standalone from a terminal:
  ```bash
  ./thaw_mod_studio.sh
  ```

#### Features

- **Characters & NPCs:** Replace skaters and NPCs with custom high-poly `.glb` models (full PBR material pipeline + GPU skeletal skinning + live 3D viewer) **or** install **reTHAWed skater packs** and assign them to any playable skater or NPC with 1 click (with 1-click revert to vanilla).
- **Skateboard Decks:** Import/export custom skateboard deck textures.
- **World & Vehicle Textures:** Replace individual textures or bulk-import HD `.zip` texture packs.
- **HUD & UI Sprites:** Customize HUD icons and UI graphics.
- **Custom Soundtrack:** Add up to **449 custom songs** (512 total tracks alongside the 63 original songs; supports MP3, WAV, OGG, FLAC via FFmpeg).
- **Bilingual UI (`EN | ES`):** Instant English / Spanish toggle in the top bar.

> [!NOTE]
> **Note on Loading Time:** Because THAW contains a very large number of characters, 3D models, and textures, **loading previews in Mod Studio (especially the first time you open each tab) may take a little while** while assets are extracted and indexed. Once cached, subsequent loads are much faster.

### Credits & Attribution

- **[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk):** This port is built on top of **ReXGlue**, the Xbox 360 static recompilation toolkit and runtime. Huge thanks to the ReXGlue developers and contributors for making static Xbox 360 recompilation possible.
- **Open-Source Libraries:** Powered by **Vulkan**, **SDL3**, **Dear ImGui**, **FFmpeg**, **OpenSSL**, **zlib**, and **Three.js** (Mod Studio 3D preview).

### License

The recompilation patches, native Vulkan renderer, launcher, and **THAW Mod Studio** source code in this repository are licensed under the **MIT License** (see [LICENSE](LICENSE) for details). Third-party libraries and the bundled/patched **ReXGlue SDK** (BSD-3-Clause) remain subject to their respective licenses — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the complete list.

### Disclaimer

*Tony Hawk's American Wasteland* is a trademark and copyright of **Activision Publishing, Inc.** and **Neversoft Entertainment**. This project is an independent, non-commercial fan preservation and recompilation effort and is not affiliated with or endorsed by Activision, Neversoft, Microsoft, or Tony Hawk.

---

<a id="espanol"></a>

## 🇪🇸 Español

<p align="right"><a href="#english">↑ English</a></p>

> [!IMPORTANT]
> **Plataforma:** **Disponible SOLO para Linux (`x86_64`).** Windows y macOS **no** están soportados actualmente.
>
> **Aviso Legal y de Copyright:** Este repositorio contiene **cero** archivos del juego, binarios, modelos, texturas, música ni código recompilado perteneciente a **Neversoft** o **Activision**. Debés aportar tu propia copia legal del juego de Xbox 360 para extraer los datos y recompilarlo localmente en tu PC.

Port nativo para Linux (`x86_64`) mediante recompilación estática de **Tony Hawk's American Wasteland (Xbox 360)**, impulsado por **[ReXGlue](https://github.com/rexglue/rexglue-sdk)** y un **Renderizador Nativo Vulkan 3D** propio, con soporte hasta **4K / 120+ FPS**, post-procesado moderno, pantallas ultrawide y un **Mod Studio** web integrado.

### Capturas y Galería de Mods


| Gameplay 4K / 120 FPS Nativo Vulkan | Menú de Ajustes `F1` en el Juego |
| :---: | :---: |
| ![Gameplay 4K Nativo Vulkan](docs/images/gameplay_4k.png) | ![Menú de Ajustes F1](docs/images/f1_menu.png) |

| Gameplay con Perfil Visual Activado (Post-Procesado y God Rays) | Gameplay con Perfil Visual Activado  |
| :---: | :---: |
| ![Perfil Visual 1](docs/images/preset_1.png) | ![Perfil Visual 2](docs/images/preset_2.png) |

| Personajes Modeados (High-Poly `.glb` + PBR) | Tablas Personalizadas |
| :---: | :---: |
| ![Personajes Modeados](docs/images/modded_character.png) | ![Tablas Personalizadas](docs/images/modded_deck.png) |

| Interfaz Web de THAW Mod Studio |
| :---: |
| ![THAW Mod Studio](docs/images/mod_studio.png) |

### Requerimientos

#### 1. Copia Legal del Juego (Xbox 360)

Debés contar con tu propia copia volcada del disco de Xbox 360 (`.iso`):

| Campo | Valor Requerido |
| :--- | :--- |
| **Título del Juego** | `Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It)` |
| **Plataforma** | Xbox 360 (ISO Redump XGD2 o XISO recortada) |
| **Title ID de Xbox 360** | `415607D4` (`0x415607D4`) |
| **SHA-256 de `default.xex`** | `83f1f335eaf616a1df08f678b5bde6e8044baec9fbbe5d1533fbda6279bbb549` |

> El instalador verifica `default.xex` contra este hash SHA-256 **una sola vez**. Una vez verificado, podés borrar o archivar el archivo `.iso` sin problema.

#### 2. Sistema Operativo y Hardware

- **Sistema Operativo:** Linux (`x86_64`) y **Steam Deck (SteamOS)** — *solo Linux; no funciona en Windows.*
- **GPU:** Tarjeta gráfica compatible con Vulkan 1.2+ (AMD, NVIDIA o Intel) con drivers Vulkan actualizados.
- **Espacio en Disco:** ~5–6 GB libres durante la instalación inicial (datos extraídos + SDK precompilado + toolchain portable + ejecutable recompilado).

### Guía de Inicio Rápido (Instalación Portable Sin `sudo` — Recomendado)

> [!TIP]
> **¡Sin `sudo`, sin `steamos-readonly disable` y sin instalar paquetes del sistema!**
> Las versiones portables **AppImage** y **`.tar.zst`** incluyen Python 3.12 (con Tkinter, Pillow y NumPy para Mod Studio) y descargan automáticamente el **SDK ReXGlue Nativo Vulkan** (`glibc 2.35`) y el **toolchain C++23 portable** cuando tu sistema no tiene compilador. Tu ejecutable `thaw` lleva sus propias librerías de ejecución, por lo que sobrevive a las actualizaciones de SteamOS.

#### Opción A: AppImage (Steam Deck y PC Linux — La más fácil)

1. Descargá **`WastelandRecomp-<version>-linux-x86_64.AppImage`** desde **[GitHub Releases](https://github.com/yishirou-01/wasteland-recomp/releases/latest)**.
2. Marcalo como ejecutable (*Propiedades → Permisos → Es ejecutable*, o `chmod +x WastelandRecomp-*.AppImage`).
3. Hacé doble clic para abrir el lanzador, seleccioná tu `.iso` de Xbox 360 con **Buscar ISO...** y tocá **Instalar y Configurar THAW** (recompilación local única de ~1–2 min).
4. **Steam Deck / Steam / Lutris / Heroic:**
   - **Steam Deck:** en Modo Escritorio, *Steam → Juegos → Añadir un producto que no es de Steam → Buscar* y elegí el AppImage. En **Modo Juego (Game Mode)**, una vez instalado, salta automáticamente el lanzador y entra directo a THAW.
   - **Steam (PC), Lutris o Heroic:** pasá **`game`** como argumento de lanzamiento para entrar directo al juego sin mostrar el lanzador:
     ```bash
     ./WastelandRecomp-<version>-linux-x86_64.AppImage game
     ```
   - Otros modos por consola: `launcher` (forzar ventana del lanzador) o `mod-studio` (abrir THAW Mod Studio directo).

#### Opción B: Archivo `.tar.zst` con Instalador Atómico (`./install.sh`)

1. Descargá y extraé **`WastelandRecomp-<version>-linux-x86_64.tar.zst`** desde **[GitHub Releases](https://github.com/yishirou-01/wasteland-recomp/releases/latest)**.
2. Hacé doble clic en **`install.sh`** (muestra un cuadro de confirmación) o ejecutá `./install.sh` en terminal:
   - Instala atómicamente en `~/.local/opt/wasteland-recomp/` y crea el acceso directo **"Wasteland Recomp"** en tu menú de aplicaciones (que también podés tildar en *Steam → Añadir juego que no es de Steam*).
   - Soporta `./install.sh --rollback` (volver a la versión anterior) y `./install.sh --uninstall` (desinstala el programa conservando tus datos del juego, partidas y mods).

#### Dónde se Guardan tus Archivos (y Cómo Desinstalar por Completo)

- **Datos del juego, `thaw` compilado, partidas, ajustes y mods:** `~/.local/share/wasteland-recomp/` *(tocá **📁 Carpeta de Datos** en el lanzador para abrirla directo).*
- **Programa, SDK y toolchain portable:** `~/.local/opt/wasteland-recomp/`.
- Para borrar todo por completo de tu PC o Steam Deck, eliminá esas dos carpetas y el AppImage.

<details>
<summary><strong>Opción C: Instalación desde Git Clone (Desarrolladores / Avanzado)</strong></summary>

```bash
git clone https://github.com/yishirou-01/wasteland-recomp.git
cd wasteland-recomp
./install_and_play.sh
```

Si tu sistema no tiene herramientas de compilación, el lanzador descargará automáticamente el toolchain C++23 portable (o podés instalar los paquetes nativos):
- **Fedora:** `sudo dnf install cmake ninja-build clang gcc-c++ pkgconf-pkg-config python3 python3-tkinter python3-pillow python3-numpy ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel`
- **Ubuntu / Debian:** `sudo apt install cmake ninja-build clang build-essential pkg-config python3 python3-tk python3-pil python3-numpy libavformat-dev libavcodec-dev libswresample-dev libavutil-dev libssl-dev zlib1g-dev libvulkan-dev`
- **Arch Linux / CachyOS:** `sudo pacman -S cmake ninja clang base-devel pkgconf python tk python-pillow python-numpy ffmpeg openssl zlib vulkan-icd-loader`
- **Modo Terminal:** `./install_and_play.sh --cli`

</details>

### Menú `F1` en el Juego, Atajos y Controles con Mando

Por defecto, el juego arranca con **ajustes fieles a la versión original de Xbox 360** (720p, 60 FPS, MSAA 2x, videos de intro activados) para que pruebes la experiencia vanilla y actives las mejoras modernas a tu gusto.

| Teclado / Mando | Acción |
| :---: | :--- |
| **`F1`** o **`Select (Back) + Y`** *(o `LB + RB + Select`)* | Abrir / cerrar el menú en vivo de **Wasteland Recomp** (pausa limpiamente partida y audio) |
| **`D-Pad` / `Stick Izquierdo`** *(en el menú)* | Navegar perfiles, casillas, deslizadores y botones |
| **`A` / `B` / `X`** *(en el menú)* | Elegir (`A`), Cerrar/Volver (`B`), Guardar (`X`) |
| **`LB` / `RB`** y **`Stick Derecho`** *(en el menú)* | Cambiar de pestaña (`LB`/`RB`) y hacer scroll suave (`Stick Derecho`) |
| **`F2`** | Mostrar / ocultar el contador de FPS y frame-time en tiempo real |
| **`F8`** | Cambiar la resolución interna en vivo (720p → 1440p → 4K) |

#### Opciones disponibles en `F1` (todas en vivo, sin reiniciar)

- **Perfiles Visuales de 1 Clic:** **Xbox 360 Original**, **Atardecer California**, **Noche Urbana**, **Video Skate 90s** y **Jet Set / Cómic**.
- **Escala de Resolución Interna:** `1x` (720p Xbox 360), `1.5x` (1080p), `2x` (1440p) o `3x` (**4K / 2160p**).
- **Límite de FPS:** `30 FPS`, `60 FPS`, **`120 FPS`** o **`144 FPS`**.
- **Antialiasing y Filtrado:** **MSAA** por hardware (`1x` / `2x` / `4x`) y **Filtrado Anisotrópico** (hasta `16x`).
- **Sombras y Oclusión Ambiental:** mapas de sombras en alta resolución (`1x`–`4x` / sombras 4K), **GTAO por horizonte** y **Sombras de Contacto** (ancla skaters, ruedas, tablas y barandas al suelo).
- **Post-Procesado Moderno (Vulkan Compute):**
  - **Tonemapping ACES Filmic** + **Color Grading** (Exposición, Contraste, Saturación, Temperatura de Color y Viñeta)
  - **Bloom Cinematográfico** (extracción soft-knee + doble pase Gaussiano amplio)
  - **Niebla Atmosférica de Distancia** (*Atardecer LA*, *Brisa Costera*, *Crepúsculo*)
  - **Rayos de Sol Volumétricos (God Rays)** (pase compute a media resolución con composición bilineal para alto rendimiento en 4K) y **Profundidad de Campo Bokeh (DoF)**
  - **Modo Cel-Shading / Cómic** (contornos de tinta por profundidad/normales + bandas tonales)
  - **Film Grain Animado** y **Aberración Cromática Radial**
- **Cámara y Pantalla:** deslizador de **FOV**, relación de aspecto **Ultrawide Hor+** (`16:9`, `16:10`, `21:9`, `32:9`), **Distancia de Visión de NPCs y Objetos** (`1x`–`10x` en vivo) y pantalla completa.
- **Calidad de Vida:** saltar videos de intro, cambio de idioma del menú **`EN | ES`** en vivo, editor de controles (Teclado/Mouse y Gamepad) y botón **Restablecer valores de Xbox 360**.

### THAW Mod Studio

**THAW Mod Studio** es una aplicación web integrada con vista previa 3D en vivo para personalizar el juego vanilla con tu propio contenido.

#### Cómo abrirlo

- Hacé clic en el botón **Mod Studio** del lanzador: inicia el servidor local y **abre automáticamente `http://127.0.0.1:8765` en el navegador por defecto de tu PC** (y apaga el servidor limpiamente al cerrar el lanzador o iniciar el juego).
- También podés abrirlo manualmente desde la terminal:
  ```bash
  ./thaw_mod_studio.sh
  ```

#### Características

- **Personajes y NPCs:** reemplazá skaters y NPCs por modelos `.glb` de alto poligonaje (materiales PBR + skinning esquelético por GPU + visor 3D en vivo) **o** instalá **skaters de reTHAWed** y asignalos a cualquier skater jugable o NPC con 1 clic (con opción de revertir a vanilla).
- **Tablas de Skate:** importá y exportá texturas personalizadas para tablas.
- **Texturas de Mundo y Vehículos:** reemplazá texturas individuales o importá packs HD en `.zip`.
- **HUD e Interfaz:** personalizá íconos y gráficos de UI.
- **Música Personalizada:** agregá hasta **449 canciones propias** (512 pistas en total sumando las 63 originales; soporta MP3, WAV, OGG y FLAC vía FFmpeg).
- **Interfaz Bilingüe (`EN | ES`):** cambio instantáneo entre inglés y español en la barra superior.

> [!NOTE]
> **Nota sobre el tiempo de carga:** debido a que THAW contiene una gran cantidad de personajes, modelos 3D y texturas, **la carga de vistas previas en Mod Studio (especialmente la primera vez que abrís cada pestaña) puede demorar un poco** mientras se extraen e indexan los recursos. Una vez en caché, las cargas siguientes son mucho más rápidas.

### Créditos y Atribución

- **[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk):** este port está construido sobre **ReXGlue**, el toolkit y runtime de recompilación estática de Xbox 360. Agradecimiento especial a los desarrolladores y colaboradores de ReXGlue por hacerlo posible.
- **Librerías Open-Source:** impulsado por **Vulkan**, **SDL3**, **Dear ImGui**, **FFmpeg**, **OpenSSL**, **zlib** y **Three.js** (visor 3D de Mod Studio).

### Licencia

Los parches de recompilación, el renderizador nativo Vulkan, el lanzador y el código fuente de **THAW Mod Studio** en este repositorio se distribuyen bajo la **Licencia MIT** (ver [LICENSE](LICENSE) para más detalles). Las librerías de terceros y el **ReXGlue SDK** incluido/parcheado (BSD-3-Clause) mantienen sus respectivas licencias originales — consultá [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) para ver el detalle completo.

### Descargo de Responsabilidad

*Tony Hawk's American Wasteland* es marca registrada y propiedad de **Activision Publishing, Inc.** y **Neversoft Entertainment**. Este proyecto es una iniciativa independiente, sin fines de lucro, de preservación y recompilación creada por fans, y no está afiliada ni respaldada por Activision, Neversoft, Microsoft ni Tony Hawk.
