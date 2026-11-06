# Plan 029: Release Windows native resources and enable explicit exploit mitigations

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report; do not improvise. When done, update the status row in `plans/README.md`, unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/win-tasks.js modules/win-wmi.js modules/user-sessions.js modules/win-registry.js modules/monitor-info.js modules/notifybar-desktop.js modules/wifi-scanner-windows.js modules/win-certstore.js modules/win-crypto.js modules/util-descriptors.js modules/heci.js modules/smbios.js modules/clipboard.js meshservice/MeshService-2022.vcxproj meshconsole/MeshConsole-2022.vcxproj microstack/ILibParsers.c microscript/ILibDuktape_Polyfills.c test/windows/native-resources.test.js test/windows/native-resources.ps1 test/windows/dump-policy.c plans/029-windows-com-wmi-handles-and-build-hardening.md plans/README.md`
> Compare changed files against Current state. Expected prerequisite changes must be reconciled explicitly; stop on any unexplained mismatch.

## Status

- **Priority**: P3
- **Effort**: M
- **Risk**: LOW
- **Depends on**: 020 (DLL search and /DEPENDENTLOADFLAG); 015 is Linux hardening only, not a duplicate
- **Category**: bug + security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Long-lived Windows agents leak COM interfaces, native allocations and handles in repeatable inventory and UI paths. Unbounded WMI waits and unchecked native lengths can freeze or corrupt the process. Explicit CFG/SDL settings and smaller protected crash dumps reduce exploitation and disclosure without changing remote protocol behavior.

## Current state

All paths are relative to `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces. Preserve the surrounding function layout. JavaScript executes in Duktape: use ES5 and flat `require('name')`, not Node-only APIs. The excerpts below are source observations, not runtime verification.

### COM and native-result ownership

- `modules/win-tasks.js:709-711` calls a method after releasing the interface:
  ```js
  regInfo.funcs.Release(regInfo.Deref()); // Not needed going forward
  hr = regInfo.funcs.put_Author(regInfo.Deref(), GM.CreateVariable(options.author, {wide: true}));
  ```
  `:664-672` declares principal, taskSettings, triggerCollection, unknownTrigger, timeTrigger, actionCollection, taskAction, execAction and registeredTask. Final cleanup at `:922-923` releases only rootFolder and task. `taskObject` finalization at `:530-537` releases `_rf`/`_ts`, not `_task`; run at `:526-527` obtains a running task pointer.
- `modules/win-wmi.js:423` loops on `Next(results.Deref(), WBEM_INFINITE, 1, result, returnedCount)`. At `:244-247` GetNames returns a SAFEARRAY accessed with SafeArrayAccessData; per-property VARIANT `tmp1` at `:261-262` is not cleared before the loop ends at `:362-363`. Property-array access at `:279` also lacks unaccess. Query failure at `:411,415` throws before success-only releases at `:428-430`.
- `modules/user-sessions.js:203` calls `OpenProcess(PROCESS_QUERY_INFORMATION, 1, pid)`. Throws at `:217,220` bypass `CloseHandle(token.Deref())` and `CloseHandle(h)` at `:228-229`. Session enumeration obtains per-session attributes at `:295-296` before its sole WTSFreeMemory at `:301`.
- `modules/win-registry.js:124-129` allocates `achClass`/`achKey` with 1024 bytes, `achValue` with 32768 bytes, but writes 1024 into the WCHAR class count. Name counts at `:145,154` also use bytes as characters.

### Other module resources and bounds

