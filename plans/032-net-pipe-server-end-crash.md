# Plan 032: Make synchronous end safe in Windows named-pipe connection callbacks

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microscript/ILibDuktape_net.c test/windows/net-pipe-end.ps1 test/net-pipe-end.js plans/032-net-pipe-server-end-crash.md plans/README.md`
> If source changed, compare the Current state excerpts against live code before proceeding. An unexplained mismatch is a STOP condition. Documentation-only drift does not invalidate source excerpts.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none
- **Category**: bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

A named-pipe server crashes when its JavaScript connection callback immediately calls `socket.end()`. Closing an accepted connection must not corrupt the Duktape stack or leave native callbacks using a finalized socket. Fix the accept/end boundary without changing pipe access policy or stream API semantics.

## Current state

Repository: `/home/anderson/Desenvolvimento/oss/meshagent`. Main checkout is `0e6b4f7`. C uses tabs and Allman braces; the applicable exemplar is the accept/end implementation below. `makefile:240` selects `-std=gnu99`; `makefile:857-860` defines the Linux build target. Test JavaScript must be ES5 for Duktape, not Node.js.

The user already reproduced this on master; do not rerun master merely to confirm the report:

```javascript
require('net').createServer(function(c){ c.end(); }).listen({path:'\\\\.\\pipe\\x', writableAll:true});
```

Reported fatal excerpt: `ILibParsers.c:2804 FATAL EXCEPTION ... [duk_pop => duk_api_stack.c:6018]`. This is supplied runtime evidence, not a new run performed while writing the plan. The precise native instruction responsible is not yet proved by a stack trace. The source confirms reentrant end and counted stack cleanup; it does not prove that every callback clears the stack.

`microscript/ILibDuktape_net.c` owns Windows IPC accept, read/write, end, and finalizer paths. The accept callback is at **1270-1323**, not the initially suggested 320-430 range:

```c
// microscript/ILibDuktape_net.c:1298-1309
winIPC->clientConnected = TRUE;
ILibDuktape_EventEmitter_SetupEmit(winIPC->ctx, winIPC->mServer, "connection");
duk_push_object(winIPC->ctx);
ILibDuktape_WriteID(winIPC->ctx, "net.ipcSocket");
winIPC->metadata = "net.ipcSocket";
duk_push_heapptr(winIPC->ctx, winIPC->ipcreserved);
duk_put_prop_string(winIPC->ctx, -2, ILibDuktape_net_WindowsIPC_Buffer);
duk_push_array(winIPC->ctx); duk_put_prop_string(winIPC->ctx, -2, ILibDuktape_net_WindowsIPC_PendingArray);
winIPC->mSocket = duk_get_heapptr(winIPC->ctx, -1);
winIPC->ds = ILibDuktape_DuplexStream_InitEx(winIPC->ctx, ILibDuktape_net_server_IPC_WriteSink, ILibDuktape_net_server_IPC_EndSink, ILibDuktape_net_server_IPC_PauseSink, ILibDuktape_net_server_IPC_ResumeSink, ILibDuktape_net_server_IPC_unshiftSink, winIPC);
// microscript/ILibDuktape_net.c:1316-1321
ILibDuktape_EventEmitter_PrependOnce(winIPC->ctx, -1, "~", ILibDuktape_net_server_IPC_ConnectSink_Finalizer);
if (duk_pcall_method(winIPC->ctx, 2) != 0)
{
    ILibDuktape_Process_UncaughtExceptionEx(winIPC->ctx, "Error emitting net.ipcSocket.connection");
}
duk_pop(winIPC->ctx);
```

The socket and its backing buffer become visible before arbitrary JS executes. After that JS runs, the code dereferences `winIPC` again and unconditionally pops. Earlier in the same function, re-listen uses another counted cleanup (`:1288-1293`):

```c
duk_push_heapptr(winIPC->ctx, winIPC->mServer);
duk_prepare_method_call(winIPC->ctx, -1, "listen");
duk_remove(winIPC->ctx, -3);
duk_get_prop_string(winIPC->ctx, -1, ILibDuktape_SERVER2LISTENOPTIONS);
duk_pcall_method(winIPC->ctx, 1);
duk_pop(winIPC->ctx);
```

Immediate `end()` runs synchronously through these bridges:

```c
// microscript/ILibDuktape_WritableStream.c:261-271
if (stream->WaitForEnd == 0)
{
    // Continue with closing stream
    if (stream->EndSink != NULL) { stream->EndSink(stream, stream->WriteSink_User); }
    duk_push_heapptr(stream->ctx, stream->obj);
    duk_get_prop_string(stream->ctx, -1, "emit");
    duk_swap_top(stream->ctx, -2);
    duk_push_string(stream->ctx, "finish");
    if (duk_pcall_method(stream->ctx, 1) != 0) { ILibDuktape_Process_UncaughtException(stream->ctx); }
    duk_pop(stream->ctx);
}
// microscript/ILibDuktape_DuplexStream.c:51-54
void ILibDuktape_DuplexStream_OnEnd(struct ILibDuktape_WritableStream *stream, void *user)
{
    ILibDuktape_DuplexStream *ds = (ILibDuktape_DuplexStream*)user;
    if (ds->OnEnd != NULL) { ((ILibDuktape_DuplexStream_EndHandler)ds->OnEnd)(ds, ds->user); }
```

The Windows end sink closes handles, removes the active connection, and can reenter JS again:

```c
// microscript/ILibDuktape_net.c:1148-1152
if (!ILibMemory_CanaryOK(user)) { return; }
ILibDuktape_net_WindowsIPC *winIPC = (ILibDuktape_net_WindowsIPC*)user;
if (winIPC->mServer != NULL && winIPC->mPipeHandle == NULL) { return; } // Already Closed
winIPC->endCalled = 1;
if (winIPC->metadata != NULL) { ILibMemory_Free(winIPC->metadata); winIPC->metadata = NULL; }
// microscript/ILibDuktape_net.c:1164-1170
if (winIPC->mPipeHandle != NULL)
{
    if (winIPC->mServer != NULL) { DisconnectNamedPipe(winIPC->mPipeHandle); }
    CloseHandle(winIPC->mPipeHandle); winIPC->mPipeHandle = NULL;
}
if (winIPC->read_overlapped.hEvent != NULL) { CloseHandle(winIPC->read_overlapped.hEvent); winIPC->read_overlapped.hEvent = NULL; }
if (winIPC->write_overlapped.hEvent != NULL) { CloseHandle(winIPC->write_overlapped.hEvent); winIPC->write_overlapped.hEvent = NULL; }
// microscript/ILibDuktape_net.c:1206
duk_array_remove(winIPC->ctx, -2, ix);
// microscript/ILibDuktape_net.c:1210-1212
duk_prepare_method_call(_ctx, -3, "listen");
duk_get_prop_string(_ctx, -1, ILibDuktape_SERVER2LISTENOPTIONS);
duk_pcall_method(_ctx, 1); duk_pop(_ctx);
// microscript/ILibDuktape_net.c:1219-1220,1225
ILibDuktape_EventEmitter_SetupEmitEx(_ctx, -3, "close");
duk_pcall_method(_ctx, 1); duk_pop(_ctx);
// At function exit after the conditional branches:
duk_pop_3(_ctx);
```

`microscript/ILibDuktape_net.c:1228-1254` finalizes the backing object, closes remaining pipe/event handles, and frees its buffer/metadata. Losing the concurrency-array reference during end therefore requires careful rooting across callbacks, not merely replacing a pop and ignoring lifetime.

There is already a local stack-preserving pattern:

```c
// microscript/ILibDuktape_net.c:353,361,364
int top = duk_get_top(sender->ctx);
// The data hook can defer resume with:
ILibDuktape_Immediate(sender->ctx, (void**)&sender, 1, ILibDuktape_net_Socket_ipc_dataHookCallbackCont);
duk_set_top(sender->ctx, top);
```

Use the entry-top pattern, not `duk_set_top(ctx, 0)`. An immediate callback is an alternative only if it roots its socket and preserves documented close ordering.

Exception handling is also reentrant. `microscript/ILibDuktape_Helpers.c:737-775` implements `ILibDuktape_Process_UncaughtExceptionEx`; `:774-775` calls the process emitter with `duk_pcall_method(emitter->ctx, 2); duk_pop(emitter->ctx);`. It does not document that the original caller's entire stack is disposable. Do not change this global helper or all callers to mask the IPC bug.

## Commands you will need

These are executor commands, not verification already run by the planner. Windows VM: Win11 IoT x64, VS 2022 Build Tools 14.44, Git. SSH default shell is cmd.exe. Use scp for `.cmd`, `.ps1`, and `.js` files; run wrappers by absolute path.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux build | `make linux ARCHID=6` | Exit 0; `meshagent_x86-64` exists |
| VM access | `ssh -o BatchMode=yes agente@100.75.113.61 ver` | Windows version, exit 0 |
| Bundle | `git bundle create /tmp/ma-032.bundle 0e6b4f7..advisor/032-net-pipe-server-end-crash` | Exit 0 after implementation/test commit |
| Transfer | `scp /tmp/ma-032.bundle agente@100.75.113.61:C:/build/ma-032.bundle` | Exit 0 |
| Fetch on VM | `git -C C:\build\master fetch C:\build\ma-032.bundle +advisor/032-net-pipe-server-end-crash:advisor/032-net-pipe-server-end-crash` | Branch updated |
| Worktree on VM | `git -C C:\build\master worktree add C:\build\ma-032 advisor/032-net-pipe-server-end-crash` | Worktree created at exact branch HEAD |
| Windows build | `ssh -o BatchMode=yes agente@100.75.113.61 C:\build\ma-032-build.cmd` | Exit 0, Release x64 binary built |
| Smoke | `C:\build\ma-032\Release\MeshService64.exe -info` | Exit 0, agent info |
| Regression | `powershell -NoProfile -ExecutionPolicy Bypass -File C:\build\ma-032\test\windows\net-pipe-end.ps1 -Agent C:\build\ma-032\Release\MeshService64.exe` | Exit 0; ordered LISTENING and CLIENT_CLOSED; no fatal exception |
| Linux runtime | `./meshagent_x86-64 -exec "eval(require('fs').readFileSync('test/net-pipe-end.js').toString())"` | LISTENING, then clean exit after external client closes |

Create and upload `C:\build\ma-032-build.cmd`:

```bat
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo
if errorlevel 1 exit /b %errorlevel%
cd /d C:\build\ma-032
msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /v:q /nologo
exit /b %errorlevel%
```

Build serially; **no `/m`**. VM master is a clone at `0e6b4f7`; transfer all new commits with incremental bundles, never overlay source onto an unrelated worktree. Subsequent transfers update only this branch/worktree. Stop only processes whose executable path contains `C:\build\ma-032\`.

## Scope

**In scope** (the only files to modify):
- `microscript/ILibDuktape_net.c`: Windows IPC accept/end stack and lifetime handling.
- `test/net-pipe-end.js` (create): portable Duktape regression fixture.
- `test/windows/net-pipe-end.ps1` (create): native Windows client and process/timeout assertions.
- This plan and `plans/README.md`: verification results and status.

**Out of scope**:
- Duktape engine, generic exception helper, WritableStream/DuplexStream public semantics, global stack cleanup rewrites.
- Pipe DACL, SQOS, authentication, maxConnections policy, TCP/TLS behavior.
- Plan 019 changes; this plan has no dependency on 019. Its named-pipe test approach is useful, but do not import its obsolete parallel-build commands.
- New dependencies, a Node.js replacement runtime, or adding Duktape to the native microstack harness.

## Git workflow

Create `advisor/032-net-pipe-server-end-crash` from `0e6b4f7` in a disposable worktree. Commit tests and fix as one or two logical units. Message example: `net: preserve IPC stack when connection handler ends socket (#032)`. Do not push or open a PR without instruction. Never reset the user's main checkout. Record the exact implementation HEAD beside runtime results.

## Steps

### Step 1: Add a bounded regression fixture before changing native behavior

Create `test/net-pipe-end.js`. On Windows use a unique slug-prefixed pipe name such as `\\.\pipe\ma-032-end-<pid>`; on Linux use `/tmp/ma-032.sock`. The Windows runner obtains the printed path from a `PATH=` line. The default connection callback must retain the decisive operation `function(c) { c.end(); }`; surrounding logging and a delayed shutdown are permitted. Register `listening` and `error` before calling `listen`. Print `LISTENING` only from the listening event, not before `listen()` returns.

The test must have a hard failure timeout, fail on unexpected uncaughtException, and exit 0 only after a client has connected, synchronous end has returned, and the chain has progressed to a later turn. Keep the server object rooted until then. Print `END_RETURNED` after the end call; defer test shutdown with a timer so `_exit` cannot hide a failing accept callback after JS returns. Close the server normally before exit. Clear timers and remove only this fixture's Unix socket path on completion. The native client, not a fabricated JS message, proves EOF and prints `CLIENT_CLOSED`.

The PowerShell runner must start the exact binary under test with a `.cmd` wrapper, redirect logs, wait with a deadline for `LISTENING`, connect an actual `System.IO.Pipes.NamedPipeClientStream`, and read until EOF. A disconnected pipe exception is acceptable only if it denotes the expected peer close after connection; timeouts and access failures must fail. Dispose the client in `finally`. Check agent exit code and fatal log patterns. Keep the baseline report as given; do not spend a run reconfirming the already-reported Windows master crash.

**Verify**: `git diff --check` → exit 0. `git diff --name-only` → only the new fixture files and allowed documentation before the native fix. After Step 3, the command-table regression must exit 0; this step does not require running a known-crashing baseline.

### Step 2: Repair the accept/end boundary, not just the final pop

In `ILibDuktape_net_server_IPC_ConnectSink`, save `duk_context *ctx` and the entry `duk_get_top(ctx)` before pushing any callback operands. Root the accepted socket/backing buffer over the connection callback in a stable stack slot below the call frame or an existing stash ownership slot. Do not depend exclusively on the concurrency array, because `EndSink` removes it synchronously. Root the server as needed across re-listen as well.

After arbitrary JS, do not retrieve `ctx` from potentially finalized `winIPC`. Restore the saved stack top with `duk_set_top(ctx, entryTop)` on every return path where this context remains alive. Restore the exact entry height, not zero and not a guessed count. Check existing context-alive/shutdown semantics before touching a context that an exception callback may terminate. Preserve exception reporting: an underflow fix must not turn thrown connection callbacks into silent success.

Trace the nested `ILibDuktape_net_server_IPC_EndSink` calls shown above. Snapshot and restore its own entry top around server/indexOf/listen/close dispatch; do not restore a parent frame's height while inside a JS/C invocation. Ensure repeated end is idempotent, and end before connection completion cannot leave queued wait handles using a closed handle. Keep handles null after close, remove registrations before closing events, and preserve roots until any queued completion cannot reference freed storage.

Prefer synchronous end with balanced stack and rooting. Only if the native completion lifecycle requires it, defer native close to an `ILibDuktape_Immediate` callback following the existing data-hook pattern; keep a rooted socket/buffer until that callback executes and cancel/ignore it safely during shutdown. Do not introduce an arbitrary sleep or defer JS notification merely to avoid the repro.

The precise failing pop remains an inference. If needed, add temporary `duk_get_top`/state logs around accept, EndSink, and finalizer in this file and execute the **fixed-candidate** test to identify the violated invariant. No debugger is required. Remove instrumentation before the final commit. If snapshots expose a deeper ownership violation, fix that violation within this file rather than adding `if (duk_get_top(ctx) > 0) duk_pop(ctx)` to hide it.

**Verify**: `make linux ARCHID=6` → exit 0. `git diff --check` → exit 0. Run Step 3's exact Windows regression after the patch → no fatal, callback returns, native client sees close, agent exits 0. Failed instrumentation assertions identify a gate failure; do not declare success solely because the final unconditional pop disappeared.

### Step 3: Run the Windows gate and adjacent lifecycle cases

Commit the candidate, transfer its bundle, build serially, and run `-info`. Upload/use a wrapper like:

```bat
@echo off
C:\build\ma-032\Release\MeshService64.exe -exec "eval(require('fs').readFileSync('C:/build/ma-032/test/net-pipe-end.js').toString())" > C:\build\ma-032-end.log 2>&1
exit /b %errorlevel%
```

The PowerShell runner creates/starts this wrapper, waits for the log's readiness marker, and uses:

```powershell
$client = [System.IO.Pipes.NamedPipeClientStream]::new('.', $pipeName, [System.IO.Pipes.PipeDirection]::InOut)
try {
    $client.Connect(5000)
    $pending = $client.ReadAsync((New-Object byte[] 1), 0, 1)
    if (-not $pending.Wait(5000)) { throw 'Client close timeout' }
    if ($pending.Result -ne 0) { throw 'Expected EOF' }
    Write-Output 'CLIENT_CLOSED'
} finally {
    $client.Dispose()
}
```

Here `$pipeName` is the basename after `\\.\pipe\`, not the full path. Handle the documented disconnected-pipe exception case without accepting arbitrary IO errors. The fixture's shutdown delay must allow this read to finish. The runner combines agent/client logs in event order and asserts LISTENING precedes CLIENT_CLOSED. It then checks the actual agent/wrapper exit code, not merely that a PowerShell job ended.

Add runner cases for two immediate ends, end plus `server.close()`, thrown connection callback (handled once and reported), and at least 100 sequential accepted clients with synchronous end. Use one server for the sequential case to exercise concurrency-array removal and re-listen. Exercise maxConnections 1 and 2 without changing their implementation policy. Also check a not-yet-connected socket's end path with a bounded pending connection; completion must not resume a closed pipe. Use only the same runtime/fixture and native client, not another JS net client that could hide a shared bug.

**Verify**: run the command-table Windows regression → exit 0 for all cases; default case includes LISTENING, END_RETURNED, CLIENT_CLOSED; no `FATAL EXCEPTION`, stack underflow, access violation, hang, or double close. `MeshService64.exe -info` → exit 0. Record binary SHA256 and branch HEAD.

### Step 4: Check the Linux equivalent and document platform specificity

Run the same JS fixture through `./meshagent_x86-64 -exec`, with `/tmp/ma-032.sock`. In a separate terminal after LISTENING, use `socat - UNIX-CONNECT:/tmp/ma-032.sock` or `nc -U /tmp/ma-032.sock`; require EOF and exit 0. Start the client with an open input stream if the selected tool exits immediately on stdin EOF, so the test observes server close rather than initiating it. Use an outer 10-second timeout to fail hangs, and remove only the fixture's socket after the owning process exits.

This Linux test is a real agent runtime test, **not `make test`**. Plan 001's native harness covers Linux-linkable microstack code, not Duktape. This plan has no dependency on that harness and must not add the JS repro to `TEST_SOURCES`.

If a previously built master binary is already available, an optional Linux-only baseline observation can establish platform specificity; this is not a rerun of the reported Windows failure. Record whether Linux master crashes or passes, or explicitly record "Linux master not exercised". Do not claim Windows-only behavior merely because the code is in a WIN32 branch.

**Verify**: fixed Linux runtime command plus `socat`/`nc -U` → clean close and agent exit 0; no fatal exception. If neither client tool exists, do not install dependencies automatically: report the Linux client check unrun and retain the successful build evidence.

## Test plan

New fixtures: `test/net-pipe-end.js` and `test/windows/net-pipe-end.ps1`. Use the existing net.c data-hook entry-top restoration as the implementation pattern, and real PowerShell NamedPipeClientStream as the Windows external client pattern used for plan 019's checks.

Required cases:

1. Exact default synchronous `c.end()` inside connection callback, `writableAll:true`; LISTENING then actual native-client EOF/CLIENT_CLOSED; agent exit 0.
2. Repeated end on the same socket; no double handle close or duplicate native removal.
3. End plus server close inside connection callback; bounded close event and no use-after-finalization.
4. Handler throws after end; error reporting occurs once, no stack underflow, fixture handles the expected error explicitly.
5. One hundred sequential connections, maxConnections 1 and 2; subsequent accepts still work.
6. Pending/not-yet-connected end; no queued completion resurrects a closed pipe.
7. Linux Unix-domain socket equivalent through the agent runtime and external socat/nc client.

Every test has a fixed timeout and exits nonzero on missing output, unexpected error, or a hanging child. Test cleanup only terminates processes under the ma-032 worktree and deletes ma-032-owned files. No active desktop, live server, or debugger is required. If runtime prerequisites are unavailable, report **build-verified**, explicitly identify unrun cases, and do not mark runtime criteria complete.

## Done criteria

- [ ] Serial Windows Release x64 build and `-info` exit 0.
- [ ] Exact synchronous-end regression prints LISTENING before CLIENT_CLOSED and agent exits 0.
- [ ] Repeated/end-close/throw/sequential/pending-end cases pass without fatal exceptions or hangs.
- [ ] Accept and nested end restore their own stack heights and preserve objects across JS callbacks.
- [ ] Linux build exits 0; Unix-socket runtime result and optional Linux master observation are recorded honestly.
- [ ] Temporary instrumentation is removed; no global stack-guard suppression or public stream behavior workaround remains.
- [ ] `git diff --check` exits 0; `git diff --name-only 0e6b4f7..HEAD` lists only Scope files.
- [ ] VM fixture processes/files are cleaned up without touching unrelated services or sessions.
- [ ] This plan has results and index row is updated by its owner; build-only results are not called runtime DONE.

## STOP conditions

Stop and report back if:

- Source drift changes the accept/end/finalizer ownership contract from the excerpts above.
- The fixed-candidate trace proves the fatal originates outside this file and a correct repair requires changing generic Duktape/stream lifetime semantics.
- Restoring entry top would only conceal already-destroyed values or an invalid context, and the lifetime violation cannot be repaired within Scope.
- Making immediate end safe requires changing pipe ACL/authentication or external stream event-order contracts.
- The test would need to terminate a non-ma-032 process or use an existing production pipe.
- A verification gate fails twice after a reasonable fix attempt.

Missing debugger, live MeshCentral server, or interactive desktop is never a STOP condition. Report **build-verified** if runtime checks cannot run, with exact missing prerequisite and unrun assertions. Root-cause uncertainty is not permission to stop before examining the available stack/lifetime code.

## Maintenance notes

Review stack ownership together with native object ownership. `duk_set_top` is not a substitute for keeping a backing buffer alive across arbitrary JS. Changes to re-listen, finalizers, or concurrency-array removal must retain these regressions. Plan 019 may later modify nearby ACL code; merge without dropping either security behavior or these lifecycle tests. No production module JS changes are planned; if scope is explicitly expanded to modules later, re-embed into `microscript/ILibDuktape_Polyfills.c` before PR. Planning inspected source only and accepted the supplied Windows reproduction; no build or runtime test was run here.
