# Plan 022: Make Windows process pipes asynchronous and spawn exactly once

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microstack/ILibProcessPipe.c microstack/ILibProcessPipe.h microstack/ILibParsers.c microstack/ILibParsers.h microscript/ILibDuktape_net.c microscript/ILibDuktape_fs.c microscript/ILibDuktape_ChildProcess.c modules/ microscript/ILibDuktape_Polyfills.c test/windows-022.js plans/022-processpipe-windows-io-and-spawn.md plans/README.md`
> If an in-scope file changed, compare the Current state excerpts against live code. Stop on an unexplained mismatch; expected prerequisite changes must be reconciled, not overwritten.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: MED
- **Depends on**: none; reconcile existing 008/011/012/014 changes before editing shared files
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

A child that stops reading can block the chain thread and trigger the watchdog. Predictable pipe names turn collisions into process termination, while spawn and completion bugs can leak handles or free active I/O state. Fix the underlying ownership and argument contracts rather than dropping input or hiding failures.

## Current state

- `microstack/ILibProcessPipe.c:514-517` creates predictable names and has a dead retry:
  ```c
  sprintf_s(pipeName, sizeof(pipeName), "\\\\.\\pipe\\%p%u", (void*)retVal, pipeCounter++);
  retVal->mPipe_ReadEnd = CreateNamedPipeA(pipeName, FILE_FLAG_FIRST_PIPE_INSTANCE | PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 1, pipeBufferSize, pipeBufferSize, 0, &saAttr);
  if (retVal->mPipe_ReadEnd == (HANDLE)INVALID_HANDLE_VALUE) { ILIBCRITICALEXIT(254); }
  } while (retVal->mPipe_ReadEnd == (HANDLE)ERROR_ACCESS_DENIED);
  ```
- `:523` opens the write end with `OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL`; `:1711` passes caller storage to `WriteFile(pipeObject->mPipe_WriteEnd, buffer, bufferLen, NULL, pipeObject->mOverlapped)`. The queued copy is created only afterward (`:1732`). Adding the overlapped flag alone creates a buffer-lifetime bug.
- `:736` joins arguments with `"%s%s"`, not Windows argument quoting. `:715-717` special-cases a one-element array as raw text. The binding copies each JS array element verbatim (`microscript/ILibDuktape_ChildProcess.c:528-533`: `args[x] = (char*)duk_get_string(ctx, -1);`). Existing modules contain combined switches, such as `modules/task-scheduler.js:142` `['schtasks', '/Create', '/RU SYSTEM']`; they must migrate with the contract.
- `microstack/ILibProcessPipe.c:804-805` combines DEFAULT/DETACHED `!CreateProcessW(...)` with `|| (spawnType != ILibProcessPipe_SpawnTypes_DEFAULT && !CreateProcessAsUserW(userToken, ... TRUE, ...))`. DETACHED reaches the second call after successful creation; `userToken` is initialized NULL at `:697` and not created for DETACHED at `:705`. Inheritance is broad, without a handle list.
- `:751-752,763-766` immediately dereference returned pipes. `:454-455` ignores `DuplicateHandle` and closes the original. Public spawn macros route to Ex4 (`microstack/ILibProcessPipe.h:76-81`).
- `microstack/ILibParsers.c:3744-3750` contains:
  ```c
  case ILibTransport_DoneState_INCOMPLETE:
      ret = TRUE;
      ILibMemory_Free(data);
  case ILibTransport_DoneState_ERROR:
      if (data->handler != NULL) { data->handler(chain, data->fileHandle, ILibWaitHandle_ErrorStatus_IO_ERROR, 0, data->user); }
      ILibMemory_Free(data->metadata);
      ILibMemory_Free(data);
  ```
  The nested continuation at `:3734` still owns `data`; a break without removing the premature free is insufficient.
- `microscript/ILibDuktape_net.c:1542-1543`: `ConnectNamedPipe(winIPC->mPipeHandle, &winIPC->overlapped);` then unconditional wait registration. ERROR_PIPE_CONNECTED is not handled.
- `microstack/ILibProcessPipe.c:396-417` closes handles and frees OVERLAPPED/read storage without draining pending I/O. The same lifetime problem occurs at `microscript/ILibDuktape_net.c:1235-1251,1652-1653`; `microscript/ILibDuktape_fs.c:251-253` closes handle/events without removing waits. Watcher close at `:1671-1674` calls `CancelIo(data->h)` and never closes the event.
- `microstack/ILibParsers.c:4036-4037` queues borrowed metadata (`tmp[5] = metadata; QueueUserAPC(...)`), while `:3888-3889` frees read metadata immediately after registration.
- `microstack/ILibParsers.c:2417-2439` adds auxiliary handles only inside `if (i + 1 < FD_SETSIZE)` and otherwise advances the list silently. Capacity depends on socket events too; do not assume 63 child processes are supported.

Common build evidence: `meshservice/MeshService-2022.vcxproj:105` sets `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`; lines 137–139 set Release x64 `<TargetName>MeshService64</TargetName>`. The binary is therefore `Release\MeshService64.exe`, not MeshAgent.exe. Windows uses VS 2022 Build Tools v143. The disposable Windows 11 IoT x64 VM has SSH with a `cmd.exe` default shell. Planning inspected source only; no build or runtime result is claimed.

Conventions: C uses gnu99 on Linux, tabs and Allman braces, exemplified by `microstack/ILibProcessPipe.c:492-503`. Modules run in Duktape, not Node: ES5 syntax and flat `require('name')`. Existing test style is standalone scripts: `test/leaktest.js:17-20` uses `var duplex = require('stream').Duplex;` and `var promise = require('promise');`; lines 59–63 show Windows `_GenericMarshal` setup. Use explicit assertions and a nonzero failure exit in the new regression script. Linux plan 001's ASan/native harness cannot exercise WIN32-only branches; do not claim it can.

## Commands you will need

Run host commands from the isolated repository root. Substitute `<worktree>` only in sync commands.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | exit 0 |
| Sync VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/022-processpipe-windows-io-and-spawn/` | exit 0; replace `<worktree>` with this isolated worktree's absolute path |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/022-processpipe-windows-io-and-spawn` | use only if rsync absent; destination must be fresh, not nested/stale |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\022-processpipe-windows-io-and-spawn && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\022-processpipe-windows-io-and-spawn\Release\MeshService64.exe -info"` | agent info, exit 0 |
| Regression suite | `ssh agente@100.75.113.61 "cd /d C:\build\022-processpipe-windows-io-and-spawn && Release\MeshService64.exe test\windows-022.js"` | `PASS 022`, exit 0 |