| File and real source excerpt | Resource / defect |
|---|---|
| `modules/monitor-info.js:108`: `callback: info._gm.GetGenericGlobalCallback(4)`; enumeration ends at `:136-142` without close | Global callback listener retained per enumeration |
| `microscript/ILibDuktape_GenericMarshal.c:2924`: `ILibDuktape_CreateInstanceMethod(ctx, "close", ILibDuktape_GenericMarshal_GlobalCallback_close, 0);` | Existing callback.close API; its body at 2353-2362 removes the global listener; no new release API needed |
| `modules/notifybar-desktop.js:159`: `gdip.GdiplusStartup(gdipToken, startupinput, 0);`; `:196`: `scaledhbitmap._token = gdipToken;` | Startup token, IStream, graphics, nb and intermediate HBITMAP need explicit ownership; returned scaled bitmap must remain alive |
| `modules/wifi-scanner-windows.js:20-24`: WlanEnumInterfaces, read count, then unconditional `Deref(8, 532)` | Zero interfaces dereferenced; these are actual line numbers, not the audit's 383+ |
| `wifi-scanner-windows.js:94-98`: read totalSize/numItems then `for (i = 0; i < numItems; ++i)` and `Deref(8 + (360 * i), 360)` | Native allocation bounds and implicit global; WLAN lists never freed |
| `wifi-scanner-windows.js:127,133`: unchecked WlanOpenHandle/WlanRegisterNotification | Owned client handle and callback need orderly release; GetConnectedNetwork also owns lists/query data at 142-160 |
| `modules/win-certstore.js:91-104`: OpenCryptoProvider, OpenStore, CertFindCertificateInStore, return loaded certificate | Cert context must be freed after copying its bytes; actual file has 115 lines, not audit's 169+ |
| `modules/win-crypto.js:287`: `var pCert = this._Crypt32.CertCreateSelfSignCertificate(...)`; `:373`: `return (pCert);` | Returned certificate is still used for signMessage and borrowed views at 308-319; freeing at function return would introduce UAF |
| `modules/util-descriptors.js:208`: `return (this.kernel32.OpenProcess(SYNCHRONIZE, 0, pid));` | Returns ownership, not proof of an internal leak; NULL return must be recognized and an explicit close/finalizer contract supplied |
| `modules/heci.js:256`: `deviceDetail = NULL;` | JavaScript ReferenceError before SetupDiDestroyDeviceInfoList at 261 |
| `modules/smbios.js:115-127`: size query, second read, `var length = buffer.Deref(4, 4)...`, `pbyte = buffer.Deref(8, length);` | Does not bound length by actual bytes returned |
| `modules/clipboard.js:701`: `user32.OpenClipboard(0);`; `:717-718`: reject and return before CloseClipboard at 722 | Clipboard can remain locked on non-text input |
| `clipboard.js:708-710`: GlobalLock, `_size = -1`, Wide2UTF8 | Unbounded UTF-16 read; writes at 747-758 lack allocation/open/transfer checks |

### Build and dump defaults

- `meshconsole/MeshConsole-2022.vcxproj:272-283` sets compile options and `<AdditionalOptions> /ignore:4099 %(AdditionalOptions)</AdditionalOptions>`. The service has the same linker pattern at `meshservice/MeshService-2022.vcxproj:179`. Searching both project files finds no `ControlFlowGuard` or `SDLCheck` property. These are project observations, not proof of generated compiler defaults. Confirm effective commands on the VM.
- `plans/015-build-hardening-flags.md:70,92` explicitly excludes Windows project files. Plan 020 owns `/DEPENDENTLOADFLAG`; retain its option and inherited `%(AdditionalOptions)`.
- `microstack/ILibParsers.c:2711` creates the dump with `FILE_SHARE_READ` and NULL security attributes. At `:2716-2723`, MiniDumpWriteDump includes:
  ```c
  MiniDumpWithIndirectlyReferencedMemory |
  MiniDumpWithPrivateReadWriteMemory |
  MiniDumpWithDataSegs |
  MiniDumpWithHandleData |
  MiniDumpWithFullMemoryInfo |
  MiniDumpWithThreadInfo |
  MiniDumpWithUnloadedModules
  ```
  The open result and dump result are not checked. Smaller dumps can still contain sensitive stack data, so changing flags alone is not access control.

The service project declares `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>` at `meshservice/MeshService-2022.vcxproj:105`, and `<TargetName>MeshService64</TargetName>` at `:139`. The Release x64 binary is therefore `C:\build\029-windows-com-wmi-handles-and-build-hardening\Release\MeshService64.exe`.

## Commands you will need

