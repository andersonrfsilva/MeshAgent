# Plan 027: Bound KVM restarts and restore Windows session resources

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report; do not improvise. When done, update the status row in `plans/README.md`, unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/KVM/Windows/kvm.c meshcore/KVM/Windows/kvm.h meshcore/KVM/Windows/input.c meshcore/agentcore.c test/windows/kvm-lifecycle.test.js test/windows/kvm-lifecycle.ps1 test/windows/kvm-native.c plans/027-kvm-windows-lifecycle-and-sas.md plans/README.md`
> Compare changed files against Current state. Expected prerequisite changes must be reconciled explicitly; stop on any unexplained mismatch.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: MED
- **Depends on**: 008 (input lengths/compaction and bitmap ownership); 014 only if using its authenticated child test channel
- **Category**: bug + security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Repeated KVM child failures can cause unbounded process churn, while initialization failures can permanently block later sessions. Input and rendering threads also mutate shared tile state. Relay validation and temporary SAS policy changes must not leave memory hazards or permanent host policy changes behind.

## Current state

All paths are relative to `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces. Preserve the surrounding function layout. JavaScript executes in Duktape: use ES5 and flat `require('name')`, not Node-only APIs. The excerpts below are source observations, not runtime verification.

- `meshcore/KVM/Windows/kvm.c:1283-1285` retries with `if (g_restartcount < 4 && g_shutdown == 0) { kvm_relay_restart(1, ...); }`. The branch does not increment the counter. At `:1379-1380`, only `paused == 0` sleeps, so this retry bypasses that delay.
- `kvm.c:1387` stores the spawn result in `gChildProcess`, then calls `ILibProcessPipe_Process_GetPID(gChildProcess)` at `:1390` without checking NULL and returns `1` at `:1403`. `user` is allocated at `:1358`. `meshcore/agentcore.c:1365,1367` ignores the return from `kvm_relay_setup` entirely.
- `kvm.c:927-928` initializes the global queue and cursor pump before the single-instance guard:
  ```c
  gPendingPackets = ILibQueue_Create();
  KVM_InitMouseCursors(gPendingPackets);
  ```
  `ThreadRunning = 1` occurs at `:947`, but GDI+ failure returns directly at `:974`. Normal teardown destroys the global queue at `:1228` and resets the flag at `:1232`.
- `kvm.c:596-632` handles REFRESH on the input path, including writes to `tileInfo`; resolution changes rebuild the same state. The input/render ownership must be made explicit, not patched with volatile flags.
- Relay stdout at `kvm.c:1311-1313` computes `8 + (int)ntohl(...)`; `:1324-1328` accepts any declared size, including zero. Stderr at `:1344-1351` checks availability but not minimum length and logs `"%s", log->logData` without a bounded terminator.
- `kvm.c:565-566,678-679` divides by `VSCREEN_WIDTH` and `VSCREEN_HEIGHT`. `:571` passes remote `block[5]` directly to `MouseAction`. These remain distinct from payload length validation.
- `meshcore/KVM/Windows/input.c:589,612` writes `printf("TOUCH1ERROR: ...")` / `printf("TOUCH2ERROR: ...")` to the binary child stdout stream. `TouchAction2` divides by `scaling` at `:607-608`.
- `kvm.c:160-162` permanently changes host policy:
  ```c
  if (RegOpenKeyEx(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", 0, KEY_ALL_ACCESS, &key) == ERROR_SUCCESS)
  {
      RegSetValueEx(key, "SoftwareSASGeneration", 0, REG_DWORD, (BYTE *)&dw, 4);
  ```
  Here `dw = 3` (`:154`). `kvm_ctrlaltdel` calls this and then `sas(FALSE)` at `:190-191`. `meshcore/KVM/Windows/kvm.h:26` exports `void kvm_setupSasPermissions();`.
- Already owned by 008: Windows touch v1 requires fourteen bytes and v2 a discriminator; input accumulation needs compaction (`plans/008-kvm-input-and-capture-safety.md:136-149`). Bitmap selection/deletion is explicitly included at `:151-169`. The base source still has `if (hCapturedBitmap) DeleteObject(hCapturedBitmap);` at `meshcore/KVM/Windows/tile.cpp:490` before selection at `:497`, and teardown at `:628-629` deletes DC then bitmap. **Do not modify tile.cpp or duplicate these fixes in this plan.**
- `agentcore.c:1304-1367` implements `getRemoteDesktopStream`; `_WINSERVICE` still passes NULL pipe manager when `agent->runningAsConsole` is true. Therefore an ordinary `-exec` call may test the in-process console loop, not the service child master. A test must prove which path it exercised.

