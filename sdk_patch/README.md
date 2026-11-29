# ReXGlue SDK — caché de `/proc/self/maps` para el camino MMIO  ✅ INSTALADO

## Problema (medido con `perf`)

Cada acceso a registro GPU atrapado por el MMIO handler llama a
`rex::memory::QueryProtect`, y la implementación Linux respondía **reabriendo y
reparseando `/proc/self/maps`** (`std::ifstream` + `sscanf` por línea, ≈1300
mapeos).

Perfil (299 Hz, partida real): **4,72 % de toda la CPU** del proceso y ~13 % del
hilo principal del invitado dentro de
`ksys_read → seq_read → show_map_vma → mangle_path → ParseProcMapsLine`.

## Arreglo

`src/core/memory_posix.cpp`:

* Tabla de mapeos parseada una vez, ordenada y buscada con **búsqueda binaria**.
* Se reconstruye **solo** cuando cambia el *layout* (mmap/munmap).
* Los cambios de **protección** (write-watches, que se arman y desarman para
  páginas de 4 KiB dentro de mapeos grandes, muchas veces por consulta) se
  aplican **dividiendo la entrada** en cabeza/cuerpo/cola: el cuerpo recibe los
  permisos nuevos y las partes no afectadas conservan los suyos. Así la tabla
  sigue describiendo la realidad sin reconstruirse.
* Se conserva el flag `s`/`p` (shared/private) de cada entrada: **no** forma
  parte de `PageAccess`.
* Autocomprobación opcional (`THAW_MAPS_SELFCHECK=1`) que cada 256 consultas
  compara la respuesta cacheada con el fichero real y reporta discrepancias.

## Resultado medido (mismo escenario, `perf record`)

| | antes | después |
|---|---:|---:|
| CPU en parseo de maps | 4,72 % | **0,01 %** |
| CPU del hilo principal del invitado | 22,59 % | **8,01 %** |

Fotogramas presentados por segundo (misma escena):

* **Antes**: tramos largos de **15–16 fps**, con picos de 60 solo en menús.
* **Después**: sostenido **40–60 fps**, con tramos largos a 60.

Validación en pantalla: 5.462 fotogramas presentados, **0** violaciones de
acceso del invitado y **0** discrepancias de caché con la autocomprobación
activa, en ejecuciones de 2 y 3 minutos.

## Aplicar

```bash
git clone https://github.com/rexglue/rexglue-sdk && cd rexglue-sdk
git checkout c94f5eb            # versión contra la que se escribió
git apply /ruta/0001-cache-proc-self-maps.patch
git submodule update --init --recursive

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
      -DREXGLUE_USE_VULKAN=ON -DREXGLUE_BUILD_TESTS=OFF \
      -DREXGLUE_ENABLE_TRACY=OFF \
      -DCMAKE_CXX_FLAGS="-mssse3 -msse4.1" -DCMAKE_C_FLAGS="-mssse3"
ninja -C build rexruntime
cp out/linux-amd64/librexruntimerd.so <proyecto>/rexglue_sdk/linux-amd64/lib/librexruntimerd.so
```

---

# Parche 2 — bucle de espera con `sleep_for(0)` (hilo de audio)  ✅ INSTALADO

`0002-fix-zero-sleep-spin-in-wait.patch`, en `src/core/threading_posix.cpp`.

## Problema

`PosixConditionBase::WaitMultiple` dormía así al final de cada vuelta:

```cpp
auto remaining = duration_cast<milliseconds>(end_time - now);   // ¡trunca!
sleep_for(min(remaining, 1ms));
```

Cuando al timeout de espera le quedaba **menos de 1 ms**, el reparto se truncaba
a `0 ms` y `sleep_for(0)` retorna de inmediato: el bucle se convertía en un
**spin** que rebloqueaba y comprobaba los 9 handles millones de veces por
segundo. Instrumentando el bucle se midieron **19 millones de iteraciones por
segundo** con solo ~5.000 timeouts reales.

Es el camino que usa el **hilo de audio** (`WaitAny` alertable con 9 handles), así
que ese hilo gastaba un núcleo entero en contabilidad de mutex, sin ejecutar
código de audio.

