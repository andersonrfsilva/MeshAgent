# Plan 001: Establish a native ASan and UBSan regression harness

> **Executor instructions**: Follow this plan step by step. Run every verification command and confirm the expected result before moving to the next step. If anything in the STOP conditions occurs, stop and report; do not improvise. Update this plan's status row in `plans/README.md` when done, unless the dispatching reviewer maintains the index. If that index is absent, report it and skip the index update.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- makefile .github/workflows/linux-build.yml microstack/ILibParsers.c test/native plans/001-native-test-harness-asan.md plans/README.md`
> Compare changed source against the Current state excerpts. Expected changes to this plan or the index are not source drift.

## Status

- **Priority**: P1
- **Effort**: M
- **Risk**: LOW
- **Depends on**: none
- **Category**: tests
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Native parser and datastore bugs currently lack an isolated sanitizer gate. The full agent mixes native libraries with Duktape and platform features, making small regression tests harder to run. Add one native executable and a separate CI job without changing release flags or the default build target.

## Current state

- `makefile` controls the C build. At `makefile:177-188`, native and Duktape sources share `SOURCES`:
  ```make
  SOURCES = microstack/ILibAsyncServerSocket.c microstack/ILibAsyncSocket.c microstack/ILibAsyncUDPSocket.c microstack/ILibParsers.c microstack/ILibMulticastSocket.c
  SOURCES += microstack/ILibRemoteLogging.c microstack/ILibWebClient.c microstack/ILibWebServer.c microstack/ILibCrypto.c
  SOURCES += microstack/ILibSimpleDataStore.c microstack/ILibProcessPipe.c microstack/ILibIPAddressMonitor.c
  ```
  `makefile:188` includes the compressed-stream source and `meshcore/zlib/{adler32,deflate,inffast,inflate,inftrees,trees,zutil}.c`.
- `makefile:237-242` sets `INCDIRS = -I. -Iopenssl/include -Imicrostack -Imicroscript -Imeshcore -Imeshconsole`, `-std=gnu99`, `-D_POSIX`, `-D_FILE_OFFSET_BITS=64`, and `LDFLAGS ?= -L. -lpthread -lutil -lm`. Release compilation appends `CFLAGS += -O2` at `makefile:672`. Do not inherit that optimization into the sanitizer recipe.
- `makefile:749` has `all: $(EXENAME) $(LIBNAME)`. `makefile:762-768` removes object files in `clean`, not a native test binary. Keep `all` the first target.
- Native includes show the dependency boundary: `microstack/ILibWebRTC.c:35-39` includes `ILibParsers.h`, socket headers, `ILibWebRTC.h`, and `ILibCrypto.h`; `microstack/ILibWebServer.c:32-38` includes native web/socket/crypto/logging headers; `microstack/ILibWebClient.c:74-75` includes parser/client headers; `microstack/ILibSimpleDataStore.c:17-21` includes datastore, crypto, and POSIX file APIs; `microstack/ILibCrypto.c:25-35` includes OpenSSL when TLS is enabled. `microstack/ILibParsers.c:34-42` includes POSIX pthread support.
- `microscript/ILibDuktape_CompressedStream.c:17-28` includes Duktape headers as well as `meshcore/zlib/zlib.h`. Keep its native compression routines but discard its unreachable Duktape functions with function sections and linker garbage collection; do not link the Duktape runtime into this harness.
- `.github/workflows/linux-build.yml:11-16` uses `jobs:`, Ubuntu 24.04, and `actions/checkout@v7`. Its x86 release job runs `make -s -j4 linux ARCHID=6 CC="$SYSROOT_CC64" && make clean` at line 45. Sanitizer tests must use the runner's native GCC, not the old-glibc cross sysroot.
- `microstack/ILibParsers.h:1035,1472,1525-1526` declares `ILibParseXML`, `ILibTrimString`, and allocating Base64 encode/decode functions. Free their outputs and parser result structures.
- Two seed cases need narrow prerequisite bounds fixes. `microstack/ILibParsers.c:5064` reads before testing length:
  ```c
  while (buffer[offset]!='<' && length>0)
  ```
  At `microstack/ILibParsers.c:5097`, the comment search can compare three bytes with fewer than three remaining:
  ```c
  while (field->data+CommentIndex < buffer+offset+length && memcmp(field->data+CommentIndex,"-->",3)!=0)
  ```
  Empty XML currently returns an allocated zeroed node (`microstack/ILibParsers.c:5070-5075`); preserve that contract.
