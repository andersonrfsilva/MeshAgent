# Plan 011: Bound microstack reads and repair small lifetime and progress defects

> **Executor instructions**: Follow each step and run its verification before continuing. Stop and report on the STOP conditions; do not improvise. Update this plan's row in `plans/README.md` unless the dispatching reviewer owns the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microstack/ILibIPAddressMonitor.c microstack/ILibRemoteLogging.c microstack/ILibCrypto.c microstack/ILibSimpleDataStore.c microstack/ILibAsyncServerSocket.c microstack/ILibWebClient.c microstack/ILibAsyncSocket.c microstack/ILibWebServer.c microstack/ILibParsers.c microscript/ILibDuktape_Helpers.c test/native makefile plans/README.md`
> Compare modified source with Current state excerpts. Plan 001 may already repair the two XML sites: skip those edits if already applied and keep their regression coverage. Other unexplained source mismatches are STOP conditions.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: LOW
- **Depends on**: plan 001, native ASan/UBSan `make test` harness
- **Category**: security + bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Several small boundary and lifecycle defects can corrupt memory, expose data beyond buffers, hang compaction, or leave resumed listeners inactive. The fixes are local and preserve public APIs. A shared sanitizer harness provides reproducible coverage for native microstack code; Duktape-dependent code remains build-only.

## Current state

The source uses GNU C99, tabs, and Allman braces. `makefile:240` sets `-std=gnu99`; `makefile:857-858` defines the Linux target. Follow surrounding error handling, including `root->error` for datastore failure and existing disconnect/completion paths for HTTP parsing. Each numbered step below contains the actual current excerpt for its site and its patch shape; those excerpts are part of this Current state inventory.

Files and roles: `ILibIPAddressMonitor.c` receives netlink messages; `ILibRemoteLogging.c` formats and dispatches logs; `ILibCrypto.c` converts certificates and performs RSA; `ILibSimpleDataStore.c` compacts records; socket/client/server files parse network input; `ILibParsers.c` owns XML, decompression, and file-backed records. `microscript/ILibDuktape_Helpers.c` formats runtime logs and cannot be linked into the microstack-only test binary.

The PKCS#7 sizing caller must remain compatible:

```c
// microscript/ILibDuktape_net.c:2764,2769-2772 (reference only)
int val = util_from_pkcs7b_string(buffer, (int)len, NULL, 0);
duk_push_fixed_buffer(ctx, val);
out = Duktape_GetBuffer(ctx, -1, NULL);
duk_push_buffer_object(ctx, -1, 0, val, DUK_BUFOBJ_NODEJS_BUFFER);
util_from_pkcs7b_string(buffer, (int)len, out, val);
```

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Native sanitizer tests, after 001 | `make test` | all pass, no ASan/UBSan reports |
| Linux integration build | `make linux ARCHID=6` | exit 0 |
| Clean rebuild if needed | `make clean && make linux ARCHID=6` | exit 0 |
| Caller review before edits | `rg -n '<symbol>' microstack microscript meshcore` | inspect every caller of the symbol being changed |

`make test` is supplied by plan 001, not present by assumption at the planning baseline. STOP if it is missing. No new main function: add tests to the harness with the existing `test/native/t.h` assertions and register through the single main in `test/native/test_parsers.c`.

## Scope

**In scope**:
- `microstack/ILibIPAddressMonitor.c`, `microstack/ILibRemoteLogging.c`, `microstack/ILibCrypto.c`, `microstack/ILibSimpleDataStore.c`.
- `microstack/ILibAsyncServerSocket.c`, `microstack/ILibWebClient.c`, `microstack/ILibAsyncSocket.c`, `microstack/ILibWebServer.c`, `microstack/ILibParsers.c`.
- `microscript/ILibDuktape_Helpers.c` (formatted logging only).
- `test/native/` (existing harness files and narrowly scoped new regression files).
- `makefile` (test source/link lists only if the harness needs them).
- `plans/README.md` (status if delegated).

**Out of scope**: Duktape binding span fixes in plan 012; Digest authentication precedence in plan 002; crypto library upgrades; datastore format changes; new parser frameworks; production API/header changes; Windows/macOS-only infrastructure. The PKCS#7 Duktape caller is read-only.