## Arreglo

Se mantiene el resto en **microsegundos** y, si ya no queda tiempo, se devuelve
timeout en vez de dormir 0.

## Resultado medido

| | antes | después |
|---|---:|---:|
| CPU del hilo de audio | 42,77 % | **0,01 %** |
| CPU total del proceso | ~243 % | **~149 %** |

Validación: 5.242 fotogramas presentados, 0 violaciones de invitado, 0 errores de
audio, endpoint de audio activo.

---

## Revertir

La librería original está guardada como `librexruntimerd.so.orig`:

```bash
cp rexglue_sdk/linux-amd64/lib/librexruntimerd.so.orig \
   rexglue_sdk/linux-amd64/lib/librexruntimerd.so
```

---

# Parche 3 — cabeceras de contenido legibles  ✅ aplicado

En `src/system/xam/content_manager.cpp`, `ContentManager::WriteContentHeaderFile`.

La cabecera de cada contenido se escribía así:

```cpp
fwrite(&data, 1, sizeof(XCONTENT_AGGREGATE_DATA), file);   // 328 bytes
if (license_mask != 0) {
  fwrite(&license_mask, 1, sizeof(license_mask), file);   // sólo si != 0
}
```

y se leía exigiendo `sizeof(XCONTENT_AGGREGATE_DATA) + sizeof(license_mask)` = **332**
bytes. Como la licencia casi siempre es 0, el fichero quedaba en 328 bytes y
`ReadContentHeaderFile` **siempre fallaba**: los metadatos del guardado se
reconstruían a partir del nombre del directorio, perdiendo el nombre real, el
nombre visible y el title id.

Arreglo: escribir siempre el *license mask* (332 bytes).

## Otros arreglos de contenido (experimentales, NO instalados)

Probados y revertidos por riesgo sobre los datos del usuario, documentados en el
README principal:

* Permitir abrir una segunda ranura sin cerrar la anterior (el juego abre varias).
* Mantener montado `save:` después de cerrar el contenido.
* Montaje persistente de la raíz de contenido (elimina la carrera entre hilos).

Estos tres hacían que la ranura **se listara como válida con su fecha**; seguir
requiere cambiar el almacenamiento a *un fichero por partida en la raíz*.

---

# Estado del intento de arreglar el guardado (31 oct, tarde)

## Lo que un `perf`/traza sí demostró

* El juego valida cada ranura consultando **atributos por ruta** con
  `NtQueryFullAttributesFile('save:\<ranura>')` — sin abrir el fichero. Esa
  llamada devolvía **`0xC000000F` (no encontrado)** y por eso la fecha salía
  `0/0/0 12:00am` y la ranura se marcaba `DAMAGED`.
* Causa: `save:` se monta sobre **un solo paquete** (y solo mientras hay
  contenido abierto). Al consultar por nombre, cualquier ranura distinta de la
  montada —o todas, si no hay ninguna abierta— no existe.

## Lo que se intentó (`0003-perf-and-content-full.patch`)

1. Montaje **persistente** de la raíz de contenido (una vez, nunca se desmonta).
2. Cada partida como **un fichero** en la raíz (`<raíz>/<ranura>`) en vez de una
   carpeta, con migración automática.
3. Listado por ficheros, miniaturas al lado (`<ranura>.__thumbnail.png`), borrado
   que limpia ambos, creación sin truncar.
4. Cabeceras de contenido legibles (siempre se escribe el *license mask*).

**Resultado**: la migración funcionó (datos y miniaturas conservados) y la raíz
quedó montada, **pero el juego crasheaba** (`read of guest 0x100`) al enumerar
ranuras antiguas y no llegaba a mostrarse. Se revirtió.

Además, el hook de `NtQueryFullAttributesFile` añadido en la app **también
provocaba ese crash**, así que se retiró (queda en el stash de git como
`attr-hook-experiment`).

## Estado actual (funcional)

* Librería: la de las 01:28, guardada como
  `rexglue_sdk/linux-amd64/lib/librexruntimerd.so.working`. Incluye los parches
  de rendimiento (maps y audio), la cabecera legible y la apertura múltiple de
  contenidos.
