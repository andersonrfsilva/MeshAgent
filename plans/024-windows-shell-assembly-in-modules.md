# Plan 024: Keep Windows command data out of executable source

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/file-search.js modules/notifybar-desktop.js modules/identifiers.js modules/task-scheduler.js modules/desktop-lock.js modules/child-container.js modules/win-userconsent.js modules/toaster.js meshcore/agentcore.c microscript/ILibDuktape_Polyfills.c modules/embedded.info test/windows-024.js plans/024-windows-shell-assembly-in-modules.md plans/README.md`
> If an in-scope file changed, compare the Current state excerpts against live code. Stop on an unexplained mismatch; expected prerequisite changes must be reconciled, not overwritten.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: LOW
- **Depends on**: 022 argv contract; reconcile 009 toast, 013 self-update and 014 IPC fixes without duplicating them
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Unescaped paths and titles become PowerShell, cmd or JavaScript source, often under SYSTEM. Normal apostrophes and spaces already break behavior. Inventory also exposes disk recovery passwords by default; keep those secrets out unless explicitly requested.

## Current state

- `modules/file-search.js:65` starts system PowerShell; `:71` assembles `Get-ChildItem -Path ` plus root and criteria without literal quoting. At `:44-45`, `var last = this.str.trim();` is followed by `emit('result', lines.shift())`, but lines is local to a different data callback (`:56`).
- `modules/notifybar-desktop.js:219` concatenates `title` between single quotes in the JS script; `:225` launches it with `{ type: 1, uid: tsid }`. Linux repeats this at `:485`: `Buffer.from("require('notifybar-desktop')('" + title + "').on('close', function(){process.exit();});")`.
- `modules/identifiers.js:491`: `execFile(...cmd.exe, ['cmd', '/c', 'manage-bde -protectors -get ', tokens[0].split('"')[1], ' -Type recoverypassword'], {})`. `:504` reads `lines[x + 1].trim()` before checking bounds. `:515`: `ret[key].recoveryPassword = (foundMarkedLine ? password : '');`. The function is exported as volumes_promise at `:997`.
- `modules/task-scheduler.js:73,81` inserts action/argString into XML without escaping. `:102-104` writes unquoted `SCHTASKS /DELETE /TN `, `/CREATE ... /XML ` and `erase ` into cmd stdin. `:116-117` embeds action, argString and name inside double-quoted PowerShell literals. `:142-168` combines flags and values and uses `/TR "net start ..."`.
- `modules/desktop-lock.js:25`: `execFile(...cmd.exe, ['/c', 'RunDll32.exe user32.dll,LockWorkStation'], { type: require('user-sessions').isRoot()?1:undefined })` preserves a user-session launch but searches an unqualified executable.
- `modules/child-container.js:162-175` builds `/C SCHTASKS /CREATE ...`, appends unquoted `/RU ` + options.user and invokes RUN/DELETE via cmd stdin. Fixed MeshUserTask is reused. Preserve plan 014 token/framing semantics while replacing only this shell/task path.
- `modules/win-userconsent.js:246` invokes `['/C START ' + this.linkText.url]` through cmd.exe.
- `meshcore/agentcore.c:2915` builds `L"/C net stop \"%s\" & \"%s\" -b64exec %s \"%s\" & copy \"%s\" \"%s\" & net start \"%s\" & erase \"%s\""`; `:2921` uses `_wexecve(cmd, (WCHAR*[]) { L"cmd", parms, NULL }, NULL);`. This is residual Windows shell orchestration, not the already-fixed rename/PE/POSIX update logic in 013.
- `modules/toaster.js:76-80` creates `_title`/`_caption` then copies every `process.env` key. `:95` sets SpawnTypes.USER. At `:116` the Register-ObjectEvent write lacks a newline before ShowBalloonTip at `:117`.
- Runtime exposure of file-search outside this repository is unconfirmed; source injection is confirmed. Do not claim a demonstrated remote exploit.

Common build evidence: `meshservice/MeshService-2022.vcxproj:105` sets `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`; lines 137–139 set Release x64 `<TargetName>MeshService64</TargetName>`. The binary is therefore `Release\MeshService64.exe`, not MeshAgent.exe. Windows uses VS 2022 Build Tools v143. The disposable Windows 11 IoT x64 VM has SSH with a `cmd.exe` default shell. Planning inspected source only; no build or runtime result is claimed.

Conventions: C uses gnu99 on Linux, tabs and Allman braces, exemplified by `microstack/ILibProcessPipe.c:492-503`. Modules run in Duktape, not Node: ES5 syntax and flat `require('name')`. Existing test style is standalone scripts: `test/leaktest.js:17-20` uses `var duplex = require('stream').Duplex;` and `var promise = require('promise');`; lines 59–63 show Windows `_GenericMarshal` setup. Use explicit assertions and a nonzero failure exit in the new regression script. Linux plan 001's ASan/native harness cannot exercise WIN32-only branches; do not claim it can.

## Commands you will need

Run host commands from the isolated repository root. Substitute `<worktree>` only in sync commands.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | exit 0 |
| Sync VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/024-windows-shell-assembly-in-modules/` | exit 0; replace `<worktree>` with this isolated worktree's absolute path |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/024-windows-shell-assembly-in-modules` | use only if rsync absent; destination must be fresh, not nested/stale |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\024-windows-shell-assembly-in-modules && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\024-windows-shell-assembly-in-modules\Release\MeshService64.exe -info"` | agent info, exit 0 |
| Regression suite | `ssh agente@100.75.113.61 "cd /d C:\build\024-windows-shell-assembly-in-modules && Release\MeshService64.exe test\windows-024.js"` | `PASS 024`, exit 0 |


