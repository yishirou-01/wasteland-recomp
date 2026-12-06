import * as THREE from 'three';
import { OrbitControls } from 'three/addons/controls/OrbitControls.js';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { setLang, tr, applyTranslations } from './i18n.js';

// ============================================================================
// Global Loading Overlay (tracks ALL /api/* requests automatically)
// ============================================================================
const elGlobalLoading = document.getElementById('global-loading');
const elGlobalLoadingTitle = document.getElementById('global-loading-title');
const elGlobalLoadingSub = document.getElementById('global-loading-sub');
let activeApiLoads = 0;
let initialBootPending = true;

function getApiLoadingLabel(urlStr, method = 'GET') {
  const m = (method || 'GET').toUpperCase();
  if (urlStr.startsWith('/api/catalog')) {
    return tr('Loading character catalog...', 'Cargando catálogo de personajes...');
  }
  if (urlStr.includes('/vanilla')) {
    return tr('Extracting 3D model & textures...', 'Extrayendo modelo 3D y texturas...');
  }
  if (urlStr.includes('/install-wpc') || urlStr.includes('/install-glb') || urlStr.includes('/model')) {
    return m === 'DELETE'
      ? tr('Reverting character to vanilla...', 'Revirtiendo personaje a vanilla...')
      : tr('Installing custom character...', 'Instalando personaje personalizado...');
  }
  if (urlStr.startsWith('/api/boards/mesh')) {
    return tr('Loading 3D skateboard model...', 'Cargando modelo 3D de la patineta...');
  }
  if (urlStr.startsWith('/api/boards')) {
    return m === 'POST'
      ? tr('Applying custom skateboard deck...', 'Aplicando tabla personalizada...')
      : tr('Loading skateboard decks...', 'Cargando tablas de skate...');
  }
  if (urlStr.startsWith('/api/world/zones')) {
    return tr('Indexing world & vehicle zones...', 'Indexando zonas del mundo y vehículos...');
  }
  if (urlStr.startsWith('/api/world/zone/')) {
    return tr('Extracting zone textures...', 'Extrayendo texturas de la zona...');
  }
  if (urlStr.startsWith('/api/world/pack/')) {
    return tr('Importing HD texture pack...', 'Importando pack de texturas HD...');
  }
  if (urlStr.startsWith('/api/hud')) {
    return m === 'POST'
      ? tr('Applying HUD / UI override...', 'Aplicando textura de HUD / UI...')
      : tr('Loading HUD & UI sprites...', 'Cargando sprites de HUD e interfaz...');
  }
  if (urlStr.startsWith('/api/music/upload')) {
    return tr('Converting & adding custom music...', 'Convirtiendo y agregando música...');
  }
  if (urlStr.startsWith('/api/music')) {
    return m === 'DELETE'
      ? tr('Removing custom track...', 'Eliminando canción personalizada...')
      : tr('Loading soundtrack...', 'Cargando banda sonora...');
  }
  if (urlStr.startsWith('/api/skaters/upload')) {
    return tr('Installing reTHAWed skater...', 'Instalando skater de reTHAWed...');
  }
  if (urlStr.startsWith('/api/skaters/sync')) {
    return tr('Syncing skater roster...', 'Sincronizando roster de skaters...');
  }
  if (urlStr.startsWith('/api/skaters')) {
    return m === 'DELETE'
      ? tr('Removing extra skater...', 'Eliminando skater extra...')
      : tr('Loading extra skaters...', 'Cargando skaters extra...');
  }
  if (urlStr.startsWith('/api/texture/override')) {
    return m === 'DELETE'
      ? tr('Restoring vanilla texture...', 'Restaurando textura vanilla...')
      : tr('Applying HD texture...', 'Aplicando textura HD...');
  }
  if (urlStr.includes('restore')) {
    return tr('Restoring vanilla assets...', 'Restaurando archivos vanilla...');
  }
  return tr('Loading...', 'Cargando...');
}

function syncGlobalLoading(label = '') {
  if (!elGlobalLoading) return;
  const busy = initialBootPending || activeApiLoads > 0;
  if (busy) {
    if (label && elGlobalLoadingTitle) elGlobalLoadingTitle.textContent = label;
    if (elGlobalLoadingSub) {
      elGlobalLoadingSub.textContent = tr(
        'First-time asset extraction & indexing may take a few seconds — please wait...',
        'La extracción e indexado inicial puede tardar unos segundos — aguardá...'
      );
    }
    elGlobalLoading.setAttribute('aria-busy', 'true');
    elGlobalLoading.classList.remove('hidden');
  } else {
    elGlobalLoading.setAttribute('aria-busy', 'false');
    elGlobalLoading.classList.add('hidden');
  }
}

const _nativeFetch = window.fetch.bind(window);
window.fetch = async function wrappedFetch(input, init) {
  const urlStr = typeof input === 'string' ? input : (input?.url || '');
  const isApi = urlStr.startsWith('/api/') || urlStr.includes('/api/');
  if (!isApi) return _nativeFetch(input, init);

  const method = (init && init.method) || (typeof input === 'object' && input?.method) || 'GET';
  activeApiLoads += 1;
  syncGlobalLoading(getApiLoadingLabel(urlStr, method));
  try {
    return await _nativeFetch(input, init);
  } finally {
    activeApiLoads = Math.max(0, activeApiLoads - 1);
    syncGlobalLoading();
  }
};

// ============================================================================
// App State
// ============================================================================
const state = {
  mode: 'npcs', // 'npcs' | 'boards' | 'music'
  catalog: [],
  filterCat: 'featured',
  searchQuery: '',
  activeNpcId: null,
  activeNpcData: null,
  activeTab: 'textures',
  wireframe: false,
  showSilhouette: true,
  autoSpin: false,
  stagedGlbFile: null,
  stagedGlbRotZ: 0,
  // Skateboard Decks state
  boards: [],
  boardFilterCat: 'deck',
  boardSearchQuery: '',
  activeBoardId: null,
  boardMeshData: null,
  deckBottomTexCsum: '0x2bf4827c',
  deckTopTexCsum: '0x0132852a',
  // Music Soundtrack state
  musicTracks: [],
  musicStats: { count: 0, vanilla_tracks: 63, max_custom_slots: 449, max_total_tracks: 512, total_size_mb: 0 },
  musicSearchQuery: '',
  playingFilename: null,
  // HUD / UI state
  hudSprites: [],
  hudFilterCat: 'hud',
  hudSearchQuery: '',
  activeHudId: null,
  // World & Vehicles state
  worldZones: [],
  activeWorldZoneId: 'vehicles',
  worldTextures: [],
  worldFilterCat: 'all',
  worldSearchQuery: '',
  activeWorldTexCsum: null,
  worldDisplayLimit: 120,
};

// ============================================================================
// Three.js Scene Setup
// ============================================================================
const canvasWrap = document.getElementById('viewport-canvas-wrap');
const scene = new THREE.Scene();

const camera = new THREE.PerspectiveCamera(38, 1, 0.05, 50);
camera.position.set(0, 1.15, 2.75);

const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
renderer.outputColorSpace = THREE.SRGBColorSpace;
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.12;
canvasWrap.appendChild(renderer.domElement);

const controls = new OrbitControls(camera, renderer.domElement);
controls.enableDamping = true;
controls.dampingFactor = 0.07;
controls.target.set(0, 0.9, 0);
controls.update();

// Studio 3-point lighting
const hemiLight = new THREE.HemisphereLight(0xdbeafe, 0x334155, 1.15);
scene.add(hemiLight);

const keyLight = new THREE.DirectionalLight(0xffffff, 1.85);
keyLight.position.set(2.4, 3.5, 3.0);
scene.add(keyLight);

const fillLight = new THREE.DirectionalLight(0x93c5fd, 0.75);
fillLight.position.set(-2.8, 1.8, -1.5);
scene.add(fillLight);

const rimLight = new THREE.DirectionalLight(0xfef3c7, 0.55);
rimLight.position.set(0, 2.2, -3.2);
scene.add(rimLight);

// Ground grid
const grid = new THREE.GridHelper(4, 16, 0x38bdf8, 0x243044);
grid.material.opacity = 0.45;
grid.material.transparent = true;
scene.add(grid);

// Model containers
const vanillaGroup = new THREE.Group();
const customGlbGroup = new THREE.Group();
scene.add(vanillaGroup);
scene.add(customGlbGroup);

// Map of tex_checksum -> array of MeshStandardMaterial using it on vanillaGroup
let vanillaMaterialsByTex = new Map();
const textureLoader = new THREE.TextureLoader();
const gltfLoader = new GLTFLoader();

function resizeViewport() {
  const w = canvasWrap.clientWidth || 640;
  const h = canvasWrap.clientHeight || 480;
  camera.aspect = w / h;
  camera.updateProjectionMatrix();
  renderer.setSize(w, h, false);
}
window.addEventListener('resize', resizeViewport);
resizeViewport();

function animate() {
  requestAnimationFrame(animate);
  controls.autoRotate = state.autoSpin;
  controls.autoRotateSpeed = 2.0;
  controls.update();
  renderer.render(scene, camera);
}
animate();

// ============================================================================
// UI Helpers
// ============================================================================
const elList = document.getElementById('npc-list');
const elSearch = document.getElementById('search-npc');
const elGlobalStats = document.getElementById('global-stats');
const elLoading = document.getElementById('viewport-loading');
const elLoadingText = document.getElementById('viewport-loading-text');
const elNpcName = document.getElementById('active-npc-name');
const elNpcMeta = document.getElementById('active-npc-meta');
const elHeightBadge = document.getElementById('viewport-height-badge');
const elTexSlots = document.getElementById('texture-slots');
const elToast = document.getElementById('toast');
const elModelLog = document.getElementById('model-log');

let toastTimer = null;
function showToast(msg) {
  elToast.textContent = msg;
  elToast.classList.remove('hidden');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => elToast.classList.add('hidden'), 3400);
}

function setLoading(show, text = 'Cargando...') {
  elLoadingText.textContent = text;
  elLoading.classList.toggle('hidden', !show);
}

function clearGroup(group) {
  while (group.children.length > 0) {
    const obj = group.children.pop();
    obj.traverse((child) => {
      if (child.geometry) child.geometry.dispose();
      if (child.material) {
        const mats = Array.isArray(child.material) ? child.material : [child.material];
        mats.forEach((m) => {
          if (m.map) m.map.dispose();
          m.dispose();
        });
      }
    });
  }
}

function frameObject(heightM) {
  const h = Math.max(0.5, heightM || 1.7);
  controls.target.set(0, h * 0.52, 0);
  camera.position.set(0, h * 0.62, h * 1.65);
  controls.update();
}

// ============================================================================
// Catalog Loading & Filtering
// ============================================================================
function getCatLabel(cat) {
  const m = {
    featured: tr('Featured', 'Principales'),
    peds: 'Peds',
    cutscenes: 'Cutscenes / IGC',
    pros: 'Pro Skaters',
    skater_parts: tr('Clothing', 'Ropa'),
    all: tr('All', 'Todos'),
  };
  return m[cat] || cat;
}

function updateCategoryChipCounts() {
  const counts = { all: state.catalog.length };
  for (const it of state.catalog) {
    counts[it.category] = (counts[it.category] || 0) + 1;
  }
  document.querySelectorAll('.chip').forEach((chip) => {
    const cat = chip.dataset.cat;
    const base = getCatLabel(cat);
    const n = counts[cat] || 0;
    chip.textContent = `${base} (${n})`;
  });
}

