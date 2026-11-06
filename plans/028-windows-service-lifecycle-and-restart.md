# Plan 028: Make service startup stop restart and removal truthful

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report; do not improvise. When done, update the status row in `plans/README.md`, unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshservice/ServiceMain.c meshcore/agentcore.c meshcore/agentcore.h meshcore/meshinfo.c meshconsole/main.c meshreset/main.c modules/service-manager.js modules/agent-installer.js microscript/ILibDuktape_Polyfills.c test/windows/service-lifecycle.test.js test/windows/service-lifecycle.ps1 test/windows/service-native.c plans/028-windows-service-lifecycle-and-restart.md plans/README.md`
> Compare changed files against Current state. Expected prerequisite changes must be reconciled explicitly; stop on any unexplained mismatch.

## Status

- **Priority**: P2
- **Effort**: S
- **Risk**: LOW
- **Depends on**: 018 (install-directory security), 020 (DLL search and reset termination); reconcile shared service-manager, ServiceMain and reset edits
- **Category**: bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

SCM currently sees RUNNING before initialization and can lose an early stop request. Restart, uninstall and stop polling contain independent failure paths that can leave a registered service unusable. Fix those sites without changing service names, installer policy, or unrelated platform behavior.

## Current state

All paths are relative to `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces. Preserve the surrounding function layout. JavaScript executes in Duktape: use ES5 and flat `require('name')`, not Node-only APIs. The excerpts below are source observations, not runtime verification.

- `meshservice/ServiceMain.c:297-310` reports `SERVICE_RUNNING` and accepts STOP before `agent = MeshAgent_Create(0)`. Its handler at `:212-214` sets STOP_PENDING then does `if (agent != NULL) { MeshAgent_Stop(agent); }`; the analogous console handler is at `:408`. No pending stop is latched.
- `meshcore/agentcore.c:6493-6496` schedules `MeshAgent_AgentMode_Dispatched` then blocks in `ILibStartChain`. Merely moving RUNNING below `MeshAgent_Start` would report it after shutdown. `meshcore/agentcore.h:266-279` carries `serviceReserved`, the `_WINSERVICE` `runningAsConsole` field and the Create/Destroy/Start API. Add readiness notification at successful initialization, not after the blocking call returns.
- `modules/service-manager.js:935`:
  ```js
  require('child_process')._execve(process.env['windir'] + '\\system32\\cmd.exe', ['cmd.exe', '/C net stop "' + this.name + '" & net stop "' + this.name + '"']);
  ```
- Native result handling at `service-manager.js:919-920`: `var success = this._proxy.StartServiceA(...); if (success == 0)`. Existing `.Val` pattern appears in `ControlService(...).Val == 0` at `:889`. DeleteService also compares the object at `:3027`; its error prints `GetLastError()` rather than `.Val` at `:3029`.
- `service-manager.js:3016-3027` calls `unlinkSync(servicePath)` before `DeleteService`. The `_stopEx` default branch at `:866-875` has an empty `if (pid > 0) { }`, leaving its promise unsettled.
- `modules/agent-installer.js:581` declares `var msh = svc.appLocation();`, but its rejection callback at `:606` calls `uninstallService2(this._params, ms);`.
- CLI: `ServiceMain.c:807` uses `memcmp(argv[1], "-update:", 8)` without a length guard. `:566,569` and `meshconsole/main.c:341,344` parse `argv[2] + 2` without checking the prefix or input length.
- Dialog: `ServiceMain.c:1294-1295,1514-1515` writes `meshid[42] = 0` and `serverid[42] = 0` into borrowed strings. `:1333` passes `update_buttontext` directly to SetWindowTextW. GDI procedure pointers from GetProcAddress at `:148-162` are called without validating the complete set; `GetScaledImage` at `:1124-1144` has `HBITMAP hbm;`, unchecked GDI+ results and an unreleased IStream/graphics/new bitmap.
- `meshcore/agentcore.c:2231-2232` computes `int i = ILibString_LastIndexOf(..., ".", 1);` then uses `ILibScratchPad2 + i`; extensionless paths yield -1. The audit's second claimed index write at 2212 is not present in this checkout; that line performs a wide conversion, not extension replacement. Do not invent a second site.
- `meshcore/meshinfo.c:547,550` hardcodes TRUE in `InitiateSystemShutdown(NULL, NULL, 30, TRUE, FALSE/TRUE)` regardless of `force`. `LookupPrivilegeValue` at `:534` is unchecked.
- `meshreset/main.c:280-290` initializes SHFILEOPSTRUCT with `dir` as `pFrom`; no double-NUL copy exists. `:355,364` uses `SHGetFolderPathA(...) != S_FALSE`; `:351` has bare `return;` in main.
- `MeshAgent-2022.sln:6-9` includes only console and service projects. `meshreset/MeshReset.vcxproj:58,63` uses `v140_xp` for Win32 and `:69` uses `v140` for Release x64. The mandatory solution gate does not compile reset; a separate compile gate is required, not a claim that reset was covered.
- Installation path is parsed from `--installPath=` in `modules/agent-installer.js:271-275`. Its Windows default service name is `Mesh Agent` at `:578`; use an explicit disposable `MeshTest` name.