## Git workflow

Branch `advisor/011-microstack-small-fixes`. Commit by subsystem, for example `microstack: bound native parser reads (#011)`. Preserve unrelated changes. Do not push or open a PR unless instructed.

## Steps

### Step 1: Reset the netlink cursor for each receive

```c
// microstack/ILibIPAddressMonitor.c:116,121,129
struct nlmsghdr *nlh = (struct nlmsghdr *)buffer;
while ((len = recv(obj->mSocket, nlh, sizeof(buffer), 0)) > 0)
nlh = NLMSG_NEXT(nlh, len);
```

Receive into `buffer`, not the advanced `nlh`; reset `nlh = (struct nlmsghdr*)buffer` inside every successful receive iteration. Preserve netlink validation and coalesced update notification. Add a test-only wrapper if the loop can be isolated without production API changes: queue two datagrams, each containing a valid netlink message, and invoke one poll iteration. If the OS-dependent loop cannot enter the harness cleanly, mark this site build-only instead of inventing a fake successful test.

**Verify**: `make test && make linux ARCHID=6` → exit 0; no sanitizer error for the two-message test when available.

### Step 2: Clamp formatted remote-log length to bytes actually stored

```c
// microstack/ILibRemoteLogging.c:237-239
va_start(argptr, format);
len += vsnprintf(dest+len, 4096 - len, format, argptr);
va_end(argptr);
```

Validate the starting prefix/RawForwardOffset before pointer arithmetic. Store the formatter result separately; negative means no appended bytes, and truncation contributes at most remaining-capacity minus one. Pass only actual initialized bytes to sinks. Do not add the would-have-written length. Test a normal string, exact capacity, a much longer string, and invalid prefix capacity through a test wrapper or existing sink hook.

**Verify**: `make test && make linux ARCHID=6` → exit 0, captured log length never exceeds initialized buffer storage.

### Step 3: Apply the same formatting rule to Duktape logging

```c
// microscript/ILibDuktape_Helpers.c:1280,1284
len += vsnprintf(dest + len, sizeof(dest) - len, format, argptr);
Duktape_Console_Log(ctx, duk_ctx_chain(ctx), logType, dest, (duk_size_t)len);
```

Use the same signed return handling and capacity-minus-one clamp before converting to `duk_size_t`. Preserve the function's no-format path. Do not link this Duktape file into `make test` or create a broad new formatting abstraction.

**Verify**: `make test && make linux ARCHID=6` → exit 0. This site's runtime coverage is build-only; native logging tests do not cover Duktape logging.

### Step 4: Reject short remote-logging command headers

```c
// microstack/ILibRemoteLogging.c:368-374
if(dataLen == 0 || userContext == NULL)
{
	return 1;
}

module = ILibRemoteLogging_ReadModuleType(data);
flags = ILibRemoteLogging_ReadFlags(data);
```

Require non-null data and at least four bytes before either header read. Preserve the existing invalid-input return and avoid acquiring the session lock on invalid frames. Test lengths 0, 1, 2, 3, and a valid four-byte header.

**Verify**: `make test && make linux ARCHID=6` → exit 0; short commands produce no sink callback or out-of-bounds read.

### Step 5: Reject missing remote-logger command payloads

```c
// microstack/ILibRemoteLogging.c:563-565
if ((flags & ILibRemoteLogging_Command_Logger_Flags_ENABLE) == ILibRemoteLogging_Command_Logger_Flags_ENABLE)
{
	switch (data[0])
```

Review the whole command handler and guard each payload read with its required byte count. At minimum ENABLE requires one payload byte before data[0]. Place rejection before locking or ensure every exit releases the lock. Do not mistake the four-byte dispatch header for payload length. Add empty ENABLE payload and valid one-byte command regressions.

**Verify**: `make test && make linux ARCHID=6` → exit 0, malformed commands return without lock leaks.

### Step 6: Cache RSA size before freeing the key