* Guardados en formato de carpetas, intactos (98 304 B cada uno).
* El juego arranca sin fallos.

## Siguiente paso para retomarlo

Partir del parche `0003`, pero **sin** el cambio de layout: montar la raíz
persistente y, en vez de convertir las carpetas en ficheros, exponer cada
`<raíz>/<ranura>/<ranura>` como el fichero `<raíz>/<ranura>` mediante un entrada
virtual del VFS. Así `save:\<ranura>` resuelve siempre, sin tocar los datos en
disco ni migrar nada.

---

# Ronda del 31 oct (tarde-noche): modelo nuevo desde cero

Probado el parche `0003` con la carpeta de guardados **vacía** (sin carpetas
antiguas), que era lo que provocaba el crash `read of guest 0x100`:

* El juego **arranca y guarda sin problemas** (`arranque=1, fallos=0`), y escribe
  el fichero de 98 304 B. El modelo de "una partida = un fichero" funciona.
* Pero al cargar, la ranura no aparece y se listan `DAMAGED`.

## Hallazgo nuevo: el juego usa DOS nombres distintos

Volcando lo que queda en disco tras guardar:

| Dónde | Nombre |
|---|---|
| Fichero de datos | `prueba-Progress` (98304 B) |
| Cabecera de contenido | `Skater prueba-Progress.header` |

Es decir, **los datos se escriben con un nombre y los metadatos con otro** (el
segundo conserva el prefijo «Skater », el primero no). Al consultar
`save:\Skater prueba-Progress`, ReXGlue no encuentra nada → `0xC000000F` →
`DAMAGED` y fecha `0/0/0`.

## Siguiente paso concreto

Es un problema de **resolución de nombres**, no de datos: hay que averiguar con
qué nombre exacto abre el juego para escribir (posiblemente el «display name»
recortado) y con cuál consulta después, y hacer que `ResolvePackagePath` acepte
ambos (por ejemplo creando un *hardlink* del mismo inodo para las dos variantes).
Es un cambio pequeño y localizado, pero necesita otra ronda de pruebas en
pantalla.

## Estado dejado

* Librería funcional: `librexruntimerd.so.working` (rendimiento + cabecera +
  apertura múltiple, sin el cambio de layout).
* Carpeta de guardados vacía (el usuario confirmó que no había datos importantes).
* Juego verificado: arranca sin fallos, autotest de guardado 23/23.

---

# Parche 4 — guardado plano con raíz persistente y alias de inodo  ⏳ instalado, pendiente de verificación en pantalla

`0004-save-flat-persistent-root.patch`, sobre `c94f5eb` + parches 1 y 2.
Toca `src/system/xam/content_manager.cpp/.h`, `src/filesystem/devices/host_path_device.cpp`,
`host_path_entry.cpp/.h` y `src/filesystem/virtual_file_system.cpp`.

## El diagnóstico completo (por qué salía DAMAGED)

Tres causas encadenadas, todas del SDK:

1. **`save:` se desmontaba**: `ContentPackage` registraba el dispositivo al abrir y
   lo quitaba al cerrar. El juego consulta atributos de las ranuras desde otro
   hilo y fuera de esos momentos → `ResolvePath(save:\…) failed - device not
   found` → `NtQueryFullAttributesFile` = `0xC000000F` → fecha `0/0/0` y
   `DAMAGED`.
2. **Dos nombres por partida**: el juego recibe/escribe el payload como
   `save:\<última palabra>-Progress` (p.ej. `prueba-Progress`) pero **consulta**
   por el nombre de contenido completo (`Skater prueba-Progress`). Con el
   montaje por carpeta, la consulta buscaba `<carpeta>/Skater prueba-Progress`,
   que no existe: los datos están en `<carpeta>/prueba-Progress`.
3. **Árbol VFS rancio + riesgo de truncado**: `HostPathDevice` cachea el árbol
   de ficheros al montarse; con un montaje persistente, los ficheros creados
   fuera del VFS (hardlinks, marcadores) no se ven, los tamaños quedan rancios
   (las escrituras no los refrescan) y `CreateEntryInternal` abre con `"wb"`,
   que **truncaría** un fichero existente no adoptado (el incidente de los
   0 bytes).

