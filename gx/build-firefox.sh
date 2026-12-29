#!/bin/bash
# Builds the ext4 root filesystem for real Debian arm64 Firefox ESR (Gecko +
# SpiderMonkey + WebRender) running natively inside gx/LKL on Nintendo Switch,
# and supports running it on the PC test bench under qemu-aarch64-static.
#
#   docker exec f2s-gx bash /project/gx/build-firefox.sh [full [url]]
set -u

SRC=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/work/gx-out}
ROOT=$OUT/firefox-root
IMAGE=$OUT/firefox-full-switch.ext4
QEMU=qemu-aarch64-static
ARM64_LIB=/usr/lib/aarch64-linux-gnu
ARM64_LD=$ARM64_LIB/ld-linux-aarch64.so.1
FIREFOX_DIR=/usr/lib/firefox-esr
FIREFOX_BIN=$FIREFOX_DIR/firefox-esr

[ -x "$FIREFOX_BIN" ] || { echo "no arm64 firefox-esr in this container"; exit 1; }

# Single-process + Wayland + no-sandbox flags for Horizon OS / gx (no fork()).
FULL_FLAGS="--no-remote --profile /root --width 1280 --height 720"
# Address bar coordinates for gx (-A)
FULL_ADDRESS=220,44,1080,78

if [ ! -e "$IMAGE" ] || [ "$0" -nt "$IMAGE" ] || [ "$FIREFOX_BIN" -nt "$IMAGE" ]; then
	echo "== firefox-esr root filesystem"
	rm -rf "$ROOT"
	mkdir -p "$ROOT"/{proc,sys,dev,tmp,run,root,lib,etc/ssl/certs,usr/lib,usr/share/gx,usr/share/fonts,usr/share/glib-2.0}
	mkdir -p "$ROOT/usr/lib/aarch64-linux-gnu"

	cp -a "$FIREFOX_DIR" "$ROOT/usr/lib/" || exit 1
	# Remove local AI/ML inference lib and subprocess-only binaries (fork() is ENOSYS on Switch).
	rm -rf "$ROOT/usr/lib/firefox-esr/libmozinference.so" \
		"$ROOT/usr/lib/firefox-esr/crashreporter" \
		"$ROOT/usr/lib/firefox-esr/crashhelper" \
		"$ROOT/usr/lib/firefox-esr/pingsender" \
		"$ROOT/usr/lib/firefox-esr/gmp-clearkey" \
		"$ROOT/usr/lib/firefox-esr/glxtest" \
		"$ROOT/usr/lib/firefox-esr/vaapitest" \
		"$ROOT/usr/lib/firefox-esr/vulkantest" \
		"$ROOT/usr/lib/firefox-esr/v4l2test"
	# Patch release libxul.so for single-process Switch mode (no fork(), 96-thread Horizon limit):
	#  1. Enable MOZ_FORCE_DISABLE_E10S=1
	#  2. Skip remote-PContent-only ContentParent::AddPendingLoadState in nsDocShellLoadState::Serialize
	#  3. Cap all nsThreadPool pools to <=2 threads, <=1 idle thread, 15s idle timeout (StreamTrans: 5s)
	python3 - "$ROOT/usr/lib/firefox-esr/libxul.so" <<'PY' || exit 1
import struct, sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())

e_phoff = struct.unpack_from("<Q", data, 32)[0]
e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
segs = []
text_off = text_va = text_sz = 0
for idx in range(e_phnum):
    off = e_phoff + idx * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, _, p_filesz, _, _ = struct.unpack_from("<IIQQQQQQ", data, off)
    if p_type == 1:
        segs.append((p_offset, p_offset + p_filesz, p_vaddr))
        if (p_flags & 1) and text_sz == 0:
            text_off, text_va, text_sz = p_offset, p_vaddr, p_filesz
assert text_sz > 0

def off_to_va(foff):
    for a, b, va in segs:
        if a <= foff < b:
            return va + (foff - a)
    raise ValueError(f"file offset {hex(foff)} outside PT_LOAD")

def va_to_off(va):
    for a, b, sva in segs:
        if sva <= va < sva + (b - a):
            return a + (va - sva)
    raise ValueError(f"vaddr {hex(va)} outside PT_LOAD")

def rd32(va):
    return struct.unpack_from("<I", data, va_to_off(va))[0]

def wr32(va, val):
    struct.pack_into("<I", data, va_to_off(va), val)

def rd64(va):
    return struct.unpack_from("<Q", data, va_to_off(va))[0]

def decode_adrp(pc, insn):
    if (insn & 0x9f000000) != 0x90000000:
        return None
    rd = insn & 0x1f
    imm = (((insn >> 5) & 0x7ffff) << 2) | ((insn >> 29) & 0x3)
    if imm & (1 << 20):
        imm -= (1 << 21)
    return rd, (pc & ~0xfff) + (imm << 12)

def decode_bl(pc, insn):
    if (insn & 0xfc000000) != 0x94000000:
        return None
    imm26 = insn & 0x03ffffff
    if imm26 & (1 << 25):
        imm26 -= (1 << 26)
    return pc + (imm26 << 2)

def encode_b(pc, target):
    diff = (target - pc) >> 2
    assert -(1 << 25) <= diff < (1 << 25), f"branch out of range: {hex(pc)} -> {hex(target)}"
    return 0x14000000 | (diff & 0x03ffffff)

# Single pass over .text to resolve adrp+add references to all target strings
def find_str_va(needle, backtrack_nul=False):
    pos = data.find(needle)
    assert pos != -1, f"string not found in libxul.so: {needle!r}"
    if backtrack_nul:
        pos = data.rfind(b"\x00", max(0, pos - 256), pos) + 1
    return off_to_va(pos)

str_e10s = find_str_va(b"MOZ_FORCE_DISABLE_E10S\x00")
str_docshell = find_str_va(b"nsDocShellLoadState must be sent over PContent", backtrack_nul=True)
str_streamtrans = find_str_va(b"StreamTrans\x00")
str_navtrav = find_str_va(b"PContent::Msg_DispatchNavigateToTraversable\x00")

targets_by_page = {}
for name, tva in [("e10s", str_e10s), ("docshell", str_docshell), ("streamtrans", str_streamtrans), ("navtrav", str_navtrav)]:
    targets_by_page.setdefault(tva & ~0xfff, []).append((name, tva & 0xfff))
refs = {"e10s": [], "docshell": [], "streamtrans": [], "navtrav": []}