```c
// microstack/ILibCrypto.c:1458-1462
*encdata = (char*)malloc(RSA_size(rsa));
len = RSA_public_encrypt(datalen, (const unsigned char*)data, (unsigned char*)*encdata, rsa, RSA_PKCS1_OAEP_PADDING);
EVP_PKEY_free(pkey);
RSA_free(rsa);
if (len == RSA_size(rsa)) return len;
```

Store RSA size once after confirming public-key/RSA acquisition succeeded. Use it for validation, allocation, and post-encryption comparison. Preserve OAEP and failure cleanup; no access to rsa after `RSA_free`. Test successful encryption and encryption failure using a test key, or an existing crypto fixture if present.

**Verify**: `make test && make linux ARCHID=6` → exit 0, no RSA use-after-free report.

### Step 7: Validate PKCS#7 and preserve two-pass sizing

```c
// microstack/ILibCrypto.c:998-1001
p7 = d2i_PKCS7_bio(bio, NULL);

md_algs = p7->d.sign->md_algs;
sinfo = p7->d.sign->signer_info;
// microstack/ILibCrypto.c:1020-1023
if (outLen >= (int)outBuffer->length)
{
	memcpy_s(out, outLen, outBuffer->data, outBuffer->length);
	out[outBuffer->length] = 0;
```

Check BIO creation, decode result, and signed-data type before accessing `p7->d.sign`. Validate integer representability of payload size plus terminator. For `out == NULL` or insufficient capacity return required size including NUL; write only when `out != NULL` and `outLen > payloadLength`. Preserve the existing success return convention and the Duktape caller's sizing flow. Free PKCS7 and both BIOs on every exit using one cleanup path. Test malformed data, wrong PKCS#7 type, sizing query, exact payload-only capacity, payload-plus-one capacity, and invalid/empty input.

**Verify**: `make test && make linux ARCHID=6` → exit 0; no write occurs during a NULL-output sizing call and the terminator remains inside capacity.

### Step 8: Abort compaction on zero-progress reads

```c
// microstack/ILibSimpleDataStore.c:1003-1005,1011-1012
valueLen = (int)fread(value, 1, bytesLeft > 4096 ? 4096 : bytesLeft, root->dataFile);
bytesWritten = (int)fwrite(value, 1, valueLen, compacted);
if (bytesWritten != valueLen)
totalBytesWritten += bytesWritten;
bytesLeft -= valueLen;
```

If a read returns zero while bytesLeft is positive, set `root->error = 1` and exit the loop before writing. Treat read errors as failure as well. Preserve the caller's failed-compaction rollback and do not replace the original datastore on failure. Test: create a datastore entry, retain its indexed length, truncate its backing file below that length, and compact under the harness timeout. Assert failure, prompt return, and preservation of original-path contents; add a valid compaction control.

**Verify**: `make test && make linux ARCHID=6` → exit 0, truncated compaction terminates rather than hanging.

### Step 9: Put resumed server sockets into listening mode

```c
// microstack/ILibAsyncServerSocket.c:523
if (bind(m->ListenSocket, (struct sockaddr*)&localif, INET_SOCKADDR_LENGTH(localif.sin6_family)) != 0) { close(m->ListenSocket); m->ListenSocket = (SOCKET)~0; return; }
// microstack/ILibAsyncServerSocket.c:533
m->listening = 0;
// microstack/ILibAsyncServerSocket.c:736-737 (initial creation)
RetVal->listening = 1;
listen(RetVal->ListenSocket, 4);
```

After successful bind, restore the initial path's nonblocking socket setup and `listen(..., 4)` before advertising readiness. Check listen failure, close with the correct platform API, and invalidate the socket. Set listening state only after success. Keep port discovery and IPv4/IPv6 behavior. Add a loopback stop/resume/connect test if the harness already provides a runnable chain; otherwise report the integration case unverified rather than changing the harness into a scheduler framework.

**Verify**: `make test && make linux ARCHID=6` → exit 0; runnable loopback integration accepts a new connection after resume.

### Step 10: Validate chunk lengths before entering the data state

