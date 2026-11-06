# Plan 012: Validate Duktape buffer spans and invalidate stale native references

> **Executor instructions**: Follow the steps in order and run each verification command. Stop and report on STOP conditions; do not improvise. Update this plan's row in `plans/README.md` unless the dispatching reviewer owns the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microscript/ILibDuktape_Polyfills.c microscript/ILibDuktape_fs.c microscript/ILibDuktape_Dgram.c microscript/ILibDuktape_net.c microscript/ILibDuktape_ReadableStream.c microscript/ILibDuktape_Helpers.c test/duktape-binding-spans.js plans/README.md`
> Compare changed source with excerpts before editing. Unexplained mismatches are STOP conditions. Preserve generated module embedding changes from plans 009/010 and the separate logging fix from 011.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: LOW
- **Depends on**: none
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

JavaScript callers can supply negative offsets or oversized spans to native bindings. Several bindings currently turn those values into out-of-bounds native accesses. Timer metadata and stream-list links also retain invalid references; fixing them avoids lifetime errors without redesigning the runtime.

## Current state

All C files are compiled as GNU C99 with tabs and Allman braces (`makefile:240`). They depend on the embedded Duktape runtime, not Node. Preserve `ILibDuktape_Error` handling as shown in the byte-order helpers. This plan is **build-only at the automated native-test level**: do not add these translation units to plan 001's microstack-only harness. A small Duktape functional regression script is permitted and its execution must be reported separately from compilation.

### Buffer and byte-order sites

```c
// microscript/ILibDuktape_Polyfills.c:129-139
start = (int)(duk_get_top(ctx) == 0 ? 0 : duk_require_int(ctx, 0));
length = (int)(duk_get_top(ctx) == 2 ? duk_require_int(ctx, 1) : -1);

duk_push_this(ctx);
buffer = (char*)Duktape_GetBuffer(ctx, -1, &bufferLen);
if ((duk_size_t)length > bufferLen || length < 0)
{
	length = (int)(bufferLen - start);
}

util_random(length, buffer + start);
// microscript/ILibDuktape_Polyfills.c:1072-1075
int offset = duk_require_int(ctx, 1);

if ((int)bufferLen < (4 + offset)) { return(ILibDuktape_Error(ctx, "buffer too small")); }
duk_push_int(ctx, ntohl(ILibUnaligned_Read32(buffer + offset)));
```

The same addition-based check occurs in `ntohs`, `htonl`, and `htons` at `:1084,1095,1106`.

### Timer lifetime sites

```c
// microscript/ILibDuktape_Polyfills.c:1181-1182
char *metadata = ILibLifeTime_GetCurrentTriggeredMetadata(ILibGetBaseTimer(duk_ctx_chain(ctx)));
ILibLifeTime_AddEx3(ILibGetBaseTimer(Duktape_GetChain(ctx)), ptrs, ptrs->timeout, ILibDuktape_Polyfills_timer_elapsed, NULL, metadata);
// microscript/ILibDuktape_Polyfills.c:1209-1214
ILibLifeTime_Token token = (ILibLifeTime_Token)Duktape_GetPointerProperty(ctx, -1, "\xFF_token");
if (token != NULL)
{
	duk_size_t metadataLen;
	char *metadata = (char*)duk_require_lstring(ctx, 0, &metadataLen);
	ILibLifeTime_SetMetadata(token, metadata, metadataLen);
// microscript/ILibDuktape_Polyfills.c:1277-1281
 duk_push_pointer(
	ctx,
	ILibLifeTime_AddEx3(ILibGetBaseTimer(chain), ptrs, ptrs->timeout, ILibDuktape_Polyfills_timer_elapsed, NULL, metadata));
duk_put_prop_string(ctx, -2, "\xFF_token");
ILibDuktape_CreateEventWithSetterEx(ctx, "metadata", ILibDuktape_Polyfills_Timer_Metadata);
// microstack/ILibParsers.c:7916 (read-only lifecycle evidence)
size_t oldLen = data->metadata != NULL ? (ILibMemory_Size(data->metadata)-1) : 0;
// microstack/ILibParsers.c:8004-8005
ILibMemory_Free(EVT->metadata);
ILibMemory_Free(EVT);
```

One-shot timers remove callback/argument/ptrs properties at `ILibDuktape_Polyfills.c:1186-1193` but retain the token. Intervals discard the replacement token. Clear removes the native timer at `:1317` without removing that token.

### Filesystem, datagram, network, and list sites