for i in range(0, text_sz - 16, 4):
    insn = struct.unpack_from("<I", data, text_off + i)[0]
    if (insn & 0x9f000000) != 0x90000000:
        continue
    pc = text_va + i
    imm = (((insn >> 5) & 0x7ffff) << 2) | ((insn >> 29) & 0x3)
    if imm & (1 << 20):
        imm -= (1 << 21)
    page = (pc & ~0xfff) + (imm << 12)
    cand = targets_by_page.get(page)
    if not cand:
        continue
    rd = insn & 0x1f
    for delta in (4, 8, 12):
        n2 = struct.unpack_from("<I", data, text_off + i + delta)[0]
        if (n2 & 0xffc00000) == 0x91000000 and ((n2 >> 5) & 0x1f) == rd:
            lo = (n2 >> 10) & 0xfff
            for name, tlo in cand:
                if lo == tlo:
                    refs[name].append(pc)

# --- Patch 1: MOZ_FORCE_DISABLE_E10S=1 ---
e10s_count = 0
for pc in refs["e10s"]:
    for back in range(1, 7):
        site = pc - back * 4
        if rd32(site) == 0x39400108:  # ldrb w8, [x8]
            wr32(site, 0x52800028)    # mov w8, #1
            print(f"Patched libxul.so MOZ_FORCE_DISABLE_E10S ldrb->mov w8,#1 at {hex(site)}")
            e10s_count += 1
            break
assert e10s_count >= 1, "Failed to locate MOZ_FORCE_DISABLE_E10S gate in libxul.so"

# --- Patch 2: nsDocShellLoadState::Serialize single-process PContent crash ---
assert len(refs["docshell"]) >= 1, "Failed to locate nsDocShellLoadState PContent assert ref"
ds_count = 0
for pc in refs["docshell"]:
    for back in range(1, 40):
        site = pc - back * 4
        insn = rd32(site)
        # tbz w0, #0, epilogue followed closely by ldr x0, [x8, #40] (0xf9401500) and cbz x0, abort
        if (insn & 0xfff8001f) == 0x36000000:
            if rd32(site + 8) == 0xf9401500 and (rd32(site + 12) & 0xff00001f) == 0xb4000000:
                imm14 = (insn >> 5) & 0x3fff
                if imm14 & (1 << 13):
                    imm14 -= (1 << 14)
                epilogue = site + (imm14 << 2)
                wr32(site, encode_b(site, epilogue))
                print(f"Patched libxul.so nsDocShellLoadState::Serialize tbz->b {hex(epilogue)} at {hex(site)}")
                ds_count += 1
                break
assert ds_count == 1, f"Expected 1 nsDocShellLoadState patch, got {ds_count}"

# --- Patch 3: nsThreadPool thread limits (<=2 threads, <=1 idle, 15s idle max; StreamTrans 5s) ---
assert len(refs["streamtrans"]) == 1, f"Expected 1 StreamTrans ref, got {len(refs['streamtrans'])}"
st_pc = refs["streamtrans"][0]

# 3d: StreamTrans idle max timeout 30000ms -> 5000ms
st_timeout_patched = False
for fwd in range(1, 36):
    site = st_pc + fwd * 4
    if rd32(site) == 0x528ea601:  # mov w1, #30000
        wr32(site, 0x52827101)    # mov w1, #5000
        print(f"Patched libxul.so StreamTrans idle timeout 30000->5000ms at {hex(site)}")
        st_timeout_patched = True
        break
assert st_timeout_patched, "Failed to locate StreamTrans 30000ms timeout"

# Locate nsThreadPool::nsThreadPool via `bl <ctor>` right before StreamTrans ref
ctor_va = None
for back in range(1, 14):
    tgt = decode_bl(st_pc - back * 4, rd32(st_pc - back * 4))
    if tgt is not None:
        ctor_va = tgt
        break
assert ctor_va is not None, "Failed to locate nsThreadPool::nsThreadPool"

# Locate nsThreadPool vtable (+0x100) from ctor prologue
vt_base = None
vt_va = None
for k in range(0, 12):
    a = ctor_va + k * 4
    dec = decode_adrp(a, rd32(a))
    if dec and dec[0] == 8:
        n2 = rd32(a + 4)
        if (n2 & 0xffc003ff) == 0x91000108:  # add x8, x8, #imm12
            vt_base = dec[1] + ((n2 >> 10) & 0xfff)
            # Check for add x8, x8, #0x100 (0x91040108)
            for m in range(2, 6):
                if rd32(a + m * 4) == 0x91040108:
                    vt_va = vt_base + 0x100
                    break
            break
assert vt_va is not None, "Failed to locate nsThreadPool vtable"

# 3a: nsThreadPool::nsThreadPool default timeout 60000->3750ms and default mThreadLimit 4->1
ctor_timeout = ctor_limit = False
for k in range(0, 80):
    a = ctor_va + k * 4
    ins = rd32(a)
    if ins == 0xf2e81da8:  # movk x8, #0x40ed, lsl #48 (60000.0 ms)
        wr32(a, 0xf2e815a8)  # movk x8, #0x40ad, lsl #48 (3750.0 ms)
        print(f"Patched libxul.so nsThreadPool default idle timeout 60000->3750ms at {hex(a)}")
        ctor_timeout = True
    elif ins == 0xc8dffe80 and not ctor_limit:  # ldar x0, [x20] (MOZ_LOG tail)
        for m in range(3, 10):
            if rd32(a + m * 4) == 0xa9414ff4:  # ldp x20, x19, [sp, #16]
                wr32(a, 0x52800028)       # mov w8, #1
                wr32(a + 4, 0xb9009a68)   # str w8, [x19, #152] (mThreadLimit = 1)
                wr32(a + 8, encode_b(a + 8, a + m * 4))
                print(f"Patched libxul.so nsThreadPool default mThreadLimit 4->1 at {hex(a)}")
                ctor_limit = True
                break
assert ctor_timeout and ctor_limit, f"nsThreadPool ctor patch incomplete ({ctor_timeout}, {ctor_limit})"

# 3b: nsThreadPool::SetThreadLimit (vtable +120) clamp w20 <= 1
stl_thunk = rd64(vt_va + 120)
stl_impl = None
for k in range(0, 6):
    tgt = decode_bl(stl_thunk + k * 4, rd32(stl_thunk + k * 4))
    if tgt is not None:
        stl_impl = tgt
        break
assert stl_impl is not None, "Failed to locate SetThreadLimit impl"
stl_patched = False
for k in range(0, 20):
    a = stl_impl + k * 4
    dec = decode_adrp(a, rd32(a))
    if dec and dec[0] == 21 and rd32(a + 8) == 0xc8dffea0:  # adrp x21; add x21; ldar x0, [x21]
        for m in range(4, 12):
            if rd32(a + m * 4) == 0xb9409e68 and rd32(a + (m + 1) * 4) == 0xb9009a74:
                wr32(a, 0x7100069f)       # cmp w20, #1
                wr32(a + 4, 0x52800028)   # mov w8, #1
                wr32(a + 8, 0x1a948114)   # csel w20, w8, w20, hi
                wr32(a + 12, encode_b(a + 12, a + m * 4))
                print(f"Patched libxul.so nsThreadPool::SetThreadLimit clamp<=1 at {hex(a)}")
                stl_patched = True
                break
        break
