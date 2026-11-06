# Plan 033: Finish CFG, certificate copies, dump policy, and Windows resource loops

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If a STOP condition occurs, stop and report; do not improvise. The dispatching reviewer maintains `plans/README.md`; report evidence to that reviewer instead of editing the index.
>
> **Drift check (run first)**: `git diff --stat 8f98f31..HEAD -- meshservice/MeshService-2022.vcxproj meshconsole/MeshConsole-2022.vcxproj modules/win-certstore.js modules/win-crypto.js modules/notifybar-desktop.js modules/win-dialog.js modules/win-userconsent.js modules/win-tasks.js modules/win-wmi.js microstack/ILibParsers.c microscript/ILibDuktape_Polyfills.c test/windows/native-resources.test.js test/windows/native-resources.ps1 test/windows/dump-policy.c plans/033-resume-029-cfg-dump-and-resource-loops.md`
> Compare changed files against the Current state excerpts before proceeding. An unexplained mismatch is a STOP condition. Start from the 029 branch, not main.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: LOW
- **Depends on**: partial `advisor/029-windows-com-wmi-handles-and-build-hardening` at `8f98f31`, including its 015/020 prerequisites
- **Category**: security + bug
- **Planned at**: commit `8f98f31`, 2026-11-05

## Why this matters

The previous Windows run reported zero CFG functions and a failed certificate ownership regression. Passing project XML checks or Node tests would not establish protection in the shipped Duktape executable. Finish the missing compiler/linker settings, make native certificate copies using this runtime's actual Buffer API, and measure resource lifetimes in one process. Narrow crash dumps without losing the explicitly requested indirect-memory and handle diagnostics.

## Current state

Evidence below comes from `/home/anderson/Desenvolvimento/oss/.wt/ma-029`, HEAD `8f98f31`. The operator reported `dumpbin /loadconfig` with `0 Guard CF function count` and an empty function table. That observation is accepted, not rerun during planning. The index's explanation that only the linker flag was missing is incomplete: neither project currently contains `ControlFlowGuard` or `/guard:cf`.

```xml
<!-- meshservice/MeshService-2022.vcxproj:327-329,336-347 -->
<ClCompile>
  <Optimization>MinSpace</Optimization>
  <IntrinsicFunctions>true</IntrinsicFunctions>
<!-- ... -->
  <WarningLevel>Level3</WarningLevel>
  <DebugInformationFormat>ProgramDatabase</DebugInformationFormat>
  <ExceptionHandling>Async</ExceptionHandling>
</ClCompile>
<!-- Link AdditionalOptions at :347 -->
<AdditionalOptions> /ignore:4099 /DEPENDENTLOADFLAG:0x800 %(AdditionalOptions)</AdditionalOptions>
<!-- :108 -->
<LinkIncremental Condition="'$(Configuration)|$(Platform)'=='Release|x64'">false</LinkIncremental>
<!-- meshconsole/MeshConsole-2022.vcxproj:346-354 -->
<ItemDefinitionGroup Condition="'$(Configuration)|$(Platform)'=='Release|x64'">
  <ClCompile>
    <WarningLevel>Level3</WarningLevel>
    <Optimization>Disabled</Optimization>
<!-- :358 -->
<AdditionalOptions> /ignore:4099 /DEPENDENTLOADFLAG:0x800 %(AdditionalOptions)</AdditionalOptions>
```

The failing certificate case exercises `win-certstore`, not `win-authenticode-opus`:

```js
// test/windows/native-resources.test.js:1145-1148
f = fixture(size, null, 2, 1);
store = loadModule('win-certstore', f.dependencies);
var loaded = store.GetCertificate('CN=test', 0);
assert(loaded.cer.toString('hex') == Buffer.from('DER\0').toString('hex'), 'DER must survive certificate free');
// modules/win-certstore.js:109-110
var cer = Buffer.from(certctx.Deref(this._marshal.PointerSize, this._marshal.PointerSize).Deref(certctx.Deref(this._marshal.PointerSize * 2, 4).toBuffer().readUInt32LE()).toBuffer());
return (require('tls').loadCertificate({ cer: cer }));
// :116
if (certctx && certctx.Val != 0) { this._Crypt32.CertFreeCertificateContext(certctx); }
// modules/win-crypto.js:334-335
var key = publicKeyInfo.Deref(this._marshal.PointerSize == 4 ? 16 : 32, this._marshal.PointerSize).Deref(keyLen);
pCert.publicKey = Buffer.from(key.toBuffer());
```

The expectation is correct: the output is intended to own its bytes. The attempted fix is incomplete in Duktape. `microscript/ILibDuktape_Polyfills.c:213-219` implements the one-argument `Buffer.from` path as a string copy, not Node's Buffer-copy overload:

```c
if (nargs == 1)
{
    str = (char*)duk_get_lstring(ctx, 0, &strlength);
    buffer = duk_push_fixed_buffer(ctx, strlength);
    memcpy_s(buffer, strlength, str, strlength);
    duk_push_buffer_object(ctx, -1, 0, strlength, DUK_BUFOBJ_NODEJS_BUFFER);
    return(1);
}
```

Use `Buffer.alloc(length)` followed by native-view `.copy(destination)`, before freeing the context. Do not weaken the assertion or redesign Buffer globally. The existing safe structure-copy pattern is `modules/win-crypto.js:341-348`: allocate with `marshal.CreateVariable`, copy bytes, then copy pointed-to storage.

The float handler is already committed and must remain unchanged:

```c
// microscript/ILibDuktape_GenericMarshal.c:110,139-145
 typedef int(__stdcall *Z3)(uintptr_t V1, float V2, float V3);
 case 3:
     if (parms == 3)
     {
         if (check) { return(1); }
         // GDI+ REAL arguments must use floating-point registers on x64.
         retVal = ((Z3)fptr)(vars[0], *((float*)vars[1]), *((float*)vars[2]));
     }
```

`modules/notifybar-desktop.js:100-101` assigns `GdipBitmapSetResolution._callType = 0x80000003`. Its `:159-200` demonstrates startup, image creation, output buffers and cleanup. However, the production constants still read `const InterpolationModeBicubic = 8;` in `modules/notifybar-desktop.js:63`, `modules/win-dialog.js:21`, and `modules/win-userconsent.js:20`. Value 8 is the invalid enum sentinel; HighQualityBicubic is 7. The previous fixture used 7 and therefore did not prove those production constants worked.

The real dump writer is not in `meshservice/` or `meshcore/`; it is `microstack/ILibParsers.c:2709-2724`:

```c
HANDLE hDumpFile = CreateFileW((LPCWSTR)g_ILibCrashDump_path, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
// :2716-2723
MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hDumpFile,
    MiniDumpWithIndirectlyReferencedMemory |
    MiniDumpWithPrivateReadWriteMemory |
    MiniDumpWithDataSegs |
    MiniDumpWithHandleData |
    MiniDumpWithFullMemoryInfo |
    MiniDumpWithThreadInfo |
    MiniDumpWithUnloadedModules , &i, NULL, NULL);
```

`modules/win-tasks.js:895-909` already releases acquired COM interfaces in `finally`; exports at `:915-917` are `addTask`, `deleteTask`, `getTask`. `modules/win-wmi.js:429` takes `(resourceString, queryString, fields)`; `:449` uses `WBEM_FLAG_RETURN_IMMEDIATELY | WBEM_FLAG_FORWARD_ONLY`, and `:454` sets a 10000 ms deadline. Preserve this work. `test/windows/native-resources.test.js:22,143,914,916,1329` exports `tasks`, `wmi`, `uiAndWifi`, `uiLive`, and `certificatesAndHandles`; it does not yet export the required live task/WMI loop.

