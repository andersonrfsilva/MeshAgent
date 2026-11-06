# Plan 023: Make firewall changes explicit, precise and failure-aware

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/win-firewall.js modules/agent-installer.js microscript/ILibDuktape_Polyfills.c modules/embedded.info test/windows-023.js plans/023-win-firewall-module-fixes.md plans/README.md`
> If an in-scope file changed, compare the Current state excerpts against live code. Stop on an unexplained mismatch; expected prerequisite changes must be reconciled, not overwritten.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none
- **Category**: bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Missing arguments currently select every firewall rule. Enumeration duplicates results, deletion can target unrelated same-name rules, and failed COM setters are silently ignored. Limit mutations to explicit selections and make installer cleanup finish successfully before reporting completion.

## Current state

- `modules/win-firewall.js:559-565,574-580`: `disableFirewallRules(getFirewallRules(arg));` and `enableFirewallRules(getFirewallRules(arg));` expand missing input into all rules.
- `:626-629`: `return(removeFirewallRule(getFirewallRules(arg)));` does the same for deletion.
- `:597`: `removeFirewallRule(arg[i].DisplayName)` discards the selected rule's program identity. `:612`: `rules.funcs.Remove(rules.Deref(), GM.CreateVariable(arg, { wide: true }))` removes by name; duplicate names are ambiguous.
- `:369-370` pushes twice: `if (p.options.noResult != true) { p.arr.push(obj); }` followed by `p.arr.push(obj);`.
- `:637` validates `'outbount'`; `:638` accepts `rule.Protocol == protocolNumbers.length`. `:633` also rejects numeric zero through a truthiness test.
- `:667`: `rule.EdgeTraversalPolicy ? -1 : 0` treats the string `Block` as true. Enumeration exports `Allow`/`Block` at `:365`.
- `:663-681` repeatedly overwrites `hr`, for example `hr = newrule.funcs.put_Name(...)` and `hr = rules.funcs.Add(rules.Deref(), newrule);`; no failure reaches the caller.
- `modules/agent-installer.js:639-647` and `:947-955` remove in each `rule` event: `require('win-firewall').removeFirewallRule(r.DisplayName);`. `:956-960` reports DONE in `finally`; `:993-995` creates the replacement rule in `finally` even when cleanup rejects. `:998-1005` uses `DisplayName`, inbound UDP, all three profiles, and `EdgeTraversalPolicy: 'allow'`.
- The existing module shape is synchronous functions plus asynchronous enumeration; exports are explicit at `modules/win-firewall.js:688-698`. Preserve names and success return types.

Common build evidence: `meshservice/MeshService-2022.vcxproj:105` sets `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`; lines 137–139 set Release x64 `<TargetName>MeshService64</TargetName>`. The binary is therefore `Release\MeshService64.exe`, not MeshAgent.exe. Windows uses VS 2022 Build Tools v143. The disposable Windows 11 IoT x64 VM has SSH with a `cmd.exe` default shell. Planning inspected source only; no build or runtime result is claimed.

Conventions: C uses gnu99 on Linux, tabs and Allman braces, exemplified by `microstack/ILibProcessPipe.c:492-503`. Modules run in Duktape, not Node: ES5 syntax and flat `require('name')`. Existing test style is standalone scripts: `test/leaktest.js:17-20` uses `var duplex = require('stream').Duplex;` and `var promise = require('promise');`; lines 59–63 show Windows `_GenericMarshal` setup. Use explicit assertions and a nonzero failure exit in the new regression script. Linux plan 001's ASan/native harness cannot exercise WIN32-only branches; do not claim it can.

## Commands you will need

Run host commands from the isolated repository root. Substitute `<worktree>` only in sync commands.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | exit 0 |
| Sync VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/023-win-firewall-module-fixes/` | exit 0; replace `<worktree>` with this isolated worktree's absolute path |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/023-win-firewall-module-fixes` | use only if rsync absent; destination must be fresh, not nested/stale |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\023-win-firewall-module-fixes && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\023-win-firewall-module-fixes\Release\MeshService64.exe -info"` | agent info, exit 0 |
| Regression suite | `ssh agente@100.75.113.61 "cd /d C:\build\023-win-firewall-module-fixes && Release\MeshService64.exe test\windows-023.js"` | `PASS 023`, exit 0 |


