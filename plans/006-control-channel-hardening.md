# Plan 006: Bound control inputs and close rejected authentication sessions

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If a STOP condition occurs, stop and report — do not improvise. Update this plan's row in `plans/README.md` when done, unless a reviewer owns the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- meshcore/agentcore.c meshcore/control_input_bounds.h test/native/test_control_bounds.c test/native/test_parsers.c makefile plans/006-control-channel-hardening.md plans/README.md`
> Compare changed source with the excerpts below. Plan 001's additive harness files are expected; unexplained source mismatches require stopping.

## Status

- **Priority**: P1
- **Effort**: S
- **Risk**: LOW
- **Depends on**: plans/001-*.md
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Ordinary control messages can reach a two-byte read without containing two bytes. Authentication failures can leak a parsed certificate and leave the rejected connection open. Configuration imports also have an empty-value underflow and an unchecked decode destination. Bound those accesses and release owned authentication objects before disconnecting.

## Current state

`meshcore/agentcore.c` implements control dispatch, authentication, and `.msh` import. Its entry reads before checking length (`meshcore/agentcore.c:3004-3006`):

```c
void MeshServer_ProcessCommand(ILibWebClient_StateObject WebStateObject, MeshAgentHostContainer *agent, char *cmd, int cmdLen)
{
	unsigned short command = ntohs(ILibUnaligned_Read16(cmd));
```

The reassembled path checks `messageLen >= sizeof(uint16_t)` at `meshcore/agentcore.c:3778`, but the ordinary path calls `MeshServer_ProcessCommand(WebStateObject, agent, bodyBuffer, endPointer);` at `:3949` without that minimum.

Authentication ownership and failure sites (`meshcore/agentcore.c:3118-3123,3131-3133,3146-3148,3164-3166`):

```c
X509* serverCert = NULL;
EVP_PKEY *evp_pubkey;
RSA *rsa_pubkey;
```
```c
if (!d2i_X509(&serverCert, (const unsigned char**)&AuthVerify->cert, AuthVerify->certLen)) { printf("Invalid server certificate\r\n"); break; } // TODO: Disconnect
```
```c
printf("Server certificate mismatch\r\n");	// TODO: Disconnect
if (agent->controlChannelDebug != 0) { ILIBLOGMESSAGEX("Server certificate mismatch"); }
break;
```
```c
evp_pubkey = X509_get_pubkey(serverCert);
rsa_pubkey = EVP_PKEY_get1_RSA(evp_pubkey);
if (RSA_verify(NID_sha384, (unsigned char*)ILibScratchPad, UTIL_SHA384_HASHSIZE, (unsigned char*)AuthVerify->signature, AuthVerify->signatureLen, rsa_pubkey) == 1)
```
```c
RSA_free(rsa_pubkey);
EVP_PKEY_free(evp_pubkey);
X509_free(serverCert);
```

The existing disconnect API is `ILibWebClient_Disconnect(agent->controlChannel);` at `meshcore/agentcore.c:3653`. The completion callback resets authentication and connection state at `:3939-3943`. Use the current `WebStateObject` when rejecting its authentication; do not bypass the normal disconnect callback or reconnect manually.

The `.msh` importer computes `size_t valLen`, then reads before checking zero (`meshcore/agentcore.c:4704-4707`):

```c
val = key + keyLen + 1;
valLen = f->datalength - keyLen - 1;
if (val[valLen - 1] == 13) { --valLen; }
valLen = ILibTrimString(&val, valLen);
```

At `meshcore/agentcore.c:4718-4721`:

```c
if (valLen > 2 && ntohs(ILibUnaligned_Read16(val)) == HEX_IDENTIFIER)
{
	// HEX value
	ILibSimpleDataStore_PutEx(agent->masterDb, key, keyLen, ILibScratchPad2, util_hexToBuf(val + 2, valLen - 2, ILibScratchPad2));
```

`microstack/ILibCrypto.c` owns the existing decoder. It does not know destination capacity (`microstack/ILibCrypto.c:238-242`):

