# macOS Port — Working Notes

Status and design notes for porting **brow6el** (a Linux terminal browser built on
CEF offscreen rendering) to macOS. This is a living document — update it as the port
progresses so future sessions can pick up where we left off.

Upstream (`tangled.org/janantos.tngl.sh/brow6el`, formerly `codeberg.org/janantos/brow6el`)
targets Linux only (Ubuntu/Debian/Arch).
This work happens on the public fork `github.com/mkasa/brow6el`, branch **`main`**
(the `macos-port` branch it started on has been merged and deleted).

## TL;DR — current state

| Piece | Status |
|-------|--------|
| `download_cef.sh` (fetch CEF + build wrapper) | ✅ Done, verified on Apple Silicon |
| Source portability (X11, clipboard, terminal I/O) | ✅ Portable |
| `/proc/self/exe` → macOS exe-path shim | ✅ Done (`src/platform_paths.h`, 4 call sites) |
| `std::__gcd` → `std::gcd` (libc++ portability) | ✅ Done |
| CMake macOS `.app` bundle + Helper processes | ✅ Done, builds `build/brow6el.app` |
| Launch path (`run_brow6el.sh`) | ✅ Done (generated launcher) |
| CEF init + helper subprocesses + page load | ✅ Verified (loads example.com, status 200) |
| End-to-end render in a Sixel/Kitty terminal | ✅ Verified by user (yahoo.co.jp rendered as expected) |
| macOS User-Agent string | ✅ Done (`Macintosh; Intel Mac OS X 10_15_7`) |
| README macOS build instructions | ✅ Done |
| Prebuilt packages (Homebrew on macOS, mise on Linux) | ✅ Done (ad-hoc signed; see Step 6) |

## Why macOS is different from Linux (the core issue)

CEF ships completely different artifacts per OS:

- **Linux:** `Release/libcef.so` — a plain shared library the executable links/loads via
  `LD_LIBRARY_PATH`. Subprocesses reuse the **same executable** (`browser_subprocess_path`
  points at self; `main()` early-returns from `CefExecuteProcess`).
- **macOS:** `Release/Chromium Embedded Framework.framework/` — a framework bundle, no
  `.so`. CEF requires an **`.app` bundle** with the framework in `Contents/Frameworks/`,
  the framework **loaded dynamically** at runtime (`CefScopedLibraryLoader`, compiled from
  `cef_scoped_library_loader_mac.mm`), and **separate Helper `.app` bundles** for the
  render/GPU/etc. subprocesses (the main app cannot be its own helper). This is the
  canonical `cefsimple`-on-macOS layout.

Good news from the source recon: the app logic is largely portable already —
**no X11**, clipboard uses terminal **OSC‑52 escapes**, terminal handling is POSIX
`termios`/`ioctl`. The port is concentrated in **CEF packaging**, not app logic.

## CEF versions (per platform, same Chromium)

All platforms use the **same CEF and Chromium (`154.0.8037.94`)**, so `CMakeLists.txt` /
sources stay consistent. (Beta builds used to differ in their build hash per platform.)

| Platform slug | CEF version |
|---------------|-------------|
| `linux64` / `linuxarm64` | `154.0.33+ga03e714+chromium-154.0.8037.94` |
| `macosarm64` / `macosx64` | `154.0.33+ga03e714+chromium-154.0.8037.94` |

Builds come from `https://cef-builds.spotifycdn.com/` (stable channel, `_minimal`). To find
the matching mac build for a new Chromium version, query
`https://cef-builds.spotifycdn.com/index.json` (keys: `macosarm64`, `macosx64`).

## Work log

### Step 1 — `download_cef.sh` (DONE)
Made the script OS-aware via `uname -s` / `uname -m`:
- Linux path unchanged (same version, `linux64`/`linuxarm64`, `sha1sum`, `nproc`).
- macOS (`Darwin`): selects `macosarm64`/`macosx64`, uses `shasum -a 1` and
  `sysctl -n hw.logicalcpu`, passes `-DPROJECT_ARCH=arm64`/`x86_64` to the wrapper build.