## Scope

**In scope** (only these paths may change):
- `microstack/ILibProcessPipe.c`
- `microstack/ILibProcessPipe.h`
- `microstack/ILibParsers.c`
- `microstack/ILibParsers.h`
- `microscript/ILibDuktape_net.c`
- `microscript/ILibDuktape_fs.c`
- `microscript/ILibDuktape_ChildProcess.c`
- `modules/`
- `microscript/ILibDuktape_Polyfills.c`
- `test/windows-022.js`
- `plans/022-processpipe-windows-io-and-spawn.md` — record execution evidence and behavior changes.
- `plans/README.md` — status only, unless reviewer owns it.

**Out of scope**: unrelated cleanups, dependencies, POSIX behavior except explicitly named shared serialization, and changes already owned by plans 002, 004, 005, 008, 011, 012, 013 and 014. Preserve those branches' fixes. No server integration is required for the standalone VM checks.

## Git workflow

- Work from an isolated worktree after resolving prerequisites; branch `advisor/022-processpipe-windows-io-and-spawn`.
- Commit coherent changes with `<area>: <summary> (#022)`, for example `windows: fix processpipe-windows-io-and-spawn (#022)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Lock down the argv contract and regression runner

Create `test/windows-022.js`, standalone ES5, with assertion helpers and child fixture modes in the same file. Enumerate callers using `rg -n 'SpawnProcess|execFile|execve' microstack microscript meshcore modules`. Record which arrays contain raw command strings, prequoted values, or combined flags. Arrays must become literal argv, including argv[0]; remove caller-added quotes and split flags from values. Preserve explicitly invoked shell scripts as one shell-command argument, not several tokens. Scope permits only these Windows argument migrations in `modules/`, not unrelated module edits. If a native caller outside Scope requires migration, stop and request that exact extension before changing the shared contract.

**Verify**: `node -c test/windows-022.js` exits 0; caller inventory is recorded in this plan with no unresolved in-tree Windows caller.

### Step 2: Make creation failure recoverable and stdin genuinely asynchronous

In CreatePipe, generate 128 random bits using `BCryptGenRandom(NULL, ..., BCRYPT_USE_SYSTEM_PREFERRED_RNG)` and hex-encode into the pipe name. Keep FIRST_PIPE_INSTANCE. Check RNG status; never fall back to pointer/counter names. On INVALID_HANDLE_VALUE capture GetLastError immediately, retry access-denied collisions at most eight times with fresh randomness, then clean up and return NULL. All other creation failures clean up and return NULL. Use Windows-only bcrypt linkage (a guarded MSVC pragma is acceptable) without changing POSIX builds. Check all CreatePipe callers before dereferencing partial state.

Open the agent-owned write handle with FILE_FLAG_OVERLAPPED. Check which ends are inherited as child standard handles: arbitrary Windows children expect usable synchronous stdio. Preserve synchronous child-facing handles using direction-specific pipe creation, rather than forcing children to understand overlapped stdio. Allocate/transfer ownership of the queue entry before WriteFile; issue the write against its stable buffer. Preserve ordering, offsets, partial completions, error return and sendOK notification. Separate concurrent read/write OVERLAPPED structures. Do not drop KVM input.

**Verify**: run the VM build command, then the regression runner with its `pipe` argument; it must print `PASS pipe`, prove a 1 MiB write does not stop timers, and report all bytes received in order.

### Step 3: Spawn once with a bounded Windows argv encoder

Replace the compound boolean with a switch: DEFAULT and DETACHED use CreateProcessW once; supported user modes use CreateProcessAsUserW once; unknown modes fail before spawning. Encode every argument using Microsoft CRT rules: empty string becomes `""`; quote whitespace/quote-containing arguments; double runs of backslashes before quotes and before a closing quote; preserve ordinary backslashes. Use checked sizing and owned UTF-16 buffers; reject conversion errors and command lines exceeding Windows limits, never truncate into tmp1/tmp2. Remove the one-element raw-string exception. Migrate binding and module callers atomically.

Use STARTUPINFOEXW with EXTENDED_STARTUPINFO_PRESENT and PROC_THREAD_ATTRIBUTE_HANDLE_LIST containing only child stdin/stdout/stderr. Detached spawning inherits nothing. Check all attribute-list and handle duplication errors; clean up attribute storage, process/thread handles and tokens exactly once. Do not close the original handle when duplication fails.

**Verify**: VM regression runner `spawn` prints `PASS spawn`: DEFAULT and DETACHED execute one marker each; empty/spaced/quoted/trailing-backslash arguments round-trip; an intentionally inheritable unrelated event is not usable in the child.

### Step 4: Repair completion, cancellation and wait capacity

Remove the INCOMPLETE free and add break in WriteEx_Sink. Trace the nested continuation to avoid duplicate completion or state leaks; terminal paths notify/free exactly once. Treat ConnectNamedPipe TRUE and ERROR_PIPE_CONNECTED as connected (signal its event); ERROR_IO_PENDING waits; other failures clean up and surface the error.

Before releasing any pending pipe/file/watcher storage: stop new operations, unregister waits on the chain thread, CancelIoEx for each outstanding OVERLAPPED, obtain terminal completion, then close events/handles and free buffers. ERROR_NOT_FOUND from cancellation is a completion race, not permission to free active storage. Do not block waiting for callbacks on the same chain; kernel completion and JS callback dispatch are distinct. Pin GC-managed storage until completion. Close the watcher event and prevent duplicate close from falling through to `_close` on a stale Windows handle. Copy APC metadata before queueing; free it on queue failure and after registration.

Replace silent wait-list overflow with a logged failure delivered once through the existing IO_ERROR handler contract. Account for socket slots when assembling the list; remove failed entries safely before callbacks mutate lists. Never leave an accepted operation waiting forever. Preserve existing void registration API unless a return-status migration is proven necessary; in that case stop for an explicit callsite scope extension.

**Verify**: VM runner `lifetime` prints `PASS lifetime` for pending-close, connect-before-listen completion, partial-write repending and saturation; no duplicate callback, hang, or growing handle count over 100 iterations.

### Step 5: Embed, build and run the entire suite

Re-embed changed modules, preserving all existing embedded basenames. `modules/code-utils.js:168-178` reads the existing generated body; `:325-333` exposes `shrink`; `:363-366` writes the C blob and embedded manifest. Use a clean ignored staging directory: with a working agent run `./meshagent -exec "require('code-utils').expand({expandedPath:'modules_expanded'})"`, overwrite only changed basenames there from `modules/`, then run `./meshagent -exec "require('code-utils').shrink({expandedPath:'modules_expanded'})"`. Do not use timestamp-based `update` as proof that changes were copied. The generated `microscript/ILibDuktape_Polyfills.c` and `modules/embedded.info` are in scope. Rebuild afterward. If `./meshagent` or the code-utils module is unavailable, stop rather than hand-editing compressed blobs.

Run all Commands table gates. Concrete stdin smoke on VM (run via SSH from host): `Release\MeshService64.exe -exec "var n=0;var t=setInterval(function(){++n;},10);var c=require('child_process').execFile(process.env.windir+'\\System32\\cmd.exe',['cmd','/d','/c','more']);c.stdout.on('data',function(){});c.stderr.on('data',function(){});c.stdin.write(Buffer.alloc(1048576,65));setTimeout(function(){c.kill();clearInterval(t);console.log('ticks='+n);process.exit(n>10?0:1);},1000);"`. Expected `ticks` greater than 10 and exit 0. The dedicated regression must additionally use a deliberately delayed reader and verify exact data; `more` alone may drain too fast to expose blocking.

**Verify**: full VM runner prints `PASS 022`, smoke passes, and Linux build exits 0.

## Test plan

Add fixture modes and stage selectors (`pipe`, `spawn`, `lifetime`) to `test/windows-022.js`; no external server. Include RNG/creation failure injection through a test-only native seam if real failure cannot be induced, with production code unchanged when testing is disabled. Test queue ownership by mutating the original JS buffer after write, partial writes, reader exit, pending-close, repeated close, handle inheritance, argument edge cases, and each supported spawn mode. Use a bounded 30-second watchdog that fails the test, not waitExit on the timer-sensitive main process. Saturate beyond the effective socket-plus-handle capacity: excess operations must fail explicitly, remaining ones must complete. Windows-only native cases must execute on the VM, not be credited to Linux ASan.

## Done criteria

- [ ] Every step's verification passes, including `PASS 022` and nonzero exits for deliberately failed assertions.
- [ ] Linux build exits 0.
- [ ] VM `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo` exits 0 with `0 Error(s)`.
- [ ] VM `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] All relevant module changes are re-embedded before the final Windows build and PR.
- [ ] `git diff --name-only` contains only Scope paths; temporary VM tasks, rules and services are removed.
- [ ] This plan records executed commands/results and behavior changes; index status is updated by its designated owner.
- [ ] Never mark DONE without the actual Windows VM build gate passing.

## STOP conditions

Stop and report if excerpts drift unexpectedly, a verification fails twice after a reasonable fix, or changes require an out-of-scope path. Also stop if:

- Synchronous child stdio stops working after adding overlapped flags.
- A pending OVERLAPPED or GC buffer cannot be kept alive through cancellation completion.
- The argv migration needs native callers outside Scope, or external callers require the old raw-array contract without an approved migration.
- Runtime failure injection cannot reach partial-write repending or capacity handling: report missing evidence, do not mark DONE.
- The VM lacks bcrypt linkage or supported attribute-list APIs; do not silently revert to weak randomness or broad inheritance.

## Maintenance notes

Review ownership transitions and callback reentrancy, not just the missing break. Module argument migrations must be re-embedded. Preserve plan 014 authentication/frame changes in child-container and plan 008 KVM framing. The broad `modules/` permission is only for argument-contract migration and generated manifest changes. Record the argv compatibility break in this plan; no compatibility shim is authorized.
