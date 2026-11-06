# Plan 026: Fail closed on signed configuration and protect registry identity

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report; do not improvise. When done, update the status row in `plans/README.md`, unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/win-authenticode-opus.js meshcore/agentcore.c meshcore/wincrypto.cpp meshcore/wincrypto.h microscript/ILibDuktape_Polyfills.c test/windows/msh-registry.test.js test/windows/msh-registry.ps1 plans/026-msh-signature-fail-open-and-embedded-msh.md plans/README.md`
> Compare changed files against Current state. Expected prerequisite changes must be reconciled explicitly; stop on any unexplained mismatch.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: 005 (C ServerID lock), 006 (hex MSH bounds), 013 (PE bounds); reconcile their integration first
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

A signature-locked executable currently skips its lock checks when required configuration fields are absent. Embedded configuration lengths also reach seeks and allocation without file-size validation. Registry publication can retain stale identity values and inherits permissions rather than enforcing a deliberate policy.

## Current state

All paths are relative to `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces. Preserve the surrounding function layout. JavaScript executes in Duktape: use ES5 and flat `require('name')`, not Node-only APIs. The excerpts below are source observations, not runtime verification.

- `modules/win-authenticode-opus.js:137-155` is the installer-side signature lock check:
  ```js
  if(value!=null)
  {
      var msh = _MSH();
      if(msh!=null)
      {
          if(msh.MeshServer && msh.ServerID)
          {
              var res1 = require('http').parseUri(msh.MeshServer);
              if(res1!=null)
  ```
  Both a missing MSH and a missing field bypass comparisons. A failed URI parse also bypasses them. Preserve unlocked binaries: `locked()` returns `null` at `:121` when no lock is present.
- `meshcore/agentcore.c:4633-4646`, embedded MSH extraction:
  ```c
  fseek(tmpFile, -16, SEEK_END);
  ignore_result(fread(ILibScratchPad, 1, 16, tmpFile));
  ```
  ```c
  mshLen = ntohl(mshLen);
  fseek(tmpFile, -4 - mshLen, SEEK_CUR);
  data = (char*)ILibMemory_SmartAllocate(mshLen);
  if (eMSH != NULL) { *eMSH = data; }
  if (fread(data, 1, mshLen, tmpFile) == mshLen)
  ```
  This is the extraction path, not the PE hash parser owned by 013. `plans/013-atomic-self-update.md:57` explicitly covers PE offsets and embedded-length subtraction in hashing.
- `meshcore/agentcore.c:4718-4721` calls `util_hexToBuf(val + 2, valLen - 2, ILibScratchPad2)`. This separate hex bound is already assigned to `plans/006-control-channel-hardening.md:137-147`; verify that dependency rather than implement it twice.
- Registry publication at `meshcore/agentcore.c:5515` uses `RegCreateKeyW(agentHost->runningAsConsole == 0 ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, wstr, &hKey)`. The comment at `:5501` says the values let other applications inspect the agent.
- `agentcore.c:5535`: `else { RegDeleteKeyA(hKey, "NodeId"); }`. The same misuse occurs for `MeshId` at 5543, 5554, 5556; `MeshServerUrl` at 5562; `MeshServerId` at 5564; `Proxy` at 5566; `Tag` at 5568; and `DiagnosticAgentNodeId` at 5583. **There are nine call sites, not eight.** All are value deletion, not subkey deletion.
- `meshcore/wincrypto.cpp:65,81` creates `Software\Open Source\MeshAgent2` using `RegCreateKeyW`. The setters omit string terminators:
  ```c
  RegSetValueExW(hKey, name, 0, REG_SZ, (BYTE*)value, (DWORD)(wcslen(value) * 2));
  ```
  (`:71`); ANSI uses `(DWORD)strlen(value)` at `:87`. Readers allocate exactly `len` at `:104,122`, including legacy unterminated values.
- `modules/code-utils.js:325-333` implements `shrink(options)`, defaulting `expandedPath` to `modules_expanded`, `filePath` to `microscript/ILibDuktape_Polyfills.c`, and `modulesPath` to `modules`. `meshservice/ServiceMain.c:597-600` maps `-import` to this function. Never use an incomplete expanded directory: the generated body is replaced, not patched.

The service project declares `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>` at `meshservice/MeshService-2022.vcxproj:105`, and `<TargetName>MeshService64</TargetName>` at `:139`. The Release x64 binary is therefore `C:\build\026-msh-signature-fail-open-and-embedded-msh\Release\MeshService64.exe`.

## Commands you will need

