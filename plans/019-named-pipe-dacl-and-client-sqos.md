# Plan 019: Restrict pipe creation rights and client impersonation

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microscript/ILibDuktape_net.c test/windows/named-pipe-security.ps1`
> If any in-scope file changed, compare the Current state excerpts with live code. A mismatch is a STOP condition.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

The writableAll pipe ACL currently grants generic write, which includes the pipe-instance creation bit. A client that needs to exchange bytes should not be able to create another server instance or expose an impersonation token. Use language-independent SIDs, fail closed when security setup fails, and restrict client SQOS.

## Current state

`microscript/ILibDuktape_net.c` implements Duktape net IPC on Windows. Preserve its tabs, Allman braces, and `ILibDuktape_Error` error convention.

```c
// microscript/ILibDuktape_net.c:458
if ((winIPC->mPipeHandle = CreateFileA(path, GENERIC_READ | FILE_WRITE_DATA, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, 0)) == INVALID_HANDLE_VALUE)
// :1439
maxConnections = Duktape_GetIntPropertyValue(ctx, 0, "maxConnections", (ipc != NULL && port == 0) ? 1 : 10);
// :1509-1518
IPC_EA.grfAccessMode = SET_ACCESS;
IPC_EA.grfInheritance = NO_INHERITANCE;
IPC_EA.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
IPC_EA.Trustee.TrusteeForm = TRUSTEE_IS_NAME;
IPC_EA.Trustee.TrusteeType = TRUSTEE_IS_GROUP;
IPC_EA.Trustee.ptstrName = "EVERYONE";
SetEntriesInAcl(1, &IPC_EA, NULL, &IPC_ACL);
InitializeSecurityDescriptor(&IPC_SD, SECURITY_DESCRIPTOR_REVISION);
SetSecurityDescriptorDacl(&IPC_SD, TRUE, IPC_ACL, FALSE);
// :1527-1533
// Default security is Read/Write for LocalSystem and owner, and Read for everybody else
pIPC_SA = NULL;
// ...
winIPC->mPipeHandle = CreateNamedPipeA((LPCSTR)ipc, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
    (DWORD)maxConnections, ILibDuktape_net_IPC_BUFFERSIZE, ILibDuktape_net_IPC_BUFFERSIZE, 0, pIPC_SA);
