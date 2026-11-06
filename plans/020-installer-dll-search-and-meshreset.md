# Plan 020: Constrain DLL search and replace reset shell termination

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshservice/ServiceMain.c meshconsole/main.c meshreset/main.c meshservice/MeshService-2022.vcxproj meshconsole/MeshConsole-2022.vcxproj meshreset/MeshReset.vcxproj test/windows/installer-loader-reset.ps1`
> If any in-scope file changed, compare the Current state excerpts with live code. A mismatch is a STOP condition.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Unqualified DLL loads and taskkill commands allow ambient search paths to influence elevated utilities. Reset also kills by basename, risking unrelated processes. Restrict DLL resolution, identify service processes by SCM and full executable path, and fix the console base64 execution buffer while touching its startup path.

## Current state

The three entry points are `meshservice/ServiceMain.c:440` (`wmain`), `meshconsole/main.c:90-94` (Windows `wmain`, otherwise `main`), and `meshreset/main.c:316` (`main`). Keep C gnu99-compatible syntax, tabs, and Allman braces. Windows-only APIs require WIN32 guards in shared entry points.

```c
// meshservice/ServiceMain.c:143-146
_gdip = LoadLibraryExW(L"Gdiplus.dll", NULL, 0);
if (_gdip == NULL) { return; }
_shm = LoadLibraryExW(L"Shlwapi.dll", NULL, 0);
if (_shm == NULL) { FreeLibrary(_gdip); _gdip = NULL; return; }
// Existing safe pattern at :717 (also :755 and :1587)
HMODULE shCORE = LoadLibraryExA((LPCSTR)"Shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
// meshreset/main.c:122-132
void killProcess2(char *name)
{
    snprintf(ILibScratchPad2, sizeof(ILibScratchPad2), "taskkill /F /T /IM %s", name);
    system(ILibScratchPad2);
}
// ... killService similarly:
snprintf(ILibScratchPad2, sizeof(ILibScratchPad2), "taskkill /F /FI \"SERVICES eq %s\"", servicename);
system(ILibScratchPad2);
// meshreset/main.c:344-346, repeated at :381-383
killProcess("meshagent.exe");
killProcess2("meshagent.exe");
killService("Mesh Agent");
// meshconsole/main.c:151-154
if (argc > 2 && strcmp(argv[1], "-b64exec") == 0)
{
    integratedJavaScriptLen = ILibBase64Decode((unsigned char *)argv[2], (const int)strlen(argv[2]), (unsigned char**)&integratedJavaScript);
}
// microstack/ILibParsers.c:7611-7613
if(*output==NULL)
    if ((*output = (unsigned char*)malloc(((inputlen * 3) / 4) + 4)) == NULL) ILIBCRITICALEXIT(254);
out = *output;
```

The decoder reuses a non-NULL destination with no capacity argument. The console loads embedded script at `meshconsole/main.c:123`, so a longer base64 command can overwrite that allocation. Do not change the shared decoder (plan 011 owns shared small fixes); pass a separate NULL-initialized destination.

`MeshAgent-2022.sln:6-9` contains only MeshConsole-2022 and MeshService-2022; a solution build does NOT build MeshReset. `meshreset/MeshReset.vcxproj:16-18` explicitly declares `Release|x64`; `:65-69` uses `v140`, and `:51` selects SDK `8.1`. The available VM has VS 2022/SDK 11, so use command-line v143/SDK overrides for that separate gate rather than silently pretending the solution builds it. `:103` uses `$(SolutionDir)$(Configuration)\`; `:50` gives `ProjectName` MeshReset with no target-name override. Set `SolutionDir` explicitly for a predictable `Release\MeshReset.exe`.

`meshconsole/MeshConsole-2022.vcxproj:235-238` sets Release output to `$(SolutionDir)$(Configuration)\MeshConsole64.exe`; `:355-358` contains Link/AdditionalOptions, including `%(AdditionalOptions)`. Preserve inherited options when adding the flag.

## Commands you will need

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync disposable worktree | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/<branch-slug>/` | Exit 0; use `scp -r <worktree> agente@100.75.113.61:C:/build/<branch-slug>` if VM lacks rsync; do not overlay stale binaries |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\<branch-slug> && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\<branch-slug>\Release\MeshService64.exe -info"` | Agent info, exit 0 |

Replace `<worktree>` with the absolute disposable worktree path. Replace `<branch-slug>` with the branch name without `advisor/`. VM uses cmd.exe, not a POSIX shell. Run PowerShell blocks below in an elevated PowerShell session on that VM. Commands are executor gates, not claims of checks performed during planning.

The service output path follows `meshservice/MeshService-2022.vcxproj:105`, `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`, and `:137-139`, `<TargetName>MeshService64</TargetName>`.

Additional required gate after entering the VS developer environment and VM worktree:

| Purpose | Command | Expected on success |
|---|---|---|
| Reset baseline project gate | `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64` | Exit 0 if legacy v140/SDK 8.1 is installed; otherwise record missing-toolset error and use the next command |
| Reset installed-toolset gate | `msbuild meshreset\MeshReset.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:WindowsTargetPlatformVersion=10.0 /p:SolutionDir=C:\build\020-installer-dll-search-and-meshreset\ /m /v:m /nologo` | Exit 0, `0 Error(s)`, `Release\MeshReset.exe` exists |

Do not install the legacy toolchain or edit unrelated project settings to hide failures.

## Scope

**In scope** (the only files to modify):
- `meshservice/ServiceMain.c`
- `meshconsole/main.c`
- `meshreset/main.c`
- `meshservice/MeshService-2022.vcxproj`
- `meshconsole/MeshConsole-2022.vcxproj`
- `meshreset/MeshReset.vcxproj`
- `test/windows/installer-loader-reset.ps1` (create)

The reviewer owns the plan index unless explicitly delegated. Read-only evidence files outside this list must not change.

**Out of scope**: unrelated cleanup, Linux behavior changes, dependencies, server protocol changes, and fixes already owned by plans 002 (Digest), 004 (WebSocket), 005 (ServerID), 008 (KVM), 011 (microstack), 012 (Duktape spans), 013 (updates), and 014 (IPC authentication/framing). Do not duplicate those fixes.

## Git workflow

- Work from `/home/anderson/Desenvolvimento/oss/meshagent` in a disposable worktree.
- `git worktree add ../meshagent-020 -b advisor/020-installer-dll-search-and-meshreset HEAD`
- Commit logical units using `<area>: <summary> (#NNN)`, for example `windows: constrain dll search and replace reset shell termination (#020)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Establish secure DLL search before application initialization

Make `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)` the first Windows executable action in all three entry points, before argument conversion, script setup, UI, or service work. Check its result and exit nonzero with a diagnostic on failure. Change both explicit Gdiplus/Shlwapi calls to `LOAD_LIBRARY_SEARCH_SYSTEM32` as well. Do not assume this startup call protects load-time imports: add `/DEPENDENTLOADFLAG:0x800` to Link/AdditionalOptions for all configurations in each of the three in-scope projects, preserving `%(AdditionalOptions)` and existing flags. Do not add current directory/application directory fallback.

Create `test/windows/installer-loader-reset.ps1` with `-BuildRoot` parameter. Assert loader characteristics with `dumpbin /loadconfig` for all three outputs and exercise their normal startup. If runtime loading requires a non-system private dependency, STOP rather than broadening search.

**Verify**: run mandatory solution build and separate reset build below → both exit 0. From VS developer cmd, `dumpbin /loadconfig Release\MeshService64.exe Release\MeshConsole64.exe Release\MeshReset.exe` → dependent-load flag value `800` for each binary.

### Step 2: Replace reset shell/basename termination with verified SCM targets

Delete `killProcess2` and `killService` and remove basename-only `killProcess` termination. For the existing supported service names `Mesh Agent` and `Mesh Agent v2`, open SCM with minimum necessary rights, obtain configured binary path with `QueryServiceConfigW`, obtain PID with `QueryServiceStatusEx`, and request `ControlService(SERVICE_CONTROL_STOP)`. Wait with a finite deadline, honoring pending status/wait hints. Only if graceful stop times out should a process be considered for termination.

`OpenProcess` accepts a PID, not a path. Open the SCM-reported PID with query/synchronize/terminate rights and compare `QueryFullProcessImageNameW` against the canonical configured executable path before calling `TerminateProcess`. Handle quoted ImagePath and arguments using Windows command-line parsing, not a split on spaces. Recheck process/service identity before action to limit PID-reuse races. Refuse mismatches or ambiguous unquoted paths. Close every SCM/process handle. Never enumerate and kill all matching basenames. Preserve reset/remove semantics, only removing the target service's datastore core after its confirmed stop; derive the datastore path from the verified install path rather than editing a different hard-coded installation.

Extend the test to cover stopped/missing services, successful stop, timeout fallback, mismatched process path, custom install path, and an unrelated executable with the same basename that must survive. Use only disposable services/data. Fail reset rather than editing a live datastore when stopping fails.

**Verify**: `rg -n 'taskkill|killProcess2|killService|killProcess\("meshagent.exe"\)' meshreset/main.c` → no matches. Run the new PowerShell test → `LOADER_RESET_PASS`, exit 0.

### Step 3: Decode base64 into a separately owned buffer

At the console `-b64exec` branch, compute input size without truncating size_t to int. Reject lengths exceeding the decoder's safe int arithmetic bound (its allocation multiplies inputlen by three). Pass a new NULL-initialized heap pointer to `ILibBase64Decode`, leaving the embedded allocation untouched until decoding has succeeded. On success free the old embedded script and transfer the new pointer/length. On empty/invalid execution input, free the new allocation and return an error without executing the embedded fallback. Keep the shared decoder's existing tolerant-noise semantics; do not create a new parser policy. Ensure final cleanup frees the adopted script once.

Add a regression case that embeds a short script into a temporary console executable using the runtime's supported embedding mechanism, then passes a much larger valid `-b64exec` script that prints `B64_OVERRIDE_PASS`. Run under Application Verifier/page heap, or an MSVC AddressSanitizer build if available. Test ordinary unembedded base64, empty input, and `--no-embedded=1`. If the embedding mechanism is not discoverable in the checked-out runtime, STOP instead of claiming coverage from only the unembedded case.

**Verify**: run `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\installer-loader-reset.ps1 -BuildRoot .` → both `B64_OVERRIDE_PASS` and `LOADER_RESET_PASS`, exit 0 and no memory diagnostic.

### Step 4: Complete cross-platform and VM gates

Run the Commands table gates with final source, plus the separate reset gate. Run the marker test below from an attacker-controlled working directory; do not run it against any real agent installation. The reset tool must never execute the marker program.

**Verify**: Windows solution/reset builds and smoke pass, PowerShell regression exits 0, and `make linux ARCHID=6` exits 0.

## Test plan

The PowerShell test must use `try/finally` to remove only its disposable services and temporary files. Linux native tests cannot cover SCM or DLL search.

Concrete taskkill shadow test, run on the disposable VM only (PowerShell):

```powershell
$dir = Join-Path $env:TEMP ('mesh-reset-020-' + [guid]::NewGuid())
New-Item -ItemType Directory $dir | Out-Null
Add-Type -TypeDefinition 'public class Marker { public static void Main() { System.IO.File.WriteAllText("taskkill-ran.txt", "bad"); } }' -OutputAssembly (Join-Path $dir 'taskkill.exe') -OutputType ConsoleApplication
Push-Location $dir
try {
    & 'C:\build\020-installer-dll-search-and-meshreset\Release\MeshReset.exe' reset
    if (Test-Path .\taskkill-ran.txt) { throw 'Untrusted taskkill was executed' }
    'NO_TASKKILL_MARKER'
} finally {
    Pop-Location
    Remove-Item -Recurse -Force $dir
}
```

Expected `NO_TASKKILL_MARKER`, no marker file. Missing service may produce a controlled reset error; this marker test alone is not a functional reset test. Test valid reset/remove separately with a disposable service and datastore. Also place harmless invalid `Gdiplus.dll` and `Shlwapi.dll` beside the test CWD and verify startup still uses system DLLs (record loaded module paths with Process Monitor/debugger).

## Done criteria

- [ ] Mandatory Windows msbuild command exits 0 with `0 Error(s)` on the VM. Do not mark DONE without this gate.
- [ ] `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] Separate MeshReset Release|x64 build exits 0; output exists at `Release\MeshReset.exe`.
- [ ] All three binaries report dependent-load flag `0x800` and startup fails closed if DLL policy cannot be set.
- [ ] Marker test prints `NO_TASKKILL_MARKER`; unrelated same-basename process survives.
- [ ] Embedded-script base64 override regression passes under a memory checker.
- [ ] Reset/remove test cleans up every disposable service.
- [ ] `git diff --name-only` contains only in-scope files; reviewer updates the index or executor updates its assigned row.

## STOP conditions

- Current-state excerpts differ after the drift check.
- Any verification fails twice after a reasonable fix attempt.
- A necessary edit lies outside the Scope list.
- Target Windows versions require unsupported SetDefaultDllDirectories behavior; no unsafe compatibility fallback.
- MeshReset cannot build with v143/SDK override because an actual port is required; report exact errors, do not expand into a toolchain migration.
- A configured executable path is ambiguous or mismatches the SCM process; refuse termination.
- Embedded-console fixture or a Windows memory checker cannot be provisioned; do not mark the overflow regression covered.
- Tests would touch a production service or datastore.

## Maintenance notes

The legacy MeshReset project is not part of the 2022 solution; retain its explicit build gate. Command-line SDK/toolset override is validation, not an XP-support migration. Review ownership of decoded script buffers. Plan 013 owns PE/self-update bounds; do not duplicate it. Any later module changes must be re-embedded before PR.