Use ES5 for new JavaScript, existing assert/exports style, tabs and Allman braces for C. `plans/029-windows-com-wmi-handles-and-build-hardening.md:194-210` specifies protected dump ownership and live loops. This plan supersedes its MiniDumpNormal-only flag instruction with the operator-requested exact mask below. It does not certify unrelated unrun hardware/clipboard steps of 029.

## Commands you will need

All Windows commands run from `C:\build\ma-033` in a developer-command wrapper. The shared VM uses cmd.exe, not a POSIX shell. Upload `.cmd`, `.ps1`, and `.js` files with scp rather than nested shell quoting.

| Purpose | Command | Expected on success |
|---|---|---|
| Connectivity | `ssh -o BatchMode=yes agente@100.75.113.61 ver` | Windows version, exit 0 |
| Bundle | `git bundle create /tmp/ma-033.bundle 0e6b4f7..advisor/033-resume-029-cfg-dump-and-resource-loops` | Bundle includes prerequisite history, exit 0 |
| Upload | `scp /tmp/ma-033.bundle agente@100.75.113.61:C:/build/ma-033.bundle` | Exit 0 |
| Developer environment | `call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo` | Exit 0 |
| Windows build | `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /v:q /nologo` | Exit 0, no errors; never use `/m` |
| Binary smoke | `Release\MeshService64.exe -info` | Agent info, exit 0 |
| CFG metadata | `dumpbin /loadconfig Release\MeshService64.exe` | Nonzero Guard CF function count, `CF Instrumented`, `FID table present` |
| Native tests | `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\native-resources.ps1 -Case All -Slug ma-033` | All implemented cases PASS, exit 0 |
| Linux regression | `make linux ARCHID=6` | Exit 0 |

Create the VM worktree by uploading a cmd wrapper containing `git -C C:\build\master fetch C:\build\ma-033.bundle +advisor/033-resume-029-cfg-dump-and-resource-loops:advisor/033-resume-029-cfg-dump-and-resource-loops` then `git -C C:\build\master worktree add C:\build\ma-033 advisor/033-resume-029-cfg-dump-and-resource-loops`. On subsequent transfers, update only this disposable worktree with the new commit; never reset the shared master or another slug. Run builds serially. Helpers and task names must start with `ma-033`.

## Scope

**In scope** (only these files may change):
- `meshservice/MeshService-2022.vcxproj`
- `meshconsole/MeshConsole-2022.vcxproj`
- `modules/win-certstore.js`
- `modules/win-crypto.js`
- `modules/notifybar-desktop.js`
- `modules/win-dialog.js`
- `modules/win-userconsent.js`
- `modules/win-tasks.js` and `modules/win-wmi.js` (only ownership corrections exposed by the specified loops)
- `microstack/ILibParsers.c`
- `microscript/ILibDuktape_Polyfills.c` (embedded modules only)
- `test/windows/native-resources.test.js`
- `test/windows/native-resources.ps1` (create if absent)
- `test/windows/dump-policy.c` (create if absent)
- `plans/033-resume-029-cfg-dump-and-resource-loops.md` (execution evidence)

**Out of scope**: the committed GenericMarshal handler, global Buffer behavior, MeshReset, unrelated 029 hardware/clipboard implementations, vendored library upgrades, and production services/certificates. Do not alter prerequisite commits.

## Git workflow

- From the main repository, run `git worktree add /home/anderson/Desenvolvimento/oss/.wt/ma-033 -b advisor/033-resume-029-cfg-dump-and-resource-loops advisor/029-windows-com-wmi-handles-and-build-hardening`.
- Confirm `git merge-base --is-ancestor 8f98f31 HEAD` exits 0, then run the drift check.
- Continue 029's implementation on this new branch. Do not cherry-pick only its float handler onto main.
- Commit logical units using `windows: finish CFG and resource regression gates (#033)` style.
- Do not push or open a PR without instruction. Keep VM artifacts and dumps out of commits.

## Steps

### Step 1: Make CFG effective in both current projects

