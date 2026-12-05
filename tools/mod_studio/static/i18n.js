// Bilingual i18n helper for THAW Mod Studio (English default, Spanish option).

const STORAGE_KEY = 'thaw_modstudio_lang';

let currentLang = (() => {
  try {
    const saved = localStorage.getItem(STORAGE_KEY);
    if (saved === 'en' || saved === 'es') return saved;
  } catch (_) {}
  return 'en';
})();

export function getLang() {
  return currentLang;
}

export function isEs() {
  return currentLang === 'es';
}

export function tr(en, es) {
  return currentLang === 'es' ? es : en;
}

const DICT = {
  // Page & Topbar
  'page.title': ['Wasteland Recomp — Mod Studio', 'Wasteland Recomp — Mod Studio'],
  'brand.subtitle': [
    'High-Poly Models, HD Textures, Skateboard Decks & Soundtrack',
    'Modelos High-Poly, Texturas HD, Gráficas de Skate & Soundtrack',
  ],
  'mode.npcs': ['Characters / NPCs', 'Personajes / NPCs'],
  'mode.skaters': ['Extra Skaters', 'Skaters Extra'],
  'skaters.title': ['Extra Skaters (reTHAWed)', 'Skaters Extra (reTHAWed)'],
  'skaters.sub': [
    'Folder <code>mods/skaters/</code> · Add unlimited independent skaters without replacing vanilla pros',
    'Carpeta <code>mods/skaters/</code> · Agregá skaters independientes ilimitados sin reemplazar a los originales',
  ],
  'mode.boards': ['Decks / Boards', 'Tablas / Decks'],
  'mode.world': ['World / Vehicles', 'Mundo / Autos'],
  'mode.hud': ['HUD / UI', 'HUD / UI'],
  'mode.music': ['Music', 'Música'],
  'stats.loading': ['Loading catalog...', 'Cargando catálogo...'],
  'btn.restore_all': ['Restore All to Vanilla', 'Restaurar Todo a Vanilla'],
  'btn.restore_all_title': [
    'Restore all models and textures to Vanilla',
    'Devolver todos los modelos y texturas a Vanilla',
  ],

  // NPC Sidebar
  'search.npc': [
    'Search NPC, zone (Hollywood, Bum, Cholo) or .skin...',
    'Buscar NPC, zona (Hollywood, Bum, Cholo) o .skin...',
  ],
  'cat.featured': ['Featured', 'Principales'],
  'cat.peds': ['Peds', 'Peds'],
  'cat.cutscenes': ['Cutscenes / IGC', 'Cutscenes / IGC'],
  'cat.pros': ['Pro Skaters', 'Pro Skaters'],
  'cat.skater_parts': ['Clothing', 'Ropa'],
  'cat.all': ['All', 'Todos'],

  // Boards Sidebar
  'search.board': [
    'Search brand or graphic (Birdhouse, Element, Mullen)...',
    'Buscar marca o dibujo (Birdhouse, Element, Mullen)...',
  ],
  'bcat.deck': ['Decks', 'Gráficas'],
  'bcat.grip': ['Grip Tape', 'Lijas / Grip'],
  'bcat.modded': ['Modded', 'Modificadas'],
  'bcat.all': ['All', 'Todas'],

  // Viewport
  'viewport.loading': ['Loading vanilla model...', 'Cargando modelo vanilla...'],
  'viewport.select_npc': ['Select a character', 'Seleccioná un personaje'],
  'viewport.dl_glb': ['⬇ Download .GLB', '⬇ Descargar .GLB'],
  'viewport.dl_glb_title': [
    'Download the vanilla 3D model (.glb) with textures for Blender or other projects',
    'Descargar el modelo 3D vanilla (.glb) con texturas para Blender u otros proyectos',
  ],
  'viewport.wireframe': ['Wireframe', 'Wireframe'],
  'viewport.wireframe_title': ['Toggle Wireframe', 'Alternar Wireframe'],
  'viewport.silhouette': ['Vanilla Silhouette', 'Silueta Vanilla'],
  'viewport.silhouette_title': [
    'Show vanilla silhouette when loading a GLB',
    'Mostrar silueta vanilla al cargar un GLB',
  ],
  'viewport.spin': ['Auto-spin', 'Auto-rotar'],
  'viewport.spin_title': ['Auto-rotate camera', 'Auto-rotar cámara'],
  'viewport.reset_cam': ['Center', 'Centrar'],
  'viewport.reset_cam_title': ['Center camera', 'Centrar cámara'],
  'viewport.hint': [
    'Drag to rotate · Scroll to zoom · Right-click to pan',
    'Arrastrá para rotar · Rueda para zoom · Clic derecho para mover',
  ],

  // NPC Inspector
  'tab.textures': ['1. Textures Only (Vanilla)', '1. Solo Texturas (Vanilla)'],
  'tab.model': ['2. 3D Model + Textures', '2. Modelo 3D + Texturas'],
  'npc.tex_intro': [
    'Replaces only the textures on the original game model. Keeps <strong>100% of facial animations (lip-sync)</strong> and cutscenes intact.',
    'Reemplaza solo las texturas sobre el modelo original del juego. Mantiene <strong>100% las animaciones faciales (lip-sync)</strong> y cutscenes intactas.',
  ],
  'npc.restore_tex': ['Restore this NPC textures', 'Restaurar texturas de este NPC'],
  'npc.empty_tex': [
    'Pick a character on the left to inspect its vanilla textures.',
    'Elegí un personaje de la izquierda para inspeccionar sus texturas vanilla.',
  ],
  'npc.model_intro': [
    'Replaces the entire character with a high-poly <code>.glb</code> model and PBR textures (albedo, normal, ORM).',
    'Reemplaza el personaje completo con un modelo <code>.glb</code> de muchos polígonos y texturas PBR (albedo, normal, ORM).',
  ],
  'npc.custom_active': ['Custom model active', 'Modelo custom activo'],
  'npc.back_vanilla': ['Revert to Vanilla', 'Volver a Vanilla'],
  'npc.wpc_title': [
    'Replace with Installed reTHAWed Skater',
    'Reemplazar con Skater de reTHAWed instalado',
  ],
  'npc.wpc_apply': ['Apply', 'Aplicar'],
  'npc.wpc_hint': [
    'Uses native THAW skeleton (.skin.wpc + .tex.wpc) directly with 1-click Revert to Vanilla above.',
    'Usa el esqueleto nativo de THAW (.skin.wpc + .tex.wpc) directamente, con deshacer en 1 clic arriba.',
  ],
  'glb.drop_title': ['Drop a .glb file here', 'Arrastrá un archivo .glb acá'],
  'glb.drop_sub': [
    'or click to browse (Mixamo, CC3/CC4, Blender, Sketchfab)',
    'o hacé clic para elegir (Mixamo, CC3/CC4, Blender, Sketchfab)',
  ],
  'form.orientation': ['Orientation (horizontal Z rotation)', 'Orientación (rotación horizontal en Z)'],
  'form.orientation_hint': [
    'Align the front of your GLB with the vanilla silhouette in the 3D viewport.',
    'Alineá el frente del GLB con la silueta vanilla en el visor 3D.',
  ],
  'form.height': ['Target height (inches)', 'Altura objetivo (pulgadas)'],
  'form.tex_res': ['Texture resolution', 'Resolución de texturas'],
  'form.tex_1024': ['1024 px (Recommended)', '1024 px (Recomendado)'],
  'form.tex_2048': ['2048 px (Ultra)', '2048 px (Ultra)'],
  'form.rig': ['Skeleton / Rig', 'Esqueleto / Rig'],
  'form.rig_mixamo': ['Auto (Mixamo / CC3 / CC4 / Humanoid)', 'Auto (Mixamo / CC3 / CC4 / Humanoid)'],
  'form.rig_thaw': ['Native THAW (52 bones)', 'Nativo THAW (52 huesos)'],
  'form.auto_clean': [
    'Optional: clean via Blender before converting (only if the GLB has loose props or weird animations)',
    'Opcional: pasar por Blender antes de convertir (solo si el GLB tiene props sueltos o animaciones raras)',
  ],
  'form.install_model': ['Install Model into Game', 'Instalar Modelo en el Juego'],

  // Boards Inspector
  'board.intro': [
    'Replace any skateboard <strong>deck graphic</strong> or <strong>grip tape</strong> with your own PNG/JPG/WebP image. An automatic vanilla backup is kept for 1-click restore.',
    'Reemplaza cualquier <strong>gráfica inferior</strong> o <strong>lija</strong> de patineta por tu propia imagen PNG/JPG/WebP. Se guarda respaldo automático del original para restaurar con 1 clic.',
  ],
  'board.select': ['Select a deck', 'Seleccioná una tabla'],
  'btn.dl_png': ['Download PNG', 'Descargar PNG'],
  'btn.restore_vanilla': ['Restore Vanilla', 'Restaurar Vanilla'],
  'board.res_label': ['Output resolution', 'Resolución de salida'],
  'board.res_512': ['512 × 1024 px (HD 8x — Recommended)', '512 × 1024 px (HD 8x — Recomendado)'],
  'board.res_1024': ['1024 × 2048 px (Ultra HD 16x)', '1024 × 2048 px (Ultra HD 16x)'],
  'board.res_256': ['256 × 512 px (HD 4x)', '256 × 512 px (HD 4x)'],
  'board.res_64': ['64 × 128 px (Original Vanilla)', '64 × 128 px (Original Vanilla)'],
  'board.res_hint': [
    'Vertical images (1:2 aspect ratio) fit the skateboard deck perfectly.',
    'Las imágenes verticales (proporción 1:2) encajan perfecto en la tabla.',
  ],
  'board.drop_title': ['Drop your artwork here', 'Arrastrá tu dibujo acá'],
  'board.drop_sub': ['or click to choose a PNG / JPG / WebP', 'o hacé clic para elegir un PNG / JPG / WebP'],
  'board.restore_all': ['Restore all decks to Vanilla', 'Restaurar todas las tablas a Vanilla'],

  // World & Vehicles
  'world.sidebar_title': ['Zones & Vehicles', 'Zonas y Vehículos'],
  'world.sidebar_sub': [
    'Real-time HD textures via <code>mods/textures/</code>',
    'Texturas HD en tiempo real vía <code>mods/textures/</code>',
  ],
  'world.header_sub': [
    'Replace 1 texture at a time or upload a full <code>.zip</code> Pack with exact filenames (<code>0xXXXXXXXX.png</code>)',
    'Reemplazá de a 1 textura o subí un Pack <code>.zip</code> completo con los nombres exactos (<code>0xXXXXXXXX.png</code>)',
  ],
  'pack.dl_vanilla': ['⬇ Vanilla Pack (.zip)', '⬇ Pack Vanilla (.zip)'],
  'pack.upload': ['📦 Upload Pack (.zip)', '📦 Subir Pack (.zip)'],
  'world.restore_zone': ['Restore Zone', 'Restaurar Zona'],
  'search.world': [
    'Search by checksum (0x...) or resolution (512x512)...',
    'Buscar por checksum (0x...) o resolución (512x512)...',
  ],
  'wcat.all': ['All', 'Todas'],
  'wcat.vehicle': ['Vehicles / Props', 'Autos / Props'],
  'wcat.world': ['World', 'Mundo'],
  'wcat.modded': ['Modded', 'Modificadas'],
  'world.empty': ['Select a zone...', 'Seleccioná una zona...'],
  'world.load_more': ['Load more textures...', 'Cargar más texturas...'],
  'world.select_tex': ['Select a texture', 'Seleccioná una textura'],
  'world.drop_title': ['Drop your PNG here (1 texture)', 'Arrastrá tu PNG acá (1 textura)'],
  'world.drop_sub': [
    'Supports HD/2K/4K (PNG/JPG/WebP). To replace the whole zone at once, use <strong>Upload Pack (.zip)</strong> above.',
    'Soporta resolución HD/2K/4K (PNG/JPG/WebP). Para reemplazar toda la zona junta, usá <strong>Subir Pack (.zip)</strong> arriba.',
  ],

  // HUD / UI
  'hud.title': ['HUD & Interface Textures', 'Texturas del HUD & Interfaz'],
  'hud.sub': [
    'Score, Special, Balance, Compass, Polaroids & Menus · Single sprite or full <code>.zip</code> Pack',
    'Score, Special, Balance, Brújula, Polaroids y Menús · Individual o Pack <code>.zip</code> completo',
  ],
  'hud.restore_all': ['Restore HUD', 'Restaurar HUD'],
  'search.hud': [
    'Search (score, special, balance, compass, polaroid, fakie)...',
    'Buscar (score, special, balance, brújula, polaroid, fakie)...',
  ],
  'hcat.hud': ['Gameplay HUD', 'HUD Gameplay'],
  'hcat.polaroids': ['Polaroids / Map', 'Polaroids / Mapa'],
  'hcat.menus': ['Menus / Frames', 'Menús / Marcos'],
  'hcat.modded': ['Modded', 'Modificadas'],
  'hcat.all': ['All', 'Todas'],
  'hud.loading': ['Loading HUD textures...', 'Cargando texturas del HUD...'],
  'hud.select': ['Select a HUD sprite', 'Seleccioná un sprite del HUD'],
  'hud.drop_title': ['Drop your PNG here', 'Arrastrá tu PNG acá'],
  'hud.drop_sub': [
    'Supports HD resolution (up to 2048 px) via <code>.hptex</code> while keeping exact on-screen aspect ratio.',
    'Soporta resolución HD (hasta 2048 px) vía <code>.hptex</code> manteniendo intacta la proporción en pantalla.',
  ],

  // Music
  'music.title': ['Custom Soundtrack', 'Soundtrack Personalizado'],
  'music.sub': [
    'Folder <code>mods/music/</code> · Supports .mp3, .ogg, .flac, .wav, .m4a, .opus',
    'Carpeta <code>mods/music/</code> · Compatible con .mp3, .ogg, .flac, .wav, .m4a, .opus',
  ],
  'music.drop_title': [
    'Drop your .mp3 / .ogg / .flac / .wav files here',
    'Arrastrá tus archivos .mp3 / .ogg / .flac / .wav acá',
  ],
  'music.drop_sub': [
    'or click to choose multiple at once (up to 449 custom tracks · 512 total with the 63 original tracks)',
    'o hacé clic para elegir varios a la vez (hasta 449 canciones custom · 512 total con las 63 del juego)',
  ],
  'search.music': [
    'Search by artist, title, or filename...',
    'Buscar por artista, título o nombre de archivo...',
  ],
  'music.loading': ['Loading tracks...', 'Cargando canciones...'],
  'music.none_selected': ['No track selected', 'Ninguna canción seleccionada'],
  'music.click_preview': [
    'Click ▶ to listen to a preview',
    'Hacé clic en ▶ para escuchar una vista previa',
  ],
};