The service project declares `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>` at `meshservice/MeshService-2022.vcxproj:105`, and `<TargetName>MeshService64</TargetName>` at `:139`. The Release x64 binary is therefore `C:\build\028-windows-service-lifecycle-and-restart\Release\MeshService64.exe`.

## Commands you will need

Run Linux commands from the implementation worktree root. In the sync command replace `<worktree>` with its absolute path. Windows SSH uses `cmd.exe`, not a POSIX shell. Commands below are executor gates; the advisor ran no builds or VM tests.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync worktree to VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/028-windows-service-lifecycle-and-restart/` | Exit 0; current worktree copied |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/028-windows-service-lifecycle-and-restart` | Use only if VM lacks rsync; destination must be absent first to avoid nesting or stale files |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\028-windows-service-lifecycle-and-restart && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0 and `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\028-windows-service-lifecycle-and-restart\Release\MeshService64.exe -info"` | Agent information, exit 0 |
| Patch scope | `git diff --check && git diff --name-only` | No whitespace errors; only Scope files changed |


The VM is Windows 11 IoT x64 with Git 2.47, Visual Studio 2022 Build Tools/MSVC 14.44 and the Windows 11 SDK. Its existing `C:\build\master` clone is the baseline, not the output directory for this branch. Never mark this Windows-touching plan DONE without the VM msbuild gate passing.

## Scope

**In scope** (the only files to modify):
- `meshservice/ServiceMain.c`
- `meshcore/agentcore.c`
- `meshcore/agentcore.h`
- `meshcore/meshinfo.c`
- `meshconsole/main.c`
- `meshreset/main.c`
- `modules/service-manager.js`
- `modules/agent-installer.js`
- `microscript/ILibDuktape_Polyfills.c`
- `test/windows/service-lifecycle.test.js`
- `test/windows/service-lifecycle.ps1`
- `test/windows/service-native.c`
- `plans/028-windows-service-lifecycle-and-restart.md`
- `plans/README.md`

**Out of scope**: unrelated platform behavior, vendored dependencies, broad cleanup, new public APIs unless expressly listed below, and fixes owned by the prerequisite plans. Preserve unrelated user changes. New test files listed here are to be created by the executor, not assumed to exist.

## Git workflow

- Branch: `advisor/028-windows-service-lifecycle-and-restart`. Use a separate worktree based on the integration revision containing the dependencies.
- Commit per logical unit, using `windows: make service startup stop restart and removal truthful (#028)`.
- Do not push or open a PR unless instructed.
- Record actual gate output and limitations in this plan. Update only this row in the index, or let its assigned owner do so.

## Steps

### Step 1: Publish readiness after initialization and preserve early STOP

In ServiceMain, guard agent lifetime and service state with one synchronization policy shared by SCM and CtrlHandler. Latch stop requested even when no agent exists; do not dereference an agent concurrently with destroy. Use START_PENDING while initializing, appropriate checkpoint/waitHint progress, STOP_PENDING while stopping, and STOPPED with the real failure code on failure. Check Create for NULL. Add a Windows-service-only readiness callback field in agentcore.h, invoked once from successful agent initialization in agentcore.c on the chain thread. It must log the fixed marker `SERVICE_INIT_COMPLETE` immediately before notifying ServiceMain to publish RUNNING. Do not wait for a server connection to be ready. If stop was latched, do not publish RUNNING; arrange stop on the chain and finish cleanup. After Start returns, remove the published pointer under the lifetime guard and call Destroy exactly once outside any callback-sensitive lock. Avoid holding a lock while making a synchronous callback that may reacquire it.

Create `test/windows/service-native.c` to exercise real lifecycle code with test-only initialization barriers/failure injections, not copied state transitions. Test STOP before creation, during init, immediately after readiness, repeated STOP, create failure and normal stop. The test runner must inspect emitted statuses and readiness marker order.

**Verify**: On VM, `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case State` → `State PASS`, no RUNNING before `SERVICE_INIT_COMPLETE`, every early STOP reaches STOPPED within 10 seconds.

### Step 2: Make self-restart stop once and start once