async function loadCatalog() {
  const res = await fetch('/api/catalog');
  const data = await res.json();
  state.catalog = data.items || [];

  const customModels = state.catalog.filter((i) => i.has_custom_model).length;
  const texOverrides = state.catalog[0]?.total_global_tex_overrides || 0;
  elGlobalStats.textContent = `${state.catalog.length} skins · ${customModels} ${tr('custom models', 'modelos custom')} · ${texOverrides} ${tr('HD textures', 'texturas HD')}`;
  updateCategoryChipCounts();
  renderCatalog();

  if (!state.activeNpcId && state.catalog.length > 0) {
    selectNpc(state.catalog[0].id);
  }
}

function renderCatalog() {
  const q = state.searchQuery.trim().toLowerCase();
  const filtered = state.catalog.filter((it) => {
    // When searching, search across ALL categories so users find any NPC immediately
    if (!q && state.filterCat !== 'all' && it.category !== state.filterCat) return false;
    if (q) {
      const hay = `${it.name} ${it.role || ''} ${it.skin_rel || ''} ${it.id} ${it.skin_name_key || ''} ${(it.zones || []).join(' ')}`.toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });

  elList.innerHTML = '';
  if (filtered.length === 0) {
    elList.innerHTML = `<p class="empty-state">${tr('No characters found.', 'No se encontraron personajes.')}</p>`;
    return;
  }

  const frag = document.createDocumentFragment();
  for (const it of filtered) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'npc-item' + (it.id === state.activeNpcId ? ' active' : '');
    btn.setAttribute('role', 'option');
    btn.setAttribute('aria-selected', String(it.id === state.activeNpcId));

    const badge = it.has_custom_model
      ? '<span class="pill pill-success">Modelo 3D</span>'
      : '<span class="pill pill-muted">Vanilla</span>';

    btn.innerHTML = `
      <div>
        <span class="npc-item-name">${it.name}</span>
        <span class="npc-item-role">${it.role}</span>
      </div>
      ${badge}
    `;
    btn.addEventListener('click', () => selectNpc(it.id));
    frag.appendChild(btn);
  }
  elList.appendChild(frag);
}