- Verified end-to-end on `arm64`: downloads ~121 MB, checksum OK, `libcef_dll_wrapper.a`
  builds cleanly.

### Step 2 — App code + CMake bundle (DONE)
- **`src/platform_paths.h`** (new): `platform::executablePath()` / `executableDir()`
  (`_NSGetExecutablePath` on macOS, `readlink` on Linux) and `resourceDir()`
  (`Contents/Resources` on macOS, exe dir on Linux). Replaced the 4 `/proc/self/exe`
  sites in `main.cpp`, `browser_client.cpp`, `input_handler.cpp`, `user_scripts.cpp`.
- **`main.cpp`**: on macOS, load the framework at the top of `main()` via
  `CefScopedLibraryLoader::LoadInMain()`; skip `browser_subprocess_path` /
  `resources_dir_path` / `locales_dir_path` (macOS finds helpers + resources
  automatically inside the bundle/framework).
- **`src/process_helper_mac.mm`** (new): tiny helper entry point —
  `LoadInHelper()` + `CefExecuteProcess(nullptr)`.
- **`src/sixel_renderer.cpp`**: `std::__gcd` (libstdc++ internal) → `std::gcd`
  (`<numeric>`, C++17) — libc++ has no `__gcd`.
- **`CMakeLists.txt`**: `if(OS_MAC)` branch builds `brow6el.app` (MACOSX_BUNDLE),
  links only the wrapper `.a` + `CEF_STANDARD_LIBS` (framework loaded at runtime),
  runs `COPY_MAC_FRAMEWORK`, copies resources into `Contents/Resources`, and loops
  over `CEF_HELPER_APP_SUFFIXES` to build + embed the 5 Helper `.app`s. Linux path
  unchanged. `link_directories(${SIXEL_LIBRARY_DIRS})` so Homebrew libsixel is found.
- **`mac/Info.plist.in`, `mac/helper-Info.plist.in`, `mac/run_brow6el_mac.sh.in`**
  (new): plist templates + a launcher that execs the in-bundle binary directly (keeps
  the tty attached — required for a terminal app; `open` would detach it).
- **`build.sh`**: OS-aware (portable CPU count, skip Linux `libcef.so` strip,
  pass `-DPROJECT_ARCH` on mac).
- **Verified**: `build/brow6el.app` builds; `--version` loads the framework;
  a forced-graphics run spawns Helper subprocesses, initializes CEF, and loads
  `https://example.com` (status 200) with bundled JS injected.

### Step 3 — Polish (DONE)
- `src/version.h.in`: macOS User-Agent (`Macintosh; Intel Mac OS X 10_15_7`, matching
  Chrome's frozen platform token) behind `#ifdef __APPLE__`; Linux UA unchanged.
- `README.md`: added macOS (Homebrew) build dependencies + notes.
- Render test confirmed by the user on a real terminal (yahoo.co.jp rendered fine).

### Step 4 — Keychain prompt + scroll fixes (DONE)
- **macOS Keychain prompt** (`src/browser_app.h`): Chromium stores its cookie/password
  encryption key in the login Keychain ("Chrome Safe Storage"). Because brow6el is
  ad-hoc code-signed and **re-signed on every build**, macOS treats each build as a new
  app and repeatedly prompts for the Keychain password on startup. Added
  `command_line->AppendSwitch("use-mock-keychain")` under `#ifdef __APPLE__` so no OS
  Keychain access is needed (brow6el defaults to a temporary profile anyway).
  - **Important gotcha:** this password dialog also *blocks* `CefInitialize` in headless
    / background runs — helpers stall at 1 and pages never load. If automated testing
    ever hangs at startup again, suspect a blocking Keychain (or other GUI) prompt.
- **Scrolling** (`src/input_handler.*`): `j`/`k` and the `↑`/`↓` arrows were sending
  arrow key events to the page, which don't scroll in offscreen rendering (they arrive
  as if to an editable field — `sendKeyEvent` hardcodes `focus_on_editable_field = 1`).
  Changed `j`/`k` and STANDARD-mode arrows to `SendMouseWheelEvent` (via a new
  `getLineScrollAmount()`), matching how `g`/`t` already scrolled. This is a shared
  (non-macOS-guarded) fix — it improves Linux too. Verified: `g`, `t`, `j`, `k`, `↑`,
  `↓` all repaint the viewport on a tall page.