Add `<ControlFlowGuard>Guard</ControlFlowGuard>` inside every supported configuration's `<ClCompile>` block, not a PropertyGroup. Add `<SDLCheck>true</SDLCheck>` and retain buffer security checking. In `<Link>`, append `/GUARD:CF` to `AdditionalOptions`, retaining `/DEPENDENTLOADFLAG:0x800`, `/ignore:4099`, and `%(AdditionalOptions)`. Set randomized base addressing true (`/DYNAMICBASE`); retain DEP and applicable high-entropy VA settings. Check effective LinkIncremental and set it false for Release builds; do not rely on an incremental/stale link. Compiler `/guard:cf` can imply linker defaults, but explicitly requesting both removes ambiguity in separate MSBuild compile/link tasks.

Build with `/t:Rebuild /v:diag` once and capture logs. Assert the actual cl command includes `/guard:cf /sdl` and the link command includes `/GUARD:CF /DYNAMICBASE`. Check both binaries, not just the XML. Do not change console optimization merely to make this work.

**Verify**: developer wrapper runs `msbuild MeshAgent-2022.sln /t:Rebuild /p:Configuration=Release /p:Platform=x64 /v:diag /nologo`, then `dumpbin /loadconfig Release\MeshService64.exe` and `dumpbin /loadconfig Release\MeshConsole64.exe` → exit 0; each has nonzero Guard CF function count and both `CF Instrumented` and `FID table present`. A `Guard CF` header bit alone is insufficient.

### Step 2: Fix certificate copies without changing the lifetime contract

Replace `Buffer.from(nativeBuffer)` in `win-certstore.GetCertificate` with an explicit independent allocation and `.copy()` before `tls.loadCertificate` and before the existing `finally` frees certctx. Apply the same correction to `win-crypto.makeCert`'s `publicKey`. Keep all existing close/finalizer/private-key ownership logic and pointer-size layouts.

Keep `DER must survive certificate free`. Strengthen the fixture: poison saved native-storage bytes when the certificate is freed, before marking its owner dead, so a raw borrowed Buffer cannot pass by accident. Cover both pointer sizes, DER including NUL and non-ASCII bytes, public-key bytes after close, load failure, and allocation failure cleanup. Use Buffer.alloc/copy for buffer-valued test inputs too; string-valued `Buffer.from('DER\0')` is supported.

Create/extend the PowerShell runner with `-Case Certificates` and an ES5 wrapper using `new Function('require','module','exports', source)` to load the test module. Set `sourceDirectory` to the worktree's modules path. Invoke `certificatesAndHandles()`. Catch failures, print the error, and call `process._exit(1)`; success calls `process._exit(0)`. Run through a cmd file redirecting stdout/stderr to `C:\build\ma-033-certificates.log`.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\native-resources.ps1 -Case Certificates -Slug ma-033` → `certificatesAndHandles PASS`, exit 0 under MeshService64.exe, not Node.

### Step 3: Use the valid interpolation enum and exercise float handler 3

Change the three production `InterpolationModeBicubic` constants from 8 to 7; retain names to keep this a narrow fix. Ensure mocks assert 7 rather than silently overriding the source constant.

Add `floatResolution` to the ES5 test exports. Start GDI+ with a 24-byte zeroed startup structure whose first DWORD is 1. Create a 1x1 bitmap with `GdipCreateBitmapFromScan0(1,1,0,0x26200A,0,out)`. Register `GdipBitmapSetResolution` and set `_callType = 0x80000003`. Allocate two four-byte marshal variables, write 96 using `.toBuffer().writeFloatLE(96,0)`, and pass their addresses to `GdipBitmapSetResolution(bitmap,x,y)`. Read `GdipGetImageHorizontalResolution(bitmap,resolutionOut)` into another four-byte variable; require `resolutionOut.toBuffer().readFloatLE(0) === 96`. Check every native status equals zero. Dispose the image and shut down GDI+ in finally. Preserve the existing native handler without edits.

