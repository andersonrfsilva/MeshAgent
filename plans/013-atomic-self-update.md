# Plan 013: Replace executables atomically and restart without a shell

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If a STOP condition occurs, stop and report; do not improvise. Update the status row in `plans/README.md` when done unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/agentcore.c microscript/ILibDuktape_fs.c modules/update-helper.js microscript/ILibDuktape_Polyfills.c test/update-helper.test.js readme.md plans/README.md`
> Compare changed source against the excerpts below. An implementation mismatch requires review before proceeding; index-only changes do not.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: MED
- **Depends on**: none
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Self-update currently deletes the installed executable before copying its replacement in manual mode. Shell commands also interpret executable paths and service names. A failed copy can remove the working agent; checked atomic replacement preserves it until the new file is ready. Downloaded PE metadata must be bounded before it influences hashing buffers.

## Current state

Work from `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces; follow the existing `MeshAgent_System` layout. JavaScript runs in Duktape and uses ES5 and `require('promise')`, not native Promise.

- `meshcore/agentcore.c:6563-6568`:
  ```c
  struct stat results;
  stat(agentHost->exePath, &results); // This the mode of the current executable
  chmod(updateFilePath, results.st_mode); // Set the new executable to the same mode as the current one.

  sprintf_s(ILibScratchPad, sizeof(ILibScratchPad), "mv \"%s\" \"%s\"", updateFilePath, agentHost->exePath); // Move the update over our own executable
  if (system(ILibScratchPad)) {}
  ```
- `meshcore/agentcore.c:6617-6622`:
  ```c
  remove(agentHost->exePath);
  sprintf_s(ILibScratchPad, sizeof(ILibScratchPad), "cp \"%s\" \"%s\"", updateFilePath, agentHost->exePath);
  if (system(ILibScratchPad)) {}
  ignore_result(write(STDOUT_FILENO, "SelfUpdate -> Restarting Agent...\n", 34));

  execv(agentHost->exePath, agentHost->execparams);
  ```
- `meshcore/agentcore.c:6711-6716`: `remove(exepath);` precedes `while (system(ILibScratchPad2) != 0)` and deletes the destination again on retries. Lines 6721-6725 concatenate argv into a shell command with `&`.
- `meshcore/agentcore.c:6321-6334`: `MeshAgent_System` forks, calls `execv("/bin/sh", (char**)(char*[]) { "sh", "-c", cmd, (char*)0 });`, and returns zero without waiting.
- The complete restart switch is `meshcore/agentcore.c:6571-6600`:

  | Platform | Current restart | Replacement argv |
  |---|---|---|
  | BSD | `system("service ... onerestart")` | `service`, service name, `onerestart` |
  | LAUNCHD | `system("launchctl kickstart -k system/...")` | `launchctl`, `kickstart`, `-k`, one `system/` + service-name argument |
  | SYSTEMD | `exit(1)` | Preserve supervisor restart |
  | PROCD | `exit(1)` | Preserve supervisor restart |
  | INITD | `MeshAgent_System("service ... restart")` | `service`, service name, `restart` |
  | INIT_UPSTART | `MeshAgent_System("initctl restart ...")` | `initctl`, `restart`, service name |
  | default | no restart | Preserve |

- `meshcore/agentcore.c:2645-2655` reads `NTHeaderIndex` from offset 60, seeks to it, calculates `checkSumIndex = NTHeaderIndex + 24 + 64`, allocates the optional-header size from the file and ignores read results. Lines 2720-2727 read `checkSumIndex + 4` bytes into `ILibScratchPad`, then write at `bytesRead - 8` and `bytesRead - 4`. Lines 2699-2706 subtract an embedded MSH length without validating it.
- `meshcore/agentcore.c:3531` calls `GenerateSHA384FileHash(updateFilePath, updateFileHash)` before comparing the expected hash. These checks therefore process unverified download bytes.
- `modules/update-helper.js:55-57`:
  ```js
  require('fs').unlinkSync(updatePath);
  require('fs').copyFileSync(updatePath + '_unzipped', updatePath);
  require('fs').unlinkSync(updatePath + '_unzipped');
  ```
- `microscript/ILibDuktape_fs.c:2259-2266` uses `_wrename(...) != 0` on Windows and `rename(oldPath, newPath) != 0` elsewhere. `_wrename` does not replace an existing destination; swapping only the JavaScript calls is insufficient on Windows.
- `readme.md:56-59` documents `fakeUpdate` (same-version update, disables updates afterward), `forceUpdate` (next-start update) and `logUpdate` (status logging).
- `meshcore/agentcore.c:6671-6699` is the separate Windows console/tray replacement branch. Do not alter it.

## Commands you will need

