# Plan 025: Use machine-owned proxy settings for SYSTEM and explicit WPAD opt-in

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/proxy-helper.js meshcore/agentcore.c microscript/ILibDuktape_ScriptContainer.c microscript/ILibDuktape_Polyfills.c modules/embedded.info test/windows-025.js test/windows-025.ps1 plans/025-system-proxy-source-and-wpad.md plans/README.md`
> If an in-scope file changed, compare the Current state excerpts against live code. Stop on an unexplained mismatch; expected prerequisite changes must be reconciled, not overwritten.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: MED
- **Depends on**: none; preserve 014 proxy credential redaction
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

SYSTEM currently discovers a user hive and trusts its writable proxy values. A local user can redirect or deny service traffic even though TLS pinning may still protect content. Use administrator-controlled machine sources, preserve explicit WebProxy precedence, and prevent PAC errors from becoming printf formats.

## Current state

- `modules/proxy-helper.js:455-460` tests session id zero and reads `_InstalledBy` under hard-coded `SYSTEM\CurrentControlSet\Services\Mesh Agent`. `:467` falls back to console username; `:472-478` chooses the first plausible Users subkey. Session zero is not proof of the SYSTEM SID.
- `:496` reads `ProxyOverride` from HKEY.Users. `:572-575` reads `ProxyEnable` and `ProxyServer` from the selected user's Internet Settings.
- `:594,603` resolves wpad and requests `require('http').get('http://' + wpadip[0] + '/wpad.dat')`. `:607` checks `img.headers['Content-Type'] == 'application/x-ns-proxy-autoconfig'`.
- Important correction to the lead: WPAD already has a gate. `:592` says `if (!this.enabled) { ret.resolve(null); return (ret); }`; `:671-682` reads `_MSH().autoproxy` or `--autoproxy` and returns `(domain == 1 || domain == '"1"')`, translating dotted domains to 1. Preserve explicit domain opt-in, but test default/disabled paths and prevent user-derived enablement.
- `modules/util-service-check.js:46-53` gets a service and checks `s.isMe()` before returning its actual name; fallback repeats PID checks at `:98-102`. Reuse this helper, not a display name or hard-coded service name.
- `meshcore/agentcore.c:4215` prefers stored WebProxy over MeshAgent_GetSystemProxy. However, `:4090-4102` starts autoproxy earlier, and `:4048` caches its result as `WebProxy`: `ILibSimpleDataStore_Cached(agent->masterDb, "WebProxy", 8, autoproxy_setup, len + 1);`. The precedence guarantee therefore needs protection before PAC discovery and callback caching, not only in getProxy.
- `microscript/ILibDuktape_ScriptContainer.c:2729-2734` interpolates URL/address into `FindProxyForURL('%s', '%s');` and handles errors with:
  ```c
  sprintf_s(ILibScratchPad, sizeof(ILibScratchPad), (char*)duk_safe_to_string(ex, -1));
  ```
  At `:2770` the correct nearby pattern is `sprintf_s(ILibScratchPad, sizeof(ILibScratchPad), "%s", err);`.
- The native PAC exception is confirmed as an unsafe format argument; actual hostile PAC reachability was not executed during planning. TLS bypass is not claimed.

Common build evidence: `meshservice/MeshService-2022.vcxproj:105` sets `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`; lines 137–139 set Release x64 `<TargetName>MeshService64</TargetName>`. The binary is therefore `Release\MeshService64.exe`, not MeshAgent.exe. Windows uses VS 2022 Build Tools v143. The disposable Windows 11 IoT x64 VM has SSH with a `cmd.exe` default shell. Planning inspected source only; no build or runtime result is claimed.

Conventions: C uses gnu99 on Linux, tabs and Allman braces, exemplified by `microstack/ILibProcessPipe.c:492-503`. Modules run in Duktape, not Node: ES5 syntax and flat `require('name')`. Existing test style is standalone scripts: `test/leaktest.js:17-20` uses `var duplex = require('stream').Duplex;` and `var promise = require('promise');`; lines 59–63 show Windows `_GenericMarshal` setup. Use explicit assertions and a nonzero failure exit in the new regression script. Linux plan 001's ASan/native harness cannot exercise WIN32-only branches; do not claim it can.

## Commands you will need

Run host commands from the isolated repository root. Substitute `<worktree>` only in sync commands.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | exit 0 |
| Sync VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/025-system-proxy-source-and-wpad/` | exit 0; replace `<worktree>` with this isolated worktree's absolute path |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/025-system-proxy-source-and-wpad` | use only if rsync absent; destination must be fresh, not nested/stale |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\025-system-proxy-source-and-wpad && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\025-system-proxy-source-and-wpad\Release\MeshService64.exe -info"` | agent info, exit 0 |
| Regression suite | `ssh agente@100.75.113.61 "cd /d C:\build\025-system-proxy-source-and-wpad && Release\MeshService64.exe test\windows-025.js"` | `PASS 025`, exit 0 |