## Scope

**In scope** (only these paths may change):
- `modules/win-firewall.js`
- `modules/agent-installer.js`
- `microscript/ILibDuktape_Polyfills.c`
- `modules/embedded.info`
- `test/windows-023.js`
- `plans/023-win-firewall-module-fixes.md` — record execution evidence and behavior changes.
- `plans/README.md` — status only, unless reviewer owns it.

**Out of scope**: unrelated cleanups, dependencies, POSIX behavior except explicitly named shared serialization, and changes already owned by plans 002, 004, 005, 008, 011, 012, 013 and 014. Preserve those branches' fixes. No server integration is required for the standalone VM checks.

## Git workflow

- Work from an isolated worktree after resolving prerequisites; branch `advisor/023-win-firewall-module-fixes`.
- Commit coherent changes with `<area>: <summary> (#023)`, for example `windows: fix win-firewall-module-fixes (#023)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Guard every mutation boundary

In win-firewall, reject undefined, null, empty string, whitespace-only string, empty array, empty object and unknown-only selector objects before enumeration or COM mutation. Accept only documented selectors that constrain selection, notably nonempty `program`, and validated rule arrays. Read-only unfiltered enumeration remains supported. A valid constrained selector matching zero rules is a harmless no-op, not permission to select all rules. Validate each array member before changing any rule. Fix outbound spelling, integer protocol bounds (`0 <= n < protocolNumbers.length`) and numeric zero acceptance. Normalize EdgeTraversalPolicy booleans and case-insensitive Allow/Block strings; reject other values.

**Verify**: `node -c modules/win-firewall.js` exits 0; VM `test\windows-023.js validation` prints `PASS validation` and confirms rule count/state unchanged for invalid inputs.

### Step 2: Make COM results and selection identity reliable

Remove the unconditional second push. `noResult:true` emits each rule once and resolves null. Check every HRESULT in the add/remove mutation sequence, including collection acquisition and setters; throw an operation-specific error before continuing after failure. Release every acquired COM interface in finally, including policy and collection, without releasing borrowed pointers twice.

Do not silently replace a selected object with its DisplayName. Preserve program plus name identity. Windows INetFwRules.Remove accepts a name, not an object: before deletion enumerate all exact-name matches and refuse an ambiguous name shared by nonselected rules. Do not loop Remove until the name disappears when another program shares it. A unique selected name remains removable; ambiguous cleanup must return an explicit error and leave unrelated rules untouched. String removal is an explicit name selector, but must also reject ambiguous duplicate names rather than guessing.

**Verify**: VM runner `enumeration` prints `PASS enumeration`: one event/result per rule, noResult resolves null, same-name/different-program removal rejects, and injected setter/Add/Remove failures reject without leaks.

### Step 3: Collect installer matches before deleting

Change both agent-installer enumeration sites to collect rule objects, wait for successful enumeration, then delete the collected selection. Preserve progress output. Do not mutate the COM collection during its enumerator callback. A timeout or partial enumeration rejects without deleting the partial list. Return a promise that settles only after removal completes. Change win_setfirewall to create the new rule only after successful cleanup, not from finally. Keep completion cleanup in finally if needed, but never print DONE or exit 0 on failure.

**Verify**: `node -c modules/agent-installer.js` exits 0; VM runner `installer` prints `PASS installer` with two matching rules removed, an unrelated rule unchanged, and failed enumeration preventing replacement creation.

### Step 4: Embed and exercise actual Windows Firewall

Re-embed changed modules, preserving all existing embedded basenames. `modules/code-utils.js:168-178` reads the existing generated body; `:325-333` exposes `shrink`; `:363-366` writes the C blob and embedded manifest. Use a clean ignored staging directory: with a working agent run `./meshagent -exec "require('code-utils').expand({expandedPath:'modules_expanded'})"`, overwrite only changed basenames there from `modules/`, then run `./meshagent -exec "require('code-utils').shrink({expandedPath:'modules_expanded'})"`. Do not use timestamp-based `update` as proof that changes were copied. The generated `microscript/ILibDuktape_Polyfills.c` and `modules/embedded.info` are in scope. Rebuild afterward. If `./meshagent` or the code-utils module is unavailable, stop rather than hand-editing compressed blobs.

Run the Commands table gates. On the VM run `netsh advfirewall firewall show rule name=MeshTestRule` first; expect no rule. If one already exists, stop rather than deleting someone else's fixture. Run:

```cmd
Release\MeshService64.exe -exec "require('win-firewall').addFirewallRule({DisplayName:'MeshTestRule',direction:'outbound',Program:process.execPath,Protocol:'TCP',Profile:'Private',Enabled:false,EdgeTraversalPolicy:'Block'});console.log('ADDED');process.exit();"
netsh advfirewall firewall show rule name=MeshTestRule
Release\MeshService64.exe -exec "var f=require('win-firewall');f.getFirewallRulesAsync({program:process.execPath}).then(function(r){var a=r.filter(function(x){return x.DisplayName==='MeshTestRule';});if(a.length!==1){throw new Error('expected one rule');}console.log('ONCE');f.removeFirewallRule(a);console.log('REMOVED');process.exit();},function(e){console.log(e);process.exit(1);});"
netsh advfirewall firewall show rule name=MeshTestRule
```

Expected ADDED, one disabled outbound TCP Private rule with edge traversal blocked, ONCE, REMOVED, then no matching rule. Netsh's localized text/absent-rule exit code is not the test oracle; the JS runner asserts counts and fields. Restrict cleanup to the test-owned rule and restore snapshots on failure.

**Verify**: full runner prints `PASS 023`; Windows build, info smoke and Linux build all pass.

## Test plan

Create `test/windows-023.js` with `validation`, `enumeration`, `installer` stages and a full mode. Follow standalone ES5 test style, use a local assertion function. Record an initial rule snapshot and assert unrelated rules retain Enabled and selection identity. Add uniquely owned fixtures for outbound, protocol zero, maximum invalid protocol, Allow/Block round-trip, duplicate display names across programs, noResult, and invalid selectors. Native COM failure cases may use a narrowly scoped marshal stub in the test; actual add/list/remove must also pass against Windows Firewall. Always release/delete only test-owned resources in cleanup. A failed cleanup makes the test fail.

## Done criteria

- [ ] Every step's verification passes, including `PASS 023` and nonzero exits for deliberately failed assertions.
- [ ] Linux build exits 0.
- [ ] VM `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo` exits 0 with `0 Error(s)`.
- [ ] VM `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] All relevant module changes are re-embedded before the final Windows build and PR.
- [ ] `git diff --name-only` contains only Scope paths; temporary VM tasks, rules and services are removed.
- [ ] This plan records executed commands/results and behavior changes; index status is updated by its designated owner.
- [ ] Never mark DONE without the actual Windows VM build gate passing.

## STOP conditions

Stop and report if excerpts drift unexpectedly, a verification fails twice after a reasonable fix, or changes require an out-of-scope path. Also stop if:

- MeshTestRule already exists before the VM smoke.
- COM cannot distinguish duplicate names safely; retain the explicit ambiguity error, never broaden deletion.
- An external caller relies on no-argument mutation of every rule; report the compatibility change rather than preserving unsafe behavior.
- Collection release invalidates rule pointers before deferred removal; retain identity data and reacquire safely, not stale COM objects.
- The VM firewall service is disabled or access is denied; do not call this a passing test.

## Maintenance notes

Re-embed win-firewall and agent-installer before PR. DisplayName is not a unique identifier; preserve the ambiguity guard in future cleanup code. Document deliberate errors for empty mutation input here. Changes do not touch unused native firewall.cpp or redesign the firewall policy.
