# THAW Xbox 360 Custom 3D Model Pipeline (`tools/`)

Compilador **100% Python + C LZSS** para reemplazar modelos 3D en *Tony Hawk's American Wasteland* (Xbox 360 / ReXGlue native Vulkan port) directamente desde archivos `.glb` (glTF 2.0), sin Blender ni herramientas externas.

**Estado actual en `extracted_iso/`:** **`applied` (22 archivos parcheados + 22 backups `.orig` verificados 100% vanilla contra [`tools/targets.json`](targets.json))**.

---

## 1. Uso rápido (Plug & Play)

### Método Plug & Play (Automático)
- Coloca cualquier modelo `.glb` en `mods/mindy/`.
- Al iniciar el juego (`./play_thaw_rexglue.sh`), se detecta, compila y aplica automáticamente.
- Si borras el archivo de `mods/mindy/`, al iniciar se restaura automáticamente el modelo original 100% vanilla.

### Script de Control (`./swap_mindy.sh`)
```bash
# Aplicar modelo custom (Mixamo / PSX / Blender):
./swap_mindy.sh modelodelusuario/Animation_Walking_withSkin.glb
./swap_mindy.sh modelodelusuario/female_character_psx.glb

# Ver estado actual:
./swap_mindy.sh --status

# Restaurar al modelo original de Mindy (100% vanilla):
./swap_mindy.sh --restore
```

### Comandos Avanzados de Compilación (`tools/swap_model.py`)
```bash
# 1) Compilar + gates G1–G5 + dry-run (NO modifica extracted_iso/):
python3 tools/swap_model.py modelodelusuario/Animation_Walking_withSkin.glb --dry-run

# 2) Rollout completo en vivo (18 PAKs retail + compress.toc.xen + 3 loose HD = 22 archivos):
python3 tools/swap_model.py modelodelusuario/Animation_Walking_withSkin.glb --apply

# 3) Restore total a 100% vanilla (restaura los 22 backups .orig y verifica SHA-256):
python3 tools/swap_model.py --restore
```

**Compilar la librería C de LZSS (requerida tras un clon limpio; `*.so` está en `.gitignore`):**
```bash
gcc -O3 -Wall -Wextra -shared -fPIC tools/lzss_thaw.c -o tools/liblzss_thaw.so
```

---

## 2. Arquitectura del pipeline