```c
// microstack/ILibWebClient.c:939-943
pr = ILibParseString(buffer,0,i-2,";",1);
pr->FirstResult->data[pr->FirstResult->datalength] = '\0';
wcdo->chunk->bytesLeft  = (int)strtol(pr->FirstResult->data,&hex,16);
*p_beginPointer = i;
wcdo->chunk->Flag=wcdo->chunk->bytesLeft==0?FOOTERCHUNK:DATACHUNK;
```

Validate the length token as one or more hexadecimal digits, without sign or whitespace. Reset errno, parse into a wide signed result, require full-token consumption and no ERANGE, and require value <= INT_MAX before narrowing. Preserve `;` extensions. On malformed input free parser results and use the existing request error/disconnect path; never classify invalid input as zero-sized final chunk. Add empty, negative, signed, nonhex, trailing-garbage, overflow, valid zero, and valid extension cases.

**Verify**: `make test && make linux ARCHID=6` → exit 0; malformed chunk lengths cannot transition to DATACHUNK or FOOTERCHUNK.

### Step 11: Require six available bytes for TLS detection

```c
// microstack/ILibAsyncSocket.c:301,307
if (endPointer < 5) { return 0; }
ILibAsyncSocket_TLSHandshakeType tlsHandshakeType = (ILibAsyncSocket_TLSHandshakeType)(buffer+offset+5)[0];
```

First require nonnegative offset and endPointer >= offset, then require `endPointer - offset >= 6`. Keep incomplete input classified as insufficient data. Inspect callers to retain the end-index convention rather than treating endPointer as length. Test remaining sizes 0–5, exactly six, and nonzero offsets.

**Verify**: `make test && make linux ARCHID=6` → exit 0 with no one-byte-overrun on five-byte records.

### Step 12: Guard empty Digest tokens and require the scheme prefix

```c
// microstack/ILibWebServer.c:1184-1190
len = ILibTrimString(tokenValue, len);
if ((*tokenValue)[0] == '\'' || (*tokenValue)[0] == '\"')
{
	*tokenValue += 1;
	len -= 1;
}
if ((*tokenValue)[len - 1] == '\'' || (*tokenValue)[len - 1] == '\"')
// microstack/ILibWebServer.c:1200
struct parser_result *pr = ILibParseStringAdv(value, 7, valueLen - 7, ",", 1);
```

Check len before both first-byte and last-byte indexing, including after removing an opening quote. Reject malformed unmatched quotes; retain valid empty quoted-value behavior without indexing. Require at least seven bytes and a case-insensitive `Digest ` scheme before subtracting seven. Do not change plan 002's authentication-precedence work. Test empty values, one quote, paired empty quotes, whitespace-only values, short headers, wrong scheme, and a valid Digest header.

**Verify**: `make test && make linux ARCHID=6` → exit 0 with no unsigned underflow or negative parse length.

### Step 13: Bound file-backed record reads by actual scratch capacity

```c
// microstack/ILibParsers.c:11518-11519; repeated at 11528-11529
br = fread(buffer, sizeof(char), 2 * sizeof(unsigned int), source);
if (fread(buffer + br, sizeof(char), retVal->dataLen, source) != retVal->dataLen) { retVal = NULL; }
// microstack/ILibParsers.c:11545
((void**)extraMemory)[1] = &extraMemory[offset];
```

`buffer` starts at `&ptr[2]`; `ptr[1]` points to the path stored after scratch space. Derive capacity from this existing allocation layout, excluding the path and two pointer slots; do not change the disk format. Require successful seek and a complete fixed header before inspecting dataLen. Require dataLen <= scratchCapacity - headerSize before reading payload in both head and next paths. Return NULL on malformed/truncated records. Add tests with partial headers, oversized dataLen, capacity-edge payload, truncated payload, and a valid second record. Ensure the test cannot overwrite its stored path metadata.

**Verify**: `make test && make linux ARCHID=6` → exit 0; corrupt records return NULL without overwriting scratch or path data.

### Step 14: Fix XML read ordering only if plan 001 has not already done so