Run Linux commands from the implementation worktree root. In the sync command replace `<worktree>` with its absolute path. Windows SSH uses `cmd.exe`, not a POSIX shell. Commands below are executor gates; the advisor ran no builds or VM tests.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync worktree to VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/029-windows-com-wmi-handles-and-build-hardening/` | Exit 0; current worktree copied |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/029-windows-com-wmi-handles-and-build-hardening` | Use only if VM lacks rsync; destination must be absent first to avoid nesting or stale files |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\029-windows-com-wmi-handles-and-build-hardening && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0 and `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\029-windows-com-wmi-handles-and-build-hardening\Release\MeshService64.exe -info"` | Agent information, exit 0 |
| Patch scope | `git diff --check && git diff --name-only` | No whitespace errors; only Scope files changed |
| CFG header | In the VM VS developer shell: `dumpbin /headers Release\MeshService64.exe` | Guard CF appears |
| CFG load config | In the same shell: `dumpbin /loadconfig Release\MeshService64.exe` | CFG instrumented/function-table metadata appears |
| Live resources | In branch root on VM: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').live(100,100);"` | tasks=100 wmi=100 PASS; flat handle count |

The VM is Windows 11 IoT x64 with Git 2.47, Visual Studio 2022 Build Tools/MSVC 14.44 and the Windows 11 SDK. Its existing `C:\build\master` clone is the baseline, not the output directory for this branch. Never mark this Windows-touching plan DONE without the VM msbuild gate passing.

## Scope

**In scope** (the only files to modify):
- `modules/win-tasks.js`
- `modules/win-wmi.js`
- `modules/user-sessions.js`
- `modules/win-registry.js`
- `modules/monitor-info.js`
- `modules/notifybar-desktop.js`
- `modules/wifi-scanner-windows.js`
- `modules/win-certstore.js`
- `modules/win-crypto.js`
- `modules/util-descriptors.js`
- `modules/heci.js`
- `modules/smbios.js`
- `modules/clipboard.js`
- `meshservice/MeshService-2022.vcxproj`
- `meshconsole/MeshConsole-2022.vcxproj`
- `microstack/ILibParsers.c`
- `microscript/ILibDuktape_Polyfills.c`
- `test/windows/native-resources.test.js`
- `test/windows/native-resources.ps1`
- `test/windows/dump-policy.c`
- `plans/029-windows-com-wmi-handles-and-build-hardening.md`
- `plans/README.md`

**Out of scope**: unrelated platform behavior, vendored dependencies, broad cleanup, new public APIs unless expressly listed below, and fixes owned by the prerequisite plans. Preserve unrelated user changes. New test files listed here are to be created by the executor, not assumed to exist.

## Git workflow

- Branch: `advisor/029-windows-com-wmi-handles-and-build-hardening`. Use a separate worktree based on the integration revision containing the dependencies.
- Commit per logical unit, using `windows: release Windows native resources and enable explicit exploit mitigations (#029)`.
- Do not push or open a PR unless instructed.
- Record actual gate output and limitations in this plan. Update only this row in the index, or let its assigned owner do so.

## Steps

### Step 1: Make task COM ownership explicit

In addTask, keep regInfo alive through put_Author. Use one try/finally cleanup with null/unacquired sentinels, releasing acquired interfaces in reverse order exactly once: registeredTask, execAction, taskAction, actionCollection, timeTrigger, unknownTrigger, triggerCollection, taskSettings, principal, regInfo, task, rootFolder and taskService. QueryInterface outputs are separately owned references even when identity is equal. Remove scattered releases superseded by the finally block. Capture each HRESULT before branching so errors name the failing call.

Give taskObject an idempotent close used by its finalizer; release the registered task plus folder/service references. Release the temporary running-task interface returned by Run after use. Keep returned objects alive until caller closure/finalization; never eagerly release a still-exposed pointer.

Create `test/windows/native-resources.test.js` as an ES5 assertion runner. Mock COM vtables to record acquisition/method/release order and inject failure after each acquisition. Require zero outstanding references and no method calls after Release on every path.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').tasks();"` → `tasks PASS`, no outstanding owned reference in any injected path.

### Step 2: Bound WMI enumeration and release each result correctly

Wrap locator/services/enumerator and each returned IWbemClassObject in finally cleanup. For property conversion, initialize and VariantClear each VARIANT after copying data into JS-owned values. Unaccess every successfully accessed SAFEARRAY. Destroy GetNames' caller-owned array; do not separately SafeArrayDestroy a VARIANT-owned array that VariantClear will destroy. Do not Release borrowed callback objects in queryAsync without checking its COM AddRef contract. Share corrected conversion ownership between query and queryAsync.

