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

| Visual Preset Showcase (Post-Processing & God Rays) | Visual Preset Showcase (Night / Color Grading) |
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

- **OS:** Linux (`x86_64`) — *Linux only; Windows is not supported.*
- **GPU:** Vulkan 1.2+ capable GPU (AMD, NVIDIA, or Intel) with up-to-date Vulkan drivers.
- **Disk Space:** ~5 GB free during initial setup with the prebuilt SDK (~8 GB if building the SDK from source).

#### 3. Linux Dependencies

> **Why are `cmake`, `ninja`, `clang`, and `-devel`/`-dev` packages still needed with the prebuilt SDK?**
> The launcher automatically downloads the **prebuilt ReXGlue SDK**, so you do **not** need to compile the SDK yourself. However, because this repository cannot distribute copyrighted game code, your local `thaw` executable is still statically recompiled and built on your machine from your legal `default.xex`. *(Arch Linux bundles headers in regular packages. The launcher also auto-detects your distro and shows the exact install command if anything is missing.)*

##### Standard Install (Prebuilt SDK — Recommended)

- **Fedora:**
  ```bash
  sudo dnf install cmake ninja-build clang gcc-c++ pkgconf-pkg-config \
    python3 python3-tkinter python3-pillow python3-numpy \
    ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel
  ```
  *(If you use RPM Fusion, replace `ffmpeg-free-devel` with `ffmpeg-devel`.)*
- **Ubuntu / Debian:**
  ```bash
  sudo apt install cmake ninja-build clang build-essential pkg-config \
    python3 python3-tk python3-pil python3-numpy \
    libavformat-dev libavcodec-dev libswresample-dev libavutil-dev \
    libssl-dev zlib1g-dev libvulkan-dev
  ```
- **Arch Linux / CachyOS:**
  ```bash
  sudo pacman -S cmake ninja clang base-devel pkgconf \
    python tk python-pillow python-numpy \
    ffmpeg openssl zlib vulkan-icd-loader
  ```

<details>
<summary><strong>Optional: Extra dependencies only if building the ReXGlue SDK from source</strong></summary>

If you check **"Build SDK from source"** in the launcher (or if you are offline), you also need `git` and the X11 / Wayland / Audio development headers:

- **Fedora:**
  ```bash
  sudo dnf install git libX11-devel libxcb-devel wayland-devel wayland-protocols-devel \
    libxkbcommon-devel pipewire-devel dbus-devel systemd-devel gtk3-devel
  ```
- **Ubuntu / Debian:**
  ```bash
  sudo apt install git libx11-dev libx11-xcb-dev libxcb1-dev libxss-dev \
    libwayland-dev wayland-protocols libxkbcommon-dev libpipewire-0.3-dev \
    libdbus-1-dev libudev-dev libgtk-3-dev
  ```
- **Arch Linux / CachyOS:**
  ```bash
  sudo pacman -S git libx11 libxcb wayland wayland-protocols libxkbcommon pipewire dbus gtk3
  ```

</details>

### Quick Start Guide

#### 1. Clone the repository

```bash
git clone https://github.com/yishirou-01/wasteland-recomp.git
cd wasteland-recomp
```

#### 2. Drop your ISO & Run the Graphical Setup

Place your Xbox 360 `.iso` inside the repository folder (or select it from anywhere using **Browse ISO...**), then double-click **`install_and_play.sh`** (or run it from a terminal):

```bash
./install_and_play.sh
```

The graphical launcher (**EN / ES**, with built-in distro dependency detection & GitHub Releases update checker) will guide you through the one-time automatic setup:

1. **Extract & Verify Game Data:** Extracts your Xbox 360 `.iso` into `extracted_iso/` (built-in pure-Python XDVDFS extractor — no external ISO tools required) and verifies `default.xex` via SHA-256.
2. **Download Prebuilt ReXGlue SDK:** Automatically downloads the patched Native Vulkan ReXGlue SDK from **GitHub Releases** and verifies its **SHA-256** checksum (~10 seconds). If offline or unavailable, it automatically falls back to cloning and building the SDK from source.
3. **Recompile & Build THAW:** Statically recompiles your `default.xex`, applies all 38 THAW runtime/save/audio/draw-distance patches, and compiles the native `thaw` executable.

#### 3. Play!

Once setup finishes, click **Play THAW** in the launcher (or run `./play_thaw_rexglue.sh` directly). Every future launch starts immediately.

> **Headless / Terminal Mode:** If you prefer the command line over the GUI launcher, run `./install_and_play.sh --cli`.

### In-Game `F1` Menu & Hotkeys

By default, the game starts with **authentic Xbox 360 vanilla settings** (720p, 60 FPS, MSAA 2x, intro movies enabled) so you experience the faithful baseline first and enable modern upgrades whenever you want.

| Hotkey | Action |
| :---: | :--- |
| **`F1`** | Open / close the live **Wasteland Recomp** settings menu (cleanly pauses gameplay & audio) |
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

| Gameplay con Perfil Visual Activado (Post-Procesado y God Rays) | Gameplay con Perfil Visual Activado (Noche / Color Grading) |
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