## El arreglo

* **Modelo plano** (solo `kSavedGame`; DLC/cache/profile intactos): la partida
  es un fichero en la raíz de contenido
  (`…/B13EBABEBABEBABE/415607D4/00000001/<payload>`), no una carpeta. El nombre
  de contenido es un **hardlink al mismo inodo**, creado al cerrar
  (`XamContentClose`) con rename atómico, y sanado al abrir/probar/listar si
  una sesión murió a medias. Ambos nombres resuelven siempre a los mismos
  bytes con tamaño y fecha reales.
* **Raíz persistente**: el dispositivo de la raíz de contenido se monta una vez
  (al enumerar, probar existencia o abrir) y **nunca se desmonta**; los
  manejeros abiertos bajo él siguen siendo válidos al abrir otra ranura
  (como en hardware, donde cada contenido tiene su dispositivo).
* **VFS a prueba de estado externo**: `HostPathDevice::ResolvePath` refresca
  tamaño/fechas con `stat` en dispositivos escribibles y trata los ficheros
  desaparecidos como ausentes (no como fantasmas); `VirtualFileSystem::OpenFile`
  **adopta** ficheros que existen en disco pero no en el árbol, en vez de
  fallar un `FILE_OPEN` o truncarlos al crear.
* **Listado solo de ficheros**: `ListContent` (saved games) no enumera
  directorios nunca (enumerar carpetas viejas crasheaba el juego, `read of
  guest 0x100`), deduplica por inodo (el alias no cuenta como segunda ranura),
  usa las cabeceras como fuente de verdad y sigue aceptando ficheros sueltos
  sin cabecera (p.ej. una save de internet copiada a mano).
* **Migración perezosa por ranura**: una carpeta antigua se convierte al
  formato plano solo cuando el juego toca ESA ranura por nombre (sondeo,
  apertura o sobrescritura), moviendo el payload a staging primero y sin pisar
  nunca un destino existente. Para migrar fuera del juego:
  `scripts/migrate_thaw_saves_flat.sh` (idempotente, conserva sobrantes en
  `<carpeta>.migrating`).
* **Multi-apertura**: abrir una segunda ranura sin cerrar la anterior ya no da
  `X_ERROR_ALREADY_EXISTS` (reemplaza el paquete abierto, como en hardware).
* **Cabeceras legibles**: el *license mask* se escribe siempre (332 B), sin él
  `ReadContentHeaderFile` fallaba siempre.
* **Nunca se trunca**: las creaciones usan modo append y el borrado solo ocurre
  por intención explícita del juego (`CREATE_ALWAYS`/borrar ranura), que elimina
  todos los nombres del inodo + miniatura + cabecera.

## Verificar

```bash
THAW_CONTENT_DEBUG=1 ./play_thaw_rexglue.sh --log_level=info \
  --log_file=/tmp/t.log --thaw_save_trace=true
```

Líneas que prueban cada pieza (todas `[THAW-CONTENT]`, nivel info):

* `mounted content root '…/00000001' at '\Device\ContentRoot\N\' as 'save:' (persistent)`
* `ListContent root='…' slots=N entries=M`
* `OpenContent root='save' file='…' size=98304`
* `slot '…' committed: '…' aliased to '…' (98304 bytes)` (al cerrar un guardado)
* `healed …` / `migrated legacy folder save …` (autorreparaciones)
* `query 'save:\…' -> ok size=98304` o `-> NOT FOUND (0xC000000F)` (la consulta que
  decide el DAMAGED; ver más abajo)

### Evidencia de ejecución (31 oct, 18:35–18:38)

Dos arranques de 70 s con `THAW_CONTENT_DEBUG=1`:

```
mounted content root '…/00000001' at '\Device\ContentRoot\1\' as 'save:' (persistent)
ListContent … slots=1 entries=1
OpenContent root='save' file='Skater-Progress' size=98304
CreateContent root='save' file='nuevo-Progress' payload='nuevo-Progress'
CloseContent root='save' file='nuevo-Progress' size=98304 -> closed
OpenContent root='save' file='nuevo-Progress' size=98304
```

