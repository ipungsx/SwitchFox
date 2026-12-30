# Changelog

All notable changes to **SwitchFox** (formerly Firefox2Switch) are documented in this file.

## [v2.2.35]

### Fixed
- **Horizon OS `KMemoryBlock` (`9200`) exhaustion (`gx/host_nx.c`, `gx/gmem.c`)**:
  - Updated `pool_take()` in `gx/host_nx.c` to keep top-of-pool slots strictly exact `1 MB` multiples (eliminating `4–16 KB` gaps left by `960–1020 KB` allocations that prevented Horizon OS block merging), step `> 1 MB` requests down to `1 MB` chunks before splitting, and select the largest free run instead of lowest `4 KB` crumbs in the fragmented fallback.
  - Updated `sweep()` and `release_data()` in `gx/gmem.c` to coalesce consecutive all-zero `1 MB` runs into a single `host_decommit()` and skip splitting contiguous committed mappings when `!host_blocks_ok()` (`kernel_blocks >= 6000`).

## [v2.2.34]

### Fixed
- **OOM with >1.5 GB of discarded RW pages kept (`gx/gmem.c`)**: Extended `sweep()` to safely reclaim whole 1 MB `DATA_UNIT`s that are `RW` and all zeroes (from small `< 64 KB` `MADV_DONTNEED` purges) by briefly setting them `Perm_R` under `lock` to block concurrent guest writes, re-verifying zeroes, and decommitting (re-committed zeroed on demand by `gmem_fault()`). Lowered critical-memory (`>= 95%`) `MADV_DONTNEED` / `MADV_FREE` decommit threshold to `256 KB` when `host_blocks_ok()` has `KMemoryBlock` headroom. Includes `v2.2.31` (landscape-only lock, cursor-trail fix), `v2.2.32` (720p docked default), and `v2.2.33` (`BaseScript::isModule()` dynamic `import()` crash fix).

## [v2.2.33]

### Fixed
- **Dynamic `import()` crash after GC relazification (`gx/build-firefox.sh`)**: Patched `BaseScript::isModule()` in `libxul.so` to return `false` instead of hitting `MOZ_RELEASE_ASSERT(idx < storage_.size())` (`SIGSEGV` at `far 0`) when `JS::FinishDynamicModuleImport` checks a non-module calling script whose `data_` was relazified to `nullptr` during low-memory GC. Includes `v2.2.31` (landscape-only lock, Software WebRender cursor-trail fix) and `v2.2.32` (720p docked default).

## [v2.2.32]

### Changed
- **Docked TV mode defaults to 720p (`gx/launcher/main.c`)**: Changed `settings.hires` default from `1` (`1080p`) to `0` (`720p` via `-l`) for faster Software WebRender and lower memory usage when docked (1080p remains optional in Settings). Includes `v2.2.31`'s landscape-only lock and Software WebRender cursor-trail fix.

## [v2.2.31]

### Fixed
- **Software WebRender cursor trails (`gx/host_nx.c`)**: Added `glClear()` and disabled `GL_BLEND` when drawing the base browser page quad in `sw_composite_and_show()` so transparent/resized frames never leave stacked cursor trails on screen.

### Changed
- **Landscape-only orientation (`gx/wl.c`, `gx/overlay.c`)**: Locked SwitchFox to landscape (`1280x720` / `1920x1080`) and removed the Portrait toggle from the `+` overlay menu.

## [v2.2.30]

### Fixed
- **SQLite / `profile.ext4` write permission crash (`gx/host_nx.c`)**: Staged `image_request()` writes through a private 64 KB bounce buffer before `fwrite()`. Previously, writes `>= 64 KB` bypassed stdio buffering and passed LKL RAM directly to Horizon OS `fsFileWrite` IPC, which temporarily marks the source pages `Perm_R` and caused `exception 0x101` (`esr 0x9200004f`) when SQLite (`sqldb`) wrote to the same LKL page cache concurrently.

## [v2.2.29]

### Fixed
- **Long-session `KMemoryBlock` exhaustion (`gx/host_nx.c`)**: Tightened `host_blocks_ok()` from `< 7700` to `< 6000` blocks with a 10-second rate-limited `recount_kernel_blocks()`, stopping sub-1 MB block splitting earlier and signaling Firefox's `/proc/meminfo` memory-pressure cleanup well before Horizon OS's `9200` block cap (preventing `wr_renderer_render: OutOfMemory` freezes in long Software WebRender sessions). Includes `v2.2.27`'s `0xd401` VA-collision retry and `v2.2.28`'s smooth 60 FPS pointer restoration.

## [v2.2.28]

### Fixed
- **Smooth 60 FPS pointer restored (`gx/host_nx.c`)**: Restored `POINTER_TICK_NS` (`8 ms`) and `POINTER_LATE_NS` (`16 ms`) so cursor movement in Hardware WebRender is smooth again (reverts `v2.2.26`'s 33 ms / 100 ms throttling while keeping the `15 s` JS slow-script watchdog and `v2.2.27`'s `0xd401` VA-collision fix).

## [v2.2.27]

### Fixed
- **False OOM crash (`0xd401`) on host VA collision (`gx/host_nx.c`, `gx/gmem.c`)**: When Horizon OS maps a host region inside the guest address space after startup, `host_commit()` now returns `-2` for destination VA collisions and `do_mmap()` marks the colliding range `PG_HOLE` and retries at a fresh free address instead of returning `-ENOMEM` while >1 GB of RAM is still free.

## [v2.2.26]

### Fixed
- **100% CPU webpage JS hang (`gx/build-firefox.sh`)**: Changed `dom.max_script_run_time` from `0` (infinite) to `15` seconds so runaway webpage JavaScript is interrupted by Firefox's slow-script watchdog instead of permanently freezing the single-process UI.
- **Reduced dual-thread `NWindow` contention (`gx/host_nx.c`)**: Raised `POINTER_TICK_NS` (`8 ms` -> `33 ms`) and `POINTER_LATE_NS` (`16 ms` -> `100 ms`) so `pointer_painter` only paints over `NWindow` when Firefox is idle instead of competing with `Renderer` for `gl_screen_lock` and VSync swaps during active rendering.

## [v2.2.25]

### Fixed
- **Hardware WebRender clean fallback to Software WebRender (`gx/glwin.c`, `gx/host_nx.c`)**: Capped Switch 1 `recreate_screen()` to 1 attempt, aborted `gl_screen()` immediately on `EGL_BAD_ALLOC` (`0x3003`), and returned `EGL_FALSE` from `glwin_swap()` when `screen` fails so Firefox falls back to Software WebRender (`SW-WR`) cleanly instead of looping into a Mesa host crash (`exception 0x101`).
- **Software WebRender focus pause (`gx/host_nx.c`)**: Updated `host_present()` to use `host_screen_paused()` so Software WebRender skips `eglSwapBuffers` during both `swkbd` and unfocused/HOME/sleep transitions.

## [v2.2.24]

### Fixed
- **Hardware WebRender `0x300d` / `0x300b` Mesa crash on heavy pages (`gx/glwin.c`)**: Switched Switch 1 `eglSwapInterval` from `0` to `1` (VSync-paced 60 Hz) so heavy pages do not overflow `NWindow` buffer slots, and immediately drop any broken `screen` surface when `recreate_screen()` is in its 500 ms cooldown so `prepare()` never hammers `eglMakeCurrent` on a dead surface.

## [v2.2.23]

### Fixed
- **Hardware WebRender Mesa crash during `swkbd` / focus transitions (`gx/host_nx.c`, `gx/glwin.c`)**: Added `host_screen_paused()` so `present()` and `glwin_repaint()` pause `NWindow` EGL calls while `swkbdShow()` is open (draining any in-flight `eglSwapBuffers` first) or while the app is out of focus (`appletGetFocusState() != AppletFocusState_InFocus`), and fixed `recreate_screen()` to keep `screen = NULL` if `eglMakeCurrent` fails so Mesa is never hammered on a bad surface.

## [v2.2.22]

### Fixed
- **Hardware WebRender `0x300d` / `0x300b` Mesa host crash (`gx/glwin.c`)**: Added rate-limited `recreate_screen()` that destroys and recreates only the invalidated `NWindow` `EGLSurface` without touching Firefox's Pbuffer `canvas`, stopping 60 Hz `eglMakeCurrent` retry loops on a dead surface that crashed Mesa's `Renderer` thread (`exception 0x101`).

## [v2.2.21]

### Changed
- **Disabled Session Restore & crash recovery (`gx/build-firefox.sh`)**: Disabled `browser.sessionstore.resume_from_crash`, crash-recovery tab/form serialization (`privacy_level = 2`, `max_serialize_back/forward = 0`), and cross-session closed-tab persistence to save RAM, reduce `profile.ext4` writes, and prevent crash-restore loops.

## [v2.2.20]

### Added
- **Launcher-to-Firefox bookmark sync (`gx/host_nx.c`, `gx/build-firefox.sh`)**: Automatically syncs bookmarks saved in Launcher's **My sites** (`sdmc:/switch/SwitchFox/sites.ini`) into Firefox's `ManagedBookmarks` folder (**My sites**) on every boot via `/tmp/policies.json`, keeping additions, edits, and deletions in sync without duplicating entries or risking `places.sqlite` corruption.