- **Sistema Operativo:** Linux (`x86_64`) — *solo Linux; no funciona en Windows.*
- **GPU:** Tarjeta gráfica compatible con Vulkan 1.2+ (AMD, NVIDIA o Intel) con drivers Vulkan actualizados.
- **Espacio en Disco:** ~5 GB libres durante la instalación inicial con el SDK precompilado (~8 GB si compilás el SDK desde el código fuente).

#### 3. Dependencias de Linux

> **¿Por qué se siguen necesitando `cmake`, `ninja`, `clang` y paquetes `-devel`/`-dev` aunque se descargue el SDK precompilado?**
> El lanzador descarga automáticamente el **SDK de ReXGlue precompilado**, así que **no** necesitás compilar el SDK. Sin embargo, como este repositorio no puede distribuir código del juego con copyright, tu ejecutable local `thaw` se sigue recompilando y compilando en tu PC a partir de tu `default.xex` legal. *(En Arch Linux los headers ya vienen incluidos. Además, el lanzador detecta tu distro automáticamente y te muestra el comando exacto si falta algún paquete).*

##### Instalación Estándar (SDK Precompilado — Recomendado)

- **Fedora:**
  ```bash
  sudo dnf install cmake ninja-build clang gcc-c++ pkgconf-pkg-config \
    python3 python3-tkinter python3-pillow python3-numpy \
    ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel
  ```
  *(Si usás RPM Fusion, reemplazá `ffmpeg-free-devel` por `ffmpeg-devel`.)*
- **Ubuntu / Debian:**
  ```bash
  sudo apt install cmake ninja-build clang build-essential pkg-config \
    python3 python3-tk python3-pil python3-numpy \
    libavformat-dev libavcodec-dev libswresample-dev libavutil-dev \
    libssl-dev zlib1g-dev libvulkan-dev
  ```
- **Arch Linux / CachyOS:**
  ```bash
  sudo pacman -S cmake ninja clang base-devel pkgconf \
    python tk python-pillow python-numpy \
    ffmpeg openssl zlib vulkan-icd-loader
  ```

<details>
<summary><strong>Opcional: Dependencias extra solo si compilás el SDK de ReXGlue desde el código fuente</strong></summary>

Si marcás **"Compilar SDK desde el código fuente"** en el lanzador (o si instalás sin conexión a internet), también necesitás `git` y los headers de desarrollo de X11 / Wayland / Audio:

- **Fedora:**
  ```bash
  sudo dnf install git libX11-devel libxcb-devel wayland-devel wayland-protocols-devel \
    libxkbcommon-devel pipewire-devel dbus-devel systemd-devel gtk3-devel
  ```
- **Ubuntu / Debian:**
  ```bash
  sudo apt install git libx11-dev libx11-xcb-dev libxcb1-dev libxss-dev \
    libwayland-dev wayland-protocols libxkbcommon-dev libpipewire-0.3-dev \
    libdbus-1-dev libudev-dev libgtk-3-dev
  ```
- **Arch Linux / CachyOS:**
  ```bash
  sudo pacman -S git libx11 libxcb wayland wayland-protocols libxkbcommon pipewire dbus gtk3
  ```

</details>

### Guía de Inicio Rápido (Quick Start)

#### 1. Clonar el repositorio

```bash
git clone https://github.com/yishirou-01/wasteland-recomp.git
cd wasteland-recomp
```

#### 2. Colocar tu ISO y ejecutar el instalador gráfico

Copiá tu `.iso` de Xbox 360 dentro de la carpeta del repositorio (o seleccionala desde cualquier carpeta con **Buscar ISO...**) y hacé doble clic en **`install_and_play.sh`** (o ejecutalo en terminal):

```bash
./install_and_play.sh
```

El lanzador gráfico (**EN / ES**, con detección automática de dependencias por distro y aviso de actualizaciones desde GitHub Releases) realiza toda la configuración inicial de forma automática:

1. **Extraer y Verificar Datos del Juego:** extrae tu `.iso` de Xbox 360 en `extracted_iso/` (extractor XDVDFS integrado en Python puro, sin herramientas externas) y verifica `default.xex` por SHA-256.
2. **Descargar SDK ReXGlue Precompilado:** descarga automáticamente el SDK ReXGlue Nativo Vulkan ya parcheado desde **GitHub Releases** y verifica su checksum **SHA-256** (~10 segundos). Si no hay conexión o no está disponible, hace fallback automático y compila el SDK desde el código fuente.
3. **Recompilar y Compilar THAW:** recompila estáticamente tu `default.xex`, aplica los 38 parches de runtime/guardado/audio/distancia de visión de THAW y genera el ejecutable nativo `thaw`.

#### 3. ¡A jugar!

Al finalizar, hacé clic en **Jugar THAW** en el lanzador (o ejecutá `./play_thaw_rexglue.sh`). Todas las veces siguientes el juego inicia al instante.

> **Modo Terminal:** si preferís consola en lugar de la interfaz gráfica, ejecutá `./install_and_play.sh --cli`.

### Menú `F1` en el Juego y Atajos

Por defecto, el juego arranca con **ajustes fieles a la versión original de Xbox 360** (720p, 60 FPS, MSAA 2x, videos de intro activados) para que pruebes la experiencia vanilla y actives las mejoras modernas a tu gusto.

| Tecla | Acción |
| :---: | :--- |
| **`F1`** | Abrir / cerrar el menú en vivo de **Wasteland Recomp** (pausa limpiamente partida y audio) |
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