assert stl_patched, "Failed to patch nsThreadPool::SetThreadLimit"

# 3c: nsThreadPool::SetIdleThreadLimit (vtable +136) clamp w20 <= 1
sitl_thunk = rd64(vt_va + 136)
sitl_impl = None
for k in range(0, 6):
    tgt = decode_bl(sitl_thunk + k * 4, rd32(sitl_thunk + k * 4))
    if tgt is not None:
        sitl_impl = tgt
        break
assert sitl_impl is not None, "Failed to locate SetIdleThreadLimit impl"
sitl_patched = False
for k in range(0, 20):
    a = sitl_impl + k * 4
    dec = decode_adrp(a, rd32(a))
    if dec and dec[0] == 21 and rd32(a + 8) == 0xc8dffea0:  # adrp x21; add x21; ldar x0, [x21]
        for m in range(4, 12):
            if rd32(a + m * 4) == 0xaa1303f5:  # mov x21, x19
                wr32(a, 0x7100069f)       # cmp w20, #1
                wr32(a + 4, 0x52800028)   # mov w8, #1
                wr32(a + 8, 0x1a948114)   # csel w20, w8, w20, hi
                wr32(a + 12, encode_b(a + 12, a + m * 4))
                print(f"Patched libxul.so nsThreadPool::SetIdleThreadLimit clamp<=1 at {hex(a)}")
                sitl_patched = True
                break
        break
assert sitl_patched, "Failed to patch nsThreadPool::SetIdleThreadLimit"

# --- Patch 4: IProtocol::ChannelSend NULL this guard (single-process PContent crash at far 0x15) ---
assert len(refs["navtrav"]) >= 1, "Failed to locate Msg_DispatchNavigateToTraversable refs"
cs_set = set()
for npc in refs["navtrav"]:
    for fwd in range(1, 32):
        tgt = decode_bl(npc + fwd * 4, rd32(npc + fwd * 4))
        if tgt is not None and rd32(tgt + 0x18) == 0x39405413 and rd32(tgt + 0x1c) == 0x7100067f:
            cs_set.add(tgt)
            break
assert len(cs_set) == 1, f"Expected 1 IProtocol::ChannelSend, got {[hex(x) for x in cs_set]}"
cs_va = next(iter(cs_set))
assert rd32(cs_va + 0x20) == 0x540001a1 and rd32(cs_va + 0x70) == 0x54000081, "Unexpected ChannelSend layout"
wr32(cs_va + 0x08, 0x52800013)  # mov w19, #0
wr32(cs_va + 0x0c, 0xb4000240)  # cbz x0, +0x48 (epilogue returning false)
wr32(cs_va + 0x10, 0x39405413)  # ldrb w19, [x0, #0x15]
wr32(cs_va + 0x14, 0x7100067f)  # cmp w19, #1
wr32(cs_va + 0x18, 0x540001e1)  # b.ne +0x3c (epilogue returning false)
wr32(cs_va + 0x1c, 0xd503201f)  # nop
wr32(cs_va + 0x20, 0xd503201f)  # nop
wr32(cs_va + 0x70, 0xd503201f)  # nop (skip stack_chk_fail since prologue canary slot reused)
print(f"Patched libxul.so IProtocol::ChannelSend NULL guard at {hex(cs_va)}")

# --- Patch 5: BaseScript::isModule() relazified script guard (MOZ_RELEASE_ASSERT(idx < storage_.size())) ---
# GC can relazify a non-module caller script (data_ = nullptr) while an async dynamic import() is in flight.
# Module scripts are never relazified, so returning false instead of crashing is exact.
ismod_pat = struct.pack("<IIIIIIII",
    0xf9402008, 0xb4000208, 0xf9402409, 0xb940010a,
    0xf9400529, 0xb9401529, 0x6b0a013f, 0x54000142)
ismod_hits = []
scan = text_off
text_end = text_off + text_sz
while True:
    pos = data.find(ismod_pat, scan, text_end)
    if pos == -1:
        break
    va = off_to_va(pos)
    if (rd32(va + 0x38) == 0x7100391f and rd32(va + 0x3c) == 0x1a9f17e0
            and rd32(va + 0x40) == 0xd65f03c0 and rd32(va + 0x44) == 0xf81f0ffe):
        ismod_hits.append(va)
    scan = pos + 4
assert len(ismod_hits) == 1, f"Expected 1 BaseScript::isModule, got {[hex(x) for x in ismod_hits]}"
ismod_va = ismod_hits[0]
wr32(ismod_va + 0x44, 0x52800000)  # mov w0, #0
wr32(ismod_va + 0x48, 0xd65f03c0)  # ret
print(f"Patched libxul.so BaseScript::isModule() relazified guard at {hex(ismod_va + 0x44)}")

open(path, "wb").write(data)
PY
	# Suppress the non-dismissible "The security sandbox is disabled" banner in single-process Switch mode
	python3 - "$ROOT/usr/lib/firefox-esr/omni.ja" <<'PY' || exit 1
import struct, sys, zipfile, zlib

omni = sys.argv[1]
with zipfile.ZipFile(omni, "r") as zf:
    info = zf.getinfo("modules/SandboxUtils.sys.mjs")
    assert info.compress_type == 0, f"expected STORED SandboxUtils.sys.mjs, got {info.compress_type}"
    old_bytes = zf.read(info.filename)
    old_crc = info.CRC
    lh_pos = info.header_offset

needle = b"if (sandboxSettings.effectiveContentSandboxLevel === 0) {"
repl   = b"if (false) {                                             "
assert len(needle) == len(repl) and needle in old_bytes, "SandboxUtils check not found"
new_bytes = old_bytes.replace(needle, repl, 1)
new_crc = zlib.crc32(new_bytes) & 0xffffffff

blob = bytearray(open(omni, "rb").read())
pos = blob.find(old_bytes)
assert pos != -1 and blob.find(old_bytes, pos + 1) == -1
blob[pos:pos + len(old_bytes)] = new_bytes
assert blob[lh_pos:lh_pos + 4] == b"PK\x03\x04" and struct.unpack_from("<I", blob, lh_pos + 14)[0] == old_crc
struct.pack_into("<I", blob, lh_pos + 14, new_crc)

fn_bytes = info.filename.encode("utf-8")
cd_hits = 0
idx = 0
while True:
    c = blob.find(b"PK\x01\x02", idx)
    if c == -1:
        break
    fn_len = struct.unpack_from("<H", blob, c + 28)[0]
    if blob[c + 46:c + 46 + fn_len] == fn_bytes and struct.unpack_from("<I", blob, c + 16)[0] == old_crc:
        struct.pack_into("<I", blob, c + 16, new_crc)
        cd_hits += 1
    idx = c + 4
assert cd_hits == 1, f"expected 1 CD header, got {cd_hits}"
open(omni, "wb").write(blob)

