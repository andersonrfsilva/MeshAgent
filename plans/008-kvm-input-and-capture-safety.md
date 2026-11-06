# Plan 008: Bound KVM input and repair capture buffer ownership

> **Executor instructions**: Follow this plan step by step. Run each verification command and confirm the expected result. If a STOP condition occurs, stop and report; do not improvise. Update this plan's row in `plans/README.md` unless the reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/KVM/Linux/linux_kvm.c meshcore/KVM/Linux/linux_tile.c meshcore/KVM/MacOS/mac_kvm.c meshcore/KVM/Windows/kvm.c meshcore/KVM/Windows/tile.cpp meshcore/KVM/kvm_input_bounds.h meshcore/KVM/kvm_crc.h test/native/test_kvm_safety.c test/native/test_parsers.c makefile plans/008-kvm-input-and-capture-safety.md plans/README.md`
> Compare changed source against the excerpts below. Plan 001's new harness is expected; unexplained mismatches require stopping.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: LOW/MED (local bounds changes; medium platform and capture lifecycle risk)
- **Depends on**: plans/001-*.md (pure-C safety regression tests)
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

KVM input handlers read some payload fields without checking that the declared frame includes them. Fragmented input handling can lose progress or append at the wrong byte offset. Capture has separate hazards: world-accessible X11 shared memory, unchecked legacy display IDs, a CRC read past a tightly sized DRM buffer, and deletion of a selected Windows bitmap. Fix each site without redesigning the transport or capture backends.

## Current state

### Linux input, display selection, and shared memory

`meshcore/KVM/Linux/linux_kvm.c` contains the X11 loop and shared Linux command dispatcher. At `:894-903`:

```c
int kvm_server_inputdata(char* block, int blocklen)
{
	unsigned short type, size;
	CheckDesktopSwitch(0);

	// Decode the block header
	if (blocklen < 4) return 0;
	type = ntohs(ILibUnaligned_Read16(block));
	size = ntohs(ILibUnaligned_Read16(block + 2));
	if (size > blocklen) return 0;
```

The dispatcher has checked lengths for key/mouse/pause, but `:978-991` has unchecked two-byte payload reads:

```c
case MNG_KVM_FRAME_RATE_TIMER:
	{
		int fr = ((int)ntohs(ILibUnaligned_Read16(block + 4)));
```
```c
case MNG_KVM_SET_DISPLAY:
	{
		unsigned short newval = ntohs(ILibUnaligned_Read16(block + 4));
```

Legacy display enumeration uses `*len = x11_exports->XScreenCount(eventdisplay);` at `:612`, with valid IDs `0 .. count-1` at `:614-616`. Selection nevertheless assigns unchecked input (`:1002-1006`):

```c
// Legacy X11 screen mode
if ((int)newval == CURRENT_DISPLAY_ID) { break; }
CURRENT_DISPLAY_ID = (int)newval;
SCREEN_SEL_TARGET  = 0;
change_display = 1;
```

This reaches `DisplayHeight`, `DisplayWidth`, and `DefaultDepth` with `CURRENT_DISPLAY_ID` at `:873-877`. Physical-monitor mode at `:994-998` maps 65535 to all monitors and other values to `SCREEN_SEL_TARGET`; preserve the valid 1..N convention.

X11 input accumulation (`linux_kvm.c:1331,1338-1341`) uses total length for append, but newest-read length for parsing:

```c
cbBytesRead = read(master2slave[0], pchRequest2 + len, 30000 - len);
```
```c
len += cbBytesRead;
ptr2 = 0;
while ((ptr2 = kvm_server_inputdata((char*)pchRequest2 + ptr, cbBytesRead - ptr)) != 0) { ptr += ptr2; }
if (ptr == len) { len = 0; ptr = 0; }
```

Shared-memory capture (`linux_kvm.c:1459-1462`):