```c
size_t __fastcall util_hexToBuf(char *hexString, size_t hexStringLength, char* output)
{
	size_t i, x = hexStringLength / 2;
	for (i = 0; i < x; i++) { output[i] = (char)util_hexToint(hexString + (i * 2), 2); }
	return i;
```

Conventions: C gnu99 (`makefile:240`), tabs and Allman braces as in `agentcore.c:3004-3006`. Plan 001 creates `t.h` with `TEST(name)`, `CHECK(x)`, `CHECK_INT(actual, expected)`, and `CHECK_BYTES(actual, expected, length)`; one `main` in `test/native/test_parsers.c` calls suites. Production Duktape-dependent `agentcore.c` is build-only, not a native harness source.

## Commands you will need

Run at the repository root. These are prescribed checks, not advisor-executed results.

| Purpose | Command | Expected on success |
|---|---|---|
| Prerequisite | `make -n test` | Harness exists |
| Bounds tests | `make test` | All tests pass; no ASan/UBSan errors |
| Production compile | `make linux ARCHID=6` | Exit 0 |
| Clean if needed | `make clean` | Exit 0 |
| Patch hygiene | `git diff --check` | Exit 0 |

## Scope

**In scope**:
- `meshcore/agentcore.c`
- `meshcore/control_input_bounds.h` (create, pure bounded input helpers only)
- `test/native/test_control_bounds.c` (create)
- `test/native/test_parsers.c` and `makefile` (test registration only)
- `plans/006-control-channel-hardening.md` (implementation and evidence notes)
- `plans/README.md` (status only if present)

**Out of scope**: redesigning authentication, changing accepted signature algorithms or hash fallback, global decoder behavior, other commands' protocol payloads, credentials, retries, JavaScript, and embedding `agentcore.c` into the native test harness.

## Git workflow

- Branch: `advisor/006-control-channel-hardening`.
- Preserve user changes; commit logical units using `agentcore: bound control inputs and reject invalid authentication (#006)` or the assigned issue number.
- Do not push or open a PR unless instructed.

## Steps

### Step 1: Put the command header guard before the first read

Insert `if (cmdLen < 2) { return; }` before initializing `command` in `MeshServer_ProcessCommand`. This rejects negative lengths as well. Keep the existing fragmented-path guard; the shared entry protects all callers. Do not move reads into logging ahead of the guard.

**Verify**: `make linux ARCHID=6` → exit 0. `grep -n -A 5 '^void MeshServer_ProcessCommand' meshcore/agentcore.c` → the length guard appears before `ILibUnaligned_Read16`.

### Step 2: Give authentication one cleanup path and disconnect on rejection

Inside the `MeshCommand_AuthVerify` certificate-processing block, initialize `evp_pubkey` and `rsa_pubkey` to NULL alongside `serverCert`. Add a local rejection flag and a single cleanup label within that block. Route malformed certificate, failed public-key digest, both hash mismatches, missing `X509_get_pubkey`, missing `EVP_PKEY_get1_RSA`, and failed `RSA_verify` to cleanup with rejection set. Preserve SHA384 then SHA256 fallback and existing success actions.

At cleanup, free each non-NULL RSA, EVP_PKEY, and X509 exactly once, in that order. Then, on rejection, call `ILibWebClient_Disconnect(WebStateObject)` and return immediately from `MeshServer_ProcessCommand`. Free before disconnect: the disconnect callback can synchronously change connection state. Do not dereference a key after freeing it or call `EVP_PKEY_get1_RSA` on NULL. Successful verification must still send agent information and must not disconnect. This block must never mark authentication successful on a digest/key failure.

**Verify**: `make linux ARCHID=6` → exit 0 with the existing OpenSSL configuration. `git diff --check` → exit 0. On a disposable live test server, an invalid certificate/hash/signature or non-RSA key closes that connection without authentication; a valid certificate still connects. No live agent/server means report this behavior as unverified, not passed.

### Step 3: Bound configuration values before indexing or decoding

Create a small include-guarded `meshcore/control_input_bounds.h` with two static, platform-independent helpers: one trims at most a trailing CR given `(const char *value, size_t length)` and checks `length > 0` before `value[length - 1]`; one answers whether a hex payload length fits a destination capacity using `hexLength / 2 <= capacity`. Use the first in place of the raw trailing-CR access and the second immediately before the `.msh` `util_hexToBuf` call, passing `valLen - 2` and `sizeof(ILibScratchPad2)`.