```c
// microscript/ILibDuktape_fs.c:449,453
if (length > (int)bufferSize) { return(ILibDuktape_Error(ctx, "fs.readSync(): Buffer of size: %llu bytes, but attempting to read %d bytes", (uint64_t)bufferSize, length)); }
bytesRead = (int)fread(buffer + offset, 1, length, f);
// microscript/ILibDuktape_fs.c:471-476
 duk_size_t offset = (duk_size_t)Duktape_GetIntPropertyValue(ctx, -1, "offset", 0);
duk_size_t length = (duk_size_t)Duktape_GetIntPropertyValue(ctx, -1, "length", (int)bufferLen);
#ifdef WIN32
int bytesRead = _read(fd, buffer + offset, (unsigned int)length);
#else
int bytesRead = read(fd, buffer + offset, length);
// microscript/ILibDuktape_fs.c:633-634,684
if (duk_is_number(ctx, 2)) { offset = (int)duk_require_int(ctx, 2); cbx++; }
if (duk_is_number(ctx, 3)) { length = (int)duk_require_int(ctx, 3); cbx++; }
int bytesWritten = write(fd, buffer + offset, length);
// microscript/ILibDuktape_Dgram.c:327-329,359
 offset = duk_require_int(ctx, 1);
bufferLen = (duk_size_t)duk_require_int(ctx, 2);
port = (unsigned short)duk_require_int(ctx, 3);
switch (ILibAsyncUDPSocket_SendTo(ptrs->mSocket, (struct sockaddr*)&local, buffer + offset, (int)bufferLen, ILibAsyncSocket_MemoryOwnership_USER))
// microscript/ILibDuktape_Dgram.c:468
char *typ = duk_is_string(ctx, 0) ? (char*)duk_require_string : Duktape_GetStringPropertyValue(ctx, 0, "type", "udp4");
// microscript/ILibDuktape_net.c:958
ILibDuktape_DuplexStream_WriteData(session->stream, buffer + *p_beginPointer, endPointer);
// microscript/ILibDuktape_ReadableStream.c:797-804
if (w->previous != NULL)
{
	w->previous->next = w->next;
}
else
{
	data->nextWriteable = w->next;
}
// microscript/ILibDuktape_Helpers.c:1108,1163
while (args != NULL && args[i] != NULL && i < argsLen)
while (args[i] != NULL && i < argsLen)
```

The Dgram type defect is a function-pointer cast instead of `duk_require_string(ctx, 0)`, not an input-string validation issue.

The audit searched `modules/agent-selftest.js` for direct `require('fs')` and `require('dgram')` calls and found none. Do not claim existing self-tests cover these span cases. The documented fallback is `readme.md:125-151`: stand-alone self-test needs an agent that has connected once and retained meshcore in its DB; place `agent-selftest.js` beside that disposable agent and run `./MeshAgent --selfTest=1` from a GUI-capable console. `readme.md:198-199` lists upload/download coverage, which is indirect filesystem smoke, not boundary testing.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux build gate | `make linux ARCHID=6` | exit 0 |
| Clean rebuild if needed | `make clean && make linux ARCHID=6` | exit 0 |
| Regression script syntax only | `node -c test/duktape-binding-spans.js` | exit 0; does not execute Duktape APIs |
| Existing console-mode smoke | `./MeshAgent --selfTest=1` | completes on a configured disposable installation |
| Caller inventory | `rg -n '<symbol>' microscript microstack modules` | inspect callers before changing each function |

Build commands come from `makefile:762,857-858`; self-test command from `readme.md:151`. Do not substitute `node test/duktape-binding-spans.js`: Node has different buffer, timer, and filesystem behavior.

## Scope

**In scope**:
- `microscript/ILibDuktape_Polyfills.c` (native bindings only; preserve embedded JS payloads).
- `microscript/ILibDuktape_fs.c`, `microscript/ILibDuktape_Dgram.c`, `microscript/ILibDuktape_net.c`.
- `microscript/ILibDuktape_ReadableStream.c`, `microscript/ILibDuktape_Helpers.c` (argument loops only).
- `test/duktape-binding-spans.js` (new ES5 functional regression script).
- `plans/README.md` (status if delegated).

**Out of scope**: microstack timer allocator redesign; plan 011's formatted logging; generic marshal APIs; Node compatibility rewrite; shared native-test harness; generated module payloads; production-agent configuration or service restarts.

## Git workflow