| Purpose | Command | Expected on success |
|---|---|---|
| Callers | `rg -n 'MeshAgent_System|MeshAgent_PerformSelfUpdate|GenerateSHA384FileHash' meshcore microscript microstack` | All affected callers identified before editing |
| Syntax | `node -c modules/update-helper.js` | Exit 0 |
| JS regression | `node --test test/update-helper.test.js` | All tests pass |
| Clean build | `make clean && make linux ARCHID=6` | Exit 0; `meshagent_x86-64` produced |
| Review scope | `git diff --name-only` | Only in-scope files |

## Scope

**In scope**: `meshcore/agentcore.c`, `microscript/ILibDuktape_fs.c`, `modules/update-helper.js`, generated `microscript/ILibDuktape_Polyfills.c`, new `test/update-helper.test.js`, `readme.md`, `plans/README.md` status row.

**Out of scope**: Windows console/tray self-update at agentcore.c:6671-6699, update transport/authentication policy, service installation, archive parsing redesign, general shell removal outside self-update, dependency upgrades. Windows PE hashing and filesystem rename binding remain in scope despite the console/tray exclusion.

## Git workflow

- Branch: `advisor/013-atomic-self-update`.
- Commit logical units using `<area>: <summary> (#NNN)`, for example `update: replace agent executable atomically (#013)`; use the actual issue number if assigned.
- Do not push or open a PR without operator instruction. Preserve unrelated local edits.

## Steps

### Step 1: Replace POSIX file operations with one checked helper

Add a private POSIX helper in agentcore.c shared by service, foreground and legacy update paths. Read and check the installed executable's mode. Apply `chmod` with the old permission bits to the prepared replacement before switching names. Attempt `rename(source, destination)` directly. On errors other than `EXDEV`, report failure without unlinking the destination.

On `EXDEV`, use `mkstemp` in the destination directory, copy using checked read/write loops (short writes and EINTR included), apply the old mode, check flush/close results, and rename that completed temporary file onto the destination. Never truncate or unlink the installed executable. Clean up only the temporary file on failure. Distinguish failures before replacement from cleanup failures afterward; do not claim the old file survived after a successful rename. Own path buffers rather than retaining scratch-pad aliases across helper calls.

Call execv or supervisor restart only after successful replacement. Replace the legacy shell-built argv with an actual argv array retaining its existing argument selection (arguments starting at index 2). On failure, emit a stage/errno diagnostic and return a failure status instead of looping forever or logging completion.

**Verify**: `make clean && make linux ARCHID=6` must exit 0. `rg -n 'remove\((agentHost->exePath|exepath)\)|"(mv|cp) ' meshcore/agentcore.c` must show no remaining POSIX update replacement pattern; classify any unrelated matches rather than deleting them.

### Step 2: Replace service shell execution with argv execution

Replace the update-only `MeshAgent_System` use with a private argv runner using `fork`, `execvp`, `_exit` on child failure, and checked `waitpid` with EINTR handling. Decode exit/signal status; report fork/exec/wait/nonzero-exit failures. Use the argv table above. Keep SYSTEMD and PROCD exits conditional on replacement success. Never interpolate service names into shell text. Keep each service name as one argument, including names containing spaces or shell metacharacters. Test with harmless fake service binaries on a disposable PATH, never by restarting the production agent. Service managers may terminate the calling agent during restart; report this behavior separately from an observed exit status.

**Verify**: `rg -n 'system\(|MeshAgent_System|execvp|waitpid' meshcore/agentcore.c` must show argv execution for all four restart cases and no update-path shell calls. `make linux ARCHID=6` must exit 0.

### Step 3: Validate downloaded file metadata before hashing

In `GenerateSHA384FileHash`, determine and validate file size using a type that can represent offsets without overflow. Check every seek/read/tell used for headers and trailers. Validate DOS header, NT header, optional-header size and PE32/PE32+ field offsets with subtraction-based bounds (`offset <= size && length <= size - offset`). Validate checksum and certificate-table ranges, ordering, endIndex and embedded MSH length. Bound every scratch-pad read by its actual capacity and verify minimum bytes before the `bytesRead - 8/-4` writes. Prefer bounded streaming across the zeroed hash fields over requiring the entire prefix in scratch memory; if a prefix cannot be safely handled, return the existing nonzero hash-error result. Preserve valid PE hashing semantics and ordinary POSIX files.

**Verify**: `make linux ARCHID=6` must exit 0. This does not compile the WIN32 PE branch: record Windows malformed-PE execution/build as unverified until a Windows runner exercises truncated DOS/NT headers, huge offsets, short optional headers, certificate offsets beyond EOF, and oversized MSH trailers. No malformed input may cause a successful update or out-of-bounds access.

### Step 4: Preserve the staged update in JavaScript and align rename semantics

Copy the completed `_unzipped` file to a sibling staging file, then `renameSync(staging, updatePath)` without deleting updatePath first. On copy/rename failure reject the existing promise and preserve updatePath. Clean up temporary files without masking the primary error. Resolve only after successful replacement. Keep ES5 and the existing promise chain.