| Archivo | Responsabilidad |
|---|---|
| [`tools/targets.json`](targets.json) | **Censo persistido** (fuente única de verdad): los 18 PAKs retail + 3 loose HD + `compress.toc.xen`, entry `name_key`s, roles (`body_skin`/`body_tex`/`head_skin`/`full_skin`/`full_tex`), hashes SHA-256 vanilla, huellas de contenido, 2 PAKs dev excluidos y 7 loose intactos. |
| [`tools/lzss_thaw.c`](lzss_thaw.c) | Compresor/descompresor Okumura LZSS exacto (`sub_82080600`: `N=4096, F=18, r=4078, fill=0x20`). Compila a `tools/liblzss_thaw.so` (~0.16 s para 15.9 MB). |
| [`tools/thaw_formats.py`](thaw_formats.py) | Parsers y writers Big-Endian byte-idénticos: `qbkey_ns`, `PakArchive`, `CompressToc` (`TOC1`), `SkinXen`, `TexXen`, tiling/untiling Xenos y codec DXT5. |
| [`tools/glb_to_thaw360.py`](glb_to_thaw360.py) | Parseo de `thps7_human.ske` (52 huesos) y `0xEBECFF9F` (cutscene 67.25"), parseo glTF 2.0 `.glb`, mapeo de rig humanoide, retargeting jerárquico FK (`A-pose` m → `T-pose` pulgadas THAW) y LBS. |
| [`tools/build_mindy_phase2.py`](build_mindy_phase2.py) | Compilador dirigido por `targets.json`: emite 6 `.skin.xen` + 2 `.tex.xen` (swap in-place sobre contenedores vanilla), asserts P1–P4, preview offline (`tools/out/preview_mindy.{glb,png}`), staging y self-audit de los 18 PAKs, y `tools/out/manifest.json`. |
| [`tools/run_gates.py`](run_gates.py) | Gates estrictos **G1–G5**: LZSS, PAK/PAB, 5× `.skin.xen` ped, 33× `.tex.xen` (58 mips), IGC + 4 cutscene skins vanilla + los 6 skins emitidos (`m_flags & 0x40`, `sScene+0x9C`, `sMesh+0x7C`, `DEC3N[31:30]==0`, pesos `c0/c1/c2`, índices de hueso). |
| [`tools/inject.py`](inject.py) | Inyector atómico dirigido por `targets.json`: valida SHA-256, crea `.orig` antes de escribir, genera `compress.toc.xen` dinámico, verifica SHA-256 post-escritura con **auto-rollback**, soporta `--restore --dry-run` y `--restore-pak <label>`. |
| [`tools/swap_model.py`](swap_model.py) | Wrapper de 1 comando: lee `targets.json` (con fallback automático `--recensus` por contenido SHA-256) y encadena build → gates → inject/restore. |

---

## 3. Método de censo por huella SHA-256 y hallazgo `0xFAAC430D`

**Nunca confíes solo en búsquedas por nombre de archivo o por un único `name_key` (`qbkey_ns`) al censar un personaje en THAW.**

Durante la auditoría de los **4,519** `.pak.xen` de `extracted_iso/` se descubrió que los 3 PAKs de *mission-success* de Hollywood (`m_zhochinese_success`, `m_zhogaps16_success`, `m_zhogaps4_success`) incrustan copias **byte-idénticas** de `ped_mindy_xen.skin`, `ped_mindy_xen.tex` y `ped_mindy_head_xen.skin`, pero almacenadas bajo `name_key`s alternativos (`0xFAAC430D`, `0xCB89C990`, `0x6B5A76CC`) distintos a los de zona (`0x8B14354A`, `0x5BF1BBCD`, `0xFBC26909`).

- Si se parchean solo los PAKs encontrados por `0x8B14354A`, esas escenas cargan el cuerpo vanilla `0xFAAC430D` junto al dummy de cabeza IGC (`igc_mindy.pak.xen`), dejando un cubo flotante sobre un cuerpo decapitado (regresión categoría B, corregida en Ronda 6).
- **Regla de paridad obligatoria:** en todo PAK, **cuerpo y cabeza se reemplazan juntos o se dejan vanilla juntos**.
- **Procedimiento para futuros swaps o nuevos personajes:**
  1. Extraer los SHA-256 de los skins semilla (loose y/o zona principal).
  2. Ejecutar `python3 tools/swap_model.py --recensus`, que descomprime todos los `.pak.xen` del ISO y compara cada entrada contra **ambos conjuntos de huellas** (skins vanilla de `targets.json` **y** skins compilados del modelo activo en `tools/out/manifest.json`), garantizando que ninguna copia bajo `name_key` distinto quede sin registrar.

---

## 4. Estado aplicado (`applied` — 22 archivos) y tabla de censo A / B / C

| Cat. | Grupo | Target (`extracted_iso/`) | Entradas reemplazadas (`name_key` → rol) | Estado visual |
|---|---|---|---|---|
| **A** | `zone_ped` | `Compressed/Worlds/worldZones/Z_HO/z_hoped.pak.xen` | `0x8B14354A` (`body_skin`), `0x5BF1BBCD` (`body_tex`), `0xFBC26909` (`head_skin`) | **Verificado** (gameplay + diálogo) |
| **A** | `zone_ped` | `Compressed/Worlds/worldZones/Z_BH/z_bhped.pak.xen` | `0x8B14354A` (`body_skin`), `0x5BF1BBCD` (`body_tex`), `0xFBC26909` (`head_skin`) | Pendiente (progreso historia; gates+apply OK) |
| **A** | `zone_ped` | `Compressed/Worlds/worldZones/Z_SM/z_smped.pak.xen` | `0x8B14354A` (`body_skin`), `0x5BF1BBCD` (`body_tex`), `0xFBC26909` (`head_skin`) | Pendiente (progreso historia; gates+apply OK) |
| **A** | `zone_ped` | `Compressed/Worlds/worldZones/z_sr/z_srped.pak.xen` | `0x8B14354A` (`body_skin`), `0x5BF1BBCD` (`body_tex`), `0xFBC26909` (`head_skin`) | Pendiente (progreso historia; gates+apply OK) |
| **A** | `igc` | `Compressed/Pak/IGC/IGC_Mindy/igc_mindy.pak.xen` | `0x261D0127` (`head_skin`, 16-bone `IGC_Mindy_Head.ske`) | **Verificado** (diálogos HO) |
| **A** | `loose_hd` | `data/models/peds/ped_mindy/ped_mindy_xen.skin.xen` | loose HD `body_skin` | Pendiente (Secret Skater; gates+apply OK) |
| **A** | `loose_hd` | `data/models/peds/ped_mindy/ped_mindy_xen.tex.xen` | loose HD `body_tex` | Pendiente (Secret Skater; gates+apply OK) |
| **A** | `loose_hd` | `data/models/peds/ped_mindy/ped_mindy_head_xen.skin.xen` | loose HD `head_skin` | Pendiente (Secret Skater; gates+apply OK) |
| **B** | `mission` | `Compressed/Missions/worldzones/m_zhochinese/.../m_zhochinese_success.pak.xen` | `0xFAAC430D` (`body_skin`), `0xCB89C990` (`body_tex`), `0x6B5A76CC` (`head_skin`) | **Verificado** (fix cubo expuesto) |
| **B** | `mission` | `Compressed/Missions/worldzones/m_zhogaps16/.../m_zhogaps16_success.pak.xen` | `0xFAAC430D` (`body_skin`), `0xCB89C990` (`body_tex`), `0x6B5A76CC` (`head_skin`) | **Verificado** (fix cubo expuesto) |
| **B** | `mission` | `Compressed/Missions/worldzones/m_zhogaps4/.../m_zhogaps4_success.pak.xen` | `0xFAAC430D` (`body_skin`), `0xCB89C990` (`body_tex`), `0x6B5A76CC` (`head_skin`) | **Verificado** (fix cubo expuesto) |
| **C** | `cutscene_ho` | `Compressed/Cutscenes/HO_1C/xen/ho_1c_main/ho_1c_main.pak.xen` | `0xC500ED6A` (`body_skin`), `0x55757C34` (`body_tex`), `0x2C9E45DE` (`head_skin`) | **Verificado** |
| **C** | `cutscene_ho` | `Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen` | `0xC500ED6A` (`body_skin`), `0x55757C34` (`body_tex`), `0x2C9E45DE` (`head_skin`) | **Verificado** |
| **C** | `cutscene_ho` | `Compressed/Cutscenes/HO_3/xen/ho_3_main/ho_3_main.pak.xen` | `0x731AEB87` (`body_skin` Sketch), `0xE130B2AA` (`body_tex`), `0x2C9E45DE` (`head_skin`) | **Verificado** |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/BH_4/xen/bh_4_main/bh_4_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/BH_11/xen/bh_11_main/bh_11_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/SR_5/xen/sr_5_main/sr_5_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/SR_6/xen/sr_6_main/sr_6_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/SR_8/xen/sr_8_main/sr_8_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/SR_13/xen/sr_13_main/sr_13_main.pak.xen` | `0xC500ED6A`, `0x55757C34`, `0x2C9E45DE` | Pendiente (progreso historia; gates+apply OK) |
| **C** | `cutscene_rest` | `Compressed/Cutscenes/VP_7/xen/vp_7_main/vp_7_main.pak.xen` | `0xC23F601D` (`full_skin`), `0x16B427CC` (`full_tex` 128×128 in-place) | Pendiente (progreso historia; gates+apply OK) |
| — | `toc` | `data/compress.toc.xen` | 18/4,483 registros `TOC1` actualizados atómicamente (4,465 intactos) | **Verificado** |

**Intactos 100% vanilla (excluidos intencionalmente):**
- **2 PAKs de desarrollo:** `z_test_nnped.pak.xen`, `z_testlevelped.pak.xen` (niveles de prueba inalcanzables en juego retail).
- **7 archivos loose:** `ped_mindy.{skin,tex}.xen`, `ped_mindy_head.{skin,tex}.xen`, `ped_mindy_full.{skin,tex}.xen` (checksums SD distintos) y `ped_mindy_head_xen.tex.xen` (el dummy de cabeza referencia la textura vanilla `0xDCDECB42` dentro de este contenedor).

---

## 5. Mapa técnico de formatos descubiertos (Xbox 360 Big-Endian)

Todos los invariantes fueron verificados contra los binarios vanilla y el código recompilado en `thaw_rexglue/generated/default/`:

- **`data/compress.toc.xen` (`TOC1`):** `magic="TOC1"`, `count=4483`, `table_off=0x20`, registros `16 B` `(csum, decomp_size, comp_size, flags=0)` por `qbkey_ns(rel_path)`. Debe sincronizarse al modificar cualquier `.pak.xen`.
- **`.pak.xen` / `.pab.xen`:** entradas de 32 B (192 B si `flags & 0x20`), centinela `0xB524565F` (`"last"`), `abs_off = hdr_off + data_off`, payloads alineados a `0x1000` (relleno `0xCD`), tamaño descomprimido múltiplo de `4096 B`.
- **`.skin.xen`:**
  - `sScene+0x9C` (`off_arr1` = `off_mesh + mesh_cnt * 128`), parcheado en carga por `sub_8218C900`.
  - `sMesh+0x0C` (`u32 m_flags = 0x00000042`): el bit **`0x40` (`MESH_FLAG_ACTIVE`)** es obligatorio; si vale `0`, `sub_821BA830`/`sub_821BB4F8`/`sub_821AE2E0` descartan el draw y el mesh queda 100% invisible.
  - `sMesh+0x7C = max(64, face_cnt // 5) << 16`; `decl=(20,24,32,28)`; `flags0=0x00019152` (1-pass `uv_stride=12`).
  - Vértices pesados (`sub_821B09F8`): `>3f pos`, `>2H (w1, w0)`, `>I normal`, `>I tangent`, `2×0xBAADF00D`; `w0` multiplica `b0`, `w1` multiplica `b1`, `1 - w0 - w1` multiplica `b2`; `DEC3N` LSB-first con `[31:30]==0`.
  - Esqueletos usados: `thps7_human.ske` (52 huesos, 71.4" ped/mission), `IGC_Mindy_Head.ske` (16 huesos, `bone[6]`), `0xEBECFF9F` (52 huesos cutscene, escala femenina 67.25"), `0x80D735A3` (39 huesos faciales cutscene, `bone[6] = Bone_Head`).
- **`.tex.xen` + Xenos tiling:** cabecera `0xFACECAA7`, región `0xEF` reservada para `Lst::HashTable` (`table_off = 0x38 + (1 << spare) * 12`). Swap in-place del payload DXT5 (`fmt=20`, `endian=1`, superficies bottom-up → flip vertical y `v_thaw = 1 - v_glb`) preservando el contenedor vanilla completo (`724,992 B` en `0x9C5B309D` 256×256 3-mip; `126,976 B` en `0x09DFD741` 128×128 2-mip para `VP_7`).

---

## 6. Limitaciones conocidas y pendientes visuales

### Limitaciones
1. **Boca estática en diálogos IGC y cutscenes:** los rigs faciales (`IGC_Mindy_Head.ske` 16 huesos y `Cut_Mindy_Head.ske` 39 huesos) usan un cubo dummy de `0.5"` oculto dentro de la cabeza del modelo custom; el movimiento de cabeza/cuerpo y el audio corren intactos, pero sin lip-sync facial propio.
2. **Sombras vanilla en cutscenes:** los archivos `*_shadow.shd` de las 10 cutscenes permanecen vanilla.
3. **Iluminación 1-pass diffuse:** el material clonado es 1-pass difuso (`double_sided=1`), sin normal map ni specular map.
4. **Loose SD y `_full` vanilla:** `--include-loose` restringe escritura a los 3 loose HD (`*_xen`); los 7 archivos loose SD / `_full` / `head_xen.tex` permanecen vanilla.
5. **Rig fuente esperado:** `GLB_TO_THAW_BONE_MAP` en [`tools/glb_to_thaw360.py`](glb_to_thaw360.py) mapea rigs humanoides estándar; modelos con distinta convención de huesos requieren ajustar dicho diccionario.

### Verificación visual pendiente (bloqueada por progreso de historia)
- Zonas **Beverly Hills (`z_bhped`)**, **Santa Monica (`z_smped`)** y **Skid Row (`z_srped`)**.
- Cutscenes **BH (`bh_4`, `bh_11`)**, **SR (`sr_5`, `sr_6`, `sr_8`, `sr_13`)** y **VP (`vp_7`)**.
- **Secret Skater / loose HD** (`data/models/peds/ped_mindy/ped_mindy*_xen.*`).
*(Todos estos targets ya pasaron los gates G1–G5, el self-audit offline de staging y la verificación SHA-256 post-apply.)*

---

## 7. Reglas Permanentes de Modelado y Rigging (Ronda 11)

Establecidas formalmente para blindar el pipeline contra pérdida involuntaria de geometría y distorsiones visuales:

1. **PROHIBIDO el borrado global de islas desconectadas:**
   - En modelos estilizados o generados por IA, las cartas de cabello (*hair cards*), pestañas, cejas y accesorios existen como **islas poligonales intencionales sin soldar** a la piel facial.
   - **Bajo ninguna circunstancia** se debe ejecutar scripts que eliminen islas por conteo de caras (`len(island) < 10` o similar). Solo está permitido eliminar caras con área cero matemáticamente nula o degeneradas.
2. **Comparativas de Silueta (Overlays) estrictamente en WIREFRAME o Semi-Transparente:**
   - Todo overlay de silueta comparativa debe superponer la referencia vanilla como **malla de alambre (wireframe)** o capa translúcida sobre el modelo nuevo texturizado. NUNCA colocar un modelo sólido opaco encima de otro.
3. **Encuadre Completo y T-Pose Canónica Común:**
   - Toda captura comparativa (side-by-side u overlay) debe usar **cámara ortográfica (`ORTHO`)** encuadrada al **bounding box combinado con margen**, asegurando que **AMBOS cuerpos completos (desde los pies en $Z=0$ hasta la coronilla en $Z=1.82\text{ m}$)** queden dentro de cuadro.
   - Ambos modelos deben estar forzados a la **misma T-pose canónica** (brazos en horizontal idéntica $Z \approx 1.483\text{ m}$). Prohibido comparar modelos en poses dispares (ej. T-pose vs A-pose).
4. **Disciplina de Snapshots Previos:**
   - Antes de cualquier operación de edición destructiva sobre la geometría o el rig en Blender, es **obligatorio** guardar un snapshot persistente tanto en glTF (`mindy_v2_r*.glb`) como en archivo de escena nativo (`mindy_v2_r*.blend`).
5. **Protocolo No Destructivo para Cavidad Bucal Futura (Manual):**
   - Cuando se construya la cavidad bucal manual, seleccionar **únicamente el loop de la hendidura labial**, bisectar, extruir el *mouth bag* como elemento cerrado nuevo, y añadir dientes/lengua como mallas nuevas sin alterar la cáscara externa de la cara ni el cabello. Pesar únicamente mentón y labio inferior a `bone_Jaw`.
6. **Proporciones y Escala Uniforme (Cero Remap Multi-Punto) (Ronda 15):**
   - Las proporciones del modelo fuente se respetan; solo escala uniforme; cualquier corrección local requiere aprobación explícita y se hace como edit rígido de segmento óseo, nunca remap multi-punto. Queda estrictamente prohibido aplastar o estirar tramos de geometría mediante deformaciones piecewise que distorsionen hombros, torso o extremidades.