// ============================================================================
// Load Selected Vanilla NPC into Three.js + Inspector
// ============================================================================
async function selectNpc(npcId) {
  state.activeNpcId = npcId;
  renderCatalog();
  setLoading(true, 'Extrayendo modelo y texturas vanilla...');

  // Reset staged GLB when switching NPC
  state.stagedGlbFile = null;
  clearGroup(customGlbGroup);
  document.getElementById('btn-install-model').disabled = true;
  document.getElementById('glb-dropzone-title').textContent = tr('Drop a .glb file here', 'Arrastrá un archivo .glb acá');
  document.getElementById('glb-dropzone-sub').textContent = tr('or click to browse (Mixamo, CC3/CC4, Blender, Sketchfab)', 'o hacé clic para elegir (Mixamo, CC3/CC4, Blender, Sketchfab)');
  elModelLog.classList.add('hidden');

  try {
    const res = await fetch(`/api/npc/${encodeURIComponent(npcId)}/vanilla`);
    if (!res.ok) {
      const err = await res.json().catch(() => ({}));
      throw new Error(err.error || `HTTP ${res.status}`);
    }
    const data = await res.json();
    state.activeNpcData = data;

    elNpcName.textContent = data.name;
    elNpcMeta.textContent = `${data.skin_rel} · ${data.total_tris.toLocaleString()} tris · ${data.textures.length} ${tr('textures', 'texturas')}`;
    elHeightBadge.textContent = `${tr('Vanilla height', 'Altura vanilla')}: ${data.height_in}" (${data.height_m} m)`;
    elHeightBadge.classList.remove('hidden');

    const dlGlbBtn = document.getElementById('btn-download-vanilla-glb');
    if (dlGlbBtn) {
      dlGlbBtn.href = `/api/npc/${encodeURIComponent(data.id)}/vanilla.glb`;
      dlGlbBtn.setAttribute('download', `thaw_vanilla_${data.id}.glb`);
    }

    document.getElementById('input-height').value = data.height_in;

    // Active custom model banner (covers both GLB and reTHAWed WPC replacements)
    const banner = document.getElementById('active-model-banner');
    if (data.has_custom_model) {
      banner.classList.remove('hidden');
      const wpcName = data.custom_model_info?.wpc_name;
      const wpcDir = data.custom_model_info?.wpc_dir;
      document.getElementById('active-model-banner-detail').textContent =
        wpcName ? `reTHAWed: ${wpcName}` : (wpcDir || data.custom_model_info?.mesh || '');
    } else {
      banner.classList.add('hidden');
    }

    refreshNpcWpcDropdown(data.custom_model_info?.wpc_dir || '');

    buildVanillaThreeMesh(data);
    renderTextureSlots(data);
    frameObject(data.height_m);

    // If this NPC already has a custom GLB 3D model installed, load its 3D preview automatically!
    if (data.has_custom_model && !data.custom_model_info?.wpc_dir) {
      loadInstalledCustomPreview(data.id, data.height_in);
    }
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Error loading NPC', 'Error cargando NPC')}: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

function loadThreeTexture(url) {
  const tex = textureLoader.load(url + (url.includes('?') ? '&' : '?') + 't=' + Date.now());
  tex.flipY = false; // Xbox 360 D3D UV convention: v=0 at top
  tex.colorSpace = THREE.SRGBColorSpace;
  tex.wrapS = THREE.RepeatWrapping;
  tex.wrapT = THREE.RepeatWrapping;
  return tex;
}

function buildVanillaThreeMesh(data) {
  clearGroup(vanillaGroup);
  vanillaGroup.rotation.set(0, 0, 0);
  vanillaGroup.position.set(0, 0, 0);
  vanillaMaterialsByTex = new Map();

  const texInfoMap = new Map(data.textures.map((t) => [t.checksum, t]));
  const yOffset = -(data.min_y_m || 0);

  for (const sm of data.submeshes) {
    if (!sm.positions.length || !sm.indices.length) continue;

    const geom = new THREE.BufferGeometry();
    geom.setAttribute('position', new THREE.Float32BufferAttribute(sm.positions, 3));
    if (sm.normals.length === sm.positions.length) {
      geom.setAttribute('normal', new THREE.Float32BufferAttribute(sm.normals, 3));
    } else {
      geom.computeVertexNormals();
    }
    if (sm.uvs.length === (sm.positions.length / 3) * 2) {
      geom.setAttribute('uv', new THREE.Float32BufferAttribute(sm.uvs, 2));
    }
    geom.setIndex(sm.indices);

    const tInfo = texInfoMap.get(sm.tex_checksum);
    const activeUrl = tInfo?.overridden && tInfo.override_url
      ? tInfo.override_url
      : (tInfo?.vanilla_url || '');

    const mat = new THREE.MeshStandardMaterial({
      color: 0xffffff,
      roughness: 0.72,
      metalness: 0.04,
      side: THREE.DoubleSide,
      wireframe: state.wireframe,
      alphaTest: 0.15,
    });
    if (activeUrl) {
      mat.map = loadThreeTexture(activeUrl);
    }

    if (sm.tex_checksum) {
      if (!vanillaMaterialsByTex.has(sm.tex_checksum)) {
        vanillaMaterialsByTex.set(sm.tex_checksum, []);
      }
      vanillaMaterialsByTex.get(sm.tex_checksum).push(mat);
    }

    const mesh = new THREE.Mesh(geom, mat);
    mesh.position.y = yOffset;
    vanillaGroup.add(mesh);
  }
  updateVanillaSilhouetteState();
}

function updateVanillaSilhouetteState() {
  const hasGlb = customGlbGroup.children.length > 0;
  vanillaGroup.visible = !hasGlb || state.showSilhouette;

  vanillaGroup.traverse((child) => {
    if (!child.isMesh || !child.material) return;
    if (hasGlb) {
      child.material.transparent = true;
      child.material.opacity = 0.28;
      child.material.wireframe = true;
      child.material.needsUpdate = true;
    } else {
      child.material.transparent = false;
      child.material.opacity = 1.0;
      child.material.wireframe = state.wireframe;
      child.material.needsUpdate = true;
    }
  });
}

// ============================================================================
// Path 1: Vanilla Texture Slots UI & Upload
// ============================================================================
function renderTextureSlots(data) {
  elTexSlots.innerHTML = '';
  if (!data.textures || data.textures.length === 0) {
    elTexSlots.innerHTML = `<p class="empty-state">${tr('This .skin.xen file has no associated textures in .tex.xen.', 'Este archivo .skin.xen no tiene texturas asociadas en .tex.xen.')}</p>`;
    return;
  }

  for (const t of data.textures) {
    const card = document.createElement('div');
    card.className = 'tex-card' + (t.overridden ? ' overridden' : '');
    const thumbSrc = (t.overridden && t.override_url ? t.override_url : t.vanilla_url) + '?t=' + Date.now();
    const resLabel = t.overridden && t.override_width
      ? `${t.width}×${t.height} → <strong>${t.override_width}×${t.override_height} HD</strong>`
      : `${t.width}×${t.height} · ${t.format}`;

    card.innerHTML = `
      <div class="tex-thumb-wrap">
        ${t.has_vanilla_preview ? `<img class="tex-thumb" src="${thumbSrc}" alt="Textura ${t.checksum}">` : '<span class="meta-text">N/A</span>'}
      </div>
      <div class="tex-info">
        <div class="tex-header">
          <span class="tex-csum">${t.checksum}</span>
          <span class="pill ${t.overridden ? 'pill-success' : 'pill-muted'}">${t.overridden ? tr('HD Texture', 'Textura HD') : 'Vanilla'}</span>
        </div>
        <div class="meta-text">${resLabel}</div>
        <div class="tex-actions">
          ${t.has_vanilla_preview ? `<a class="btn btn-secondary btn-sm" href="${t.vanilla_url}?download=1">${tr('Download PNG', 'Descargar PNG')}</a>` : ''}
          <label class="btn btn-primary btn-sm">
            ${tr('Upload PNG', 'Subir PNG')}
            <input type="file" accept="image/png,image/jpeg,image/webp" class="visually-hidden tex-upload-input">
          </label>
          ${t.overridden ? `<button type="button" class="btn btn-danger-outline btn-sm tex-restore-btn">${tr('Restore', 'Restaurar')}</button>` : ''}
        </div>
      </div>
    `;

    const fileInput = card.querySelector('.tex-upload-input');
    fileInput.addEventListener('change', (e) => {
      if (e.target.files?.[0]) uploadTextureOverride(t.checksum, e.target.files[0]);
    });

    // Drag & drop directly onto the texture card
    card.addEventListener('dragover', (e) => {
      e.preventDefault();
      card.classList.add('drag-over');
    });
    card.addEventListener('dragleave', () => card.classList.remove('drag-over'));
    card.addEventListener('drop', (e) => {
      e.preventDefault();
      card.classList.remove('drag-over');
      const file = e.dataTransfer?.files?.[0];
      if (file) uploadTextureOverride(t.checksum, file);
    });

    const restoreBtn = card.querySelector('.tex-restore-btn');
    if (restoreBtn) {
      restoreBtn.addEventListener('click', () => deleteTextureOverride(t.checksum));
    }

    elTexSlots.appendChild(card);
  }
}

async function uploadTextureOverride(checksum, file) {
  setLoading(true, `Codificando ${file.name} a Xenos .hptex...`);
  try {
    const res = await fetch(`/api/texture/override/${encodeURIComponent(checksum)}`, {
      method: 'POST',
      body: await file.arrayBuffer(),
    });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error subiendo textura');

    // Hot-swap texture live in Three.js!
    const mats = vanillaMaterialsByTex.get(checksum) || [];
    const newTex = loadThreeTexture(out.override_url);
    for (const m of mats) {
      if (m.map) m.map.dispose();
      m.map = newTex;
      m.needsUpdate = true;
    }

    // Update local state & re-render slots
    const tObj = state.activeNpcData?.textures?.find((t) => t.checksum === checksum);
    if (tObj) {
      tObj.overridden = true;
      tObj.override_url = out.override_url;
      tObj.override_width = out.width;
      tObj.override_height = out.height;
      renderTextureSlots(state.activeNpcData);
    }
    showToast(`${tr('Texture', 'Textura')} ${checksum} ${tr('applied', 'aplicada')} (${out.width}×${out.height} ${out.format})`);
    loadCatalog();
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

async function deleteTextureOverride(checksum) {
  setLoading(true, `Restaurando ${checksum}...`);
  try {
    await fetch(`/api/texture/override/${encodeURIComponent(checksum)}`, { method: 'DELETE' });
    const tObj = state.activeNpcData?.textures?.find((t) => t.checksum === checksum);
    if (tObj) {
      tObj.overridden = false;
      tObj.override_url = '';
      const mats = vanillaMaterialsByTex.get(checksum) || [];
      const origTex = tObj.vanilla_url ? loadThreeTexture(tObj.vanilla_url) : null;
      for (const m of mats) {
        if (m.map) m.map.dispose();
        m.map = origTex;
        m.needsUpdate = true;
      }
      renderTextureSlots(state.activeNpcData);
    }
    showToast(`${tr('Texture', 'Textura')} ${checksum} ${tr('restored to vanilla', 'restaurada a vanilla')}`);
    loadCatalog();
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

// ============================================================================
// Path 2: Custom 3D GLB Preview & Install
// ============================================================================
const glbDropzone = document.getElementById('glb-dropzone');
const glbInput = document.getElementById('glb-file-input');

glbDropzone.addEventListener('click', () => glbInput.click());
glbDropzone.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' || e.key === ' ') {
    e.preventDefault();
    glbInput.click();
  }
});
glbDropzone.addEventListener('dragover', (e) => {
  e.preventDefault();
  glbDropzone.classList.add('drag-over');
});
glbDropzone.addEventListener('dragleave', () => glbDropzone.classList.remove('drag-over'));
glbDropzone.addEventListener('drop', (e) => {
  e.preventDefault();
  glbDropzone.classList.remove('drag-over');
  const f = e.dataTransfer?.files?.[0];
  if (f) stageGlbFile(f);
});
glbInput.addEventListener('change', (e) => {
  if (e.target.files?.[0]) stageGlbFile(e.target.files[0]);
});

async function renderGlbBufferInViewport(buf, targetHeightIn, rotYDeg = 0) {
  const gltf = await new Promise((resolve, reject) => {
    gltfLoader.parse(buf, '', resolve, reject);
  });
  clearGroup(customGlbGroup);

  const root = gltf.scene;
  const box = new THREE.Box3().setFromObject(root);
  const size = new THREE.Vector3();
  const center = new THREE.Vector3();
  box.getSize(size);
  box.getCenter(center);

  const targetH = (parseFloat(targetHeightIn) || 67.2) * 0.0254;
  const scale = size.y > 1e-4 ? targetH / size.y : 1.0;

  const wrapper = new THREE.Group();
  root.position.set(-center.x, -box.min.y, -center.z);
  wrapper.add(root);
  wrapper.scale.setScalar(scale);
  wrapper.rotation.y = THREE.MathUtils.degToRad(rotYDeg);

  customGlbGroup.add(wrapper);
  updateVanillaSilhouetteState();
  frameObject(targetH);
}

async function loadInstalledCustomPreview(npcId, fallbackHeightIn) {
  try {
    const res = await fetch(`/api/npc/${encodeURIComponent(npcId)}/custom.glb?t=${Date.now()}`);
    if (!res.ok) return;
    if (state.activeNpcId !== npcId) return;
    const buf = await res.arrayBuffer();
    if (state.activeNpcId !== npcId) return;
    await renderGlbBufferInViewport(buf, fallbackHeightIn, 0);
  } catch (ex) {
    console.warn('No se pudo cargar preview del modelo custom:', ex);
  }
}

async function stageGlbFile(file) {
  state.stagedGlbFile = file;
  document.getElementById('glb-dropzone-title').textContent = file.name;
  const isZip = file.name.toLowerCase().endsWith('.zip');
  document.getElementById('glb-dropzone-sub').textContent = isZip
    ? `${(file.size / (1024 * 1024)).toFixed(2)} MB · ${tr('reTHAWed skater (.zip) ready to convert & install', 'Skater de reTHAWed (.zip) listo para convertir e instalar')}`
    : `${(file.size / (1024 * 1024)).toFixed(2)} MB · ${tr('Ready to preview and install', 'Listo para previsualizar e instalar')}`;
  document.getElementById('btn-install-model').disabled = false;

  if (isZip) {
    return;
  }

  setLoading(true, 'Cargando vista previa 3D del GLB...');
  try {
    const buf = await file.arrayBuffer();
    await renderGlbBufferInViewport(buf, document.getElementById('input-height').value, state.stagedGlbRotZ);
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Could not preview GLB', 'No se pudo previsualizar el GLB')}: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

document.querySelectorAll('.rot-btn').forEach((btn) => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('.rot-btn').forEach((b) => b.classList.remove('active'));
    btn.classList.add('active');
    state.stagedGlbRotZ = parseFloat(btn.dataset.rot || '0');
    if (customGlbGroup.children[0]) {
      customGlbGroup.children[0].rotation.y = THREE.MathUtils.degToRad(state.stagedGlbRotZ);
    }
  });
});

document.getElementById('input-height').addEventListener('input', () => {
  if (!customGlbGroup.children[0]) return;
  const wrapper = customGlbGroup.children[0];
  const targetH = (parseFloat(document.getElementById('input-height').value) || 67.2) * 0.0254;
  wrapper.scale.setScalar(1);
  const box = new THREE.Box3().setFromObject(wrapper);
  const h = box.max.y - box.min.y;
  if (h > 1e-4) wrapper.scale.setScalar(targetH / h);
});

document.getElementById('model-form').addEventListener('submit', async (e) => {
  e.preventDefault();
  if (!state.activeNpcId || !state.stagedGlbFile) return;

  const height = document.getElementById('input-height').value;
  const texSize = document.getElementById('select-tex-size').value;
  const rig = document.getElementById('select-rig').value;
  const autoClean = document.getElementById('check-auto-clean').checked ? '1' : '0';

  const params = new URLSearchParams({
    height,
    tex_size: texSize,
    rot_z_deg: String(state.stagedGlbRotZ),
    rig,
    auto_clean: autoClean,
  });

  setLoading(true, 'Convirtiendo modelo 3D y texturas PBR (puede tardar ~15s)...');
  elModelLog.classList.remove('hidden');
  elModelLog.textContent = tr('Running cleanup + npc_convert.py...', 'Ejecutando limpieza + npc_convert.py...');

  try {
    const res = await fetch(
      `/api/npc/${encodeURIComponent(state.activeNpcId)}/install-model?${params}`,
      { method: 'POST', body: await state.stagedGlbFile.arrayBuffer() }
    );
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error en conversión');

    const r = out.result || {};
    elModelLog.textContent =
      `Instalado correctamente en mods/npcs/${state.activeNpcId}/\n` +
      `Submeshes: ${r.submeshes ?? '?'} | Vértices: ${r.total_verts ?? '?'} | Triángulos: ${r.total_tris ?? '?'}\n` +
      `Escala: ${r.scale_in_per_unit ?? '?'} in/u | Texturas: ${(r.textures || []).length}`;
    showToast(`${tr('3D model installed for', 'Modelo 3D instalado para')} ${state.activeNpcData?.name || state.activeNpcId}`);
    await loadCatalog();
    await selectNpc(state.activeNpcId);
  } catch (ex) {
    elModelLog.textContent = `ERROR:\n${ex.message}`;
    showToast(tr('Error installing model', 'Error instalando modelo'));
  } finally {
    setLoading(false);
  }
});

// ============================================================================
// Restore Actions & Tabs & Toolbar
// ============================================================================
document.getElementById('btn-restore-npc-textures').addEventListener('click', async () => {
  if (!state.activeNpcId) return;
  setLoading(true, 'Restaurando texturas vanilla...');
  await fetch(`/api/npc/${encodeURIComponent(state.activeNpcId)}/restore-textures`, { method: 'POST' });
  await loadCatalog();
  await selectNpc(state.activeNpcId);
  showToast(tr('Character textures restored to vanilla', 'Texturas del personaje restauradas a vanilla'));
});

async function refreshNpcWpcDropdown(activeWpcDir = '') {
  const sel = document.getElementById('select-npc-wpc-skater');
  if (!sel) return;
  try {
    const res = await fetch('/api/skaters');
    const data = await res.json();
    const list = data.skaters || [];
    const activeRel = activeWpcDir.replace(/^mods\/skaters\//, '');
    sel.innerHTML = '';
    const opt0 = document.createElement('option');
    opt0.value = '';
    opt0.textContent = list.length
      ? tr('-- Select skater from mods/skaters/ --', '-- Seleccionar skater de mods/skaters/ --')
      : tr('No skaters in mods/skaters/ yet', 'No hay skaters en mods/skaters/ todavía');
    sel.appendChild(opt0);
    for (const sk of list) {
      const opt = document.createElement('option');
      opt.value = sk.id || sk.rel_dir || sk.folder;
      opt.textContent = sk.author ? `${sk.display_name} (${sk.author})` : sk.display_name;
      if (activeRel && (sk.rel_dir === activeRel || sk.folder === activeRel)) opt.selected = true;
      sel.appendChild(opt);
    }
  } catch (ex) {
    console.warn('Could not load skaters list for NPC picker:', ex);
  }
}

document.getElementById('btn-apply-npc-wpc')?.addEventListener('click', async () => {
  if (!state.activeNpcId) return;
  const sel = document.getElementById('select-npc-wpc-skater');
  const skaterDir = sel ? sel.value : '';
  if (!skaterDir) {
    showToast(tr('Select a reTHAWed skater first', 'Seleccioná primero un skater de reTHAWed'));
    return;
  }
  setLoading(true, tr('Assigning reTHAWed skater to NPC...', 'Asignando skater de reTHAWed al NPC...'));
  try {
    const res = await fetch(`/api/npc/${encodeURIComponent(state.activeNpcId)}/install-wpc`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ skater_dir: skaterDir }),
    });
    const out = await res.json();
    if (!res.ok || out.error) {
      throw new Error(out.error || `HTTP ${res.status}`);
    }
    await loadCatalog();
    await selectNpc(state.activeNpcId);
    showToast(tr('reTHAWed skater assigned! Restart game to see in-game.', '¡Skater reTHAWed asignado! Reiniciá el juego para verlo.'));
  } catch (ex) {
    showToast(`${tr('Error', 'Error')}: ${ex.message}`);
  } finally {
    setLoading(false);
  }
});

