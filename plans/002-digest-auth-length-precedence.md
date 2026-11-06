# Plan 002: Reject Digest nonce and response values with invalid lengths

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm its expected result before continuing. Stop and report on a STOP condition; do not improvise. Update this plan's row in `plans/README.md` unless the dispatching reviewer maintains it. If the index is missing, skip its update and report that fact.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microstack/ILibWebServer.c makefile test/native/test_digest.c test/native/test_parsers.c plans/002-digest-auth-length-precedence.md plans/README.md`
> Compare changed source with Current state. The harness files added by prerequisite 001 are expected; changed Digest expressions are not.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: `plans/001-native-test-harness-asan.md`
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Both Digest checks turn an invalid length into successful authentication because `== 0` applies to the whole conjunction. A caller that relies on these exported helpers can accept a malformed nonce or response. Put the content comparison inside the conjunction and preserve existing success/failure return values.

## Current state

- `microstack/ILibWebServer.c` implements native HTTP server Digest helpers. `ILibWebServer_Digest_IsCorrectRealmAndNonce` starts at line 1221. It parses the authorization table, validates realm and opaque expiry, computes the expected nonce, then returns at `microstack/ILibWebServer.c:1257`:
  ```c
  return((nonceLen == 32 && strncmp(nonce, calculatedNonce, 32)) == 0 ? 1 : 0);
  ```
- The exported presence check calls it at `microstack/ILibWebServer.c:1274`:
  ```c
  if (auth != NULL && ILibWebServer_Digest_IsCorrectRealmAndNonce(session, realm, realmLen) != 0) return 1;
  ```
- `ILibWebServer_Digest_ValidatePassword` starts at `microstack/ILibWebServer.c:1284`. The existing missing-field guard at lines 1310-1313 already returns 0 if the response is NULL. After calculating `result3`, line 1344 reads:
  ```c
  retVal = (responseLen == 32 && strncmp(result3, response, 32)) == 0 ? 1 : 0;
  ```
- For lengths other than 32, `length == 32 && ...` evaluates to 0; the outer `== 0` converts that to success. For length 32, the expression happens to compare content correctly.
- A scoped search for `ILibWebServer_Digest_` in `meshcore/` and `modules/` found no callers at the planned revision. The helpers are exported native library APIs; this evidence does not establish that the agent's primary server authentication is bypassed. Do not claim that broader exposure.
- Match tabs, Allman braces, and native `ILib*` names; the adjacent guard at `microstack/ILibWebServer.c:1310-1314` is the style exemplar. Keep return 1 for success and 0 for rejection.
- Prerequisite 001 supplies `make test`, `test/native/t.h`, global `int failures`, and the only `main` in `test/native/test_parsers.c`. It compiles native sources directly with `-DILIB_NATIVE_TESTS -fsanitize=address,undefined -g -O1`, not the Duktape runtime.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Prerequisite check | `make -n test` | Existing native test build/run recipe; if target does not exist, STOP |
| Regression gate | `make test` | Exit 0; all Digest cases pass; no sanitizer report |
| Exposure check | `grep -R -n 'ILibWebServer_Digest_' meshcore modules` | No matches at planned revision; exit 1 means no matches, not a failed test |
| Build | `make linux ARCHID=6` | Exit 0 on a configured Linux development host |
| Scope | `git diff --check && git status --short` | No whitespace errors or out-of-scope edits |

## Scope

**In scope**:
- `microstack/ILibWebServer.c`
- `test/native/test_digest.c` (create)
- `test/native/test_parsers.c` (register suite in existing main)
- `makefile` (register test source; retain `-DILIB_NATIVE_TESTS`)
- This plan's maintenance/completion notes and the index status row, if present.

**Out of scope**: replacement authentication algorithms, constant-time comparison redesign, Digest header parser redesign, realm/opaque policy changes, public API changes, application authentication, and JavaScript modules.

## Git workflow

- Branch: `advisor/002-digest-auth-length-precedence`.
- Commit logical units with `<area>: <summary> (#NNN)`, for example `security: reject invalid Digest lengths (#002)`.
- Preserve unrelated work; do not push or open a PR unless instructed.

## Steps

### Step 1: Add focused regression fixtures

Confirm 001 exists. Add `test/native/test_digest.c` using `TEST(name)`, `CHECK_INT(actual, expected)`, and `CHECK_BYTES` from `t.h`. Add it to `TEST_SOURCES` and call `test_digest()` from the existing `main`.

