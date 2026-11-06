# Plan 004: Bound WebSocket frame arithmetic and fragment growth

> **Executor instructions**: Follow each step and run its verification command before continuing. Stop and report on the listed STOP conditions; do not improvise. Update this plan's row in `plans/README.md` unless the dispatching reviewer owns the index. A missing index is skipped and noted.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microscript/ILibDuktape_HttpStream.c microstack/ILibWebClient.c microstack/ILibWebServer.c makefile test/native/test_websocket.c test/native/test_parsers.c plans/004-websocket-fragment-and-length-arith.md plans/README.md`
> Compare changed parser code against Current state. Harness additions from 001 and unrelated Digest changes from 002 are expected; changed WebSocket logic requires comparison before proceeding.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: MED
- **Depends on**: `plans/001-native-test-harness-asan.md`
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

A valid large continuation frame can exceed a buffer after only one doubling. On Linux this does not safely truncate: the project's `memcpy_s` implementation terminates the process when capacity is insufficient. Near-INT_MAX declared lengths can also overflow signed header-plus-payload arithmetic before completeness checks. Bound frames and assembled buffers at 64 MiB, calculate remaining lengths without overflow, and preserve configured partial-delivery behavior.

## Current state

- `microscript/ILibDuktape_HttpStream.c` is the Duktape WebSocket stream implementation. At `:4345-4355` it accepts a 64-bit payload value up to `0x7FFFFFFFUL`, narrows it to `int plen`, and then checks at `:4360`:
  ```c
  if (bufferLen < (i + plen + ((unsigned char)(hdr & WEBSOCKET_MASK) != 0 ? 4 : 0)))
  ```
  That addition can overflow even when the payload alone fits int.
- At `microscript/ILibDuktape_HttpStream.c:4448-4457`, fragment capacity doubles only once:
  ```c
  if (state->WebSocketFragmentIndex + plen >= state->WebSocketFragmentBufferSize)
  {
      // Need to grow the buffer
      if (state->WebSocketFragmentBufferSize == 0) { state->WebSocketFragmentBufferSize = 4096; }
      state->WebSocketFragmentBufferSize = state->WebSocketFragmentBufferSize * 2;
      if ((state->WebSocketFragmentBuffer = (char*)realloc(state->WebSocketFragmentBuffer, state->WebSocketFragmentBufferSize)) == NULL) { ILIBCRITICALEXIT(254); } // MS Static Analyser erroneously reports that this leaks the original memory block
  }
  ```
  `memcpy_s` follows at line 4456 regardless of whether one doubling was enough.
- Native client parsing begins at `microstack/ILibWebClient.c:1321`: `ILibWebClient_ProcessWebSocketData(char* buffer, int offset, int length, ILibWebClientDataObject *wcdo, int *PAUSE)`. It sets `i = offset + 2` at line 1324. Lines 1364-1395 contain the same int-length acceptance and additive completeness check at line 1382. Mask access at line 1387 uses `buffer + i`; retain absolute offset consistency.
- Important distinction: client fragment growth was already improved. At `microstack/ILibWebClient.c:1422-1428`:
  ```c
  while ((int64_t)newSize < (int64_t)state->WebSocketFragmentIndex + (int64_t)plen && newSize < state->WebSocketFragmentMaxBufferSize)
  {
      newSize = (newSize > state->WebSocketFragmentMaxBufferSize / 2) ? state->WebSocketFragmentMaxBufferSize : (newSize * 2);
  }
  ```
  Lines 1436-1457 flush buffered bytes and deliver an oversized fragment directly when the configured reassembly maximum is reached. Reuse this behavior for the server; do not misreport the client as still using a single doubling. A zero starting capacity still needs a nonzero growth seed.