Run Linux commands from the implementation worktree root. In the sync command replace `<worktree>` with its absolute path. Windows SSH uses `cmd.exe`, not a POSIX shell. Commands below are executor gates; the advisor ran no builds or VM tests.

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync worktree to VM | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/026-msh-signature-fail-open-and-embedded-msh/` | Exit 0; current worktree copied |
| Sync fallback | `scp -r <worktree> agente@100.75.113.61:C:/build/026-msh-signature-fail-open-and-embedded-msh` | Use only if VM lacks rsync; destination must be absent first to avoid nesting or stale files |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\026-msh-signature-fail-open-and-embedded-msh && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0 and `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\026-msh-signature-fail-open-and-embedded-msh\Release\MeshService64.exe -info"` | Agent information, exit 0 |
| Patch scope | `git diff --check && git diff --name-only` | No whitespace errors; only Scope files changed |


The VM is Windows 11 IoT x64 with Git 2.47, Visual Studio 2022 Build Tools/MSVC 14.44 and the Windows 11 SDK. Its existing `C:\build\master` clone is the baseline, not the output directory for this branch. Never mark this Windows-touching plan DONE without the VM msbuild gate passing.

## Scope

**In scope** (the only files to modify):
- `modules/win-authenticode-opus.js`
- `meshcore/agentcore.c`
- `meshcore/wincrypto.cpp`
- `meshcore/wincrypto.h`
- `microscript/ILibDuktape_Polyfills.c`
- `test/windows/msh-registry.test.js`
- `test/windows/msh-registry.ps1`
- `plans/026-msh-signature-fail-open-and-embedded-msh.md`
- `plans/README.md`

**Out of scope**: unrelated platform behavior, vendored dependencies, broad cleanup, new public APIs unless expressly listed below, and fixes owned by the prerequisite plans. Preserve unrelated user changes. New test files listed here are to be created by the executor, not assumed to exist.

## Git workflow

- Branch: `advisor/026-msh-signature-fail-open-and-embedded-msh`. Use a separate worktree based on the integration revision containing the dependencies.
- Commit per logical unit, using `windows: fail closed on signed configuration and protect registry identity (#026)`.
- Do not push or open a PR unless instructed.
- Record actual gate output and limitations in this plan. Update only this row in the index, or let its assigned owner do so.

## Steps

### Step 1: Enforce the signed lock before accepting configuration

In `checkMSH`, when a parsed signature lock exists, require a non-null MSH object and non-empty string `MeshServer` and `ServerID`. Reject URI parse failure, missing host, host mismatch, and ID mismatch. Compare case-insensitively as today. Do not turn malformed signed lock metadata into an unlocked result; distinguish genuinely absent lock from malformed lock syntax. Preserve no-lock behavior. Use fixed errors that do not print configuration values.

Create `test/windows/msh-registry.test.js`, an ES5 assertion runner. Stub the signature-reader export and `_MSH` to exercise the real `checkMSH`, restoring originals in `finally`. Cover null MSH, each absent/empty/non-string field, malformed URI, wrong host, wrong ID, matching lock with mixed case, and an unsigned/unlocked binary. Do not require a production signing certificate.

**Verify**: On the VM, from its branch root, `Release\MeshService64.exe -exec "require('test/windows/msh-registry.test.js').lockTests();"` → `lockTests PASS`, exit 0. If file-path require is unsupported, register the test's source under a flat basename using `addModule`, then require that basename; do not run tests in Node as a substitute.

### Step 2: Bound the embedded MSH extraction before allocation or file writes

In the embedded extraction function surrounding agentcore.c:4620, obtain file size with a checked 64-bit seek/tell. Require at least 20 bytes before reading the GUID and uint32 network-order length. Require `0 < length <= fileSize - 20` and representability in every downstream signed length/allocation API. Compute the absolute payload offset from validated unsigned values. Check seek and exact-read results. Keep `*eMSH` null until the entire payload succeeds, free partial buffers on failure, and never create/truncate an external `.msh` until input validation/read succeeds. Preserve the existing trailer layout and allocator family. Do not change PE hashing or reimplement plan 006's hex policy.

Add generated disposable executable-copy fixtures in `test/windows/msh-registry.ps1`: no trailer, short trailer, valid GUID with zero, 0xFFFFFFFF, length greater than available bytes, truncated payload, and a valid small MSH. Exercise the real extraction path with these copies and isolated databases; malformed cases must return a configuration error without creating a `.msh` or allocating from the invalid length. Use synthetic configuration only.

**Verify**: `powershell -NoProfile -File test\windows\msh-registry.ps1 -Case Embedded -Agent Release\MeshService64.exe` on the VM → `Embedded PASS`, exit 0. `make linux ARCHID=6` → exit 0 because this extraction function is shared.

### Step 3: Delete values and write complete registry strings