### Fixed
- **96-thread limit crash / media hang (`gx/build-firefox.sh`)**: Disabled WebRender's low-priority thread pool (`gfx.webrender.enable-low-priority-pool = false`), eliminating `WRWorkerLP` plus every per-window/popup `WRSceneBuilderLP` thread (saving 5+ Horizon OS threads during popup + media playback so Firefox does not hit Switch's 96-thread limit).
- **LKL memory starvation hang (`gx/host_nx.c`, `gx/gsys.c`, `gx/gmem.c`)**: Raised `KERNEL_MEM_MB` from `128 MB` to `160 MB` (still keeping `1904 MB` guest RAM, +32 MB over `v2.2.18`) and proactively drop LKL's redundant page cache (`drop_caches = 1`) after large `>= 8 MB` file mappings (`libxul.so`, `omni.ja`).
- **Minimal FFmpeg bitstream filters (`gx/docker/Dockerfile`)**: Enabled `h264_mp4toannexb`, `aac_adtstoasc`, and `vp9_superframe` bitstream filters in minimal FFmpeg 5.1.6.

### Changed
- **Removed Firefox AI Controls & dead binaries (`gx/build-firefox.sh`, `gx/host_nx.c`)**: Disabled and locked `GenerativeAI` (Chatbot, Link Previews, Smart Tab Groups) via enterprise policy and prefs, and stripped `libmozinference.so` plus unused subprocess-only binaries (`crashreporter`, `crashhelper`, `pingsender`, `gmp-clearkey`, `glxtest`, `vaapitest`, `vulkantest`, `v4l2test`), saving ~7.1 MB in `switchfox.ext4`.

## [v2.2.19]

### Changed
- **Major RAM footprint reduction (~300–450 MB saved without breaking core browsing or video)**:
  - **Minimal decoder-only FFmpeg 5.1.6 (`gx/docker/Dockerfile`, `gx/build-firefox.sh`)**: Replaced Debian's ~125 MB bloated `libavcodec.so.59` dependency tree (`libicudata`, `libcodec2`, `librsvg`, `libSvtAv1Enc`, `libx264`, `libx265`, `libaom`, `librav1e`, `libjxl`, etc.) with a ~3.5 MB decoder-only `libavcodec.so.59`/`libavutil.so.57`/`libswresample.so.4` (`h264`, `aac`, `mp3`, `opus`, `vorbis`, `vp8`, `vp9`, `flac`, `pcm`), preserving full NVDEC H.264 bridge compatibility.
  - **Disabled WebGL in Hardware WebRender (`gx/host_nx.c`)**: Keeps 60fps Hardware WebRender and video playback while preventing 16x16 WebGL contexts from exhausting Mesa host heap.
  - **Disabled unused Firefox background/desktop subsystems (`gx/build-firefox.sh`)**: Disabled Service Workers, Web Push, Web Notifications, WebRTC (`media.peerconnection`), Reader Mode parser, Hunspell spellchecker, PDF.js, DevTools, and OpenType SVG fonts.
  - **Trimmed LKL kernel RAM (`gx/host_nx.c`, `gx/gsys.c`)**: Reduced `KERNEL_MEM_MB` from `192 MB` to `128 MB` (+64 MB physical RAM returned to SwitchFox heap) with matching LKL cache-drop thresholds (`64 MB` / `32 MB`).

## [v2.2.18]

### Fixed
- **Hardware WebRender + WebGL crash (`v2.2.17` regression)**:
  - Restored `HEAP_KEPT_HW` in `gx/host_nx.c` from `640 MB` back to `768 MB` (proven stable across `v2.2.14`/`v2.2.15`) so Mesa 26.3.1 has enough host heap when creating WebGL (`16x16`) contexts alongside Hardware WebRender and NVDEC, while keeping all `v2.2.16`/`v2.2.17` `/proc/meminfo` pressure signaling and `>= 95%` RAM auto-cleanup intact.

## [v2.2.17]

### Added
- **Automatic RAM cleanup at >= 95% usage (`gx/host_nx.c`, `gx/gmem.c`, `gx/build-firefox.sh`)**:
  - Added `host_memory_critical()` (`>= 95%` guest RAM used) triggering proactive `sweep()` + LKL `/proc/sys/vm/drop_caches` (`3`) with a 5-second cooldown in `gmem_mmap()`, plus guarded `>= 512 KB` `mozjemalloc` reclaim under critical pressure.
  - Escalated `/proc/meminfo` pressure signaling (`MemAvailable = 64 MB` at `>= 90%` RAM, `16 MB` at `>= 95%` RAM or tight `KMemoryBlock` headroom).
  - Configured Firefox to react immediately under low memory (`browser.tabs.min_inactive_duration_before_unload = 30000` ms, `browser.low_commit_space_threshold_mb = 128`, `browser.low_commit_space_threshold_percent = 10`, `image.mem.surfacecache.discard_factor = 2`, `memory.free_dirty_pages = true`, `gc_max_empty_chunk_count = 1`).

## [v2.2.16]

### Fixed
- **Firefox low-memory pressure (`memory-pressure`) never firing on Switch**:
  - Intercepted `/proc/meminfo` in `gx/gsys.c` backed by `host_memory_info()` (`gx/host_nx.c`), exposing SwitchFox's real guest pool `MemTotal` / `MemAvailable` (and reporting low `MemAvailable` when `KMemoryBlock` approaches Horizon OS's limit) instead of LKL's static 192 MB kernel memory. This lets Firefox's built-in memory-pressure observer flush image/JS/media caches and unload background tabs before OOM.
- **Extra guest RAM headroom & reclaim in Hardware WebRender**:
  - Balanced `HEAP_KEPT_HW` in `gx/host_nx.c` from `768 MB` to `640 MB` (+128 MB more guest RAM -> `2000 MB` while keeping +128 MB more host heap than `v2.2.13`).
  - Lowered guarded `mozjemalloc` `MADV_DONTNEED` reclaim threshold in `gx/gmem.c` from `960 KB` to `768 KB` (strictly gated by `low && host_blocks_ok()`).

## [v2.2.15]

