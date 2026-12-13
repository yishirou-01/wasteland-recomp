#!/usr/bin/env python3
"""THAW Native Vulkan Port (v1.0.0) — Graphical Setup & Launcher (EN / ES).

Zero external Python dependencies (uses stdlib tkinter + tools/extract_xbox360_iso.py).
Provides visual ISO selection, live extraction progress, one-time default.xex SHA-256
verification, automatic ReXGlue SDK + THAW build, and 1-click Play / Mod Studio launch.
"""

from __future__ import annotations

import atexit
import hashlib
import json
import os
import queue
import re
import shutil
import signal
import socket
import ssl
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import tkinter as tk
import urllib.error
import urllib.request
import webbrowser
import zipfile
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))
import extract_xbox360_iso as xdvdfs  # noqa: E402

APP_VERSION = "1.1.1"
GITHUB_REPO = "yishirou-01/wasteland-recomp"
GITHUB_RELEASES_URL = f"https://github.com/{GITHUB_REPO}/releases"
GITHUB_LATEST_RELEASE_URL = f"{GITHUB_RELEASES_URL}/latest"
GITHUB_LATEST_DOWNLOAD = f"{GITHUB_RELEASES_URL}/latest/download"

IS_WINDOWS = sys.platform == "win32"
# Avoid Xcursor dlopen inside python-build-standalone's static libX11 (prevents SIGABRT on modern Linux)
BTN_CURSOR = "" if os.environ.get("THAW_NO_XCURSOR") else "hand2"
PLATFORM_ID = "windows-amd64" if IS_WINDOWS else "linux-amd64"
SDK_ASSET_NAME = f"rexglue-sdk-{PLATFORM_ID}.{'zip' if IS_WINDOWS else 'tar.xz'}"
TOOLCHAIN_ASSET_NAME = f"wasteland-toolchain-{PLATFORM_ID}.tar.xz"

EXPECTED_XEX_SHA256 = "83f1f335eaf616a1df08f678b5bde6e8044baec9fbbe5d1533fbda6279bbb549"
SDK_REPO = "https://github.com/rexglue/rexglue-sdk.git"
SDK_COMMIT = "c94f5ebdcb3c9d1a460ca48e04f9758448f8d518"
SDK_PATCH_PATH = ROOT / "sdk_patch" / "thaw-sdk-full.patch"

# Support both git-clone mode (everything in ROOT) and installed/AppImage mode
# (read-only program in ROOT, shared SDK/toolchain in THAW_INSTALL_ROOT, user data in THAW_DATA_DIR).
DATA_DIR = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else ROOT
INSTALL_ROOT = Path(os.environ["THAW_INSTALL_ROOT"]).resolve() if os.environ.get("THAW_INSTALL_ROOT") else ROOT

GAME_DATA = DATA_DIR / "extracted_iso"
VERIFY_MARKER = GAME_DATA / ".thaw_verified"
SDK_SRC = INSTALL_ROOT / ".sdk_src" / "rexglue-sdk-src"
SDK_PREFIX = (INSTALL_ROOT / "sdk" / PLATFORM_ID) if os.environ.get("THAW_INSTALL_ROOT") else (ROOT / "rexglue_sdk" / PLATFORM_ID)
SDK_VERSION_FILE = SDK_PREFIX / ".sdk_version"
TOOLCHAIN_PREFIX = (INSTALL_ROOT / "toolchain" / PLATFORM_ID) if os.environ.get("THAW_INSTALL_ROOT") else (ROOT / ".toolchain" / PLATFORM_ID)
THAW_BUILD = (DATA_DIR / "build") if (DATA_DIR != ROOT) else (ROOT / "thaw_rexglue" / "build")
THAW_BIN = THAW_BUILD / ("thaw.exe" if IS_WINDOWS else "thaw")
LOGO_PATH = ROOT / "tools" / "mod_studio" / "static" / "assets" / "logo-wasteland.png"


def _make_ssl_context() -> ssl.SSLContext:
    """Create an SSLContext that finds CA certificates on Ubuntu, Fedora, Arch & SteamOS."""
    for cand in (
        os.environ.get("SSL_CERT_FILE", ""),
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/ca-bundle.pem",
        "/etc/ssl/cert.pem",
    ):
        if cand and Path(cand).is_file():
            return ssl.create_default_context(cafile=cand)
    try:
        import certifi  # type: ignore
        return ssl.create_default_context(cafile=certifi.where())
    except Exception:
        return ssl.create_default_context()


SSL_CTX = _make_ssl_context()


def compute_sdk_fingerprint() -> str:
    """Deterministic fingerprint of SDK commit + thaw-sdk-full.patch."""
    patch_hash = "nopatch"
    if SDK_PATCH_PATH.is_file():
        patch_hash = hashlib.sha256(SDK_PATCH_PATH.read_bytes()).hexdigest()[:12]
    return f"{SDK_COMMIT[:12]}-{patch_hash}"


def parse_semver(tag: str) -> tuple[int, ...]:
    nums = [int(x) for x in re.findall(r"\d+", tag or "")]
    return tuple(nums[:4]) if nums else (0,)


def detect_linux_distro() -> tuple[str, str]:
    """Return (distro_name, install_cmd) tailored to the user's Linux distro."""
    os_id = ""
    id_like = ""
    pretty = "Linux"
    try:
        for line in Path("/etc/os-release").read_text(encoding="utf-8", errors="ignore").splitlines():
            if line.startswith("ID="):
                os_id = line.split("=", 1)[1].strip().strip('"').lower()
            elif line.startswith("ID_LIKE="):
                id_like = line.split("=", 1)[1].strip().strip('"').lower()
            elif line.startswith("PRETTY_NAME="):
                pretty = line.split("=", 1)[1].strip().strip('"')
    except OSError:
        pass
    tags = f"{os_id} {id_like}"
    if any(k in tags for k in ("fedora", "rhel", "centos", "nobara", "bazzite")):
        return (
            pretty,
            "sudo dnf install git cmake ninja-build clang python3 pkgconf-pkg-config "
            "ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel",
        )
    if any(k in tags for k in ("ubuntu", "debian", "mint", "pop", "elementary", "zorin")):
        return (
            pretty,
            "sudo apt install git cmake ninja-build clang python3 pkg-config "
            "libavformat-dev libavcodec-dev libswresample-dev libavutil-dev "
            "libssl-dev zlib1g-dev libvulkan-dev",
        )
    if "steamos" in tags:
        return (
            pretty,
            "sudo steamos-readonly disable && sudo pacman-key --init && "
            "sudo pacman-key --populate archlinux holo && "
            "sudo pacman -Syu git cmake ninja clang base-devel pkgconf glibc linux-api-headers "
            "python tk python-pillow python-numpy ffmpeg openssl zlib vulkan-icd-loader && "
            "sudo steamos-readonly enable",
        )
    if any(k in tags for k in ("arch", "manjaro", "endeavouros", "cachyos")):
        return (
            pretty,
            "sudo pacman -S git cmake ninja clang base-devel pkgconf python tk python-pillow python-numpy "
            "ffmpeg openssl zlib vulkan-icd-loader",
        )
    if "suse" in tags:
        return (
            pretty,
            "sudo zypper install git cmake ninja clang python3 pkg-config "
            "ffmpeg-devel libopenssl-devel zlib-devel vulkan-devel",
        )
    return (
        pretty,
        "Install: cmake, ninja, clang, pkg-config, ffmpeg-dev, openssl-dev, zlib-dev, vulkan-loader",
    )