- `microstack/ILibWebServer.c:594-623` mirrors the native client int arithmetic; line 610 checks `length < (i + plen + ... )`. At `:652-674`, it doubles capacity once at line 667, caps to the configured maximum, then unconditionally copies `plen`. If it was already at the configured maximum, it flushes old data but still copies an individually oversized frame into that buffer.
- Linux `memcpy_s` is mapped at `microstack/ILibParsers.h:288-293`:
  ```c
  #define memcpy_s(dest, destSize, source, sourceLen) ILibMemory_Copy_s(dest, destSize, (void*)source, sourceLen)
  ```
  `microstack/ILibParsers.c:9565-9574` copies only if `destinationSize >= sourceLength`; otherwise it calls `ILIBCRITICALEXIT(254)`. Do not change this safety helper to hide caller defects.
- Match tabs, Allman braces, existing WebSocket callback/partial-status conventions, and `ILIBCRITICALEXIT` for OOM. The client growth and delivery block above is the local structural pattern.
- Prerequisite 001 provides native `make test`, `TEST_SOURCES`, `-DILIB_NATIVE_TESTS`, ASan/UBSan, `test/native/t.h`, and the only `main` in `test/native/test_parsers.c`. HttpStream requires Duktape and is not part of that executable.

The four repair groups are frame arithmetic across all three parsers, HttpStream growth, server growth/partial delivery, and client growth/cap consistency. There are three production files, not four independent WebSocket implementations.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Harness prerequisite | `make -n test` | Native test recipe exists; otherwise STOP |
| Sanitizer gate | `make test` | Exit 0; client/server fixtures pass without sanitizer diagnostics |
| Release/HttpStream compilation | `make linux ARCHID=6` | Exit 0 on configured Linux host |
| Source shape check | `grep -nE 'while.*(cap|newSize)|67108864|64.*1024.*1024' microscript/ILibDuktape_HttpStream.c microstack/ILibWebClient.c microstack/ILibWebServer.c` | Bounded growth and 64 MiB limit visible in each relevant path |
| Scope | `git diff --check && git status --short` | No whitespace errors or unrelated changes |

## Scope

**In scope**:
- `microscript/ILibDuktape_HttpStream.c`
- `microstack/ILibWebClient.c`
- `microstack/ILibWebServer.c`
- `test/native/test_websocket.c` (create)
- `test/native/test_parsers.c` (register suite in existing main)
- `makefile` (register test source; retain native-test define)
- This plan's maintenance/completion notes and index status row, if present.

**Out of scope**: changing `memcpy_s`, WebSocket protocol redesign, compression-bomb protection, adding configuration options, public callback signature changes, Duktape linking in the native runner, JavaScript modules, and vendored code.

## Git workflow

- Branch: `advisor/004-websocket-fragment-and-length-arith`.
- Commit logical units using `<area>: <summary> (#NNN)`, for example `websocket: bound frame lengths and fragment growth (#004)`.
- Preserve unrelated changes. Do not push or open a PR unless instructed.

## Steps

### Step 1: Add native regression fixtures

Add `test/native/test_websocket.c` to `TEST_SOURCES` and call `test_websocket()` from the existing main. Use 001's `TEST`, `CHECK`, `CHECK_INT`, and `CHECK_BYTES`. Put narrow fixture wrappers behind `#ifdef ILIB_NATIVE_TESTS` in the client/server C files to construct their private state and capture real receive callbacks. Invoke the real `ILibWebClient_ProcessWebSocketData` and `ILibWebServer_ProcessWebSocketData`, not a duplicate parser. Initialize any native queue/session state required by disconnect paths; an oversize test must not segfault merely because the fixture lacks valid cleanup state.

For each parser, feed a 10 KiB non-final binary frame and a 200 KiB final continuation, with reassembly maximum at least 210 KiB. Assert one complete logical message totaling 215040 bytes with exact concatenated content. Create valid wire headers, client-facing unmasked and server-facing masked fixtures, and capture callback lengths/statuses. Repeat with nonzero input offset and verify the consumed position is correct. Fixture allocations must include only supplied bytes; do not allocate INT_MAX bytes for declared-length tests.

**Verify**: `make -n test` → test source is registered once; no Duktape-dependent source added. Run `make test` once before repairs to observe the server reassembly regression; if the process terminates, preserve that evidence rather than weakening the fixture.