document.getElementById('btn-restore-npc-model').addEventListener('click', async () => {
  if (!state.activeNpcId) return;
  setLoading(true, 'Quitando modelo custom...');
  await fetch(`/api/npc/${encodeURIComponent(state.activeNpcId)}/model`, { method: 'DELETE' });
  await loadCatalog();
  await selectNpc(state.activeNpcId);
  showToast(tr('Model restored to vanilla', 'Modelo restaurado a vanilla'));
});

document.getElementById('btn-restore-all').addEventListener('click', async () => {
  if (!confirm(tr('Restore ALL models, textures and decks in the game back to vanilla?', '¿Devolver TODOS los modelos, texturas y tablas del juego a su estado vanilla?'))) return;
  setLoading(true, 'Restaurando todo a vanilla...');
  await fetch('/api/restore-all', { method: 'POST' });
  await loadCatalog();
  if (state.mode === 'boards') {
    await loadBoards();
    if (state.activeBoardId) selectBoard(state.activeBoardId);
  } else if (state.activeNpcId) {
    await selectNpc(state.activeNpcId);
  }
  showToast(tr('Entire game restored to 100% vanilla', 'Todo el juego quedó en estado 100% vanilla'));
});

// ============================================================================
// Mode Switcher & Skateboard Decks (Tablas / Decks)
// ============================================================================
const elSidebarNpcs = document.getElementById('sidebar-npcs');
const elSidebarBoards = document.getElementById('sidebar-boards');
const elInspectorNpcs = document.getElementById('inspector-npcs');
const elInspectorBoards = document.getElementById('inspector-boards');
const elViewportPanel = document.querySelector('.viewport-panel');
const elWorldWorkspace = document.getElementById('world-workspace');
const elHudWorkspace = document.getElementById('hud-workspace');
const elMusicWorkspace = document.getElementById('music-workspace');
const elSkatersWorkspace = document.getElementById('skaters-workspace');
const elBoardList = document.getElementById('board-list');
const elBoardSearch = document.getElementById('search-board');
const elModeNpcs = document.getElementById('mode-npcs');
const elModeSkaters = document.getElementById('mode-skaters');
const elModeBoards = document.getElementById('mode-boards');
const elModeWorld = document.getElementById('mode-world');
const elModeHud = document.getElementById('mode-hud');
const elModeMusic = document.getElementById('mode-music');

function getBoardCatLabel(cat) {
  const m = {
    deck: tr('Decks', 'Gráficas'),
    grip: tr('Grip Tape', 'Lijas / Grip'),
    modded: tr('Modded', 'Modificadas'),
    all: tr('All', 'Todas'),
  };
  return m[cat] || cat;
}

async function switchMode(newMode) {
  if (state.mode === newMode) return;
  state.mode = newMode;
  const isNpcs = newMode === 'npcs';
  const isSkaters = newMode === 'skaters';
  const isBoards = newMode === 'boards';
  const isWorld = newMode === 'world';
  const isHud = newMode === 'hud';
  const isMusic = newMode === 'music';

  elModeNpcs.classList.toggle('active', isNpcs);
  elModeNpcs.setAttribute('aria-selected', String(isNpcs));
  if (elModeSkaters) {
    elModeSkaters.classList.toggle('active', isSkaters);
    elModeSkaters.setAttribute('aria-selected', String(isSkaters));
  }
  elModeBoards.classList.toggle('active', isBoards);
  elModeBoards.setAttribute('aria-selected', String(isBoards));
  elModeWorld.classList.toggle('active', isWorld);
  elModeWorld.setAttribute('aria-selected', String(isWorld));
  elModeHud.classList.toggle('active', isHud);
  elModeHud.setAttribute('aria-selected', String(isHud));
  elModeMusic.classList.toggle('active', isMusic);
  elModeMusic.setAttribute('aria-selected', String(isMusic));

  elSidebarNpcs.classList.toggle('hidden', !isNpcs);
  elInspectorNpcs.classList.toggle('hidden', !isNpcs);
  elSidebarBoards.classList.toggle('hidden', !isBoards);
  elInspectorBoards.classList.toggle('hidden', !isBoards);
  elViewportPanel.classList.toggle('hidden', isMusic || isHud || isWorld || isSkaters);
  elWorldWorkspace.classList.toggle('hidden', !isWorld);
  elHudWorkspace.classList.toggle('hidden', !isHud);
  elMusicWorkspace.classList.toggle('hidden', !isMusic);
  if (elSkatersWorkspace) elSkatersWorkspace.classList.toggle('hidden', !isSkaters);

  if (isSkaters) {
    await loadCustomSkaters();
  } else if (isMusic) {
    await loadMusicTracks();
  } else if (isWorld) {
    if (state.worldZones.length === 0) {
      await loadWorldZones();
    } else {
      renderWorldZones();
    }
  } else if (isHud) {
    if (state.hudSprites.length === 0) {
      await loadHudSprites();
    } else {
      renderHudGrid();
    }
  } else if (isBoards) {
    resizeViewport();
    clearGroup(customGlbGroup);
    if (state.boards.length === 0) {
      await loadBoards();
    } else {
      renderBoards();
    }
    if (!state.boardMeshData) {
      await loadBoardMesh();
    } else {
      buildBoardThreeMesh(state.boardMeshData);
    }
    const dlGlbBtn = document.getElementById('btn-download-vanilla-glb');
    if (dlGlbBtn) {
      dlGlbBtn.href = '/api/npc/skater_male__board_default_xen/vanilla.glb';
      dlGlbBtn.setAttribute('download', 'thaw_vanilla_skateboard.glb');
    }
    const targetId = state.activeBoardId || state.boards[0]?.id;
    if (targetId) selectBoard(targetId);
  } else {
    resizeViewport();
    if (state.activeNpcId) {
      await selectNpc(state.activeNpcId);
    }
  }
}

elModeNpcs.addEventListener('click', () => switchMode('npcs'));
elModeBoards.addEventListener('click', () => switchMode('boards'));
elModeWorld.addEventListener('click', () => switchMode('world'));
elModeHud.addEventListener('click', () => switchMode('hud'));
elModeMusic.addEventListener('click', () => switchMode('music'));

function updateBoardChipCounts() {
  const counts = {
    all: state.boards.length,
    deck: state.boards.filter((b) => b.kind === 'deck').length,
    grip: state.boards.filter((b) => b.kind === 'grip').length,
    modded: state.boards.filter((b) => b.overridden).length,
  };
  document.querySelectorAll('.board-chip').forEach((chip) => {
    const cat = chip.dataset.bcat;
    chip.textContent = `${getBoardCatLabel(cat)} (${counts[cat] || 0})`;
  });
}

async function loadBoards() {
  const res = await fetch('/api/boards');
  const data = await res.json();
  state.boards = data.items || [];
  if (data.deck_bottom_tex) state.deckBottomTexCsum = data.deck_bottom_tex;
  if (data.deck_top_tex) state.deckTopTexCsum = data.deck_top_tex;
  updateBoardChipCounts();
  renderBoards();
}

async function loadBoardMesh() {
  setLoading(true, 'Cargando modelo 3D de la patineta...');
  try {
    const res = await fetch('/api/boards/mesh');
    const data = await res.json();
    state.boardMeshData = data;
    buildBoardThreeMesh(data);
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Error loading 3D skateboard', 'Error cargando patineta 3D')}: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

function buildBoardThreeMesh(data) {
  buildVanillaThreeMesh(data);
  // Stand the skateboard upright so the bottom graphic faces the camera clearly
  vanillaGroup.rotation.set(Math.PI / 2, 0, 0);
  vanillaGroup.position.set(0, 0.55, 0);
  controls.target.set(0, 0.55, 0);
  camera.position.set(0, 0.65, 1.35);
  controls.update();
}

function renderBoards() {
  const q = state.boardSearchQuery.trim().toLowerCase();
  const filtered = state.boards.filter((b) => {
    if (!q) {
      if (state.boardFilterCat === 'deck' && b.kind !== 'deck') return false;
      if (state.boardFilterCat === 'grip' && b.kind !== 'grip') return false;
      if (state.boardFilterCat === 'modded' && !b.overridden) return false;
    } else {
      const hay = `${b.name} ${b.brand} ${b.id} ${b.filename}`.toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });

  elBoardList.innerHTML = '';
  if (filtered.length === 0) {
    elBoardList.innerHTML = `<p class="empty-state">${tr('No decks found.', 'No se encontraron tablas.')}</p>`;
    return;
  }

  const frag = document.createDocumentFragment();
  for (const b of filtered) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'npc-item' + (b.id === state.activeBoardId ? ' active' : '');
    btn.setAttribute('role', 'option');
    btn.setAttribute('aria-selected', String(b.id === state.activeBoardId));

    const thumbUrl = b.overridden && b.override_url ? b.override_url : b.vanilla_url;
    const badge = b.overridden
      ? '<span class="pill pill-success">Custom</span>'
      : '<span class="pill pill-muted">Vanilla</span>';

    btn.innerHTML = `
      <div class="board-item-left">
        <img class="board-item-thumb" src="${thumbUrl}" alt="" loading="lazy">
        <div>
          <span class="npc-item-name">${b.name}</span>
          <span class="npc-item-role">${b.filename}</span>
        </div>
      </div>
      ${badge}
    `;
    btn.addEventListener('click', () => selectBoard(b.id));
    frag.appendChild(btn);
  }
  elBoardList.appendChild(frag);
}

function selectBoard(boardId) {
  const b = state.boards.find((x) => x.id === boardId);
  if (!b) return;
  state.activeBoardId = boardId;
  renderBoards();

  elNpcName.textContent = b.name;
  elNpcMeta.textContent = `${b.filename} · ${b.overridden && b.override_width ? `${b.override_width}×${b.override_height} Custom` : `${b.width}×${b.height} ${b.format}`}`;
  elHeightBadge.classList.add('hidden');

  const activeUrl = (b.overridden && b.override_url ? b.override_url : b.vanilla_url) + '?t=' + Date.now();
  document.getElementById('board-art-img').src = activeUrl;
  document.getElementById('board-art-title').textContent = b.name;
  document.getElementById('board-art-sub').textContent = `${b.brand} · ${b.filename}`;

  const statusEl = document.getElementById('board-art-status');
  statusEl.textContent = b.overridden ? `${tr('Modded', 'Modificada')} (${b.override_width}×${b.override_height})` : `Vanilla (${b.width}×${b.height})`;
  statusEl.className = 'pill ' + (b.overridden ? 'pill-success' : 'pill-muted');

  const dlBtn = document.getElementById('btn-download-board-vanilla');
  dlBtn.href = `${b.vanilla_url}?download=1`;
  document.getElementById('btn-restore-board').classList.toggle('hidden', !b.overridden);

  // Apply this board's texture live onto the 3D skateboard!
  const targetCsum = b.kind === 'grip' ? state.deckTopTexCsum : state.deckBottomTexCsum;
  const mats = vanillaMaterialsByTex.get(targetCsum) || [];
  const tex = loadThreeTexture(b.overridden && b.override_url ? b.override_url : b.vanilla_url);
  for (const m of mats) {
    if (m.map) m.map.dispose();
    m.map = tex;
    m.needsUpdate = true;
  }

  // Rotate board to show bottom graphic (deck) or top grip tape (grip)
  if (b.kind === 'grip') {
    vanillaGroup.rotation.set(-Math.PI / 2, 0, Math.PI);
  } else {
    vanillaGroup.rotation.set(Math.PI / 2, 0, 0);
  }
}

async function uploadBoardGraphic(file) {
  if (!state.activeBoardId) return;
  const resStr = document.getElementById('select-board-res').value || '256x512';
  const [w, h] = resStr.split('x');
  setLoading(true, `Codificando ${file.name} a ${w}×${h} .img.xen...`);
  try {
    const res = await fetch(
      `/api/boards/override/${encodeURIComponent(state.activeBoardId)}?w=${w}&h=${h}&fmt=auto`,
      { method: 'POST', body: await file.arrayBuffer() }
    );
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error guardando gráfica');
    await loadBoards();
    selectBoard(state.activeBoardId);
    showToast(`${tr('Graphic applied to', 'Gráfica aplicada en')} ${out.filename} (${out.width}×${out.height} ${out.format})`);
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  } finally {
    setLoading(false);
  }
}

document.querySelectorAll('.board-chip').forEach((chip) => {
  chip.addEventListener('click', () => {
    document.querySelectorAll('.board-chip').forEach((c) => c.classList.remove('active'));
    chip.classList.add('active');
    state.boardFilterCat = chip.dataset.bcat;
    renderBoards();
  });
});

elBoardSearch.addEventListener('input', (e) => {
  state.boardSearchQuery = e.target.value;
  renderBoards();
});

const boardDropzone = document.getElementById('board-dropzone');
const boardFileInput = document.getElementById('board-file-input');
boardDropzone.addEventListener('click', () => boardFileInput.click());
boardDropzone.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' || e.key === ' ') {
    e.preventDefault();
    boardFileInput.click();
  }
});
boardDropzone.addEventListener('dragover', (e) => {
  e.preventDefault();
  boardDropzone.classList.add('drag-over');
});
boardDropzone.addEventListener('dragleave', () => boardDropzone.classList.remove('drag-over'));
boardDropzone.addEventListener('drop', (e) => {
  e.preventDefault();
  boardDropzone.classList.remove('drag-over');
  const f = e.dataTransfer?.files?.[0];
  if (f) uploadBoardGraphic(f);
});
boardFileInput.addEventListener('change', (e) => {
  if (e.target.files?.[0]) {
    uploadBoardGraphic(e.target.files[0]);
    e.target.value = '';
  }
});

