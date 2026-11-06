# Plan 014: Authenticate local IPC peers and bound JSON frames

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before continuing. Stop and report if a STOP condition occurs. Update your row in `plans/README.md` unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- modules/child-container.js modules/win-dispatcher.js modules/proxy-helper.js modules/ipc-frames.js test/ipc-frames.test.js microscript/ILibDuktape_Polyfills.c readme.md plans/README.md`
> Compare changed source with Current state. Stop for implementation mismatch, not index-only changes.

## Status

- **Priority**: P2
- **Effort**: M
- **Risk**: MED
- **Depends on**: none
- **Category**: security
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Privileged agents currently trust the first connection to a predictable, world-writable pipe. Malformed frame lengths or JSON can also crash or stall these channels. Authenticate each connection before sending executable module content or accepting commands, bound framing, and stop logging proxy credentials.

## Current state

JavaScript runs in Duktape, uses plain ES5 and flat embedded module names (`require('ipc-frames')`, never subdirectories). Match the function/var style in child-container.js. Node is suitable for syntax checks and the new pure-ES5 parser only; it does not emulate the agent's native modules.

- `modules/child-container.js:79-85`:
  ```js
  ipcInteger = require('tls').generateRandomInteger('1000', '9999');
  ```
  ```js
  ret._ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipcInteger;
  ```
  ```js
  ret._ipc.listen({ path: ret._ipcPath, writableAll: true });
  ```
- `modules/child-container.js:97-112` passes the pipe identifier through a `-b64exec` bootstrap, uses `once('connection', ...)`, immediately closes the listener and sends `addModule`/`launch` commands.
- `modules/child-container.js:115-117`:
  ```js
  var cLen;
  if (c.length < 4 || (cLen = c.readUInt32LE(0)) > c.length) { this.unshift(c); return; }
  var cmd = JSON.parse(c.slice(4, cLen).toString());
  ```
  The child repeats this pattern at lines 244-278. Header length includes the four-byte header (lines 232-237).
- `modules/win-dispatcher.js:158-177` uses the same four-digit name and `writableAll: true` on both the primary pipe and its `C` control pipe. `ipc_connection` at lines 98-121 immediately sends modules/launch and emits `connection`. `ipc2_connection` at lines 85-92 immediately sets `_control` and `invoke`.
- `modules/win-dispatcher.js:294-300` reads `c.readUInt32LE(0)` before verifying four bytes exist. Lines 320-326 repeat this. Lines 335-345 switch the primary channel to raw stream piping after `launch`; do not treat that stream as JSON forever.
- `microscript/ILibDuktape_net.c:1511-1514`:
  ```c
  IPC_EA.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
  IPC_EA.Trustee.TrusteeForm = TRUSTEE_IS_NAME;
  IPC_EA.Trustee.TrusteeType = TRUSTEE_IS_GROUP;
  IPC_EA.Trustee.ptstrName = "EVERYONE";
  ```
  Without writableAll, line 1527 documents LocalSystem/owner read-write and everybody else read-only. Native ACL code is evidence, not a modification target.
- `microscript/ILibDuktape_EncryptionStream.c:239` exports `GenerateRandom`; use `require('EncryptionStream').GenerateRandom(16).toString('hex')` for a 128-bit token.
- `modules/proxy-helper.js:195` formats authenticated proxy URLs; line 206 logs `console.info1(' => FOUND: ' + child.stdout.str.trim());`. Line 406 logs username/password directly; line 408 returns that URL. Redact logs only, not returned connection credentials.

Affected callers, opened during recon:

| File and line | Real excerpt | Feature |
|---|---|---|
| `modules/message-box.js:88` | `ret._ipc = require('child-container').create(ret.options);` | User message boxes |
| `modules/power-monitor.js:216,275` | `p.child = require('child-container').create(options);` | User-session power operations |
| `modules/toaster.js:318` | `require('child-container').message({ status: 'ok', pid: process.pid});` | Toast completion |
| `modules/win-dialog.js:648-650` | `ret.options = { launch: { module: 'win-dialog', method: '_child', args: [] }, uid: options.uid };` | User-session dialogs |
| `modules/win-userconsent.js:673-675` | `ret.options = { launch: { module: 'win-userconsent', method: '_child', args: [] }, uid: options.uid };` | Consent dialogs |
| `modules/win-systray.js:39` | `retVal._dispatcher = require('win-dispatcher').dispatch({ user: trayOptions.user, modules: [], launch: { module: 'win-systray', method: 'createTrayIcon', args: [trayOptions], split: true } });` | Interactive system tray |

## Commands you will need

| Purpose | Command | Expected on success |
|---|---|---|
| Callers | `rg -n "require\(['\"](child-container|win-dispatcher)['\"]\)" modules` | Features above and internal bootstraps accounted for |
| Parser tests | `node --test test/ipc-frames.test.js` | All pass |
| Syntax | `node -c modules/ipc-frames.js && node -c modules/child-container.js && node -c modules/win-dispatcher.js && node -c modules/proxy-helper.js` | Exit 0 |
| Embedded build | `make clean && make linux ARCHID=6` | Exit 0 |
| Scope | `git diff --name-only` | Only scoped changes |

## Scope

**In scope**: new `modules/ipc-frames.js`, new `test/ipc-frames.test.js`, `modules/child-container.js`, `modules/win-dispatcher.js`, `modules/proxy-helper.js`, generated `microscript/ILibDuktape_Polyfills.c`, `readme.md`, and `plans/README.md` status row.

**Out of scope**: native pipe ACL implementation, caller feature redesign, general proxy discovery changes, remote transport authentication, new dependencies, changing public create/dispatch/message/ready/connection APIs. Existing callers remain unchanged by design; migrate the internal connect bootstrap arguments on both ends together.

## Git workflow

- Branch: `advisor/014-ipc-authentication-and-frames`.
- Logical commits use `<area>: <summary> (#NNN)`, for example `ipc: authenticate local child channels (#014)`; use a real issue number if assigned.
- Do not push/open a PR unless asked. Preserve unrelated edits.

## Steps

### Step 1: Add a bounded, incremental ES5 frame decoder

Create a flat module exporting `create(onFrame, onError)` returning `push(buffer)` and `detach()` for the JSON-to-raw transition. Preserve the wire format: unsigned 32-bit little-endian total frame length, including its four-byte header; payload is UTF-8 JSON. Accept lengths 4 through 1,048,576; length 4 still fails JSON decoding because its payload is empty. Reject lengths 0–3 and above the limit immediately after receiving a complete header, before allocating a declared-size buffer.

Buffer incomplete headers and bodies incrementally, consume coalesced frames in a loop, and catch JSON parsing failures. Bound retained incomplete data to one maximum frame plus header state, not the arbitrary size of an incoming chunk. Do not repeatedly concatenate the whole accumulated payload on every byte. After an error, release retained data, invoke onError once and ignore further pushes. The socket adapter destroys only the offending socket.

Support synchronous `detach()` from onFrame: stop interpreting frames immediately and return/deliver the unconsumed bytes exactly once as raw stream data. Specify that ownership in the API comment and test it. Keep this module free of Duktape-only imports, native Promise, class/let/const and runtime dependencies. Tests use Node's test runner; the module itself remains ES5.

**Verify**: `node -c modules/ipc-frames.js && node --test test/ipc-frames.test.js` passes tests for bytewise headers/bodies, coalesced frames, maximum boundary, invalid lengths, malformed JSON, error once and detach preserving trailing bytes.

### Step 2: Authenticate child-container before publishing a connection

Generate a fresh 16-byte token per creation; encode it as hex and include it in the pipe name. Pass the identifier/token through the private -b64exec bootstrap using serialized string literals. Remove deterministic debug names as authentication bypasses: debug mode may print a bootstrap for explicit local debugging, but must still generate and require a fresh token. Never log tokens during normal operation. Fail closed if the native RNG is unavailable; never substitute Math.random or the four-digit generator.

Use an ordinary connection listener until a candidate authenticates. The child sends a first framed object `{ command: 'auth', token: token, channel: 'child' }`. The parent validates command, token type/value and channel before assigning `_client`, closing the listener, sending module code, launching or emitting ready. Invalid/missing authentication closes that candidate only, leaving the intended child able to connect. Keep parsing state per socket. Both sides then use ipc-frames for all framed commands; no direct JSON.parse/unshift loops remain. Child listeners must be installed before sending auth to avoid response races. Do not dispatch an auth frame as an application message.

Set writableAll only when `options.user != null || options.uid != null`; a supplied uid of zero is still a supplied uid. Explain in a code comment that cross-session launches require another user's pipe access, while same-owner launches use the default ACL. The token is defense against accidental or hostile first connectors, not a security boundary against administrators or users who can inspect the child's command line.

**Verify**: `node -c modules/child-container.js && node --test test/ipc-frames.test.js` passes. Tests include valid token, wrong token, missing token, authentication split across chunks, and command-before-auth rejection using the same pure helper/auth predicate exercised by the adapter (export the small predicate from ipc-frames if needed).

### Step 3: Authenticate both dispatcher pipes and preserve raw-stream handoff

Use the same cryptographic naming/bootstrap and writableAll rule in win-dispatcher. Require a first authentication frame independently on both primary and control pipes, with distinct channel labels (`primary` and `control`) so one cannot substitute for the other. Never publish `_control`, invoke, `_client`, connection events or module content before the corresponding peer authenticates. Avoid readiness races: queue no privileged commands to an unauthenticated control pipe, and expose the established connection only when required channels are authenticated. Invalid candidates do not consume the listener.

Use ipc-frames for control JSON and primary module/launch setup in both directions where framing exists. After a valid launch on the child, detach the framing listener before starting raw stream piping. Deliver trailing raw bytes from the same data event exactly once; do not JSON-parse, drop or duplicate them. Parent primary switches from auth framing to raw stream before publishing its connection to caller code. Control remains framed throughout. Preserve existing close/end/finalizer behavior and split streams.

**Verify**: `node -c modules/win-dispatcher.js && node --test test/ipc-frames.test.js` passes channel-mismatch, coalesced auth/next-frame, and launch-plus-raw-tail tests. `rg -n 'readUInt32LE|JSON.parse|unshift\(c' modules/child-container.js modules/win-dispatcher.js` must no longer find the old inline frame loops; review unrelated matches rather than removing them.

### Step 4: Redact proxy log payloads without changing returned URLs

At proxy-helper.js:206 and :406, log only scheme/host/port or a fixed credential-redacted marker. Audit all info1 sites in that file for other raw proxy URL variables. Prefer logging that a proxy was found rather than introducing a URL parser that might accidentally retain credentials. Return the original credential-bearing URL to the caller as before. Never put real credentials in tests or logs. Add a regression to test/ipc-frames.test.js using synthetic values and an injected module evaluation or narrow extracted logging function to show log output excludes both username and password while the returned URL is unchanged.

**Verify**: `node -c modules/proxy-helper.js && node --test test/ipc-frames.test.js` passes. `rg -n 'console.info1' modules/proxy-helper.js` shows no raw credential-bearing URL logged.

### Step 5: Embed modules, document limits and record live coverage

Re-embed the new helper and changed modules into ILibDuktape_Polyfills.c. Document the 1 MiB total-frame limit, authenticated first-frame requirement, and cross-session ACL reason in readme.md. No caller should need a changed public API.

On a disposable Windows agent test message boxes, consent/dialogs, toast, power-monitor and systray in same-user and selected-user sessions. Connect a wrong-token client first: it must receive no code/commands and must not prevent the legitimate child's ready event. Test malformed length/JSON closes only the attacker socket. Confirm dispatcher raw bidirectional data still works after launch. Do not claim these tests ran on Linux; report live pipe behavior as not run when no suitable agent/server exists.

**Verify**: `node --test test/ipc-frames.test.js && make clean && make linux ARCHID=6` exits 0. `rg -n 'ipc-frames' modules/child-container.js modules/win-dispatcher.js microscript/ILibDuktape_Polyfills.c` shows both adapters and an embedded registration/reference; generated representation may require checking the embedding tool's module manifest. Record Windows live results or unverified status explicitly.

## Test plan

Create `test/ipc-frames.test.js` using built-in node:test and assert; no existing parser-test pattern was established in recon. Required cases: valid token, wrong/missing token, wrong channel, command before auth, fragmented/coalesced frames, lengths 0, 1, 2, 3 and 1,048,577, exactly maximum valid total length, bad JSON, error once, multiple complete frames with a partial tail, detach at launch with raw tail, and synthetic proxy credential redaction. Authentication tests must exercise production predicates, not a test-only copy. `node --test test/ipc-frames.test.js` must pass. Live named-pipe and session behavior is not run during planning and must be reported as unverified without Windows runtime evidence.

## Done criteria

- [ ] Syntax and parser regression commands exit 0; Linux embedded build exits 0.
- [ ] Both IPC creators use GenerateRandom(16), require first-frame authentication and do not trust the first connector.
- [ ] Both dispatcher channels authenticate independently; raw handoff preserves trailing bytes.
- [ ] writableAll is restricted to explicit user/uid cross-session requests.
- [ ] No inline unsafe frame loops remain; invalid lengths/JSON close only the offending socket.
- [ ] Proxy logs exclude credentials while returned URLs are unchanged.
- [ ] Embedded copies, readme and index row are updated; no out-of-scope changes.
- [ ] Live tests are documented as passed or explicitly not run, never inferred from Node tests.

## STOP conditions

Stop for incompatible source drift, repeated verification failure, or a required out-of-scope edit. Stop if ordinary legitimate module messages exceed the chosen 1 MiB limit: report measured sizes and request a reviewed limit rather than silently dropping messages. Stop if the Duktape stream API cannot safely detach and preserve a raw tail, or cross-session access requires a different ACL policy. Missing docs, absent live agent/server and unavailable Windows/macOS builds are not STOP conditions: report as unverified and finish reachable work. Missing RNG in an intentionally supported NOTLS build requires a policy decision; never weaken authentication as a fallback.

## Maintenance notes

Keep all runtime modules flat and ES5. `.github/PULL_REQUEST_TEMPLATE.md:25-26` requires re-embedding modules into ILibDuktape_Polyfills.c; disk-only changes do not update the running agent. Review protocol changes as a coupled parent/child cutover, not backwards-compatible unauthenticated fallback. Command-line token visibility limits this mitigation; do not advertise it as isolation from administrators. Native ACL redesign and stronger identity-based authentication are deferred, not silently added.