Use `Release\MeshService64.exe -exec "eval(require('fs').readFileSync('C:/build/ma-033-float.js').toString())"` in a cmd wrapper; the uploaded ES5 script loads the test export and ends with `process._exit(0)` after success. Add `-Case Float` and include existing `uiAndWifi`/`uiLive` regressions in `-Case All`.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\native-resources.ps1 -Case Float -Slug ma-033` → `FLOAT_RESOLUTION=96 PASS`, exit 0. `rg -n 'InterpolationModeBicubic = 8' modules/notifybar-desktop.js modules/win-dialog.js modules/win-userconsent.js` → no matches.

### Step 4: Finish protected dump creation with the requested diagnostic mask

In `ILib_WindowsExceptionDebugEx`, use exactly `(MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithHandleData)` (numeric mask `0x44`). Remove private-read/write, data-segment, full-memory-info, thread-info, and unloaded-module flags. This intentionally differs from 029's original MiniDumpNormal-only proposal. Indirect memory can still contain sensitive data; never claim dumps contain no secrets.

Complete 029's pending safe file handling here: construct a protected SYSTEM/Administrators-only DACL using well-known SIDs; use no file sharing; check INVALID_HANDLE_VALUE; check MiniDumpWriteDump; close only valid handles. Never truncate an unvalidated existing path. Fail closed on an existing/reparse destination rather than retaining a permissive ACL. Preserve opt-in dump enablement and crash exit behavior; no full-memory fallback.

Create `dump-policy.c` as a disposable child calling the real `ILib_WindowsExceptionDebugEx` with a controlled exception and synthetic data, linked to the repository parser implementation. The PowerShell `-Case Dump` compiles it in the developer environment, executes it in a slug-owned temporary directory, and parses MINIDUMP_HEADER.Flags at byte offset 24 as UInt64. Require `0x44`, a protected DACL containing only SY/BA, and failure without modification for an existing permissive file or reparse target. Clean dumps in finally; do not upload their contents.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\native-resources.ps1 -Case Dump -Slug ma-033` → `Dump PASS`, flags `0x44`, restricted ACL, existing/untrusted targets unchanged, no remaining dump files.

### Step 5: Measure 100 scheduled-task cycles and 100 WMI queries in one process

Add `live(100,100)` to the test module and `-Case Loops` to PowerShell. Use real embedded `win-tasks` and `win-wmi`, not mocks. Warm up with ten cycles of each. Read GetProcessHandleCount(GetCurrentProcess(), fourByteOutput) through GenericMarshal. After identical GC/settling intervals, take baseline and samples after 25, 50, and 100 measured cycles per subsystem. Assert equal post-cleanup handle counts; print every count. Keep COM mock reference-balance tests, because flat handle counts alone do not prove no COM heap leak.

For each task, use unique `ma-033-<pid>-<iteration>` names, the current test account, a future start/end date computed from the current date, action `%windir%\System32\cmd.exe`, and arguments `['/c','exit','0']`. Call addTask/getTask/close/deleteTask; close twice to exercise idempotence, then delete in finally. No task should execute automatically during the test. Use `query('ROOT\\CIMV2', 'SELECT Caption FROM Win32_OperatingSystem', ['Caption'])` and require a nonempty result. Run all iterations in the same MeshService process. Allow 120 seconds total; a timeout is failure, not a pass. Only stop a timed-out process whose ExecutablePath contains `C:\build\ma-033\`.

Afterward, query Task Scheduler from PowerShell and fail if any test-prefix task remains. Remove only those exact test-created names in finally. If a loop exposes an ownership leak, repair only the demonstrated path in win-tasks/win-wmi and add its failure-path mock before repeating the gate. Do not weaken sample equality or reset the process between samples.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\native-resources.ps1 -Case Loops -Slug ma-033` → `tasks=100 wmi=100 PASS`, flat samples, no `ma-033-<pid>-*` tasks, exit 0.

