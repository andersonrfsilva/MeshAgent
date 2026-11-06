# Plan 021: Make certificate failures safe and constrain diagnostic key exports

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless the dispatching reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/agentcore.c meshcore/wincrypto.cpp test/windows/wincrypto-regression.ps1`
> If any in-scope file changed, compare the Current state excerpts with live code. A mismatch is a STOP condition.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: none
- **Category**: security+bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Certificate recreation can fail after the old object is closed, leaving the next operation to dereference NULL. Unchecked certificate-export lengths and incomplete cleanup turn provider failures into crashes or leaks. Diagnostic certificate generation also accepts a subject that can delete the active agent certificate; restrict that destructive boundary and protect transient PFX passwords.

## Current state

`meshcore/agentcore.c` integrates certificate generation with Duktape and the persisted agent datastore. `meshcore/wincrypto.cpp` owns CNG/CryptoAPI objects; keep its existing tabs, Allman braces, and cleanup-label style, but correct ownership errors. `meshcore/wincrypto.h:27-37` exposes the existing API: `wincrypto_isopen`, `wincrypto_close`, `wincrypto_open`, `wincrypto_sign`, `wincrypto_decrypt`, `wincrypto_getcert`, and `wincrypto_mkCert`. No API change is required.

```c
// meshcore/agentcore.c:1818
if (agent->noCertStore == 0 && (j=wincrypto_open(TRUE, rootSubject)) != NULL) // Force certificate re-generation
// :1828
if (((int*)tmp)[0] == 0) { wincrypto_close(j); j=wincrypto_open(1, rootSubject); }
// :1860, reached without closing j on this error path
return(ILibDuktape_Error(ctx, "Error Generating Certificates using WinCrypto"));
// :2297
if (((int*)agent->g_selfid)[0] == 0) { wincrypto_close(agent->certObject); agent->certObject = wincrypto_open(1, rootSubject); }
// meshcore/wincrypto.cpp:128-130
int  __fastcall wincrypto_isopen(wincrypto_object j)
{
    return (((wincrypto_data*)j)->hProv != NULL && ((wincrypto_data*)j)->hCertStore != NULL && ((wincrypto_data*)j)->certCtx != NULL);
// :527
if (((wincrypto_data*)j)->certCtx == NULL) { *data = NULL; return(0); }
// :236, after forced matching-subject lookup
status = CertDeleteCertificateFromStore(ret->certCtx);
// :173-180
char wkeycontainer[255]; // MAX Length of X509 distinguished name is 64 characters, so this should be OK
char akeycontainer[255]; // MAX Length of X509 distinguished name is 64 characters, so this should be OK
// ...
akeyLen = sprintf_s(akeycontainer, sizeof(akeycontainer), "%s_privatekey", rootSubject);
if (mbstowcs_s(&wkeyLen, (wchar_t*)wkeycontainer, sizeof(wkeycontainer) / 2, (char*)akeycontainer, 64) != 0) { return(NULL); } // Error creating privatekey container name
// :540 and :599
DWORD KeyPolicy = NCRYPT_ALLOW_EXPORT_FLAG;
if (FAILED(NCryptSetProperty(hNewKey, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE)&KeyPolicy, 4, NCRYPT_PERSIST_FLAG | NCRYPT_SILENT_FLAG))) goto end;
// :722-725
if ((pfxBlob.pbData = (BYTE*)malloc(pfxBlob.cbData)) == NULL) ILIBCRITICALEXIT(254);
if (!PFXExportCertStore(hCertStore, &pfxBlob, password, pfxExportFlags)) goto end;
*data = (char*)pfxBlob.pbData;
len = pfxBlob.cbData;
```

`agentcore.c:2419` repeats the close/reopen pattern. At `:2304-2308`, mkCert is followed directly by import, datastore write, and free, without testing positive length. At `:1844-1853`, diagnostic export length is used directly for a Duktape buffer. The diagnostic exports at `:1844,1851,1877,1882` use a fixed passphrase (value intentionally not reproduced).

Important distinction: `agentcore.c:2426-2427` loads persisted `SelfNodeTlsCert` using that legacy fixed passphrase. Randomizing its writer without a storage migration would break restart. This plan randomizes only diagnostic PFX returned in memory, not persisted SelfNodeTlsCert.

Ownership evidence: `wincrypto.cpp:331` overwrites `ret->certCtx` with the store-added context. `:342-350` frees `subjectEncoded` only on success, and frees hKeyNode only on error. `:727-739` cleanup omits hNewKey, certData, certContext, and a PFX buffer allocated before failed export; it also calls two different release APIs for hKey. `:508-521` acquires a decrypt private-key handle with an ownership flag but does not release it. Audit ownership by API contract, not variable-name similarity.

The export flag applies to the newly created TLS/PFX key in mkCert, not the persisted root creation at `:245-264`. Do not claim the root is currently exportable or remove the flag required to deliver TLS private keys. `wincrypto.cpp:353-359` exposes void `wincrypto_random` and ignores RNG failures; do not use it for a password without an independently checked result.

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
- `meshcore/agentcore.c`
- `meshcore/wincrypto.cpp`
- `test/windows/wincrypto-regression.ps1` (create)

The reviewer owns the plan index unless explicitly delegated. Read-only evidence files outside this list must not change.

**Out of scope**: unrelated cleanup, Linux behavior changes, dependencies, server protocol changes, and fixes already owned by plans 002 (Digest), 004 (WebSocket), 005 (ServerID), 008 (KVM), 011 (microstack), 012 (Duktape spans), 013 (updates), and 014 (IPC authentication/framing). Do not duplicate those fixes.

## Git workflow

- Work from `/home/anderson/Desenvolvimento/oss/meshagent` in a disposable worktree.
- `git worktree add ../meshagent-021 -b advisor/021-wincrypto-null-paths-and-key-handling HEAD`
- Commit logical units using `<area>: <summary> (#NNN)`, for example `windows: make certificate failures safe and constrain diagnostic key exports (#021)`.
- Do not push or open a PR without operator instruction.

## Steps

### Step 1: Make the existing WinCrypto API NULL-safe and ownership-correct

In wincrypto.cpp, return false from `wincrypto_isopen(NULL)`; make `wincrypto_close(NULL)` a no-op. For getcert/sign/decrypt/mkCert, initialize output pointers to NULL before checking object validity; return zero for invalid object or invalid output-pointer argument without dereferencing it. Preserve getcert's borrowed-buffer contract. Do not free borrowed DER at callers.

Consolidate each function's success/error cleanup without changing exported signatures. Separate locally owned key handles from handles borrowed through CryptAcquireCertificatePrivateKey. Release acquired keys only when the API sets the ownership flag, with the release API selected by key specification. Fix open's temporary subject/policy/basic-constraints allocations on both labels; preserve the original certificate context until the added-store context is obtained, then release the old context exactly once. Remember CertDeleteCertificateFromStore consumes its context; clear the stored pointer regardless of its return value to prevent a second release. Release newly created key handles on success as well as failure.

In mkCert, zero-initialize pfxBlob before any possible jump to cleanup. Track hNewKey, certData, certContext, store, temporary buffers, and allocated PFX. Transfer only the successful PFX output to the caller; clear the local owner after transfer. Remove incorrect double/mismatched release calls. In decrypt, release the acquired private-key handle when required. Keep export permission only on keys actually exported for PFX; never add it to the persisted root. Do not delete an existing persisted root key as part of cleanup.

Create `test/windows/wincrypto-regression.ps1` accepting `-Agent`, with throwing assertions and a disposable certificate subject namespace. Use a Windows debugger for native provider-failure injection; do not add runtime production fault flags.

**Verify**: run mandatory Windows build and `powershell -NoProfile -ExecutionPolicy Bypass -File test\windows\wincrypto-regression.ps1 -Agent .\Release\MeshService64.exe` → exit 0, `WINCRYPTO_PASS`. Debugger calls `wincrypto_isopen(NULL)`/`wincrypto_getcert(&out,NULL)` return 0, out becomes NULL, and `wincrypto_close(NULL)` does not fault.

### Step 2: Check every recreate/export result before consuming it

In all three close/reopen loops at agentcore.c:1828,2297,2419, clear the owner after closing, test the new pointer immediately, and leave the loop through the existing error path if reopening fails. Do not allow stale l/hash values to drive another iteration. Free temporary parsed certificates before retrying; preserve successfully installed agent certificate ownership.

Treat every mkCert result <= 0 as an error before Duktape allocation, memcpy, PFX import, or datastore write. Also check PFX import results and OpenSSL util_to_p12 results on the touched diagnostic path. On diagnostic errors, release j, temporary util_cert, and owned PFX before calling ILibDuktape_Error because that call may throw. Do not write partial certificates into the datastore. A failed provider operation must not turn into a silent success or silently regenerate the live identity through a different backend.

**Verify**: inject failed reopen and failed PFX export in each Windows path under a debugger, then run the PowerShell test → controlled error, no access violation, no datastore update, `WINCRYPTO_PASS` for normal cases. Record each injected API and observed result.

### Step 3: Protect diagnostic subject identity and use transient passwords

Before `wincrypto_open(TRUE, rootSubject)` in the diagnostic entry point, reject a subject matching the agent's own root subject. Derive the active subject using the same current custom/default service-name and recovery-name logic as the normal initialization paths; compare encoded X.500 names or CertCompareCertificateName, not a case-sensitive raw string. Also reject embedded NUL bytes by comparing Duktape's string length with the C string length. Perform the check before any store deletion. Test equivalent subject spellings as well as exact equality.

Generate a fresh per-call diagnostic password using a checked CSPRNG: `BCryptGenRandom(NULL, ..., BCRYPT_USE_SYSTEM_PREFERRED_RNG)` on Windows and checked `RAND_bytes` for the OpenSSL-only path. Use at least 32 random bytes encoded as printable ASCII; convert to wide characters only for the Windows export API. Fail closed on RNG error. Supply the same fresh password to the diagnostic export and returned `passphrase` property; retain the existing returned object shape. Never log or persist the value. Zero native temporary password buffers after Duktape copies the returned string; do not claim the garbage-collected JS string can be deterministically erased.

Keep persisted SelfNodeTlsCert writers/readers on their current password format. The fixed legacy storage password is not being replaced in this plan.

Replace the byte array masquerading as wchar_t storage in wincrypto_open with a real wchar_t array. Size it for the full validated subject plus `_privatekey` and NUL. Check sprintf/conversion results and use full source length, not the hard-coded conversion count 64. Preserve existing short-subject container names and avoid overwriting a legacy truncated container on collision. If a long existing name would map to a different persisted key, STOP for migration rather than silently rotating identity.

**Verify**: the PowerShell regression requests two disposable diagnostic exports and asserts distinct passwords, successful PFX imports with each corresponding password, failure with an unrelated password, rejection of the active subject without changing its thumbprint, and distinct complete container names for subjects sharing the first 64 characters where the public length contract permits them. Existing maximum subject length remains 64 characters; test 64-character subjects sharing a long prefix and different suffixes, not over-limit accepted input. Expect `WINCRYPTO_PASS`.

### Step 4: Prove startup and restart compatibility

Build final sources on Windows and Linux. In a disposable install/data directory, generate normal identity, record certificate thumbprint, restart twice, and verify the same thumbprint and successful SelfNodeTlsCert load. Then repeat diagnostic export loops under Application Verifier and compare native process handles/private bytes after cleanup. Do not assert that a successful -info exercises all crypto generation; it is only the mandatory smoke gate.

**Verify**: mandatory Windows build and `-info` → exit 0; PowerShell test → `WINCRYPTO_PASS`; `make linux ARCHID=6` → exit 0; repeated restarts preserve identity and verifier reports no invalid frees/leaks in touched paths.

## Test plan

The new Windows PowerShell script runs ES5 calls to `GenerateAgentCertificate(subject)` on the agent object. The binding is verified at `meshcore/agentcore.c:2088`: `ILibDuktape_CreateInstanceMethod(ctx, "GenerateAgentCertificate", ILibDuktape_MeshAgent_GenerateCertsForDiagnosticAgent, 1);`. Run after normal agent certificate initialization, not in a bare script container lacking the initialized agent. The test must provision only disposable nonproduction certificates and remove only its own thumbprints in finally. Native failure injection uses the Windows debugger because the Linux microstack harness cannot link this Windows-only implementation.

Cases:
- NULL object to every public object-taking WinCrypto function, and NULL output argument where applicable.
- Successful root reopen; reopen failure after old object closed; mkCert zero/negative result before any allocation/import/write.
- RNG failure rejects export without returning a weak password.
- Diagnostic subject equals active root exactly and by equivalent X.500 spelling: reject before deletion; fingerprint unchanged.
- Fresh diagnostic passwords, importable exported PFX, unchanged returned object keys.
- Existing persisted TLS certificate loads across restart; no new persisted password field.
- Subject boundary: 0/64/65 characters, Unicode conversion, same long prefix with differing valid suffix; no key-container collision.
- Repeated successful and failing operations under Application Verifier: no leaked handles or double frees.

No test should print PFX blobs, passwords, or private-key material. The script prints only named case results and `WINCRYPTO_PASS`. Build plus `-info` remains mandatory even when no live server is available.

## Done criteria

- [ ] Mandatory Windows msbuild command exits 0 with `0 Error(s)` on the VM. Do not mark DONE without this gate.
- [ ] `Release\MeshService64.exe -info` prints agent info and exits 0.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] NULL object and failure-injection cases return controlled errors without invalid memory access.
- [ ] All mkCert consumers validate positive length and all touched error paths release owned objects.
- [ ] Diagnostic own-subject calls fail without changing the agent certificate.
- [ ] Diagnostic passwords differ across calls and round-trip PFX import succeeds.
- [ ] Persisted SelfNodeTlsCert remains restart-compatible; no schema/format change.
- [ ] Root key export policy is not broadened; exported TLS/PFX keys remain functional.
- [ ] `WINCRYPTO_PASS` and Windows verifier evidence cover ownership regressions.
- [ ] `git diff --name-only` contains only in-scope files; reviewer updates the index or executor updates its assigned row.