Replace the self-restart shell string in service-manager with a detached helper that uses the existing service-manager SCM methods and receives the service name as serialized data, not shell code. It waits for STOPPED with a finite timeout before starting, then waits for RUNNING. The parent may terminate during restart; the detached helper must outlive it. Preserve non-self restart promise behavior. Do not merely change the second word to start while retaining metacharacter injection and ignored stop errors. Use the existing Duktape executable and its -exec/-b64exec support, not PowerShell as a production dependency.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case Restart` → `Restart PASS`, exactly one stop/start, new service PID, RUNNING within 30 seconds. Test service names containing spaces and shell metacharacters as literal data in a mock SCM, never executed commands.

### Step 3: Interpret native BOOL results and last-error values correctly

At StartServiceA and DeleteService, use `.Val` and `GetLastError().Val`. Preserve native error codes in errors. Add ES5 marshal stubs returning objects with Val=0/nonzero so tests cannot pass by coercion. Include failure and success cases.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/service-lifecycle.test.js').nativeResults();"` → `nativeResults PASS`, exit 0; failed calls reject/throw the exact mocked code.

### Step 4: Remove the service before deleting its executable

In uninstallService, require stopped state, then call DeleteService and close its SCM handle; only after accepted deletion remove the binary and uninstall registration. On SCM failure preserve binary, key and service object state. Handle deletion-pending semantics with bounded polling if necessary; do not erase a still-running executable to force success. Keep `skipDeleteBinary`. Make delayed file deletion target the exact test-owned path and preserve quoting/data boundaries from 020.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case UninstallFailure` → `UninstallFailure PASS`, injected access-denied leaves binary and registration unchanged; normal uninstall removes both.

### Step 5: Settle every stop poll

In `_stopEx`, recompute elapsed time for every nonterminal state. For RUNNING/START_PENDING with pid>0, reschedule until the existing 10-second deadline, then reject with state/error rather than hang. Preserve the explicit existing STOP_PENDING termination policy, but do not report STOPPED merely because kill was requested: confirm termination. Clear timers on every resolution/rejection and prevent double settlement.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/service-lifecycle.test.js').stopPolling();"` → `stopPolling PASS` for delayed STOP_PENDING, permanent RUNNING, pid=0, status-query failure and successful stop. Fake timers must assert no pending callbacks.

### Step 6: Fix the uninstall callback variable

Change only the stop-failure call from `ms` to the existing captured `msh`. Assert both callbacks pass the same intended path and params, even when stop rejects. Keep the intended cleanup/error flow; do not silently swallow the stop failure.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/service-lifecycle.test.js').installerFailure();"` → `installerFailure PASS`, no ReferenceError.

### Step 7: Bound CLI prefix and address parsing

Check argv[1] length before the eight-byte update prefix comparison. For both service and console -faddr handlers, require a valid `0x` prefix, at least one following hex digit, full valid conversion and representability. Return a nonzero usage error for empty, short, malformed or trailing-garbage values. Do not change unrelated update argument serialization owned by another plan.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case Cli` → `Cli PASS`; short arguments do not crash, invalid -faddr exits nonzero, valid address parsing remains functional.

### Step 8: Copy dialog strings before display truncation

At both dialog refresh sites, null-check and copy meshid/serverid into local display-only buffers before removing prefixes/truncating to 42 characters. Never modify Duktape's borrowed storage. Give missing translated button labels their existing English fallback rather than NULL.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case DialogStrings` → `DialogStrings PASS`, source strings byte-identical after both calls; missing labels produce nonempty fallback text.

### Step 9: Close native image resources and handle failed GDI initialization

In GdiPlusFlat_Init validate every required symbol before use. Unwind both DLLs and token on failure, keeping all pointers in a known invalid state. In GetScaledImage initialize hbm=NULL, check stream and every GDI+ result, then release IStream, graphics, temporary images and decoded bytes on every path. Returned HBITMAP ownership stays with the existing dialog consumer; do not delete it before display. Add missing release procedure lookups in the same initialization table. Keep safe DLL-loading changes from 020.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case DialogImage` → `DialogImage PASS` for invalid base64/image, missing symbol and valid scaling; GDI object count returns to baseline after 100 create/destroy cycles.

### Step 10: Handle extensionless Windows executable paths

In MeshAgent_MakeAbsolutePathEx, locate an extension only within the final path component. When none exists, append the requested local extension at the end, checking buffer capacity before writing. A dot in a parent directory must not truncate that directory. Do not redesign the shared conversion helpers here.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case Paths` → `Paths PASS` for `C:\test\agent`, `C:\test.dir\agent`, normal .exe, trailing dot and over-capacity path.

### Step 11: Honor force without powering off the test host

Pass the caller's boolean force to shutdown/reboot bForceAppsClosed. Check LookupPrivilegeValue and restore/close the privilege token on all exits. Keep logoff/sleep platform redesign out of this small change; do not claim this fixes session-0 logoff or Modern Standby. Test the actual calls with native substitutes capturing arguments, never trigger a real shutdown in this suite.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case Power` → `Power PASS`, force=false/true forwarded for shutdown and reboot, privilege failure returns failure and closes acquired handles.

