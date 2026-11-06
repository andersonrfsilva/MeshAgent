# Plan 005: Reject every nonmatching locked ServerID

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the "STOP conditions" section occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/agentcore.c meshcore/serverid_match.h test/native/test_serverid.c test/native/test_parsers.c makefile plans/005-serverid-lock-compare.md plans/README.md`
> Compare changed source with the excerpts below. Expected additive test infrastructure from plan 001 is not source drift; an unexplained mismatch is a STOP condition.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: plans/001-*.md (native test infrastructure)
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

The Windows ServerID lock skips its content comparison when the lengths match. Consequently, a different ID of the expected length passes this lock. Require both equal lengths and equal case-insensitive contents without reading outside either input.

## Current state

- `meshcore/agentcore.c` contains the Windows-only lock enforcement. At `meshcore/agentcore.c:4327-4335`:

```c
#ifdef WIN32
	if (agent->ID_LOCK[0] != 0)
	{
		if (f->datalength > sizeof(agent->ID_LOCK) || (strnlen_s(agent->ID_LOCK, sizeof(agent->ID_LOCK)) != f->datalength && strncasecmp(agent->ID_LOCK, f->data, f->datalength) != 0))
		{
			printf("agentcore: ServerID Lock: ServerID MISMATCH for: %s\n", host);
			free(host); free(path);
			ILibDestructParserResults(rs);
			ILibLifeTime_Add(ILibGetBaseTimer(agent->chain), agent, 5, MeshServer_ConnectEx_Lockout_Retry, NULL);
```

- The supplied ID is a length-delimited parser field, not necessarily NUL-terminated. The lock is a bounded character array. Preserve the outer empty-lock bypass.
- `makefile:240` uses `-std=gnu99`; `makefile:857-858` defines `linux` and passes `ARCHID`. Match tabs and Allman braces in the surrounding C code.
- Plan 001 supplies `test/native/t.h`, the sole harness `main` in `test/native/test_parsers.c`, and `TEST_SOURCES` in `makefile`. These are prerequisite-created files, not files observed at the planned commit.

## Commands you will need

Run from the repository root. Commands are execution gates, not claims that the advisor ran them.

| Purpose | Command | Expected on success |
|---|---|---|
| Prerequisite | `make -n test` | Native harness recipe exists |
| Native regression | `make test` | All tests pass under ASan/UBSan |
| Linux compilation | `make linux ARCHID=6` | Exit 0 |
| Clean, if required | `make clean` | Exit 0; do not delete user artifacts manually |
| Scope | `git diff --name-only` | Only allowed files and pre-existing user changes |

## Scope

**In scope**:
- `meshcore/agentcore.c`
- `meshcore/serverid_match.h` (create)
- `test/native/test_serverid.c` (create)
- `test/native/test_parsers.c` and `makefile` (test registration only)
- `plans/005-serverid-lock-compare.md` (implementation outcome and verification notes)
- `plans/README.md` (status only, if present)

**Out of scope**: DNS locks, certificate authentication, ServerID decoding, timer identities, JavaScript, server configuration formats, and any weakening of lock policy.

## Git workflow

- Branch: `advisor/005-serverid-lock-compare`.
- Preserve existing user changes. Commit one logical fix using `agentcore: fix ServerID lock comparison (#005)`; use a real issue number instead if supplied.
- Do not push or open a PR without instruction.

## Steps

### Step 1: Add a portable, bounded comparison and regression tests

Create an include-guarded `meshcore/serverid_match.h` with `static int MeshAgent_ServerIdMatches(const char* lock, size_t lockCap, const char* id, size_t idLen)`. Include only standard headers. Return 0 for NULL pointers, zero capacity, or a lock with no NUL within `lockCap`. Find the lock length with a bounded loop, require that length to equal `idLen`, then compare exactly that many bytes. Fold ASCII A–Z to a–z using unsigned bytes; ServerIDs are ASCII hexadecimal, so no locale or platform-specific `strncasecmp` is needed. Never read `id[idLen]`. Two empty non-NULL strings may match; the caller still bypasses an unset lock.

Create `test/native/test_serverid.c`, include `t.h`, follow plan 001's assertion and test-registration convention, and export one test entry without another `main`. Register it in `test_parsers.c` and `TEST_SOURCES`. Test exact equality, mixed-case equality, same-length unequal content, shorter prefix, longer ID, ID length above capacity, unterminated lock, zero capacity, NULL inputs, and a non-NUL-terminated ID buffer of exactly the supplied length.

Use `TEST(test_serverid)` and `CHECK_INT(actual, expected)` from plan 001's `t.h`; declare and call `test_serverid()` from the existing runner. `t.h` also provides `CHECK(x)` and `CHECK_BYTES(actual, expected, length)`. Keep the runner's existing `failures` counter and sole `main`.

**Verify**: `make test` → all tests pass, including the new comparisons, without sanitizer errors.

### Step 2: Route the Windows lock through the tested helper

Include the new header under the same Windows compilation guard as its use. Replace only the faulty condition with `!MeshAgent_ServerIdMatches(agent->ID_LOCK, sizeof(agent->ID_LOCK), f->data, f->datalength)`. Keep the existing message, cleanup, retry, return, and outer `ID_LOCK[0]` check unchanged. Do not edit the timer expression if plan 007 already changed it.

**Verify**: `make linux ARCHID=6 && make test` → exit 0. `grep -n 'MeshAgent_ServerIdMatches' meshcore/agentcore.c meshcore/serverid_match.h` → exactly the definition and intended call. Linux does not compile the WIN32 call site: record Windows compilation as unverified unless a Windows builder actually ran it.

### Step 3: Record the security fix and platform evidence

Update this plan's outcome notes and the index status, recording the bounded helper tests separately from Windows integration coverage. If the index is absent, record that fact here rather than creating another documentation file.

**Verify**: `git diff --check` → exit 0; `git diff --name-only` → no unexplained out-of-scope changes.

## Test plan

Use plan 001's native harness, not Duktape and not a live server. The critical regression is an ID with exactly the lock's length but one different byte: it must return 0. A case-only difference must return 1. Tests must exercise the real header used by production, not a copied comparison. Run `make test` and `make linux ARCHID=6`. Windows lockout behavior and WIN32 compilation remain unverified on Linux; do not describe the Linux build as Windows coverage.

## Done criteria

- [ ] `make test` passes with all listed edge cases.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] The old compound `strnlen_s`/`strncasecmp` condition is absent from the ServerID lock site.
- [ ] The WIN32 site calls the tested helper and preserves its cleanup/retry behavior.
- [ ] `git diff --check` passes; changes stay within scope.
- [ ] Outcome and index status are updated, or missing index is reported.
- [ ] Windows build/manual lockout evidence is recorded accurately, including unverified results.

## STOP conditions

Stop and report if `make test` is absent; complete plan 001 first. Stop for unexplained drift in the lock semantics, a request to alter the DNS lock, or any need to change credential storage. Stop if a verification fails twice after one reasonable correction. An unavailable Windows builder, missing documentation index, or missing live agent/server is not a STOP: report as unverified.

## Maintenance notes

Keep the helper independent of Windows and Duktape so native sanitizers continue to cover it. Review the length check before the byte comparison. Empty locks must continue to mean no configured lock. The PR template at `.github/PULL_REQUEST_TEMPLATE.md:23-26` requires platform disclosure and re-embedding changes to `modules/` into `microscript/ILibDuktape_Polyfills.c`; this plan changes no JavaScript and requires no re-embedding.