Use `advisor/012-duktape-binding-span-checks`. Commit logical units, for example `duktape: validate binding buffer spans (#012)`. Preserve unrelated changes. Do not push or open a PR unless instructed.

## Steps

### Step 1: Establish one subtraction-based span rule for buffer operations

Use this logical rule at each boundary, without a new cross-file abstraction:

```c
offset >= 0 && length >= 0 && offset <= size && length <= size - offset
```

In actual code, check signed values first, then compare `(duk_size_t)offset` and `(duk_size_t)length` to buffer size; never cast the whole size down to int and never compute offset + length first. Require representability before passing a length to an int-taking native API. Preserve each API's documented omitted-argument defaults, but distinguish omission from an explicitly negative argument.

For randomFill, validate start before deriving the default `bufferLen - start`; only omitted length selects the remaining span. Explicit invalid lengths throw `ILibDuktape_Error`. Permit offset == size with length zero and never call the native filler with an invalid pointer. For ntohl/htonl use fixed length four; for ntohs/htons use two. No signed addition in the checks.

Start the ES5 regression script with a local assertion function and an `expectThrow` helper. Test invalid negative offsets/lengths, offset beyond size, length beyond remaining, huge int values, zero-length-at-end, and exact-fit spans. Test randomFill leaves bytes outside the requested range unchanged; do not assert generated random bytes differ, which would be probabilistic. Test byte-order round trips at offsets zero and a nonzero valid offset.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0.

### Step 2: Validate filesystem spans before I/O or registration

Apply the same rule to readSync, asynchronous read registration/readset handling, and write. Keep offset and length signed until validation; do not turn negative option values into `duk_size_t` first. Validate before seeking, retaining user buffers, changing pending callback state, or invoking platform I/O. Revalidate at the readset sink if mutable options can change between registration and execution. Preserve positional overloads and existing callback signatures. On failure before scheduling, use the existing binding error convention; if a failure occurs in an already scheduled callback path, deliver one error through its callback and remove pending state rather than throwing out of the event loop.

Extend the script with temporary-file tests for exact-fit and zero-length spans, negative offset/length, offset == size with positive length, and nonzero-offset crossing spans. Assert rejected writes leave the file unchanged and rejected reads leave guard bytes unchanged. Close and remove temporary files on completion and failure. Use the live Duktape overloads, not Node-only signatures.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0. Windows branches compile only on a Windows builder; report unavailable coverage as unverified.

### Step 3: Preserve datagram capacity and call the string accessor

Keep the original `bufferLen` as immutable capacity and store requested send length separately as a signed value. Validate offset/length using the same rule before destination resolution or send, then pass only validated send length to `ILibAsyncUDPSocket_SendTo`. Preserve both overloads and callbacks. Replace `(char*)duk_require_string` with `(char*)duk_require_string(ctx, 0)`; keep existing supported udp4/udp6 option behavior.

Extend the script with both `createSocket('udp4')` and `{ type: 'udp4' }`, then local-loopback send/receive of a nonzero-offset slice. Assert exact payload bytes and length. Invalid spans must reject before any packet is sent. Close sockets and bound the check with a timer so failures cannot leave the script hanging. IPv6 unavailable is reported separately, not confused with a span failure.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0.

### Step 4: Keep timer tokens live only while their native event is live

When a one-shot fires, delete or null `\xFF_token` on the timer object before releasing retained references and before invoking user code. When an interval reschedules, store the returned replacement token on that timer object before invoking the callback. Clear/finalizer paths must invalidate the property before removal can free the event. Preserve callback, stash, and interval scheduling behavior. The metadata setter must no-op for absent/null tokens rather than dereference a freed event. Do not attempt to validate a freed pointer by reading its canary.

Extend the script: retain a timeout handle after it fires, then set its metadata; clear an active timeout then set metadata; set metadata during and after successive interval callbacks; clear the interval from its callback and set metadata again. Assert callbacks run the expected count and the process remains alive. Test callback-time metadata against the new interval token, not the already-triggered token. Inspect early exits such as stack-allocation failure so a retained object cannot keep an already-freed token.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0. Runtime checks require Duktape; compilation alone does not prove the UAF is fixed.

### Step 5: Pass remaining receive bytes, not the absolute end index