document.getElementById('btn-restore-board').addEventListener('click', async () => {
  if (!state.activeBoardId) return;
  setLoading(true, 'Restaurando tabla vanilla...');
  try {
    await fetch(`/api/boards/override/${encodeURIComponent(state.activeBoardId)}`, { method: 'DELETE' });
    await loadBoards();
    selectBoard(state.activeBoardId);
    showToast(tr('Deck restored to vanilla', 'Tabla restaurada a vanilla'));
  } finally {
    setLoading(false);
  }
});

document.getElementById('btn-restore-all-boards').addEventListener('click', async () => {
  if (!confirm(tr('Restore ALL skateboard graphics back to vanilla?', '¿Restaurar TODAS las gráficas de skate a su estado vanilla?'))) return;
  setLoading(true, 'Restaurando todas las tablas...');
  try {
    await fetch('/api/boards/restore-all', { method: 'POST' });
    await loadBoards();
    if (state.activeBoardId) selectBoard(state.activeBoardId);
    showToast(tr('All decks restored to vanilla', 'Todas las tablas fueron restauradas a vanilla'));
  } finally {
    setLoading(false);
  }
});

// Tabs
document.querySelectorAll('.tab-btn').forEach((btn) => {
  btn.addEventListener('click', () => {
    const isTex = btn.id === 'tab-textures';
    state.activeTab = isTex ? 'textures' : 'model';
    document.querySelectorAll('.tab-btn').forEach((b) => {
      const sel = b === btn;
      b.classList.toggle('active', sel);
      b.setAttribute('aria-selected', String(sel));
    });
    document.getElementById('panel-textures').hidden = !isTex;
    document.getElementById('panel-textures').classList.toggle('active', isTex);
    document.getElementById('panel-model').hidden = isTex;
    document.getElementById('panel-model').classList.toggle('active', !isTex);
  });
});

// Category filters & search
document.querySelectorAll('.chip').forEach((chip) => {
  chip.addEventListener('click', () => {
    document.querySelectorAll('.chip').forEach((c) => c.classList.remove('active'));
    chip.classList.add('active');
    state.filterCat = chip.dataset.cat;
    renderCatalog();
  });
});
elSearch.addEventListener('input', (e) => {
  state.searchQuery = e.target.value;
  renderCatalog();
});

// Viewport toolbar
document.getElementById('btn-toggle-wireframe').addEventListener('click', (e) => {
  state.wireframe = !state.wireframe;
  e.currentTarget.classList.toggle('active', state.wireframe);
  e.currentTarget.setAttribute('aria-pressed', String(state.wireframe));
  updateVanillaSilhouetteState();
  customGlbGroup.traverse((c) => {
    if (c.isMesh && c.material) c.material.wireframe = state.wireframe;
  });
});

document.getElementById('btn-toggle-silhouette').addEventListener('click', (e) => {
  state.showSilhouette = !state.showSilhouette;
  e.currentTarget.classList.toggle('active', state.showSilhouette);
  e.currentTarget.setAttribute('aria-pressed', String(state.showSilhouette));
  updateVanillaSilhouetteState();
});

document.getElementById('btn-toggle-spin').addEventListener('click', (e) => {
  state.autoSpin = !state.autoSpin;
  e.currentTarget.classList.toggle('active', state.autoSpin);
  e.currentTarget.setAttribute('aria-pressed', String(state.autoSpin));
});

document.getElementById('btn-reset-cam').addEventListener('click', () => {
  frameObject(state.activeNpcData?.height_m || 1.7);
});

// ============================================================================
// Music Soundtrack Manager
// ============================================================================
const elMusicList = document.getElementById('music-track-list');
const elMusicSearch = document.getElementById('search-music');
const elMusicSlotStats = document.getElementById('music-slot-stats');
const elMusicSizeStats = document.getElementById('music-size-stats');
const elMusicProgressFill = document.getElementById('music-progress-fill');
const elMusicFilterCount = document.getElementById('music-filter-count');
const elMusicDropzone = document.getElementById('music-dropzone');
const elMusicFileInput = document.getElementById('music-file-input');
const elMusicDropTitle = document.getElementById('music-dropzone-title');
const elMusicAudio = document.getElementById('music-audio');
const elMusicNowSlot = document.getElementById('music-now-slot');
const elMusicNowTitle = document.getElementById('music-now-title');
const elMusicNowArtist = document.getElementById('music-now-artist');

function escapeHtml(str) {
  return String(str ?? '')
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;');
}

async function loadMusicTracks() {
  try {
    const res = await fetch('/api/music');
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || 'Error cargando música');
    state.musicTracks = data.tracks || [];
    state.musicStats = {
      count: data.count || 0,
      vanilla_tracks: data.vanilla_tracks || 63,
      max_custom_slots: data.max_custom_slots || 449,
      max_total_tracks: data.max_total_tracks || 512,
      total_size_mb: data.total_size_mb || 0,
    };
    renderMusicTracks();
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Error loading tracks', 'Error cargando canciones')}: ${ex.message}`);
  }
}

function renderMusicTracks() {
  const s = state.musicStats;
  const totalWithVanilla = s.count + s.vanilla_tracks;
  elMusicSlotStats.textContent = `${s.count} / ${s.max_custom_slots} custom · ${s.vanilla_tracks} ${tr('original', 'originales')} (${totalWithVanilla} / ${s.max_total_tracks} total)`;
  elMusicSizeStats.textContent = `${s.total_size_mb.toFixed(1)} MB`;
  const pct = Math.min(100, (s.count / Math.max(1, s.max_custom_slots)) * 100);
  elMusicProgressFill.style.width = `${pct.toFixed(1)}%`;

  const q = state.musicSearchQuery.trim().toLowerCase();
  const filtered = state.musicTracks.filter((t) => {
    if (!q) return true;
    const hay = `${t.artist} ${t.title} ${t.filename} ${t.slot_label} ${t.ext}`.toLowerCase();
    return hay.includes(q);
  });

  elMusicFilterCount.textContent = q ? `${filtered.length} ${tr('of', 'de')} ${s.count} ${tr('tracks', 'canciones')}` : `${s.count} ${tr('tracks', 'canciones')}`;

  elMusicList.innerHTML = '';
  if (filtered.length === 0) {
    elMusicList.innerHTML = `<p class="empty-state">${q ? tr('No tracks match your search.', 'No hay canciones que coincidan con la búsqueda.') : tr('No custom tracks yet. Drop .mp3, .ogg or .flac files above.', 'Todavía no tenés canciones custom. Arrastrá archivos .mp3, .ogg o .flac arriba.')}</p>`;
    return;
  }

  const frag = document.createDocumentFragment();
  for (const t of filtered) {
    const isPlaying = state.playingFilename === t.filename && !elMusicAudio.paused;
    const row = document.createElement('div');
    row.className = 'music-track-row' + (state.playingFilename === t.filename ? ' playing' : '');
    row.setAttribute('role', 'listitem');

    const slotClass = t.slot !== null ? 'pill-info' : 'pill-success';
    row.innerHTML = `
      <button type="button" class="music-play-btn" title="${tr('Play / Pause', 'Reproducir / Pausar')}">${isPlaying ? '❚❚' : '▶'}</button>
      <span class="pill ${slotClass}" style="text-align:center;">${escapeHtml(t.slot_label)}</span>
      <div class="music-track-info">
        <span class="music-track-title">${escapeHtml(t.title)}</span>
        <span class="music-track-sub">${escapeHtml(t.artist)} · ${escapeHtml(t.filename)}</span>
      </div>
      <span class="pill pill-muted" style="text-align:center;text-transform:uppercase;">${escapeHtml(t.ext)}</span>
      <span class="music-track-num">${escapeHtml(t.duration_str)}</span>
      <span class="music-track-num">${t.size_mb.toFixed(1)} MB</span>
      <button type="button" class="btn btn-danger-outline btn-sm music-del-btn">${tr('Delete', 'Eliminar')}</button>
    `;

    row.querySelector('.music-play-btn').addEventListener('click', () => togglePlayTrack(t));
    row.querySelector('.music-del-btn').addEventListener('click', () => deleteMusicTrack(t));
    frag.appendChild(row);
  }
  elMusicList.appendChild(frag);
}

function togglePlayTrack(track) {
  if (state.playingFilename === track.filename) {
    if (elMusicAudio.paused) {
      elMusicAudio.play();
    } else {
      elMusicAudio.pause();
    }
    renderMusicTracks();
    return;
  }
  state.playingFilename = track.filename;
  elMusicNowSlot.textContent = track.slot_label;
  elMusicNowTitle.textContent = track.title;
  elMusicNowArtist.textContent = `${track.artist} · ${track.filename}`;
  elMusicAudio.src = track.audio_url;
  elMusicAudio.play().catch((err) => showToast(`${tr('Could not play audio', 'No se pudo reproducir')}: ${err.message}`));
  renderMusicTracks();
}