0 violaciones de acceso del invitado. La partida existente sobrevivió intacta
(mismo md5) a un ciclo completo de crear/cerrar/borrar de otra ranura.

**Aún no se ha visto `query 'save:\…'`**: en esos 70 s el juego no llegó a la
pantalla de carga, y es esa pantalla la que consulta atributos. Es la prueba
que falta (la conduce el usuario).

### Incidente del primer arranque (corregido en la misma ronda)

La primera versión cerraba una ranura sin datos con una «red de seguridad»:
buscaba el fichero recién escrito que no fuera de otra ranura abierta y lo
enlazaba como contenido. Al crear el juego una ranura de sondeo vacía
(`Skater 2-Progress`), esa red enlazó **su nombre al inodo de la partida
existente**; el borrado posterior de la ranura de sondeo eliminó entonces
todos los nombres de ese inodo, incluida `Skater-Progress`. Se restauró desde
`.save_backups/thaw_saves_20261031_181145.tar.gz` (98 304 B, md5 idéntico) y se
corrigió la causa:

1. **Sin adivinación**: si el payload de la ranura no se escribió, la ranura se
   queda vacía; nunca se enlaza a otro fichero.
2. **Borrado acotado al slot**: solo se borran el nombre de contenido, el
   payload derivado de él, la miniatura y la cabecera — nunca «todo nombre que
   comparta inodo». Si el payload tiene cabecera propia (es el nombre canónico
   de otro contenido), no se toca.
3. **Ranuras vacías fuera del listado**: los ficheros de 0 B (sondeos
   `OPEN_ALWAYS` del juego) siguen en disco para que la resolución por nombre
   funcione, pero no se enumeran como partidas usables.

Lección para el resto del proyecto: cualquier heurística que enlace o borre por
inodo debe estar acotada al *slot* por nombre; el inodo compartido es
precisamente el mecanismo del alias.

## Resultado final verificado en pantalla (31 oct, 19:05) ✅

Secuencia del usuario: jugar una misión → guardar con un nombre ("saveingamemap")
→ pantalla LOAD → cargar.

* La ranura aparece con **nombre y fecha reales** (`10/31/2026 9:54pm`).
* **Carga con el progreso.**
* Log de esa sesión: `read '…\saveingamemap-Progress' off=0 len=120 -> 0x0`
  (metadatos al listar) y después
  `read '…\saveingamemap-Progress' off=0 len=98304 -> 0x0` (la carga real).
  **0 violaciones de acceso** del invitado.

### Dos causas más descubiertas en esa prueba (y corregidas)

El juego **no** usa solo el enumerador de contenido: recorre el directorio del
contenido con `NtQueryDirectoryFile` y trata cada entrada como una ranura.

1. **Las miniaturas se listaban como ranuras.** Al guardarse como
   `<nombre>.__thumbnail.png` junto a los datos, el escaneo del título las veía
   como partidas → filas `DAMAGED!`. `XFile::QueryDirectory` ahora **oculta**
   miniaturas, journals y ficheros de staging (solo dentro de raíces de
   contenido).
2. **Las ranuras de sondeo vacías se listaban como dañadas.** El título crea
   nombres libres con `OPEN_ALWAYS` (p.ej. `Skater 2-Progress`, 0 B) y después
   lista lo que encuentra: un fichero de 0 B aparece como partida dañada. El
   listado ahora oculta los ficheros de 0 B de la raíz de contenido (siguen en
   disco para que la resolución por nombre y las escrituras posteriores
   funcionen).

### Nota sobre partidas antiguas

`Skater-Progress`, escrita el 31 oct a las 16:46 con la librería **previa** al
arreglo, sigue saliendo `DAMAGED!`: el título la rechaza sin llegar a leer el
cuerpo (solo abre el contenido; no hay lectura de 98 304 B en el log) y su
cabecera interna de 120 B tiene campos distintos a los de las partidas que
escribe la versión actual. Las partidas escritas ahora se listan y cargan bien.
Hay copia en `.save_backups/aside/`.