```

At `:1494-1496`, three event handles are allocated before ACL setup. At `:1534-1538`, pipe failure closes only `overlapped.hEvent`. At `:1546`, the ACL is freed only on the success path. Integrate new errors into complete cleanup rather than returning early with events/SIDs leaked. The default `pIPC_SA = NULL` branch is not writableAll and is not permission-equivalent to it.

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
- `microscript/ILibDuktape_net.c`
- `test/windows/named-pipe-security.ps1` (create)

The reviewer owns the plan index unless explicitly delegated. Read-only evidence files outside this list must not change.

**Out of scope**: unrelated cleanup, Linux behavior changes, dependencies, server protocol changes, and fixes already owned by plans 002 (Digest), 004 (WebSocket), 005 (ServerID), 008 (KVM), 011 (microstack), 012 (Duktape spans), 013 (updates), and 014 (IPC authentication/framing). Do not duplicate those fixes.

## Git workflow

- Work from `/home/anderson/Desenvolvimento/oss/meshagent` in a disposable worktree.
- `git worktree add ../meshagent-019 -b advisor/019-named-pipe-dacl-and-client-sqos HEAD`
- Commit logical units using `<area>: <summary> (#NNN)`, for example `windows: restrict pipe creation rights and client impersonation (#019)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Build the least-privilege writableAll DACL

Replace the name-based trustee with SIDs allocated using `AllocateAndInitializeSid`: World (`SECURITY_WORLD_SID_AUTHORITY`, `SECURITY_WORLD_RID`), LocalSystem, and Builtin Administrators. Build three `EXPLICIT_ACCESS` entries with `TRUSTEE_IS_SID`, no inheritance, allow access. World receives exactly `FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE`; SYSTEM and Administrators receive full control. Do not include `FILE_APPEND_DATA`, whose bit is `FILE_CREATE_PIPE_INSTANCE` for pipes. Leave the non-writableAll default DACL behavior unchanged.

Initialize pointers and handles before any fallible operation. Check SID allocation, `SetEntriesInAcl` (ERROR_SUCCESS means success), `InitializeSecurityDescriptor`, and `SetSecurityDescriptorDacl` (nonzero means success). Fail listen with `ILibDuktape_Error` on any error. Capture the error before cleanup. Free each SID with `FreeSid` and ACL with `LocalFree` on every path; close all newly allocated event handles on failed listen and remove/neutralize the failed concurrency entry so finalization cannot double-close. Never retry with NULL security attributes.

Create `test/windows/named-pipe-security.ps1`, accepting `-Agent`, using terminating assertions and finally cleanup. Generate its ES5 pipe script at runtime in a temporary directory rather than adding a module.

**Verify**: after the mandatory build, `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\named-pipe-security.ps1 -Agent .\Release\MeshService64.exe` → exit 0, `PIPE_SECURITY_PASS`.

### Step 2: Protect the first server instance and client SQOS

Add `FILE_FLAG_FIRST_PIPE_INSTANCE` to the initial `CreateNamedPipeA` performed by listen. Do not add it blindly to additional/replacement instances of the same live server: those must still work when maxConnections exceeds one. Trace all `CreateNamedPipe` occurrences within the file before editing. Add `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION` to the client's existing `FILE_FLAG_OVERLAPPED` flags. Preserve remote-client rejection and asynchronous event behavior.

The narrowed World ACL does not grant `READ_CONTROL` or read attributes. Therefore change this client's desired access from `GENERIC_READ | FILE_WRITE_DATA` to `FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE`; otherwise ordinary users will lose connection access to writableAll pipes. Do not compensate by broadening the World ACE. Confirm the implementation uses only permitted operations.

Extend the test with a second independent server trying the occupied name (must fail), subsequent legitimate connections (must succeed), and `maxConnections: 2` coverage. An impersonating test server must observe identification level only, never impersonation/delegation; use a small PowerShell Add-Type Win32 helper inside the test for this assertion.

**Verify**: run the PowerShell test → `PIPE_SECURITY_PASS`; `rg -n 'SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION|FILE_FLAG_FIRST_PIPE_INSTANCE' microscript/ILibDuktape_net.c` → intended flags present, with first-instance flag only on initial listen.

### Step 3: Exercise failure cleanup and complete platform gates

Use a Windows debugger to force each ACL-construction call to fail once in a disposable debug run. Confirm listen errors, no listening event, no valid pipe handle, and no stale concurrency entry. Repeat failed creation against an already-owned pipe name 100 times; compare process handle count before/after after collection/cleanup, allowing no monotonic growth. Keep failure injection out of production source.

**Verify**: run the full PowerShell suite, mandatory Windows build/smoke, and `make linux ARCHID=6` → exit 0; record debugger-induced errors and stable handle counts in the review evidence.

## Test plan

Create one assert-based PowerShell integration script. A Linux native harness cannot validate Windows ACLs. Model failure delivery after the existing `ILibDuktape_Error` path quoted above.

Start this ES5 script using the built service binary's `-exec` argument and keep the process alive during ACL inspection:

```javascript
var server = require('net').createServer(function (socket) {
    socket.on('data', function (data) { socket.write(data); });
});
server.on('error', function (err) { console.log('PIPE_ERROR:' + err); process.exit(1); });
server.listen({path:String.fromCharCode(92,92)+'.'+String.fromCharCode(92)+'pipe'+String.fromCharCode(92)+'MeshAcl019', writableAll:true, maxConnections:2}, function () {
    console.log('PIPE_READY');
});
```

The constructed path is the native `\\.\pipe\MeshAcl019`. Character codes avoid JavaScript and shell backslash-escaping differences.

After `PIPE_READY`, run `Get-Acl -LiteralPath '\\.\pipe\MeshAcl019'` in PowerShell. Inspect numeric SIDs and access masks: Everyone (`S-1-1-0`) must have exactly `0x00100003`, with `(mask -band 4) -eq 0`. SYSTEM and Administrators must retain full control. If the PowerShell filesystem provider cannot retrieve named-pipe ACLs on this VM, use a test-only Add-Type wrapper calling `GetNamedSecurityInfoW(SE_KERNEL_OBJECT)` on the same pipe and inspect its DACL; do not silently skip the assertion.

Test exchange from a nonadministrator local account, two simultaneous clients, reconnect after disconnect, occupied-name failure, default non-writableAll compatibility, and client identification SQOS. The test's finally block kills only child processes it launched and removes its temporary files/account.

## Done criteria

- [ ] Mandatory Windows msbuild command exits 0 with `0 Error(s)` on the VM. Do not mark DONE without this gate.
- [ ] `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] `PIPE_SECURITY_PASS` covers SID masks, ordinary-user data exchange, duplicate-name rejection, two clients, and identification SQOS.
- [ ] ACL failures never fall back to the process default DACL.
- [ ] All events, ACL allocations, and SIDs are reclaimed on failed listen.
- [ ] `git diff --name-only` contains only in-scope files; reviewer updates the index or executor updates its assigned row.

## STOP conditions

- Current-state excerpts differ after the drift check.
- Any verification fails twice after a reasonable fix attempt.
- A necessary edit lies outside the Scope list.
- FIRST_PIPE_INSTANCE prevents legitimate replacement/concurrent instances and cannot be scoped to initial listen.
- The narrowed client access mask breaks a required operation; report the operation rather than granting generic rights again.
- VM ACL inspection fails through both Get-Acl and the Win32 test helper.
- Existing callers require client impersonation beyond Identification; report the exact caller before changing policy.

## Maintenance notes

World SID avoids localized EVERYONE lookup. Preserve the distinction between data-write and pipe-instance creation bits. Plan 014 owns IPC authentication/framing; these ACLs do not replace its token checks. No modules are changed here; any later JavaScript change must be re-embedded before PR.
