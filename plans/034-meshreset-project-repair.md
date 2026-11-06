# Plan 034: Build MeshReset on VS 2022 and reset only the named SCM service

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If a STOP condition occurs, stop and report; do not improvise. The reviewer maintains `plans/README.md`; send results to that reviewer instead of editing the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshreset/MeshReset.vcxproj meshreset/main.c microscript/ILibDuktape_CompressedStream.c test/windows/meshreset-repair.ps1 test/windows/meshreset-datastore.c test/windows/meshreset-service.c plans/034-meshreset-project-repair.md`
> Compare any changed in-scope file with the Current state excerpts before proceeding. An unexplained mismatch is a STOP condition.

## Status

- **Priority**: P3
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none; folds in the deferred MeshReset portion of plan 020 without requiring its whole branch
- **Category**: build
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

MeshReset selects an obsolete SDK and omits the implementations required by its datastore. Retargeting the SDK alone still leaves three unresolved symbols. Repair the standalone project without linking the JavaScript engine, and finish the deferred DLL-search and SCM reset changes. Reset must not execute an attacker-controlled taskkill.exe or terminate unrelated agents by basename.

## Current state

The project was read in full at `/home/anderson/Desenvolvimento/oss/meshagent/meshreset/MeshReset.vcxproj`. The operator already observed LNK2001 for ILibInflate, ILibDeflate, and crc32c after overriding the SDK to 10.0. Accept those failures; do not rerun the broken baseline merely to confirm them.

```xml
<!-- meshreset/MeshReset.vcxproj:22-24 -->
<ClCompile Include="..\microstack\ILibCrypto.c" />
<ClCompile Include="..\microstack\ILibParsers.c" />
<ClCompile Include="..\microstack\ILibSimpleDataStore.c" />
<!-- :51 -->
<WindowsTargetPlatformVersion>8.1</WindowsTargetPlatformVersion>
<!-- :69; Debug x64 repeats at :74 -->
<PlatformToolset>v140</PlatformToolset>
<!-- :103 -->
<OutDir Condition="'$(Configuration)|$(Platform)'=='Release|x64'">$(SolutionDir)$(Configuration)\</OutDir>
<!-- :127-129 -->
<PropertyGroup Condition="'$(Configuration)|$(Platform)'=='Release|x64'">
  <TargetName>$(ProjectName)64</TargetName>