Use WBEM_FLAG_RETURN_IMMEDIATELY | WBEM_FLAG_FORWARD_ONLY for synchronous query enumeration and finite Next timeouts. Set a 10-second overall enumeration deadline and 1000 ms per Next. Handle WBEM_S_TIMEDOUT explicitly: retry only within deadline, then throw a timeout, not a partial successful array. Check returnedCount and HRESULT separately; WBEM_S_FALSE may accompany a final result. Report ConnectToServer/ExecQuery failures with cleanup. These changes bound enumeration waits, not a provider blocking ConnectServer itself; do not claim full asynchronous cancellation.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').wmi();"` → `wmi PASS` for scalar/BSTR/array properties, failed calls, final partial result and deadline. Every allocated VARIANT/SAFEARRAY/interface is released once with no double free.

### Step 3: Close session handles and correct WCHAR capacities

Wrap getProcessOwnerName process/token handles in try/finally, open process handles non-inheritable, and preserve errors. Wrap WTSEnumerateSessions output in finally; tolerate a disappearing individual session without leaking the whole enumeration allocation, while propagating unrelated API failures. Do not redesign session lock-state tracking in this plan.

In win-registry, pass WCHAR capacities equal to byte capacity divided by two to RegQueryInfoKeyW/RegEnumKeyExW/RegEnumValueW, resetting in/out counts each call. Handle ERROR_MORE_DATA by a bounded resize/retry or explicit error; do not silently truncate names or change byte-sized value-data parameters into characters.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').sessionsAndRegistry();"` → `sessionsAndRegistry PASS`, injected failure after each handle acquisition leaves none open, disappearing session frees WTS memory, WCHAR writes stay inside sentinel buffers.

### Step 4: Release UI and WLAN resources without freeing callbacks in flight

For monitor-info, invoke the existing callback.close() in finally after EnumDisplayMonitors returns; remove per-call references after copying results. For notifybar getScaledImage, release IStream, graphics, temporary images and intermediate HBITMAP on success/error. Shutdown GDI+ after all GDI+ images/graphics are gone. Keep the returned HBITMAP owned by its existing display consumer until that consumer deletes it; remove an unnecessary retained startup token if its lifetime no longer serves a purpose.

For wifi-scanner, check every native result before pointer use; return an empty/no-interface result without dereferencing entry zero. Bound BSS entry count by `(totalSize - 8) / 360` after checking totalSize >= 8; validate SSID length within its fixed storage and declare loop index locally. Free interface lists, BSS lists and query buffers with WlanFreeMemory after copying. Add idempotent shutdown that unregisters notifications before releasing callback state and closes the WLAN client handle once; use it in module finalization. Do not close a live scanner after one scan. Preserve callback storage until unregister guarantees callbacks have drained.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').uiAndWifi();"` → `uiAndWifi PASS`, zero-interface and API-failure cases do not dereference NULL, 100 monitor calls leave no global callback listeners, 100 image cycles return GDI counts to baseline.

### Step 5: Close certificates and returned process handles at their true ownership boundary

In win-certstore.GetCertificate copy certificate bytes into JS-owned memory before freeing certctx; close store and provider on both success and failure. Its existing close methods must become idempotent so explicit close plus finalization is safe. Do not close a store before borrowed certificate data is copied.

In win-crypto.makeCert retain pCert for the returned object's lifetime; add idempotent close/finalizer that releases the certificate context and only the private-key handle whose needFree contract transfers ownership. Distinguish CNG NCryptFreeObject from legacy CryptReleaseContext using keySpec. Ensure exposed public-key/certificate views cannot outlive freed native storage: copy data intended for independent use, keep dependent views anchored to their owner, and reject methods after close. Do not delete the module or broaden into its unrelated date/extension bugs.