- `microstack/ILibSimpleDataStore.h:48-60,69-76,91-92` provides `ILibSimpleDataStore_Create`, `Close`, `PutEx`, `GetEx`, and `Compact`; use these public APIs.
- Separate self-test defects are real but not this gate: `test/self-test.js:1614-1618` prints `*TIMEOUT*` then calls `promises.webrtc_test.resolve()`. `test/self-test.js:2046-2064` prints `FAILED` strings; `:2067-2105` prints promise outcomes without assertions or a failure exit. These run in the agent's Duktape environment, not Node.

Match native naming (`ILib*`), tabs, Allman braces, and OOM handling, exemplified by `microstack/ILibParsers.c:5073`: allocation failure calls `ILIBCRITICALEXIT(254)`.

## Commands you will need

Run from `/home/anderson/Desenvolvimento/oss/meshagent`.

| Purpose | Command | Expected on success |
|---|---|---|
| New sanitizer gate | `make test` | Compiles and runs `test/native/native-tests`; exit 0; no ASan/UBSan report |
| Inspect new recipe | `make -n test` | Native GCC recipe with `-fsanitize=address,undefined -g -O1`, not release objects |
| Release build | `make linux ARCHID=6` | Exit 0; normal release optimization unchanged |
| Cleanup | `make clean && test ! -e test/native/native-tests` | Exit 0 |
| Scope review | `git diff --check && git status --short` | No whitespace errors; only Scope files changed |

`make test` is NEW in this plan. Release static OpenSSL archives are in `openssl/libstatic/linux/x86-64/`. No install is needed if the native compiler and checked-in archives are present.

## Scope

**In scope**:
- `makefile`
- `.github/workflows/linux-build.yml`
- `microstack/ILibParsers.c` (only the two XML bounds fixes needed by the seed regressions)
- `test/native/t.h` (create)
- `test/native/test_parsers.c` (create; owns the only `main`)
- `test/native/test_datastore.c` (create)
- `test/native/.gitignore` (create)
- This plan's completion/maintenance notes and `plans/README.md` status row, if present.

**Out of scope**: other production changes, Duktape linking, Node test runners, fuzzing infrastructure, release optimization changes, vendored OpenSSL/zlib edits, and `test/self-test.js` aggregation changes.

## Git workflow

- Branch: `advisor/001-native-test-harness-asan`.
- Commit logical units using `<area>: <summary> (#NNN)`, for example `tests: add native sanitizer harness (#001)`.
- Preserve pre-existing changes. Do not push or open a PR without operator instructions.

## Steps

### Step 1: Add the minimal runner and seed tests

Create `t.h` with `extern int failures`, `TEST(name)` defining a callable test function, `CHECK(x)`, `CHECK_INT(actual, expected)`, and `CHECK_BYTES(actual, expected, length)`. Each check prints its file/line and increments failures without silently aborting the suite. Evaluate macro arguments once. Use the standard library; no framework dependency. Define `int failures` and the sole `main` in `test_parsers.c`; call every parser test and `test_datastore()` there. Return `failures == 0 ? 0 : 1`.

Seed parser tests: split `a,b,c` with `ILibParseString` and check three fields; trim a writable padded string and compare pointer/length/content; Base64 encode/decode binary bytes including zero; parse zero-length XML and an exact-length unterminated `<!--` plus `<!--x` (the latter enters the comment-search branch). Use exact-size heap buffers for malformed input, not large zero-padded buffers that hide overreads. Destroy every returned parser/XML result and free Base64 output.

Create a private `mkdtemp` directory in `test_datastore.c`. Create a database there, put and overwrite a key using explicit lengths, retrieve exact bytes, compact, close/reopen, and verify the latest value survives. Close handles before unlinking the private files and removing the directory. Never use a real agent database. Inspect the datastore's existing return contracts rather than assuming all successful API calls return the same integer.

Add `test/native/.gitignore` containing `/native-tests` only.

**Verify**: `grep -nE 'TEST\(|test_datastore|int main|int failures' test/native/t.h test/native/test_parsers.c test/native/test_datastore.c` → runner declarations, one `main`, one failures definition, and datastore invocation are present.

### Step 2: Make the two XML seed cases safe

At the initial scan, test `length > 0` before reading `buffer[offset]`. In the comment search, calculate remaining bytes before each three-byte comparison and stop when fewer than three remain. Treat an unterminated comment as exhausted input without reading or constructing pointers beyond the supplied extent. Keep existing empty-input return ownership. Do not broaden this into an XML redesign.

**Verify**: `git diff -- microstack/ILibParsers.c` → only the initial length-first guard and bounded comment scan changed; run the executable verification in Step 3 immediately afterward.

### Step 3: Add an isolated make target