### Step 2: Replace additive completeness checks in all three parsers

Use a local `size_t` limit of `64U * 1024U * 1024U` (67108864). Reject a declared payload above that limit immediately after decoding it, before casting to int, allocation, unmasking, or waiting for its contents. Use the existing parser-specific rejection path: HttpStream returns `ILibTransport_DoneState_ERROR`; client disconnects its data object; server disconnects its session. Do not return an incomplete-data result for a known excessive length.

For native parsers first require `0 <= offset <= length`. Treat `length` as the available endpoint and calculate `available = (size_t)length - (size_t)offset`; keep `i` as an absolute cursor. Before each 2/4/10-byte header read, compare that required header size with `available`. For HttpStream require nonnegative `bufferLen` and use offset zero. After extended-length decoding, check that the masking key fits the remaining bytes before reading it, then compare `plen <= availableAfterHeaderAndMask`. Use subtraction only after proving the minuend is large enough. Do not evaluate `i + plen + maskBytes` in signed int. After all checks, cursor + payload fits the actual supplied buffer and may be narrowed back to the existing API's int type.

Do not change consumed-offset semantics or read a mask relative to the wrong base. Add truncated base/extended/mask header cases with offsets, plus declared payloads INT_MAX-8, INT_MAX, INT_MAX+1, and 64 MiB+1 using only a header-sized allocation. They must reject above the limit without touching payload bytes.

**Verify**: `make test` → all header arithmetic cases pass under UBSan and oversize frames disconnect/reject without large allocations. The reassembly fixture may still fail until Steps 3-4; finish those steps before treating the overall gate as complete. `make linux ARCHID=6` → HttpStream compiles.

### Step 3: Grow HttpStream fragments to the entire required size

Before adding lengths, require `index <= limit` and `(size_t)plen <= limit - index`; otherwise return the existing error state. Set `required = index + (size_t)plen`. Use current capacity, seed zero capacity at 4096, and grow until the whole requirement fits:

```c
while (cap < required)
{
    cap = cap > limit / 2 ? limit : cap * 2;
}
```

The prior requirement check guarantees termination. Allocate only when capacity changes, and only copy after `required <= cap`. Preserve `ILIBCRITICALEXIT` for actual allocation failure, not malformed lengths. Exactly fitting capacity does not require a realloc. Store bounded capacities/indexes back into existing fields only after validation. Reset fragment index on the same FIN paths as today. Preserve the current non-fragment fast path and callback semantics.

This limits a frame and the buffered assembled message to 64 MiB. It does not claim to bound decompression output or a deliberately streamed message whose bytes are never accumulated; those are out of scope.

**Verify**: `make linux ARCHID=6` → HttpStream code compiles. Inspect `git diff -- microscript/ILibDuktape_HttpStream.c` → both subtraction guard and bounded while-growth precede the copy. Mark HttpStream runtime behavior build-only unless a real Duktape agent run is available; do not add it to the native harness.

### Step 4: Complete server growth and preserve native partial delivery

Use the same checked requirement/growth pattern for server reassembly. Cap allocation at the smaller of the application's positive reassembly maximum and 64 MiB. A configured zero maximum means the existing unbuffered partial-delivery mode, not an allocation loop. Seed zero current capacity to a positive value no greater than the effective maximum.

If a message's buffered requirement exceeds the hard 64 MiB safety limit, reject; never overflow first. If it exceeds only the smaller application-configured maximum, preserve partial-delivery semantics: flush already-buffered bytes once with the existing partial status, reset index, and deliver a frame larger than capacity directly rather than copying it. For a frame that now fits, copy it after the flush. Preserve FIN/last-partial flags and reset `WebSocketCouldNotAutoReassemble` consistently. Use the client's existing lines 1436-1469 as the model, not a new buffering abstraction.

Retain the client's existing repeated-growth/direct-delivery behavior while applying the same hard limit, subtraction guards, and positive seed. Do not regress it to a single doubling. The hard limit bounds each frame and each buffered assembly; configured streaming mode remains streaming, so a total logical streamed message may exceed 64 MiB without allocation of that total size.