### Fixed
- **Comprehensive OOM (`out of guest memory`, `0 MB given back`) & `KMemoryBlock` fragmentation (`9727` records) fix**:
  - **Pool alignment (`gx/host_nx.c`)**: Routed `>= 960 KB` (`240+` pages, including Firefox's `1020 KB` stacks/buffers and `1008 KB` `mozjemalloc` chunks) to 1 MB-aligned top-of-pool slots in `pool_take()`, stopping hundreds of ~1 MB allocations from fragmenting the small-alloc region.
  - **Guarded `mozjemalloc` chunk reclaim (`gx/gmem.c`, `gx/host_nx.c`)**: Added `host_blocks_ok()` (`kernel_blocks < 7700`) and reclaimed full `mozjemalloc` chunk tails (`>= 960 KB`, catching 1008 KB purges after the 16 KB chunk header) under low memory only while `KMemoryBlock` headroom is safe.
  - **Lazy demand-commit (`gx/gmem.c`)**: Made fresh `>= 2 MB` anonymous RW `mmap()` mappings commit lazily per 1 MB `DATA_UNIT` in `gmem_fault()` instead of eagerly committing untouched pages.
  - **Tighter Firefox RAM & GC ceilings (`gx/build-firefox.sh`)**: Lowered media/memory/surface caches (`16 MB` / `8 MB`), lowered SpiderMonkey GC high-water mark (`16 MB`) and heap growth max (`125%`), and enabled `javascript.options.mem.notify`.

## [v2.2.14]

### Fixed
- **Hardware WebRender + NVDEC host heap exhaustion (`0x300b` -> `exception 0x101`)**:
  - Reduced `SHARED_BUDGET` in `gx/host_nx.c` from `384 MB` (sized for multi-process Chromium) to `128 MB` (2x single-process Firefox ESR's 48-64 MB peak), returning `256 MB` of real RAM to the process heap.
  - Raised host heap reservation to `768 MB` (`HEAP_KEPT_HW`) when Hardware WebRender is enabled so Mesa 26.3.1 GPU buffers, shaders, thread stacks, and dual NVDEC decoders no longer exhaust host heap, while keeping the full `1872 MB` guest pool (and expanding Software WebRender's guest pool up to `2032 MB`).

- **Horizon OS `KMemoryBlock` exhaustion (`10462` records) during long browsing sessions**:
  - Removed sub-1MB unaligned `host_decommit()` splitting in `release_data()` (`gx/gmem.c`) so 1 MB `DATA_UNIT` host mappings and pool slots are never fragmented below `DATA_UNIT`, keeping kernel memory block counts well below Horizon OS's limit.

## [v2.2.13]

### Fixed
- **Hardware WebRender host crash (`exception 0x101`) after `the screen is lost (0x300d)`**:
  - Stopped calling `turn_screen()` on transient `eglSwapBuffers` `0x300d` failures on Switch 1 (`gx/glwin.c`), which was a Switch 2 Zink/OunceVK workaround that tore down `NWindow` and Firefox's active Pbuffer canvas and caused `0x300b` (`EGL_BAD_NATIVE_WINDOW`) followed by Mesa host heap corruption.
  - Increased transient `0x300b`/`0x300d` tolerance in `prepare()` (`gx/glwin.c`) so brief applet/focus transitions do not permanently disable presentation.

## [v2.2.12]

### Added
- **USB Mouse & Keyboard support (`gx/host_nx.c`, `gx/wl.c`)**:
  - Added full USB HID mouse support (`hidInitializeMouse` / `hidGetMouseStates`) with buffered delta motion, vertical/horizontal scroll wheel, and 5 buttons (Left, Right, Middle, Back, Forward).
  - Upgraded USB HID keyboard polling (`keyboard_poll`) to replay all buffered `HidKeyboardState` samples in order so fast typing does not drop keystrokes.
  - Enabled Wayland `wl_keyboard.repeat_info` (25 chars/sec after 400 ms) for smooth key repeat (Backspace, Arrow keys, etc.) and suppressed auto-opening the blocking on-screen keyboard on mouse clicks once a physical keyboard is used (touchscreen taps and controller shortcuts still open `swkbd`).

### Fixed
- **Long-session `KMemoryBlock` fragmentation (`9984` blocks after ~26 min)**:
  - Raised the low-memory sub-1MB `MADV_DONTNEED` reclaim threshold in `gx/gmem.c` from `256 KB` to `512 KB` so `mozjemalloc` 1008 KB chunk purges are still reclaimed while avoiding excessive 1 MB `DATA_UNIT` block splitting.

## [v2.2.11]

### Changed
- **Default to Software WebRender**:
  - Changed Launcher Settings default from Hardware WebRender to Software WebRender (`hw_render = 0` in `gx/launcher/main.c`), keeping Hardware WebRender available as an opt-in toggle and Hardware H.264 video decode enabled by default.

### Fixed
- **Random freezes & crashes (`v2.2.10` regressions)**:
  - Restored the Switch 1 `mask & 0x7` core clamp in `cores_init()` (`gx/host_nx.c`) so Firefox threads stay on application cores 0-2 and do not starve Horizon OS Core 3.
  - Restricted `MADV_FREE` reclaim in `gx/gmem.c` to whole 1 MB `DATA_UNIT`-aligned chunks (preventing sub-chunk reclaim races), kept synchronous `>= 256 KB` RW `MADV_DONTNEED` reclaim under low memory (`pool_free < pool_pages / 4`), and verified `host_decommit()` succeeds before clearing `PG_COMMITTED`.
- **Hardware WebRender host crash on EGL surface recovery (`0x300d` -> `0x300b`)**:
  - Re-applied `nwindowSetTransform`, `nwindowSetDimensions`, and `nwindowSetCrop` after `nwindowReleaseBuffers` in `gl_screen()` (`gx/host_nx.c`) so recreated EGL window surfaces do not fail `eglMakeCurrent` with `0x300b` (`EGL_BAD_NATIVE_WINDOW`).
- **Address bar OK button not triggering navigation**:
  - Preserved `address_touched` when `zwp_text_input_v3` opens the on-screen keyboard before `ADDRESS_FOCUS_NS` expires (Firefox GTK3 reports `ti_purpose == 0` for the URL bar), and flushed typed text with a 25 ms deferred Enter (`enter_at`) in `gx/wl.c` so Firefox commits the URL before navigating.
- **On-screen keyboard not opening reliably on input field taps**:
  - Triggered `swkbd` on re-tapping an already-focused text input (`ti_enabled == 1`), shortened the popup delay (`80 ms` -> `40 ms`) and cooldown (`1.5 s` -> `600 ms`), and widened the tap-to-commit window (`2.5 s` / `1.5 s`) in `gx/wl.c`.
- **Guest memory OOM (`0 MB given back`) & `KMemoryBlock` cutoff (`8504`) during heavy browsing/video**:
  - Tightened Firefox memory cache, media cache, image surface cache, and SpiderMonkey GC high-water mark prefs in `gx/build-firefox.sh`.
  - Raised `KERNEL_BLOCKS_MAX` in `gx/host_nx.c` from `8500` to `9200` to prevent premature cutoff while keeping ~1,000 blocks of safety margin below Horizon OS's limit.
- **96-thread exhaustion when opening popup/secondary WebRender windows during media playback**:
  - Shortened `nsThreadPool` default idle timeout in `gx/build-firefox.sh` from `7.5s` to `3.75s` so idle pool threads exit faster.
  - Reserved 14 critical thread slots (`host_thread_budget` cutoff `82/96` in `gx/host_nx.c` and `gx/host_posix.c`).

## [v2.2.9]

### Fixed
- **Host fault handling & LKL folio/page-cache stability**:
  - Excluded `PG_HOLE` (host NRO/libnx mappings inside the arena) in `gmem_describe()` (`gx/gmem.c`) so host faults are no longer misrouted into Firefox's guest signal handler.
  - Restored `CONFIG_SWAP` in `gx/build-lkl.sh` to keep LKL's standard folio/page-cache memory management intact while keeping unused filesystem/driver kthreads disabled.
  - Passed `MS_NOATIME` (`1024`) as a VFS mount flag instead of an ext4 data string in `gx/host_nx.c` (eliminates `ext4: Unknown parameter 'noatime'` on boot so `noload` takes effect).

## [v2.2.8]

### Added
- **Hardware H.264 video decoding via Switch NVDEC (`gx/guest/video_ff.c` -> `libgxvideo_ff.so`)**:
  - Bridges Firefox ESR's `libavcodec.so.59` H.264 decoder to SwitchFox's host NVDEC decoder (`gx/video.c`) using public FFmpeg 5.1 APIs, strictly isolated from Firefox's bundled `libmozavcodec.so` / `libmozavutil.so`, with automatic software fallback and a **Hardware video decode** toggle (`-V`, default on) in Launcher Settings.
- **Performance & stability optimizations**:
  - Reclaim whole 1 MB `DATA_UNIT`-aligned `MADV_FREE` runs under memory pressure in `gx/gmem.c`.
  - Trimmed unused LKL kernel subsystems (`SWAP`, `SCSI`, `NFS_FS`, `FUSE_FS`, `EXFAT_FS`, `VFAT_FS`, `ISO9660_FS`) in `gx/build-lkl.sh` to free Horizon OS thread slots.
  - Enabled Hardware WebRender (Mesa 26.3.1) by default in Launcher Settings, added optional **Performance CPU boost** toggle (`-B`, default off), mounted read-only `switchfox.ext4` with `noload,noatime`, and tuned SpiderMonkey GC empty-chunk / media readahead / H.264 MSE prefs.

## [v2.2.7]

### Fixed
- **Media/pool thread-creation crashes (`SIGSEGV` at `libxul.so + 0x9dbef8`) and Horizon OS 96-thread exhaustion (`0x10801`, WebRender fallback crash at `libxul.so + 0x6a52d30`)**:
  - Removed `MediaPD` and `MediaSu` from `pool_caller` in `gx/gsys.c` so media thread creation never receives a premature `-EAGAIN`, and fixed the truncated `Backgro~` prefix match (`Backgro~ool`).
  - Raised the non-critical worker-pool thread budget cutoff in `gx/host_nx.c` (and `gx/host_posix.c`) from `70` to `86` (reserving 10 of 96 Horizon threads for critical threads instead of blocking at baseline Firefox usage).
  - Capped Firefox `nsThreadPool` to `1` thread with a `7.5s` idle timeout in `gx/build-firefox.sh` so duplicate `IndexedDB`, `StreamTrans`, `BackgroundThreadPool`, and media pool threads do not exhaust Horizon's 96-thread limit.
- **Long-session `KMemoryBlock` exhaustion (`8709` / `9399` records) and SpiderMonkey GC OOM**:
  - Aligned anonymous mappings `>= 1 MB` (`DATA_UNIT`) in `gx/gmem.c` so SpiderMonkey and `mozjemalloc` 1 MB chunks land on `DATA_UNIT` boundaries without 2 MB over-allocation splits.
  - Re-enabled whole-1 MB `DATA_UNIT`-aligned lazy RW `MADV_DONTNEED` decommit in `gx/gmem.c` (with sibling `PG_PROT` preservation in `commit_data()` and on-demand fault-in in `gmem_fault()` / `gmem_accessible()`), returning freed 1 MB chunks and KMemoryBlocks without splitting host mappings.
  - Tightened Firefox media cache limits (`media.cache_size = 32 MB`, `media.memory_cache_max_size = 16 MB`) in `gx/build-firefox.sh`.

## [v2.2.5]

### Fixed
- **Mesa 26.3.1 EGL surface-loss recovery (`0x300d` -> `0x300b`) & portrait mode (`720x1280`)**:
  - Retried transient `eglMakeCurrent()` failures after surface recreation in `gx/glwin.c` (`prepare()`) instead of permanently locking `failed = 1` on `EGL_BAD_NATIVE_WINDOW` / `EGL_BAD_SURFACE`.
  - Kept the Horizon `NWindow` flat (`1280x720`) in portrait mode (`gx/host_nx.c` `gl_screen()` + `gx/glwin.c` `compose()`) so Mesa 26.3.1 never receives an invalid `1280x1280` NWindow height.
- **Horizon OS 96-thread headroom with Mesa 26.3.1**:
  - Disabled Mesa's background disk shader-cache thread (`MESA_SHADER_CACHE_DISABLE=1`) alongside `MESA_SWITCH_GLTHREAD=0` in `gx/host_nx.c`, and lowered the non-critical C++ worker-pool cutoff from `78` to `74` (matching `host_posix.c`, without touching Rust `glean` threads).
- **Long-session `KMemoryBlock` ceiling (`8502` / `8617` records) & RAM usage**:
  - Raised `KERNEL_BLOCKS_MAX` in `gx/host_nx.c` from `8500` to `9400` so sessions with free RAM are not aborted prematurely.
  - Tightened safe Firefox RAM cache limits in `gx/build-firefox.sh` (`browser.cache.memory.capacity = 32 MB`, `image.mem.surfacecache.max_size_kb = 32 MB`, `javascript.options.mem.high_water_mark = 32`, `browser.tabs.unloadOnLowMemory = true`) while keeping `nsThreadPool <= 2` and `gx/gmem.c` untouched.
  - Software WebRender remains the default renderer in Launcher Settings.

## [v2.2.4]

### Big Update: Mesa 26.3.1 GPU Stack
- **Upgraded Switch 1 GPU driver to Mesa 26.3.1 (`danfromtico/mesa-switch` Gallium NVC0)**:
  - Replaced legacy devkitPro Mesa 20.x (`libdrm_nouveau`) with statically linked **Mesa 26.3.1** (OpenGL ES 3.2 / EGL 1.4 on Tegra X1 `GM20B` directly over `libnx` Horizon syncpoints and unified memory, linked with `-lzstd`).
  - Set `MESA_SWITCH_GLTHREAD=0` on Switch 1 to conserve Horizon OS threads.
  - Built directly on the proven **`v2.1.4`** SwitchFox host, `gx/gmem.c`, and Firefox ESR rootfs (`switchfox.ext4`) with no experimental memory or thread-budget changes.

## [v2.1.4]

### Fixed
- **Horizon OS memory-record exhaustion (`9940` blocks) / SpiderMonkey GC OOM crash on long sessions**:
  - Aligned `POOL_LARGE` in `gx/host_nx.c` from `64` pages (256 KB) to `256` pages (1 MB) to match `DATA_UNIT` (`1 MB`) in `gx/gmem.c` and SpiderMonkey/mozjemalloc 1 MB chunks, preventing 256–768 KB allocations from fragmenting the top of the Switch 1 memory pool into thousands of tiny kernel `KMemoryBlock` mappings.

## [v2.1.3]

### Changed
- **Stock CPU clock during browsing** (`gx/host_nx.c`):
  - Restricted Horizon `ApmCpuBoostMode_FastLoad` strictly to the initial startup load from the launcher and immediately returned the CPU to stock speed (`ApmCpuBoostMode_Normal`) once the first browser frame appears, removing all runtime boost triggers on frame presentation, page loads, touch, and gamepad input.

### Fixed
- **Audio initialization crash (`cubeb_alsa.c:943` `SIGABRT`) on first video playback**:
  - Removed `MediaDe~hine` from the non-critical worker-pool budget in `gx/gsys.c` so `alsa_init()` thread creation is never deferred with `-EAGAIN`, and required a live `cubeb` thread before deferring `MediaSu~sor`.

## [v2.1.2]

### Added
- **Lite mode toggle in Launcher Settings** (`-L` flag, off by default):
  - Disables downloadable web fonts (`gfx.downloadable_fonts.enabled = false`), GIF animations (`image.animation_mode = "none"`), and extra media preloads (`media.preload.default/auto = 1`) via `/root/user.js` for lighter, faster browsing, and cleanly restores defaults when turned back off.

### Changed
- **Lighter Software WebRender frame uploads**:
  - Tracked `wl_surface.damage` / `damage_buffer` Y-bounds in `gx/wl.c` so `host_present()` in `gx/host_nx.c` uploads only changed rows via `glTexSubImage2D` instead of the full framebuffer on small UI updates, and removed the redundant `glClear()` before the opaque full-screen quad.
- **Lighter Gecko memory & UI defaults** (`gx/build-firefox.sh`):
  - Capped image surface cache (`image.mem.surfacecache.max_size_kb = 65536`, `min_expiration_ms = 15000`), tightened incremental GC slices to `5 ms`, disabled cosmetic/tab/fullscreen/download animations, and switched to compact UI density (`browser.uidensity = 1`).

### Fixed
- **Crash (`SIGSEGV` / `MOZ_CRASH`) after extended browsing/YouTube playback when hitting Horizon OS's 96-thread limit**:
  - **Root cause**: Firefox truncates thread names over 15 characters with `~` (`DNS Res~ver`, `Indexed~IO`, `MediaPD~der`, `MediaDe~hine`), so the `pool_caller` checks in `gx/gsys.c` (`"DNS Resolver"`, `"IndexedDB IO"`, `"MediaPDe"`) never matched and allowed worker pools to consume all 96 threads.
  - Fixed the truncated thread-name prefix checks in `gx/gsys.c`, reserved 18 of Horizon OS's 96 threads for critical threads in `gx/host_nx.c`, and extended `LimitReached (0x10801)` waiting in `start_thread()` from 5 s to 16 s so idle `nsThreadPool` workers (15 s timeout) can exit before failing a critical thread creation.

## [v2.1.1]

### Changed
- **Updated repository & auto-updater to `ipungsx/SwitchFox`**:
  - Pointed `UPDATE_REPO` (`gx/launcher/update.h`), About screen (`gx/launcher/main.c`), and `README.md` directly to `github.com/ipungsx/SwitchFox` so in-app updates fetch from the renamed repository.
  - Updated `gx/hostfs_nx.c` symlink/trash paths (`LINKS_FILE`, `TRASH_DIR`) to `/switch/SwitchFox/`.

### Fixed
- **Switch crash / BSOD when holding `A` on selected URL bar text**:
  - **Root cause**: `update_repaint()` on the `main` thread previously called `sw_composite_and_show()` (`eglSwapBuffers`) directly without holding the EGL context while `wl_thread` owned `screen_context` and opened `swkbdShow()`, causing a cross-thread NVDRV/EGL crash. Dragging selected URL text also triggered unhandled Wayland `wl_data_device.start_drag`.
  - Moved all Software WebRender cursor/overlay repaints onto `wl_thread` via an atomic `sw_repaint_needed` signal gated by `swkbd_open` in `gx/host_nx.c` and `gx/wl.c`.
  - Immediately cancelled unsupported `wl_data_device.start_drag` requests in `gx/wl.c`, ignored `>12 px` drag-selects for auto-`swkbd`, and suppressed auto-`swkbd` while mouse buttons are held.
- **Web text fields (e.g. YouTube search) losing existing value instead of prefilling on edit**:
  - Captured `zwp_text_input_v3.set_surrounding_text` in `gx/wl.c` so `edit_start()` prefills `swkbd` immediately with the field's existing text (with a 500 ms `Ctrl+C` fallback for fields without surrounding text), re-selects all before typing on confirm so edits cleanly replace rather than append, and routed the `Y` button through `edit_start()`.
- **Choppy pointer movement and 30 FPS cap in Hardware WebRender mode on Switch 1**:
  - Enabled off-screen Pbuffer canvas (`CANVAS_APART 1`, with automatic fallback to `screen` and preserved Switch 1 portrait viewport) in `gx/glwin.c` and activated the dedicated 60 FPS `pointer_painter` thread on Switch 1 when Hardware WebRender is active (`gx/host_nx.c`, 0 extra threads in Software WebRender).
  - Added `wl_set_fps()` in `gx/wl.c` / `gx/wl.h` to unlock 60 FPS Wayland frame pacing in Hardware WebRender while keeping Software WebRender at 30 FPS.

## [v2.1.0]

### Changed
- **Rebranded to SwitchFox**:
  - Updated app title, NACP metadata, release packages (`SwitchFox.nro`, `switchfox.ext4`), SD card directory (`sdmc:/switch/SwitchFox/`), log file (`switchfox.log`), launcher UI, overlay menu, and documentation to **SwitchFox** to respect Mozilla's Firefox trademark while keeping factual MPL-2.0 attribution in About / Legal.
  - Replaced the Homebrew Menu and launcher icon with a new HD SwitchFox illustration (`icon.jpg` / `gx/nx/icon.jpg`).
- **Redesigned Launcher Homepage**:
  - Rebuilt the launcher home screen layout (`gx/launcher/main.c`) with a hero brand header, sleek clock/date readout, frosted-glass search bar, and a 2×4 frosted-glass app card grid with warm amber focus accents.
  - Added a pre-rendered luxury ambient aurora gradient background (`bg_cache`) for smooth 60 FPS rendering across all launcher screens.

### Fixed
- **Non-dismissible "The security sandbox is disabled" warning banner**:
  - Patched `omni.ja` (`modules/SandboxUtils.sys.mjs`) in `gx/build-firefox.sh` (with local + central-directory CRC-32 updates and `zipfile.testzip()` verification) and set `security.sandbox.warn_unprivileged_namespaces = false` so the unsupported-sandbox banner no longer blocks the top of the window.
- **Switch on-screen keyboard not appearing automatically on search boxes**:
  - Implemented Wayland `zwp_text_input_manager_v3` / `zwp_text_input_v3` in `gx/wl.c` so focusing any web search box or text input via touchscreen tap or `A`-button click automatically opens the Switch on-screen keyboard (`swkbd`), with a short debounce/cooldown to prevent unintended popups on page load.
- **Copy & Paste unavailable on selected text**:
  - Implemented full Wayland clipboard selection offers (`wl_data_device.data_offer` / `selection` + non-deadlocking server-cached `wl_data_offer.receive`) in `gx/wl.c` so Copy and Paste work reliably across web content, search boxes, the address bar, context menus, and the `+` overlay Clipboard buttons (preserving user clipboard across `swkbd` edits).
  - Added 450 ms touchscreen long-press right-click (`BTN_RIGHT`) in `gx/wl.c` and enabled `ZR` right-click without requiring a visible cursor in `gx/host_nx.c` so holding a finger on selected text or pressing `ZR` immediately opens the native **Copy / Cut / Paste / Select All** menu.
- **YouTube turning black in Software WebRender mode**:
  - **Root cause**: Opening YouTube triggered a 16×16 WebGL probe surface (`libEGL.so.1`) that called `gl_screen()`, tearing down Software WebRender's host EGL display (`screen_display`) and causing `host_present()` to drop all subsequent software frames permanently.
  - Blocked guest EGL window surface creation when Software WebRender is active (`!hw_render`) and disabled WebGL in `sw_prefs` in `gx/host_nx.c`, while keeping WebGL enabled in Hardware WebRender mode.
- **Hardware WebRender stuttering / choppy performance**:
  - **Root cause**: Horizon OS `ApmCpuBoostMode_FastLoad` boosts the CPU to 1785 MHz while throttling the Switch GPU down to **76.8 MHz**, and touch/button inputs previously kept `FastLoad` active for 15 s during Hardware WebRender — starving the GPU by 4×–10×. In addition, `gx/glwin.c` reallocated full-screen textures with `glCopyTexImage2D`, performed a redundant full-screen re-blit, and ran with double-VSync (`SwapInterval(1)`).
  - Released `FastLoad` to normal full-speed GPU clocks (`307–768 MHz`) once Hardware WebRender begins presenting in `gx/host_nx.c`, switched `gx/glwin.c` to `glCopyTexSubImage2D` + direct landscape fast-path + `eglSwapInterval(0)` + skipping hidden 16×16 probe surfaces, and tuned `hw_prefs` (`layout.frame_rate = 60`, disabled partial-present buffer-age stalls).
- **YouTube videos stopping after ~39 seconds with *"An error occurred. Please try again later."***:
  - Removed the mismatched Android Mobile `general.useragent.override` (which conflicted with `Linux aarch64` / non-touch properties and triggered YouTube BotGuard/SABR playback cutoffs), disabled `media.ffmpeg.low-latency.enabled` / `media.ffvpx.low-latency.enabled` (fixes mid-stream B-frame decode errors), and increased media/memory cache limits in `gx/build-firefox.sh`.
  - Fixed ALSA audio buffer starvation and 44.1 kHz stream rejection in `gx/guest/asound.c` (raised minimum PCM buffer to 8192 frames and added automatic resampling to 48 kHz) and doubled host `AUDIO_RING` to 32768 frames in `gx/host_nx.c`.
  - Updated the launcher YouTube shortcut to open standard `https://www.youtube.com` instead of Chromium-only TV-mode flags.

## [v2.0.24]

### Fixed
- **96-thread exhaustion (`0x10801` -> `MOZ_CRASH(nsThreadPool::PutEvent())`) caused by forced AudioIPC sandbox**:
  - **Root cause**: `gx/host_nx.c` did not pass `MOZ_DISABLE_CONTENT_SANDBOX=1` in `guest_env[]` and `security.sandbox.content.level` was unset, causing `CubebUtils` to override `media.cubeb.sandbox = false` (*"content sandbox enabled - forcing true"*) and spawn 5 unnecessary `AudioIPC` threads during playback.
  - Added `MOZ_DISABLE_CONTENT_SANDBOX=1` (plus GMP/RDD/Socket/Utility sandbox disables) to `guest_env[]` in `gx/host_nx.c` and `security.sandbox.content.level = 0` in `gx/build-firefox.sh`, immediately freeing 5 Horizon OS threads during video/audio playback.
- **Single-process `PContent` NULL actor crash (`IProtocol::ChannelSend` at `far 0x15` via `PContent::Msg_DispatchNavigateToTraversable`)**:
  - Patched `IProtocol::ChannelSend()` in `libxul.so` (`gx/build-firefox.sh`) to return `false` safely when `this == NULL`, preventing single-process navigation IPC calls from dereferencing offset `+0x15` on a null `ContentParent`.

## [v2.0.23]

### Fixed
- **96-thread exhaustion (`0x10801`) and `Can't get cubeb context!` during YouTube video + audio playback**:
  - **Root cause**: `media.cubeb.sandbox` defaulted to `true`, spawning 5 unnecessary `AudioIPC` threads (`AudioIPC Server/Client/Session RPC` + 2× `Callback`) in single-process mode and pushing total threads to Horizon OS's 96-thread ceiling during media playback.
  - Set `media.cubeb.sandbox = false` (direct in-process ALSA/cubeb, freeing 5 threads) and `browser.formfill.enable = false` (freeing 1 `formhistory.sqlite` thread) in `gx/build-firefox.sh`.
- **Missing fault address when Breakpad handles `SIGSEGV`**:
  - Logged `pc`, `lr`, and `far` in `gx_nx_signal()` before invoking a guest `SIGSEGV` handler so crashes caught by Breakpad still record the exact faulting offset in `logs<N>.log`.

## [v2.0.22]

### Fixed
- **Firefox returning to the launcher after an update (`clone(0x1200011)` + `exited with code 0` before first frame)**:
  - **Root cause**: After upgrading `firefox-full.ext4`, Firefox's `LaunchChild()` updates `compatibility.ini`, calls `fork()` (`clone(0x1200011)` -> `-ENOSYS`) to restart itself, and exits with code `0`. Because `launch.txt` was already deleted at startup, restarting returned to the launcher instead of completing Firefox's self-restart.
  - Saved the original `launch.txt` command line in `gx/host_nx.c` and automatically re-wrote `launch.txt` once (guarded by `.restarted` to prevent loops) when Firefox exits cleanly before rendering its first frame, so the launcher immediately relaunches Firefox with the migrated profile.

## [v2.0.21]

### Added
- **Support links on the About page (`Settings -> About -> About Firefox2Switch`)**:
  - Added Ko-fi (`https://ko-fi.com/ipungsx`) and Saweria (`https://saweria.co/ipungsx`) support links.
- **Security & Legal hardening**:
  - Restricted the LAN TCP log listener (port `6100`) to **Diagnostics** mode (`-p`) only.
  - Added **Legal & Disclaimer** notices to `README.md` and tightened GitHub Actions release workflow permissions.

### Fixed
- **70-second startup freeze followed by `RunWatchdog` crash (`exited with code 11`) after Firefox self-exit (`code 0`)**:
  - **Root cause**: When Firefox exited cleanly with code `0` during startup (for example, a one-time profile/compatibility migration restart that attempts `fork()` and exits `0`), `host_exit(0)` set `finished = 1` and put the guest main thread to sleep, while the Switch main loop in `gx/host_nx.c` only checked `quit_wanted` and `crashed`. The app stayed stuck on the loading screen for ~70 seconds until Firefox's background `RunWatchdog` thread timed out, generated a minidump, and exited with code `11`.
  - Updated the main loop in `gx/host_nx.c` to exit cleanly as soon as `wayland && finished && !crashed` and added an atomic first-exit guard in `host_exit()` so background watchdog threads cannot turn a clean exit into a crash.

## [v2.0.20]

### Added
- **Sequential crash log archiving (`logs1.log`, `logs2.log`, `logs3.log`, ...)**:
  - Every crash, abnormal guest exit (`host_exit` with non-zero code), or hung browser exit now archives `firefox2switch.log` into a unique chronological file in `sdmc:/switch/Firefox2Switch/logs<N>.log` (picking `max_existing + 1`) so multiple crashes can be collected without overwriting earlier logs.
  - Added a `.running` session sentinel checked at startup (`archive_unclean_log()`): even hard freezes or Atmosphère panics that terminate the app before the crash dialog runs are automatically rescued into the next `logs<N>.log` on the following launch before opening a fresh `firefox2switch.log`.
  - Updated the Switch crash dialog (`say_crashed()`) to display the exact archived log filename (`sdmc:/switch/Firefox2Switch/logs<N>.log`). Normal clean exits still remove `.running` without creating extra `logs*.log` files.
- **Hardware rendering toggle in Launcher Settings (`Settings -> Screen -> Hardware rendering`)**:
  - Added a persistent `hw_render` option in `settings.ini` (off by default for Software WebRender stability) that passes `-G` via `launch.txt` to enable GPU-accelerated WebRender (`EGL/GLES`) and WebGL through `/root/user.js` and `MOZ_WEBRENDER=1` / `MOZ_ACCELERATED=1`.
- **About page in Launcher Settings (`Settings -> About -> About Firefox2Switch`)**:
  - Added a scrollable About screen displaying version info, author (`ipungsx`), repository link, project credits, open-source licenses (`GPL-2.0`, `MIT`, `MPL-2.0`, `ISC`), and trademark/disclaimer notices.

### Fixed
- **WebAssembly `exception 0x100` (`esr 0x2000000` / `SIGILL`) crash inside Wasm JIT code (`WasmInstanceObject::callExport`)**:
  - **Root cause**: `gx/gsys.c` treated `rt_sigaction` (syscall 134) as a no-op returning `0`, which tricked SpiderMonkey's `EnsureProcessSignalHandlers()` into believing POSIX signal handlers (`SIGILL`, `SIGSEGV`, `SIGBUS`) were active. When WebAssembly Baseline JIT executed a trap instruction (`udf`/`hlt` -> `ESR 0x02000000` / Horizon `exception 0x100`), `gx/nx/exception.S` had no `EC=0x00` handler and never invoked SpiderMonkey's `WasmTrapHandler`, crashing the browser instead of throwing a JS `WebAssembly.RuntimeError`.
  - Implemented real `rt_sigaction` handler storage/retrieval in `gx/gsys.c` (`gx_get_sigaction()` / `gx_reset_sigaction()`), extended `gx/nx/exception.S` to save `x19-x28` and dispatch `EC=0x00` (`SIGILL`) and unhandled `EC=0x20`/`0x24` (`SIGSEGV`) to `gx_nx_signal()` in `gx/host_nx.c` with full Linux AArch64 `siginfo_t` and `ucontext_t` (`pc`, `sp`, `regs[0..30]`, `fault_address`, `pstate`).
  - Added `javascript.options.wasm_optimizingjit = false` and `javascript.options.wasm_disable_huge_memory = true` in `gx/build-firefox.sh` to keep Wasm lightweight and avoid 6 GB `PROT_NONE` guard slabs on Switch.

## [v2.0.19]

### Fixed
- **Popup buttons & upper-layer menus clicking through to the backmost page (`main_surface`)**:
  - **Root cause**: Firefox on GTK3/Wayland renders popup contents (hamburger menu, bookmarks, `<select>` dropdowns, right-click menus, extension/permission panels, and secondary `window.open()` dialogs) on a child `MozContainerWayland` `wl_subsurface` marked click-through via `wl_surface.set_input_region(empty)`, while the owning `xdg_popup` (or GDK `wl_subsurface` popup) has no buffer or only a 1×1 dummy buffer. Because `gx/wl.c` ignored `wl_region` / `set_input_region`, discarded `xdg_positioner` and `xdg_surface.set_window_geometry` dimensions, and skipped all `wl_subsurface` entries (`p->xdg == 0`), clicks inside visible popups missed every popup and fell straight through to `main_surface`.
  - Implemented `wl_region` (`add`/`subtract`) and double-buffered `wl_surface.set_input_region` in `gx/wl.c`, plus `wp_viewport.set_destination`, `xdg_positioner` size & `xdg_surface.set_window_geometry` storage with child subsurface offset propagation.
  - Replaced scattered hit-testing with a unified top-down `surface_hit()` over a Z-order-compacted `popups[]` stack (raised from 8 to 32 slots): click-through `MozContainerWayland` subsurfaces route hits cleanly to their owning `xdg_popup`, GDK `wl_subsurface` popup, visible secondary `xdg_toplevel`, or `main_surface` in exact owner-local coordinates.
  - Added `xdg_popup.grab` dismissal (`xdg_popup.popup_done` on button-down outside grabbed popups), implicit pointer button grab (so a popup opening under the cursor during button-down does not receive a stray button-up), and keyboard focus tracking for visible secondary `xdg_toplevel` windows (ignoring unrendered hidden windows).

## [v2.0.18]

### Fixed
- **File picker uploads (`<input type="file">`) & Save As not selecting/attaching picked files**:
  - **Root cause**: Firefox ESR 153 uses `GtkFileChooserDialog`, whose internal GTK3 `response_cb` handler runs before Firefox's `nsFilePicker::OnResponse`, sees no file selected inside the hidden GTK widget, and calls `g_signal_stop_emission_by_name(dialog, "response")` — silently swallowing `GTK_RESPONSE_ACCEPT` so Firefox never received the chosen file path.
  - Updated `gx/guest/filepicker.c` (`libgxfilepicker.so`) to disconnect GTK's internal `"response"` handler (matching `data == chooser`/`NULL`) before emitting `"response"`, export `g_signal_stop_emission_by_name` / `g_signal_stop_emission` guards while emitting, and disable overwrite confirmation popups in Save mode.
  - Set `widget.use-xdg-desktop-portal.file-picker = 0` (skips failing D-Bus portal proxy) and `security.dialog_enable_delay = 0` (prevents `ShouldIgnoreResponse()` from dropping fast responses) in `gx/build-firefox.sh`, and added delivery/cancellation logging in `gx/host_nx.c`.
- **Crash #1 — 96-thread exhaustion (`StreamTrans #2..#11` / `no thread left (96 of them)` / `MOZ_CRASH(nsThreadPool::PutEvent())`)**:
  - Patched `libxul.so` in `gx/build-firefox.sh` to cap all `nsThreadPool` instances (including `StreamTrans`, which previously hardcoded `SetThreadLimit(25)` and spawned 10+ threads on heavy loads) to at most **2 active threads** and **1 idle thread**, and shortened idle thread retirement from 60 s to **15 s** (5 s for `StreamTrans`).
  - Adjusted `host_thread_budget()` soft worker deferral cap in `gx/host_nx.c` to `80/96` (reserving 16 Horizon slots for critical rendering/media/timer threads).
- **Crash #2 — Shared memory mapping failure (`cannot map shared memory at ... (0xd401)` -> `SharedStringMap` `mMagic` crash)**:
  - Held `virtmemLock()` across `find_spans()` + `choose_window()` + `virtmemAddReservation()` in `gx/host_nx.c` so Mesa/libnx loading-screen allocations cannot race into guest ASLR spans during boot, and added `svcQueryMemory` conflict diagnostics in `host_shared_map()`.
  - Added `map_chunk_place()` in `gx/gmem.c` to quarantine any conflicting host range as `PG_HOLE` and retry up to 16 fresh 2 MB-aligned addresses in both `new_chunk()` and `map_shared()`, plus a safe backing-file flush if private fallback is ever needed while another view is active.
- **Crash #3 — Single-process navigation crash (`nsDocShellLoadState::Serialize` NULL actor dereference at `far 0x28`)**:
  - Patched `nsDocShellLoadState::Serialize()` in `libxul.so` (`gx/build-firefox.sh`) to skip the remote-`PContent`-only `ContentParent::AddPendingLoadState()` tracking block when running single-process (`MOZ_FORCE_DISABLE_E10S=1`).

## [v2.0.17]

### Added
- **Working file uploads from Switch SD card (`<input type="file">`) & Save As downloads**:
  - Added `libgxfilepicker.so` (`gx/guest/filepicker.c` via `LD_PRELOAD`) bridging Firefox's GTK3 `GtkFileChooserNative` / `GtkFileChooserDialog` directly to Switch's built-in SD card file picker overlay (`gx/overlay.c` + `/root/SD` mounted at `sdmc:/`) with both controller (`D-pad` / `A` / `B` / `+`) and touchscreen support.
  - Wired `gx_file_pick_open` / `gx_file_pick_poll` hostcalls in `gx/host_nx.c`, enabled lightweight `widget.use-xdg-desktop-portal.file-picker = 1`, and guarded `main_surface` in `gx/wl.c` against secondary toplevel dialogs.
  - "Save As" dialogs automatically route straight to `/root/Downloads` (`sdmc:/switch/Firefox2Switch/Downloads/`).

### Fixed
- **Horizon OS 96-thread exhaustion crash on YouTube (`MediaDe~hine #1` / `no thread left (97 of them)` / `0x10801`)**:
  - **Fixed LKL detached kernel thread handle leak in `nro/source/nx_host.c`**: Exited detached LKL threads (`nx_thread_detach` + `nx_thread_exit`) previously never closed their Horizon OS `Thread` handle, permanently leaking kernel thread slots out of the 96-thread limit. Added `nx_bury_threads()` reaping and `gx_forget_thread()` cleanup on join/reap/timer free.
  - **Fixed `known[]` thread slot exhaustion in `gx/host_nx.c`**: Added mutex protection and freed-slot reuse in `know_thread()`, lowered worker-pool deferral cap from `82/96` to `74/96` (reserving **22** Horizon OS slots for critical rendering/media/timer threads), and logged full thread breakdown if `0x10801` ever occurs.
  - **Fixed dead-code `Socket Thread` deferral in `gx/gsys.c`**: Removed the `BgIOThr` prerequisite (always false when disk cache is disabled) so `Socket Thread` properly reuses existing `DNS Resolver`, `SSL Cert`, and `StreamTrans` workers; added `ImgDecoder` self-pool deferral.
  - **Eliminated extra Firefox/GTK/Stylo threads**: Added `STYLO_THREADS=1`, `GIO_USE_VFS=local`, `GSETTINGS_BACKEND=memory`, `layers.omtp.enabled = false`, `media.audioipc.pool_size = 1`, and disabled `dom.ipc.forkserver.enable` and all `media.rdd-*` / `media.utility-*` subprocess launch attempts.

### Performance (Faster Heavy Pages & YouTube)
- **Enabled SpiderMonkey IonMonkey JIT + WebAssembly Baseline JIT** (`javascript.options.ion = true`, `javascript.options.wasm_baselinejit = true`, single-threaded with `concurrent_recompilation = false` for 0 extra threads) for 2–4× faster JS execution on heavy sites like YouTube.
- **Sustained 1785 MHz Switch CPU boost during page loads**: Refreshed `page_until` immediately on button press and touch input in `gx/host_nx.c` so heavy JS loads don't drop back to 1020 MHz before painting.
- **Faster GPU frame uploads & parallel HTTP**: Reused `screen_tex` via `glTexSubImage2D` instead of reallocating GPU texture storage every frame in `host_present()`, added clean EGL handoff in `gl_screen()`, and raised HTTP connections to `24` (`6` per host, 0 extra threads).

## [v2.0.16]

### Fixed
- **Broken `A` button and touch clicks across the entire window (regression in `v2.0.15`)**:
  - `pointer_enter()`, `popup_at()`, and `CDP_TOUCH_DOWN` in `gx/wl.c` previously matched any entry in `popups[]`, including `wl_subsurface` (`p->xdg == 0`) such as Firefox's fullscreen `MozContainerWayland` rendering subsurface. Because GTK3 ignores `wl_pointer.enter` on non-`GdkWindow` subsurfaces (or crashes dereferencing non-`GObject` user data), all `A` clicks and touch taps were dropped.
  - Restricted popup input hit-testing to real `xdg_popup` surfaces (`p->xdg != 0`) and flushed `wl_pointer.frame` between `leave` and `enter` transitions so both main-window clicks and Firefox popup menus work cleanly.
- **ALSA `cubeb_alsa` float32 audio & CPU spin**:
  - Added `SND_PCM_FORMAT_FLOAT_LE` (float32 -> int16 stereo) conversion in `gx/guest/asound.c` so Firefox's default float audio graph plays sound without `-EINVAL`.
  - Paced `snd_pcm_poll_descriptors_revents()` when the audio ring buffer is full to prevent 100% CPU busy-spinning on the pollable pipe.

## [v2.0.15]

### Fixed
- **Native Switch audio via ALSA (eliminates PulseAudio prompt & `OpenCubeb()` failure)**:
  - Implemented all missing `cubeb_alsa` symbols (`snd_config*`, `snd_pcm_open_lconf`, `snd_pcm_poll_descriptors*` backed by a pollable `pipe()`, `snd_pcm_hw_params_*`, `snd_pcm_nonblock`, `snd_pcm_pause`, `snd_pcm_frames_to_bytes`) in `gx/guest/asound.c` and exported them in `libasound.so.2`.
  - Set `media.cubeb.backend = "alsa"` and `media.cubeb.sandbox = false` so Firefox routes audio directly to Switch `audout`.
- **Pointer clicks inside popups & Firefox Options menu (pressing `A` no longer closes the menu)**:
  - `pointer_enter()` and `pointer_to()` in `gx/wl.c` now hit-test `popups[]`, send `wl_pointer.leave` / `wl_pointer.enter` with popup-local coordinates `(x - p->x, y - p->y)`, and flush `pointer_frame()` before `wl_pointer.button`.
- **Pointer clicks on YouTube (`m.youtube.com`)**:
  - Disabled `dom.w3c_touch_events.enabled = 0` and changed `wl_seat` capabilities to pointer + keyboard (`1 | 2`), preventing mobile sites like `m.youtube.com` from entering touch-only mode and ignoring `wl_pointer` clicks.
- **Built-in Switch self-updater (`manifest.txt`)**:
  - Updated `.github/workflows/build.yml` to generate and attach `manifest.txt` (with `version`, `tag`, sizes, and SHA-256 checksums) to every GitHub Release so the Switch launcher can check and download updates directly from the console.

## [v2.0.14]

### Fixed
- **Crash in `MediaSu~isor` during video playback (`no thread left (97 of them)` / `nsThreadPool::PutEvent()`)**:
  - Fixed truncated Linux thread name matching in `gx/gsys.c` (`MediaSu~isor` and `MediaPDe~` instead of untruncated `MediaSupervisor`/`MediaPDecoder`), guarding `MediaSu~isor` against empty `MediaDecoderStateMachine` pools just like `Socket Thread`.
  - Enabled `media.ffmpeg.low-latency.enabled = true` and `media.ffvpx.low-latency.enabled = true` so FFmpeg uses single-threaded decode instead of spawning 3–4 internal threads per video.
  - Increased reserved Horizon OS thread headroom from 10 to **14 slots** (worker pools deferred at `82/96`).

### Performance (Faster Desktop Pages)
- **Built-in zero-CPU `/etc/hosts` ad & tracker blocker**: Blocks major ad/analytics networks (`doubleclick`, `googlesyndication`, `dmads.dailymotion.com`, `taboola`, `outbrain`, `criteo`, `pubmatic`, `hotjar`, etc.) directly in LKL with zero CPU/network cost — drastically reducing JS load, `DOM Worker` threads, and NAT socket exhaustion on desktop sites.
- **Disabled costly CSS `backdrop-filter: blur()`** (`layout.css.backdrop-filter.enabled = false`) for much smoother Software WebRender scrolling on modern desktop sites.
- **Blocked background video autoplay** (`media.autoplay.default = 5`) so preview/ad videos don't burn CPU and spawn decoder threads until you tap Play.

## [v2.0.13]

### Added
- **Full FFmpeg video & audio codecs (`libavcodec.so.59`, `libavutil.so.57`, `libswresample.so.4`) bundled in `firefox-full.ext4`**:
  - Firefox now natively `dlopen()`s `libavcodec.so.59` for **H.264, AAC, MP4, VP8, VP9, MP3, Opus** playback on YouTube, Dailymotion, and HTML5 video sites (eliminates *"To play video, you may need to install the required video codecs"* and Dailymotion *"Browser not compatible"*).

### Fixed & Performance
- **Media decoder thread safety**: Set `media.num-decode-threads = 1`, disabled unused `media.navigator` / `media.webspeech` threads, and added `MediaPDecoder` & `MediaSupervisor` to safe `EAGAIN` pool deferral in `gx/gsys.c` to prevent video playback from exhausting Horizon OS's 96-thread limit.
- **Faster YouTube/Dailymotion loading & fewer NAT socket drops**: Raised `network.http.max-connections` to `12` (`4` per server), shortened `network.http.keep-alive.timeout` to `30s` (prevents `nat: no socket for a connection (error 24)`), and set `network.dnsCacheExpiration = 300s`.

## [v2.0.12]

### Fixed
- **False Out-Of-Memory crash after ~5 minutes (`the kernel is short of memory records (8502)` / `wr_renderer_render: OutOfMemory`)**:
  - Disabling the debug `watchdog` thread in Wayland mode (v2.0.9) meant `kernel_blocks` was only ever incremented on map and never recounted, falsely crossing `KERNEL_BLOCKS_MAX` (8500) after ~5 minutes of browsing even with >1 GB of free RAM.
  - Added on-demand `recount_kernel_blocks()` inside `host_commit()` so the true Horizon OS block count is verified before refusing memory, eliminating the 5-minute OOM crash without needing a background watchdog thread.

### Performance
- **+75% faster active browsing CPU speed (1785 MHz vs 1020 MHz)**: Previously Switch CPU Boost (`ApmCpuBoostMode_FastLoad`) dropped back to 1020 MHz after 40 seconds because Firefox does not trigger Chromium's CDP `host_busy()`. `host_present()` now keeps `1785 MHz` active while Firefox is rendering frames (Software WebRender is CPU-bound) and automatically returns to `1020 MHz` after 15 seconds of idle.
- **Faster page paint & image decoding**: Set `nglayout.initialpaint.delay = 0`, `network.http.pacing.requests.enabled = false`, 4x larger image decode chunks (`image.mem.decode_bytes_at_a_time = 262144`), and 96 MB RAM cache (`browser.cache.memory.capacity = 98304`, `max_entry_size = 16384`).

## [v2.0.11]

### Fixed
- **Crash in `Socket Thread` after ~3 minutes (`nsThreadPool::PutEvent() - Failed to create a new thread when pool is empty`)**:
  - After 60 seconds of idle time, worker pools such as `SSL Cert` exit their idle worker and become empty. When `Socket Thread` later revived `SSL Cert #2` while total threads were `>= 86`, returning `EAGAIN` triggered `MOZ_CRASH` inside `nsThreadPool::PutEvent()`.
  - `do_clone()` in `gx/gsys.c` now checks whether `DNS Resolver`, `SSL Cert`, `StreamTrans`, and `BgIOThr` already have a live worker before deferring `Socket Thread`, guaranteeing that an empty pool can always spawn its first worker from the reserved thread budget.

## [v2.0.10]

### Fixed
- **Horizon OS 96-thread exhaustion crash (`0x10801` / `wr_window_new` / `Renderer` NULL crash)**:
  - Restored safe thread budgeting in `host_thread_budget()` (reserving the top 10 of Horizon OS's 96 threads) while narrowing `EAGAIN` deferral in `do_clone()` strictly to pure C++/GLib worker pools (`Socket Thread`, `DNS Resolver`, `StreamTrans`, `BgIOThreadPool`, `BackgroundThreadPool`, `IndexedDB IO`, `SSL Cert`, `pool-*`).
  - Preserves full 96-thread access for critical & Rust callers (`Main Thread`/mozStorage, `Renderer`, `Compositor`, `WebRender`, `glean.init`) so neither `mozStorage` nor WebRender/Rust threads panic on `EAGAIN`.
  - Reduced baseline Firefox 153 ESR background workers/threads by disabling ML/AI inference (`browser.ml.*`), Translations, Firefox Accounts, RCWN, GMP/EME, SafeBrowsing provider URLs, Activity Stream feeds, and extra popup/search suggestions, and installing `policies.json` to `/etc/firefox/policies/policies.json`.
  - Updated `GX_SIM_SWITCH_THREADS` simulation in `host_posix.c` to enforce the exact 86/96 Horizon OS thread ceiling for PC sandbox testing.

## [v2.0.9]

### Fixed
- **All A/B/X/Y buttons now work natively in Firefox**:
  - **`A`**: Sends exact `pointer_to()` + left-click at the arrow cursor position.
  - **`B`**: Sends `Alt + Left` to navigate Back in Firefox (previously called Chromium-only CDP).
  - **`X`**: Sends `Ctrl + R` to reload the page in Firefox (previously called Chromium-only CDP).
  - **`Y`**: Immediately opens the Nintendo Switch on-screen keyboard (`swkbd`) and types directly into the focused text field (Google Search, YouTube Search, or address bar).
- **Cursor movement freezes eliminated**: Throttled Wayland `wl_pointer.motion` events sent to Firefox to ~20 Hz while keeping the GPU arrow cursor smooth at 60 FPS, preventing Software WebRender from stalling on 60 hover-hit-tests/sec.
- **3x faster CPU & YouTube image loading**: Removed `-c1` so Firefox utilizes all **3 Nintendo Switch CPU cores** (while keeping `RAYON_NUM_THREADS=1` and `image.multithreaded_decoding.limit=1` to preserve low thread count).
- **Eliminated 10-second SD card write stutter & freed 1 more Horizon OS thread**: Disabled the periodic debug `watchdog` thread in Wayland browsing mode.

## [v2.0.8]

### Changed (Ultra-Light 30 FPS Switch Profile)
- **30 FPS page rendering** (`layout.frame_rate = 30`, Wayland `FRAME_NS = 33.3 ms`) to cut WebRender CPU load in half while keeping the hardware-composited arrow cursor smooth at 60 FPS.
- **Ultra-low thread & background activity**: Disabled RemoteSettings background polling (`IndexedDB IO` sync spikes), OCSP checks, captive-portal/connectivity services, system add-on/blocklist updates, bfcache (`max_total_viewers = 0`), and AV1 software decoding (YouTube serves lighter H.264/VP9 instead).
- **Tighter resource limits**: Set `dom.maxHardwareConcurrency = 1`, `javascript.options.helper_thread_count = 1`, `network.http.max-connections = 6`, `ui.prefersReducedMotion = 1`, `general.smoothScroll = false`, and 64 MB RAM cache.

## [v2.0.7]

### Fixed
- **Crash on `mozStorage` (`formhistory.sqlite` / `ldr x8, [x21]` NULL deref)**: Removed the premature `EAGAIN` rejection at 90 threads in `host_thread_budget()` which caused Firefox's SQLite async thread creation to dereference a NULL thread pointer.
- **Reduced Firefox DNS & SQLite thread usage (-8 to -10 threads)**: Capped `network.dns.max_high_priority_threads = 1` and `network.dns.max_any_priority_threads = 1` (previously spawned 7–10 `DNS Resolver` threads on Switch) and disabled `places.history.enabled` (eliminating 3+ `sqldb:places.sqlite` threads), keeping total Switch threads comfortably below Horizon OS's 96-thread ceiling without ever rejecting `clone()`.

## [v2.0.6]

### Fixed
- **Clicks (`A` button) & Touchscreen taps not working in Firefox**: Firefox binds `wl_seat` twice (first by GTK3 for all UI input, second by Gecko's internal Wayland helper). Previously, the second `wl_seat` overwrote GTK3's `wl_pointer`, `wl_keyboard`, and `wl_touch` IDs so zero clicks, taps, scrolls, or keystrokes ever reached GTK3. The compositor now tracks all bound seats and keeps GTK3's primary seat active.
- **Horizon OS 96-thread crash (`0x10801` / `wr_window_new`)**: Added `host_thread_budget()` to reserve the top 12 of Horizon OS's 96 threads exclusively for critical rendering threads (`Renderer`, `Compositor`, `WR*`). Non-critical background pools (`BgIOThreadPool`, `IndexedDB IO`, `StreamTrans`, `DNS Resolver`, etc.) now cleanly receive `EAGAIN` at 84 threads and reuse existing workers instead of starving WebRender.
- **Firefox ESR enterprise policies**: Bundled `distribution/policies.json` and `browser/defaults/preferences/firefox2switch.js` to strictly enforce telemetry, SafeBrowsing, tracking protection, and form-history disablement.

## [v2.0.5]

### Added
- New glossy HD Firefox2Switch icon for the Nintendo Switch Homebrew Menu and launcher.
- Instant animated loading ring starting at `t = 0` (visible immediately during profile initialization, LKL boot, and Firefox startup with clean EGL handoff).

### Fixed
- **Horizon OS 96-thread limit crash**: Trimmed Firefox background thread pools (disabled IndexedDB, disk cache in favor of RAM cache, hover/urlbar WebRender popups, SafeBrowsing/tracking lists, HTTP/3, Glean telemetry, GMP, and GTK accessibility bridge) and freed 2 unused host debug threads (`display`, `probe`) in Wayland mode.
- **Blurry square cursor & black loader screen**: Fixed vertex shader texture UV mapping so the cursor renders as a razor-sharp arrow pointer and the animated startup ring renders cleanly centered.
- **Touchscreen responsiveness**: Fixed `wl_pointer` coordinate entry order, increased touch-to-scroll slop threshold to 22 px so finger taps register reliably as clicks, and dispatched realistic 25 ms delayed left-click release events.

### Performance
- Re-enabled single-threaded SpiderMonkey Baseline JIT (while keeping Ion JIT disabled) for significantly faster Google Search, YouTube, and Shorts page loading.
- Switched Firefox cache from SD card disk cache to 128 MB RAM cache for faster page loads and fewer I/O threads.

## [v2.0.4]

### Changed
- Replaced CPU full-frame blending with GPU quad compositing for smooth 60 FPS cursor and overlay rendering.
- Translated single-finger touch events to `wl_pointer` click and vertical scroll events.
- Reduced Firefox background worker, prefetch, and connection thread counts.

## [v2.0.3]

### Changed
- Removed the yellow content-sandbox warning banner by dropping `MOZ_DISABLE_CONTENT_SANDBOX=1`.
- Hidden raw startup debug console output during browser launch.
- Enabled Firefox Android Mobile User-Agent and dark theme by default.

## [v2.0.2]

### Changed
- Tuned Firefox for single-core scheduling (`-c1`, `RAYON_NUM_THREADS=1`) and lowered SpiderMonkey memory high-water mark.

## [v2.0.1]

### Fixed
- Bundled `/usr/share/X11/xkb` and `/usr/share/mime` for `xkbcommon` and `GdkPixbuf`.
- Disabled Wayland proxy (`MOZ_DISABLE_WAYLAND_PROXY=1`) to prevent `ioctl(FIONREAD)` hangs.
- Synthesized `/proc/self/maps` stack entries for `pthread_getattr_np()` and masked `memfd_create` flags.
- Patched `libxul.so` single-process e10s gates so Firefox ESR runs cleanly without `fork()`.

## [v2.0.0]

### Added
- Full architecture overhaul from Switch WebKit applet wrapper to native Debian ARM64 Mozilla Firefox ESR running on LKL + `gx` Wayland compositor.