```c
shminfo.shmid = shmget(IPC_PRIVATE,
	image->bytes_per_line * image->height,
	IPC_CREAT | 0777);
shminfo.shmaddr = image->data = shmat(shminfo.shmid, 0, 0);
```

### CRC and DRM allocation

`meshcore/KVM/Linux/linux_tile.c:143-165` hashes a row using `be` as its exclusive end, then reads one byte past it:

```c
while ((bp + 4) <= be)
{
	hval += (hval << 1) + (hval << 4) + (hval << 7) + (hval << 8) + (hval << 24);
	hval ^= (int)ILibUnaligned_Read32(bp);
	bp += 4;
}
```
```c
if (be - bp >= 0) {
	hval += (hval << 1) + (hval << 4) + (hval << 7) + (hval << 8) + (hval << 24);
	hval ^= (int)ILibUnaligned_Read32(be - 3);
}
```

`meshcore/KVM/Linux/linux_kvm_drm.c` allocates exactly the padded RGB dimensions at `:437-453`:

```c
requiredSize = ((size_t)paddedWidth) * ((size_t)paddedHeight) * 3u;
```
```c
tmp = (char *)malloc(requiredSize);
```

The allocation is passed to `getTileAt(..., *desktopBuffer, *desktopBufferSize, ...)` at `:500`; no spare tail byte exists. Fix the hash reader, not the allocation. The DRM input consumer already uses accumulated length and compacts leftovers at `linux_kvm_drm.c:397-407`; retain that behavior unchanged.

### macOS and Windows input

`meshcore/KVM/MacOS/mac_kvm.c:508,521,537-545` declares a pointer array where byte storage is needed:

```c
char* pchRequest2[30000];
```
```c
cbBytesRead = read(KVM_AGENT_FD == -1 ? STDIN_FILENO: KVM_AGENT_FD, pchRequest2 + len, 30000 - len);
```
```c
len += cbBytesRead;
ptr2 = 0;
```
```c
while ((ptr2 = kvm_server_inputdata((char*)pchRequest2 + ptr, cbBytesRead - ptr)) != 0) { ptr += ptr2; }
```

Its command framing at `mac_kvm.c:366-370` checks only available header and `size > blocklen`. macOS source inspection is verified; compilation/runtime remain unverified on Linux.

`meshcore/KVM/Windows/kvm.c:642-645` reads frame rate without a payload minimum. Touch reads `block[4]`, flags at `block + 6`, and coordinates at `block + 10` and `block + 12` at `:665-671`; version 1 requires 14 total bytes. Version 2 forwards `block + 5, size - 5` at `:683-685`.

The Windows accumulation loop already parses `len - ptr` (`kvm.c:865`) but resets only when everything was consumed (`:869-874`):

```c
if (ptr == len)
{
	len = 0;
	ptr = 0;
}
// TODO: else move the reminder.
```

`ReadFile` appends into a 30000-byte array (`:843,855`). Without compaction, consumed prefixes keep occupying that capacity. Windows source inspection is verified; compilation/runtime remain unverified on Linux.

### Windows bitmap ownership

`meshcore/KVM/Windows/tile.cpp:490-497` deletes the bitmap before replacing its selection in the memory DC:

```c
if (hCapturedBitmap) DeleteObject(hCapturedBitmap);
if ((hCapturedBitmap = CreateCompatibleBitmap(hDesktopDC, adjust_screen_size(SCALED_WIDTH), adjust_screen_size(SCALED_HEIGHT))) == NULL)
```
```c
if (SelectObject(hCaptureDC, hCapturedBitmap) == NULL) { KVMDEBUG("SelectObject() failed", 0); return(1); }
```

Initialization also selects it without retaining the previous object (`tile.cpp:608-609`). Capture must restore the original bitmap before deletion and on shutdown.

Shutdown is `teardown_gdiplus` at `meshcore/KVM/Windows/tile.cpp:622-630`; it currently releases the DC before deleting the bitmap:

```c
DeleteDC(hCaptureDC);
DeleteObject(hCapturedBitmap);
```

### Conventions and test boundary

`makefile:240` uses gnu99. Match tabs and Allman braces in touched C; preserve existing C++ conventions in `tile.cpp`. `meshcore/meshdefines.h:24-46` supplies the pure enum constants, including `MNG_KVM_SET_DISPLAY = 12`, `MNG_KVM_FRAME_RATE_TIMER = 13`, and `MNG_KVM_TOUCH = 15`.

The Linux implementation includes X11 headers at `linux_kvm.c:34-37` and calls `CheckDesktopSwitch` before parsing. Do not link that whole file into the native harness. A small pure-C validation helper can be isolated and used by the real switch. The Linux entry is not a standalone loopback command: `kvm_server_mainloop` selects DRM/X11 at `:1624-1633`, and the relay forks then calls it after setting XAUTHORITY/DISPLAY at `:1842,1879-1884`. Do not invent a `-kvm1` CLI test. Full X11/DRM behavior is build-only here unless an actual live KVM session is available.

## Commands you will need

Run from repository root. No advisor builds or tests were run.

| Purpose | Command | Expected on success |
|---|---|---|
| Prerequisite | `make -n test` | Plan 001 native harness exists |
| Pure safety tests | `make test` | Pass with ASan/UBSan |
| Linux production build | `make linux ARCHID=6` | Exit 0 |
| Clean if needed | `make clean` | Exit 0 |
| Patch hygiene | `git diff --check` | Exit 0 |
| Shared-memory permission | `grep -n 'IPC_CREAT' meshcore/KVM/Linux/linux_kvm.c` | Capture uses 0600, not 0777 |

Windows/macOS compilation requires the corresponding platform build environment. Missing platform builders are reported as unverified, not replaced by Linux compile claims.

## Scope

**In scope**:
- `meshcore/KVM/Linux/linux_kvm.c`
- `meshcore/KVM/Linux/linux_tile.c`
- `meshcore/KVM/MacOS/mac_kvm.c`
- `meshcore/KVM/Windows/kvm.c`
- `meshcore/KVM/Windows/tile.cpp`
- `meshcore/KVM/kvm_input_bounds.h` (create, platform-independent frame validation)
- `meshcore/KVM/kvm_crc.h` (create, platform-independent row hash)
- `test/native/test_kvm_safety.c` (create)
- `test/native/test_parsers.c`, `makefile` (native test registration only)
- `plans/008-kvm-input-and-capture-safety.md` (implementation/evidence notes)
- `plans/README.md` (status if present)

**Out of scope**: changes to DRM allocations or DRM transport, new capture backend, monitor numbering redesign, touch protocol redesign, JPEG/PNG encoding, external libraries, JavaScript, and full platform emulation in tests.

## Git workflow

- Branch: `advisor/008-kvm-input-and-capture-safety`.
- Preserve user changes. Commit per logical site or closely related input fixes, using `kvm: bound input and repair capture ownership (#008)` or the assigned issue number.
- Do not push or open a PR unless instructed.

## Steps

### Step 1: Isolate frame validation and reject short Linux payloads

Add a guarded pure-C `meshcore/KVM/kvm_input_bounds.h`, including standard headers and `meshcore/meshdefines.h`. Expose static helpers for decoding a four-byte header from a synthetic byte buffer and validating command payload minimums. Decode 16-bit fields by unsigned-byte shifts, not unaligned pointer casts. Keep transport return values nonnegative: incomplete header or incomplete declared frame consumes zero; a malformed declared size below four consumes the four available header bytes without dispatch; a complete frame with a too-short command payload consumes its declared size without side effects. Unknown complete commands remain ignored/consumed as today. This preserves existing consumer loops, including the unchanged DRM caller.