## Ronda 47 — multi-ranura resuelto (causa raíz por ingeniería inversa) ✅

La lista de ranuras la construye `sub_822D9EC0` (código recompilado): enumera
contenidos, y **por cada item** abre el contenido con `XamContentCreate
(OPEN_EXISTING)`; si la apertura no “termina bien”, añade una fila sin datos
(`DAMAGED!`). `sub_822D9758`/`sub_822D8F40` esperan el **evento del overlapped**
con tiempo limitado.

Dos fallos del runtime, corregidos:

1. **Finalización diferida con retardo**: `XamContentCreate` con overlapped se
   encolaba con `Sleep(100 ms)` por operación. Al encadenar aperturas, la espera
   del título expiraba y marcaba partidas válidas como dañadas. Ahora la
   operación se ejecuta en el acto y el overlapped se completa ya señalado
   (sigue devolviendo `IO_PENDING`), y el retardo por defecto es 0.
2. **`save:` monta toda la raíz**: tras lo anterior las ranuras salían válidas
   pero duplicadas, porque el título añade una fila por item y otra por cada
   fichero de su propio escaneo del directorio (en hardware `save:` es un solo
   paquete). Los listados de la raíz de contenido exponen ahora **solo el
   paquete abierto**; los slots siguen accesibles por nombre.

**Verificado en pantalla**: 2 partidas → 2 filas con nombre y fecha, sin
`DAMAGED!`, ambas cargan con progreso, y la lista se mantiene al reentrar.

## Ronda 50 — «Create New» (búsqueda de nombre) resuelto ✅

El título busca un nombre libre probando `Skater-Progress`, `Skater 2-Progress`,
… con `XamContentCreate(OPEN_ALWAYS)`. Si el runtime **materializa el fichero**
en cada sondeo, la búsqueda no termina nunca (>20 000 sondeos, watchdog) y
además saltaba un `assert` al crear el paquete sin fichero.

Arreglo: el paquete de una partida guardada se crea de forma **diferida** (sin
fichero). El título abre después `save:\<nombre>`, esa apertura falla y la
búsqueda termina; el fichero se materializa cuando el título escribe los datos.
`CreateContent` construye el `ContentPackage` directamente, sin exigir que el
fichero exista.

Verificado: «Create New» deja escribir el nombre, guarda la partida, la lista
muestra 3 ranuras válidas con fecha y la nueva carga con progreso.

## Compilar

Fuentes en `.sdk_src/rexglue-sdk-src` (clone de `c94f5eb`, fuera de git).
Mismos comandos que los parches 1–3 (`ninja -C build rexruntime`, ~8 min en
esta máquina con caché caliente); copiar
`out/linux-amd64/librexruntimerd.so` a `rexglue_sdk/linux-amd64/lib/`.

## Revertir

```bash
cd rexglue_sdk/linux-amd64/lib
cp librexruntimerd.so.prev librexruntimerd.so   # librería de carpetas (31 oct 16:45)
# o cp librexruntimerd.so.orig librexruntimerd.so   # prístina
```

Las partidas en formato plano siguen siendo legibles por la librería vieja
solo si conservan la carpeta; las migradas (carpeta → fichero) no las ve.
Copia de seguridad previa a la migración: `.save_backups/thaw_saves_20261031_181145.tar.gz`.



---

# Parche 5 — plugin `native` (scaffold)  ✅ INSTALADO

`0005-native-plugin.patch` añade `src/graphics/native/` y refactoriza
`src/graphics/CMakeLists.txt` para compilar el backend Vulkan una sola vez en
una `OBJECT` library y enlazarlo en **dos** plugins:

* `rexgpu-xenos` (el de siempre, red de seguridad).
* `rexgpu-native` (scaffold del renderer nativo).

También hace `protected` el `CreateCommandProcessor()` de
`VulkanGraphicsSystem`, añade el registro de interfaces nativas en `rexruntime`
(`native_interface.h/cpp`), la interfaz `INativeRenderer` y
`VulkanCommandProcessor::PresentClearColor` para el puente D3D → native.