with zipfile.ZipFile(omni, "r") as zchk:
    assert zchk.testzip() is None, "omni.ja CRC check failed"
print("Patched omni.ja SandboxUtils.sys.mjs (disabled sandbox warning banner)")
PY
	mkdir -p "$ROOT/usr/lib/firefox-esr/defaults/pref" "$ROOT/etc/firefox-esr"
	cat >"$ROOT/usr/lib/firefox-esr/defaults/pref/firefox2switch.js" <<'EOF'
// Firefox2Switch: single-process (non-e10s, non-Fission) & low-memory config for Nintendo Switch (LKL + gx)
pref("browser.tabs.remote.autostart", false);
pref("browser.tabs.remote.autostart.2", false);
pref("browser.tabs.remote.force-disable", true);
pref("browser.tabs.remote.separateFileUriProcess", false);
pref("browser.tabs.remote.separatePrivilegedMozillaWebContentProcess", false);
pref("browser.tabs.remote.separatePrivilegedContentProcess", false);
pref("fission.autostart", false);
pref("fission.autostart.session", false);
pref("extensions.webextensions.remote", false);
pref("dom.ipc.processCount", 1);
pref("dom.ipc.forkserver.enable", false);
pref("layers.gpu-process.enabled", false);
pref("layers.omtp.enabled", false);
pref("media.rdd-process.enabled", false);
pref("media.rdd-ffmpeg.enabled", false);
pref("media.rdd-ffvpx.enabled", false);
pref("media.rdd-opus.enabled", false);
pref("media.rdd-theora.enabled", false);
pref("media.rdd-vorbis.enabled", false);
pref("media.rdd-vpx.enabled", false);
pref("media.rdd-wav.enabled", false);
pref("media.utility-process.enabled", false);
pref("media.utility-ffmpeg.enabled", false);
pref("media.utility-ffvpx.enabled", false);
pref("media.utility-opus.enabled", false);
pref("media.utility-vorbis.enabled", false);
pref("media.utility-wav.enabled", false);
pref("media.audioipc.pool_size", 1);
pref("network.process.enabled", false);
pref("security.sandbox.content.level", 0);
pref("security.sandbox.gmp.level", 0);
pref("security.sandbox.rdd.level", 0);
pref("security.sandbox.socket.level", 0);
pref("browser.cache.disk.capacity", 32768);
pref("browser.cache.memory.capacity", 32768);
pref("browser.sessionhistory.max_total_viewers", 1);
pref("browser.shell.checkDefaultBrowser", false);
pref("browser.startup.homepage_override.mstone", "ignore");
pref("browser.aboutwelcome.enabled", false);
pref("datareporting.policy.dataSubmissionEnabled", false);
pref("datareporting.healthreport.uploadEnabled", false);
pref("toolkit.telemetry.enabled", false);
pref("app.update.enabled", false);
pref("extensions.pocket.enabled", false);
pref("widget.dmabuf.force-enabled", false);
pref("gfx.webrender.software", true);
pref("dom.max_script_run_time", 15);
pref("dom.max_chrome_script_run_time", 0);
// Switch performance & stability: enable Baseline + IonMonkey + Wasm JIT on-thread
// (concurrent_recompilation=false keeps 0 extra compiler threads under Horizon's 96-thread limit)
pref("javascript.options.ion", true);
pref("javascript.options.baselinejit", true);
pref("javascript.options.wasm_ionjit", false);
pref("javascript.options.wasm_optimizingjit", false);
pref("javascript.options.wasm_baselinejit", true);
pref("javascript.options.wasm_disable_huge_memory", true);
pref("javascript.options.concurrent_recompilation", false);
pref("javascript.options.mem.high_water_mark", 64);
pref("image.multithreaded_decoding.limit", 1);
pref("dom.workers.maxPerDomain", 1);
pref("dom.serviceWorkers.enabled", false);
pref("dom.indexedDB.enabled", false);
pref("dom.push.enabled", false);
pref("media.peerconnection.enabled", false);
pref("media.cubeb.sandbox", false);
pref("browser.formfill.enable", false);
pref("media.gmp-provider.enabled", false);
pref("media.eme.enabled", false);
pref("media.gmp-gmpopenh264.enabled", false);
pref("media.gmp-widevinecdm.enabled", false);
pref("media.gmp.decoder.enabled", false);
pref("accessibility.force_disabled", 1);
// Route <input type="file"> directly to GtkFileChooserDialog intercepted by libgxfilepicker.so
// (skips failing D-Bus xdg-desktop-portal proxy; zero dialog delay prevents ShouldIgnoreResponse drops)
pref("widget.use-xdg-desktop-portal.file-picker", 0);
pref("security.dialog_enable_delay", 0);
pref("browser.download.useDownloadDir", true);
pref("browser.download.folderList", 1);
// Use RAM cache instead of SD card disk cache (eliminates Cache2 & BgIOThreadPool threads)
pref("browser.cache.disk.enable", false);
pref("browser.cache.memory.enable", true);
// Disable popups/tooltips/autocomplete dropdowns (each Wayland popup spawns 4 WebRender threads)
pref("browser.urlbar.maxRichResults", 0);
pref("browser.urlbar.suggest.history", false);
pref("browser.urlbar.suggest.bookmark", false);
pref("browser.urlbar.suggest.openpage", false);
pref("browser.urlbar.suggest.searches", false);
pref("browser.urlbar.suggest.topsites", false);
pref("browser.urlbar.suggest.engines", false);
pref("browser.urlbar.showSearchSuggestionsFirst", false);
pref("browser.urlbar.quicksuggest.enabled", false);
pref("browser.urlbar.suggest.quicksuggest.sponsored", false);
pref("browser.urlbar.suggest.quicksuggest.nonsponsored", false);
pref("browser.search.suggest.enabled", false);
pref("dom.popup_maximum", 1);
pref("browser.tabs.warnOnClose", false);
pref("browser.formfill.enable", false);
pref("browser.chrome.toolbar_tips", false);
pref("browser.tabs.hoverPreview.enabled", false);
pref("browser.tabs.hoverPreview.showThumbnails", false);
pref("ui.tooltipDelay", 999999);
// Disable SafeBrowsing, tracking lists, prefetching, HTTP/3, and Glean telemetry threads
pref("browser.safebrowsing.enabled", false);
pref("browser.safebrowsing.malware.enabled", false);
pref("browser.safebrowsing.phishing.enabled", false);
pref("browser.safebrowsing.downloads.enabled", false);
pref("browser.safebrowsing.blockedURIs.enabled", false);
pref("browser.safebrowsing.downloads.remote.enabled", false);
pref("browser.safebrowsing.provider.google.updateURL", "");
pref("browser.safebrowsing.provider.google4.updateURL", "");
pref("browser.safebrowsing.provider.mozilla.updateURL", "");
pref("privacy.trackingprotection.enabled", false);
pref("privacy.trackingprotection.socialtracking.enabled", false);
pref("network.dns.disablePrefetch", true);
pref("network.dns.disablePrefetchFromHTTPS", true);
pref("network.dns.disableIPv6", true);
pref("network.dns.max_high_priority_threads", 1);
pref("network.dns.max_any_priority_threads", 1);
pref("places.history.enabled", false);
pref("network.predictor.enabled", false);
pref("network.prefetch-next", false);
pref("network.http.http3.enabled", false);
pref("network.http.speculative-parallel-limit", 0);
pref("network.http.max-connections", 24);
pref("network.http.max-persistent-connections-per-server", 6);
pref("network.http.max-urgent-start-excessive-connections-per-host", 3);
pref("network.http.keep-alive.timeout", 30);
pref("network.dnsCacheExpiration", 300);
// Ultra-light 30 FPS profile: reduced motion, no AV1 multi-thread decode, no RemoteSettings/OCSP/bfcache
pref("layout.frame_rate", 30);
pref("general.smoothScroll", false);
pref("ui.prefersReducedMotion", 1);
pref("dom.maxHardwareConcurrency", 1);
pref("dom.workers.maxPerDomain.chrome", 1);
pref("javascript.options.helper_thread_count", 1);
pref("security.sandbox.warn_unprivileged_namespaces", false);
pref("media.av1.enabled", false);
pref("media.ffmpeg.enabled", true);
pref("media.ffmpeg.low-latency.enabled", false);
pref("media.ffvpx.enabled", true);
pref("media.ffvpx.low-latency.enabled", false);
pref("media.num-decode-threads", 1);
pref("media.cubeb.backend", "alsa");
pref("media.cache_size", 16384);
pref("media.memory_cache_max_size", 8192);
pref("media.cache_readahead_limit", 12);
pref("media.cache_resume_threshold", 6);
pref("media.mediasource.vp9.enabled", false);
pref("dom.w3c_touch_events.enabled", 0);
pref("media.autoplay.default", 5);
pref("media.hardware-video-decoding.enabled", false);
pref("media.navigator.enabled", false);
pref("media.webspeech.synth.enabled", false);
pref("media.webspeech.recognition.enable", false);
pref("gfx.canvas.accelerated", false);
pref("layout.css.backdrop-filter.enabled", false);
pref("browser.cache.memory.capacity", 16384);
pref("browser.cache.memory.max_entry_size", 4096);
pref("image.mem.decode_bytes_at_a_time", 262144);
pref("image.mem.discardable", true);
pref("image.mem.surfacecache.max_size_kb", 16384);
pref("image.mem.surfacecache.min_expiration_ms", 10000);
pref("image.mem.surfacecache.discard_factor", 2);
pref("javascript.options.mem.high_water_mark", 16);
pref("javascript.options.mem.gc_incremental_slice_ms", 5);
pref("javascript.options.mem.gc_high_frequency_heap_growth_max", 125);
pref("javascript.options.mem.gc_min_empty_chunk_count", 0);
pref("javascript.options.mem.gc_max_empty_chunk_count", 1);
pref("javascript.options.mem.notify", true);
pref("memory.free_dirty_pages", true);
pref("toolkit.telemetry.unified", false);
pref("toolkit.telemetry.server", "");
pref("toolkit.telemetry.archive.enabled", false);
pref("toolkit.telemetry.bhrPing.enabled", false);
pref("toolkit.telemetry.firstShutdownPing.enabled", false);
pref("toolkit.telemetry.newProfilePing.enabled", false);
pref("toolkit.telemetry.shutdownPingSender.enabled", false);
pref("toolkit.telemetry.updatePing.enabled", false);
pref("datareporting.usage.uploadEnabled", false);
pref("browser.tabs.unloadOnLowMemory", true);
pref("browser.tabs.min_inactive_duration_before_unload", 30000);
pref("browser.low_commit_space_threshold_mb", 128);
pref("browser.low_commit_space_threshold_percent", 10);
pref("toolkit.cosmeticAnimations.enabled", false);
pref("browser.tabs.animate", false);
pref("browser.fullscreen.animate", false);
pref("browser.download.animateNotifications", false);
pref("browser.uidensity", 1);
pref("nglayout.initialpaint.delay", 0);
pref("nglayout.initialpaint.delay_in_oopif", 0);
pref("network.http.pacing.requests.enabled", false);
pref("browser.sessionhistory.max_entries", 5);
pref("browser.sessionhistory.max_total_viewers", 0);
pref("extensions.systemAddon.update.enabled", false);
pref("extensions.blocklist.enabled", false);
pref("extensions.getAddons.cache.enabled", false);
pref("security.OCSP.enabled", 0);
pref("security.remote_settings.crlite_filters.enabled", false);
pref("services.settings.poll_interval", 31536000);
pref("browser.newtabpage.enabled", false);
pref("browser.region.network.url", "");
pref("captivedetect.canonicalURL", "");
pref("network.captive-portal-service.enabled", false);
pref("network.connectivity-service.enabled", false);
pref("dom.battery.enabled", false);
pref("dom.gamepad.enabled", false);
pref("browser.sessionstore.interval", 3600000);
pref("browser.sessionstore.max_tabs_undo", 0);
pref("browser.sessionstore.max_windows_undo", 0);
pref("browser.sessionstore.resume_from_crash", false);
pref("browser.sessionstore.max_resumed_crashes", 0);
pref("browser.sessionstore.privacy_level", 2);
pref("browser.sessionstore.max_serialize_back", 0);
pref("browser.sessionstore.max_serialize_forward", 0);
pref("browser.sessionstore.persist_closed_tabs_between_sessions", false);
pref("browser.startup.page", 1);
pref("telemetry.fog.enabled", false);
pref("toolkit.telemetry.unified", false);
pref("toolkit.telemetry.archive.enabled", false);
pref("toolkit.telemetry.bhrPing.enabled", false);
pref("toolkit.telemetry.firstShutdownPing.enabled", false);
pref("toolkit.telemetry.newProfilePing.enabled", false);
pref("toolkit.telemetry.reportingpolicy.firstRun", false);
pref("toolkit.telemetry.shutdownPingSender.enabled", false);
pref("toolkit.telemetry.updatePing.enabled", false);
pref("toolkit.telemetry.pioneer-new-studies-available", false);
pref("app.shield.optoutstudies.enabled", false);
pref("browser.ping-centre.telemetry", false);
pref("browser.newtabpage.activity-stream.feeds.telemetry", false);
pref("browser.newtabpage.activity-stream.telemetry", false);
pref("browser.newtabpage.activity-stream.feeds.topsites", false);
pref("browser.newtabpage.activity-stream.feeds.section.topstories", false);
pref("browser.newtabpage.activity-stream.showSponsored", false);
pref("browser.newtabpage.activity-stream.showSponsoredTopSites", false);
pref("identity.fxaccounts.enabled", false);
pref("browser.search.update", false);
pref("browser.translations.enable", false);
pref("browser.ml.enable", false);
pref("browser.ml.chat.enabled", false);
pref("browser.ml.chat.menu", false);
pref("browser.ml.chat.shortcuts", false);
pref("browser.ml.linkPreview.enabled", false);
pref("browser.tabs.groups.smart.enabled", false);
pref("extensions.ml.enabled", false);
pref("network.http.rcwn.enabled", false);
pref("dom.serviceWorkers.enabled", false);
pref("dom.push.enabled", false);
pref("dom.webnotifications.enabled", false);
pref("media.peerconnection.enabled", false);
pref("reader.parse-on-load.enabled", false);
pref("layout.spellcheckDefault", 0);
pref("pdfjs.disabled", true);
pref("devtools.enabled", false);
pref("gfx.font_rendering.opentype_svg.enabled", false);
pref("gfx.webrender.enable-low-priority-pool", false);
pref("browser.safebrowsing.provider.google5.enabled", false);
pref("browser.safebrowsing.realTime.enabled", false);
pref("ui.systemUsesDarkTheme", 1);
EOF
	cp "$ROOT/usr/lib/firefox-esr/defaults/pref/firefox2switch.js" "$ROOT/etc/firefox-esr/firefox-esr.js"
	mkdir -p "$ROOT/usr/share/firefox-esr/browser/defaults/preferences" "$ROOT/usr/share/firefox-esr/distribution" "$ROOT/etc/firefox/policies"
	cp "$ROOT/usr/lib/firefox-esr/defaults/pref/firefox2switch.js" "$ROOT/usr/share/firefox-esr/browser/defaults/preferences/firefox2switch.js"
	cat >"$ROOT/usr/share/firefox-esr/distribution/policies.json" <<'EOF'
{
  "policies": {
    "DisableTelemetry": true,
    "DisableFirefoxStudies": true,
    "DisablePocket": true,
    "DisableAppUpdate": true,
    "DisableFeedbackCommands": true,
    "DisableFirefoxAccounts": true,
    "DisableFormHistory": true,
    "OfferToSaveLogins": false,
    "PasswordManagerEnabled": false,
    "EnableTrackingProtection": { "Value": false, "Locked": true },
    "NetworkPrediction": false,
    "SearchSuggestEnabled": false,
    "GenerativeAI": {
      "Enabled": false,
      "Chatbot": false,
      "LinkPreviews": false,
      "TabGroups": false,
      "Locked": true
    }
  }
}
EOF
	# Point system policy path at /tmp/policies.json so host_nx.c can inject Launcher bookmarks at boot;
	# when absent (PC test bench), Firefox falls back to distribution/policies.json above.
	ln -sf /tmp/policies.json "$ROOT/etc/firefox/policies/policies.json"

	# Collect every shared library needed by firefox-esr and its internal .so modules
	echo "== collecting arm64 shared libraries"
	LIBS_LIST=$(mktemp)
	FFMPEG_LIB="$ARM64_LIB"
	[ -e /usr/local/ffmpeg-min/lib/libavcodec.so.59 ] && FFMPEG_LIB=/usr/local/ffmpeg-min/lib
	for bin in "$FIREFOX_BIN" "$FIREFOX_DIR"/*.so \
		$FFMPEG_LIB/libavcodec.so.59 $FFMPEG_LIB/libavutil.so.57 $FFMPEG_LIB/libswresample.so.4; do
		[ -e "$bin" ] || continue
		$QEMU $ARM64_LD --library-path "$FFMPEG_LIB:$FIREFOX_DIR:$ARM64_LIB" --list "$bin" 2>/dev/null \
			| awk '$2 == "=>" && $3 ~ /^\// { print $3 }' >>"$LIBS_LIST"
	done
	# Add runtime-loaded GTK3, Wayland, NSS, GdkPixbuf, and FFmpeg (H.264/AAC/MP4) codec libraries
	for extra in \
		$ARM64_LIB/libsoftokn3.so $ARM64_LIB/libfreebl3.so $ARM64_LIB/libfreeblpriv3.so \
		$ARM64_LIB/libnssckbi.so $ARM64_LIB/libnssdbm3.so $ARM64_LIB/libsqlite3.so.0 \
		$ARM64_LIB/libnss_*.so.2 $ARM64_LIB/libgcc_s.so.1 \
		$ARM64_LIB/libwayland-client.so.0 $ARM64_LIB/libwayland-egl.so.1 $ARM64_LIB/libwayland-cursor.so.0 \
		$ARM64_LIB/libgtk-3.so.0 $ARM64_LIB/libgdk-3.so.0 $ARM64_LIB/libxkbcommon.so.0 \
		$ARM64_LIB/libdbus-1.so.3 $ARM64_LIB/libdbus-glib-1.so.2 \
		$ARM64_LIB/libepoxy.so.0 $ARM64_LIB/libatk-1.0.so.0 $ARM64_LIB/libatk-bridge-2.0.so.0 \
		$FFMPEG_LIB/libavcodec.so.59 $FFMPEG_LIB/libavutil.so.57 $FFMPEG_LIB/libswresample.so.4; do
		[ -e "$extra" ] && echo "$extra" >>"$LIBS_LIST"
	done

	sort -u "$LIBS_LIST" | while read -r lib; do
		[ -e "$lib" ] || continue
		# Skip libraries already inside /usr/lib/firefox-esr
		case "$lib" in
			/usr/lib/firefox-esr/*) continue ;;
		esac
		cp -L "$lib" "$ROOT/lib/" || true
	done
	rm -f "$LIBS_LIST"

	cp -L $ARM64_LD "$ROOT/lib/ld-linux-aarch64.so.1" || exit 1

	# GdkPixbuf loaders & GLib schemas (needed by GTK3 UI)
	if [ -d "$ARM64_LIB/gdk-pixbuf-2.0" ]; then
		cp -rL "$ARM64_LIB/gdk-pixbuf-2.0" "$ROOT/usr/lib/aarch64-linux-gnu/" || true
		for loader in "$ARM64_LIB"/gdk-pixbuf-2.0/*/loaders/*.so; do
			[ -e "$loader" ] || continue
			$QEMU $ARM64_LD --list "$loader" 2>/dev/null \
				| awk '$2 == "=>" && $3 ~ /^\// { print $3 }' \
				| while read -r l; do [ -e "$l" ] && cp -nL "$l" "$ROOT/lib/" || true; done
		done
		if [ -x "$ARM64_LIB/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders" ]; then
			$QEMU "$ARM64_LIB/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders" \
				>"$ROOT/usr/lib/aarch64-linux-gnu/gdk-pixbuf-2.0/2.10.0/loaders.cache" 2>/dev/null || true
		fi
	fi
	if [ -d /usr/share/glib-2.0/schemas ]; then
		cp -rL /usr/share/glib-2.0/schemas "$ROOT/usr/share/glib-2.0/" || true
		if [ -x "$ARM64_LIB/glib-2.0/glib-compile-schemas" ]; then
			$QEMU "$ARM64_LIB/glib-2.0/glib-compile-schemas" "$ROOT/usr/share/glib-2.0/schemas" 2>/dev/null || true
		fi
	fi
	[ -d /usr/share/mime ] && cp -rL /usr/share/mime "$ROOT/usr/share/" || true

	# Replace libEGL / libGLESv2 with gx host GPU shims
	for lib in libEGL.so.1 libGLESv2.so.2; do
		[ ! -e "$OUT/sysroot/lib/$lib" ] || cp "$OUT/sysroot/lib/$lib" "$ROOT/lib/" || exit 1
	done
	[ ! -e "$OUT/sysroot/lib/libgxvideo.so" ] || cp "$OUT/sysroot/lib/libgxvideo.so" "$ROOT/lib/" || exit 1

	# Build gx's ALSA shim (libasound.so.2) matching Firefox's snd_* imports
	CC=aarch64-linux-gnu-gcc
	A=$OUT/asound
	mkdir -p "$A"
	for bin in "$FIREFOX_BIN" "$FIREFOX_DIR/libxul.so" "$FIREFOX_DIR/libmozsqlite3.so"; do
		[ -e "$bin" ] && aarch64-linux-gnu-readelf --dyn-syms -W "$bin" 2>/dev/null
	done | awk '$7 == "UND" && $8 ~ /^snd_/ { sub(/ \([0-9]+\)$/, ""); print $8 }' | sort -u >"$A/imports"
	# Always include all ALSA symbols Firefox's cubeb_alsa loads via dlopen/dlsym
	cat >>"$A/imports" <<'EOF'
snd_config@ALSA_0.9
snd_config_add@ALSA_0.9
snd_config_copy@ALSA_0.9
snd_config_delete@ALSA_0.9
snd_config_get_id@ALSA_0.9
snd_config_get_string@ALSA_0.9
snd_config_imake_integer@ALSA_0.9
snd_config_search@ALSA_0.9
snd_config_search_definition@ALSA_0.9
snd_lib_error_set_handler@ALSA_0.9
snd_pcm_avail_update@ALSA_0.9
snd_pcm_close@ALSA_0.9
snd_pcm_delay@ALSA_0.9
snd_pcm_drain@ALSA_0.9
snd_pcm_drop@ALSA_0.9
snd_pcm_frames_to_bytes@ALSA_0.9
snd_pcm_get_params@ALSA_0.9
snd_pcm_hw_params@ALSA_0.9
snd_pcm_hw_params_any@ALSA_0.9
snd_pcm_hw_params_free@ALSA_0.9
snd_pcm_hw_params_get_channels_max@ALSA_0.9
snd_pcm_hw_params_get_rate@ALSA_0.9
snd_pcm_hw_params_malloc@ALSA_0.9
snd_pcm_hw_params_set_access@ALSA_0.9
snd_pcm_hw_params_set_channels@ALSA_0.9
snd_pcm_hw_params_set_format@ALSA_0.9
snd_pcm_hw_params_set_rate_near@ALSA_0.9
snd_pcm_hw_params_sizeof@ALSA_0.9
snd_pcm_nonblock@ALSA_0.9
snd_pcm_open@ALSA_0.9
snd_pcm_open_lconf@ALSA_0.9
snd_pcm_pause@ALSA_0.9
snd_pcm_poll_descriptors@ALSA_0.9
snd_pcm_poll_descriptors_count@ALSA_0.9
snd_pcm_poll_descriptors_revents@ALSA_0.9
snd_pcm_prepare@ALSA_0.9
snd_pcm_readi@ALSA_0.9
snd_pcm_recover@ALSA_0.9
snd_pcm_set_params@ALSA_0.9
snd_pcm_start@ALSA_0.9
snd_pcm_state@ALSA_0.9
snd_pcm_writei@ALSA_0.9
snd_strerror@ALSA_0.9
EOF
	sort -u -o "$A/imports" "$A/imports"
	echo 'GX_THUNK(gx_audio_stream_open) GX_THUNK(gx_audio_stream_write) GX_THUNK(gx_audio_stream_queued)
GX_THUNK(gx_audio_stream_drop) GX_THUNK(gx_audio_stream_close)' | tr ' ' '\n' >"$A/host.list"
	$CC -O2 -g -Wall -fPIC -c "$SRC/guest/asound.c" -o "$A/asound.o" || exit 1
	$CC -O2 -g -Wall -fPIC -DGX_LIST="\"$A/host.list\"" -c "$SRC/guest/hostlib.c" -o "$A/host.o" || exit 1
	aarch64-linux-gnu-nm --defined-only "$A/asound.o" | awk '{ print $3 }' >"$A/have"
	sed 's/@.*//' "$A/imports" | grep -vxFf "$A/have" | awk '
		/_sizeof$/ { print "unsigned long " $0 "(void) { return 64; }"; next }
		/_open$/   { print "long " $0 "(void) { return -2; }"; next }
		           { print "long " $0 "(void) { return -38; }" }' >"$A/rest.c"
	awk -F@ '{ v = $2 == "" ? "ALSA_0.9" : $2; names[v] = names[v] " " $1 ";" }
		END { for (v in names) print v " { global:" names[v] (v == "ALSA_0.9" ? " local: *;" : "") " };" }' \
		"$A/imports" >"$A/versions"
	$CC -shared -Wl,-soname,libasound.so.2 -Wl,--version-script="$A/versions" \
		"$A/asound.o" "$A/host.o" "$A/rest.c" -o "$ROOT/lib/libasound.so.2" || exit 1
	ln -sf libasound.so.2 "$ROOT/lib/libasound.so"

	# Build gx's GTK3 file picker shim (libgxfilepicker.so) for Switch SD card uploads
	F=$OUT/filepicker
	mkdir -p "$F"
	printf 'GX_THUNK(gx_file_pick_open)\nGX_THUNK(gx_file_pick_poll)\n' >"$F/host.list"
	$CC -O2 -g -Wall -fPIC -c "$SRC/guest/filepicker.c" -o "$F/filepicker.o" || exit 1
	$CC -O2 -g -Wall -fPIC -DGX_LIST="\"$F/host.list\"" -c "$SRC/guest/hostlib.c" -o "$F/host.o" || exit 1
	$CC -shared -Wl,-soname,libgxfilepicker.so "$F/filepicker.o" "$F/host.o" -ldl -o "$ROOT/lib/libgxfilepicker.so" || exit 1

	# Build gx's Firefox FFmpeg 5.1 NVDEC shim (libgxvideo_ff.so) for hardware H.264 decode
	V=$OUT/video_ff
	mkdir -p "$V"
	printf 'GX_THUNK(gx_video_%s)\n' available open send receive copy flush close >"$V/host.list"
	$CC -O2 -g -Wall -fPIC -I/usr/include/aarch64-linux-gnu -c "$SRC/guest/video_ff.c" -o "$V/video_ff.o" || exit 1
	$CC -O2 -g -Wall -fPIC -DGX_LIST="\"$V/host.list\"" -c "$SRC/guest/hostlib.c" -o "$V/host.o" || exit 1
	$CC -shared -Wl,-soname,libgxvideo_ff.so "$V/video_ff.o" "$V/host.o" -ldl -lpthread -o "$ROOT/lib/libgxvideo_ff.so" || exit 1

	cp -rL /usr/share/fonts/truetype "$ROOT/usr/share/fonts/" || exit 1
	cp -rL /etc/fonts "$ROOT/etc/" || exit 1
	cp -L /etc/ssl/certs/ca-certificates.crt "$ROOT/etc/ssl/certs/" || exit 1
	echo "root:x:0:0:root:/root:/bin/sh" >"$ROOT/etc/passwd"
	echo "root:x:0:" >"$ROOT/etc/group"
	cat >"$ROOT/etc/hosts" <<'EOF'