For the affected commands require at least six total bytes for frame rate and display selection, at least five for a touch version discriminator, and at least fourteen for touch version 1. Preserve existing exact-size checks for key, Unicode key, mouse and pause. Do not restrict currently accepted compression extensions. The header helper must never read payload bytes unless the full declared frame is available.

Use these helpers at the start of Linux `kvm_server_inputdata`, before `CheckDesktopSwitch` or switch side effects. Keep valid command behavior unchanged. Move the refresh size check before `kvm_send_resolution` so an invalid refresh does not send a reply.

Create `test/native/test_kvm_safety.c`, export `test_kvm_safety()`, include `t.h`, register it in `test_parsers.c`, and add it to `TEST_SOURCES`. `t.h` from plan 001 supplies `TEST`, `CHECK`, `CHECK_INT`, and `CHECK_BYTES`. Test lengths 0..3, declared lengths 0..3, incomplete six-byte frame, valid six-byte frame, header-only rate/display, unknown complete commands, and coalesced valid frames. Test touch discriminator/version-1 bounds too, even before wiring Windows.

**Verify**: `make test && make linux ARCHID=6` → exit 0, no sanitizer findings. Tests call the production helper, not a copied switch. Full X11 dispatch remains build-only without a live display.

### Step 2: Validate Linux display selection before changing state

At `MNG_KVM_SET_DISPLAY`, after payload validation, reject legacy `newval >= x11_exports->XScreenCount(eventdisplay)` before changing `CURRENT_DISPLAY_ID`, `SCREEN_SEL_TARGET`, or `change_display`. In physical-monitor mode accept only 65535 or 1..`g_monitor_count`; reject other values without changing selection. Preserve the existing unchanged-selection fast path and all-monitors mapping.

Add a pure range predicate to the input helper if needed to test the same production decision without X11. Test legacy zero, last valid ID, count, 65535; physical IDs 0, 1, N, N+1, 65535; and zero available displays.

**Verify**: `make test && make linux ARCHID=6` → pass. On a live session, invalid selections leave the displayed monitor unchanged; without that session report unverified.

### Step 3: Repair the Linux X11 accumulation loop

Parse with `len - ptr`, not `cbBytesRead - ptr`. After consuming complete frames, `memmove` any remainder to byte zero, subtract `ptr` from `len`, then reset `ptr` to zero. Before another read, require `len < sizeof(pchRequest2)`; a completely full, still-incomplete frame must terminate this slave input session through its existing `g_shutdown`/break path, not issue a zero-byte read or spin. Use `sizeof(pchRequest2) - len` for remaining capacity. Preserve EOF/error handling.

To exercise this logic without X11, put the small byte-buffer consume/compact calculation in the same pure helper header and call it from production and tests. Tests feed a six-byte command as 1+3+2 bytes, two commands plus a trailing partial header, and enough iterations to exceed 30000 total historical bytes while retaining only a few pending bytes. Assert each command is consumed once and leftovers match exactly. Reject a pending buffer whose declared frame cannot fit before writing beyond capacity.

**Verify**: `make test && make linux ARCHID=6` → all fragmentation/compaction tests pass without out-of-bounds access.

### Step 4: Restrict Linux capture shared-memory permissions

Change only the capture `shmget` permission from `IPC_CREAT | 0777` to `IPC_CREAT | 0600`. Preserve the existing IPC lifetime and XShm behavior. Do not broaden permissions to work around a different-user X server; report such a compatibility failure for review.

**Verify**: `grep -n 'IPC_CREAT' meshcore/KVM/Linux/linux_kvm.c` → capture uses 0600. `make linux ARCHID=6` → exit 0. A live same-session capture remains functional; otherwise report runtime unverified.

### Step 5: Repair macOS byte-array accumulation

