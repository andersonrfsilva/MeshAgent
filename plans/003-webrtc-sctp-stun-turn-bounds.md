# Plan 003: Bound WebRTC packet parsing and repair offer ownership

> **Executor instructions**: Follow each step and its verification gate. Stop and report on a STOP condition instead of improvising. Update the row in `plans/README.md` unless the dispatching reviewer maintains the index. If the index is absent, skip its update and note that fact.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microstack/ILibWebRTC.c microstack/ILibWrapperWebRTC.c makefile test/native/test_webrtc_parse.c test/native/test_parsers.c plans/003-webrtc-sctp-stun-turn-bounds.md plans/README.md`
> Compare changed source against Current state before proceeding. Harness additions from 001 are expected; changed parser or ownership logic requires re-evaluation.

## Status

- **Priority**: P1
- **Effort**: L
- **Risk**: MED
- **Depends on**: `plans/001-native-test-harness-asan.md`
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Peer-controlled SCTP, STUN, and TURN fields are used as indexes, lengths, and loop increments without sufficient local bounds checks. Malformed input can produce out-of-bounds access, non-progressing loops, or process termination. Offer replacement also frees an allocation twice and retains pointers into a freed parsing buffer. Validate each enclosing extent before use, preserve valid protocol behavior, and make allocation ownership explicit.

## Current state

`microstack/ILibWebRTC.c` owns native STUN/SCTP/TURN parsing. `microstack/ILibWrapperWebRTC.c` adapts it into connection/data-channel APIs. Match tabs, Allman braces, `ILib*` helpers, and `ILIBCRITICALEXIT(254)` for allocation failure; examples are the allocation/copy blocks at `ILibWebRTC.c:7032-7042` and `ILibWrapperWebRTC.c:768-771`.

### STUN slots

`microstack/ILibWebRTC.c:63,829-830` defines the actual array bound:
```c
#define ILibSTUN_MaxSlots 10
struct ILibStun_IceState* IceStates[ILibSTUN_MaxSlots];
struct ILibStun_dTlsSession* dTlsSessions[ILibSTUN_MaxSlots];
```
At `microstack/ILibWebRTC.c:2252-2257` the success-response path uses:
```c
if (IS_SUCCESS_RESP(messageType) && (unsigned char)buffer[8] <= ILibSTUN_MaxSlots)
```
and dereferences `obj->IceStates[(int)buffer[8]]->dtlsSession`. Slot 10 is out of range; a valid-index empty slot is also unsafe. The guarded precedent at `microstack/ILibWebRTC.c:1098,1111` is `SlotNumber >= 0 && SlotNumber < ILibSTUN_MaxSlots && obj->IceStates[SlotNumber] != NULL`.

### DATA_CHANNEL_OPEN writes

`ILibStun_SctpProcessStreamData` begins at `microstack/ILibWebRTC.c:3497`, accesses `data[0]` at line 3511, and does this at lines 3531-3537:
```c
char *channelName = data + 12;
int channelNameLength = (int)ntohs(((unsigned short*)data)[4]);
channelName[channelNameLength] = 0;
```
The packet does not promise a writable terminator after its label. `microstack/ILibWrapperWebRTC.c:768-771` already allocates an owned label but also writes into its input:
```c
if((dataChannel->channelName = (char*)malloc(ChannelNameLength+1))==NULL){ILIBCRITICALEXIT(254);}
ChannelName[ChannelNameLength] = 0;
dataChannel->channelName[ChannelNameLength] = 0;
memcpy_s(dataChannel->channelName, ChannelNameLength + 1, ChannelName, ChannelNameLength);
```

### SCTP chunk and parameter lengths

`ILibStun_ProcessSctpPacket` starts at `microstack/ILibWebRTC.c:4330`. It validates CRC32c at lines 4349-4352 before entering the chunk loop. At lines 4383-4388 it checks only the common chunk extent:
```c
unsigned short chunksize = ntohs(chunkHdr->chunkLength);
if (chunksize < 4 || ptr + chunksize > bufferLength) break;
```
This existing whole-chunk check is useful; the missing checks are subtype headers and nested fields, not absence of all bounds checking.

- INIT/INIT-ACK already require `chunksize < 20` rejection at `microstack/ILibWebRTC.c:4661,4718`. Optional loops at `:4677-4680,4712,4745-4748,4764` use `while (chunksize - varLen > 20)`, read a four-byte parameter header, then advance by `FOURBYTEBOUNDARY(tLen)` without validating `tLen`. Zero does not advance. The cookie copy at `:4693-4703` uses `cookieLen = tLen - 4` and `memcpy_s(rpacket + *rptr, 4096 - *rptr, cookie, cookieLen)`.
- RECONFIG at `microstack/ILibWebRTC.c:4406-4418` reads `hdrLen` without checking it and calculates `(ntohs(req->parameterLength) - 16) / 2`. Incoming reset uses `(ntohs(req->parameterLength) - 8) / 2` at `:4547-4550`. Response reads sequence/result at `:4606-4609`. Advancement is `bytesProcessed += FOURBYTEBOUNDARY(hdrLen)` at `:4633`. Structures at `:400-437` show four-byte parameter headers, 16-byte outgoing, 8-byte incoming, and 12-byte response minima. `ILibSCTP_ReconfigChunk` contains `char* reconfigurationParameter` at `:393-399`; do not use pointer-member layout as a wire offset.
- SACK at `microstack/ILibWebRTC.c:4799-4804` reads TSN, gap count, and duplicate count before checking a 16-byte minimum. Gap entries are read at `:4822-4823` using `buffer + ptr + 16 + (y * 4)`.
- ABORT at `microstack/ILibWebRTC.c:5187-5196` reads `cause->CauseLength`, aligns it, and advances without minimum/remaining checks; it logs `cause->CauseInformation` with `%s` at line 5194.
- COOKIE-ECHO at `microstack/ILibWebRTC.c:5209` reads `ILibUnaligned_Read64(buffer + ptr + 4)` without a 12-byte minimum.
- FORWARD-TSN at `microstack/ILibWebRTC.c:5228-5232` reads `fdata->NewTSN` and calculates `(htons(fdata->length) - 8) / 4` without an 8-byte minimum or entry-tail check.
- DATA dispatch at `microstack/ILibWebRTC.c:5278,5346` passes `data->UserData, chunksize - 16`; it must validate 16 bytes before any DATA fields are accessed.

### Channel enumeration

`microstack/ILibWebRTC.c:5592-5614` contains:
```c
((unsigned short*)user)[++((unsigned short*)user)[0]] = (unsigned short)index;
unsigned short ids[1024];
```
Element zero holds a count, leaving only 1023 IDs. The maximum stream count is 1024 (`microstack/ILibWebRTC.c:62`). Enumeration must also remain safe if malformed state contains more entries.

### TURN builders and dispatch

- Allocate-error retry at `microstack/ILibWebRTC.c:7020-7059` uses `char inputKey[128]`, `char packet[256]`, copies server nonce/realm into owned buffers, and appends NONCE/REALM/USERNAME without destination capacity.
- Refresh at `microstack/ILibWebRTC.c:7355-7370`, permission at `:7399-7421`, and channel binding at `:7480-7500` use fixed 256-byte packets for variable credentials and address lists.
- Send indication at `microstack/ILibWebRTC.c:7454-7463` allocates `malloc(50 + length)` then appends address, padded DATA, and fingerprint. IPv6 and alignment must be included in the actual size.
- Integrity-key helper at `microstack/ILibWebRTC.c:6775-6779` formats `username:realm:password` into `char key[128]` before hashing. Fixing packet capacity alone does not make long realms safe.
- Attribute helper at `microstack/ILibWebRTC.c:7222-7227` claims `dataLen` as destination capacity and returns the aligned length; it cannot prove the enclosing packet has room.
- `microstack/ILibWebRTC.c:7100-7108` stores `20 + ntohs(...)` in an unsigned short. `ILibTURN_TCP_OnData` at `:7119-7142` compares against `endPointer`, not remaining bytes after `*p_beginPointer`, and dispatches when `endPointer >= stunLength`, including a zero return.
- Channel dispatch at `microstack/ILibWebRTC.c:7124-7128` derives `ChannelNumber` and passes it onward unchecked. `ILibTURN_ProcessChannelData` at `:6685-6687` invokes the callback. The internal TURN path reaches `microstack/ILibWebRTC.c:5974-5977`, where `remoteInterface->sin6_port` indexes `obj->dTlsSessions[existingSession]` without a range or NULL check.

### Offer ownership

`ILibWrapper_SdpToBlock` at `microstack/ILibWrapperWebRTC.c:172` parses an allocated `lines` copy. At `:211-212`:
```c
*username = f->data + 12;
*password = f->data + 10;
```
It copies those bytes into `retVal`, then frees `lines` at `:309-310`; the output pointers still refer to freed storage. The statement `password = NULL` at `:312` only changes the local pointer-to-pointer, not the caller.

`ILibWrapper_WebRTC_Connection_SetOffer` at `microstack/ILibWrapperWebRTC.c:1083-1089` has both:
```c
if(obj->remoteOfferBlock!=NULL) {ILibMemory_Free(obj->remoteOfferBlock);}
if (obj->remoteOfferBlock != NULL) { ILibMemory_Free(obj->remoteOfferBlock); ((int*)ILibMemory_Extra(remoteOfferBlock))[0] = 1; }
```
It also frees `offerBlock` at line 1084 before later using its non-NULL value to select local credentials (`:1095`). Replacement must not retain freed pointers on conversion failure.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| Harness prerequisite | `make -n test` | Existing native test recipe; absent target means STOP |
| Sanitizer gate | `make test` | Exit 0; crafted inputs terminate; no sanitizer findings |
| Hang-sensitive replay | `timeout 30s test/native/native-tests` | Exit 0, not timeout 124 |
| Release compilation | `make linux ARCHID=6` | Exit 0 on configured Linux host |
| Scope review | `git diff --check && git status --short` | No whitespace errors or out-of-scope edits |

Prerequisite 001 supplies `TEST_SOURCES`, `-DILIB_NATIVE_TESTS`, ASan/UBSan, `t.h` with `TEST`, `CHECK`, `CHECK_INT`, `CHECK_BYTES`, and one main in `test/native/test_parsers.c`. Native microstack code links without Duktape using section garbage collection. Never add Duktape-dependent script sources to the native suite.

## Scope

**In scope**:
- `microstack/ILibWebRTC.c`
- `microstack/ILibWrapperWebRTC.c`
- `test/native/test_webrtc_parse.c` (create)
- `test/native/test_parsers.c` (register suite)
- `makefile` (`TEST_SOURCES` registration only; retain test define)
- This plan's maintenance/completion notes and the index status row, if present.

**Out of scope**: protocol redesign, changing ICE slot limits, crypto algorithms, browser JavaScript, Duktape code, transport retries, vendored libraries, and adding a live DTLS service to CI.

## Git workflow

- Branch: `advisor/003-webrtc-sctp-stun-turn-bounds`.
- Commit logical groups using `<area>: <summary> (#NNN)`, for example `webrtc: bound SCTP parameter parsing (#003)`.
- Preserve unrelated changes. Do not push or create a PR without instructions.

## Steps

### Step 1: Add native parsing test seams

Create `test_webrtc_parse.c`, add it to `TEST_SOURCES`, and call `test_webrtc_parse()` from the existing main. Add test-only wrappers under `#ifdef ILIB_NATIVE_TESTS` inside the two production translation units, not new public exports or headers.

For SCTP, factor narrowly scoped, side-effect-free extent validation used by the real parser before it locks/mutates session state. Test wrappers must invoke that same validator, not reproduce its checks. Validate the whole chunk list before state changes, so a malformed later chunk cannot leave a half-processed request. A packet fixture can then exercise lengths without a live DTLS session. For tests calling the actual SCTP entry, construct a native session fixture and recompute CRC32c; invalid CRC must not accidentally short-circuit all malformed-length tests. Give wrappers an observable accepted/rejected result. Use exact-size input allocations with canaries for no-write checks.

For STUN, construct a zeroed module/IPv4 address fixture with the required header and magic; use the real `ILibStun_ProcessStunPacket` path. Do not fabricate an SSL connection. Implement a valid native context only where the parser needs one; cleanup must release all chains/arrays.

**Verify**: `make test` → all existing tests pass and new wrappers link without Duktape. `make -n test` → `test_webrtc_parse.c` appears once.

### Step 2: Guard STUN slot and session lookup

In the success-response branch, read the slot once as `unsigned char`. Before any slot access require `slot < ILibSTUN_MaxSlots && obj->IceStates[slot] != NULL`. For a nonnegative `dtlsSession`, require it to be less than `ILibSTUN_MaxSlots` and its `dTlsSessions` entry non-NULL before inspecting state. Treat invalid/stale success responses as consumed/rejected STUN, not as a candidate DTLS record. Match existing guarded slot patterns.

Add tests for slot 10, slot 255, and an in-range NULL ICE slot. Add a stale nonnegative DTLS index fixture and a valid slot fixture reaching normal handling without a network send.

**Verify**: `make test` → invalid slots reject without array access; no ASan/UBSan report.

### Step 3: Validate OPEN fields without writing into borrowed input

Before `data[0]` require `datalen >= 1`. For DATA_CHANNEL_OPEN require `datalen >= 12`; load label length from bytes 8-9 and protocol length from bytes 10-11 using unaligned-safe reads. Require `labelLen <= datalen - 12` and `protocolLen <= datalen - 12 - labelLen`. Do not use an unchecked additive expression.

Delete the input terminator writes in both native OPEN handling and wrapper callback. Use bounded logging (`%.*s` with the validated label length), not `%s` on packet data. Pass pointer plus length to the wrapper; it copies into its existing owned `ChannelNameLength + 1` allocation and terminates only that allocation. Reject negative callback length before casting to size_t. Keep callback and ACK semantics for valid messages.

Test a label longer than remaining bytes, missing fixed header, excessive protocol length, exact-boundary label without a trailing NUL, and a valid zero-length label. Verify input bytes remain unchanged.

**Verify**: `make test` → malformed OPEN rejects, exact-boundary input stays untouched, and copied labels terminate in owned storage.

### Step 4: Validate common chunks and INIT parameters

Before looking up `dTlsSessions[session]`, require `0 <= session && session < ILibSTUN_MaxSlots`. Before common-header reads require 12 bytes. Use `size_t` remaining arithmetic: require `remaining >= 4`, `chunksize >= 4`, and `chunksize <= remaining` before inspecting a chunk. Validate aligned advancement against remaining packet bytes without integer wrap; allow only protocol-valid final padding, never dereference padding.

For INIT and INIT-ACK keep the 20-byte minimum. Set `remaining = chunksize - 20`. Each parameter requires `remaining >= 4`, `paramLen >= 4`, and `paramLen <= remaining`. Validate alignment/padding before advancing; every accepted iteration advances at least four bytes. Supported-extension bytes are exactly `paramLen - 4`. Before echoing a cookie into `rpacket`, require the complete outgoing header plus aligned cookie extent to fit `4096 - *rptr`; reject instead of passing an oversized destination claim to `memcpy_s`.

Test common chunk lengths 0-3, declared chunk beyond packet, INIT/INIT-ACK missing fixed bytes, paramLen 0/1/3, paramLen beyond remaining, and valid padded parameters. Zero-length parameters must return promptly.

**Verify**: `make test && timeout 30s test/native/native-tests` → exit 0, no timeouts, malformed chunks reject before state mutation.

### Step 5: Validate every RECONFIG parameter and output extent

Use wire offset `chunk + 4` for parameters, not `&recon->reconfigurationParameter` or `sizeof(ILibSCTP_ReconfigChunk)` (a host pointer is not a wire field). Loop over `chunksize - 4` remaining bytes. Require a four-byte header and `4 <= hdrLen <= remaining`, then validate padded advancement as in Step 4.

Outgoing reset requires `hdrLen >= 16` and `(hdrLen - 16) % 2 == 0`; incoming reset requires `hdrLen >= 8` and `(hdrLen - 8) % 2 == 0`; response requires `hdrLen >= 12` before reading its sequence/result. Bound every stream list by that validated count. Check outgoing RECONFIG response size against `4096 - *rptr` before writing headers or entries. Preserve unlocking and callback behavior on rejection; do not return while holding the spinlock.

Test outgoing lengths 4/15, incoming 4/7, response 4/11, odd stream tails, zero paramLen, parameter beyond chunk, and minimum valid forms.

**Verify**: `make test` → all malformed RECONFIG inputs reject without underflow, hangs, or writing response bytes beyond capacity.

### Step 6: Validate SACK, DATA, COOKIE-ECHO, ABORT, and FORWARD-TSN

Apply these guards in the production prevalidation path before subtype fields are read:

- SACK: `chunksize >= 16`; `gapCount <= (chunksize - 16) / 4`; subtract the validated gap bytes, then require `duplicateCount <= remaining / 4`. Validate gap start/end order before using ranges in retransmission logic.
- DATA: `chunksize >= 16` before TSN/stream/protocol accesses or `chunksize - 16` dispatches.
- COOKIE-ECHO: `chunksize >= 12` before its eight-byte timestamp read.
- ABORT: each cause requires four remaining bytes, `causeLen >= 4`, `causeLen <= remaining`, and safe padded advancement. Log cause information with its validated length instead of `%s`. Never loop on length zero.
- FORWARD-TSN: `chunksize >= 8`, `(chunksize - 8) % 4 == 0`, and use `ntohs` for the wire length. Bound each four-byte stream entry.

Add truncated SACK header/count arrays, undersized DATA and COOKIE-ECHO, zero/oversized ABORT cause, and incomplete FORWARD-TSN entry fixtures plus minimum valid forms.

**Verify**: `make test && timeout 30s test/native/native-tests` → exit 0; no malformed subtype reads before length validation.

### Step 7: Make close-all enumeration capacity explicit

Replace the count-in-array callback state with a small local struct containing count, capacity, and ID storage. First count entries in the moved array with `ILibSparseArray_Enumerate` and a count-only callback; this macro is declared at `microstack/ILibParsers.h:1229` as `ILibSparseArray_ClearEx2(sarray, onEnumerate, user, 0)`. Allocate exactly that many IDs using checked size_t multiplication, then collect them through the existing destroy/enumerate callback and call `ILibWebRTC_CloseDataChannelEx` with the captured count. This handles the valid 1024th ID and the requested corrupt-state fixture with 1025 entries without dropping channels or overflowing a count prefix. Before converting to the close API's int count, reject impossible counts exceeding INT_MAX. Keep moved-array cleanup and ID-buffer lifetime through the synchronous close call. Use `ILIBCRITICALEXIT` for OOM; skip allocation for zero entries.

Test the enumeration callback with 0, 1, 1023, 1024, and 1025 entries. Assert every ID is collected once in allocated capacity. Exercise collection directly in the wrapper, not a live channel close handshake.

**Verify**: `make test` → 1024 and 1025 entries produce exact counts without ASan overflow or silently truncated IDs.

### Step 8: Size TURN packets and integrity input from validated fields

For allocate retry, refresh, create permission, send indication, and channel binding, compute complete packet capacity before any attribute writes. Use size_t with subtraction-based checks. A packet is 20 header bytes plus each `4 + padded(attributeLength)` extent; add 24 bytes for MESSAGE-INTEGRITY when present and 8 for FINGERPRINT. Add 8 for REQUESTED-TRANSPORT/channel-number attributes where present, and each peer address attribute is 4 plus its 8-byte IPv4 or 20-byte IPv6 payload. Reject negative lengths/counts, individual attribute lengths above UINT16_MAX, and a total STUN body above UINT16_MAX before narrowing.

Allocate the exact validated size instead of fixed 256-byte buffers or `50 + length`; account for every permission entry and up to three DATA pad bytes. Preserve USER-send lifetime by freeing only after that synchronous copy/send API returns, or transfer ownership with the existing CHAIN convention. On rejection, use the existing failure callback/disconnect/status path; do not register a transaction and then abandon it silently.

Replace `inputKey[128]` and the shared helper's `key[128]` formatting with incremental MD5 updates over username, colon, realm, colon, password. Reuse the existing crypto API and preserve the exact Digest byte sequence. Avoid allocating another concatenated secret string. Zero/cleanup temporary digest state according to surrounding conventions.

Keep the existing low-level attribute helper only if every changed builder has already proved destination capacity. Add a narrowly scoped checked sizing helper to avoid repeating arithmetic, not a new packet framework. Tests should exercise actual builder bytes through test-only capture wrappers before the send call, with long nonce/realm, multiple permissions, IPv4/IPv6, and payload lengths covering all four alignment residues. Assert header body length equals bytes emitted and oversize inputs reject.

**Verify**: `make test` → exact-size builder buffers remain within ASan bounds and size/header assertions pass. `make linux ARCHID=6` → release paths compile.

### Step 9: Bound TURN stream framing and channel dispatch

Validate `0 <= *p_beginPointer <= endPointer`; calculate remaining bytes once as `endPointer - *p_beginPointer`. For ChannelData require remaining >= 4 before header reads, and aligned body size <= remaining - 4 before dispatch. Preserve incomplete frames without consuming them. For STUN require a complete 20-byte header; calculate total length in size_t/int, not unsigned short, and require total <= remaining. A zero/invalid computed length must never reach `ILibTURN_ProcessStunFormattedPacket` or cause a no-progress dispatch loop. Disconnect/drop a structurally invalid record using the existing transport path; only incomplete records wait for more data.

Channel numbers are wire values 0x4000-0x7fff. In this WebRTC mapping the decoded value is a DTLS slot: require decoded < ILibSTUN_MaxSlots before dispatch into that mapping. Independently guard `existingSession` and NULL `dTlsSessions[existingSession]` at the actual array-index boundary at line 5977. Do not restrict unrelated generic TURN users to ten channels if their callbacks use a different mapping.

Test nonzero begin offset, 0/3/7/19 bytes remaining, invalid magic, maximum body length without 16-bit wrap, incomplete records, valid ChannelData, slot 10, and NULL session. Assert invalid input never invokes the downstream callback and complete valid input advances by its padded frame size.

**Verify**: `make test && timeout 30s test/native/native-tests` → no zero-length dispatch, overread, or hang.

### Step 10: Repair offer ownership and retain valid state on failure

In `ILibWrapper_SdpToBlock`, after copying username/password into the returned smart block, set output pointers to those corresponding byte ranges in `retVal` before freeing `lines`. These are borrowed block-backed spans, not new allocations to free separately. Keep their length contract; do not insert NUL bytes into the packed wire format. On parse failure set output pointers to NULL. Remove the ineffective local `password = NULL` assignment.

In `ILibWrapper_WebRTC_Connection_SetOffer`, parse the new remote block and its credentials into local temporary pointers first. If conversion fails, leave the old connection fields valid. Capture whether an old remote block existed, preserve the extra-memory replacement marker, free the old remote block exactly once, and install the new block and its matching credential pointers together. Delay freeing old `offerBlock` until the local credential spans needed by `ILibStun_SetIceOffer2` are no longer used. Do not keep non-NULL freed fields after failure. Review every caller of `ILibWrapper_SdpToBlock` in this file before editing; the planned revision has the SetOffer caller.

Add a wrapper test for conversion followed by churn of the freed scratch allocation and credential-byte checks against the returned block. Add a native replacement/cleanup fixture covering initial offer, valid replacement, failed replacement, and destruction; it must free each owned block once. The live ICE/DTLS negotiation outcome remains build-only here, not falsely marked integration-tested.

**Verify**: `make test && make linux ARCHID=6 && git diff --check` → no UAF/double free in native ownership fixtures, release compilation succeeds, no whitespace errors. Update the index if present and record any unverified integration paths.

## Test plan

- Add `test/native/test_webrtc_parse.c`; follow 001's `t.h` conventions and single-main registration.
- Mandatory ASan cases: STUN slot 10 and NULL slot; OPEN label longer than remaining; INIT zero/oversized parameter; truncated SACK; undersized RECONFIG; close enumeration with 1025 IDs.
- Also cover the explicit subtype, TURN sizing/framing, read-only-input, and ownership cases in Steps 2-10. Include valid boundary fixtures so a parser that rejects everything fails tests.
- Parser wrappers must call production validation; SCTP CRC and session setup must not hide the branch under test.
- Test byte parsing, builder sizing, and allocation lifetime without live DTLS. End-to-end SACK retransmission, DATA delivery through negotiated DTLS, COOKIE handshake timing, RECONFIG close acknowledgements, TURN allocation/authentication with a real server, and SetOffer's live ICE negotiation are build-only in this plan. Report them as unverified; do not claim the validator fixtures cover their state-machine behavior.
- Run `make test`, `timeout 30s test/native/native-tests`, and `make linux ARCHID=6`. Unavailable Windows/live integration is skipped and noted, never a reason to disable native tests.

## Done criteria

- [ ] All mandatory crafted buffers execute under ASan/UBSan and terminate; valid boundary packets still pass validation.
- [ ] Every slot lookup, subtype header, parameter advance, and copy described above has an enclosing extent guard.
- [ ] OPEN processing does not write a terminator into borrowed input.
- [ ] Close enumeration retains all 1025 fixture IDs without overflowing storage.
- [ ] TURN builders use validated exact capacity; framing never dispatches a zero length.
- [ ] New offer credentials refer to owned returned-block bytes; each old block is freed once.
- [ ] `make test`, hang-sensitive replay, and available Linux build pass; build-only integration gaps are listed.
- [ ] `git diff --check` passes; only Scope files changed; index updated or its absence noted.

## STOP conditions

- `make test` is absent: land prerequisite 001 first.
- Source drift invalidates wire layouts, the slot mapping, or allocation ownership described here.
- Existing callback consumers require NUL-terminated borrowed OPEN input rather than the documented length; report the consumer before changing API semantics.
- A sizing/ownership repair requires changes outside Scope or a new protocol policy; do not silently reduce supported valid fields.
- Tests need Duktape or a live SSL session just to call the new extent validator; report the test seam problem rather than skipping mandatory malformed-buffer coverage.
- Verification fails twice after a reasonable fix attempt.
- Windows build unavailable on Linux, missing documentation, and no live agent/server are not STOP conditions: report as unverified/skip and note.

## Maintenance notes

- Keep all parameter validation before state mutation and locks where possible; scrutinize every rejection path for lock release and callback lifetime.
- Do not substitute host struct sizes for wire lengths, especially the pointer-bearing RECONFIG wrapper.
- Future TURN attributes must participate in capacity calculation, including padding, integrity, and fingerprint overhead.
- Credential spans borrow their smart block's lifetime; no separate free and no use after replacing that block.
- Test seams stay behind `ILIB_NATIVE_TESTS`. No JavaScript changes are planned. Any later `modules/*.js` changes run in Duktape and require flat-basename re-embedding into `microscript/ILibDuktape_Polyfills.c`.