## Scope

**In scope** (only these paths may change):
- `modules/file-search.js`
- `modules/notifybar-desktop.js`
- `modules/identifiers.js`
- `modules/task-scheduler.js`
- `modules/desktop-lock.js`
- `modules/child-container.js`
- `modules/win-userconsent.js`
- `modules/toaster.js`
- `meshcore/agentcore.c`
- `microscript/ILibDuktape_Polyfills.c`
- `modules/embedded.info`
- `test/windows-024.js`
- `plans/024-windows-shell-assembly-in-modules.md` — record execution evidence and behavior changes.
- `plans/README.md` — status only, unless reviewer owns it.

**Out of scope**: unrelated cleanups, dependencies, POSIX behavior except explicitly named shared serialization, and changes already owned by plans 002, 004, 005, 008, 011, 012, 013 and 014. Preserve those branches' fixes. No server integration is required for the standalone VM checks.

## Git workflow

- Work from an isolated worktree after resolving prerequisites; branch `advisor/024-windows-shell-assembly-in-modules`.
- Commit coherent changes with `<area>: <summary> (#024)`, for example `windows: fix windows-shell-assembly-in-modules (#024)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Make search and notification text literal

Use a local single-quoted PowerShell literal encoder (`'` doubled inside the literal), then UTF-16LE base64 for -EncodedCommand with -NoProfile and -NonInteractive. Encoding alone is not escaping: encode root, each criteria string and pipe name first. Use Get-ChildItem -LiteralPath for root and an array of literal -Include patterns; keep wildcard semantics only for criteria. Preserve result/end events and cancellation. Emit `last`, not undefined lines, on trailing output. Ensure child errors terminate/reject and close the temporary listener instead of leaving the test hanging.

Use JSON.stringify(title) at both notifybar script-assembly sites, without adding surrounding single quotes. Preserve options serialization and process/session behavior.

**Verify**: `node -c modules/file-search.js && node -c modules/notifybar-desktop.js` exits 0; VM regression stage `search` prints `PASS search`, including the apostrophe directory below.