In `ILibDuktape_fs_rename`, replace Windows `_wrename` with checked `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)` and preserve the existing Duktape exception contract. Do not enable cross-volume copy flags: staging is on the same filesystem. Audit other renameSync callers for the intentionally aligned replacement semantics; do not rewrite them. Add Node tests evaluating the helper with explicit fake fs/zip/promise dependencies to assert copy-before-rename, no early unlink, failure rejection, preserved original and cleanup behavior. This is an isolated helper test, not a claim Node runs Duktape.

**Verify**: `node -c modules/update-helper.js && node --test test/update-helper.test.js` must pass. Windows replacement-existing-file, Unicode path and failure-preserves-destination checks are unverified on Linux.

### Step 5: Document and manually exercise a disposable update

Update readme.md with atomic replacement/failure behavior and a disposable-instance procedure. With operator-provided test server configuration only, use `.msh` keys `fakeUpdate=1`, `forceUpdate=1`, `logUpdate=1`; remove an existing `disableUpdate` setting for that disposable instance. Never copy credentials into tests or this plan. Confirm the exact existing log payloads below, without requiring their timestamp prefixes:

- `SelfUpdate -> Forcing Update...`
- `SelfUpdate -> Starting download...`
- `SelfUpdate -> Download Complete... Hash verified`
- `SelfUpdate -> Overriding update with same version...` (no supplied zip)
- `SelfUpdate -> Disabling future updates...`
- `SelfUpdate -> Updating...`
- Foreground stdout: `SelfUpdate -> Updating Agent...`, then `SelfUpdate -> Restarting Agent...` only after success.
- SYSTEMD: `SelfUpdate -> Complete... [SYSTEMD should auto-restart]`; PROCD: `SelfUpdate -> Complete... [PROCD should auto-restart]`.
- BSD: `SelfUpdate -> Complete... [restarting service]`; LAUNCHD: `SelfUpdate -> Complete... [kickstarting service]`.
- INITD: `SelfUpdate -> Complete... Calling Service restart (INITD)`; UPSTART: `SelfUpdate -> Complete... Calling initctl restart (UPSTART)`.

The preexisting `SelfUpdate -> Manual Mode (COMPLETE)` log must move after successful replacement or be changed so failures never claim completion. Repeat with destination-directory permission denied and with staging/destination on different filesystems. Capture old/new hash and mode: failure leaves the old executable and mode intact; success installs the expected bytes and mode. Test paths with spaces, quotes and dollar signs without invoking a shell. Check the second startup does not repeatedly update because fakeUpdate/forceUpdate set disableUpdate. Restore or discard the disposable instance afterward.

**Verify**: `node --test test/update-helper.test.js && make linux ARCHID=6` must pass. Inspect the disposable instance's `meshagent.log` with `grep -F 'SelfUpdate ->' meshagent.log`; expected applicable lines are above. No live agent/server or platform runner: report manual checks as unverified, not a STOP.

## Test plan

- New `test/update-helper.test.js`: Node built-in test runner with injected host dependencies, successful staging and rename, copy failure, rename failure, cleanup failure, original destination never unlinked first.
- No existing standalone update test was established during recon; do not assume `make test` covers Duktape-dependent agentcore.c.
- Native code is build-gated; platform/manual matrix covers same-filesystem and EXDEV replacement, mode preservation, denied permission, hostile-looking paths, restart failures and malformed PE metadata.
- Windows console/tray update remains unchanged and unverified. Record all unavailable platform checks explicitly.

## Done criteria

- [ ] Linux build and JS regression commands exit 0.
- [ ] All three POSIX update paths share checked atomic replacement and never remove the installed destination first.
- [ ] All four explicit service restarts use argv, not `sh -c`; exec/restart occurs only after replacement success.
- [ ] PE/trailer bounds precede buffer use and arithmetic; malformed-file matrix is passed or explicitly unverified on unavailable Windows.
- [ ] JS tests prove copy/rename failure preserves the original; Windows binding uses replacement-capable rename.
- [ ] Manual logs and platform limitations recorded honestly; no production service was used for testing.
- [ ] Only in-scope files changed, readme updated and index row updated by its owner.

## STOP conditions

Stop for source drift, a verification failure twice after a reasonable fix, or required changes outside scope. Stop if existing signature/hash semantics cannot be preserved while bounding offsets, or if atomic replacement requires deleting the destination first. Stop if the service runner would require changing installation policy. Missing documentation files, unavailable Windows/macOS builds, and no live agent/server are not STOP conditions: report as unverified and complete reachable work.

## Maintenance notes

The Windows console/tray updater is deliberately deferred; do not imply it became atomic. Review restart termination semantics and shared scratch-pad lifetimes carefully. `.github/PULL_REQUEST_TEMPLATE.md:25-26` requires re-embedding changed modules into `microscript/ILibDuktape_Polyfills.c`; the agent runs embedded copies. Re-embed update-helper with the repository workflow before delivery, preserving any concurrent module changes. If a reviewer owns `plans/README.md`, send the result rather than editing the shared index.