For util-descriptors.getProcessHandle, normalize native NULL to a failure and document ownership in its return contract. Add idempotent close/finalizer to the returned handle while preserving its native-marshalling usability. Search all call sites before changing it; the audit did not establish an internal leak merely because a handle is returned. Migrate any actual caller in this repository; if that requires out-of-scope files, STOP and list them.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').certificatesAndHandles();"` → `certificatesAndHandles PASS`, explicit close/finalizer double invocation frees once, methods after close fail, copied bytes remain readable, NULL process handle is rejected.

### Step 6: Correct HECI failure and reject invalid firmware spans

In heci's descriptorPath, replace JavaScript NULL with null and protect the acquired deviceInfo list with finally around enumeration. Preserve the existing unable-to-acquire error and close the list exactly once on all exits. Do not pull the separate overlapped-I/O teardown redesign into this typo/lifetime fix.

In smbios.get on Windows, require initial size >= 8, a valid second-call written count in [8,size], and firmware length <= written-8 before Deref. If the table grew between calls, fail safely rather than reading the original allocation as the larger size. Reject an invalid advertised length instead of manufacturing a successful truncated table. Bound parsing to the validated slice. Declare local temporary variables rather than leaking state between calls.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').hardwareBounds();"` → `hardwareBounds PASS` for SetupDi failure, zero/short firmware response, growth between calls, oversized header length and valid table. Hardware not present on the VM does not block these native-return mock tests; do not claim real AMT testing.

### Step 7: Always release clipboard ownership and bound UTF-16 reads

In win_readtext check OpenClipboard and every native handle. Put CloseClipboard in finally only when open succeeded; unlock only after successful GlobalLock. Bound UTF-16 text by GlobalSize, require an even-size valid span and a NUL terminator within it, and copy text before unlock. Nontext input must reject without retaining the clipboard.

In win_copytext check GlobalAlloc/GlobalLock/OpenClipboard/EmptyClipboard/SetClipboardData. Until SetClipboardData succeeds, the allocated HGLOBAL remains ours and must be freed on error. After success Windows owns it: do not free it. Preserve the existing API result shape while surfacing native failure.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').clipboard();"` → `clipboard PASS`; a second OpenClipboard succeeds after a rejected nontext read, all injected failed writes free local memory once, successful transfer does not free OS-owned memory.

### Step 8: Enable explicit compiler and linker mitigations in current projects

Add ControlFlowGuard=Guard and SDLCheck=true to the current service and console project compile settings. Ensure CFG is also enabled at link time; inspect effective cl/link commands rather than assuming a compile-only flag is sufficient. Explicitly retain BufferSecurityCheck, randomized base, DEP and high-entropy VA appropriate to architecture; preserve inherited options and 020's /DEPENDENTLOADFLAG. Apply to supported 2022 configurations, with the Release x64 VM build the mandatory exercised gate. Do not silently disable /sdl warnings or CFG to make the build pass. Do not upgrade old MeshReset v140_xp, manifests or vendored OpenSSL libraries in this plan; report incompatible binaries as a STOP.

**Verify**: Run the exact Windows build with an additional `/v:diag` log when inspecting options → cl includes `/guard:cf /sdl`, link includes CFG and the retained dependent-load flag. In the VS developer environment, `dumpbin /headers Release\MeshService64.exe` → `Guard CF` present; `dumpbin /loadconfig Release\MeshService64.exe` → CFG instrumentation/function-table metadata present. Repeat for the console output determined from its TargetName. Do not equate project XML presence with binary evidence.

### Step 9: Write minimal protected crash dumps

In ILib_WindowsExceptionDebugEx use MiniDumpNormal by default, not private-memory/data-segment/indirect-memory expansion flags. Keep the existing explicit coredump enablement; add no automatic full-memory fallback. Build a protected SYSTEM/Administrators-only DACL using well-known SIDs, no inherited read grants, no file sharing, and validate CreateFileW against INVALID_HANDLE_VALUE. Ensure an existing dump cannot retain a permissive old DACL: set/verify security before writing, or fail closed. Reject reparse-point destinations and avoid truncating a pre-existing untrusted target before validating it. Check MiniDumpWriteDump, close only valid handles, and report fixed errors without memory contents. Preserve process termination behavior after exceptions.