Exercise `ILibWebServer_Digest_IsCorrectRealmAndNonce` and `ILibWebServer_Digest_ValidatePassword`, not a duplicate of their boolean expressions. If private session internals prevent constructing fixtures in the test file, add fixture wrappers inside `ILibWebServer.c` under `#ifdef ILIB_NATIVE_TESTS`. Wrappers must create valid native session/header/table state, call the real functions, and tear it down. Use a valid realm, unexpired opaque value, expected nonce from the existing calculation routine, and a fixed GET/URI/user/password fixture for the response. Do not start a server or use credentials from a live agent.

For each function, check lengths 0, 1, 31, 32, and 33. For 32, test one exact match and one wrong byte; only the exact match succeeds. For short values allocate exactly the declared length (a one-byte allocation is acceptable for zero), so incorrect comparisons cannot read unnoticed padding. Wrong-length fixtures must reach the target comparison: do not make realm, expiry, or username invalid first. Also cover a missing nonce with initialized zero length so it rejects safely. Initialize local nonce length to 0 and require `nonce != NULL` before its length/content check if the existing hash lookup does not guarantee that output.

**Verify**: `make -n test` → `test_digest.c` appears in the native recipe and no second main is introduced. Run `make test` against the old comparison once → wrong-length assertions fail, demonstrating both fixtures reach the defect. Do not commit a failing gate.

### Step 2: Correct both conjunctions

Use these load-bearing expressions:

```c
return((nonce != NULL && nonceLen == 32 && strncmp(nonce, calculatedNonce, 32) == 0) ? 1 : 0);
retVal = (responseLen == 32 && strncmp(result3, response, 32) == 0) ? 1 : 0;
```

Keep the response's existing NULL guard. The nonce NULL guard is local to making this predicate safe; do not broaden parser behavior in this plan. Preserve the rest of nonce calculation, expiration, and response hashing.

**Verify**: `make test` → every wrong-length and wrong-content case returns 0, exact matching 32-byte values return 1, and ASan/UBSan remain silent.

### Step 3: Check compatibility and record bounded exposure

Run the release build and the scoped caller search. Record the two affected API names, the tests, and the absence or presence of direct callers in this plan's completion notes; do not describe an unproven agent-wide login bypass. Update the index if present.

**Verify**: `make linux ARCHID=6 && git diff --check` → exit 0. `grep -R -n 'ILibWebServer_Digest_' meshcore modules` → no matches, or explicitly record newly discovered caller locations without changing those callers in this plan.

## Test plan

- New suite: `test/native/test_digest.c`; pattern: 001's `test_parsers.c` and `t.h`.
- Both real validation paths: lengths 0, 1, 31, 33 reject; exact matching 32 accepts; wrong-content 32 rejects.
- Nonce fixture retains valid realm and unexpired opaque data; response fixture retains valid hash inputs.
- Missing nonce rejects without undefined behavior. No network, real account, or live agent is needed.
- `make test` is the acceptance gate; do not weaken fixtures when old code fails.

## Done criteria

- [ ] `make test` exits 0 with both real Digest validation paths covered.
- [ ] Both production expressions put `strncmp(...) == 0` inside the length conjunction.
- [ ] Wrong lengths never produce success and never trigger sanitizer reads beyond fixture buffers.
- [ ] Release Linux build passes, or the exact environment limitation is reported as unverified.
- [ ] `git diff --check` passes and only scoped files changed.
- [ ] Index updated, or missing index skipped and noted.

## STOP conditions

- `make test` does not exist: prerequisite 001 has not landed.
- Digest implementation drift means these expressions no longer match or fixtures cannot reach them without changing authentication policy.
- A real-function fixture requires linking the Duktape runtime; report the missing native setup instead of adding Duktape.
- Verification fails twice after a reasonable fix attempt, or the fix needs an out-of-scope file.
- No Windows build, missing documentation, or no live server/agent is not a STOP: report as unverified/skip and note. These tests do not need live services.

## Maintenance notes

- Preserve precedence tests if Digest code is reorganized. Length validation must short-circuit content reads.
- Test wrappers must stay conditional on `ILIB_NATIVE_TESTS`; production exports must not grow for tests.
- No JavaScript changes or re-embedding are needed. Future changes to `modules/*.js` run in Duktape and require re-embedding into `microscript/ILibDuktape_Polyfills.c`; flat basenames must remain unique.