Replace `char* pchRequest2[30000]` with `char pchRequest2[30000]`. Parse total pending length and compact exactly as in step 3, using the shared pure compaction helper. Preserve the distinct EOF/error actions for standalone versus IPC mode (`g_shutdown` versus `g_resetipc`). Reuse the header framing helper before dispatch so declared sizes below four cannot stall or move backwards. Do not change Mac key injection behavior.

**Verify**: `make test` → shared byte-buffer tests pass. `grep -n 'char.*pchRequest2\[30000\]' meshcore/KVM/MacOS/mac_kvm.c` → one byte array, no pointer array. macOS build/runtime remain unverified on Linux; record actual native results only if available.

### Step 6: Guard Windows frame-rate and touch payload reads

Use the same header/payload validation before `CheckDesktopSwitch` and Windows switch effects. Require six bytes before frame-rate reads, five before inspecting touch version, and fourteen before version-1 flags/coordinates. Preserve version-2 delegation and its payload-length contract; do not add unsupported touch layouts. Consume rejected complete frames without invoking TouchAction or modifying frame rate. Preserve public parser return semantics for both the pipe reader and direct relay caller at `kvm.c:750`.

**Verify**: `make test` → synthetic frame-rate and touch tests pass for every truncated prefix and valid minimum. Windows compile/runtime remain unverified on Linux; do not claim helper tests execute Windows APIs.

### Step 7: Compact Windows input after partial consumption

Keep the existing correct `len - ptr` parser call. After each parse pass, use the same remainder compaction as Linux/macOS. Derive read capacity from `sizeof(pchRequest2)` and stop through the existing shutdown path if no room remains for an incomplete frame. Do not alter pipe ownership or add another input thread.

**Verify**: `make test` → fragmentation/compaction tests pass. `git diff --check` → exit 0. Windows build and real pipe behavior remain unverified until tested on Windows.

### Step 8: Hash only available CRC tail bytes

Extract the row hashing operation into a small static helper in `meshcore/KVM/kvm_crc.h` so tests can execute the production operation without linking X11/JPEG. Keep full four-byte chunks, using `memcpy` into a `uint32_t` (unaligned-safe and compatible with the existing native-endian read). Use an unsigned 32-bit accumulator for intentional wraparound; signed shifts/overflow must not trigger UBSan. For a remainder of one to three bytes, initialize a uint32_t to zero and copy only those remaining bytes. Do not hash an extra word when no remainder exists. Replace the `Read32(be - 3)` branch in `util_crc` with this helper. Preserve row ordering and mixing, but accept that corrected local CRCs change once; these are dirty-tile fingerprints, not a wire checksum contract.

Use the existing `desktopsize` argument to check each row span before pointer arithmetic/read; avoid signed multiplication overflow when deriving row offsets. Invalid coordinates/spans must not read memory. Do not add a spare allocation byte in DRM as a workaround.

Add tests allocating exactly 0, 1, 2, 3, 4, 5, and 96 bytes for row hashing. Assert identical data yields identical hashes and a changed final byte affects the result. Include the final padded tile row ending exactly at allocation size. Compare against a tiny unsigned-byte reference for the tail, not the former out-of-bounds behavior.

**Verify**: `make test && make linux ARCHID=6` → pass with no ASan/UBSan findings. `grep -n 'ILibUnaligned_Read32(be - 3)' meshcore/KVM/Linux/linux_tile.c` → no matches, exit 1.

### Step 9: Restore selected Windows bitmaps before deletion

In `tile.cpp`, retain the original bitmap returned by the initial successful `SelectObject(hCaptureDC, hCapturedBitmap)` in a dedicated file-local handle. Check selection failure before considering the new bitmap owned by the DC. Before replacing `hCapturedBitmap`, select the original bitmap back into `hCaptureDC`, confirm success, then delete the old capture bitmap and clear its handle. Create/select the replacement; if selection fails, delete only the unselected new bitmap and leave the original selected.