Add tests for a configured maximum smaller than the 200 KiB second frame, a zero reassembly maximum, zero initial capacity with a positive maximum, exact capacity, and a buffered total just beyond the hard limit. For the latter, fixture wrappers may initialize a legitimate near-limit index/capacity and feed a small continuation; prove rejection happens before any copy, without using fake payload pointers on accepted paths. Verify the native partial-delivery case produces the same concatenated bytes exactly once and correct final status.

**Verify**: `make test` → 10 KiB + 200 KiB succeeds in both native paths, configured-small buffers stream safely, and hard-limit violations reject. No process termination through `ILibMemory_Copy_s` and no sanitizer report.

### Step 5: Compile all paths and record the compatibility limit

Run the native gate and release build. Record the 64 MiB frame/buffered-message limit and partial-delivery behavior in this plan's Maintenance notes; update the index if present. No new option or configuration schema is needed.

**Verify**: `make test && make linux ARCHID=6 && git diff --check` → exit 0. Report HttpStream as compilation-only, not native-runtime tested. Missing platform tooling must be explicitly recorded as unverified, not marked passed.

## Test plan

- New suite: `test/native/test_websocket.c`; pattern: 001's `t.h` and single main registration.
- Both real native paths: 10 KiB + 200 KiB fragments, masked/unmasked headers as appropriate, exact payload bytes and callback status sequence, nonzero offsets, small configured maximum, zero-capacity initialization, exact fit, and streaming mode.
- Header-only malformed inputs: truncated 16/64-bit extended lengths, truncated mask, length near INT_MAX, and 64 MiB+1. Rejection must not allocate a claimed enormous payload.
- Hard-limit assembly boundary: exactly allowed versus one byte over; use shared production size checks through fixture wrappers where a full allocation is unnecessary.
- `make test` must pass under ASan/UBSan. HttpStream runtime is build-only because the harness deliberately excludes Duktape; `make linux ARCHID=6` compiles it. No live server is required for the native fixtures.

## Done criteria

- [ ] Both native paths reconstruct the 215040-byte regression message with correct bytes and no sanitizer findings.
- [ ] All three parsers reject declared frames above 67108864 before payload arithmetic or allocation.
- [ ] HttpStream/server growth loops reach required capacity or reject; client retains repeated growth and safe partial delivery.
- [ ] Every copy has validated remaining capacity; smaller configured maxima do not trigger fatal `memcpy_s` calls.
- [ ] Nonzero-offset and near-INT_MAX tests pass without signed overflow.
- [ ] `make test`, available Linux build, and `git diff --check` pass; HttpStream runtime is explicitly reported unverified unless actually exercised.
- [ ] Only Scope files changed; index updated or missing index noted.

## STOP conditions

- `make test` does not exist: land prerequisite 001 first.
- Drift changes parser signatures, callback status contracts, or existing client partial-delivery behavior.
- The fix appears to require changing public callback APIs, disabling `memcpy_s` safety, or adding Duktape to native tests.
- An existing documented consumer requires frames above 64 MiB; report the compatibility conflict instead of silently raising/removing the requested cap.
- Verification fails twice after a reasonable fix attempt, or a required edit is outside Scope.
- Unavailable Windows compilation on Linux, missing documentation, or no live agent/server is not a STOP: report as unverified/skip and note.

## Maintenance notes

- 64 MiB is a hard frame and buffered-assembly limit, not a configurable tuning knob. Streaming callbacks retain their existing contract; compression expansion limits are a separate concern.
- Future length changes must preserve subtraction-before-addition checks and safe conversion to the existing int APIs.
- Keep client and server behavior aligned for smaller application reassembly maxima; never copy an individually oversized frame into a capped buffer after flushing.
- Native fixtures do not establish HttpStream runtime correctness. Record any later Duktape integration run separately.
- No JavaScript modules change here. Future `modules/*.js` changes run inside Duktape, use repo `promise`/`child_process`, and require flat-basename re-embedding into `microscript/ILibDuktape_Polyfills.c`.