export function t(key) {
  const entry = DICT[key];
  if (!entry) return key;
  return currentLang === 'es' ? entry[1] : entry[0];
}

export function applyTranslations() {
  document.documentElement.lang = currentLang;
  document.title = t('page.title');

  document.querySelectorAll('[data-i18n]').forEach((el) => {
    el.textContent = t(el.dataset.i18n);
  });
  document.querySelectorAll('[data-i18n-html]').forEach((el) => {
    el.innerHTML = t(el.dataset.i18nHtml);
  });
  document.querySelectorAll('[data-i18n-placeholder]').forEach((el) => {
    el.placeholder = t(el.dataset.i18nPlaceholder);
  });
  document.querySelectorAll('[data-i18n-title]').forEach((el) => {
    el.title = t(el.dataset.i18nTitle);
  });

  document.querySelectorAll('.lang-btn').forEach((btn) => {
    const active = btn.dataset.lang === currentLang;
    btn.classList.toggle('active', active);
    btn.setAttribute('aria-pressed', active ? 'true' : 'false');
  });
}

export function setLang(lang) {
  if (lang !== 'en' && lang !== 'es') return;
  currentLang = lang;
  try {
    localStorage.setItem(STORAGE_KEY, lang);
  } catch (_) {}
  applyTranslations();
}