Create test/windows/dump-policy.c to call the real dump path in a disposable process with synthetic marker data and a test-only controlled exception. PowerShell runs it in an isolated test directory, checks that private-memory flags are absent from MINIDUMP_HEADER flags and that the file DACL is protected SY/BA-only. Include pre-existing permissive file, failed open, and symlink/reparse cases. Do not use a real agent identity/database or upload dumps.

**Verify**: `powershell -NoProfile -File test\windows\native-resources.ps1 -Case Dump` → `Dump PASS`, restricted ACL, minimal flags, no untrusted target modified, all dump files removed after inspection.

### Step 10: Re-embed and run one-process resource loops and binary gates

Create test/windows/native-resources.ps1 to compile the Windows dump runner and orchestrate every named ES5 test under the built Duktape agent. Re-embed all changed modules by basename into ILibDuktape_Polyfills.c before the final build, preserving unchanged embedded modules.

The ES5 live runner performs ten warm-up task/WMI operations, records GetProcessHandleCount, then performs 100 addTask/getTask/close/deleteTask cycles with unique `MeshTestResource-<pid>-<iteration>` names and 100 WMI `query('ROOT\\CIMV2', 'SELECT Caption FROM Win32_OperatingSystem', ['Caption'])` calls in the same process. Task action is `process.env.windir + '\\System32\\cmd.exe'` with harmless arguments `['/c','exit','0']`; set an explicit valid future startTime/endTime rather than the module's expired 2021 defaults. Do not run tasks unless needed to test Run; any run case must use that harmless action. Delete each task in finally and close task objects explicitly. Use a 120-second outer timeout.

Capture handle counts after warm-up and after operations 25,50,100 following the same cleanup/GC settling interval; require no growth between post-warm-up samples. Also retain the COM mock reference-balance tests: COM heap leaks do not necessarily appear in process handle count. Report private-byte observations separately without inventing a precise zero-allocation guarantee.

**Verify**: `Release\MeshService64.exe -exec "require('test/windows/native-resources.test.js').live(100,100);"` → `tasks=100 wmi=100 PASS`, flat post-cleanup handle samples and no residual test tasks. `powershell -NoProfile -File test\windows\native-resources.ps1 -Case All` → all named cases PASS. Run final exact VM build, -info and dumpbin gates; no Windows-touching DONE without them.

## Test plan

- ES5 mocked-native regression groups cover every acquisition failure, ownership transfer, post-close method, buffer sentinel and timeout boundary listed above. No mock substitutes for the mandatory VM binary and live loop gates.
- The one-process live test performs 100 task cycles and 100 WMI queries after warm-up, checking handle samples at fixed cleanup points. Verify no task with its unique test prefix remains.
- No WLAN adapter or AMT hardware is required for zero-interface/failure mocks. Report real WLAN/AMT behavior as unverified if absent.
- Dump tests use a disposable synthetic process and remove dumps. Get-Acl and MINIDUMP_HEADER checks are mandatory; small files alone do not prove data minimization.
- Retain inherited build flags from 020 and verify actual binary CFG metadata. ARM64/Win32 compile settings are updated consistently but only claim platform builds actually run.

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
- WMI array ownership cannot be distinguished between GetNames and VARIANT-owned arrays, or an async callback's reference ownership is uncertain; do not guess a Release.
- Native callback unregister does not guarantee no callback remains in flight; do not free WLAN callback storage early.
- Returned certificate/process-handle consumers require a different lifetime contract or changes outside Scope.
- CFG or /sdl cannot build against the bundled libraries/toolchain without disabling protections or broad unrelated edits.
- A dump target cannot be secured before truncation, or test cleanup cannot remove synthetic dumps/tasks.
- A finite Next timeout is being presented as a complete timeout for ConnectServer/ExecQuery: this plan does not establish that guarantee.

## Maintenance notes

Every returned native pointer needs an explicit owner and an idempotent close boundary; finalizers are backup, not deterministic test cleanup. Re-embed all changed modules/*.js into microscript/ILibDuktape_Polyfills.c before PR. Plan 020's DEPENDENTLOADFLAG must survive project edits, and plan 015 owns Linux hardening. Smaller dumps still contain stacks and require protected ACLs. Do not expand this plan into HECI overlapped-I/O redesign, session lock semantics, firmware inventory policy, or old-toolset migration.