elMusicAudio.addEventListener('play', () => renderMusicTracks());
elMusicAudio.addEventListener('pause', () => renderMusicTracks());
elMusicAudio.addEventListener('ended', () => {
  const idx = state.musicTracks.findIndex((t) => t.filename === state.playingFilename);
  if (idx >= 0 && idx + 1 < state.musicTracks.length) {
    togglePlayTrack(state.musicTracks[idx + 1]);
  } else {
    renderMusicTracks();
  }
});

async function uploadMusicFiles(fileList) {
  const files = Array.from(fileList || []);
  if (files.length === 0) return;

  let okCount = 0;
  let errCount = 0;
  let lastErr = '';

  for (let i = 0; i < files.length; i++) {
    const file = files[i];
    elMusicDropTitle.textContent = `${tr('Uploading', 'Subiendo')} ${i + 1} / ${files.length}: ${file.name}...`;
    try {
      const res = await fetch(`/api/music/upload?filename=${encodeURIComponent(file.name)}`, {
        method: 'POST',
        body: await file.arrayBuffer(),
      });
      const out = await res.json();
      if (!res.ok) throw new Error(out.error || 'Error subiendo archivo');
      okCount++;
    } catch (ex) {
      errCount++;
      lastErr = `${file.name}: ${ex.message}`;
    }
  }

  elMusicDropTitle.textContent = tr('Drop your .mp3 / .ogg / .flac / .wav files here', 'Arrastrá tus archivos .mp3 / .ogg / .flac / .wav acá');
  await loadMusicTracks();

  if (errCount === 0) {
    showToast(`${okCount} ${okCount === 1 ? tr('track added', 'canción agregada') : tr('tracks added', 'canciones agregadas')} ${tr('to', 'a')} mods/music/`);
  } else {
    showToast(`${tr('Uploaded', 'Subidas')}: ${okCount} · ${tr('Errors', 'Errores')}: ${errCount} (${lastErr})`);
  }
}

async function deleteMusicTrack(track) {
  if (!confirm(tr(`Delete "${track.title}" (${track.filename}) from mods/music/?`, `¿Eliminar "${track.title}" (${track.filename}) de mods/music/?`))) return;
  try {
    const res = await fetch(`/api/music/file/${encodeURIComponent(track.filename)}`, { method: 'DELETE' });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error eliminando canción');
    if (state.playingFilename === track.filename) {
      elMusicAudio.pause();
      elMusicAudio.removeAttribute('src');
      elMusicAudio.load();
      state.playingFilename = null;
      elMusicNowSlot.textContent = '--';
      elMusicNowTitle.textContent = tr('No track selected', 'Ninguna canción seleccionada');
      elMusicNowArtist.textContent = tr('Click ▶ to listen to a preview', 'Hacé clic en ▶ para escuchar una vista previa');
    }
    await loadMusicTracks();
    showToast(`${tr('Deleted', 'Eliminada')}: ${track.filename}`);
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  }
}

elMusicSearch.addEventListener('input', (e) => {
  state.musicSearchQuery = e.target.value;
  renderMusicTracks();
});

elMusicDropzone.addEventListener('click', () => elMusicFileInput.click());
elMusicDropzone.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' || e.key === ' ') {
    e.preventDefault();
    elMusicFileInput.click();
  }
});
elMusicDropzone.addEventListener('dragover', (e) => {
  e.preventDefault();
  elMusicDropzone.classList.add('drag-over');
});
elMusicDropzone.addEventListener('dragleave', () => elMusicDropzone.classList.remove('drag-over'));
elMusicDropzone.addEventListener('drop', (e) => {
  e.preventDefault();
  elMusicDropzone.classList.remove('drag-over');
  if (e.dataTransfer?.files?.length) uploadMusicFiles(e.dataTransfer.files);
});
elMusicFileInput.addEventListener('change', (e) => {
  if (e.target.files?.length) {
    uploadMusicFiles(e.target.files);
    e.target.value = '';
  }
});

// ============================================================================
// HUD / UI Texture Manager
// ============================================================================
const elHudGrid = document.getElementById('hud-grid');
const elHudSearch = document.getElementById('search-hud');
const elHudStatsPill = document.getElementById('hud-stats-pill');

function getHudCatLabel(cat) {
  const m = {
    hud: tr('Gameplay HUD', 'HUD Gameplay'),
    polaroids: tr('Polaroids / Map', 'Polaroids / Mapa'),
    menus: tr('Menus / Frames', 'Menús / Marcos'),
    modded: tr('Modded', 'Modificadas'),
    all: tr('All', 'Todas'),
  };
  return m[cat] || cat;
}

function updateHudChipCounts() {
  const counts = {
    all: state.hudSprites.length,
    hud: state.hudSprites.filter((s) => s.category === 'hud').length,
    polaroids: state.hudSprites.filter((s) => s.category === 'polaroids').length,
    menus: state.hudSprites.filter((s) => s.category === 'menus').length,
    modded: state.hudSprites.filter((s) => s.overridden).length,
  };
  document.querySelectorAll('.hud-chip').forEach((chip) => {
    const cat = chip.dataset.hcat;
    chip.textContent = `${getHudCatLabel(cat)} (${counts[cat] || 0})`;
  });
  elHudStatsPill.textContent = `${counts.all} sprites · ${counts.modded} ${tr('modded', 'modificados')}`;
}

async function loadHudSprites() {
  try {
    const res = await fetch('/api/hud');
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || 'Error cargando HUD');
    state.hudSprites = data.items || [];
    updateHudChipCounts();
    renderHudGrid();
    const targetId = state.activeHudId || state.hudSprites[0]?.id;
    if (targetId) selectHudSprite(targetId);
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Error loading HUD', 'Error cargando HUD')}: ${ex.message}`);
  }
}

function renderHudGrid() {
  const q = state.hudSearchQuery.trim().toLowerCase();
  const filtered = state.hudSprites.filter((s) => {
    if (!q) {
      if (state.hudFilterCat === 'modded' && !s.overridden) return false;
      if (state.hudFilterCat !== 'all' && state.hudFilterCat !== 'modded' && s.category !== state.hudFilterCat) return false;
    } else {
      const hay = `${s.name} ${s.raw_name} ${s.name_key} ${s.group}`.toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });

  elHudGrid.innerHTML = '';
  if (filtered.length === 0) {
    elHudGrid.innerHTML = `<p class="empty-state">${tr('No HUD sprites found.', 'No se encontraron sprites del HUD.')}</p>`;
    return;
  }

  const frag = document.createDocumentFragment();
  for (const s of filtered) {
    const card = document.createElement('button');
    card.type = 'button';
    card.className = 'hud-card' + (s.id === state.activeHudId ? ' active' : '') + (s.overridden ? ' overridden' : '');
    card.setAttribute('role', 'option');
    card.setAttribute('aria-selected', String(s.id === state.activeHudId));

    const imgUrl = (s.overridden && s.override_url ? s.override_url : s.vanilla_url) + '?t=' + Date.now();
    const badge = s.overridden
      ? '<span class="pill pill-success">Custom</span>'
      : `<span>${s.width}×${s.height}</span>`;

    card.innerHTML = `
      <div class="hud-card-thumb"><img src="${imgUrl}" alt="" loading="lazy"></div>
      <span class="hud-card-name" title="${escapeHtml(s.raw_name)}">${escapeHtml(s.name)}</span>
      <div class="hud-card-meta">
        <span>${escapeHtml(s.raw_name)}</span>
        ${badge}
      </div>
    `;
    card.addEventListener('click', () => selectHudSprite(s.id));
    card.addEventListener('dragover', (e) => { e.preventDefault(); card.classList.add('active'); });
    card.addEventListener('dragleave', () => { if (s.id !== state.activeHudId) card.classList.remove('active'); });
    card.addEventListener('drop', (e) => {
      e.preventDefault();
      const f = e.dataTransfer?.files?.[0];
      if (f) {
        selectHudSprite(s.id);
        uploadHudOverride(s.id, f);
      }
    });
    frag.appendChild(card);
  }
  elHudGrid.appendChild(frag);
}

function selectHudSprite(spriteId) {
  const s = state.hudSprites.find((x) => x.id === spriteId);
  if (!s) return;
  state.activeHudId = spriteId;
  renderHudGrid();

  const imgUrl = (s.overridden && s.override_url ? s.override_url : s.vanilla_url) + '?t=' + Date.now();
  document.getElementById('hud-detail-img').src = imgUrl;
  document.getElementById('hud-detail-title').textContent = s.name;
  document.getElementById('hud-detail-sub').textContent = `${s.raw_name} · ${s.width}×${s.height} ${s.format} · ${s.group}`;

  const statusEl = document.getElementById('hud-detail-status');
  statusEl.textContent = s.overridden ? tr('Modded (Custom)', 'Modificado (Custom)') : 'Original (Vanilla)';
  statusEl.className = 'pill ' + (s.overridden ? 'pill-success' : 'pill-muted');

  const dlBtn = document.getElementById('btn-download-hud-vanilla');
  dlBtn.href = `${s.vanilla_url}?download=1`;
  dlBtn.setAttribute('download', `thaw_hud_${s.raw_name}.png`);
  document.getElementById('btn-restore-hud').classList.toggle('hidden', !s.overridden);
}

async function uploadHudOverride(spriteId, file) {
  if (!spriteId || !file) return;
  showToast(`${tr('Updating HUD sprite', 'Actualizando sprite HUD')} (${file.name})...`);
  try {
    const res = await fetch(`/api/hud/override/${encodeURIComponent(spriteId)}`, {
      method: 'POST',
      body: await file.arrayBuffer(),
    });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error guardando textura HUD');
    await loadHudSprites();
    selectHudSprite(spriteId);
    showToast(`HUD "${out.raw_name}" ${tr('updated', 'actualizado')} (${out.width}×${out.height} ${out.format})`);
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  }
}

document.querySelectorAll('.hud-chip').forEach((chip) => {
  chip.addEventListener('click', () => {
    document.querySelectorAll('.hud-chip').forEach((c) => c.classList.remove('active'));
    chip.classList.add('active');
    state.hudFilterCat = chip.dataset.hcat;
    const packCat = ['hud', 'polaroids', 'menus'].includes(state.hudFilterCat) ? state.hudFilterCat : 'all';
    const dlPack = document.getElementById('btn-download-hud-pack');
    if (dlPack) {
      dlPack.href = `/api/hud/pack/${encodeURIComponent(packCat)}.zip`;
      dlPack.setAttribute('download', `thaw_hud_pack_${packCat}.zip`);
    }
    renderHudGrid();
  });
});

// HUD Pack (.zip) upload
const btnUploadHudPack = document.getElementById('btn-upload-hud-pack');
const hudPackInput = document.getElementById('hud-pack-input');
btnUploadHudPack.addEventListener('click', () => hudPackInput.click());
hudPackInput.addEventListener('change', async (e) => {
  const f = e.target.files?.[0];
  e.target.value = '';
  if (!f) return;
  const packCat = ['hud', 'polaroids', 'menus'].includes(state.hudFilterCat) ? state.hudFilterCat : 'all';
  showToast(`${tr('Validating & installing HUD pack', 'Validando e instalando pack HUD')} (${packCat})...`);
  try {
    const res = await fetch(`/api/hud/pack/${encodeURIComponent(packCat)}`, {
      method: 'POST',
      body: await f.arrayBuffer(),
    });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error instalando pack HUD');
    await loadHudSprites();
    showToast(`${tr('HUD pack installed', 'Pack HUD instalado')} (${out.installed} ${tr('sprites updated', 'sprites actualizados')})`);
  } catch (ex) {
    alert(ex.message);
    showToast(tr('HUD pack rejected (check filenames/contents)', 'Pack HUD rechazado (revisá nombres/archivos)'));
  }
});

elHudSearch.addEventListener('input', (e) => {
  state.hudSearchQuery = e.target.value;
  renderHudGrid();
});

const hudDropzone = document.getElementById('hud-dropzone');
const hudFileInput = document.getElementById('hud-file-input');
hudDropzone.addEventListener('click', () => hudFileInput.click());
hudDropzone.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); hudFileInput.click(); }
});
hudDropzone.addEventListener('dragover', (e) => { e.preventDefault(); hudDropzone.classList.add('drag-over'); });
hudDropzone.addEventListener('dragleave', () => hudDropzone.classList.remove('drag-over'));
hudDropzone.addEventListener('drop', (e) => {
  e.preventDefault();
  hudDropzone.classList.remove('drag-over');
  const f = e.dataTransfer?.files?.[0];
  if (f && state.activeHudId) uploadHudOverride(state.activeHudId, f);
});
hudFileInput.addEventListener('change', (e) => {
  if (e.target.files?.[0] && state.activeHudId) {
    uploadHudOverride(state.activeHudId, e.target.files[0]);
    e.target.value = '';
  }
});