### Step 2: Remove shells from native utility and task launches

Use fully qualified System32 executable paths and literal argv arrays under plan 022's contract. In identifiers, call manage-bde.exe directly, only inside an explicit `windows_volumes(options)` opt-in `options.includeRecoveryPassword === true`. With no argument or false, do not run a recovery-password query and do not include recoveryPassword in the returned object. Keep ordinary volume/protection information. Bounds-check x+1 before accessing it. Do not log, cache or snapshot actual recovery secrets; test with a fake fixture string.

In task-scheduler replace cmd scripts with direct schtasks.exe invocations, one argv entry per switch/value. XML-escape action and arguments (`&`, `<`, `>`, quotes); write the completed XML synchronously before /CREATE /F, and remove it only afterward. Never delete an existing task before a successful replacement. For PowerShell-specific scheduling, use encoded commands with single-quoted literals. Build /TR as a Windows command line for a fully qualified executable, not a cmd command; quote the inner action according to Windows parsing rules separately from schtasks argv encoding.

For child-container's fallback use schtasks.exe directly, a unique task name shared by CREATE/RUN/DELETE for that operation, and check each exit. Preserve task identity and cleanup across failures without touching authentication. For desktop-lock retain the user-session process launch, but launch fully qualified rundll32.exe with literal `user32.dll,LockWorkStation` argv; do not call LockWorkStation in session 0.

**Verify**: `node -c modules/identifiers.js && node -c modules/task-scheduler.js && node -c modules/child-container.js && node -c modules/desktop-lock.js` exits 0; VM regression stage `commands` prints `PASS commands` for argv fixtures, task names with spaces/metacharacters, and default secret omission.

### Step 3: Open links natively and isolate toast environment

In win-userconsent marshal shell32!ShellExecuteW, use verb open and a wide URL pointer, NULL parameters/directory and SW_SHOWNORMAL. Allow only valid http/https URLs for consent links; reject other schemes without invoking the shell. Treat return values <=32 as failure. Remove the child stdout/waitExit path; preserve user-session execution.

In toaster remove blanket copying of process.env. Pass only `_title`, `_caption` and the minimum Windows bootstrap values required for the fully qualified PowerShell process (SystemRoot/windir; test any additional required key explicitly). Never pass a service credential variable. Add CRLF after Register-ObjectEvent. Preserve the current session and rejection logic.

**Verify**: `node -c modules/win-userconsent.js && node -c modules/toaster.js` exits 0; VM runner `ui` prints `PASS ui` for ShellExecute arguments/error returns and a sentinel service-environment variable absent from the user child. Live toast display requires a logged-in desktop; record that evidence separately.

### Step 4: Remove only residual Windows updater shell orchestration

In agentcore's Windows service update branch, replace the cmd chain with a detached updater helper launched from the update executable with literal argv and no shell. The helper must outlive the old service, stop the exact service through SCM, wait for stop with a bounded timeout, perform replacement using plan 013's existing safe replacement behavior, start the service, and clean its own staged image only after success. Preserve the old installed executable on any failure and leave a diagnostic; never restart after a failed replacement while claiming success. Reuse the existing update helper if the prerequisite provides it; do not invent a second update protocol. Parent must not wait for its own stopped service from inside that service. Service name and paths are data, including `%`, `&`, spaces and apostrophes.

**Verify**: VM regression stage `update` prints `PASS update`: a disposable test service installed under a path containing spaces and `%` updates once, a forced stop/copy failure retains its old binary, and the test uninstalls the service afterward. If reuse requires an out-of-scope helper file, STOP and name that file before implementation.

### Step 5: Re-embed and run final gates