The service project declares `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>` at `meshservice/MeshService-2022.vcxproj:105`, and `<TargetName>MeshService64</TargetName>` at `:139`. The Release x64 binary is therefore `C:\build\027-kvm-windows-lifecycle-and-sas\Release\MeshService64.exe`.

## Commands you will need

Run Linux commands from the implementation worktree root. In the sync command replace `<worktree>` with its absolute path. Windows SSH uses `cmd.exe`, not a POSIX shell. Commands below are executor gates; the advisor ran no builds or VM tests.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync worktree to VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/027-kvm-windows-lifecycle-and-sas/` | Exit 0; current worktree copied |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/027-kvm-windows-lifecycle-and-sas` | Use only if VM lacks rsync; destination must be absent first to avoid nesting or stale files |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\027-kvm-windows-lifecycle-and-sas && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0 and `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\027-kvm-windows-lifecycle-and-sas\Release\MeshService64.exe -info"` | Agent information, exit 0 |
| Patch scope | `git diff --check && git diff --name-only` | No whitespace errors; only Scope files changed |


The VM is Windows 11 IoT x64 with Git 2.47, Visual Studio 2022 Build Tools/MSVC 14.44 and the Windows 11 SDK. Its existing `C:\build\master` clone is the baseline, not the output directory for this branch. Never mark this Windows-touching plan DONE without the VM msbuild gate passing.

## Scope

**In scope** (the only files to modify):
- `meshcore/KVM/Windows/kvm.c`
- `meshcore/KVM/Windows/kvm.h`
- `meshcore/KVM/Windows/input.c`
- `meshcore/agentcore.c`
- `test/windows/kvm-lifecycle.test.js`
- `test/windows/kvm-lifecycle.ps1`
- `test/windows/kvm-native.c`
- `plans/027-kvm-windows-lifecycle-and-sas.md`
- `plans/README.md`

**Out of scope**: unrelated platform behavior, vendored dependencies, broad cleanup, new public APIs unless expressly listed below, and fixes owned by the prerequisite plans. Preserve unrelated user changes. New test files listed here are to be created by the executor, not assumed to exist.

## Git workflow

- Branch: `advisor/027-kvm-windows-lifecycle-and-sas`. Use a separate worktree based on the integration revision containing the dependencies.
- Commit per logical unit, using `windows: bound KVM restarts and restore Windows session resources (#027)`.
- Do not push or open a PR unless instructed.
- Record actual gate output and limitations in this plan. Update only this row in the index, or let its assigned owner do so.

## Steps

### Step 1: Bound retry lifetime and report failures through the binding

In `kvm_relay_setup/restart/ExitHandler`, allow four retries after the initial spawn. Increment once before scheduling each retry, with delays 500, 1000, 2000 and 4000 ms. Schedule through the existing chain timer facility; do not Sleep on the chain thread. Reset the budget only on a new explicit session, not merely on spawn success. Cancel pending timers at cleanup and prevent stale callbacks from restarting a replaced session. Make one owner free each `user` callback context after its last callback. Handle NULL spawn and failed CreateThread before metadata/PID calls; report failure once and leave restartable state.

Consume setup failure in `ILibDuktape_MeshAgent_getRemoteDesktop`, undo the cached stream property and dispose its initialized resources before returning an error. Do not leave a failed cached stream blocking the next request. Preserve the established stream success contract.

Create `test/windows/kvm-native.c`, a Windows-only fault-injection runner that compiles the production functions with test-only spawn/timer substitutions. Do not copy their retry logic into the test. Assert initial failure, four delayed failures, cancellation before callback, disconnect during backoff, and successful new session after exhaustion. It must print `retry PASS` and return nonzero on assertion failure. Document its exact MSVC compilation command in the PowerShell runner using the same include/defines/link libraries as the service project; no Linux harness linkage of Win32 code.

**Verify**: On VM, `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Retry` → native runner compiles and prints `retry PASS`, exact retry count/delays match, no child after cleanup.

### Step 2: Acquire the session guard before allocating resources