document.getElementById('btn-restore-hud').addEventListener('click', async () => {
  if (!state.activeHudId) return;
  try {
    await fetch(`/api/hud/override/${encodeURIComponent(state.activeHudId)}`, { method: 'DELETE' });
    await loadHudSprites();
    selectHudSprite(state.activeHudId);
    showToast(tr('HUD sprite restored to vanilla', 'Sprite HUD restaurado a vanilla'));
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  }
});

document.getElementById('btn-restore-all-hud').addEventListener('click', async () => {
  if (!confirm(tr('Restore ALL HUD textures back to vanilla?', '¿Restaurar TODAS las texturas del HUD a su estado vanilla?'))) return;
  try {
    await fetch('/api/hud/restore-all', { method: 'POST' });
    await loadHudSprites();
    showToast(tr('All HUD textures restored to vanilla', 'Todo el HUD fue restaurado a vanilla'));
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  }
});

// ============================================================================
// World & Vehicles Texture Manager (Single + Full Pack .zip)
// ============================================================================
const elWorldZoneList = document.getElementById('world-zone-list');
const elWorldZoneTitle = document.getElementById('world-zone-title');
const elWorldStatsPill = document.getElementById('world-stats-pill');
const elWorldGrid = document.getElementById('world-grid');
const elWorldSearch = document.getElementById('search-world');
const elWorldLoadMoreWrap = document.getElementById('world-load-more-wrap');

function getWorldCatLabel(cat) {
  const m = {
    all: tr('All', 'Todas'),
    vehicle: tr('Vehicles / Props', 'Autos / Props'),
    world: tr('World', 'Mundo'),
    modded: tr('Modded', 'Modificadas'),
  };
  return m[cat] || cat;
}

async function loadWorldZones() {
  try {
    const res = await fetch('/api/world/zones');
    const data = await res.json();
    state.worldZones = data.zones || [];
    renderWorldZones();
    const target = state.activeWorldZoneId || state.worldZones[0]?.id;
    if (target) await selectWorldZone(target);
  } catch (ex) {
    console.error(ex);
    showToast(`${tr('Error loading zones', 'Error cargando zonas')}: ${ex.message}`);
  }
}

function renderWorldZones() {
  elWorldZoneList.innerHTML = '';
  const frag = document.createDocumentFragment();
  for (const z of state.worldZones) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'npc-item' + (z.id === state.activeWorldZoneId ? ' active' : '');
    btn.setAttribute('role', 'option');
    btn.setAttribute('aria-selected', String(z.id === state.activeWorldZoneId));
    btn.innerHTML = `
      <div>
        <span class="npc-item-name">${escapeHtml(z.name)}</span>
        <span class="npc-item-role">${escapeHtml(z.id)} · ${z.count} texturas</span>
      </div>
      <span class="pill ${z.kind === 'vehicles' ? 'pill-info' : 'pill-muted'}">${z.kind === 'vehicles' ? 'Autos' : 'Zona'}</span>
    `;
    btn.addEventListener('click', () => selectWorldZone(z.id));
    frag.appendChild(btn);
  }
  elWorldZoneList.appendChild(frag);
}

async function selectWorldZone(zoneId) {
  state.activeWorldZoneId = zoneId;
  state.worldDisplayLimit = 120;
  state.activeWorldTexCsum = null;
  renderWorldZones();

  elWorldGrid.innerHTML = `<p class="empty-state">${tr('Loading zone textures...', 'Cargando texturas de la zona...')}</p>`;
  elWorldLoadMoreWrap.classList.add('hidden');

  const dlPack = document.getElementById('btn-download-world-pack');
  dlPack.href = `/api/world/pack/${encodeURIComponent(zoneId)}.zip`;
  dlPack.setAttribute('download', `thaw_pack_${zoneId.toLowerCase()}.zip`);

  try {
    const res = await fetch(`/api/world/zone/${encodeURIComponent(zoneId)}`);
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || 'Error cargando zona');
    state.worldTextures = data.items || [];
    elWorldZoneTitle.textContent = data.zone_name || zoneId;
    elWorldStatsPill.textContent = `${data.count} ${tr('textures', 'texturas')} · ${data.modded} ${tr('modded', 'modificadas')}`;
    updateWorldChipCounts();
    renderWorldGrid();
    if (state.worldTextures[0]) selectWorldTexture(state.worldTextures[0].checksum);
  } catch (ex) {
    console.error(ex);
    showToast(`Error: ${ex.message}`);
  }
}

function updateWorldChipCounts() {
  const counts = {
    all: state.worldTextures.length,
    vehicle: state.worldTextures.filter((t) => t.kind === 'vehicle').length,
    world: state.worldTextures.filter((t) => t.kind === 'world').length,
    modded: state.worldTextures.filter((t) => t.overridden).length,
  };
  document.querySelectorAll('.world-chip').forEach((chip) => {
    const cat = chip.dataset.wcat;
    chip.textContent = `${getWorldCatLabel(cat)} (${counts[cat] || 0})`;
  });
}

function renderWorldGrid() {
  const q = state.worldSearchQuery.trim().toLowerCase();
  const filtered = state.worldTextures.filter((t) => {
    if (!q) {
      if (state.worldFilterCat === 'vehicle' && t.kind !== 'vehicle') return false;
      if (state.worldFilterCat === 'world' && t.kind !== 'world') return false;
      if (state.worldFilterCat === 'modded' && !t.overridden) return false;
    } else {
      const hay = `${t.checksum} ${t.filename} ${t.width}x${t.height} ${t.format} ${t.kind}`.toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });

  elWorldGrid.innerHTML = '';
  if (filtered.length === 0) {
    elWorldGrid.innerHTML = `<p class="empty-state">${tr('No textures found.', 'No se encontraron texturas.')}</p>`;
    elWorldLoadMoreWrap.classList.add('hidden');
    return;
  }

  const slice = filtered.slice(0, state.worldDisplayLimit);
  const frag = document.createDocumentFragment();
  for (const t of slice) {
    const card = document.createElement('button');
    card.type = 'button';
    card.className = 'hud-card' + (t.checksum === state.activeWorldTexCsum ? ' active' : '') + (t.overridden ? ' overridden' : '');
    card.setAttribute('role', 'option');
    card.setAttribute('aria-selected', String(t.checksum === state.activeWorldTexCsum));

    const imgUrl = (t.overridden && t.override_url ? t.override_url : t.vanilla_url) + '?t=' + Date.now();
    const badge = t.overridden
      ? '<span class="pill pill-success">Custom</span>'
      : `<span>${t.width}×${t.height}</span>`;

    card.innerHTML = `
      <div class="hud-card-thumb"><img src="${imgUrl}" alt="" loading="lazy"></div>
      <span class="hud-card-name" title="${escapeHtml(t.filename)}">${escapeHtml(t.filename)}</span>
      <div class="hud-card-meta">
        <span>${t.kind === 'vehicle' ? 'Auto/Prop' : 'Mundo'} · ${escapeHtml(t.format)}</span>
        ${badge}
      </div>
    `;
    card.addEventListener('click', () => selectWorldTexture(t.checksum));
    card.addEventListener('dragover', (e) => { e.preventDefault(); card.classList.add('active'); });
    card.addEventListener('dragleave', () => { if (t.checksum !== state.activeWorldTexCsum) card.classList.remove('active'); });
    card.addEventListener('drop', (e) => {
      e.preventDefault();
      const f = e.dataTransfer?.files?.[0];
      if (f) {
        selectWorldTexture(t.checksum);
        uploadSingleWorldTexture(t.checksum, f);
      }
    });
    frag.appendChild(card);
  }
  elWorldGrid.appendChild(frag);

  const remaining = filtered.length - slice.length;
  if (remaining > 0) {
    elWorldLoadMoreWrap.classList.remove('hidden');
    document.getElementById('btn-world-load-more').textContent = `${tr('Load more', 'Cargar más')} (${remaining} ${tr('remaining', 'restantes')})...`;
  } else {
    elWorldLoadMoreWrap.classList.add('hidden');
  }
}

function selectWorldTexture(csum) {
  const t = state.worldTextures.find((x) => x.checksum === csum);
  if (!t) return;
  state.activeWorldTexCsum = csum;
  renderWorldGrid();

  const imgUrl = (t.overridden && t.override_url ? t.override_url : t.vanilla_url) + '?t=' + Date.now();
  document.getElementById('world-detail-img').src = imgUrl;
  document.getElementById('world-detail-title').textContent = t.filename;
  document.getElementById('world-detail-sub').textContent = `${t.width}×${t.height} ${t.format} · ${t.kind === 'vehicle' ? tr('Vehicle / Prop', 'Auto / Prop') : tr('World', 'Mundo')}`;

  const statusEl = document.getElementById('world-detail-status');
  statusEl.textContent = t.overridden ? tr('Modded (HD .hptex)', 'Modificada (HD .hptex)') : 'Original (Vanilla)';
  statusEl.className = 'pill ' + (t.overridden ? 'pill-success' : 'pill-muted');

  const dlBtn = document.getElementById('btn-download-world-vanilla');
  dlBtn.href = `${t.vanilla_url}?download=1`;
  dlBtn.setAttribute('download', t.filename);
  document.getElementById('btn-restore-world-tex').classList.toggle('hidden', !t.overridden);
}

async function uploadSingleWorldTexture(csum, file) {
  if (!csum || !file) return;
  showToast(`${tr('Encoding', 'Codificando')} ${file.name} -> ${csum}.hptex...`);
  try {
    const res = await fetch(`/api/texture/override/${encodeURIComponent(csum)}`, {
      method: 'POST',
      body: await file.arrayBuffer(),
    });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error subiendo textura');
    await selectWorldZone(state.activeWorldZoneId);
    selectWorldTexture(csum);
    showToast(`${tr('Texture', 'Textura')} ${csum} ${tr('replaced', 'reemplazada')} (${out.width}×${out.height} ${out.format})`);
  } catch (ex) {
    showToast(`Error: ${ex.message}`);
  }
}

document.querySelectorAll('.world-chip').forEach((chip) => {
  chip.addEventListener('click', () => {
    document.querySelectorAll('.world-chip').forEach((c) => c.classList.remove('active'));
    chip.classList.add('active');
    state.worldFilterCat = chip.dataset.wcat;
    state.worldDisplayLimit = 120;
    renderWorldGrid();
  });
});

elWorldSearch.addEventListener('input', (e) => {
  state.worldSearchQuery = e.target.value;
  state.worldDisplayLimit = 120;
  renderWorldGrid();
});

document.getElementById('btn-world-load-more').addEventListener('click', () => {
  state.worldDisplayLimit += 120;
  renderWorldGrid();
});

const worldDropzone = document.getElementById('world-dropzone');
const worldFileInput = document.getElementById('world-file-input');
worldDropzone.addEventListener('click', () => worldFileInput.click());
worldDropzone.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); worldFileInput.click(); }
});
worldDropzone.addEventListener('dragover', (e) => { e.preventDefault(); worldDropzone.classList.add('drag-over'); });
worldDropzone.addEventListener('dragleave', () => worldDropzone.classList.remove('drag-over'));
worldDropzone.addEventListener('drop', (e) => {
  e.preventDefault();
  worldDropzone.classList.remove('drag-over');
  const f = e.dataTransfer?.files?.[0];
  if (f && state.activeWorldTexCsum) uploadSingleWorldTexture(state.activeWorldTexCsum, f);
});
worldFileInput.addEventListener('change', (e) => {
  if (e.target.files?.[0] && state.activeWorldTexCsum) {
    uploadSingleWorldTexture(state.activeWorldTexCsum, e.target.files[0]);
    e.target.value = '';
  }
});