Re-embed changed modules, preserving all existing embedded basenames. `modules/code-utils.js:168-178` reads the existing generated body; `:325-333` exposes `shrink`; `:363-366` writes the C blob and embedded manifest. Use a clean ignored staging directory: with a working agent run `./meshagent -exec "require('code-utils').expand({expandedPath:'modules_expanded'})"`, overwrite only changed basenames there from `modules/`, then run `./meshagent -exec "require('code-utils').shrink({expandedPath:'modules_expanded'})"`. Do not use timestamp-based `update` as proof that changes were copied. The generated `microscript/ILibDuktape_Polyfills.c` and `modules/embedded.info` are in scope. Rebuild afterward. If `./meshagent` or the code-utils module is unavailable, stop rather than hand-editing compressed blobs.

Create a disposable VM fixture directory from PowerShell: `New-Item -ItemType Directory -Force "C:\build\Mesh Search O'Brien"; Set-Content -LiteralPath "C:\build\Mesh Search O'Brien\needle.txt" -Value test`. From the VM worktree execute:

```cmd
Release\MeshService64.exe -exec "var seen=[];var p=require('file-search').find("C:\\build\\Mesh Search O'Brien",'*.txt');p.on('result',function(x){seen.push(x);});p.then(function(){console.log(JSON.stringify(seen));process.exit(seen.length===1&&seen[0].indexOf('needle.txt')>=0?0:1);},function(e){console.log(e);process.exit(1);});"
```

Expected exactly the needle.txt path, no script error and exit 0. The regression script adds malicious-looking criteria and confirms no marker file is executed. Delete only the fixture directory afterward.

**Verify**: full VM runner prints `PASS 024`; every changed module passes `node -c`; all Commands table build/smoke gates pass.

## Test plan

Create `test/windows-024.js` with search/commands/ui/update stages and assertion failure exit 1. Include empty/spaced/apostrophe/quote/ampersand/percent/newline/Unicode data; test serialized scripts as data, not by executing malicious commands. A harmless marker file must remain absent for injection-shaped search inputs. Test search output without a trailing newline. Stub native boundaries for generated argv/COM failures, but also execute real search and disposable scheduled task round-trips on the VM. Stub recovery-password output so no real recovery secret appears in logs. Verify default inventory has no recoveryPassword and explicit true is the only permitted inclusion. Test toast child environment and JSON titles. The self-update test must install/uninstall only a uniquely named disposable service and verify the installed binary hash before/after failure and success.

## Done criteria

- [ ] Every step's verification passes, including `PASS 024` and nonzero exits for deliberately failed assertions.
- [ ] Linux build exits 0.
- [ ] VM `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo` exits 0 with `0 Error(s)`.
- [ ] VM `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] All relevant module changes are re-embedded before the final Windows build and PR.
- [ ] `git diff --name-only` contains only Scope paths; temporary VM tasks, rules and services are removed.
- [ ] This plan records executed commands/results and behavior changes; index status is updated by its designated owner.
- [ ] Never mark DONE without the actual Windows VM build gate passing.

## STOP conditions

Stop and report if excerpts drift unexpectedly, a verification fails twice after a reasonable fix, or changes require an out-of-scope path. Also stop if:

- Plan 022 has not migrated argument semantics; do not stack another quoting layer on the old joiner.
- The native updater cannot reuse plan 013 safely within Scope; report the exact helper path needed instead of keeping cmd orchestration.
- A recovery-password consumer requires default disclosure; obtain an explicit product decision before weakening the opt-in requirement.
- A user-session desktop is unavailable for live notification/link tests; do not claim live UI passed from marshaling-only tests.
- The disposable update service remains installed or an update failure destroys its original executable.

## Maintenance notes

Re-embed every changed basename and preserve 009's POSIX toast security, 013's update durability and 014's IPC contract. Windows command-line quoting, PowerShell literal escaping, XML escaping and JSON serialization are four different boundaries; never reuse one encoder for another. Document the `includeRecoveryPassword` opt-in and its sensitivity in this plan, without secret examples. LOW is the requested risk label; Windows update orchestration still requires the real disposable-service test.