```c
// microstack/ILibParsers.c:5064
while (buffer[offset]!='<' && length>0)
// microstack/ILibParsers.c:5097
while (field->data+CommentIndex < buffer+offset+length && memcmp(field->data+CommentIndex,"-->",3)!=0)
```

Check remaining length before reading the next byte. Before comparing the three-byte terminator, require at least three bytes remaining using subtraction after establishing pointer bounds. Preserve malformed-comment cleanup behavior. Skip source changes already applied by 001, but retain/add tests for zero length, no opening delimiter, unterminated comments, and tails containing only one/two terminator bytes.

**Verify**: `make test && make linux ARCHID=6` → exit 0; XML cases pass under ASan/UBSan.

### Step 15: Honor compressed input and output lengths

```c
// microstack/ILibParsers.c:1663,1668,1682,1687
UNREFERENCED_PARAMETER( bufferLength );
memcpy_s(CurrentUnCompressed, (int)*CurrentCompressed, CurrentCompressed + 1, (int)*CurrentCompressed);
memcpy_s(CurrentUnCompressed, length, CurrentUnCompressed - offset, length);
} while (CurrentUnCompressed < EndPtr);
```

Reject negative lengths and allocation overflow. Track input/output remaining counts. Require the literal-length byte, full literal span, and two-byte compressed block before reads; require literal/backreference lengths fit output capacity. Require a nonzero backreference offset no greater than bytes already produced whenever length is nonzero. Preserve valid overlapping backreference semantics with an appropriate bounded forward copy rather than unsafe overlapping memcpy. Handle zero output length without entering a do/while read. Free the result and return NULL on malformed input. Search all callers before changing failure behavior; the planning search found declaration/definition only in C/H, so network exposure is not established. Do not describe this as a confirmed remotely reachable flaw. Test truncated literal/block, invalid backreference, output overflow, zero output, and a valid literal/backreference sequence.

**Verify**: `make test && make linux ARCHID=6` → exit 0; malformed compressed input never reads or writes beyond supplied spans.

## Test plan

Use the plan-001 harness's `test/native/t.h` and single `main` registration in `test/native/test_parsers.c`. Add no second main. Link only required microstack objects and existing crypto dependencies; do not add Duktape objects. Mandatory regressions: truncated datastore compaction, XML short tails, and file-backed record lengths. Netlink two-queued-message coverage is conditional on a small test wrapper; otherwise label that site build-only. Add directly testable formatting, crypto, chunk, TLS, Digest, and decompression cases above. Use temporary files and local loopback only. Every command must finish with no sanitizer diagnostics. Record build-only and unavailable integration cases explicitly.

## Done criteria

- [ ] `make test` passes with mandatory compaction/XML/record regressions and no sanitizer reports.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] Every numbered site is fixed or documented as already fixed by prerequisite 001.
- [ ] No `RSA_size(rsa)` occurs after its free in util_rsaencrypt.
- [ ] No unchecked would-have-written formatted length reaches either sink.
- [ ] No compaction loop can continue after a zero-progress read.
- [ ] Header, payload, record, XML, and compressed spans are checked before access.
- [ ] Duktape-dependent logging and unavailable platform/runtime checks are labeled accurately.
- [ ] Only scoped files changed; status row updated if delegated.

## STOP conditions

Stop if `make test` from plan 001 is missing; if a mandatory harness regression cannot be added without changing public interfaces or linking Duktape; if the PKCS#7 return convention cannot remain compatible with the quoted sizing caller; if listener or HTTP error-path changes require out-of-scope files; if XML changes differ from both the baseline and the known plan-001 fix; or if a verification fails twice after a reasonable fix. Missing docs, no live agent/server, or Windows/macOS builds unavailable on Linux mean **report as unverified**, never STOP.

## Maintenance notes

Keep the fixes local; do not consolidate unrelated parsers. Review integer sign conversions and cleanup ordering carefully. Plan 012 also touches `ILibDuktape_Helpers.c`, but its argument-loop edits are separate from this plan's formatted logging. Changes in this plan do not require JS module re-embedding. Future disk-layout changes must update the file-backed capacity derivation and tests together. Preserve the documented distinction between confirmed bounds defects and unestablished caller exposure for the decompressor.