For a decoded size above capacity, emit a fixed diagnostic without the configuration value, skip storing that entry, and continue to the next line using the loop's existing advancement. Do not truncate, delete the existing datastore value, exit the whole import, or add a `continue` that skips advancement. Keep current odd-length hex behavior: the decoder writes floor(length/2) bytes. This plan does not redefine its syntax. Keep empty-value deletion behavior after the safe CR/whitespace trim.

**Verify**: `make linux ARCHID=6` → exit 0. `grep -n 'control_input_bounds\|sizeof(ILibScratchPad2)' meshcore/agentcore.c` → the new header and destination-capacity check are present.

### Step 4: Test the production bounds helpers without Duktape

Create `test/native/test_control_bounds.c` using `t.h`, export `test_control_bounds()`, register it in the existing `main`, and add the file to `TEST_SOURCES`. Include the production header rather than copying its expressions. Test zero-length value using a zero-readable-byte/NULL pointer (the helper must not dereference it), CR-only value, ordinary value, trailing CR, and hex payloads yielding capacity minus one, exactly capacity, and capacity plus one bytes. Test odd lengths around capacity and a very large `size_t` length so multiplication overflow is not introduced.

The entry command guard and OpenSSL paths remain production-build/manual coverage; do not claim these helper tests execute `MeshServer_ProcessCommand`.

**Verify**: `make test` → all existing and new tests pass under ASan/UBSan.

### Step 5: Record evidence and limitations

Update this plan with observed commands and any unverified live authentication/import cases. Update the index row if present; do not stop when it is missing.

**Verify**: `git diff --check && git diff --name-only` → clean patch and only in-scope implementation files, excluding explicitly preserved pre-existing user changes.

## Test plan

- Native bounds tests: all cases in step 4, following plan 001's `t.h` and single runner.
- Production integration: `make linux ARCHID=6` includes the real authentication path; `make test` does not.
- With a disposable server, send ordinary binary command messages of lengths zero and one; the agent must remain alive without dispatching them. Test valid authentication, wrong certificate hash, invalid signature, and unsupported/non-RSA key. Verify rejection closes the socket and does not emit authenticated state.
- With a disposable configuration/database, import an empty assignment and hex entries at/over scratch capacity; preserve deletion semantics for empty values and preserve the previous value on oversize rejection. Never use a production `.msh` or print its secrets.
- Missing live environment or non-Linux builder: report as unverified.

## Done criteria

- [ ] Command header read follows the `< 2` guard.
- [ ] Every rejection in the certificate-processing block frees all acquired objects before disconnecting.
- [ ] No NULL EVP/RSA key reaches key extraction or `RSA_verify`.
- [ ] Empty configuration values are never indexed at `valLen - 1`.
- [ ] Hex decode size is checked against the actual destination capacity before writing.
- [ ] `make test`, `make linux ARCHID=6`, and `git diff --check` exit 0.
- [ ] Scope, outcome notes, and index status are recorded; unverified integration checks are explicit.

## STOP conditions

Stop if plan 001's `make test` is absent, the authentication block has unexplained drift, or current OpenSSL ownership differs from the observed `get1`/free pairing. Stop if the fix requires a new authentication algorithm, protocol change, or unrelated decoder API change. Stop after a verification fails twice following a reasonable correction. Missing documentation files, Windows/macOS builds unavailable on Linux, and no live agent/server are not STOP conditions: report as unverified.

## Maintenance notes

Certificate pointers have different ownership: `EVP_PKEY_get1_RSA` adds a reference that must be freed separately. Keep the cleanup before disconnect even if callback behavior changes. The scratch bound must follow `sizeof(ILibScratchPad2)`, not a copied numeric constant. `.github/PULL_REQUEST_TEMPLATE.md:23-26` requires platform disclosure and re-embedding changed `modules/` JavaScript into `microscript/ILibDuktape_Polyfills.c`; neither JavaScript nor embedding changes are needed here.