### Step 5 — macOS special-key fix (Backspace/Enter/Tab/arrows in forms) (DONE)
- **Symptom:** in a text field, typing worked but **Backspace and Ctrl-H did nothing**.
- **Cause** (`src/input_handler.cpp`, `sendKeyEvent`): `native_key_code` was set to the
  **Windows** virtual-key code. On macOS `CefKeyEvent.native_key_code` is a **macOS**
  (Carbon `kVK_*`) keycode. `VK_BACK` is `0x08`, but macOS keycode `8` is the physical
  **'C'** key — so Chromium saw Backspace as `keyCode=67, key=Unidentified` and never ran
  delete-backward. All synthesized special keys were mis-mapped (`VK_UP 0x26` → macOS 'j',
  etc.).
- **Fix:** added `MacNativeKeyCode()` (VK → macOS keycode) and, under `#ifdef __APPLE__`,
  set `native_key_code` from it in the special-key path. Verified: a focused field goes
  `HELLO → HELL → HEL → HE` on Backspace/Ctrl-H, with `key=Backspace keyCode=8`. Also
  repairs Enter/Tab/Escape/Delete/arrow keys in forms on macOS. Character typing is
  unaffected (it uses CHAR events + the `character` field).

### Step 6 — Distribution as prebuilt packages (DONE)
Users install with:

```sh
brew install mkasa/tap/brow6el      # macOS, Apple Silicon and Intel
mise use -g github:mkasa/brow6el    # Linux, x86_64 and arm64
```

- Pushing a `v*` tag runs `.github/workflows/release.yml`. It builds the four
  packages with `tools/package_release.sh`: macOS on arm64 (`macos-26`) and
  Intel (`macos-15-intel`) runners, Linux inside an AlmaLinux 8 container
  (`tools/build_release_linux.sh`, GCC Toolset 14), so the Linux binary needs
  only glibc 2.28 (RHEL 8 and newer). It then publishes a GitHub Release with
  `SHA256SUMS` and, with the `HOMEBREW_TAP_TOKEN` secret, rewrites
  `Formula/brow6el.rb` in **`github.com/mkasa/homebrew-tap`**
  (`tools/homebrew_formula.sh`). A manual run (`workflow_dispatch`) only builds
  the packages as artifacts.
- Package layout: `brow6el-<os>-<arch>/bin/brow6el` (launcher),
  `bin/brow6el-open` (`tools/brow6el-open`: opens web pages in a tmux pane),
  `libexec/brow6el.app` (macOS) or `libexec/brow6el/` (Linux, CEF's run-time
  files next to the binary), `share/doc/brow6el/` (LICENSE plus the license
  texts `tools/collect_licenses.sh` gathers, including CEF's `CREDITS.html`).
- libsixel is built from source (`tools/build_libsixel.sh`) and linked
  statically; the script fails if the binary links libsixel dynamically or,
  on macOS, anything under `/opt/homebrew` or `/usr/local`.
- The formula only unpacks the package and needs no build tools. The bundle is
  ad-hoc signed; Homebrew does not quarantine formula downloads, so
  Gatekeeper does not block it and no notarization is needed.
- macOS packaging gotchas:
  - CMake reads the Chromium version from `cef_binary/include/cef_version.h`
    (it used to glob `cef_binary*chromium*` directory names, which picked a
    stale version when several CEF downloads sat side by side).
  - `-DBROW6EL_VERSION_OVERRIDE=<version>` sets the version from the tag.
  - `preserve_rpath` + re-signing CEF's bundled dylibs (`libcef_sandbox`,
    `libvulkan`; `libEGL`/`libGLESv2` up to CEF 148): their install IDs are
    relative (`./libvulkan.dylib`) and Homebrew's linkage fixer can't rewrite
    them to the too-long opt path. `package_release.sh` sets their IDs to
    `@rpath/...` and re-signs them ad-hoc, and `preserve_rpath` in the formula
    tells Homebrew to leave `@rpath` IDs alone.