## Scope

**In scope** (only these paths may change):
- `modules/proxy-helper.js`
- `meshcore/agentcore.c`
- `microscript/ILibDuktape_ScriptContainer.c`
- `microscript/ILibDuktape_Polyfills.c`
- `modules/embedded.info`
- `test/windows-025.js`
- `test/windows-025.ps1`
- `plans/025-system-proxy-source-and-wpad.md` — record execution evidence and behavior changes.
- `plans/README.md` — status only, unless reviewer owns it.

**Out of scope**: unrelated cleanups, dependencies, POSIX behavior except explicitly named shared serialization, and changes already owned by plans 002, 004, 005, 008, 011, 012, 013 and 014. Preserve those branches' fixes. No server integration is required for the standalone VM checks.

## Git workflow

- Work from an isolated worktree after resolving prerequisites; branch `advisor/025-system-proxy-source-and-wpad`.
- Commit coherent changes with `<area>: <summary> (#025)`, for example `windows: fix system-proxy-source-and-wpad (#025)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Define and test proxy-source precedence

Create standalone ES5 `test/windows-025.js` and a PowerShell orchestration fixture `test/windows-025.ps1`. Implement stage selectors identity, sources, pac and system. Define the behavior in this plan: explicit administrator-managed WebProxy wins; SYSTEM then uses machine policy/static proxy settings or WinHTTP defaults; no user hive fallback; WPAD runs only on explicit machine configuration/command-line opt-in when no explicit WebProxy exists. Non-SYSTEM interactive processes may use their own HKCU, never an arbitrary user's hive. Other service accounts must not borrow the console user's hive either.

Identify SYSTEM by process-token owner SID S-1-5-18 through existing user-sessions/marshal facilities, not tsid alone or a localized account name. Reuse util-service-check for running service identity where a service-specific lookup remains necessary. If a SYSTEM scheduled test is not a service, it must still use machine-only sources; a null service name must never trigger HKCU fallback.

**Verify**: `node -c test/windows-025.js` exits 0; VM runner `identity` prints `PASS identity` for SYSTEM, interactive user, custom service name and null service name.

### Step 2: Read only machine settings for SYSTEM

Replace windows_getUserRegistryKey's service fallback chain. Factor source selection so windows_getProxy and windows_proxyCheck use the same chosen source and bypass list. Honor HKLM policy `Software\Policies\Microsoft\Windows\CurrentVersion\Internet Settings\ProxySettingsPerUser`: when set to 0, read ProxyEnable/ProxyServer/ProxyOverride from HKLM `Software\Microsoft\Windows\CurrentVersion\Internet Settings`, never from HKU. Otherwise use WinHttpGetDefaultProxyConfiguration through `_GenericMarshal` and winhttp.dll for SYSTEM/service execution. A missing policy is not permission to read HKCU as SYSTEM.

Marshal WINHTTP_PROXY_INFO with pointer-size-correct offsets (DWORD access type at 0; pointers at 8/16 on x64, 4/8 on x86). Check BOOL return and access type. Copy proxy and bypass strings before freeing both pointers with GlobalFree, including error exits. NO_PROXY returns the existing no-proxy result, not an empty proxy URL. Reuse existing proxy-format handling; preserve protocol-specific entries and bypass semantics. Do not log credentials. Fail closed to no discovered proxy when machine API reads fail; leave explicit WebProxy untouched.

**Verify**: `node -c modules/proxy-helper.js` exits 0; VM runner `sources` prints `PASS sources` for direct, machine static proxy, bypass list, API failure, and pointer cleanup. No SYSTEM path enumerates HKU or queries the console user's settings.

### Step 3: Protect explicit configuration and PAC handling

In agentcore skip automatic discovery when a configured WebProxy exists; prevent an in-flight autoproxy callback from overwriting an explicit setting added meanwhile. Distinguish explicit persisted config from discovery cache without treating the previous discovery cache as a new explicit choice. Preserve the existing ignoreProxyFile behavior; document its interaction in the test cases. Do not modify TLS trust/pinning.

In proxy-helper retain opt-in via `_MSH().autoproxy`/CLI, default disabled. Normalize accepted opt-in values explicitly (1/true and a nonempty domain); 0/false/absent must cause no DNS query or HTTP request. Preserve documented quoted legacy values only if a fixture proves they occur. Never source opt-in from HKCU. Move the early disabled return before `global-tunnel.end()` so a disabled discovery attempt cannot disable an explicitly configured tunnel. Match response header names case-insensitively and compare the media type case-insensitively after trimming optional parameters.

Use `"%s"` with the explicit error argument at ScriptContainer:2732. Replace source assembly for FindProxyForURL with duk_get_global_string, duk_push_string for URL/address and duk_pcall; likewise avoid injecting fqdn into executable source for myIpAddress. Keep existing PAC result parsing. An exception containing percent conversions must remain literal text and must not crash.

**Verify**: VM runner `pac` prints `PASS pac`: no network activity while disabled, explicit WebProxy never overwritten, lowercase/mixed-case Content-Type with charset accepted, URL apostrophes treated as data, and a PAC throwing `%s %n %08x` returns a literal error without a crash.

### Step 4: Run a real SYSTEM source-isolation test

Implement `test/windows-025.ps1` with parameters `-Root` and `-Mode Setup|Check|Cleanup`. Setup must snapshot whether each HKCU Internet Settings value exists, its type and value, then set only ProxyEnable=1, ProxyServer=`127.0.0.1:9` and a distinctive ProxyOverride. Do not print original values, which may contain credentials. Store the snapshot in a restricted temporary file. The test JS `system` stage asserts the owner SID, catches the module's no-proxy result, fails if it receives the sentinel user proxy/bypass, and writes only sanitized PASS/FAIL to a fixed test-result file. If the machine already uses the sentinel endpoint, stop and choose a distinct test sentinel in both fixtures.

After sync/build, execute the following on the VM through SSH (commands shown for its cmd.exe shell):

```cmd
powershell.exe -NoProfile -File C:\build\025-system-proxy-source-and-wpad\test\windows-025.ps1 -Root C:\build\025-system-proxy-source-and-wpad -Mode Setup
schtasks /Create /TN MeshProxySource025 /SC ONCE /ST 23:59 /RU SYSTEM /RL HIGHEST /TR "C:\build\025-system-proxy-source-and-wpad\Release\MeshService64.exe C:\build\025-system-proxy-source-and-wpad\test\windows-025.js system" /F
schtasks /Run /TN MeshProxySource025
powershell.exe -NoProfile -File C:\build\025-system-proxy-source-and-wpad\test\windows-025.ps1 -Root C:\build\025-system-proxy-source-and-wpad -Mode Check
schtasks /Delete /TN MeshProxySource025 /F
powershell.exe -NoProfile -File C:\build\025-system-proxy-source-and-wpad\test\windows-025.ps1 -Root C:\build\025-system-proxy-source-and-wpad -Mode Cleanup
```

Before /Create, Setup must reject an existing MeshProxySource025 task; never overwrite a preexisting task despite /F. Check polls the sanitized result for at most 30 seconds, validates task completion, and exits nonzero on timeout/failure. Run task deletion and Cleanup in a finally block even if Check fails. Cleanup restores exact value presence/types and removes the restricted snapshot/result files. Expected SYSTEM SID asserted, `PASS SYSTEM_SOURCE`, no sentinel taken from HKCU, exit 0. Also run an interactive-user case to prove its own HKCU still works while the snapshot is installed.

**Verify**: Check exits 0; Cleanup exits 0; `schtasks /Query /TN MeshProxySource025` reports no task. No registry data outside the saved fixture values changes.

### Step 5: Embed and finish both platform gates

Re-embed changed modules, preserving all existing embedded basenames. `modules/code-utils.js:168-178` reads the existing generated body; `:325-333` exposes `shrink`; `:363-366` writes the C blob and embedded manifest. Use a clean ignored staging directory: with a working agent run `./meshagent -exec "require('code-utils').expand({expandedPath:'modules_expanded'})"`, overwrite only changed basenames there from `modules/`, then run `./meshagent -exec "require('code-utils').shrink({expandedPath:'modules_expanded'})"`. Do not use timestamp-based `update` as proof that changes were copied. The generated `microscript/ILibDuktape_Polyfills.c` and `modules/embedded.info` are in scope. Rebuild afterward. If `./meshagent` or the code-utils module is unavailable, stop rather than hand-editing compressed blobs.

**Verify**: full VM runner prints `PASS 025`; the SYSTEM scheduled check passes; Linux build, Windows msbuild and -info gates all pass.

## Test plan

Use test/windows-025.js for injected native return cases, source-selection assertions and a local HTTP PAC fixture with request counters. Test all header casings and media-type parameters, discovery disabled, opt-in domain, PAC exception formatting, explicit WebProxy added before and during discovery, ignoreProxyFile, WinHTTP DIRECT/named proxy, machine bypass consistency and x64 structure layout. Use the separate PowerShell task wrapper for the real SYSTEM/HKCU isolation case. Assertions must not print proxy URLs or original registry values; compare booleans and sanitized source labels. Tests must fail if they run only as agente instead of SYSTEM. Restore HKCU exactly and remove the task in finally; never alter production machine proxy policy as part of this test.

## Done criteria

- [ ] Every step's verification passes, including `PASS 025` and nonzero exits for deliberately failed assertions.
- [ ] Linux build exits 0.
- [ ] VM `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo` exits 0 with `0 Error(s)`.
- [ ] VM `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] All relevant module changes are re-embedded before the final Windows build and PR.
- [ ] `git diff --name-only` contains only Scope paths; temporary VM tasks, rules and services are removed.
- [ ] This plan records executed commands/results and behavior changes; index status is updated by its designated owner.
- [ ] Never mark DONE without the actual Windows VM build gate passing.

## STOP conditions

Stop and report if excerpts drift unexpectedly, a verification fails twice after a reasonable fix, or changes require an out-of-scope path. Also stop if:

- Token SID cannot be determined reliably; do not infer SYSTEM from session id or name.
- WinHTTP structures or GlobalFree ownership differ from the marshaling assumptions; stop before dereferencing/freeing pointers.
- Configured WebProxy cannot be distinguished from the discovered cache without changing persistent data semantics; report the required narrow design change before migration.
- A fleet relies on borrowing a logged-in user's proxy as SYSTEM; report the deliberate behavior change, not a silent fallback.
- Task name already exists, original registry values cannot be restored, or SYSTEM execution/result provenance cannot be proved.
- No accepted opt-in syntax is documented or recoverable from callers; retain known forms and stop before inventing a conflicting setting.

## Maintenance notes

Re-embed proxy-helper and preserve plan 014 credential redaction. WPAD is already opt-in in the inspected JS; this plan strengthens and tests that boundary, not claims it was unconditionally enabled. Record source precedence and removal of user-hive fallback as operator-visible behavior changes. HTTP WPAD remains a network trust risk when explicitly enabled; this plan does not claim PAC authenticity or replace enterprise proxy policy.