127.0.0.1 localhost
# Zero-CPU tracker blocker (leaves YouTube/Google ad endpoints intact so unextended YouTube does not abort playback)
0.0.0.0 dmads.dailymotion.com
0.0.0.0 connect.facebook.net an.facebook.com pixel.facebook.com
0.0.0.0 cdn.taboola.com trc.taboola.com widgets.outbrain.com log.outbrain.com
0.0.0.0 static.criteo.net gum.criteo.com
0.0.0.0 c.amazon-adsystem.com aax.amazon-adsystem.com z-na.amazon-adsystem.com
0.0.0.0 ads.pubmatic.com hbopenbid.pubmatic.com fastlane.rubiconproject.com
0.0.0.0 ib.adnxs.com acdn.adnxs.com as-sec.casalemedia.com
0.0.0.0 sb.scorecardresearch.com pixel.quantserve.com static.hotjar.com script.hotjar.com
0.0.0.0 z.moatads.com px.moatads.com bam.nr-data.net js-agent.newrelic.com
0.0.0.0 browser.sentry-cdn.com o0.ingest.sentry.io
EOF
	echo "hosts: files dns" >"$ROOT/etc/nsswitch.conf"
	echo "nameserver 10.0.2.3" >"$ROOT/etc/resolv.conf"
	echo "0123456789abcdef0123456789abcdef" >"$ROOT/etc/machine-id"
	if [ -d /usr/share/X11/xkb ]; then
		mkdir -p "$ROOT/usr/share/X11"
		cp -rL /usr/share/X11/xkb "$ROOT/usr/share/X11/" || exit 1
	fi
	if command -v xkbcli >/dev/null; then
		xkbcli compile-keymap --layout us >"$ROOT/usr/share/gx/keymap.xkb" || exit 1
	fi
	cat >"$ROOT/usr/share/gx/page.html" <<'EOF'
