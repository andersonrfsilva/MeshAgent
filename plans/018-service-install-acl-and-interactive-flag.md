# Plan 018: Protect installed service files and remove interactive service mode

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/service-manager.js modules/agent-installer.js microscript/ILibDuktape_Polyfills.c modules/embedded.info test/windows/service-install-acl.ps1`
> If any in-scope file changed, compare the Current state excerpts with live code. A mismatch is a STOP condition.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: LOW
- **Depends on**: none
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

An administrator can install the privileged agent into a user-writable directory. Creating directories does not establish a safe DACL, so another user can replace executable or configuration files. Protect the destination before copying files and refuse unsafe in-place installs by default.

## Current state

`modules/service-manager.js` owns folder creation, native marshaling, and SCM registration. Its existing Windows proxy is the implementation pattern; keep ES5 syntax and flat `require('name')` imports.

```text
modules/service-manager.js:68-69
if (path.indexOf(process.platform == 'win32' ? '\\' : '/') < 0) { continue; }
if (!require('fs').existsSync(path)) { require('fs').mkdirSync(path); }
modules/service-manager.js:621-623
this.GM = require('_GenericMarshal');
this.proxy = this.GM.CreateNativeProxy('Advapi32.dll');
this.proxy.CreateMethod('OpenSCManagerA');
modules/service-manager.js:2317
if (!options.installInPlace) { prepareFolders(options.installPath); }
modules/service-manager.js:2330
options.servicePath = process.execPath;
modules/service-manager.js:2365
var h = this.proxy.CreateServiceW(handle, serviceName, displayName, allAccess, 0x10 | 0x100, serviceType, 0, servicePath, 0, 0, 0, 0, 0);
modules/agent-installer.js:248-252
if ((i=params.indexOf('--_localService="1"'))>=0)
{
    // install in place
    options.parameters.splice(i, 1);
    options.installInPlace = true;
}
modules/agent-installer.js:271-275
if ((i = options.parameters.getParameterIndex('installPath')) >= 0)
{
    options.installPath = options.parameters.getParameterValue(i);
    options.installInPlace = false;
    options.parameters.splice(i, 1);
}
```

`modules/agent-installer.js:232-245` queues `.proxy` and optional `.msh` copies through `options.files`. Secure files after their final write, not only the executable. The existing installer catches errors at `:287-301`; failed protection must reach that error path before SCM registration/start. `modules/code-utils.js:325-334` implements `shrink(options)`; `:369-398` implements `update(options)` and copies modules listed by `embedded.info`. Do not use Node.js as the runtime for these modules.

## Commands you will need

| Purpose | Command | Expected on success |
|---|---|---|
| Linux regression build | `make linux ARCHID=6` | Exit 0 |
| Sync disposable worktree | `rsync -a --delete --exclude .git --exclude node_modules -e ssh <worktree>/ agente@100.75.113.61:C:/build/<branch-slug>/` | Exit 0; use `scp -r <worktree> agente@100.75.113.61:C:/build/<branch-slug>` if VM lacks rsync; do not overlay stale binaries |
| Windows build | `ssh agente@100.75.113.61 "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat\" -arch=x64 -no_logo && cd /d C:\build\<branch-slug> && msbuild MeshAgent-2022.sln /p:Configuration=Release /p:Platform=x64 /m /v:m /nologo"` | Exit 0, `0 Error(s)` |
| Windows smoke | `ssh agente@100.75.113.61 "C:\build\<branch-slug>\Release\MeshService64.exe -info"` | Agent info, exit 0 |

Replace `<worktree>` with the absolute disposable worktree path. Replace `<branch-slug>` with the branch name without `advisor/`. VM uses cmd.exe, not a POSIX shell. Run PowerShell blocks below in an elevated PowerShell session on that VM. Commands are executor gates, not claims of checks performed during planning.

The service output path follows `meshservice/MeshService-2022.vcxproj:105`, `<OutDir ...>$(SolutionDir)$(Configuration)\</OutDir>`, and `:137-139`, `<TargetName>MeshService64</TargetName>`.


## Scope

**In scope** (the only files to modify):
- `modules/service-manager.js`
- `modules/agent-installer.js`
- `microscript/ILibDuktape_Polyfills.c`
- `modules/embedded.info`
- `test/windows/service-install-acl.ps1` (create)

The reviewer owns the plan index unless explicitly delegated. Read-only evidence files outside this list must not change.

**Out of scope**: unrelated cleanup, Linux behavior changes, dependencies, server protocol changes, and fixes already owned by plans 002 (Digest), 004 (WebSocket), 005 (ServerID), 008 (KVM), 011 (microstack), 012 (Duktape spans), 013 (updates), and 014 (IPC authentication/framing). Do not duplicate those fixes.

## Git workflow

- Work from `/home/anderson/Desenvolvimento/oss/meshagent` in a disposable worktree.
- `git worktree add ../meshagent-018 -b advisor/018-service-install-acl-and-interactive-flag HEAD`
- Commit logical units using `<area>: <summary> (#NNN)`, for example `windows: protect installed service files and remove interactive service mode (#018)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Enforce destination protection before privileged registration

In service-manager, add a Windows-only helper using the existing Advapi32 proxy. Marshal `ConvertStringSecurityDescriptorToSecurityDescriptorW`, `GetSecurityDescriptorDacl`, `SetNamedSecurityInfoW`, and Kernel32 `LocalFree`. Use a protected DACL with SYSTEM and Builtin Administrators full control, Builtin Users read/execute, and object/container inheritance for the directory. A suitable directory SDDL is `D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)`. Use numeric security-information constants explicitly documented in the helper. Set `DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION`; preserve owner and group. Check every return and free the descriptor on success and failure.

After `prepareFolders`, protect the actual install directory before copying executable or configuration. Do not recursively change parent directories. Reject reparse-point destinations or untrusted writable ancestors rather than hardening unrelated folders. Apply protected file DACLs to installed executable and existing/copied `.msh`, `.db`, and `.proxy` after final copy; future files inherit directory protection. No service registration or start may occur after an ACL failure. Do not grant Users modify/write/delete/WRITE_DAC/WRITE_OWNER.

If native marshaling cannot be implemented safely, the only fallback is the absolute `%windir%\system32\icacls.exe`, invoked with an argument array, numeric SID grants, disabled inheritance, and checked exit status. Do not parse localized success messages. Merely using `/grant:r` does not remove unrelated explicit writable ACEs: replace the DACL, not only three existing entries.

Create `test/windows/service-install-acl.ps1`, a throwing PowerShell assertion script accepting `-Agent` and using `try/finally` for uninstall. Include protected-directory, existing permissive-file, Unicode/space path, and forced ACL-failure cases.

**Verify**: `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\service-install-acl.ps1 -Agent .\Release\MeshService64.exe` after the build gate → exit 0 and `ACL_INSTALL_PASS`; no service remains after a failed ACL operation.

### Step 2: Reject unsafe in-place installs and remove interactive mode

Resolve the executable's actual parent directory for `installInPlace`. Inspect its effective DACL, including Everyone, Authenticated Users, Builtin Users, inherited grants, delete-child rights, and owner/write-DACL risks. Do not test only an explicit Users ACE, and do not assess the elevated administrator's effective access as a substitute for ordinary users. Fail closed if ACL inspection is inconclusive. Refuse an unsafe directory unless the caller explicitly supplied `--force`.

In agent-installer, consume `--force` (including the installer's normalized parameter spelling), map it to `options.force`, and remove it from persistent service parameters. Do not let force bypass ACL-setting failures in a normal copied installation. For a forced in-place install, print an explicit security warning and do not rewrite an unrelated shared directory's ACL. Replace `0x10 | 0x100` by `0x10` in `CreateServiceW`; retain start-type behavior.

Extend the PowerShell test to create a Users-modifiable in-place directory: default install must fail, forced install must succeed with a warning, and `sc.exe qc` must show `WIN32_OWN_PROCESS`, not `INTERACTIVE_PROCESS`. Uninstall both test service instances in `finally`.

**Verify**: run the same PowerShell script → `ACL_INSTALL_PASS`, exit 0; `rg -n '0x10 \| 0x100' modules/service-manager.js` → no matches.

### Step 3: Re-embed and run both platform gates

Use the agent runtime to expand the existing embedded modules into a temporary ignored directory, copy the two changed source modules over their expanded counterparts, then run `code-utils.shrink`. Do not run `code-utils.update`: `modules/embedded.info` is absent at the planning baseline, and update requires it. `shrink` creates that manifest as an in-scope generated artifact. Preserve every existing embedded module basename. `modules/code-utils.js:168-178` reads the source C embedding; `:325-334` shrinks it; `:363-366` writes the C file and manifest. The source marker is `microscript/ILibDuktape_Polyfills.c:2484-2486`, `void ILibDuktape_Polyfills_JS_Init(duk_context *ctx)` and `// {{ BEGIN AUTO-GENERATED BODY`.

Run this ES5 script through an existing built agent's `-exec` from the worktree root (replace `AGENT` with that binary's absolute path):

```text
AGENT -exec "var c=require('code-utils'),f=require('fs'),o={filePath:'microscript/ILibDuktape_Polyfills.c',expandedPath:'.embed-018',modulesPath:'modules'};c.expand(o);f.copyFileSync('modules/service-manager.js','.embed-018/service-manager.js');f.copyFileSync('modules/agent-installer.js','.embed-018/agent-installer.js');c.shrink(o);process.exit();"
```

Expected exit 0 and generated C plus manifest. Delete only the temporary `.embed-018` directory. Rebuild after embedding, then sync and run the mandatory VM build and smoke commands. Do not test the old embedded installer before this step; steps 1 and 2's regression gates run against the re-embedded build.

**Verify**: run Windows build, smoke, and PowerShell regression gates from Commands and step 1 → all exit 0. Run `make linux ARCHID=6` → exit 0.

## Test plan

The new PowerShell script is a self-contained Windows integration test, not a Node.js test or Linux native-harness test. Its assertions must throw and return nonzero on failure. Use numeric SIDs to avoid localized account names.

On the disposable VM, from its build directory:

```powershell
& .\Release\MeshService64.exe -install '--installPath=C:\ProgramData\MeshTest'
icacls.exe C:\ProgramData\MeshTest
& .\Release\MeshService64.exe -uninstall
```

Expect no Users `(M)`, `(W)`, or `(F)` grants; SYSTEM/Administrators `(F)` and Users `(RX)` only. The test script must also inspect `Get-Acl` identities/masks/protection rather than accepting this visual check alone. Assert all sidecar files present have protected DACLs. Test service startup under SYSTEM without a server, duplicate install handling, unsafe inherited grants, force override, and cleanup. If a real configuration is needed to install, use a local non-secret test fixture; do not contact production.

## Done criteria

- [ ] Mandatory Windows msbuild command exits 0 with `0 Error(s)` on the VM. Do not mark DONE without this gate.
- [ ] `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] PowerShell ACL test exits 0, prints `ACL_INSTALL_PASS`, and uninstalls every test service.
- [ ] Unsafe in-place installation fails unless force is explicitly present.
- [ ] Protected DACL applies to directory, executable, `.msh`, `.db`, and `.proxy` when present.
- [ ] Embedded module changes are included; no interactive service bit remains.
- [ ] `git diff --name-only` contains only in-scope files; reviewer updates the index or executor updates its assigned row.

## STOP conditions

- Current-state excerpts differ after the drift check.
- Any verification fails twice after a reasonable fix attempt.
- A necessary edit lies outside the Scope list.
- Ordinary-user effective write access cannot be determined without broad new security infrastructure.
- The installer requires a production server/configuration to complete the disposable-VM test.
- A destination reparse point or writable ancestor cannot be rejected without changing an out-of-scope API.
- Protection prevents the actual service identity from reading its configuration; do not weaken the DACL silently.

## Maintenance notes

Every `modules/*.js` change must be re-embedded into `microscript/ILibDuktape_Polyfills.c` before PR. Review generated changes by module basename. Keep the security policy local to the Windows install path; do not change Linux folder creation. Future sidecars must receive the same protection. Force is an explicit unsafe in-place exception, not an ACL-error bypass.