</PropertyGroup>
```

Release x64's preprocessor list at `:221` already contains `MICROSTACK_NOTLS`, and `:230` lists the native Windows libraries. Debug/Release Win32 still use v140_xp at `:58,63`. The output is **MeshReset64.exe**, not MeshReset.exe; plan 020's old output-name guidance was inaccurate. The 2022 solution does not build this project; the required gate is the project itself.

Compression is not optional in today's datastore implementation. There is no `ILIBSIMPLEDATASTORE_NOCOMPRESSION` guard or weak-symbol mechanism:

```c
// microstack/ILibSimpleDataStore.c:120-122
extern int ILibInflate(char *buffer, size_t bufferLen, char *decompressed, size_t *decompressedLen, uint32_t crc);
extern int ILibDeflate(char *buffer, size_t bufferLen, char *compressed, size_t *compressedLen, uint32_t *crc);
extern uint32_t crc32c(uint32_t crci, const unsigned char *buf, uint32_t len);
// :347-351, when a stored hash does not match compressed bytes
if (node->keyLen > sizeof(uint32_t))
{
    if (crc32c(0, (unsigned char*)node->key, node->keyLen - sizeof(uint32_t)) == ILibUnaligned_Read32(node->key + node->keyLen - sizeof(uint32_t)))
    {
        return(node);
// :930-933, compressed-key deletion
char *tmpkey = (char*)ILibMemory_SmartAllocate(keyLen + sizeof(uint32_t));
memcpy_s(tmpkey, ILibMemory_Size(tmpkey), key, keyLen);
ILibUnaligned_Write32(tmpkey + keyLen, crc32c(0, (unsigned char*)key, (uint32_t)keyLen)); // no dataloss, capped to INT32_MAX
entry = (ILibSimpleDataStore_TableEntry*)ILibHashtable_Remove(root->keyTable, NULL, tmpkey, (int)ILibMemory_Size(tmpkey));
```

`meshreset/main.c:306-309` checks CoreModule using Get, then Delete, then Compact. Disabling compressed-record recognition could leave a compressed CoreModule untouched or truncate valid records while rebuilding/compacting. Do not add fake inflate/deflate stubs or guard out compression.

The real codecs are native functions at `microscript/ILibDuktape_CompressedStream.c:408-540`, below its Duktape binding functions. Their dependencies are ILibParsers and bundled zlib, not Duktape:

```c
// microscript/ILibDuktape_CompressedStream.c:17-19,28
#include "microscript/ILibDuktape_CompressedStream.h"
#include "microscript/duktape.h"
#include "microstack/ILibParsers.h"
#include "meshcore/zlib/zlib.h"
// :408,424
int ILibDeflate(char *buffer, size_t bufferLen, char *compressed, size_t *compressedLen, uint32_t *crc)
// inside the function:
if (deflateInit2(&Z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) { return(1); }
// :475,490
int ILibInflate(char *buffer, size_t bufferLen, char *decompressed, size_t *decompressedLen, uint32_t crc)
// inside the function:
if (inflateInit2(&Z, -MAX_WBITS) != Z_OK) { return(1); }
```

CRC is **not** defined in ILibCrypto.c, which the project already compiles. `microstack/ILibWebRTC.c:17-18` guards the WebRTC implementation with `!NO_WEBRTC` and `!MICROSTACK_NOTLS`; that region ends at `:7614-7616`. Its CRC section remains available outside those guards:

```c
// microstack/ILibWebRTC.c:7618-7624
#include "ILibParsers.h"
#ifdef MICROSTACK_NOTLS
#if defined(WINSOCK2)
    #include <winsock2.h>
    #include <ws2tcpip.h>
#endif
#endif
// :7825-7831
uint32_t crc32c(uint32_t crc, const unsigned char* buf, uint32_t len)
{
    return crc32c_z(crc, buf, len);
}
uint32_t crc32(uint32_t crc, const unsigned char* buf, uint32_t len)
{
    return crc32_z(crc, buf, len);
}
```

Therefore add ILibWebRTC.c under the existing MICROSTACK_NOTLS definition; it provides both the datastore's CRC32C and bundled zlib's CRC32 without adding WebRTC/TLS. The bundled zlib source set is exactly `adler32.c`, `deflate.c`, `inffast.c`, `inflate.c`, `inftrees.c`, `trees.c`, and `zutil.c`. Their includes are visible at `meshcore/zlib/adler32.c:8`, `deflate.c:52-53`, `inffast.c:6-9`, `inflate.c:83-88`, `inftrees.c:6-7`, `trees.c:37`, and `zutil.c:8-11`. There is no separate crc32.c in this bundle. `microstack/ILibParsers.h:174` supplies ignore_result used by the codec helpers.

Reset still launches a shell and kills by basename:

```c
// meshreset/main.c:122-132
void killProcess2(char *name)
{
    snprintf(ILibScratchPad2, sizeof(ILibScratchPad2), "taskkill /F /T /IM %s", name);
    system(ILibScratchPad2);
}
// killService:
snprintf(ILibScratchPad2, sizeof(ILibScratchPad2), "taskkill /F /FI \"SERVICES eq %s\"", servicename);
system(ILibScratchPad2);
// :344-346 (repeated at :381-383)
killProcess("meshagent.exe");
killProcess2("meshagent.exe");
killService("Mesh Agent");
```

`main.c:243-275` has a StopService helper, but it sleeps three seconds rather than confirming SERVICE_STOPPED. `:335,375` accepts only RESET/REMOVE with no service argument. `:355-369` edits two hard-coded datastore paths; `:398-420` deletes global registry keys and both installation folders. `:421-445` prints help and returns 0. Preserve help success, replace unsafe mutation targeting.

`plans/020-installer-dll-search-and-meshreset.md:117-125` requires SCM targeting, finite waits and verified process paths; `:145-162` contains the dummy-taskkill marker test. Those requirements are inlined below, with explicit service-name arguments replacing hard-coded names. Follow existing C conventions: tabs, Allman braces, gnu99-compatible shared code. Existing repo commit subjects use `<area>: <summary> (#NNN)`, for example `dgram: bind to all interfaces when no address is given (#450)`.

## Commands you will need

Use `/home/anderson/Desenvolvimento/oss/meshagent` as the source repository. Windows VM: `agente@100.75.113.61`, Windows 11 IoT x64, VS 2022 Build Tools 14.44, cmd.exe default shell, no debugger. Upload scripts with scp and invoke their paths.

| Purpose | Command | Expected on success |
|---|---|---|
| Connect | `ssh -o BatchMode=yes agente@100.75.113.61 ver` | Exit 0 |
| Bundle | `git bundle create /tmp/ma-034.bundle 0e6b4f7..advisor/034-meshreset-project-repair` | Exit 0 |
| Upload | `scp /tmp/ma-034.bundle agente@100.75.113.61:C:/build/ma-034.bundle` | Exit 0 |
| Developer environment | `call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo` | Exit 0 |
| Required project gate | `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64` | EXIT=0, output Release\MeshReset64.exe |
| Smoke help | `Release\MeshReset64.exe -?` | Help, exit 0, no service or datastore mutation |
| Smoke no arguments | `Release\MeshReset64.exe` | Help, exit 0, no service or datastore mutation |
| Regressions | `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\meshreset-repair.ps1 -BuildRoot C:\build\ma-034` | `MESHRESET_REPAIR_PASS`, exit 0 |

Create an uploaded cmd wrapper that runs `git -C C:\build\master fetch C:\build\ma-034.bundle +advisor/034-meshreset-project-repair:advisor/034-meshreset-project-repair`, then `git -C C:\build\master worktree add C:\build\ma-034 advisor/034-meshreset-project-repair`. The clone contains 0e6b4f7. Run all commands from C:\build\ma-034 after calling VsDevCmd. Build serially, without `/m`. Do not rebuild MeshAgent-2022.sln for this gate: it omits MeshReset. The exact project command must succeed without SDK/toolset overrides after repair.

## Scope

**In scope** (only these files may change):
- `meshreset/MeshReset.vcxproj`
- `meshreset/main.c`
- `microscript/ILibDuktape_CompressedStream.c` (native-only compilation guard, not codec behavior)
- `test/windows/meshreset-repair.ps1` (create)
- `test/windows/meshreset-datastore.c` (create)
- `test/windows/meshreset-service.c` (create)
- `plans/034-meshreset-project-repair.md` (execution evidence)

Existing ILibWebRTC.c and bundled zlib sources are added to the project but **not edited**. The standalone codec guard is the smallest source change needed to reuse real compression without Duktape.

**Out of scope**: the main service/console projects, their solution build, global compression behavior, datastore format changes, dependency upgrades, global WebRTC/CRC extraction, Linux build changes, and production installations. Do not pull in Duktape to silence the linker. Do not change the MeshReset64.exe output name.

## Git workflow

- `git worktree add /home/anderson/Desenvolvimento/oss/.wt/ma-034 -b advisor/034-meshreset-project-repair 0e6b4f7`
- Run the drift check and preserve unexpected user edits.
- Commit logical units, for example `windows: repair MeshReset standalone build and SCM targeting (#034)`.
- Do not push or open a PR without instruction. The reviewer owns the plan index.

## Steps

### Step 1: Restore the standalone native dependency closure

Retarget WindowsTargetPlatformVersion to `10.0` (latest installed Windows 10/11 SDK). Set all four toolsets to `v143`; do not retain v140_xp in a project now requiring modern DLL-search APIs. Set a conditional fallback SolutionDir to `$(MSBuildThisFileDirectory)..\` when empty or `*Undefined*`, before OutDir is evaluated. Preserve TargetName `$(ProjectName)64` for x64 so the exact project-only command writes `Release\MeshReset64.exe` under the worktree. Add `$(ProjectDir)..` to include paths, preserving inherited entries.

In ILibDuktape_CompressedStream.c introduce `ILIB_COMPRESSEDSTREAM_NATIVE_ONLY` as a compile-time boundary, not a runtime feature. Keep ILibParsers.h, zlib.h and the crc32 declaration outside the guard. Enclose Duktape-only headers and the stream binding implementation ending at ILibDuktape_CompressedStream_init in `#ifndef ILIB_COMPRESSEDSTREAM_NATIVE_ONLY`. Keep the existing ILibDeflate/ILibInflate functions verbatim outside that guard. Do not duplicate them or change their wire format.

Add `..\microscript\ILibDuktape_CompressedStream.c` to MeshReset with per-file PreprocessorDefinitions `ILIB_COMPRESSEDSTREAM_NATIVE_ONLY;%(PreprocessorDefinitions)`. Add `..\microstack\ILibWebRTC.c` and the seven existing bundled zlib C files named above. Retain MICROSTACK_NOTLS for every configuration so WebRTC networking/TLS code is excluded while its CRC section builds. Do not define NOCOMPRESSION. Do not add duktape.c or an external zlib library. Preserve required Windows import libraries; add Advapi32.lib/Shell32.lib explicitly if the new SCM/path code requires them and they are not already inherited.

**Verify**: run the exact required project gate in Commands → EXIT=0, no ILibInflate/ILibDeflate/crc32c LNK2001, `Release\MeshReset64.exe` exists. `dumpbin /symbols` on the new codec object must show ILibInflate/ILibDeflate and no unresolved `duk_` symbols; the ILibWebRTC object must define crc32c/crc32 without WebRTC/TLS references. Do not use `/FORCE:UNRESOLVED` or stub definitions.

### Step 2: Prove compressed datastores still work

Create a small assert-based native helper in `test/windows/meshreset-datastore.c`, using real ILibSimpleDataStore and the exact same project codec/CRC dependencies. Compile it from the PowerShell runner with the developer environment and MeshReset's native definitions. Use unique slug-owned temporary files only.

The helper must create a database with an uncompressed sentinel, a compressed sentinel and compressed CoreModule; close/reopen it; verify bytes; delete CoreModule; compact; close/reopen; verify both sentinels remain byte-for-byte identical and CoreModule is absent. Repeat with an uncompressed CoreModule. Include CRC32C(`123456789`) = `0xE3069283`, raw deflate/inflate round trip and a too-small output-buffer failure. Keep this helper callable in create/check modes so Step 4 can test the real reset executable against its database, not only the datastore library.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\meshreset-repair.ps1 -BuildRoot C:\build\ma-034 -Case Datastore` → `DATASTORE_COMPRESSION_PASS`, exit 0, no leftover temporary database. The runner must fail if a compressed CoreModule is not removed or any unrelated value changes.

### Step 3: Restrict loading and stop the service named by the caller

Make `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)` the first Windows action in main, before signal/application setup. Check failure and return nonzero with a diagnostic. Add `/DEPENDENTLOADFLAG:0x800` in all four Link/AdditionalOptions blocks, preserving `%(AdditionalOptions)`; this protects load-time dependencies as well as later loads.

Define the explicit mutation interface as `MeshReset64.exe RESET <service-name>` and `MeshReset64.exe REMOVE <service-name>`. Parse exactly one nonempty service name from argv. No arguments and `-?` print updated help and return 0. RESET/REMOVE without a name, extra arguments and unknown commands print usage and return nonzero without touching SCM/data. This deliberate argument requirement prevents accidental targeting of the real default installation. Do not interpolate the name into a shell command.

Remove killProcess, killProcess2 and killService, including the basename enumeration/termination path. Open SCM with SC_MANAGER_CONNECT and the named service with only needed query/stop/start/delete rights. Correct StopService to request SERVICE_CONTROL_STOP and poll QueryServiceStatusEx until SERVICE_STOPPED with a bounded 30-second deadline, bounded sleep intervals and wait-hint/checkpoint handling. A stopped service is success; a missing service returns a controlled nonzero result without datastore changes.

Carry the argument-derived name through state queries, stopping, restarting and removal. Obtain the configured binary path from QueryServiceConfigW, parse quoted paths/arguments with Windows parsing rules, canonicalize it, and derive the database path by replacing the executable extension with `.db`. Reject ambiguous unquoted paths, missing executable paths and directory roots. Never scan both Program Files trees or switch to a hard-coded fallback database.

Complete 020's timeout safety: only consider forced termination after the stop deadline. Open the SCM-reported PID with query/synchronize/terminate access; compare QueryFullProcessImageNameW against the canonical configured executable path and recheck service PID/status before action. Refuse mismatches, ambiguous paths or reused identities. Close every handle on every exit. If stopping cannot be confirmed, return nonzero and do not edit the datastore, delete files, or restart.

For RESET, remove only CoreModule from the verified adjacent database and restart only the selected service after successful stop/reset. For REMOVE, delete only that selected service and its verified installation artifacts. Remove blanket deletion of both v1/v2 services, both Program Files directories, and unverified registry keys. Only delete legacy uninstall metadata when its recorded installation path matches this selected target; otherwise leave it untouched and report it. Do not recursively remove a directory containing unrelated files. Close handles before DeleteService completion checks and handle deletion-pending explicitly.

**Verify**: rebuild the MeshReset project, then run `Release\MeshReset64.exe -?` and `Release\MeshReset64.exe` → both exit 0. `rg -n 'taskkill|killProcess2|killService|CreateToolhelp32Snapshot|system\(' meshreset/main.c` → no matches. `dumpbin /loadconfig Release\MeshReset64.exe` → dependent-load flag `800`.

### Step 4: Run isolated SCM and taskkill-shadow regressions

Create `test/windows/meshreset-service.c` as a tiny real SCM test service, not cmd.exe registered as a fake service. It must accept STOP normally, optionally delay STOP to test timeout handling, and report service states correctly. The PowerShell runner compiles it with `cl /nologo /W3 /Fe:C:\build\ma-034\ma-034-service.exe test\windows\meshreset-service.c advapi32.lib`. Use a unique `ma-034-<guid>` service name and a dedicated temporary install directory, with a same-basename decoy process in a second directory. No test uses `Mesh Agent` or a real agent database.

Use the datastore helper to create the adjacent test database, run RESET with the service name, assert it restarts, then check only CoreModule disappeared. Cover stopped service, missing service, custom path containing spaces, uncompressed/compressed CoreModule, delayed STOP, and mismatched process-path rejection. Assert the unrelated same-basename decoy survives. Run REMOVE only against the disposable selected service; prove no unrelated service/files/registry keys were removed. Use try/finally to stop/delete only the test-created service and remove its files. Never kill by basename during cleanup.

Port the plan 020 marker test into this runner. Its concrete PowerShell shape is:

```powershell
$dir = Join-Path $env:TEMP ('ma-034-marker-' + [guid]::NewGuid())
New-Item -ItemType Directory $dir | Out-Null
Add-Type -TypeDefinition 'public class Ma034Marker { public static void Main() { System.IO.File.WriteAllText("taskkill-ran.txt", "bad"); } }' -OutputAssembly (Join-Path $dir 'taskkill.exe') -OutputType ConsoleApplication
Push-Location $dir
try {
    & 'C:\build\ma-034\Release\MeshReset64.exe' RESET $disposableServiceName
    if ($LASTEXITCODE -ne 0) { throw 'Disposable reset failed' }
    if (Test-Path .\taskkill-ran.txt) { throw 'Untrusted taskkill was executed' }
    'NO_TASKKILL_MARKER'
} finally {
    Pop-Location
    Remove-Item -Recurse -Force $dir
}
```

Create/start `$disposableServiceName` and its datastore before this block. Also run the marker check with a missing slug-owned service, expecting nonzero reset status but no marker. Place harmless invalid DLL files in the attacker-controlled working directory and confirm help still succeeds using the system loader policy. Record module-path evidence only if available; missing debugger is not a blocker.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\meshreset-repair.ps1 -BuildRoot C:\build\ma-034` → `DATASTORE_COMPRESSION_PASS`, `NO_TASKKILL_MARKER`, `SCM_RESET_PASS`, `MESHRESET_REPAIR_PASS`, exit 0. Query SCM afterward → no service created by this invocation remains. No marker file exists, and decoy survival is asserted before cleanup.

### Step 5: Record the exact standalone build and compatibility boundary

Run the exact project gate once more on final source, followed by both help smokes and the regression runner. Record commit, output path, command exit codes and test markers here. State that x64 Release was exercised; do not claim Win32/Debug runtime validation. Document the new explicit service-name syntax in the executable's help and this plan. The reviewer updates the index, including the fact that these MeshReset items were deferred from 020.

**Verify**: `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64` → EXIT=0 without overrides; `Release\MeshReset64.exe -?` and no-argument invocation → exit 0; full runner → exit 0. `git diff --name-only 0e6b4f7..HEAD` → only Scope files.

## Test plan

- Project-only Release x64 build; no SDK/toolset overrides and no solution-build substitute.
- Real native compression/CRC symbols, no Duktape dependency, compressed and uncompressed CoreModule deletion with unrelated records preserved through compaction.
- No-argument/-? help success and malformed mutation commands rejected without side effects.
- Protected DLL search and dependent-load flag 0x800.
- Real disposable SCM service: graceful stop, already stopped, missing, delayed stop, verified PID/path fallback, mismatch rejection, restart and removal.
- Dummy taskkill.exe marker, custom spaced install path and unrelated same-basename process survival.
- The test structure uses assert-based native checks plus a PowerShell try/finally fixture, following the concrete marker pattern quoted from plan 020. No Node installation is required.
- Missing debugger, active desktop or live MeshCentral server is not a STOP. These are headless native tests; report unavailable extra interactive inspection as **build-verified**, not runtime-verified.

## Done criteria

- [x] The exact MeshReset project command exits 0 on the VM without overrides or unresolved-symbol suppression.
- [x] Output remains `Release\MeshReset64.exe`; both -? and no arguments exit 0.
- [x] Codec object contains real inflate/deflate helpers without Duktape references; CRC provider is the existing native implementation.
- [x] Compressed/uncompressed datastore regression preserves unrelated values and removes CoreModule.
- [x] DLL search is restricted and loadconfig reports dependent-load flag 0x800.
- [x] All mutation targets derive from the service-name argument and verified SCM configuration; no shell or basename-wide termination remains.
- [x] SCM reset/removal cases and NO_TASKKILL_MARKER pass; unrelated process survives; no disposable service remains.
- [x] Scope is respected; evidence is recorded here and returned to the index owner.

## STOP conditions

- Current-state excerpts drift in a way not explained by prerequisite changes; do not overwrite existing fixes.
- The VM lacks the specified v143 toolset or a 10.0 SDK, or the exact project gate still fails twice after a reasonable fix attempt. Report errors; do not install legacy SDK 8.1 or weaken link checks.
- Native-only compilation still needs Duktape after excluding binding code, or adding existing zlib/CRC sources creates duplicate definitions. Report the exact object/symbol instead of introducing stubs or copying codec implementations.
- Any proposed compression shortcut loses compressed-key recognition, changes datastore format, or risks truncating unrelated records.
- Configured ImagePath is ambiguous, process path/PID identity mismatches, or confirmed stop cannot be established. Fail closed before mutation and report the service error.
- Tests would target a real service/datastore or an unverified install directory; use only slug-owned fixtures.
- A necessary source edit is outside Scope. Preserve completed work and report the smallest required extension.

## Maintenance notes

The existing MICROSTACK_NOTLS guard makes ILibWebRTC.c a CRC provider for this project; keep that definition when editing project configurations. Keep native-only codec compilation separate from Duktape headers/bindings and preserve the default compilation path. Do not replace working compressed-datastore support with a no-compression define. MeshReset is not in the 2022 solution, so retain its standalone Windows build gate and MeshReset64.exe output name. No modules/*.js changes are planned; if future work changes modules, re-embed by basename into ILibDuktape_Polyfills.c before PR. Windows XP support is not retained by the v143/10.0 retarget; review this explicit compatibility boundary.


## Execution evidence — 2026-11-05

- Implemented and exercised source commit `c05d76ec02278564425650e1f0c8eb72820b279d` on `advisor/034-meshreset-project-repair`, based on plan 020 at `ac30d9b`.
- Initial scoped drift check against `0e6b4f7` was empty. Final changes relative to `ac30d9b` are limited to this plan's Scope. The broader diff from `0e6b4f7` also contains the inherited plan 020 installer changes; those were not modified here.
- Exact final standalone gate: `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64`, `PROJECT_EXIT=0`. Output: `C:\build\ma-034\Release\MeshReset64.exe`.
- Additional requested compatibility gate: `msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /v:q /nologo`, `SOLUTION_EXIT=0`. `Release\MeshService64.exe -info` returned `AGENT_INFO_EXIT=0` and reported ARCHID 4 and source commit `c05d76ec02278564425650e1f0c8eb72820b279d`.
- Both `Release\MeshReset64.exe -?` and no-argument invocation printed the explicit `RESET <service-name>` / `REMOVE <service-name>` interface and returned 0. `dumpbin /loadconfig` reported `0800 Dependent Load Flag`.
- The full PowerShell runner returned `EXIT=0` and the following markers: `NATIVE_SYMBOLS_PASS`, `DATASTORE_COMPRESSION_PASS`, `NO_TASKKILL_MARKER`, `DECOY_SURVIVED`, `SCM_RESET_PASS`, `SCM_CLEANUP_PASS`, `MESHRESET_REPAIR_PASS`.
- The runner checks real native codec and CRC objects with `dumpbin /symbols`; the regression helper is compiled without LTCG so symbols remain inspectable. Release project objects use LTCG and do not expose the same symbol listing.
- Datastore tests covered CRC32C, raw deflate/inflate, undersized output, both CoreModule encodings, reopen/delete/compact/reopen, and byte-identical unrelated compressed/uncompressed values. The standalone `-Case Datastore` run also returned 0.
- SCM tests covered an already-stopped service, running service, spaced quoted executable path, 1.5-second graceful stop, 35-second delayed stop with forced fallback no earlier than 30 seconds, missing service, malformed commands, ambiguous unquoted path, and live process/configuration mismatch rejection. Mismatch checks preserved CoreModule and the running service.
- The marker fixture shadowed `taskkill.exe` and supplied invalid working-directory DLLs. Help and valid reset succeeded; missing-service reset failed without creating a marker. An unrelated same-basename process and service, files in both installation directories, and a slug-owned registry sentinel survived. REMOVE deleted only the selected service, executable and adjacent database, leaving the nonempty directory. Both disposable services were absent after cleanup.
- `rg -n 'taskkill|killProcess2|killService|CreateToolhelp32Snapshot|system\(' meshreset/main.c` returned no matches (exit 1).
- `make linux ARCHID=6` returned 0, with warnings in existing unrelated sources. `make test` returned 0 but reported no work (`Nada a ser feito para 'test'`); it did not execute a Linux test suite on this inherited branch. `make clean` returned 0; the generated Linux executable was also removed.
- First Windows build exposed Winsock 1/2 header collisions in the new native dependency closure. Project-wide forced inclusion of `winsock2.h` resolved them. The successful retry initially wrote under the project directory; moving the conditional SolutionDir fallback before default props restored the required root Release output.
- Windows PowerShell 5.1 strips embedded quotes passed directly to `sc.exe`; the fixture uses explicit `ProcessStartInfo.Arguments` quoting. Initial fixture failures cleaned their owned services and directories before retry.
- This plan was not present in the inherited worktree; the assigned source plan was copied into the scoped path to retain this execution evidence. `plans/README.md` remains untouched.
- Runtime validation covers Windows Release x64 only. Win32/Debug runtime, debugger/module-path inspection, Application Verifier, and live production installations were not exercised. XP compatibility is intentionally not retained by the v143/10.0 retarget. No embedded JavaScript refresh was needed.