<!doctype html><html><head><title>SwitchFox Test</title>
<style>body{background:#0B0D18;color:#FBFBFE;font:36px sans-serif;padding:40px}
.box{width:380px;height:110px;background:linear-gradient(90deg,#FF8A4C,#9059FF);border-radius:18px;margin:20px 0}</style></head>
<body><h1>SwitchFox (Gecko Native)</h1><div class="box"></div><p id="js"></p>
<script>document.getElementById("js").textContent = "SpiderMonkey JS OK: " + navigator.userAgent;</script>
</body></html>
EOF

	size=$(( $(du -sm "$ROOT" | cut -f1) * 21 / 20 + 24 ))
	rm -f "$IMAGE"
	mke2fs -q -t ext4 -O ^has_journal -d "$ROOT" "$IMAGE" "${size}M" || exit 1
	echo "$IMAGE: ${size} MB"

	# Empty profile image packed for Switch first-run unpacking
	rm -f "$OUT/profile.ext4" "$OUT/profile.ext4.gz"
	mke2fs -q -t ext4 -L profile "$OUT/profile.ext4" 256M || exit 1
	gzip -9 -k "$OUT/profile.ext4" || exit 1

	# Command line for build-nx.sh / host_nx.c
	echo "-A$FULL_ADDRESS -e HOME=/root -e GDK_BACKEND=wayland -e MOZ_ENABLE_WAYLAND=1 -e MOZ_FORCE_DISABLE_E10S=1 -e MOZ_DISABLE_CONTENT_SANDBOX=1 -e MOZ_DISABLE_GMP_SANDBOX=1 -e MOZ_DISABLE_RDD_SANDBOX=1 -e MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 -e MOZ_DISABLE_UTILITY_SANDBOX=1 -e STYLO_THREADS=1 -e GIO_USE_VFS=local -e GSETTINGS_BACKEND=memory -e LD_PRELOAD=/lib/libgxfilepicker.so -e LD_LIBRARY_PATH=/usr/lib/firefox-esr:/lib /usr/lib/firefox-esr/firefox-esr $FULL_FLAGS" >"$OUT/firefox-full.cmd"
fi

[ -z "${NO_TESTS:-}" ] || exit 0

if [ "${1:-}" = full ]; then
	shift
	rm -rf "$OUT/firefox-frames"
	mkdir -p "$OUT/firefox-frames"
	export GX_FRAMES=$OUT/firefox-frames GX_INPUT=${GX_INPUT:-}
	[ -z "${GX_FRESH:-}" ] || rm -f "$OUT/profile-pc.ext4"
	[ -e "$OUT/profile-pc.ext4" ] || cp "$OUT/profile.ext4" "$OUT/profile-pc.ext4" || exit 1
	exec timeout ${GX_TIMEOUT:-120} $QEMU "$OUT/gx" ${GX_TRACE:+-t} -n -w -b -A $FULL_ADDRESS \
		-p "$OUT/profile-pc.ext4" \
		-e HOME=/root -e XDG_RUNTIME_DIR=/run -e WAYLAND_DISPLAY=wayland-0 \
		-e GDK_BACKEND=wayland -e MOZ_ENABLE_WAYLAND=1 -e MOZ_FORCE_DISABLE_E10S=1 \
		-e MOZ_DISABLE_CONTENT_SANDBOX=1 -e MOZ_DISABLE_GMP_SANDBOX=1 \
		-e MOZ_DISABLE_RDD_SANDBOX=1 -e MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 \
		-e MOZ_DISABLE_UTILITY_SANDBOX=1 \
		-e LD_LIBRARY_PATH=/usr/lib/firefox-esr:/lib \
		"$IMAGE" \
		/usr/lib/firefox-esr/firefox-esr $FULL_FLAGS \
		"${@:-file:///usr/share/gx/page.html}"
fi