# Colors (Wasteland Recomp Punk / Skate Zine — matches Mod Studio & F1 Menu)
BG = "#08080b"
HEADER_BG = "#0d0b12"
CARD = "#0f0e14"
CARD_INSET = "#08070c"
CARD_BORDER = "#352940"
TEXT = "#f6f4f8"
MUTED = "#b4aebf"
SUBTLE = "#827a91"
ACCENT = "#ff0a78"
ACCENT_HOVER = "#ff3a92"
GREEN = "#34d399"
RED = "#ff4d6d"
BTN_SEC = "#1a1724"
BTN_SEC_HOVER = "#2a192b"

STRINGS = {
    "title": ("Wasteland Recomp — Native Vulkan Launcher", "Wasteland Recomp — Lanzador Nativo Vulkan"),
    "header_label": ("Native Vulkan Launcher", "Lanzador Nativo Vulkan"),
    "subtitle": (
        "Tony Hawk's American Wasteland · 4K / 120 FPS · MSAA · GTAO · Bloom · Mod Studio",
        "Tony Hawk's American Wasteland · 4K / 120 FPS · MSAA · GTAO · Bloom · Mod Studio",
    ),
    "step1_title": ("1. Xbox 360 Game Data (One-Time Extraction)", "1. Datos del Juego Xbox 360 (Extracción Única)"),
    "step2_title": ("2. ReXGlue Native Vulkan SDK", "2. SDK Nativo Vulkan ReXGlue"),
    "step3_title": ("3. THAW Executable (Recompile & Build)", "3. Ejecutable THAW (Recompilar y Compilar)"),
    "iso_label": ("Xbox 360 ISO:", "ISO de Xbox 360:"),
    "iso_none": ("No ISO selected — click Browse...", "Ninguna ISO seleccionada — hacé clic en Buscar..."),
    "iso_done": ("Verified! You can safely delete or archive the .iso file.", "¡Verificado! Ya podés borrar o archivar el archivo .iso."),
    "browse": ("Browse ISO...", "Buscar ISO..."),
    "status_pending": ("Pending", "Pendiente"),
    "status_running": ("Working...", "Trabajando..."),
    "status_done": ("Ready", "Listo"),
    "status_update": ("Update ready", "Actualización"),
    "status_error": ("Error", "Error"),
    "sdk_from_source": (
        "Build SDK from source (advanced — otherwise downloads prebuilt SDK from GitHub Releases)",
        "Compilar SDK desde código fuente (avanzado — si no, descarga el SDK precompilado de GitHub)",
    ),
    "update_banner": ("New version available: {tag}", "Nueva versión disponible: {tag}"),
    "btn_update": ("Update Now", "Actualizar"),
    "btn_install": ("⚡  Install & Setup THAW", "⚡  Instalar y Configurar THAW"),
    "btn_play": ("▶  Play THAW (4K / 120 FPS)", "▶  Jugar THAW (4K / 120 FPS)"),
    "btn_modstudio": ("🎨  Mod Studio", "🎨  Mod Studio"),
    "btn_rebuild": ("↻  Rebuild", "↻  Recompilar"),
    "btn_data_dir": ("📁  Data Folder", "📁  Carpeta de Datos"),
    "data_dir_label": ("Game & Mods Data: {path}", "Datos del Juego y Mods: {path}"),
    "log_title": ("Activity Log", "Registro de Actividad"),
    "hint_f1": (
        "Tip: Press F1 in-game for 4K, 120 FPS, MSAA, SSAO, Bloom, Ultrawide & EN/ES.",
        "Tip: Pulsá F1 en el juego para 4K, 120 FPS, MSAA, SSAO, Bloom, Ultrawide y EN/ES.",
    ),
    "err_no_iso": (
        "Please select your Xbox 360 ISO (USA, Europe — En,Fr,De,Es,It) first.",
        "Por favor seleccioná primero tu ISO de Xbox 360 (USA, Europe — En,Fr,De,Es,It).",
    ),
    "err_deps_title": ("Missing System Packages", "Faltan Paquetes del Sistema"),
    "done_popup": (
        "Setup complete! Click 'Play THAW' to launch the game.",
        "¡Instalación completa! Hacé clic en 'Jugar THAW' para iniciar el juego.",
    ),
}