- History: v0.4.0 was installed from a build-from-source tap,
  `github.com/mkasa/homebrew-brow6el` (`brew install mkasa/brow6el/brow6el`),
  now archived. v0.4.1 moved to the prebuilt packages; its Linux packages were
  built on Ubuntu 22.04 and needed glibc 2.35, which v0.4.2 lowered to 2.28.

### Step 7 — Rendering speed: Kitty first, shared-memory transport (IN PROGRESS)

Profiling showed Sixel encoding is the bottleneck: libsixel takes ~120 ms per
1600×1000 frame and ~420 ms per full-screen Retina frame, and it runs on CEF's
UI thread. Changes so far:
- **Kitty is always used when the terminal supports it** (`main.cpp`),
  whatever `graphics_protocol` in `browser.conf` says. `--sixel` still opts out.
- **Shared-memory transmission (`t=s`)**. At startup
  `TerminalDetector::checkKittyShmSupport()` sends an `a=q` probe backed by a
  1×1 POSIX shm object. If the terminal replies OK, `KittyRenderer` writes
  each frame as RGBA into a fresh shm object and sends only its name, instead of
  ~23 MB of base64 per Retina frame. If the probe fails, frames go out as base64
  as before. `BROW6EL_KITTY_SHM=0` forces base64. Leftover shm objects are
  unlinked after 2 s. Startup prints `Kitty transmission: ...`.
- **zlib for base64 frames**. When frames go out as base64 (no shared memory,
  e.g. over SSH), they are zlib-compressed at `Z_BEST_SPEED` and sent with
  `o=z`; a frame that doesn't shrink goes out raw. `BROW6EL_KITTY_ZLIB=0`
  turns compression off.
- Removed the per-frame `/tmp/kitty_render.log` fopen from the Kitty hot path.
- Linux: link `rt` for `shm_open` on older glibc.
- **Partial updates (dirty regions)**. A full frame is the base image
  (`z=-1000`). Later paints send only CEF's dirty rects, grown to whole cells,
  as small patch images stacked above it at increasing z. A patch deletes older
  patches it fully covers. A full frame (which drops all patches) is sent
  instead when more than half the screen changed (scrolling, navigation),
  after 64 patches, on forced renders, or after a paint was skipped while a
  dialog was open. Each update is wrapped in synchronized output (`?2026`).
  `BROW6EL_KITTY_PARTIAL=0` forces full frames. Startup prints `Kitty updates: ...`.
- Full frames now delete the previous base image instead of leaving both
  double-buffer images placed at the same z.

Still to do: move encoding off the CEF UI thread, event-driven message pump
(`external_message_pump`).

## Remaining work

The port and its distribution are complete; rendering-speed work continues
under Step 7. A universal binary is not needed: each release ships separate
arm64 and Intel packages, and Homebrew picks the matching one.

## Build (macOS)

```bash
./download_cef.sh                       # OS-aware; fetches macOS CEF + builds wrapper
./build.sh                              # produces build/brow6el.app
./build/run_brow6el.sh https://example.com   # run in a Sixel/Kitty terminal
```

## Keeping in sync with upstream

```bash
git fetch upstream               # tangled original
git merge upstream/main          # or rebase
```
Remotes: `origin` = GitHub fork (push here), `upstream` = Tangled original
(`https://tangled.org/janantos.tngl.sh/brow6el`; Codeberg is archived). The
`upstream` remote fetches no tags (`remote.upstream.tagOpt --no-tags`): its
`v*` tags must not be pushed here, where a `v*` tag starts a release.
