# Plan 031: Replace Windows service self-update shell commands with a detached native helper

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat e497699..HEAD -- meshcore/agentcore.c modules/windows-service-update.js microscript/ILibDuktape_Polyfills.c modules/embedded.info test/windows/service-self-update.ps1 test/windows/service-self-update.js plans/031-windows-service-self-update-without-cmd.md plans/README.md`
> Compare changed source against the excerpts below. The explicitly required 013 and 028 merges are expected changes: inspect their changes separately and preserve them. Any other semantic mismatch is a STOP condition. Documentation-only drift does not invalidate source excerpts.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: MED
- **Depends on**: 013, 022, 028; use the branches and revisions specified below, not the unmerged main checkout.
- **Category**: security + bug
- **Planned at**: commit `e497699`, branch `advisor/022-processpipe-windows-io-and-spawn`, 2026-11-05

## Why this matters

The service updater interpolates service names and paths into a privileged `cmd.exe` program. Its `&` separators continue after failed copies, potentially restarting an old or damaged executable and deleting the update. A detached native helper must stop only the intended service, atomically replace its binary, and report failure without losing the old binary.

## Current state

Repository: `/home/anderson/Desenvolvimento/oss/meshagent`. Main is `0e6b4f7`; plan 022's worktree is `/home/anderson/Desenvolvimento/oss/.wt/ma-022` at `e497699`. C uses tabs, Allman braces, and gnu99 (`makefile:240`, `CFLAGS ?= -std=gnu99 ...`). JavaScript modules use ES5 compatible with Duktape. Do not use async/await, arrow functions, or Function.prototype.toString() to generate helper source.

The complete Windows branch at `meshcore/agentcore.c:2887-2925` was read in main and ma-022 and is identical. Console mode invokes `require('agent-installer').consoleUpdate()`; service mode contains:

```c
// meshcore/agentcore.c:2903
char *updatefile = MeshAgent_MakeAbsolutePathEx(agent->exePath, ".update.exe", 0);
// meshcore/agentcore.c:2913-2915
swprintf_s(cmd, MAX_PATH, L"%s\\system32\\cmd.exe", env);
// get-ciminstance win32_service -filter "Name='this.name'" | Invoke-CimMethod -Name StopService & get-ciminstance win32_service -filter "Name='this.name'" | Invoke-CimMethod -Name StartService
swprintf_s(parms, 65535, L"/C net stop \"%s\" & \"%s\" -b64exec %s \"%s\" & copy \"%s\" \"%s\" & net start \"%s\" & erase \"%s\"",
// meshcore/agentcore.c:2920-2921
ILIBLOGMESSAGEX("SelfUpdate -> Updating and restarting service...");
_wexecve(cmd, (WCHAR*[]) { L"cmd", parms, NULL }, NULL);
```

The base64 literal at `meshcore/agentcore.c:2917` was decoded locally using `base64 -d`. Its complete payload is:

```javascript
try
{
    var serviceLocation = process.argv.pop().toLowerCase();
    require('process-manager').enumerateProcesses().then(function (proc)
    {
        for (var p in proc)
        {
            if (proc[p].path && (proc[p].path.toLowerCase() == serviceLocation))
            {
                process.kill(proc[p].pid);
            }
        }
        process.exit();
    });
}
catch (e)
{
    process.exit();
}
```

Correction to the initial finding: it waits for asynchronous enumeration, then kills matching processes. It does **not** wait for their exit. Replace this with service-specific stop and PID-exit observation, not a blanket path-based kill loop.

The server's actual entry is C, not an existing public JavaScript `SelfUpdate()` API:

```c
// meshcore/agentcore.c:2856
void MeshServer_selfupdate_continue(MeshAgentHostContainer *agent)
// meshcore/agentcore.c:3511-3515
case MeshCommand_AgentUpdate:
{
    if (agent->disableUpdate != 0) { break; }
#ifdef WIN32
    char* updateFilePath = MeshAgent_MakeAbsolutePath(agent->exePath, ".update.exe");
// meshcore/agentcore.c:3531
if ((GenerateSHA384FileHash(updateFilePath, updateFileHash) == 0) && (memcmp(updateFileHash, cm->coreModuleHash, sizeof(cm->coreModuleHash)) == 0))
// meshcore/agentcore.c:3588-3589
    duk_set_top(agent->meshCoreCtx, updateTop);
    MeshServer_selfupdate_continue(agent);
```

Do not bypass that SHA384 check or alter the network protocol. Extract the service launch into a shared module entry called by this C function and by the local `-exec` regression. The regression then tests the exact production launcher without pretending `MeshServer_ProcessCommand` is currently a JS export.

Existing startup cleanup also matters:

```c
// meshcore/agentcore.c:5663-5672
if (parseCommands == 0 || paramLen == 1 || ((paramLen == 2) && (strcmp(param[1], "run") == 0 || strcmp(param[1], "connect") == 0)))
{
#ifdef WIN32
    char* filePath = MeshAgent_MakeAbsolutePath(agentHost->exePath, ".update.exe");
#else
    char* filePath = MeshAgent_MakeAbsolutePath(agentHost->exePath, ".update");
#endif
    // Delete the mesh agent update file if there is one
    util_deletefile(filePath);
```

For Windows service updates, unconditional startup deletion conflicts with "delete only on success" and can race a still-running updater. Route this cleanup through the success-only protocol below. Preserve POSIX and console behavior.

Required dependency contracts, verified in their named worktrees:

- ma-022 `microstack/ILibProcessPipe.c:849-850` explicitly separates `ILibProcessPipe_SpawnTypes_WINDOWS_RAW_COMMAND`; `:958` calls `CreateProcessW(wideTarget, commandLine, NULL, NULL, spawnType != ILibProcessPipe_SpawnTypes_DETACHED, creationFlags, envvars, NULL, &info.StartupInfo, &processInfo)`. Use literal argv including argv[0], CRT quoting, and no raw-command option.
- ma-022 `microscript/ILibDuktape_ChildProcess.c:558`: `if (Duktape_GetBooleanProperty(ctx, i, "detached", 0) != 0) { spawnType |= ILibProcessPipe_SpawnTypes_POSIX_DETACHED; }`. Do not assume this option provides the native Windows lifetime needed here.
- ma-013 `microscript/ILibDuktape_fs.c:2260-2261`:
  ```c
  // _wrename fails when the destination exists; replace it so staged updates can swap in. Same-volume only (no MOVEFILE_COPY_ALLOWED).
  if (!MoveFileExW((LPCWSTR)ILibDuktape_String_UTF8ToWide(ctx, oldPath), (LPCWSTR)ILibDuktape_String_UTF8ToWide(ctx, newPath), MOVEFILE_REPLACE_EXISTING))
  ```
- ma-028 `modules/service-manager.js:19-20`: `// Use a detached native process: child_process finalizers must not own the restart helper.` and `function spawnServiceHelper(GM, kernel, script, deletePath)`. At `:27`, flags are `0x208`; `:42-49` use `CreateProcessW` and close both returned handles. Reuse this native marshaling pattern, but not its shell-based delete branch.
- ma-028 `modules/service-manager.js:31`: `// A Duktape helper would lock the very executable it must delete. Delayed expansion keeps the path out of shell syntax.` This is a real constraint: a helper cannot assume it can unlink its own running image.
- ma-028 `modules/service-manager.js:1036-1039`: `var status = s.status; var current = status.state, pid = status.pid;` followed by settling when `current == 'STOPPED'`. At `:1081`, `ret.timer = setTimeout(this._stopEx, ret._waitTime, this, ret);`. At `:1100`, `var success = this._proxy.StartServiceA(this._service, 0, 0);`. Reuse the bounded polling and timer-identity discipline; do not resurrect the old `serviceStopTimer` bug. In this revision the stop timer is `ret.timer`, not a symbol named `serviceStopTimer`.
- `modules/code-utils.js:292-294` reads module source and emits `addCompressedModule` under the basename. `:325-333` exports `shrink(options)`; `:363-366` writes both generated C and `modules/embedded.info`. `:425`: `module.exports = { expand: expand, shrink: shrink, update: update }`.
- `microscript/ILibDuktape_Polyfills.c:2484-2486` opens `void ILibDuktape_Polyfills_JS_Init(duk_context *ctx)` and `// {{ BEGIN AUTO-GENERATED BODY`. `modules/embedded.info` is absent in the main checkout; create it through the embedding tool, not by guessing the inventory.
- `modules/agent-installer.js:208-213` constructs `{ name: params.getParameter('meshServiceName', ...), target: ..., servicePath: process.execPath, startType: 'AUTO_START', parameters: params, _installer: true }`. At `:271-275`, it moves `--installPath` into `options.installPath`; `:290` calls `require('service-manager').manager.installService(options)`.

## Commands you will need

Commands below are execution gates, not claims that planning ran builds or integration tests. Run Windows builds serially; never use `/m`.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux build | `make linux ARCHID=6` | Exit 0; `meshagent_x86-64` produced |
| VM access | `ssh -o BatchMode=yes agente@100.75.113.61 ver` | Windows version, exit 0 |
| Incremental transfer | `git bundle create /tmp/ma-031.bundle 0e6b4f7..advisor/031-windows-service-self-update-without-cmd` then `scp /tmp/ma-031.bundle agente@100.75.113.61:C:/build/ma-031.bundle` | Exit 0; bundle includes dependency commits absent from VM master |
| VM worktree | `git -C C:\build\master fetch C:\build\ma-031.bundle +advisor/031-windows-service-self-update-without-cmd:advisor/031-windows-service-self-update-without-cmd` then `git -C C:\build\master worktree add C:\build\ma-031 advisor/031-windows-service-self-update-without-cmd` | Exact branch checked out |
| Build wrapper | Run `C:\build\ma-031-build.cmd` through SSH | Wrapper below exits 0 |
| Smoke | `C:\build\ma-031\Release\MeshService64.exe -info` | Exit 0, agent information |
| Integration | `powershell -NoProfile -ExecutionPolicy Bypass -File C:\build\ma-031\test\windows\service-self-update.ps1 -Root C:\build\ma-031` | Exit 0; positive, negative, rollback, and shell-child assertions pass |

VM default shell is cmd.exe. Upload scripts with scp rather than nesting PowerShell quoting in SSH. Build wrapper content:

```bat
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo
if errorlevel 1 exit /b %errorlevel%
cd /d C:\build\ma-031
msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /v:q /nologo
exit /b %errorlevel%
```

For every JS smoke, use a `.cmd` wrapper redirecting stdout/stderr to `C:\build\ma-031-<case>.log`. Invoke `MeshService64.exe -exec "eval(require('fs').readFileSync('C:/build/ma-031/test/windows/service-self-update.js').toString())"`; finish the script with `process._exit(0)` only after assertions complete, and exit 1 on failure/timeouts. Never kill all MeshService64 or cmd processes on the shared VM.

## Scope

**In scope** (the only files to modify for this plan, after dependency merges):
- `meshcore/agentcore.c`: Windows service branch and success-only Windows service update cleanup.
- `modules/windows-service-update.js` (create): shared launcher, worker, and post-success cleanup roles.
- `microscript/ILibDuktape_Polyfills.c` and `modules/embedded.info`: generated module embedding.
- `test/windows/service-self-update.ps1` and `test/windows/service-self-update.js` (create): end-to-end and deterministic failure tests.
- This plan and `plans/README.md`: results/status documentation.

**Out of scope**:
- POSIX updater and Windows console updater behavior.
- Server protocol, SHA384 acceptance rules, arbitrary remote command exports.
- General process-pipe refactoring, service-manager rewrites, updater retries without a fixed bound.
- Any production service, unrelated VM task, service, or file.

Dependency branches bring their own changes; do not count those as new implementation scope or undo them.

## Git workflow

Start **from** `advisor/022-processpipe-windows-io-and-spawn` at `e497699`, not main. Create `advisor/031-windows-service-self-update-without-cmd` in a disposable worktree. Merge `advisor/013-atomic-self-update` (`ff197b5`) and `advisor/028-windows-service-lifecycle-and-restart` (`719ab3a`) before implementation. If shared generated modules conflict, preserve source from both dependencies and re-embed instead of choosing one generated side blindly.

Run the drift check before and after these merges; record the merged prerequisite HEAD. Commit logical units using `windows: remove shell from service self-update (#031)`. Do not push or open a PR without instruction. For subsequent VM transfers, commit first, fetch the new bundle, and update only the ma-031 worktree after stopping only ma-031-owned processes.

## Steps

### Step 1: Establish the merged baseline and pin the test seam

Run the Git workflow. Confirm the three dependency commits are ancestors. Define `require('windows-service-update').start(serviceName, updatePath, serviceLocation)` as the shared production/test launcher. C passes three Duktape strings, not interpolated JavaScript source. Return only after native process creation succeeds; on failure log and keep the current service alive. Do not stop the parent before the worker has successfully started.

The actual network entry remains `MeshServer_selfupdate_continue` after the existing hash check. The local test uses this extracted launcher, not a new privileged network or MeshAgent API.

**Verify**: `git merge-base --is-ancestor e497699 HEAD && git merge-base --is-ancestor ff197b5 HEAD && git merge-base --is-ancestor 719ab3a HEAD` → exit 0. `git diff --stat e497699..HEAD -- meshcore/agentcore.c modules/service-manager.js microscript/ILibDuktape_fs.c` → inspect against the explicitly quoted dependency changes; no unexplained drift.

### Step 2: Implement readable native launch and transactional helper logic

Create the ES5 module. Keep worker logic as readable module functions; generate only a short bootstrap string referring to this embedded module. Base64-encode that string at runtime. Do not paste an encoded script into C or depend on reading loose module files on an installed machine.

Launch with logical argv `[updatePath, '-b64exec', bootstrapBase64, serviceLocation]`. Put the service name in the bootstrap using `JSON.stringify`, never shell syntax. Implement a small CRT argv encoder matching 022's literal contract: reject embedded NUL, quote empty/whitespace/quote arguments, double backslashes before quotes and before closing quotes. Marshal the resulting mutable UTF-16 command line and explicit application path to `CreateProcessW`, following 028's `STARTUPINFO`/`PROCESS_INFORMATION` layout. Use detached native lifetime, no inherited handles, and close both process/thread handles after creation. `windowsRawCommandLine` is forbidden here. Native Windows has a command-line string, not an argv parameter; the argv array is the input to the CRT encoder.

The module must implement this bounded state machine:

1. Before stopping the service, open/read the candidate, verify the service's configured executable matches `serviceLocation`, obtain service PID/status, and stage a complete same-directory candidate copy. Verify the staged bytes against the candidate. Make an old-binary backup before any destructive action. Missing/unreadable candidate or backup/staging failure leaves the running service and target untouched.
2. Start the worker from `updatePath`; its embedded module must be present in the candidate. Ask SCM through `service-manager` to stop the service, await its stop promise, and independently wait for the captured service PID to exit. Follow 028's bounded timer cleanup and status handling. Do not stop unrelated processes with the same executable path. Close service/process handles exactly once.
3. Use `fs.renameSync(stagedPath, serviceLocation)` to atomically replace the destination via 013's `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`. Never copy over the live target. Stage beside the destination to guarantee same-volume rename. The worker executes the original candidate, not the staged file being renamed.
4. Call the service object's `start()`, then poll until RUNNING with a new PID. Log preflight, stop, exit-observed, replacement, start, completion, and every failed operation. Use a dedicated adjacent log file because detached stdout may be unavailable. Do not log credentials or environment contents.
5. On a failure before replacement, leave the target unchanged and restart it if this transaction stopped it. On a failure after replacement/start, stop only this test/update service if needed, atomically restore the backup, and restart the old version. Preserve candidate and diagnostic files on failure. Report rollback errors explicitly rather than claiming the service is healthy.
6. Delete the candidate only after confirmed success. The worker's own running image cannot be assumed deletable. Launch the installed executable as a second native `-b64exec` cleanup role with an explicit success-only request; let it wait for the worker PID's exit, then delete the candidate and backup/staging leftovers. Do not use cmd, ping, delayed delete at reboot, or unconditional startup deletion. Bound the wait and preserve a diagnostic log if cleanup fails. Keep the old startup cleanup for POSIX/console paths, but prevent Windows service startup from deleting failure evidence or racing this cleanup role.

A second short-lived cleanup role is necessary for the loaded-image constraint, not a general background updater service. Do not delete arbitrary paths supplied by a marker: pass exact trusted update paths from this transaction, ensure they differ from the installed executable, and constrain cleanup to the selected service's directory. No broad directory removal.

**Verify**: after embedding and building in Step 3, run the JS regression's `-Case Unit` through its wrapper → exit 0. Unit cases must check argv round-trips (spaces, `&`, `%`, `!`, Unicode, quotes, trailing backslashes), NUL rejection, stage/rename/start errors, bounded timers, exactly-once handle cleanup, and no cleanup on failure. These are deterministic assertions, not a substitute for the native gate.

### Step 3: Switch the C service branch and embed the module

Replace only the service-mode shell block with a protected Duktape call to the shared `start` entry. Save/restore the Duktape stack top, check the result, free the allocated update path according to surrounding ownership, and preserve existing update logging. Remove obsolete wide buffers, windir lookup, cmd command construction, `_wexecve`, and the legacy base64 literal from this branch. Keep SHA384 validation and unzip continuation unchanged.

Use the existing embedding tool. First build a bootstrap agent if needed. Expand the current embedded set into an ignored temporary directory so required built-ins are preserved. Copy the new module into that expanded directory, then call the exported shrink API with `expandedPath`, `filePath`, and `modulesPath`. Example, run from the disposable worktree:

```javascript
require('code-utils').expand({ filePath: 'microscript/ILibDuktape_Polyfills.c', expandedPath: 'modules_expanded' });
// Copy modules/windows-service-update.js to modules_expanded/windows-service-update.js before shrink.
require('code-utils').shrink({ expandedPath: 'modules_expanded', filePath: 'microscript/ILibDuktape_Polyfills.c', modulesPath: 'modules' });
process._exit(0);
```

Pass each script through `./meshagent_x86-64 -exec "..."`, then rebuild. Do not commit the expanded temporary directory. Include the merged dependency module versions when re-embedding, not stale expanded copies. Keep generated changes restricted to intentional module source changes.

**Verify**: `make linux ARCHID=6` → exit 0. `./meshagent_x86-64 -exec "if(typeof require('windows-service-update').start!=='function'){throw 'missing start';} process._exit(0);"` → exit 0. `git diff --check` → exit 0. Search the Windows service branch: no `cmd.exe`, `net stop`, `copy`, `erase`, `_wexecve`, or legacy base64 literal remains there; other updater modes are unchanged.

### Step 4: Build on Windows and run isolated integration cases

Commit, transfer the incremental bundle, and run the serial build wrapper and `-info`. Create a PowerShell test runner accepting `-Root`, `-Case` (`All` or `Unit`), and paths for two actual builds. It must install only `ma-031-MeshTest` using the built executable's service-manager install API or its existing service installer interface; preserve the configured service name and target path in the fixture. Use `service-manager`/SCM for stop/start/delete and dispose all service objects. The runner owns and removes only its test service, temp files, and slug-prefixed logs/tasks.

Use this concrete installation shape in the JS fixture, executing it with the first build. It follows the installer options quoted above and installs only inside the ma-031 worktree:

```javascript
var manager = require('service-manager').manager;
manager.installService({
    name: 'ma-031-MeshTest',
    displayName: 'ma-031-MeshTest',
    target: 'MeshService64',
    servicePath: process.execPath,
    installPath: 'C:\\build\\ma-031\\service',
    startType: 'DEMAND_START',
    failureRestart: 0,
    parameters: ['--meshServiceName="ma-031-MeshTest"']
});
var service = manager.getService('ma-031-MeshTest');
service.start();
service.close();
```

The runner must fail if that service already exists; it must not overwrite an unknown installation. In cleanup, stop this service, await STOPPED, close the service object, and call `manager.uninstallService('ma-031-MeshTest')` from the build executable outside the installed service directory. Confirm `sc.exe query ma-031-MeshTest` reports error 1060 afterward. Do not enable `force` to bypass installation ACL safety checks.

Create two distinct real builds (both with this fix embedded) and record SHA256 hashes with `Get-FileHash`. Do not use an unchanged copy and call it a new version. A controlled build-version change in the disposable build only is sufficient; do not commit that test-only version change.

Stage the second build as `<dir>\MeshService64.update`, as the requested explicit-path test. Invoke `start('ma-031-MeshTest', updatePath, installedPath)` from the shared JS regression through `-exec`. Also test the production-derived suffix: source uses `MeshService64.update.exe`, not `.update`; do not change the server suffix merely to satisfy the explicit-path fixture. The fixture must wait for `LISTENING`-style readiness only where applicable; for this service test wait for SCM RUNNING and record its PID before launching.

Record `@(Get-Process cmd -ErrorAction SilentlyContinue).Count` immediately before, repeatedly during, and after the update. Assert unchanged count in a quiet test window. Additionally use a short-lived `Win32_ProcessStartTrace` watcher to detect transient `cmd.exe` descendants; count equality alone can miss short-lived shells. Start the existing .cmd wrapper before taking the baseline, so the wrapper itself is not mistaken for a helper. Scope descendant checks to the test launcher/service/updater PID tree. If unrelated VM activity changes the global count, report contamination and repeat in an isolated window; do not kill other users' shells.

**Verify**: run the integration command in the table → exit 0, installed service RUNNING with the second build's hash, update candidate gone within the bounded cleanup deadline, no shell child, old PID exited, test service uninstalled in `finally`.

## Test plan

Create `test/windows/service-self-update.ps1` and `test/windows/service-self-update.js`; the production entry under test is the shared module `start` called by C. Follow 028's native spawn and bounded polling patterns quoted above. New assertions:

- Positive replacement with `.update`, plus production `.update.exe` suffix; distinct old/new hashes; RUNNING and new PID; candidate removed after success.
- Paths with spaces, `&`, `%`, `!`, and Unicode remain literal; no extra process or sentinel file is created.
- Candidate unreadable before launch: apply a deny-read ACL for the actual updater token to the candidate only, verify a read fails under that token, and call the production entry. Restore ACL in `finally`. Service remains RUNNING, same old hash, candidate retained. Do not deny access to the service directory or old executable.
- Locked destination/failed rename: old binary retained and restarted; update retained; no partial target.
- SCM start failure after replacement: backup restored, old service restarted if SCM permits; otherwise explicit rollback failure with both artifacts retained.
- Parent exits after spawn: worker survives and completes; no child-process finalizer kills it.
- Loaded-image cleanup: update remains while worker runs and disappears only after success and worker exit.
- Repeated invocation while one transaction is active fails explicitly, without concurrent stop/rename or deletion. Use ownership of the same staging transaction, not a generic retry framework.
- Build/smoke on Windows plus Linux regression build. `make test` (plan 001, if present in the merged baseline) does not execute Duktape or Windows SCM; never claim it covers this change.

No live MeshCentral server, desktop, or debugger is needed. If live service execution is unavailable, complete builds and deterministic tests and report **build-verified**, with integration cases explicitly unrun; do not mark runtime acceptance DONE.

## Done criteria

- [ ] Required 022, 013, and 028 commits are ancestors of the implementation branch.
- [ ] Windows service update branch contains no shell construction or opaque worker base64 literal.
- [ ] Shared launcher is used both by the hash-validated C update path and `-exec` tests.
- [ ] Windows Release x64 serial build exits 0; `MeshService64.exe -info` exits 0.
- [ ] Linux build exits 0 and embedded module `start` exists.
- [ ] Positive test proves RUNNING/new hash/no candidate/no cmd child.
- [ ] Unreadable candidate test proves RUNNING/old hash/candidate retained.
- [ ] Failure and loaded-image cleanup tests pass; logs identify each state and failure.
- [ ] `git diff --check` passes; `git diff --name-only <merged-prerequisite-HEAD>..HEAD` contains only Scope files.
- [ ] Test service and slug-owned transient processes are removed; no unrelated VM resources changed.
- [ ] This plan records results; index row is updated by its owner. Build-only evidence is not recorded as full runtime completion.

## STOP conditions

Stop and report back, without inventing a fallback, if:

- Required branch revisions cannot be obtained, or prerequisite merge conflicts alter update/authentication semantics beyond this scope.
- In-scope source differs from the quoted baseline in ways not explained by the required merges.
- The candidate cannot execute its embedded helper module, or the runtime cannot create a detached native helper that survives parent shutdown.
- The staged same-volume `MoveFileExW` contract or loaded-image cleanup protocol cannot preserve the old binary on the tested failure paths.
- The service executable cannot be reliably matched to the requested target, or testing would require altering a non-ma-031 service.
- A gate fails twice after a reasonable fix, or the fix requires another source file outside Scope.

A missing debugger, interactive desktop, or live server is **not** a STOP condition: report as **build-verified** and name unrun runtime checks. Do not silently replace the requested integration test with a mock.

## Maintenance notes

Review the transactional ordering, PID lifetime, cleanup ownership, and distinction between successful start request and observed RUNNING. Re-embed `modules/*.js` into `microscript/ILibDuktape_Polyfills.c` before PR; readable JS is the source of truth, generated C is not hand-edited. Future changes to argv quoting must remain compatible with 022; raw command mode must never reach this launcher. Keep 013's same-volume rename semantics and 028's timer/handle lifecycle. The unrelated shell-based uninstall helper in 028 is not changed here. Planning performed source reads and local payload decoding only; no build, install, service change, or runtime repro was performed.