Replace the check-then-set `ThreadRunning` guard with atomic ownership acquisition before queue, hooks, logging or GDI initialization. A losing start frees only its own parameters. Route initialization failures and normal exit through one cleanup path with flags for acquired resources. Stop/join the input worker before freeing tile state and queues. Reset the guard last, after teardown, so a new session cannot overwrite globals while the old session is freeing them. Handle partial GDI initialization using the teardown ownership fixed by 008.

Add failure injection after each initialization stage, plus simultaneous starts. Assert exactly one session owns resources and a subsequent start succeeds after every injected failure.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Init` → `init PASS`, no stuck `ThreadRunning`, no double cleanup.

### Step 3: Give the render thread sole ownership of tile state

Input handlers must not allocate, free or walk `tileInfo`, change tile counts, or call desktop-switch code that rebuilds them. Queue compact refresh/display/scale requests or set synchronized pending state. Consume them on the render thread before capture, including the resolution reply and refresh invalidation. Coordinate snapshots of screen dimensions used by input; a plain unsynchronized read remains a race. Use an existing critical section/atomic facility for the small request/snapshot state, not locks around blocking capture or callbacks. Keep all allocation and tile-grid mutation on one thread.

Extend the native runner to inject refresh and scale/display requests during repeated simulated resolution transitions and teardown. Record the owning thread ID in test-only assertions for every tile-grid access.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Ownership` → `ownership PASS`; every recorded allocation/free/traversal has the render owner ID, including refresh and teardown.

### Step 4: Validate child relay frames before forwarding

Stdout must wait for four bytes, accept regular lengths only in [4,65535], and wait for eight bytes before reading the jumbo length. Compute jumbo total using checked size_t arithmetic and require representability in the write callback's int length. Set a 64 MiB jumbo-frame cap; reject a declared value above it immediately rather than waiting for unbounded pipe accumulation. Confirm the largest supported encoded frame fits; if not, STOP for a reviewed cap rather than increasing it silently. A malformed frame terminates that session and notifies the viewer once. Exactly-four-byte complete frames must make progress.

For stderr require the entire fixed header, length at least that header, and length no greater than the protocol field permits. Treat payload as bounded bytes; use precision-bounded logging or a checked terminated copy. Never read jumbo fields in debug logging before the eight-byte header exists. Test split headers, concatenated frames, lengths 0..3, exact headers, maximum accepted lengths, overflow, nonterminated log data and garbage stderr.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Frames` → `frames PASS`, no zero-consumption loop on malformed complete headers and no forwarding of rejected data.

### Step 5: Fix residual input arithmetic and binary-stream diagnostics

Keep 008's command length validation unchanged. Reject mouse/touch coordinate conversion until screen and virtual-screen extents and scaling are positive. Validate allowed protocol mouse flags before passing them to Win32; preserve wheel and valid button combinations from the existing protocol rather than inventing a new encoding. Reject touch v2 partial records and zero scaling before division in `TouchAction2`. Replace both active printf diagnostics in input.c with the existing framed remote/debug logger, never raw stdout or unframed stderr.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Input` → `input PASS` for zero dimensions/scaling, valid movement, invalid flags and touch failure; captured child stdout contains only complete valid KVM frames.

### Step 6: Restore SAS policy on every completed call

Replace the permanently mutating helper with a scoped operation used by `kvm_ctrlaltdel`. Query whether `SoftwareSASGeneration` exists, its type and raw data before changing anything. Acquire only query/set rights. Preserve an existing compatible policy without writing it; otherwise temporarily set the required value, invoke SendSAS, and restore the exact original type/data or delete the value if originally absent. Check every result and report restore failure. Serialize concurrent SAS operations across agent processes using a named mutex with an explicit admin/SYSTEM-only DACL. Respect a policy changed externally during the operation: do not blindly overwrite a value no longer equal to the temporary one; report conflict. Update/remove the old declaration in kvm.h after tracing all callers. Preserve the SYSTEM32-qualified DLL load. The old-OS unqualified fallback at kvm.c:183 is not covered by plan 020's startup-file scope; leave that compatibility change outside this SAS-policy fix and record its residual risk.