In `ILibDuktape_net_server_OnReceive`, pass `endPointer - *p_beginPointer` to `ILibDuktape_DuplexStream_WriteData`, retaining the existing start pointer. Verify callers guarantee `0 <= begin <= end`; reject impossible spans without pointer arithmetic if they do not. Preserve unshift handling and the final beginPointer update. Add a Duktape loopback stream case that exercises partial consumption/unshift, records received payload, and checks no duplicated trailing bytes. If the public runtime cannot deterministically produce a nonzero begin pointer, label this exact internal-path runtime check unverified; do not fabricate coverage.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0.

### Step 6: Repair both directions when unlinking a writable stream

After reconnecting the predecessor or replacing the head, add `if (w->next != NULL) { w->next->previous = w->previous; }` before the removed node is freed. Preserve event emission and array/reference cleanup. Extend the script with three writable destinations: remove the middle then its successor, remove the head then the new head, and remove the tail. Assert remaining destinations receive data exactly once and unpiped destinations receive none. Do not refactor unrelated stream flow control.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0.

### Step 7: Check argument-array bounds before reading an element

Use `args != NULL && i < argsLen && args[i] != NULL` in both helper loops. Preserve argument order, null-terminator semantics, and existing error paths. Inspect callers for zero argsLen and NULL arrays. These internal C helpers remain build-only unless an existing runtime path naturally exercises them; do not add a public test API or a Duktape-linked native harness.

**Verify**: `make linux ARCHID=6 && node -c test/duktape-binding-spans.js` → exit 0.

### Step 8: Exercise the disposable runtime and record coverage honestly

On a test agent that has previously connected to a server, copy `modules/agent-selftest.js` beside the agent and run the documented `./MeshAgent --selfTest=1` from a GUI-capable console. Use that installation's supported script/console execution entry point to execute `test/duktape-binding-spans.js` in Duktape; establish the entry point from the live agent help rather than inventing a Node-compatible CLI switch. The script must print one final PASS only after all asynchronous assertions and cleanup complete; failures must produce a nonzero exit or an explicit FAIL result.

If no runtime/server is available, retain the script and report its execution as unverified. Do not mark it passed because `node -c` passed. Do not restart production services or use real user data for fixtures.

**Verify**: `make linux ARCHID=6` → exit 0. `./MeshAgent --selfTest=1` on the configured disposable installation → completes. Record the actual regression-script invocation, PASS/FAIL output, and any unverified internal paths separately.

## Test plan

No dependency on plan 001 and no `make test` requirement. C bindings are build-only under the Linux compiler gate. The new ES5 script supplies functional regression cases for real Duktape execution: buffer guards, byte-order boundaries, filesystem spans, datagram types/slices, timer metadata after fire/clear, and stream unlinking. Use assertion failures, deterministic loopback/file fixtures, finite timeouts, and cleanup. Existing self-test upload/download tests are supplementary smoke, not substitutes. Windows/macOS and unavailable runtime checks must be reported as unverified.

## Done criteria

- [ ] `make linux ARCHID=6` exits 0.
- [ ] `node -c test/duktape-binding-spans.js` exits 0; no claim that Node executed Duktape behavior.
- [ ] Every buffer access uses a nonnegative, subtraction-based span check before pointer arithmetic and I/O.
- [ ] Datagram capacity is not overwritten by requested length; string accessor is actually called.
- [ ] Timer tokens are cleared on one-shot completion/removal and replaced on interval reschedule.
- [ ] Net receive passes remaining length, unpipe updates the successor, and argument loops test bounds first.
- [ ] Regression script runtime result and self-test result are recorded, or explicitly unverified.
- [ ] No Duktape translation unit was added to the native harness.
- [ ] Only scoped files changed; index updated if delegated.

## STOP conditions

Stop if live API defaults differ from the excerpted overloads and cannot be preserved; if interval scheduling returns no replacement token despite the quoted API; if a fix requires changing microstack timer ownership or adding a public native-test interface; if errors cannot be delivered without changing filesystem callback contracts; if unrelated generated embedding would be overwritten; or if a verification command fails twice after a reasonable fix. Missing documentation, Windows/macOS build tools unavailable on Linux, or no live agent/server are **report as unverified**, not STOP conditions.

## Maintenance notes

Keep size values unsigned only after signed argument validation. Repeat the simple local span idiom instead of creating a framework. Timer metadata always refers to the currently scheduled native event, never its predecessor. This plan edits native C in Polyfills, not embedded JS, so no re-embedding is required unless JS modules also change in another plan; preserve those generated regions. Coordinate separate plan-011 logging changes in Helpers without absorbing their scope. Build-only verification does not establish runtime memory-safety coverage.