Replace all nine listed `RegDeleteKeyA` calls with `RegDeleteValueA`. Treat `ERROR_FILE_NOT_FOUND` as an already-absent success. Check other errors without dumping values. Include the NUL in every affected REG_SZ write, both registry helper setters and agent publication. Harden the matching helper readers for older unterminated data: validate type and returned size, allocate an extra char/WCHAR terminator, and preserve the documented byte-count return convention after checking callers. Never delete whole registry subkeys as a workaround.

Extend the VM regression to seed each publication value, remove its source setting, and verify absence after publication; preserve a sibling sentinel value. Include ANSI/wide empty and non-ASCII string round trips, and a legacy unterminated REG_SZ fixture.

**Verify**: `powershell -NoProfile -File test\windows\msh-registry.ps1 -Case Values -Agent Release\MeshService64.exe` → `Values PASS`; `rg -n 'RegDeleteKeyA\(hKey' meshcore/agentcore.c` → no remaining value-deletion matches.

### Step 4: Give machine configuration keys an explicit protected DACL

Use a shared Windows-only key-opening helper in `wincrypto.cpp`/`wincrypto.h` for both publication and `wincrypto_setregistry*`. Create HKLM keys with `RegCreateKeyExW` plus explicit security attributes. Apply the protected DACL to existing keys too; creation security alone does not repair them. Use well-known SIDs, SYSTEM and built-in Administrators full control, no ordinary-user access, and no inherited grants. `Proxy` may contain credentials; granting Users read on this unchanged value set would not fix the disclosure. Keep HKCU console behavior user-owned and unchanged. Preserve values and key names. Request only needed registry rights. ACL construction/application failure must prevent publication, close/free resources, and return/log an actionable fixed error.

Before enforcing the policy, trace reads of both key paths. If a supported unprivileged consumer requires these values, STOP rather than silently making a public copy of secrets. Existing inherited read access is not evidence that it is required.

Create the disposable test service/configuration using the service-manager API in the test runner, then always stop/uninstall it in `finally`. Snapshot only test-owned keys. Query both fresh and pre-existing permissive test keys; verify inheritance protection and only SY/BA grants. Test standard-user access denied through a temporary non-admin VM account and remove that account afterwards. Do not print stored configuration.

**Verify**: `powershell -NoProfile -File test\windows\msh-registry.ps1 -Case Acl -Agent Release\MeshService64.exe` → `Acl PASS`. On the VM, `reg query "HKLM\Software\Open Source\MeshTest"` → test key present while installed; `powershell -NoProfile -Command "(Get-Acl 'Registry::HKEY_LOCAL_MACHINE\Software\Open Source\MeshTest').Sddl"` → protected DACL with SY/BA only. Repeat for `MeshAgent2` only if created by the test; never remove a pre-existing non-test key.

### Step 5: Re-embed and run the final platform gates

Export the complete current embedded set, replace only `win-authenticode-opus` with its reviewed source, and import with `code-utils.shrink`. Preserve all other modules. Rebuild Linux, sync the worktree, run the exact Windows build and `-info` commands above, then run all regression cases and service cleanup.

**Verify**: `powershell -NoProfile -File test\windows\msh-registry.ps1 -Case All -Agent Release\MeshService64.exe` → all cases PASS and no test service/account/fixture remains; VM build → `0 Error(s)`; smoke → exit 0.

## Test plan

- Use new ES5 assertion runner and PowerShell orchestrator named in Scope; do not link Windows registry code into the Linux native harness.
- Test the actual embedded module after the final rebuild, not just the disk source.
- Required cases: missing signature-lock fields; null MSH; valid/unlocked cases; malformed trailer sizes; exact payload; nine stale-value deletions; NUL-safe strings; fresh and existing key ACLs; access denied for non-admin.
- The VM tests may create only uniquely named synthetic service/configuration resources. Snapshot test policy and clean up in `finally`.
- `reg query` alone does not prove ACL safety; require `Get-Acl` plus an access-denied check.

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
- A legitimate non-admin consumer requires the existing sensitive HKLM values; obtain a reviewed public/private split before proceeding.
- Plan 006's hex bound or plan 013's PE bound is absent: integrate its approved implementation, do not duplicate it here.
- The valid trailer layout differs from GUID + four-byte network-order length + preceding payload as observed; do not guess offsets.
- Tests cannot exercise real extraction or cannot restore their disposable registry/service state.

## Maintenance notes

Keep the signed lock distinct from ordinary unsigned configuration. Review DACL changes for existing keys, not merely newly created ones. Re-embed every `modules/*.js` change by basename into `microscript/ILibDuktape_Polyfills.c` before PR; the runtime uses that copy. The PE reader belongs to 013 and hex decoding to 006. Record runtime compatibility findings here without secrets.