## Qué hace el scaffold

* Carga con `--gpu_plugin=native` y reutiliza el proveedor/presentador Vulkan.
* Usa el command processor Xenos para el ring, las vallas y los `WAIT_REG_MEM`
  (el reloj del juego sigue funcionando).
* `THAW_NATIVE_SUPPRESS_DRAWS=1`: no emite los dibujos del invitado y pide
  repintar el overlay. Es el hito "Clear + overlay".
* **Puente D3D → native**: el hook de `D3DDevice_Clear` del ejecutable llama a
  `INativeRenderer::SetClearColor` a través del registro de interfaces de
  `rexruntime` (los plugins se cargan con `RTLD_LOCAL`, así que `dlsym` no
  sirve). El plugin pinta ese color con `vkCmdClearColorImage`.
* **HUD/menú 2D**: `INativeRenderer::DrawPrimitiveUP` recibe vértices stride
  20/24/28, los convierte a triángulos y los dibuja con el `ImmediateDrawer` de
  la SDK (`native_hud_drawer.*`). `native_texture.*` decodifica texturas Xenos
  tiled (DXT1, DXT5, 8_8_8_8) a RGBA8 y crea `ImmediateTexture`. El menú
  principal se ve con sus opciones y el HUD de selección; el fondo 3D/arte usa
  draws indexados y queda pendiente.
* `THAW_NATIVE_PASSTHROUGH_SWAP=1`: usa también el swap Xenos, para comparar
  que la carga del plugin no altera nada.
* **Todavía no dibuja el menú del juego**: eso requiere el shim D3D9 (el
  siguiente paso es `DrawPrimitiveUP` + texturas).

## Aplicar y compilar

```bash
cd .sdk_src/rexglue-sdk-src
git apply /ruta/0005-native-plugin.patch   # después de 0001/0002/0004
ninja -C build rexruntime rexgpu-native rexgpu-xenos
cp out/linux-amd64/librexruntimerd.so    <proyecto>/rexglue_sdk/linux-amd64/lib/
cp out/linux-amd64/librexgpu-nativerd.so <proyecto>/rexglue_sdk/linux-amd64/lib/
cp out/linux-amd64/librexgpu-xenosrd.so  <proyecto>/rexglue_sdk/linux-amd64/lib/
cp include/rex/graphics/native_renderer.h <proyecto>/rexglue_sdk/linux-amd64/include/rex/graphics/
cp include/rex/system/native_interface.h  <proyecto>/rexglue_sdk/linux-amd64/include/rex/system/
ln -sf <proyecto>/rexglue_sdk/linux-amd64/lib/librexgpu-nativerd.so \
       <proyecto>/thaw_rexglue/build/librexgpu-nativerd.so
```

O, desde el proyecto, `scripts/build_native_plugin.sh`.

## Probar

```bash
# Scaffold nativo: fondo negro + overlay
THAW_NATIVE_SUPPRESS_DRAWS=1 ./play_thaw_rexglue.sh \
    --gpu_plugin=native --thaw_fps_overlay=true

# Seguridad: dibujos y swap Xenos, pero cargando el plugin native
THAW_NATIVE_PASSTHROUGH_SWAP=1 ./play_thaw_rexglue.sh --gpu_plugin=native
```

---

# Parche 6 — corrección de downmix estéreo en driver SDL3  ✅ INSTALADO

`0006-fix-sdl-audio-stereo-downmix.patch` en `src/audio/sdl/sdl_audio_driver.cpp`.

## Problema

En endpoints físicos de 2 canales (estéreo por HDMI o analógico), el juego no producía audio audible en Linux (PipeWire / SDL3).
El controlador de audio creaba un flujo con 6 canales envolventes y luego consultaba `SDL_GetAudioDeviceFormat(sdl_device)`. En SDL3, dicha función invocada sobre el dispositivo lógico del flujo devuelve los canales configurados por el stream (6), en lugar del formato físico del sumidero (2 canales).
Como resultado, la condición `obtained_spec.channels <= 2` nunca se cumplía, omitiendo el plegado estéreo (`sequential_6_BE_to_interleaved_2_LE`).