### Step 6: Re-embed, rebuild, and record evidence

Re-embed changed modules by basename into ILibDuktape_Polyfills.c, preserving all unrelated embedded entries. `modules/code-utils.js:325-333` exposes shrink; its `insertCompressed` at `:340-366` rewrites the entire generated body and embedded.info, so do not run it against only the changed subset. Use a temporary full expansion or a targeted basename replacement and verify decoded payloads equal the source files; do not commit unrelated generated churn. Never modify the Buffer C implementation for this plan.

Run the final serial Windows build and all cases against the final binary. The runner uses file-loaded test code but live modules must come from the rebuilt executable. Run Linux build because ILibParsers is shared. Record build SHA, binary paths, CFG counts/flags, test markers, dump mask/ACL results and handle samples in this plan. Keep 029's hardware/clipboard steps marked unverified unless separately exercised; do not claim all of 029 is complete.

**Verify**: Commands table build, `-info`, both dumpbin checks, `-Case All`, and `make linux ARCHID=6` → exit 0 and all required markers. `git diff --name-only 8f98f31..HEAD` → only scoped continuation changes after inherited 029 history.

## Test plan

- Follow the existing ES5 mock acquisition/finally tests, not Node-only Buffer semantics.
- Certificates: independent DER/public-key copies, poisoned native storage, 32-/64-bit layouts, failures, and idempotent close/finalization.
- GDI+: status zero for interpolation 7 and real float-resolution round trip to 96 using handler 3.
- CFG: diagnostic compiler/linker commands plus nonzero FID tables and flags in both final PE files.
- Dumps: exact mask 0x44, protected ACL, failed open, existing permissive destination and reparse rejection.
- Resource loops: ten warmups, 100 task cycles, 100 queries, one process, flat samples and no leftover tasks.
- Missing debugger, active desktop, or live server is not a STOP. Run headless cases and report unavailable interactive/manual checks as **build-verified**, not runtime-verified. The Node-free GDI bitmap test needs no desktop UI.

## Done criteria

- [ ] Serial Release x64 solution build exits 0; MeshService64.exe -info exits 0.
- [ ] Both PE files have nonzero Guard CF function count, CF Instrumented and FID table present.
- [ ] Duktape certificate suite passes with poisoned native storage and independent byte copies.
- [ ] All three interpolation constants equal 7; handler 3 is unchanged; real resolution reads 96.
- [ ] Dump flags equal 0x44 and protected-file tests pass.
- [ ] 100 task cycles and 100 WMI queries pass with flat post-warm-up handle samples and complete cleanup.
- [ ] Embedded changed module payloads match source; final runtime cases use the rebuilt binary.
- [ ] Linux build exits 0; modifications stay in scope; execution evidence is recorded here and sent to the index owner.

## STOP conditions

- The branch does not contain 8f98f31, or the excerpt mismatch cannot be explained by recorded prerequisites.
- CFG remains zero after a clean rebuild with confirmed compiler and linker flags; report full command lines and loadconfig output rather than disabling mitigation.
- Certificate copying still depends on freed native storage after explicit allocation/copy, or ownership requires changes outside the listed modules.
- Dump creation cannot enforce SY/BA-only access, or would write into a real installation or unvalidated existing path.
- Resource tests require production tasks, certificates, services, or data. Use disposable slug-owned fixtures only.
- A specified gate fails twice after a reasonable fix attempt, or the fix needs an out-of-scope edit. Preserve completed work and report the exact failing gate.

## Maintenance notes

Re-embed every changed modules/*.js file by basename before PR; source-only fixes do not ship. Keep the retained float handler and its runtime round-trip check together. Preserve inherited DLL-load restrictions when editing CFG settings. Keep task/WMI samples in one process and retain COM mocks. Dump mask 0x44 is an explicit diagnostic/privacy tradeoff, not a promise that memory is nonsensitive. The reviewer must distinguish this continuation's completed gates from unrelated unrun 029 steps.