Define `TEST_SOURCES` with `test/native/test_parsers.c`, `test/native/test_datastore.c`, native `microstack/*.c`, `microscript/ILibDuktape_CompressedStream.c`, and the seven zlib sources listed above. These native sources link without Duktape when unused function/data sections are discarded. Do not use `$(SOURCES)` because that includes the agent main and runtime.

After the existing `all` target, add `.PHONY: test`, a `test` target that builds and runs `test/native/native-tests`, and a binary recipe compiling its sources directly. Give it explicit native flags: `-std=gnu99 -D_POSIX -D_FILE_OFFSET_BITS=64 -DMICROSTACK_PROXY -DILIB_NATIVE_TESTS -fno-strict-aliasing $(INCDIRS) -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -ffunction-sections -fdata-sections -g -O1`. Link using `-Wl,--gc-sections`, checked-in x86-64 `libssl.a` then `libcrypto.a`, and native `-lpthread -lutil -lm -ldl -lrt`. Keep sanitizer flags on the link invocation. Depend on `t.h` and native headers so edits trigger rebuilding. Do not reuse release `.o` files or put sanitizer flags into global `CFLAGS`.

Append deletion of `test/native/native-tests` to `clean`. Keep `all` the first target; variable definitions may precede it, new targets may not.

**Verify**: `make -n test && make test && make clean && test ! -e test/native/native-tests` → explicit sanitizer recipe, all seed checks pass, binary removed. Also run `make linux ARCHID=6` → release build exits 0. Missing platform/toolchain support is reported unverified rather than represented as a pass.

### Step 4: Add the independent CI job and record usage

Add `native-test` under `jobs` in the existing Linux workflow. Use `runs-on: ubuntu-24.04`, checkout v7, install `build-essential` if needed, and run `make test`. Do not depend on release jobs, use their cross compiler, or upload the test binary with release artifacts. Fail on nonzero test exit. Keep sanitizer reports visible in job logs.

Record the invocation, direct-source build boundary, and how to register later test files in this plan's Maintenance notes. Update the index if present.

**Verify**: `make test && git diff --check` → exit 0 and no sanitizer diagnostics. `grep -n -A12 'native-test:' .github/workflows/linux-build.yml` → independent native job with checkout and `make test`.

## Test plan

- `test_parsers.c` is the initial structural pattern for later suites; there is no existing native test runner to copy.
- Cover split, trim, binary Base64 round trip, empty XML, and both exact-length malformed comment inputs.
- `test_datastore.c` covers put/get, overwrite, compact, and reopen in an isolated temporary directory.
- Confirm a deliberately failed `CHECK_INT` makes the runner nonzero once during development, then remove that deliberate failure and rerun `make test`.
- `make test` must pass without disabling leak detection or suppressing sanitizer findings. A newly revealed unrelated failure must be reported, not hidden by dropping a test.

## Done criteria

- [ ] `make test` exits 0 under ASan/UBSan and exercises every seed test.
- [ ] The only `main` is in `test_parsers.c`; new suites are called there.
- [ ] `make clean && test ! -e test/native/native-tests` exits 0.
- [ ] `all` remains the default target; release `-O2` remains unchanged.
- [ ] `native-test` exists in the Linux workflow and invokes `make test`.
- [ ] `git diff --check` succeeds; no out-of-scope source files changed.
- [ ] Index status updated, or missing index explicitly reported and skipped.

## STOP conditions

- Source drift changes the native linking boundary or cited parser logic.
- The isolated recipe still needs Duktape symbols after section garbage collection; report the unresolved symbols instead of linking the whole runtime.
- Sanitizers expose defects outside the two explicitly scoped XML fixes, or verification fails twice after a reasonable fix attempt.
- The proposed fix would require modifying production datastore semantics or vendored libraries.
- Missing Windows build capability, missing documentation, or no live agent/server is not a STOP: report as unverified/skip and note. Windows and live services are not required by this Linux-native harness.

## Maintenance notes

- Later plans add their C files to `TEST_SOURCES` and call their tests from the existing `main`; do not create another main or runner.
- Test-only wrappers belong behind `#ifdef ILIB_NATIVE_TESTS`; never stub production parsing logic in tests.
- Keep the sanitizer target separate from the release target and old-glibc CI jobs.
- Defer self-test aggregation fixes deliberately: WebRTC timeout rejection and failed event/promise assertions belong to a Duktape/live-agent gate, not this native harness. Their current printed success/failure output is not an exit-code gate.
- No JavaScript modules change here. If the deferred work changes `modules/*.js`, use the repo's Duktape `promise`/`child_process`, not Node assumptions; modules embed by flat basename and must be re-embedded into `microscript/ILibDuktape_Polyfills.c` as required by the PR process.