class ThawLauncher(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.lang = "es" if (os.environ.get("LANG", "").lower().startswith("es")) else "en"
        self.busy = False
        self.log_queue: queue.Queue[tuple[str, object]] = queue.Queue()
        self.iso_path_var = tk.StringVar()
        self.build_sdk_from_source_var = tk.BooleanVar(value=False)
        self.latest_release_tag: str | None = None
        self.latest_release_url: str = GITHUB_RELEASES_URL

        self.title(self._t("title"))
        self.geometry("860x700")
        self.minsize(820, 640)
        self.configure(bg=BG)

        self._configure_styles()
        self.mod_studio_proc: subprocess.Popen[bytes] | None = None
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        atexit.register(self._stop_mod_studio)
        self._build_ui()
        self._auto_detect_iso()
        self._refresh_status()
        self.after(80, self._poll_queue)
        threading.Thread(target=self._check_app_updates_bg, daemon=True).start()

    def _t(self, key: str) -> str:
        pair = STRINGS.get(key, (key, key))
        return pair[1] if self.lang == "es" else pair[0]

    def _configure_styles(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure(
            "Magenta.Horizontal.TProgressbar",
            troughcolor="#17151f",
            background=ACCENT,
            bordercolor=CARD_BORDER,
            lightcolor=ACCENT_HOVER,
            darkcolor=ACCENT,
            thickness=10,
        )

    def _load_logo_photo(self, target_h: int = 56) -> tk.PhotoImage | None:
        if not LOGO_PATH.is_file():
            return None
        try:
            from PIL import Image, ImageTk  # type: ignore

            img = Image.open(LOGO_PATH).convert("RGBA")
            w, h = img.size
            if h > 0:
                new_w = max(1, int(round(w * (target_h / float(h)))))
                img = img.resize((new_w, target_h), Image.Resampling.LANCZOS)
            return ImageTk.PhotoImage(img)
        except Exception:
            try:
                raw = tk.PhotoImage(file=str(LOGO_PATH))
                h = raw.height()
                if h > target_h * 1.4:
                    factor = max(1, int(round(h / float(target_h))))
                    raw = raw.subsample(factor, factor)
                return raw
            except Exception:
                return None

    def _build_ui(self) -> None:
        # Header banner (Wasteland Recomp topbar)
        hdr_outer = tk.Frame(self, bg=HEADER_BG)
        hdr_outer.pack(fill="x")

        hdr = tk.Frame(hdr_outer, bg=HEADER_BG, padx=20, pady=12)
        hdr.pack(fill="x")

        # Pack language switcher first on the right so it never gets clipped
        lang_frame = tk.Frame(
            hdr, bg=CARD, highlightbackground=CARD_BORDER, highlightthickness=1, padx=3, pady=3
        )
        lang_frame.pack(side="right", anchor="n", padx=(12, 0))
        self.btn_en = tk.Button(
            lang_frame, text="EN", command=lambda: self._set_lang("en"),
            bd=0, relief="flat", highlightthickness=0,
            font=("Sans", 9, "bold"), padx=10, pady=4, cursor=BTN_CURSOR
        )
        self.btn_en.pack(side="left")
        self.btn_es = tk.Button(
            lang_frame, text="ES", command=lambda: self._set_lang("es"),
            bd=0, relief="flat", highlightthickness=0,
            font=("Sans", 9, "bold"), padx=10, pady=4, cursor=BTN_CURSOR
        )
        self.btn_es.pack(side="left", padx=(2, 0))

        self._logo_img = self._load_logo_photo(target_h=52)
        if self._logo_img is not None:
            tk.Label(hdr, image=self._logo_img, bg=HEADER_BG, bd=0).pack(
                side="left", padx=(0, 14)
            )

        title_col = tk.Frame(hdr, bg=HEADER_BG)
        title_col.pack(side="left", fill="x", expand=True)

        row1 = tk.Frame(title_col, bg=HEADER_BG)
        row1.pack(anchor="w")
        if self._logo_img is None:
            tk.Label(
                row1, text="WASTELAND RECOMP", bg=ACCENT, fg="#ffffff",
                font=("Sans", 10, "bold"), padx=8, pady=2
            ).pack(side="left", padx=(0, 8))
        self.lbl_title = tk.Label(
            row1, text=self._t("header_label"), bg=HEADER_BG, fg=TEXT,
            font=("Sans", 14, "bold")
        )
        self.lbl_title.pack(side="left")

        self.lbl_sub = tk.Label(
            title_col, text=self._t("subtitle"), bg=HEADER_BG, fg=MUTED, font=("Sans", 9)
        )
        self.lbl_sub.pack(anchor="w", pady=(3, 0))

        # Hot neon magenta topbar divider (matches Mod Studio)
        tk.Frame(hdr_outer, bg=ACCENT, height=2).pack(fill="x")

        # Update notification banner (hidden until a newer GitHub Release is detected)
        self.update_bar = tk.Frame(self, bg="#261020", padx=20, pady=7)
        self.lbl_update = tk.Label(
            self.update_bar, text="", bg="#261020", fg="#ffd1e6", font=("Sans", 9, "bold")
        )
        self.lbl_update.pack(side="left")
        self.btn_update = tk.Button(
            self.update_bar, text=self._t("btn_update"), command=self._apply_app_update,
            bg=ACCENT, fg="#ffffff", activebackground=ACCENT_HOVER, activeforeground="#ffffff",
            bd=0, highlightthickness=0, padx=12, pady=3, font=("Sans", 9, "bold"), cursor=BTN_CURSOR
        )
        self.btn_update.pack(side="right")

        # Cards container
        body = tk.Frame(self, bg=BG, padx=20, pady=14)
        body.pack(fill="both", expand=True)

        # Step 1 Card (ISO + Extraction)
        c1 = self._make_card(body)
        r1 = tk.Frame(c1, bg=CARD)
        r1.pack(fill="x")
        self.lbl_s1 = tk.Label(r1, text=self._t("step1_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s1.pack(side="left")
        self.badge_s1 = tk.Label(r1, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s1.pack(side="right")

        iso_row = tk.Frame(c1, bg=CARD)
        iso_row.pack(fill="x", pady=(8, 0))
        self.lbl_iso_val = tk.Label(
            iso_row, textvariable=self.iso_path_var, bg=CARD_INSET, fg=MUTED,
            anchor="w", padx=10, pady=6, font=("Sans", 9),
            highlightbackground=CARD_BORDER, highlightthickness=1
        )
        self.lbl_iso_val.pack(side="left", fill="x", expand=True)
        self.btn_browse = tk.Button(
            iso_row, text=self._t("browse"), command=self._browse_iso,
            bg=BTN_SEC, fg=TEXT, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=12, pady=6, font=("Sans", 9, "bold"), cursor=BTN_CURSOR
        )
        self.btn_browse.pack(side="right", padx=(8, 0))

        # Step 2 Card (SDK)
        c2 = self._make_card(body)
        r2 = tk.Frame(c2, bg=CARD)
        r2.pack(fill="x")
        self.lbl_s2 = tk.Label(r2, text=self._t("step2_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s2.pack(side="left")
        self.badge_s2 = tk.Label(r2, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s2.pack(side="right")
        self.chk_sdk_src = tk.Checkbutton(
            c2,
            text=self._t("sdk_from_source"),
            variable=self.build_sdk_from_source_var,
            bg=CARD,
            fg=MUTED,
            activebackground=CARD,
            activeforeground=TEXT,
            selectcolor=CARD_INSET,
            highlightthickness=0,
            bd=0,
            font=("Sans", 8),
            cursor=BTN_CURSOR,
        )
        self.chk_sdk_src.pack(anchor="w", pady=(6, 0))

        # Step 3 Card (THAW binary)
        c3 = self._make_card(body)
        r3 = tk.Frame(c3, bg=CARD)
        r3.pack(fill="x")
        self.lbl_s3 = tk.Label(r3, text=self._t("step3_title"), bg=CARD, fg=TEXT, font=("Sans", 10, "bold"))
        self.lbl_s3.pack(side="left")
        self.badge_s3 = tk.Label(r3, text="", bg=CARD, fg=MUTED, font=("Sans", 9, "bold"))
        self.badge_s3.pack(side="right")

        # Progress bar + status line
        prog_box = tk.Frame(body, bg=BG)
        prog_box.pack(fill="x", pady=(6, 4))
        self.lbl_progress = tk.Label(prog_box, text="", bg=BG, fg=ACCENT_HOVER, font=("Sans", 9, "bold"), anchor="w")
        self.lbl_progress.pack(fill="x")
        self.progress = ttk.Progressbar(
            prog_box, style="Magenta.Horizontal.TProgressbar", mode="determinate", maximum=100
        )
        self.progress.pack(fill="x", pady=(4, 0))

        # Action Buttons
        actions = tk.Frame(body, bg=BG)
        actions.pack(fill="x", pady=(10, 8))

        self.btn_primary = tk.Button(
            actions, text="", command=self._on_primary_click,
            bg=ACCENT, fg="#ffffff", activebackground=ACCENT_HOVER, activeforeground="#ffffff",
            bd=0, padx=18, pady=10, font=("Sans", 11, "bold"), cursor=BTN_CURSOR
        )
        self.btn_primary.pack(side="left", fill="x", expand=True)

        self.btn_modstudio = tk.Button(
            actions, text=self._t("btn_modstudio"), command=self._launch_mod_studio,
            bg=BTN_SEC, fg=TEXT, activebackground=BTN_SEC_HOVER, activeforeground="#ffffff",
            highlightbackground=ACCENT, highlightthickness=1,
            bd=0, padx=14, pady=9, font=("Sans", 10, "bold"), cursor=BTN_CURSOR
        )
        self.btn_modstudio.pack(side="left", padx=(8, 0))

        self.btn_rebuild = tk.Button(
            actions, text=self._t("btn_rebuild"), command=lambda: self._start_setup(force_rebuild=True),
            bg=BTN_SEC, fg=MUTED, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=12, pady=10, font=("Sans", 9, "bold"), cursor=BTN_CURSOR
        )
        self.btn_rebuild.pack(side="left", padx=(8, 0))

        self.btn_data_dir = tk.Button(
            actions, text=self._t("btn_data_dir"), command=self._open_data_dir,
            bg=BTN_SEC, fg=MUTED, activebackground=BTN_SEC_HOVER, activeforeground=TEXT,
            bd=0, padx=12, pady=10, font=("Sans", 9, "bold"), cursor=BTN_CURSOR
        )
        self.btn_data_dir.pack(side="left", padx=(8, 0))

        # Log area
        self.lbl_log = tk.Label(body, text=self._t("log_title"), bg=BG, fg=MUTED, font=("Sans", 9, "bold"), anchor="w")
        self.lbl_log.pack(fill="x", pady=(4, 2))

        log_wrap = tk.Frame(body, bg=CARD_BORDER, padx=1, pady=1)
        log_wrap.pack(fill="both", expand=True)
        self.txt_log = tk.Text(
            log_wrap, bg=CARD_INSET, fg="#d7d0e2", font=("Monospace", 9),
            bd=0, relief="flat", wrap="word", state="disabled", height=9, padx=8, pady=6
        )
        scroll = tk.Scrollbar(log_wrap, command=self.txt_log.yview)
        self.txt_log.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.txt_log.pack(side="left", fill="both", expand=True)

        # Footer: data path + F1 tip
        self.lbl_data_path = tk.Label(
            self, text=self._format_data_dir_label(), bg=BG, fg=MUTED, font=("Sans", 8), pady=2
        )
        self.lbl_data_path.pack(fill="x")
        self.lbl_hint = tk.Label(self, text=self._t("hint_f1"), bg=BG, fg=SUBTLE, font=("Sans", 9), pady=6)
        self.lbl_hint.pack(fill="x")

        self._update_lang_buttons()

    def _make_card(self, parent: tk.Widget) -> tk.Frame:
        outer = tk.Frame(parent, bg=CARD, highlightbackground=CARD_BORDER, highlightthickness=1, padx=14, pady=10)
        outer.pack(fill="x", pady=(0, 8))
        return outer

    def _update_lang_buttons(self) -> None:
        if self.lang == "en":
            self.btn_en.configure(bg=ACCENT, fg="#ffffff")
            self.btn_es.configure(bg=CARD, fg=MUTED)
        else:
            self.btn_es.configure(bg=ACCENT, fg="#ffffff")
            self.btn_en.configure(bg=CARD, fg=MUTED)

    def _set_lang(self, lang: str) -> None:
        self.lang = lang
        self.title(self._t("title"))
        self.lbl_title.configure(text=self._t("header_label"))
        self.lbl_sub.configure(text=self._t("subtitle"))
        self.lbl_s1.configure(text=self._t("step1_title"))
        self.lbl_s2.configure(text=self._t("step2_title"))
        self.chk_sdk_src.configure(text=self._t("sdk_from_source"))
        self.lbl_s3.configure(text=self._t("step3_title"))
        self.btn_browse.configure(text=self._t("browse"))
        self.btn_modstudio.configure(text=self._t("btn_modstudio"))
        self.btn_rebuild.configure(text=self._t("btn_rebuild"))
        self.btn_data_dir.configure(text=self._t("btn_data_dir"))
        self.lbl_data_path.configure(text=self._format_data_dir_label())
        self.btn_update.configure(text=self._t("btn_update"))
        if self.latest_release_tag:
            self.lbl_update.configure(text=self._t("update_banner").format(tag=self.latest_release_tag))
        self.lbl_log.configure(text=self._t("log_title"))
        self.lbl_hint.configure(text=self._t("hint_f1"))
        self._update_lang_buttons()
        self._refresh_status()

    def _auto_detect_iso(self) -> None:
        if VERIFY_MARKER.is_file():
            self.iso_path_var.set(self._t("iso_done"))
            return
        isos = sorted(ROOT.glob("*.iso")) + sorted(ROOT.glob("*.ISO"))
        if isos:
            self.iso_path_var.set(str(isos[0]))
        else:
            self.iso_path_var.set(self._t("iso_none"))

    def _browse_iso(self) -> None:
        if self.busy:
            return
        path = filedialog.askopenfilename(
            title="Select THAW Xbox 360 ISO",
            initialdir=str(ROOT),
            filetypes=[("Xbox 360 ISO", "*.iso *.ISO"), ("All files", "*.*")],
        )
        if path:
            self.iso_path_var.set(path)

    def _sdk_needs_update(self) -> bool:
        if not SDK_VERSION_FILE.is_file():
            return False
        installed = SDK_VERSION_FILE.read_text(encoding="utf-8", errors="ignore").strip()
        return bool(installed) and installed != compute_sdk_fingerprint()

    def _is_ready(self) -> tuple[bool, bool, bool]:
        s1 = VERIFY_MARKER.is_file() and (GAME_DATA / "default.xex").is_file()
        rexglue_bin = SDK_PREFIX / "bin" / ("rexglue.exe" if IS_WINDOWS else "rexglue")
        native_lib = SDK_PREFIX / "lib" / ("rexgpu-nativerd.dll" if IS_WINDOWS else "librexgpu-nativerd.so")
        s2_files = native_lib.is_file() and rexglue_bin.is_file()
        s2 = s2_files and not self._sdk_needs_update()
        s3 = THAW_BIN.is_file() and (IS_WINDOWS or os.access(THAW_BIN, os.X_OK))
        return s1, s2, s3

    def _set_badge(self, lbl: tk.Label, state: str) -> None:
        if state == "done":
            lbl.configure(text=f"✓  {self._t('status_done')}", fg=GREEN)
        elif state == "running":
            lbl.configure(text=f"⟳  {self._t('status_running')}", fg=ACCENT_HOVER)
        elif state == "update":
            lbl.configure(text=f"↑  {self._t('status_update')}", fg=ACCENT_HOVER)
        elif state == "error":
            lbl.configure(text=f"✗  {self._t('status_error')}", fg=RED)
        else:
            lbl.configure(text=f"○  {self._t('status_pending')}", fg=MUTED)

    def _refresh_status(self) -> None:
        s1, s2, s3 = self._is_ready()
        if not self.busy:
            self._set_badge(self.badge_s1, "done" if s1 else "pending")
            if s2:
                self._set_badge(self.badge_s2, "done")
            elif self._sdk_needs_update():
                self._set_badge(self.badge_s2, "update")
            else:
                self._set_badge(self.badge_s2, "pending")
            self._set_badge(self.badge_s3, "done" if s3 else "pending")
        if s1:
            self.iso_path_var.set(self._t("iso_done"))
            self.lbl_iso_val.configure(fg=GREEN)
        else:
            self.lbl_iso_val.configure(fg=TEXT if Path(self.iso_path_var.get()).is_file() else MUTED)

        all_ready = s1 and s2 and s3
        self.btn_primary.configure(
            text=self._t("btn_play") if all_ready else self._t("btn_install"),
            state="disabled" if self.busy else "normal",
        )
        self.btn_browse.configure(state="disabled" if self.busy else "normal")
        self.btn_rebuild.configure(state="disabled" if self.busy else "normal")
        self.btn_modstudio.configure(state="normal" if (s1 and not self.busy) else "disabled")

    def _append_log(self, text: str) -> None:
        self.txt_log.configure(state="normal")
        self.txt_log.insert("end", text + "\n")
        self.txt_log.see("end")
        self.txt_log.configure(state="disabled")

    def _poll_queue(self) -> None:
        try:
            while True:
                kind, payload = self.log_queue.get_nowait()
                if kind == "log":
                    self._append_log(str(payload))
                elif kind == "progress":
                    pct, msg = payload
                    self.lbl_progress.configure(text=msg)
                    if pct is None:
                        if str(self.progress["mode"]) != "indeterminate":
                            self.progress.configure(mode="indeterminate")
                            self.progress.start(12)
                    else:
                        if str(self.progress["mode"]) != "determinate":
                            self.progress.stop()
                            self.progress.configure(mode="determinate")
                        self.progress["value"] = pct
                elif kind == "badge":
                    step, st = payload
                    lbl = {1: self.badge_s1, 2: self.badge_s2, 3: self.badge_s3}[step]
                    self._set_badge(lbl, st)
                elif kind == "update_available":
                    tag, url = payload
                    self.latest_release_tag = tag
                    self.latest_release_url = url
                    self.lbl_update.configure(text=self._t("update_banner").format(tag=tag))
                    # Pack right below the header
                    self.update_bar.pack(fill="x", after=self.winfo_children()[0])
                elif kind == "done":
                    ok, err_msg = payload
                    self.progress.stop()
                    self.progress.configure(mode="determinate", value=100 if ok else 0)
                    self.busy = False
                    self._refresh_status()
                    if ok:
                        self.lbl_progress.configure(text=self._t("done_popup"), fg=GREEN)
                    else:
                        first_line = str(err_msg).splitlines()[0] if err_msg else "Unknown error"
                        self.lbl_progress.configure(text=f"Error: {first_line}", fg=RED)
                        messagebox.showerror("THAW Setup", err_msg)
        except queue.Empty:
            pass
        self.after(80, self._poll_queue)

    def _on_primary_click(self) -> None:
        s1, s2, s3 = self._is_ready()
        if s1 and s2 and s3:
            self._launch_game()
        else:
            self._start_setup(force_rebuild=False)

    def _stop_mod_studio(self) -> None:
        proc = self.mod_studio_proc
        self.mod_studio_proc = None
        if proc is None or proc.poll() is not None:
            return
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            try:
                proc.terminate()
            except OSError:
                pass
        try:
            proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass

    def _on_close(self) -> None:
        self._stop_mod_studio()
        self.destroy()

    def _child_env(self, for_mod_studio: bool = False) -> dict[str, str]:
        env = os.environ.copy()
        if DATA_DIR != ROOT:
            env["THAW_DATA_DIR"] = str(DATA_DIR)
        if INSTALL_ROOT != ROOT:
            env["THAW_INSTALL_ROOT"] = str(INSTALL_ROOT)
        if for_mod_studio and os.environ.get("THAW_MODSTUDIO_PYTHON"):
            env["THAW_PYTHON"] = os.environ["THAW_MODSTUDIO_PYTHON"]
            if os.environ.get("THAW_BUNDLED_PYTHON_HOME"):
                env["PYTHONHOME"] = os.environ["THAW_BUNDLED_PYTHON_HOME"]
                env["PYTHONNOUSERSITE"] = "1"
        else:
            env.setdefault("THAW_PYTHON", sys.executable)
        return env

    def _format_data_dir_label(self) -> str:
        home = str(Path.home())
        p = str(DATA_DIR)
        display = ("~" + p[len(home):]) if p.startswith(home) else p
        return self._t("data_dir_label").format(path=display)

    def _open_data_dir(self) -> None:
        DATA_DIR.mkdir(parents=True, exist_ok=True)
        try:
            if IS_WINDOWS:
                os.startfile(str(DATA_DIR))  # type: ignore[attr-defined]
            elif shutil.which("xdg-open"):
                subprocess.Popen(["xdg-open", str(DATA_DIR)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                webbrowser.open(DATA_DIR.as_uri())
        except Exception as exc:
            self._append_log(f"[THAW] Could not open data folder: {exc}")

    def _launch_game(self) -> None:
        self._stop_mod_studio()
        self._append_log("[THAW] Launching game...")
        subprocess.Popen([str(ROOT / "play_thaw_rexglue.sh")], cwd=str(ROOT), env=self._child_env())
        self.after(600, self.destroy)

    def _launch_mod_studio(self) -> None:
        port = int(os.environ.get("THAW_STUDIO_PORT", "8765"))
        url = f"http://127.0.0.1:{port}"
        if self.mod_studio_proc is None or self.mod_studio_proc.poll() is not None:
            self._append_log(f"[THAW] Starting Mod Studio at {url} ...")
            self.mod_studio_proc = subprocess.Popen(
                [str(ROOT / "thaw_mod_studio.sh")],
                cwd=str(ROOT),
                env=self._child_env(for_mod_studio=True),
                start_new_session=True,
            )
        else:
            self._append_log(f"[THAW] Opening Mod Studio at {url} ...")

        def _open_when_ready() -> None:
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=0.25):
                        break
                except OSError:
                    time.sleep(0.2)
            try:
                if not webbrowser.open(url):
                    if shutil.which("xdg-open"):
                        subprocess.Popen(["xdg-open", url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except Exception:
                pass

        threading.Thread(target=_open_when_ready, daemon=True).start()

    def _check_app_updates_bg(self) -> None:
        """Non-blocking GitHub Releases check via redirect (no API rate limit, silent if offline)."""
        try:
            req = urllib.request.Request(
                GITHUB_LATEST_RELEASE_URL,
                headers={"User-Agent": f"wasteland-recomp-launcher/{APP_VERSION}"},
                method="HEAD",
            )
            with urllib.request.urlopen(req, timeout=5, context=SSL_CTX) as resp:
                final_url = resp.geturl()
            m = re.search(r"/releases/tag/([^/?#]+)", final_url)
            tag = m.group(1).strip() if m else ""
            if tag and parse_semver(tag) > parse_semver(APP_VERSION):
                self.log_queue.put(("update_available", (tag, final_url)))
        except Exception:
            pass

    def _apply_app_update(self) -> None:
        if self.busy:
            return
        if (ROOT / ".git").is_dir() and shutil.which("git"):
            self._append_log("[Update] Pulling latest Wasteland Recomp changes (git pull --ff-only)...")
            try:
                res = subprocess.run(
                    ["git", "-C", str(ROOT), "pull", "--ff-only"],
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                if res.stdout.strip():
                    self._append_log(res.stdout.strip())
                if res.returncode == 0:
                    self._append_log("[Update] Updated cleanly! Restart the launcher or click Rebuild if C++/SDK changed.")
                    self.update_bar.pack_forget()
                    self._refresh_status()
                    return
                if res.stderr.strip():
                    self._append_log(res.stderr.strip())
            except Exception as exc:
                self._append_log(f"[Update] git pull failed: {exc}")
        webbrowser.open(self.latest_release_url or GITHUB_RELEASES_URL)

    @staticmethod
    def _cmd_works(cmd: str) -> bool:
        path = shutil.which(cmd)
        if path is None:
            return False
        try:
            res = subprocess.run(
                [path, "--version"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=5,
            )
            return res.returncode == 0
        except Exception:
            return False

    def _check_dependencies(self, need_sdk_source: bool = False) -> list[str]:
        missing: list[str] = []
        req_cmds = ["cmake", "ninja", "clang++"]
        if not IS_WINDOWS:
            req_cmds.append("pkg-config")
        if need_sdk_source:
            req_cmds.extend(["git", "clang"])
        for cmd in req_cmds:
            if not self._cmd_works(cmd):
                missing.append(cmd)
        if not IS_WINDOWS:
            if not Path("/usr/include/features.h").is_file():
                missing.append("glibc-headers (features.h)")
            if shutil.which("pkg-config"):
                libs = ["libavformat", "libavcodec", "libswresample", "libavutil", "openssl", "zlib"]
                if need_sdk_source:
                    libs.extend(["x11-xcb", "wayland-client"])
                for lib in libs:
                    if subprocess.run(
                        ["pkg-config", "--exists", lib],
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                    ).returncode != 0:
                        missing.append(f"{lib}-dev")
        return missing

    def _start_setup(self, force_rebuild: bool = False) -> None:
        if self.busy:
            return
        s1, _, _ = self._is_ready()
        iso_candidate = Path(self.iso_path_var.get())
        if not s1 and not (GAME_DATA / "default.xex").is_file() and not iso_candidate.is_file():
            messagebox.showwarning("THAW Setup", self._t("err_no_iso"))
            return

        need_sdk_source = bool(self.build_sdk_from_source_var.get())
        missing = self._check_dependencies(need_sdk_source=need_sdk_source)
        use_portable_toolchain = False
        if missing:
            if not IS_WINDOWS and not need_sdk_source:
                # Zero-sudo SteamOS / clean Linux path: download portable C++23 toolchain + sysroot automatically!
                use_portable_toolchain = True
                self._append_log(
                    "[Setup] Missing host build packages ("
                    + ", ".join(missing)
                    + ") — will use portable C++23 toolchain automatically (no sudo required)."
                )
            else:
                if IS_WINDOWS:
                    install_hint = "Install Visual Studio 2022 (C++ Desktop), CMake, Ninja, and Vulkan SDK."
                else:
                    distro, cmd = detect_linux_distro()
                    install_hint = f"Detected OS: {distro}\nRun:\n  {cmd}"
                msg = (
                    "Missing required system packages:\n  - " + "\n  - ".join(missing) + "\n\n"
                    + install_hint
                )
                self._append_log(msg)
                messagebox.showerror(self._t("err_deps_title"), msg)
                return

        self.busy = True
        self.lbl_progress.configure(fg=ACCENT_HOVER)
        self._refresh_status()
        threading.Thread(
            target=self._run_setup_worker,
            args=(iso_candidate, force_rebuild, need_sdk_source, use_portable_toolchain),
            daemon=True,
        ).start()

    def _run_cmd(self, cmd: list[str], cwd: Path | None = None, extra_env: dict[str, str] | None = None) -> None:
        self.log_queue.put(("log", "$ " + " ".join(str(c) for c in cmd)))
        env = os.environ.copy()
        if extra_env:
            env.update(extra_env)
        proc = subprocess.Popen(
            cmd,
            cwd=str(cwd or ROOT),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        assert proc.stdout is not None
        for line in proc.stdout:
            s = line.rstrip()
            if s:
                self.log_queue.put(("log", s))
        rc = proc.wait()
        if rc != 0:
            raise RuntimeError(f"Command failed (exit {rc}): {' '.join(cmd[:3])}")

    def _verify_sdk_executable(self) -> bool:
        """Smoke-test that the installed rexglue binary actually executes on this OS/glibc."""
        rexglue_bin = SDK_PREFIX / "bin" / ("rexglue.exe" if IS_WINDOWS else "rexglue")
        native_lib = SDK_PREFIX / "lib" / ("rexgpu-nativerd.dll" if IS_WINDOWS else "librexgpu-nativerd.so")
        if not rexglue_bin.is_file() or not native_lib.is_file():
            return False
        try:
            env = os.environ.copy()
            if not IS_WINDOWS:
                prev = env.get("LD_LIBRARY_PATH", "")
                env["LD_LIBRARY_PATH"] = f"{SDK_PREFIX / 'lib'}:{prev}" if prev else str(SDK_PREFIX / "lib")
            res = subprocess.run(
                [str(rexglue_bin), "--help"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                env=env,
                timeout=10,
            )
            return res.returncode in (0, 1)
        except Exception:
            return False

    def _try_download_prebuilt_sdk(self) -> bool:
        """Download & verify prebuilt ReXGlue SDK from GitHub Releases (direct URL, no API rate limit)."""
        archive_url = f"{GITHUB_LATEST_DOWNLOAD}/{SDK_ASSET_NAME}"
        sha_url = f"{GITHUB_LATEST_DOWNLOAD}/{SDK_ASSET_NAME}.sha256"
        self.log_queue.put(("progress", (None, f"[2/3] Checking GitHub Releases for {SDK_ASSET_NAME}...")))

        expected_sha = ""
        try:
            req = urllib.request.Request(sha_url, headers={"User-Agent": f"wasteland-recomp-launcher/{APP_VERSION}"})
            with urllib.request.urlopen(req, timeout=10, context=SSL_CTX) as resp:
                expected_sha = resp.read().decode("utf-8", errors="ignore").strip().split()[0].lower()
        except Exception:
            expected_sha = ""

        with tempfile.TemporaryDirectory(prefix="thaw_sdk_dl_") as tmp:
            archive_path = Path(tmp) / SDK_ASSET_NAME
            self.log_queue.put(("log", f"[2/3] Downloading prebuilt SDK: {archive_url}"))
            try:
                req = urllib.request.Request(
                    archive_url,
                    headers={"User-Agent": f"wasteland-recomp-launcher/{APP_VERSION}"},
                )
                with urllib.request.urlopen(req, timeout=60, context=SSL_CTX) as resp:
                    total = int(resp.headers.get("Content-Length") or 0)
                    done = 0
                    h = hashlib.sha256()
                    with archive_path.open("wb") as out:
                        while True:
                            chunk = resp.read(256 * 1024)
                            if not chunk:
                                break
                            out.write(chunk)
                            h.update(chunk)
                            done += len(chunk)
                            if total > 0:
                                pct = done * 100.0 / total
                                self.log_queue.put((
                                    "progress",
                                    (pct, f"[2/3] Downloading SDK: {pct:.0f}% ({done / 1048576:.1f}/{total / 1048576:.1f} MB)"),
                                ))
                actual_sha = h.hexdigest().lower()
                if expected_sha and actual_sha != expected_sha:
                    self.log_queue.put(("log", f"[2/3] SHA-256 mismatch (expected {expected_sha[:12]}, got {actual_sha[:12]})."))
                    return False

                self.log_queue.put(("progress", (None, "[2/3] Extracting prebuilt ReXGlue SDK...")))
                stage = Path(tmp) / "extracted"
                stage.mkdir(parents=True, exist_ok=True)
                if archive_path.suffix == ".zip":
                    with zipfile.ZipFile(archive_path, "r") as zf:
                        zf.extractall(stage)
                else:
                    with tarfile.open(archive_path, "r:*") as tf:
                        tf.extractall(stage)

                if SDK_PREFIX.exists():
                    shutil.rmtree(SDK_PREFIX, ignore_errors=True)
                SDK_PREFIX.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(stage), str(SDK_PREFIX))

                if not SDK_VERSION_FILE.is_file():
                    SDK_VERSION_FILE.write_text(f"{compute_sdk_fingerprint()}\n", encoding="utf-8")

                if not self._verify_sdk_executable():
                    self.log_queue.put(("log", "[2/3] Prebuilt SDK incompatible with this system's glibc/libs; falling back to source build."))
                    return False

                self.log_queue.put(("log", "[2/3] Prebuilt ReXGlue SDK installed and verified!"))
                return True
            except Exception as exc:
                self.log_queue.put(("log", f"[2/3] Prebuilt SDK download failed ({exc}); falling back to source build."))
                return False

    def _build_sdk_from_source(self) -> None:
        self.log_queue.put(("progress", (None, "[2/3] Building ReXGlue Native Vulkan SDK from source (one-time, ~2-4 min)...")))
        (ROOT / ".sdk_src").mkdir(parents=True, exist_ok=True)
        if not (SDK_SRC / ".git").is_dir():
            self._run_cmd(["git", "clone", SDK_REPO, str(SDK_SRC)])
        self._run_cmd(["git", "-C", str(SDK_SRC), "checkout", "--force", SDK_COMMIT])
        self._run_cmd(["git", "-C", str(SDK_SRC), "reset", "--hard", SDK_COMMIT])
        self._run_cmd(["git", "-C", str(SDK_SRC), "clean", "-fd", "--exclude=build", "--exclude=out"])
        self._run_cmd(["git", "-C", str(SDK_SRC), "submodule", "update", "--init", "--recursive"])
        self._run_cmd(["git", "-C", str(SDK_SRC), "apply", str(SDK_PATCH_PATH)])

        self._run_cmd([
            "cmake", "-S", str(SDK_SRC), "-B", str(SDK_SRC / "build"), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
            "-DCMAKE_C_COMPILER=clang",
            "-DCMAKE_CXX_COMPILER=clang++",
            "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1 -Wno-nontrivial-memcall -Wno-unused-parameter -Wno-pessimizing-move -Wno-reorder-ctor -Wno-ignored-qualifiers -Wno-bitwise-op-parentheses",
            f"-DCMAKE_INSTALL_PREFIX={SDK_PREFIX}",
        ])
        self._run_cmd(["cmake", "--build", str(SDK_SRC / "build"), f"-j{os.cpu_count() or 4}"])
        self._run_cmd(["cmake", "--install", str(SDK_SRC / "build"), "--prefix", str(SDK_PREFIX)])

        bin_dir = SDK_PREFIX / "bin"
        bin_dir.mkdir(parents=True, exist_ok=True)
        for cand in (SDK_SRC / "out" / PLATFORM_ID / "rexgluerd", SDK_SRC / "out" / PLATFORM_ID / "rexglue"):
            if cand.is_file():
                shutil.copy2(cand, bin_dir / "rexglue")
                os.chmod(bin_dir / "rexglue", 0o755)
                break

        lib_dir = SDK_PREFIX / "lib"
        lib_dir.mkdir(parents=True, exist_ok=True)
        for so in ("librexgpu-nativerd.so", "librexgpu-xenosrd.so", "librexruntimerd.so", "libTracyClientrd.so"):
            for cand in (SDK_SRC / "out" / PLATFORM_ID / so, SDK_PREFIX / "lib64" / so):
                if cand.is_file():
                    shutil.copy2(cand, lib_dir / so)
                    break
        SDK_VERSION_FILE.write_text(f"{compute_sdk_fingerprint()}\n", encoding="utf-8")

    def _verify_portable_toolchain(self) -> bool:
        """Smoke-test that the portable C++23 toolchain is installed and executable."""
        tc_cmake = TOOLCHAIN_PREFIX / "toolchain.cmake"
        cmake_bin = TOOLCHAIN_PREFIX / "bin" / "cmake"
        clang_bin = TOOLCHAIN_PREFIX / "bin" / "clang++"
        if not (tc_cmake.is_file() and cmake_bin.is_file() and clang_bin.is_file()):
            return False
        try:
            res = subprocess.run(
                [str(clang_bin), "--version"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=10,
            )
            return res.returncode == 0
        except Exception:
            return False

    def _try_download_portable_toolchain(self) -> bool:
        """Download & verify portable C++23 toolchain + sysroot from GitHub Releases."""
        if self._verify_portable_toolchain():
            self.log_queue.put(("log", "[2/3] Portable C++23 toolchain already installed and verified."))
            return True

        archive_url = f"{GITHUB_LATEST_DOWNLOAD}/{TOOLCHAIN_ASSET_NAME}"
        sha_url = f"{GITHUB_LATEST_DOWNLOAD}/{TOOLCHAIN_ASSET_NAME}.sha256"
        self.log_queue.put(("progress", (None, f"[2/3] Downloading portable C++23 toolchain ({TOOLCHAIN_ASSET_NAME})...")))

        expected_sha = ""
        try:
            req = urllib.request.Request(sha_url, headers={"User-Agent": f"wasteland-recomp-launcher/{APP_VERSION}"})
            with urllib.request.urlopen(req, timeout=10, context=SSL_CTX) as resp:
                expected_sha = resp.read().decode("utf-8", errors="ignore").strip().split()[0].lower()
        except Exception:
            expected_sha = ""

        with tempfile.TemporaryDirectory(prefix="thaw_tc_dl_") as tmp:
            archive_path = Path(tmp) / TOOLCHAIN_ASSET_NAME
            self.log_queue.put(("log", f"[2/3] Downloading portable toolchain: {archive_url}"))
            try:
                req = urllib.request.Request(
                    archive_url,
                    headers={"User-Agent": f"wasteland-recomp-launcher/{APP_VERSION}"},
                )
                with urllib.request.urlopen(req, timeout=120, context=SSL_CTX) as resp:
                    total = int(resp.headers.get("Content-Length") or 0)
                    done = 0
                    h = hashlib.sha256()
                    with archive_path.open("wb") as out:
                        while True:
                            chunk = resp.read(256 * 1024)
                            if not chunk:
                                break
                            out.write(chunk)
                            h.update(chunk)
                            done += len(chunk)
                            if total > 0:
                                pct = done * 100.0 / total
                                self.log_queue.put((
                                    "progress",
                                    (pct, f"[2/3] Downloading toolchain: {pct:.0f}% ({done / 1048576:.1f}/{total / 1048576:.1f} MB)"),
                                ))
                actual_sha = h.hexdigest().lower()
                if expected_sha and actual_sha != expected_sha:
                    self.log_queue.put(("log", f"[2/3] Toolchain SHA-256 mismatch (expected {expected_sha[:12]}, got {actual_sha[:12]})."))
                    return False

                self.log_queue.put(("progress", (None, "[2/3] Extracting portable C++23 toolchain...")))
                stage = Path(tmp) / "extracted"
                stage.mkdir(parents=True, exist_ok=True)
                with tarfile.open(archive_path, "r:*") as tf:
                    tf.extractall(stage)

                if TOOLCHAIN_PREFIX.exists():
                    shutil.rmtree(TOOLCHAIN_PREFIX, ignore_errors=True)
                TOOLCHAIN_PREFIX.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(stage), str(TOOLCHAIN_PREFIX))

                if not self._verify_portable_toolchain():
                    self.log_queue.put(("log", "[2/3] Portable toolchain verification failed on this host."))
                    return False

                self.log_queue.put(("log", "[2/3] Portable C++23 toolchain installed and verified!"))
                return True
            except Exception as exc:
                self.log_queue.put(("log", f"[2/3] Portable toolchain download failed ({exc})."))
                return False

    def _prepare_thaw_source_dir(self) -> Path:
        """Return writable thaw_rexglue source directory (supports read-only AppImage / ~/.local/opt)."""
        if DATA_DIR == ROOT:
            return ROOT / "thaw_rexglue"
        dst = DATA_DIR / "thaw_rexglue"
        src = ROOT / "thaw_rexglue"
        dst.mkdir(parents=True, exist_ok=True)
        for item in src.iterdir():
            if item.name in ("build", "generated"):
                continue
            target = dst / item.name
            if item.is_dir():
                shutil.copytree(item, target, dirs_exist_ok=True)
            else:
                shutil.copy2(item, target)
        return dst

    def _run_setup_worker(
        self,
        iso_path: Path,
        force_rebuild: bool,
        build_sdk_from_source: bool = False,
        use_portable_toolchain: bool = False,
    ) -> None:
        try:
            s1, s2, s3 = self._is_ready()

            # ---- Step 1: Extract ISO (pure Python XDVDFS) & Verify default.xex ONCE ----
            if not s1:
                self.log_queue.put(("badge", (1, "running")))
                xex_path = GAME_DATA / "default.xex"
                if not xex_path.is_file():
                    self.log_queue.put(("log", f"[1/3] Extracting Xbox 360 ISO: {iso_path.name}"))
                    # Clean any stale AUDIO_TS/VIDEO_TS from previous 7z attempts
                    for bad in ("AUDIO_TS", "VIDEO_TS"):
                        bp = GAME_DATA / bad
                        if bp.exists():
                            shutil.rmtree(bp, ignore_errors=True)

                    def on_prog(done_f: int, tot_f: int, done_b: int, tot_b: int, cur: str) -> None:
                        pct = (done_b * 100.0 / tot_b) if tot_b else 100.0
                        mb_d = done_b / (1024 * 1024)
                        mb_t = tot_b / (1024 * 1024)
                        self.log_queue.put((
                            "progress",
                            (pct, f"[1/3] Extracting ISO: {pct:.0f}% ({done_f}/{tot_f} files · {mb_d:.0f}/{mb_t:.0f} MB)"),
                        ))

                    files, nbytes = xdvdfs.extract_iso(iso_path, GAME_DATA, on_prog)
                    self.log_queue.put(("log", f"[1/3] Extracted {files} files ({nbytes / (1024*1024):.1f} MB)."))

                if not xex_path.is_file():
                    raise RuntimeError("default.xex not found after extraction! Is this a valid THAW Xbox 360 ISO?")

                self.log_queue.put(("progress", (None, "[1/3] Verifying default.xex SHA-256...")))
                actual = hashlib.sha256(xex_path.read_bytes()).hexdigest()
                if actual != EXPECTED_XEX_SHA256:
                    raise RuntimeError(
                        f"default.xex SHA-256 mismatch!\nExpected: {EXPECTED_XEX_SHA256}\nActual:   {actual}\n"
                        "Required: Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It) [415607D4]"
                    )
                VERIFY_MARKER.write_text(f"sha256={actual}\n", encoding="utf-8")
                self.log_queue.put(("log", "[1/3] Verification PASSED! You can now delete/archive the .iso file."))
                self.log_queue.put(("badge", (1, "done")))

            # ---- Step 2: ReXGlue Native Vulkan SDK (+ Portable Toolchain if host lacks build tools) ----
            if force_rebuild or not s2:
                self.log_queue.put(("badge", (2, "running")))
                sdk_ok = False
                if not build_sdk_from_source:
                    sdk_ok = self._try_download_prebuilt_sdk()
                if not sdk_ok:
                    missing_src = self._check_dependencies(need_sdk_source=True)
                    if missing_src:
                        raise RuntimeError(
                            "Prebuilt SDK unavailable and source build requires: " + ", ".join(missing_src)
                        )
                    self._build_sdk_from_source()
                self.log_queue.put(("badge", (2, "done")))

            if (force_rebuild or not s3) and use_portable_toolchain:
                if not self._try_download_portable_toolchain():
                    distro, cmd = detect_linux_distro()
                    raise RuntimeError(
                        f"Portable toolchain download failed and host is missing build tools.\n"
                        f"Detected OS: {distro}\nRun:\n  {cmd}"
                    )

            # ---- Step 3: Recompile default.xex, Patch & Build THAW ----
            if force_rebuild or not s3:
                self.log_queue.put(("badge", (3, "running")))
                self.log_queue.put(("progress", (None, "[3/3] Recompiling default.xex & building THAW...")))
                thaw_src = self._prepare_thaw_source_dir()
                rexglue_bin = SDK_PREFIX / "bin" / ("rexglue.exe" if IS_WINDOWS else "rexglue")
                if not (thaw_src / "generated" / "default" / "sources.cmake").is_file():
                    codegen_env: dict[str, str] | None = None
                    if not IS_WINDOWS:
                        prev_ld = os.environ.get("LD_LIBRARY_PATH", "")
                        codegen_env = {
                            "LD_LIBRARY_PATH": f"{SDK_PREFIX / 'lib'}:{prev_ld}" if prev_ld else str(SDK_PREFIX / "lib")
                        }
                    self._run_cmd([str(rexglue_bin), "codegen", str(thaw_src / "thaw_manifest.toml")], cwd=thaw_src, extra_env=codegen_env)
                self._run_cmd([
                    sys.executable,
                    str(thaw_src / "apply_recomp_patches.py"),
                    str(thaw_src / "generated" / "default"),
                ])

                build_env: dict[str, str] | None = None
                cmake_exe = "cmake"
                cmake_cfg = [
                    cmake_exe, "-S", str(thaw_src), "-B", str(THAW_BUILD), "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                    f"-DCMAKE_PREFIX_PATH={SDK_PREFIX}",
                ]
                if not IS_WINDOWS and use_portable_toolchain and self._verify_portable_toolchain():
                    cmake_exe = str(TOOLCHAIN_PREFIX / "bin" / "cmake")
                    cmake_cfg[0] = cmake_exe
                    cmake_cfg.extend([
                        f"-DCMAKE_TOOLCHAIN_FILE={TOOLCHAIN_PREFIX / 'toolchain.cmake'}",
                        f"-DPython3_EXECUTABLE={sys.executable}",
                    ])
                    prev_path = os.environ.get("PATH", "")
                    build_env = {"PATH": f"{TOOLCHAIN_PREFIX / 'bin'}:{prev_path}"}
                elif not IS_WINDOWS:
                    cmake_cfg.extend([
                        "-DCMAKE_CXX_COMPILER=clang++",
                        "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1",
                    ])

                self._run_cmd(cmake_cfg, extra_env=build_env)
                self._run_cmd([cmake_exe, "--build", str(THAW_BUILD), f"-j{os.cpu_count() or 4}"], extra_env=build_env)

                if IS_WINDOWS:
                    for dll in (SDK_PREFIX / "lib").glob("*.dll"):
                        shutil.copy2(dll, THAW_BUILD / dll.name)
                else:
                    for so in (SDK_PREFIX / "lib").glob("*.so"):
                        dst = THAW_BUILD / so.name
                        if dst.exists() or dst.is_symlink():
                            dst.unlink()
                        shutil.copy2(so, dst)
                    # Bundle portable runtime libs (FFmpeg, OpenSSL, zlib) next to `thaw`
                    # so the compiled binary survives SteamOS updates with zero system deps.
                    rt_dir = TOOLCHAIN_PREFIX / "runtime_libs"
                    if use_portable_toolchain and rt_dir.is_dir():
                        for so in rt_dir.glob("*.so*"):
                            dst = THAW_BUILD / so.name
                            if dst.exists() or dst.is_symlink():
                                dst.unlink()
                            shutil.copy2(so, dst)
                self.log_queue.put(("badge", (3, "done")))

            self.log_queue.put(("done", (True, "")))
        except Exception as exc:
            self.log_queue.put(("log", f"[ERROR] {exc}"))
            self.log_queue.put(("done", (False, str(exc))))


if __name__ == "__main__":
    app = ThawLauncher()
    app.mainloop()
