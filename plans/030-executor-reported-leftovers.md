# Plan 030: Resolve executor-reported correctness leftovers

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report — do not improvise. When done, update the status row for this plan in `plans/README.md`, unless a reviewer dispatched you and maintains the index. If the index is absent, report that fact without creating it.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- microstack/ILibWebRTC.c microstack/ILibSimpleDataStore.c meshcore/KVM/MacOS/mac_tile.c meshcore/KVM/kvm_crc.h modules/toaster.js modules/message-box.js makefile test/native/test_parsers.c test/native/test_datastore.c test/native/t.h test/native/test_leftovers.c test/toaster-leftovers.test.js microscript/ILibDuktape_Polyfills.c modules/embedded.info plans/030-executor-reported-leftovers.md plans/README.md`
> Compare changed files against the excerpts below before editing. Plan 001's harness additions and the explicitly quoted plan 008/014 reference versions are expected. Any other source mismatch is a STOP condition, not permission to overwrite previous work.

## Status

- **Priority**: P3
- **Effort**: M
- **Risk**: LOW
- **Depends on**: `plans/001-native-test-harness-asan.md` for the native sanitizer harness
- **Category**: bug
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

TURN address serialization changes caller-owned IPv6 addresses, and failed datastore compaction can leave the live index pointing into a discarded temporary file. Two Linux toaster helpers still interpolate values into shell commands. This plan fixes those leftovers, removes an obsolete IPC comment, and aligns macOS tile hashing with the bounded helper already used by plan 008. The reported macOS `be-3` over-read is commented out at this baseline, so the macOS change is consistency work, not a reproduced active over-read fix.

## Current state

The repository is `/home/anderson/Desenvolvimento/oss/meshagent`. Main checkout was read at `0e6b4f7`. Reference worktrees are read-only evidence, not destinations for edits:

- Plan 001 harness: `/home/anderson/Desenvolvimento/oss/.wt/ma-001`.
- Plan 008 CRC fix: `/home/anderson/Desenvolvimento/oss/.wt/ma-008`, branch `advisor/008-kvm-input-and-capture-safety`.
- Plan 014 IPC implementation: `/home/anderson/Desenvolvimento/oss/.wt/ma-014`, branch `advisor/014-ipc-authentication-and-frames`.

### TURN serializer mutates its input

`microstack/ILibWebRTC.c:7281-7289` defines `ILibTURN_CreateXORMappedAddress(struct sockaddr_in6 *endpoint, char* buffer, char* transactionID)`. IPv4 returns eight bytes; IPv6 returns twenty. Its IPv6 branch at `:7299-7315` contains:

```c
unsigned char addr[16];
unsigned char material[16];
((unsigned int*)material)[0] = 0x2112A442;
memcpy_s(material + 4, sizeof(material) - 4, transactionID, 12);

if (htonl(16) == /* DISABLES CODE */ (16))
{
    for (i = 0; i < 16; ++i) { endpoint->sin6_addr.s6_addr[i] = endpoint->sin6_addr.s6_addr[i] ^ material[i]; }
}
else
{
    for (i = 0; i < 16; ++i) { addr[i] = endpoint->sin6_addr.s6_addr[15 - i] ^ material[i]; }
    for (i = 0; i < 16; ++i) { endpoint->sin6_addr.s6_addr[15 - i] = addr[i]; }
}