Native tests substitute SendSAS so they do not lock/disconnect the VM. Cover absent value, values 0/1/2/3, unexpected type, read/write failure, overlapping calls, and restoration failure. Never test on production host policy.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case Sas` → `sas PASS`, registry type/data/existence after each call equal the snapshot, except an injected external change remains untouched and reports conflict.

### Step 7: Exercise twenty real start/stop cycles and final gates

Create `test/windows/kvm-lifecycle.test.js` using `require('MeshAgent').getRemoteDesktopStream()`, consume output, request end, and wait for actual cleanup before the next iteration. Run twenty cycles in one process, not twenty fresh processes. Add warm-up, then use GetProcessHandleCount via `_GenericMarshal` to record the same process after cycles 5, 10 and 20; require no increase between post-cleanup samples. Also track child PIDs so none survive stop. The PowerShell runner starts the script via `Release\MeshService64.exe -exec "require('test/windows/kvm-lifecycle.test.js').run(20);"` and imposes a 120-second timeout.

This direct command proves the console path only unless runningAsConsole is false. Add a Windows-only native test entry in `kvm-native.c` that creates a real process-pipe manager/chain, calls the production `kvm_relay_setup` with that non-NULL manager, and repeats twenty child-master cycles. Do not change the shipping `-exec` mode to force SYSTEM spawning. The `-exec` orchestrator must launch this native runner and include its exit status in the result. Assert the master spawn metadata is observed and child frames arrive; no interactive desktop is a blocked live KVM test, not a pass. Run init-failure cases separately from the live cycle.

**Verify**: `powershell -NoProfile -File test\windows\kvm-lifecycle.ps1 -Case All` → `KVM cycles=20 PASS`, `master cycles=20 PASS`, flat handle counts and no surviving children. Then run sync, exact VM msbuild and `-info` gates from Commands; both exit 0.

## Test plan

- Windows-only native fault injection covers retry counters/timers, partial initialization, ownership, frame bounds and SAS restoration using the production implementation.
- The ES5 `-exec` runner and native real-master runner cover twenty sequential start/stop cycles each; require post-warm-up handle counts at cycles 5,10,20 to be equal after teardown.
- Native Linux harness is not a substitute for Win32 lifecycle tests. Preserve 008's existing length/bitmap regressions.
- Exercise actual refresh plus display/scale changes during a live VM capture when a desktop is present. Record unavailable desktop as BLOCKED for the live gate.
- Always restore test registry state, cancel timers, and terminate only test-owned child PIDs in finally cleanup.

## Done criteria

- [ ] Every step's named regression passes, including failure paths.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] VM `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo` exits 0 and reports `0 Error(s)`.
- [ ] The exact Release x64 service binary above prints agent info with `-info`, exit 0.
- [ ] Windows behavior checks below complete with their stated results; required cleanup succeeds.
- [ ] Changed JavaScript is re-embedded before the final VM build; no source-only module fix is claimed as shipped.
- [ ] `git diff --check` passes and modified paths match Scope.
- [ ] Evidence is recorded here and the index row is updated by its owner.

## STOP conditions

Stop and report, without improvising, if:

- An unexplained Current state mismatch remains after prerequisite reconciliation.
- A verification fails twice after a reasonable fix attempt, or a required change falls outside Scope.
- Plan 008 is not integrated, or its bitmap cleanup cannot safely handle partial initialization.
- The test cannot prove it passed a non-NULL process-pipe manager to the Windows master path; a console-only -exec loop is insufficient.
- The VM has no usable desktop/session or the real-master runner cannot create the required child token; retain the plan and mark that live gate BLOCKED.
- The 64 MiB relay cap excludes a supported captured frame or a protocol flag cannot be mapped from existing producers.
- SAS policy cannot be snapshotted/restored, or a crash-safe permanent-policy guarantee is required: temporary registry changes cannot guarantee restoration after power loss. Do not claim otherwise.

## Maintenance notes

Tile-grid ownership belongs to the render thread; future input commands must enqueue requests rather than manipulate it. Plan 008 owns command framing and tile.cpp bitmap ownership. Plan 020 owns startup DLL search, not the KVM-specific old-OS fallback. No JavaScript production module changes are planned here; if approved changes later touch modules, re-embed them by basename into ILibDuktape_Polyfills.c before PR. Review callback lifetime on timer cancellation and process exit. SAS restoration handles normal errors, not power loss during the temporary policy window. The unqualified SAS DLL fallback on unpatched old Windows remains an explicitly unaddressed compatibility/security issue.