## STOP conditions

- Current-state excerpts differ after the drift check.
- Any verification fails twice after a reasonable fix attempt.
- A necessary edit lies outside the Scope list.
- An in-memory password change would alter the persisted SelfNodeTlsCert read/write path.
- Correct subject protection cannot identify the active subject before the destructive store call.
- (Resolved by reviewer 2026-11-05: the 64-character container-name truncation is load-bearing for persisted keys and MUST be kept; only a code comment is added. The former STOP "preserving existing long-subject containers requires migration" no longer applies.)
- A provider requires exporting the persisted root private key; report the concrete operation instead of enabling broad exportability.
- (Waived by reviewer 2026-11-05: no debugger on the VM; the error paths are build-verified plus a best-effort runtime trigger, or reported as build-verified only.)

## Maintenance notes

A separate future migration must replace the persisted SelfNodeTlsCert fixed-password format with a versioned protected storage design and backward-compatible read/rollback policy. This is deferred deliberately; this plan only protects transient diagnostic exports. Review the distinction between borrowed certificate bytes, caller-owned PFX, CNG handles, CryptoAPI handles, and CertDeleteCertificateFromStore consuming its context. Keep NCRYPT_ALLOW_EXPORT_FLAG only for the key whose PFX is actually returned. Any later module change must be re-embedded before PR; this plan changes native code only.

Follow-up (deferred from this plan): `wincrypto.cpp` builds the key container name from the subject with `mbstowcs_s` into a 64-wide buffer, so subjects longer than 63 characters are silently truncated and two different long subjects map to the same container. Fixing it changes which persisted key existing long-subject installs open; it needs a migration (try the full name, fall back to the truncated name, re-key on first success) and must not be done in a bug-fix PR.