memcpy_s(buffer + 4, 16, endpoint->sin6_addr.s6_addr, 16);
retVal = 20;
```

Preserve the existing output bytes and endian behavior; this task is input ownership, not a TURN wire-format redesign.

### Compaction publishes offsets before the whole operation succeeds

`microstack/ILibSimpleDataStore.c:997-1009` writes each record into the temporary file:

```c
offset = ILibSimpleDataStore_WriteRecord(compacted, Key2, Key2Len, NULL, entry->valueLength, entry->valueHash);
if (offset == 0) { root->error = 1; return; }
while (bytesLeft > 0)
{
    if (ILibSimpleDataStore_SeekPosition(root->dataFile, entry->valueOffset + totalBytesWritten, SEEK_SET) == 0)
    {
        valueLen = (int)fread(value, 1, bytesLeft > 4096 ? 4096 : bytesLeft, root->dataFile);
        bytesWritten = (int)fwrite(value, 1, valueLen, compacted);
        if (bytesWritten != valueLen)
        {
            // Error
            root->error = 1;
            break;
```

The sink changes the live index immediately at `:1022`:

```c
if (root->error == 0) { entry->valueOffset = offset; }
```

`ILibSimpleDataStore_Compact` at `:1095-1102` enumerates the live table:

```c
state[0] = root;
state[1] = compacted;
root->error = 0;
ILibHashtable_Enumerate(root->keyTable, ILibSimpleDataStore_Compact_EnumerateSink, state);

// Check if the enumeration went as planned
if (root->error == 0)
```

At `:1118`, POSIX replacement is `if (rename(tmp, root->filePath) != 0) { retVal = 1; }`. At `:1122`, it reopens `root->filePath`. The function ends at `:1125-1126` with `free(tmp);` and `return retVal;`, without a failed-enumeration recovery branch. Earlier entries therefore retain temporary-file offsets after a later write fails; this path also leaves `retVal` at zero.

Existing recovery primitive, `microstack/ILibSimpleDataStore.c:383-386,409-412`:

```c
ILibHashtable_ClearEx(root->keyTable, ILibSimpleDataStore_TableClear_Sink, root); // Wipe the key table, we will rebulit it
fseek(root->dataFile, 0, SEEK_END); // See the start of the file
root->fileSize = ILibSimpleDataStore_GetPosition(root->dataFile);
fseek(root->dataFile, 0, SEEK_SET);
```

```c
memcpy_s(entry->valueHash, sizeof(entry->valueHash), node->hash, SHA384HASHSIZE);
entry->valueLength = node->valueLength;
entry->valueOffset = ILibSimpleDataStore_RecordHeader_ValueOffset(node);
ILibHashtable_Put(root->keyTable, NULL, node->key, node->keyLen, entry);
```

This is `ILibSimpleDataStore_RebuildKeyTable`. It accumulates `root->dirtySize` at `:407,417`; reset that counter before rebuilding. Its legacy-format branch can invoke compaction (`:486`) and its corruption branch can truncate (`:491-502`). Do not invoke it on a closed stream or a temporary file. Tests must use a valid current-format store.

### macOS CRC and the actual Linux fix

`meshcore/KVM/MacOS/mac_tile.c:148-161` hashes words without checking `desktopsize`:

```c
for (height = y; height < y + tileheight; height++) {
    bp = (int *)(((char *)desktop) + (3 * ((height * adjust_screen_size(SCREEN_WIDTH)) + x)));
    be = (int *)(((char *)desktop) + (3 * ((height * adjust_screen_size(SCREEN_WIDTH)) + x + tilewidth)));
    while ((bp + 1) <= be)
    {
        //hval *= 0x01000193;
        hval += (hval<<1) + (hval<<4) + (hval<<7) + (hval<<8) + (hval<<24);
        hval ^= *bp++;
    }

    /*if ((int)be - (int)bp >= 0) {
     hval += (hval<<1) + (hval<<4) + (hval<<7) + (hval<<8) + (hval<<24);
     hval ^= (*(int *)(((int)be) - 3));
     }*/
```

The alleged `be-3..be` read is inside a block comment. Do not report it as active or reproduced.

The plan 008 worktree's `meshcore/KVM/Linux/linux_tile.c:144-148` uses this replacement:

```c
int util_crc(int x, int y, long long bufferSize, void *desktop, long long desktopsize, int tilewidth, int tileheight)
{
    // Spans are checked against desktopsize inside the helper; 3 bytes per pixel.
    return (int)kvm_crc_tile((const unsigned char *)desktop, desktopsize, adjust_screen_size(SCREEN_WIDTH), x, y, tilewidth, tileheight);
}
```

Its `meshcore/KVM/kvm_crc.h:21-33` reads only the remaining bytes:

```c
while (length >= 4)
{
    memcpy(&word, bp, 4);
    hval = kvm_crc_mix(hval, word);
    bp += 4;
    length -= 4;
}
if (length > 0)
{
    word = 0;
    memcpy(&word, bp, length);
    hval = kvm_crc_mix(hval, word);
}
```

The same header at `:46-53` checks negative coordinates and sizes, compares row spans against `desktopsize / 3`, and then calls `kvm_crc_row`. Reuse this helper, not a second implementation. macOS translation-unit compilation remains build-unverified on Linux and Windows.

### Linux toaster still invokes a shell

`modules/toaster.js:30-46`:

```javascript
function findPath(app)
{
    var child = require('child_process').execFile('/bin/sh', ['sh']);
    child.stdout.str = '';
    child.stdout.on('data', function (chunk) { this.str += chunk.toString(); });
    if (process.platform == 'linux' || process.platform == 'freebsd')
    {
        child.stdin.write("whereis " + app + " | awk '{ print $2 }'\nexit\n");
    }
    else
    {
        child.stdin.write("whereis " + app + "\nexit\n");
    }
    child.waitExit();
    child.stdout.str = child.stdout.str.trim();
    if (process.platform == 'freebsd' && child.stdout.str == '' && require('fs').existsSync('/usr/local/bin/' + app)) { return ('/usr/local/bin/' + app); }
    return (child.stdout.str == '' ? null : child.stdout.str);
}
```

`modules/toaster.js:336-343`:

```javascript
require('linux-dbus').hasService = function hasService(name)
{
    var child = require('child_process').execFile('/bin/sh', ['sh']);
    child.stderr.str = ''; child.stderr.on('data', function (c) { this.str += c.toString(); });
    child.stdout.str = ''; child.stdout.on('data', function (c) { this.str += c.toString(); });
    child.stdin.write('cat /usr/share/dbus-1/services/*.service | grep "' + name + '" | awk -F= \'{ if( $2=="' + name + '" ) { print $2; } }\'\nexit\n');
    child.waitExit();
    return (child.stdout.str.trim() != '');
};
```

Duktape `execFile` uses an argv array containing argv[0], as `['sh']` demonstrates. Its `waitExit()` is not Node's API. Keep module code ES5; Node is only the syntax and mock-test runner.

### IPC comment is obsolete after plan 014

Plan 014 worktree `modules/message-box.js:66-67`:

```javascript
//ret.options._debugIPC = true;
//ret.options._ipcInteger = 1500;
```

Plan 014 worktree `modules/child-container.js:141-145`:

```javascript
// Fresh per-creation secrets. There is deliberately no fallback to a weaker random source.
var token = newHex(16);
var ipcId = newHex(8);
ret._ipcPath = '\\\\.\\pipe\\taskRedirection-' + ipcId;
ret._ipc._token = token;
```

Update the comment to explain that child-container generates a fresh authentication token per creation. Do not introduce an `_ipcToken` option or a fixed secret. The plan 014 token implementation must be present for this documentation to be true; if absent, stop that step and report the integration prerequisite rather than changing IPC behavior.

### Harness, conventions, and embedding

Use C gnu99, tabs, Allman braces, and the existing `ILib*` naming. In the plan 001 worktree, `test/native/t.h:9,19-23` defines `TEST(name)` and `CHECK_BYTES`, which compares buffers using `memcmp`. `test/native/test_datastore.c:27-38` demonstrates the public return contracts:

```c
// PutEx and Compact return 0 on success; GetEx returns the value length, 0 when missing
CHECK_INT(ILibSimpleDataStore_PutEx(ds, key, 4, v1, sizeof(v1)), 0);
CHECK_INT(ILibSimpleDataStore_GetEx(ds, key, 4, buf, sizeof(buf)), sizeof(v1));
CHECK_BYTES(buf, v1, sizeof(v1));
```

The fixture creates a private directory with `mkdtemp` at `:19` and removes both database and `.tmp` at `:52-54`. Follow it; never test failure injection against real agent data.

Plan 001 `test/native/test_parsers.c:98-107` owns the only `main` and calls `test_datastore()`. Register new suites there and declare them in `test/native/t.h`. Its `makefile:753-766` includes:

```make
TEST_SOURCES = test/native/test_parsers.c test/native/test_datastore.c
```

```make
.PHONY: test
test: test/native/native-tests
	./test/native/native-tests
```

`ILibWebRTC.c` and `ILibSimpleDataStore.c` are already in `TEST_SOURCES`; test flags include `-DILIB_NATIVE_TESTS`, ASan, and UBSan. Add only new test source registration. Main checkout `makefile:857-858` defines `linux`, including `ARCHID` in its recursive build. Use `make linux ARCHID=6`.

`modules/code-utils.js:325-333` implements `shrink(options)` using `readExpandedModules(options)` and `insertCompressed(options)`. At `:363-366` it writes both the generated C file and `modules/embedded.info`. This is the repository embedding facility; use its established workflow under the MeshAgent runtime, not Node. Do not rewrite other embedded modules. `microscript/ILibDuktape_Polyfills.c:17-23` has native Windows includes; those native sections are out of scope even when updating generated JavaScript payloads.

## Commands you will need

Run from the executor's repository worktree, not from the reference worktrees. These commands were identified from source; no builds or tests were run while writing this plan.

| Purpose | Command | Expected on success |
|---------|---------|---------------------|
| Baseline | `git rev-parse --short HEAD` | Record the executor's integration SHA; do not reset it to the planning SHA |
| Harness | `make test` | Exit 0, no sanitizer diagnostics or failed checks |
| Force harness rebuild after header change | `make -B test` | Exit 0; includes changed shared CRC header |
| Linux release build | `make linux ARCHID=6` | Exit 0 |
| JavaScript syntax | `node -c modules/toaster.js && node -c modules/message-box.js` | Exit 0 |
| Toaster regression tests | `node --test test/toaster-leftovers.test.js` | All tests pass |
| Obsolete comment | `! grep -n '_ipcInteger' modules/message-box.js` | Exit 0, no matches |
| Diff hygiene | `git diff --check` | Exit 0 |
| Scope review | `git diff --name-only && git status --short` | Only in-scope changes attributable to this plan |

## Scope

**In scope** (the only files you should modify):

- `microstack/ILibWebRTC.c` — local-copy serialization only.
- `microstack/ILibSimpleDataStore.c` — failed-compaction recovery and narrow test-only failure injection.
- `meshcore/KVM/MacOS/mac_tile.c` — identical shared-helper delegation to plan 008.
- `meshcore/KVM/kvm_crc.h` — reuse if present; copy the exact plan 008 helper if absent, without changing it.
- `modules/toaster.js` — Linux `findPath` and `hasService` shell removal only.
- `modules/message-box.js` — obsolete comment only.
- `makefile` — native test source registration only.
- `test/native/test_parsers.c`, `test/native/t.h` — suite registration only.
- `test/native/test_datastore.c` — failed compaction regression fixtures.
- `test/native/test_leftovers.c` (create) — TURN immutability and bounded CRC regression cases.
- `test/toaster-leftovers.test.js` (create) — Node VM tests with mocked Duktape dependencies.
- `microscript/ILibDuktape_Polyfills.c`, `modules/embedded.info` — generated module refresh only, before PR.
- `plans/030-executor-reported-leftovers.md` — execution evidence and platform limits.
- `plans/README.md` — status row only, when maintained by the executor.

**Out of scope**:

- All Windows-specific code and build projects. No Windows gate is required: this plan changes no Windows-specific behavior or native Windows code.
- TURN endian/protocol changes, datastore format changes, crash-consistent compaction redesign, and new public APIs.
- Other shell calls in toaster notification delivery, other modules' shell commands, and non-Linux toaster behavior.
- `meshcore/KVM/Linux/linux_tile.c` and plan 008's input/capture implementation.
- IPC authentication implementation in child-container; plan 014 remains its owner.
- Whole-repository formatting, dependencies, installs, CI changes, and unrelated cleanup.

## Git workflow

- Work on `advisor/030-executor-reported-leftovers`, based on the operator's integration branch containing plan 001. Do not reset the main checkout or edit the reference worktrees.
- This is not permission to merge unrelated branches. The plan 008 helper may be copied exactly if missing. Plan 014's token semantics must already be integrated before updating their comment.
- Commit each logical fix separately. Match the observed short descriptive history, for example `dgram: bind to all interfaces when no address is given (#450)`. Suggested message: `TURN: preserve caller IPv6 address during serialization`.
- Do not push or open a PR unless the operator requests it.

## Steps

### Step 1: Confirm prerequisites and register focused tests

Run the drift check. Confirm the plan 001 harness is present and matches its quoted interface. Check the two reference worktrees before copying any code. Keep prior suites registered. Add `test_leftovers()` to the existing header and `main`; add `test/native/test_leftovers.c` to `TEST_SOURCES`. Initially give the suite the passing bounded-helper tests described in step 4; add TURN regression tests with their fix in step 2. Do not create a second test runner.

**Verify**: `make -B test` — exit 0 with all existing suites still registered. If the harness is absent or already fails, stop and report the exact baseline failure; do not bypass it.

### Step 2: XOR into a local IPv6 copy

In `ILibTURN_CreateXORMappedAddress`, copy the 16 address bytes into a stack-local array before either endian branch. Read and write only that local copy during the existing XOR algorithm. Keep the scratch array needed by the reversed-byte branch. Serialize the local result into `buffer + 4`; never assign to `endpoint`. Leave the IPv4 case and return values unchanged.

In `test/native/test_leftovers.c`, zero-initialize an IPv6 sockaddr, set a nonuniform address, port, scope ID, and flow information, and copy the entire structure before calling the serializer. Use aligned storage for the twenty-byte output because the existing serializer writes through integer pointers. Assert return 20, byte-for-byte unchanged input, and identical output from two successive calls. Also assert expected encoded bytes from the old algorithm applied to a test-local copy, so the ownership fix cannot accidentally change the wire result. Add an IPv4 return-length/output regression. Use a declaration matching the existing function if the harness headers do not expose it; do not expand the production public API.

**Verify**: `make test` — exit 0; the IPv6 structure comparison and repeated-output checks pass without sanitizer reports.

### Step 3: Restore the datastore index when compaction fails

Add an explicit failed-enumeration path in `ILibSimpleDataStore_Compact`. It must return failure, close the temporary stream, remove the unusable temporary file, and leave the original file open. Rebuild the live index from that original stream using `ILibSimpleDataStore_RebuildKeyTable`, resetting `dirtySize` before the rebuild so accounting is not doubled. Clear stream error state before recovery when necessary; preserve the failed operation's return status. Never call the rebuild while the hashtable enumeration is active.

Also recover the index after POSIX replacement failure once the original path has been reopened. If the reopen fails, return failure without dereferencing a null stream. Do not alter the Windows-specific copy branch. Keep the normal successful path's behavior. If safely reusing the rebuild requires a wider format or Windows rewrite, stop instead of adding an alternative storage subsystem.

Provide a narrow deterministic `ILIB_NATIVE_TESTS`-guarded injection in the compaction write path. Allow one complete entry to be written and its offset changed, then fail the next record write. Keep production behavior identical when the macro is absent. Declare the test-only setter in the test source instead of adding a public API.

Extend `test/native/test_datastore.c`: create at least two live keys with distinct values, overwrite them after inserting obsolete records so original offsets differ from compacted offsets, enable compaction, and inject failure only after the first completed entry. Assert failure is nonzero. On the SAME open handle, call `GetEx` for every pre-existing key and compare full values before closing. This avoids accidentally hiding stale offsets by reopening. Disable injection, compact successfully, check all keys again, close/reopen, check again, and remove fixture files. Do not assume hashtable iteration order; check every key. Add first-write failure as a second case.

**Verify**: `make test` — exit 0, both injected-failure cases pass, same-handle reads remain correct, and a subsequent compaction succeeds.

### Step 4: Align macOS with the plan 008 shared CRC helper

Reuse `meshcore/KVM/kvm_crc.h` from the plan 008 worktree. If absent in the executor branch, copy that exact header; if present but different, stop for integration review rather than replacing it. Add its include to `mac_tile.c` and replace `util_crc` with the identical wrapper quoted from Linux. Remove the replaced body, including the obsolete commented-out over-read, as part of this explicit replacement. Do not change function arguments or callers.

In `test/native/test_leftovers.c`, include the shared header and test `kvm_crc_row` with heap allocations of exactly 1, 2, 3, 4, and 7 bytes. Compare with a reference that zero-fills the last word and mixes unsigned values. Test `kvm_crc_tile` on an exact-sized 3-byte-pixel allocation, an out-of-bounds row request, and negative coordinates. No extra padding may mask an over-read.

**Verify**: `make -B test` — exit 0 under ASan/UBSan. `grep -n 'return (int)kvm_crc_tile' meshcore/KVM/MacOS/mac_tile.c` — exactly one wrapper return. Record that these are portable helper tests, not a macOS compile or capture test. The macOS translation unit remains build-unverified on Linux/Windows.

### Step 5: Replace Linux toaster shell strings with argv and file parsing

In `findPath`, add a Linux-specific direct invocation using `execFile('/usr/bin/whereis', ['whereis', app])`. Collect stdout and wait using the current Duktape pattern. Parse the first path token after the tool-name prefix, matching the old Linux `awk` selection; return null when no path exists. Keep the non-Linux branches' behavior unchanged. Do not move Linux back through a shell as a fallback.

For Linux `hasService`, remove the shell pipeline entirely. Enumerate `/usr/share/dbus-1/services` using the existing Duktape `fs` API, read only `.service` files, split into lines, and compare the literal value after the first `=` with `name`. Never interpret `name` as a regular expression or command. Preserve the existing predicate's exact equality behavior rather than broadening it into substring matching. A missing directory or unreadable service file should not throw from this probe: skip unreadable files and return false if no match exists. No shell glob expansion or extra dependency is needed.

Create `test/toaster-leftovers.test.js` using Node's `node:test`, `node:assert`, and `vm`. Evaluate the module with mocked `process.platform = 'linux'`, `promise`, `child_process`, `fs`, and `linux-dbus`. Mock only the boundary, not the parsing logic; execute the real exported module/helper code. The VM can access the file-level `findPath` directly. Assert `/usr/bin/whereis` receives `['whereis', app]`, including an app string containing quotes and shell punctuation. Simulate `whereis` output with several paths and with none. Assert service names containing regex/shell punctuation are compared literally, missing/unreadable files return false, and the service probe never launches a child process.

**Verify**: `node -c modules/toaster.js && node --test test/toaster-leftovers.test.js` — exit 0 and all cases pass. Existing shell calls outside these Linux helper paths are not a failure of this plan.

### Step 6: Correct the stale IPC comment and finish integration evidence

Confirm the integrated child-container uses the fresh per-creation token semantics quoted above. Replace only `//ret.options._ipcInteger = 1500;` with a short comment describing that generated token. Keep `_debugIPC` untouched. Do not add token configuration or change runtime code.

Re-embed the changed modules into `microscript/ILibDuktape_Polyfills.c` before PR using the repository's existing `code-utils` workflow. Refresh only these module payloads and retain the embedded module inventory. This generated update does not authorize native platform changes. If the runtime/tooling required for embedding is unavailable, report that integration gate as blocked instead of claiming packaged agents contain the fixes.

Run the final gates once after all changes. Record actual results in this plan and update the index row only when every required check passes. Explicitly retain the macOS build-unverified note. Windows gate is not required because there are no Windows-specific code changes.

**Verify**: `node -c modules/toaster.js && node -c modules/message-box.js && node --test test/toaster-leftovers.test.js && make -B test && make linux ARCHID=6 && git diff --check` — all exit 0. `! grep -n '_ipcInteger' modules/message-box.js` — exit 0. `git diff --name-only && git status --short` — only authorized changes from this task.

## Test plan

- Follow `test/native/test_datastore.c` for private on-disk fixtures, public `PutEx`/`GetEx` assertions, and cleanup.
- Add TURN tests in `test/native/test_leftovers.c`: IPv6 input unchanged across the entire sockaddr, repeated serialization stable, encoded bytes unchanged, IPv4 unchanged.
- Add datastore tests in `test/native/test_datastore.c`: first-write failure, later-write failure after at least one offset changes, same-handle reads of all keys, successful retry, close/reopen reads. The injection must not depend on enumeration order.
- Add exact-allocation CRC tests in `test/native/test_leftovers.c`, including 1–3-byte tails and invalid row bounds. Register once through `test/native/test_parsers.c` and `test/native/t.h`.
- Add mocked Linux helper tests in `test/toaster-leftovers.test.js`; use hostile punctuation without executing a real shell. Node syntax checks do not establish Duktape runtime compatibility, so preserve ES5 and the documented argv[0]/waitExit conventions.
- Required commands: `make -B test`, `node --test test/toaster-leftovers.test.js`, both `node -c` checks, and `make linux ARCHID=6`.
- macOS compilation/capture testing is not available through Linux or Windows gates and remains explicitly unverified. Windows gate is not required; no Windows-specific code changes are planned.

## Done criteria

- [ ] `make -B test` exits 0 with registered TURN, compaction-failure, and exact-buffer CRC cases; no sanitizer diagnostics.
- [ ] Both injected compaction failures return nonzero and preserve same-handle reads of every pre-existing key.
- [ ] `node --test test/toaster-leftovers.test.js` exits 0 and asserts Linux helpers never interpolate inputs into a shell.
- [ ] Both requested `node -c` checks exit 0.
- [ ] `make linux ARCHID=6` exits 0.
- [ ] `! grep -n '_ipcInteger' modules/message-box.js` exits 0.
- [ ] macOS `util_crc` uses the identical shared helper call; no claim of an active baseline `be-3` read appears in execution evidence.
- [ ] Changed JavaScript modules are re-embedded before PR; generated diffs contain no native Windows changes or unrelated module refresh.
- [ ] `git diff --check` exits 0; changed-file listing stays within Scope.
- [ ] This plan records real check results and the macOS build-unverified limit; index row is updated or explicitly left to the dispatching reviewer.

## STOP conditions

Stop and report, without improvising, if:

- Live source differs from these excerpts beyond the explicitly expected plan 001/008/014 integration changes.
- The plan 001 harness is missing, its baseline fails, or a gate fails twice after a reasonable fix attempt.
- The plan 008 shared helper is unavailable, or a different integrated helper would need to be overwritten.
- Plan 014's generated token semantics are absent when updating the comment; do not write documentation for behavior that does not exist.
- Index recovery requires a closed/null stream, changes database format, recursively compacts the recovery fixture, or modifies Windows-specific code.
- The failure test cannot prove that an earlier entry's offset changed before the injected failure; an early-open failure is not an adequate substitute.
- The local IPv6-copy fix changes output bytes, return lengths, or public serializer signatures.
- `/usr/bin/whereis` or the required Duktape filesystem/child-process APIs are absent on the target; do not restore shell interpolation.
- Embedding would replace unrelated modules or requires unavailable MeshAgent tooling.
- Any change needs an out-of-scope file or a native Windows change. Request a revised scope rather than adding it silently.

## Maintenance notes

- Review recovery ordering carefully: the index must describe whichever data file remains active, not the discarded compacted file. A failed compaction must never report success.
- Keep failure injection under `ILIB_NATIVE_TESTS` and reset it after each fixture. Never expose it to production configuration.
- The IPv6 fix intentionally preserves existing endian behavior. A future protocol-correctness change needs independent known-wire vectors.
- macOS now shares CRC bounds and tail handling with Linux. These fingerprints are local change detectors; reviewers should still check any capture behavior when macOS infrastructure becomes available.
- The baseline macOS `be-3` read was commented out. Do not turn this consistency change into an unsupported vulnerability claim.
- `modules/*.js` runs as ES5 under Duktape. Re-embed changes into `microscript/ILibDuktape_Polyfills.c` before PR; Node syntax success alone does not update shipped agent modules.
- Linux/Windows builds cannot verify the macOS translation unit. Keep the macOS build-unverified limitation visible. No Windows gate is required for this scope.