## Arreglo

1. Se consulta el formato físico del dispositivo predeterminado (`SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK`) **antes** de abrir el flujo de audio con `SDL_OpenAudioDeviceStream`.
2. Si el hardware de reproducción es estéreo (≤ 2 canales), el flujo se inicializa directamente con 2 canales, activando el downmix estéreo ITU-R BS.775 integrado.
3. Si el hardware dispone de 6 canales o más, se mantiene la salida envolvente completa.

---

# Parche 7 — soporte nativo de AMD FidelityFX FSR 1.0 y CAS  ✅ INSTALADO

`0007-enable-fsr1-cas-fidelityfx.patch` en `src/ui/`.

## Características

* Activa las pasadas de postprocesado espacial **AMD FidelityFX Super Resolution 1.0** (`fsr` con etapas EASU + RCAS) y **Contrast Adaptive Sharpening** (`cas`).
* No requiere dependencias externas de runtime: utiliza los módulos de shader SPIR-V precompilados de ReXGlue integrados en el presentador Vulkan.
* Es 100% conmutable por el usuario mediante CLI (`--fsr`, `--no-fsr`, `--cas`, `--present_effect=...`) o variable de entorno (`THAW_FSR=1`).

---

# Parche 8 — purga de entries fantasma en VFS al sobrescribir saves  ✅ INSTALADO

`0008-fix-vfs-ghost-entry-delete.patch` en `src/filesystem/devices/host_path_entry.cpp`.

## Problema

Al sobrescribir una partida guardada existente en la misma sesión, el juego reportaba éxito pero los archivos desaparecían del disco (rollback):

1. `ContentManager::DeleteContent` borraba el archivo de datos en disco directamente mediante `std::filesystem::remove()` sin purgar el hijo cacheado en `HostPathDevice::root_entry_->children_`.
2. Al recrear el archivo mediante `NtCreateFile("save:\\<slot>-Progress")`, `VirtualFileSystem::OpenFile` detectaba `!std::filesystem::exists(file_path)` y llamaba a `entry->Delete()` para invalidar la entrada obsoleta.
3. `Entry::Delete` delegaba en `HostPathEntry::DeleteEntryInternal`, que ejecutaba `std::filesystem::remove(full_path, ec)`. Como el archivo ya no existía en disco, según C++17 `[fs.op.remove]`, `remove()` devolvía `false` con `ec` limpio (`!ec`).
4. `Entry::Delete` interpretaba ese `false` como error y retornaba antes de `children_.erase(it)`, dejando un entry fantasma en el árbol VFS.
5. Inmediatamente después, `CreatePath` → `Entry::CreateEntry` encontraba el hijo fantasma en `GetChild(name)`, retornaba `nullptr` sin crear el archivo y `OpenFile` devolvía `X_STATUS_ACCESS_DENIED` (`0xC0000022`), disparando el rollback del juego (borrando thumbnail y header).

## Arreglo

1. En `HostPathEntry::DeleteEntryInternal`, si `std::filesystem::remove(full_path, ec)` devuelve `false` con `!ec || ec == std::errc::no_such_file_or_directory` (archivo ya ausente en disco), se devuelve `true` para que `Entry::Delete` purgue el hijo obsoleto de `children_`.
2. Se aplica el mismo tratamiento en la rama de directorios cuando `std::filesystem::remove_all()` devuelve `0` sin error (`!ec || ENOENT`), y se utiliza la sobrecarga no-lanzadora `std::filesystem::is_directory(full_path, ec)`.
3. Errores reales del sistema de archivos (`EACCES`, `EPERM`, `EBUSY`, etc.) siguen devolviendo `false`.

## Diagnóstico opcional en `thaw_rexglue`

Los hooks de trazado `[THAW-SAVE]` (`XamContentCreate`, `XamContentDelete`, `XamContentClose`, `XamContentSetThumbnail`, `NtCreateFile`, `NtOpenFile`) están disponibles desactivados por defecto y pueden habilitarse con `--thaw_save_trace` o `THAW_DEBUG_VFS=1`.