document.getElementById('btn-restore-world-tex').addEventListener('click', async () => {
  if (!state.activeWorldTexCsum) return;
  const csum = state.activeWorldTexCsum;
  await fetch(`/api/texture/override/${encodeURIComponent(csum)}`, { method: 'DELETE' });
  await selectWorldZone(state.activeWorldZoneId);
  selectWorldTexture(csum);
  showToast(`${tr('Texture', 'Textura')} ${csum} ${tr('restored to vanilla', 'restaurada a vanilla')}`);
});

document.getElementById('btn-restore-world-zone').addEventListener('click', async () => {
  if (!state.activeWorldZoneId) return;
  if (!confirm(tr(`Restore ALL modded textures in ${state.activeWorldZoneId} back to vanilla?`, `¿Restaurar TODAS las texturas modificadas de ${state.activeWorldZoneId} a vanilla?`))) return;
  const res = await fetch(`/api/world/zone/${encodeURIComponent(state.activeWorldZoneId)}/restore`, { method: 'POST' });
  const out = await res.json();
  await selectWorldZone(state.activeWorldZoneId);
  showToast(`${tr('Zone restored', 'Zona restaurada')} (${out.removed || 0} ${tr('textures reverted to vanilla', 'texturas devueltas a vanilla')})`);
});

const btnUploadWorldPack = document.getElementById('btn-upload-world-pack');
const worldPackInput = document.getElementById('world-pack-input');
btnUploadWorldPack.addEventListener('click', () => worldPackInput.click());
worldPackInput.addEventListener('change', async (e) => {
  const f = e.target.files?.[0];
  e.target.value = '';
  if (!f || !state.activeWorldZoneId) return;
  showToast(`${tr('Validating & installing pack for', 'Validando e instalando pack de')} ${state.activeWorldZoneId}...`);
  try {
    const res = await fetch(`/api/world/pack/${encodeURIComponent(state.activeWorldZoneId)}`, {
      method: 'POST',
      body: await f.arrayBuffer(),
    });
    const out = await res.json();
    if (!res.ok) throw new Error(out.error || 'Error instalando pack');
    await selectWorldZone(state.activeWorldZoneId);
    showToast(`${tr('Pack installed', 'Pack instalado')}: ${out.installed} ${tr('textures updated in', 'texturas actualizadas en')} ${out.zone_id}`);
  } catch (ex) {
    alert(ex.message);
    showToast(tr('Pack rejected (check filenames/contents)', 'Pack rechazado (revisá nombres/archivos)'));
  }
});

// Language switcher (EN | ES)
document.querySelectorAll('.lang-btn').forEach((btn) => {
  btn.addEventListener('click', () => {
    setLang(btn.dataset.lang);
    updateCategoryCounts();
    updateGlobalStats();
    renderList();
    if (state.activeNpcData) renderTextureSlots(state.activeNpcData);
    if (state.boards.length) {
      updateBoardCategoryCounts();
      renderBoardList();
    }
    if (state.hudSprites.length) {
      updateHudCounts();
      renderHudGrid();
    }
    if (state.worldZones.length) {
      renderWorldZones();
      updateWorldCounts();
      renderWorldGrid();
    }
    if (state.musicTracks.length || state.mode === 'music') {
      renderMusicList();
    }
  });
});

// =========================================================================
// Extra Skaters (reTHAWed) Manager
// =========================================================================
const elSkatersGrid = document.getElementById('skaters-grid');
const elSkatersCountPill = document.getElementById('skaters-count-pill');
const elSkatersDropzone = document.getElementById('skaters-dropzone');
const elSkatersFileInput = document.getElementById('skaters-file-input');
const elBtnSkatersSync = document.getElementById('btn-skaters-sync');
const elBtnSkatersRestore = document.getElementById('btn-skaters-restore');
let customSkatersCache = [];

async function loadCustomSkaters() {
  if (!elSkatersGrid) return;
  try {
    const res = await fetch('/api/skaters');
    const data = await res.json();
    customSkatersCache = data.skaters || [];
    renderCustomSkaters();
  } catch (ex) {
    elSkatersGrid.innerHTML = `<p class="empty-state">Error: ${ex.message}</p>`;
  }
}

function renderCustomSkaters() {
  if (!elSkatersGrid) return;
  if (elSkatersCountPill) {
    elSkatersCountPill.textContent = `${customSkatersCache.length} ${tr('extra skaters', 'skaters extra')}`;
  }
  if (!customSkatersCache.length) {
    elSkatersGrid.innerHTML = `<p class="empty-state">${tr(
      'No extra skaters installed in mods/skaters/. Drop a reTHAWed .zip above or copy folders into mods/skaters/ and click Sync.',
      'No hay skaters extra en mods/skaters/. Arrastrá un .zip de reTHAWed arriba o copiá carpetas a mods/skaters/ y tocá Sincronizar.'
    )}</p>`;
    return;
  }
  elSkatersGrid.innerHTML = '';
  for (const sk of customSkatersCache) {
    const card = document.createElement('div');
    card.className = 'hud-card';
    card.style.cssText = 'display:flex;flex-direction:column;align-items:center;gap:8px;padding:12px;';
    const img = document.createElement('img');
    img.src = `/api/skaters/portrait/${encodeURIComponent(sk.id)}.png?t=${Date.now()}`;
    img.alt = sk.display_name;
    img.style.cssText = 'width:64px;height:128px;object-fit:cover;border-radius:6px;background:#111;';
    const title = document.createElement('strong');
    title.textContent = sk.display_name;
    title.style.textAlign = 'center';
    const meta = document.createElement('span');
    meta.className = 'meta-text';
    meta.style.textAlign = 'center';
    const sc = Array.isArray(sk.scale) ? sk.scale.map((v) => Number(v).toFixed(2)).join('×') : '1.00';
    meta.textContent = `${sk.author || 'reTHAWed'} · ${sc}`;
    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'btn btn-danger-outline btn-sm';
    delBtn.textContent = tr('Delete', 'Eliminar');
    delBtn.addEventListener('click', async () => {
      if (!confirm(`${tr('Delete skater', '¿Eliminar skater')} "${sk.display_name}"?`)) return;
      try {
        const r = await fetch(`/api/skaters/${encodeURIComponent(sk.id)}`, { method: 'DELETE' });
        const out = await r.json();
        if (!r.ok) throw new Error(out.error || 'Delete failed');
        customSkatersCache = out.skaters || [];
        renderCustomSkaters();
        showToast(tr('Skater removed & roster synced', 'Skater eliminado y roster sincronizado'));
      } catch (ex) {
        alert(ex.message);
      }
    });
    card.append(img, title, meta, delBtn);
    elSkatersGrid.appendChild(card);
  }
}

async function uploadSkaterZips(files) {
  for (const f of files) {
    showToast(`${tr('Installing', 'Instalando')} ${f.name}...`);
    const buf = await f.arrayBuffer();
    const r = await fetch(`/api/skaters/upload?filename=${encodeURIComponent(f.name)}`, {
      method: 'POST',
      body: buf,
    });
    const out = await r.json();
    if (!r.ok) {
      alert(`${f.name}: ${out.error || 'Error'}`);
    } else {
      customSkatersCache = out.skaters || [];
      renderCustomSkaters();
      showToast(`${tr('Installed & synced', 'Instalado y sincronizado')}: ${f.name}`);
    }
  }
}

if (elModeSkaters) elModeSkaters.addEventListener('click', () => switchMode('skaters'));
if (elBtnSkatersSync) {
  elBtnSkatersSync.addEventListener('click', async () => {
    showToast(tr('Syncing mods/skaters/...', 'Sincronizando mods/skaters/...'));
    const r = await fetch('/api/skaters/sync', { method: 'POST' });
    const out = await r.json();
    if (!r.ok) { alert(out.error || 'Sync error'); return; }
    customSkatersCache = out.skaters || [];
    renderCustomSkaters();
    showToast(`${tr('Roster synced', 'Roster sincronizado')}: ${out.count} ${tr('skaters', 'skaters')}`);
  });
}
if (elBtnSkatersRestore) {
  elBtnSkatersRestore.addEventListener('click', async () => {
    if (!confirm(tr('Restore Select Skater bar to 100% vanilla (files in mods/skaters/ are kept)?', '¿Restaurar el selector de skaters a 100% vanilla (tus archivos en mods/skaters/ no se borran)?'))) return;
    const r = await fetch('/api/skaters/restore', { method: 'POST' });
    const out = await r.json();
    if (!r.ok) { alert(out.error || 'Restore error'); return; }
    showToast(tr('Restored 100% vanilla skater roster', 'Selector de skaters restaurado a vanilla'));
  });
}
if (elSkatersDropzone && elSkatersFileInput) {
  elSkatersDropzone.addEventListener('click', () => elSkatersFileInput.click());
  elSkatersDropzone.addEventListener('dragover', (e) => { e.preventDefault(); elSkatersDropzone.classList.add('dragover'); });
  elSkatersDropzone.addEventListener('dragleave', () => elSkatersDropzone.classList.remove('dragover'));
  elSkatersDropzone.addEventListener('drop', (e) => {
    e.preventDefault();
    elSkatersDropzone.classList.remove('dragover');
    if (e.dataTransfer?.files?.length) uploadSkaterZips(Array.from(e.dataTransfer.files));
  });
  elSkatersFileInput.addEventListener('change', () => {
    if (elSkatersFileInput.files?.length) {
      uploadSkaterZips(Array.from(elSkatersFileInput.files));
      elSkatersFileInput.value = '';
    }
  });
}

// Boot
applyTranslations();
syncGlobalLoading(tr('Loading character catalog...', 'Cargando catálogo de personajes...'));
loadCatalog().finally(() => {
  initialBootPending = false;
  syncGlobalLoading();
});