### Step 12: Fix reset's delete-list terminator and HRESULT checks

In removeDir allocate/copy `strlen(dir)+2` checked bytes, set both final bytes to NUL, and pass that buffer as pFrom. Reject NULL/empty input, check aborted-operation status, and free the list after SHFileOperation. Change both SHGetFolderPathA checks to `== S_OK` before reading targetexe; retain existing explicit fallback paths on failure. Give the bare return in main an explicit status. Do not execute this broad reset utility on the VM; its hard-coded service/process targets could affect unrelated agents.

The 2022 solution omits reset. Compile the touched source with a Windows-only test harness that stubs SHFileOperation and folder lookup, verifies both terminators and both HRESULT cases, and uses the available MSVC 14.44/Win11 SDK. Do not install v140_xp or retarget the legacy project silently. If its MFC/precompiled-header dependency cannot be isolated without out-of-scope edits, STOP for that separate build prerequisite.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case Reset` → compilation succeeds and `Reset PASS`; only synthetic deletion paths are inspected, nothing is deleted by the stub.

Also run the separate production reset build in the VM VS developer shell: `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:WindowsTargetPlatformVersion=10.0 /p:SolutionDir=C:\build\028-windows-service-lifecycle-and-restart\ /m /v:m /nologo` → exit 0, `0 Error(s)` and `Release\MeshReset.exe` produced. These command-line overrides match plan 020's available-toolset gate; they do not alter the legacy project or assert XP compatibility. Both this build and the stubbed Reset regression are required for DONE.

### Step 13: Run disposable installation restart removal and final gates

Create a PowerShell orchestrator with named cases above, native runner compilation, ES5 tests, timeouts and finally cleanup. Install only `MeshTest` in `C:\ProgramData\MeshTest` using `Release\MeshService64.exe -install --installPath="C:\ProgramData\MeshTest" --meshServiceName="MeshTest"` and synthetic local configuration. Before starting, capture the service log and SCM transitions; readiness logging is a gate, not a production secret dump. Poll `sc.exe query MeshTest` and require RUNNING only after SERVICE_INIT_COMPLETE. Run `Release\MeshService64.exe -exec "var s=require('service-manager').manager.getService('MeshTest');s.restart();"`; observe stopped/started and a new RUNNING PID. That is the external restart path; additionally inject the same restart call inside the disposable service's script context to test isMe=true. Do not mistake external restart success for self-restart coverage.

Uninstall using the test installation's executable with `-uninstall --meshServiceName="MeshTest"`; require `sc.exe query MeshTest` to return ERROR_SERVICE_DOES_NOT_EXIST (1060), installed binary removed and no detached helper left. Cleanup runs on failure too. Re-embed service-manager and agent-installer by basename, preserving all other embedded modules. Rebuild, sync and repeat final VM build/info and the entire suite.

**Verify**: `powershell -NoProfile -File test\windows\service-lifecycle.ps1 -Case All -Agent Release\MeshService64.exe` → all cases PASS, both restart branches observed, cleanup complete. Exact VM build → `0 Error(s)`; `-info` → agent info and exit 0.

## Test plan

- New PowerShell orchestrator owns the disposable MeshTest service, unique temporary files and cleanup. Fail if MeshTest exists before the test rather than overwriting it.
- ES5 tests exercise real functions with native marshal stubs and fake timers. The Windows-only C harness exercises real lifecycle/path/power/reset code with side-effect substitutes.
- Test all listed sites individually through the named case selectors; the All selector runs every case and returns nonzero for any skipped required case.
- Installation requires no live MeshCentral server, but initialization must finish locally. Self-restart needs a real service script context; record BLOCKED if that cannot be established safely.
- Never run real shutdown/reboot or meshreset deletion as a regression test.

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
- No exact initialization-complete boundary can be identified in MeshAgent_AgentMode_Dispatched; do not substitute object allocation or network connection for readiness.
- A disposable service script context cannot exercise isMe=true; external -exec restart alone is insufficient.
- MeshTest or its installation directory already contains non-test data.
- The separate reset source cannot be compiled with the available MSVC/SDK without retargeting or changing unrelated legacy build files.
- Service removal or restoration fails; report residual test resource names and do not mark DONE.

## Maintenance notes

SCM RUNNING means local initialization complete, not server connected. Review lifetime locking separately from state reporting. Re-embed every changed modules/*.js file into microscript/ILibDuktape_Polyfills.c by basename before PR; node syntax checks cannot verify native marshal behavior. The reset utility remains outside MeshAgent-2022.sln; preserve its explicit separate compile evidence. Session-aware logoff and Modern Standby changes are deliberately not included in the force fix.