In `teardown_gdiplus`, restore the original before deleting the captured bitmap and destroying the DC; clear all owned handles so error paths cannot double-delete. Do not delete the borrowed original bitmap. Preserve the existing failure return codes and avoid leaving an allocated, unselected bitmap on any initialization/replacement failure. Keep the retained original across capture cycles, not overwritten by the previous captured bitmap.

**Verify**: `git diff --check` → exit 0. On Windows, build the affected native target and run repeated capture/resize/start-stop cycles while observing GDI handle count: it must remain bounded and capture must continue. No Windows environment means report build and handle behavior as unverified.

### Step 10: Record platform-specific evidence

Record native tests, Linux build, and each live/platform result in this plan; update index status if present. Keep helper coverage separate from unexecuted X11, DRM, macOS, and Windows behavior. Missing index is reported, not a reason to create unrelated docs.

**Verify**: `git diff --check && git diff --name-only` → clean patch, only in-scope changes aside from preserved pre-existing user work.

## Test plan

- Run `make test` with plan 001's ASan/UBSan harness. New test file exercises real extracted framing, payload bounds, display ranges, byte compaction, and CRC row-tail code.
- Never link full `linux_kvm.c`, `agentcore.c`, macOS frameworks, or Windows APIs into that pure-C harness. The isolated helpers are the test seam; no fake X server or duplicate parser implementation.
- Run `make linux ARCHID=6`. This is compilation coverage, not a live X11/DRM test.
- If a disposable live agent/server and desktop exist, exercise fragmented/coalesced KVM commands, invalid display selections, normal key/mouse input, monitor switches, screen edge changes, and repeated capture sessions. No standalone `-kvm1` loopback command was established.
- On Windows, test short touch messages and repeated capture resizing with GDI handle observation. On macOS, test fragmented IPC commands and session restart. Report unavailable native builds and runtime cases as unverified.

## Done criteria

- [ ] Native safety tests pass under ASan/UBSan and call production helpers.
- [ ] Linux build exits 0; unavailable macOS/Windows builds are explicitly unverified.
- [ ] No affected payload read occurs before its length check; parser returns remain nonnegative and bounded by available input.
- [ ] Linux/macOS use accumulated pending length; all three platform readers compact leftovers and bound append capacity.
- [ ] macOS input uses a byte array, not a pointer array.
- [ ] Legacy and physical Linux display IDs are validated before state mutation.
- [ ] Capture shared memory uses 0600.
- [ ] CRC never reads `be` or any byte outside the reported desktop allocation.
- [ ] Windows capture restores the original selected bitmap before deleting owned capture bitmaps.
- [ ] `git diff --check` passes; implementation stays in scope.
- [ ] Outcome/index notes distinguish helper, build, and runtime evidence.

## STOP conditions

Stop if plan 001's `make test` is absent. Stop if a backend depends on negative parser return values, if a real client requires frames larger than the fixed 30000-byte input capacity, or if corrected CRCs are discovered to be externally persisted/compared rather than local dirty-tile state. Stop before changing DRM transport or broadening XShm permissions to mask a cross-user compatibility issue. Stop if bitmap ownership differs from the observed single capture DC and owned bitmap, or if a fix requires out-of-scope touch/event implementation changes. Stop after two failed checks following a reasonable correction. Missing documentation, no live agent/server/desktop, and Windows/macOS builds unavailable on Linux are not STOP conditions: report as unverified.

## Maintenance notes

Keep validation ahead of side effects, not just ahead of payload reads. Preserve the return-value contract because the shared Linux dispatcher also serves DRM and the Windows dispatcher has a direct relay caller. Keep opaque OS capture resources out of native tests; test only extracted pure operations there. Review original-versus-owned GDI handle ownership carefully. `.github/PULL_REQUEST_TEMPLATE.md:23-26` requires platform evidence and re-embedding `modules/` changes into `microscript/ILibDuktape_Polyfills.c`; no JavaScript or embedding change is needed here.
