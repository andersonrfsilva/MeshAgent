# Plan 016: Inventory vendored dependencies and choose a bounded migration sequence

> **Executor instructions**: Follow this plan step by step and run every verification command. This is a migration spike, not permission to upgrade dependencies. Stop and report on a STOP condition. Update `plans/README.md` only if a reviewer does not maintain the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- plans/016-report.md plans/README.md`
> These are the only writable paths. Also check read-only evidence drift with `git diff --stat 0e6b4f7..HEAD -- makefile openssl meshcore/zlib lib-jpeg-turbo/includes/jconfig.h .github/workflows microstack meshcore microscript`. Refresh inventory for additive changes; stop if the migration assumptions below no longer describe the build.

## Status

- **Priority**: P3
- **Effort**: L
- **Risk**: HIGH
- **Depends on**: none
- **Category**: migration spike
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Old dependency headers and opaque per-architecture archives make support and security status difficult to establish. OpenSSL 1.1.1 reached upstream end of life in September 2023, but a header version alone does not prove archive contents. Produce an evidence-backed inventory and staged upgrade decision before touching cryptography across many toolchains. The first proposed implementation PR should update the smaller zlib source subset, not rebuild OpenSSL for more than twenty architectures.

## Current state

Repository: `/home/anderson/Desenvolvimento/oss/meshagent`. C uses gnu99, tabs and Allman braces; preserve vendored upstream formatting in any later upgrade. This spike writes English documentation only.

Version evidence:

```c
/* openssl/include/openssl/opensslv.h:42-43 */
# define OPENSSL_VERSION_NUMBER  0x1010106fL
# define OPENSSL_VERSION_TEXT    "OpenSSL 1.1.1f  31 Mar 2020"
```
```c
/* meshcore/zlib/zlib.h:40 */
#define ZLIB_VERSION "1.2.11"
```
```c
/* lib-jpeg-turbo/includes/jconfig.h:8,11 */
#define LIBJPEG_TURBO_VERSION 1.5.2
#define LIBJPEG_TURBO_VERSION_NUMBER 1005002
```

Observed read-only archive command:
```sh
strings openssl/libstatic/linux/x86-64/libcrypto.a | grep 'OpenSSL 1'
```
Actual output during planning:
```text
OpenSSL 1.1.1s  1 Nov 2022
```
This **does not match the header**. Record both; do not rewrite headers to hide the mismatch. Strings are archive evidence, not a guarantee every object has identical provenance.

`makefile:651-662`:
```make
LINUXSSL = -Lopenssl/libstatic/linux/$(ARCHNAME)
MACSSL = -Lopenssl/libstatic/macos/$(ARCHNAME)
BSDSSL = -Lopenssl/libstatic/bsd/$(ARCHNAME)
CFLAGS += -DMICROSTACK_TLS_DETECT
LDEXTRA += -lssl -lcrypto
endif

ifeq ($(DYNAMICTLS),1)
LINUXSSL =
MACSSL =
BSDSSL =
INCDIRS = -I. -I/usr/include/openssl -Imicrostack -Imicroscript -Imeshcore -Imeshconsole
```
The three empty assignments have trailing whitespace in source. `makefile:264-266` sets DYNAMICTLS for FIPS. Lines 644-649 set NOTLS and clear library paths. DYNAMICTLS is a build-mode override, not a proven fixed subset of ARCHIDs; inventory every mode separately. A `-L` search path is intent, not proof of the archive ultimately linked if it is missing.

Observed archive directories:

| Platform root under openssl/libstatic | Architecture directories |
|---|---|
| linux | aarch64, aarch64-cortex-a53, alpine-x86-64, arm, arm-linaro, arm2, arm64, armhf, armhf2, linux-armada370-hf, mips, mips24kc, mipsel, mipsel24kc, openwrt_x86_64, pogo, poky, poky64, riscv64, x86, x86-64 |
| macos | osx-arm-64, osx-x86-64 |
| bsd | freebsd_x86-64, openbsd_x86-64 |

Do not invent an armvirt32 archive merely because ARCHID 44 defines that name. Also distinguish unused archive directories (for example arm2/mipsel) from build targets.

CI availability evidence (configured jobs, not proof they recently passed):

| Evidence | Excerpt | Coverage |
|---|---|---|
| `.github/workflows/linux-build.yml:43-51` | `run: make -s -j4 linux ARCHID=6 CC="$SYSROOT_CC64" && make clean` | 5, 6, 19, 20 with host GCC and Bootlin glibc 2.24 sysroots; 33 with musl |
| `.github/workflows/linux-build.yml:98-104` | `run: PATH="$RUNNER_TEMP/strip-a64:$PATH" make -s -j4 linux ARCHID=32 CC="$SYSROOT_CC_AARCH64" && make clean` | 26, 32, 25 with modern cross GCC and Bootlin glibc 2.24 sysroots |
| `.github/workflows/mac-build.yml:14,19,29,34` | `run: make -j4 macos ARCHID=29` | 29 on macos-15, 16 on macos-15-intel |
| `.github/workflows/freebsd-build.yml:85` | `make -s -j4 freebsd ARCHID=30 CC="clang -target x86_64-unknown-freebsd$FREEBSD_REL -w --sysroot=$RUNNER_TEMP/freebsd-sysroot -fuse-ld=lld"` | 30 via clang/lld cross build |
| `.github/workflows/windows-build.yml:20,26` | `platform: [x64, x86, ARM64]` | Visual Studio/MSBuild; outside this spike's OpenSSL archive rebuild scope |

The API sweep below found EVP_PKEY_get1_RSA, RSA_new/free/generate_key_ex/private_decrypt/public_encrypt/sign/verify/size/print_fp among other textual matches. RSA_AES, RSA_PKCS and comment substrings are not necessarily API calls. SSL_CTX_* is a mixed set: do not mark every SSL_CTX function deprecated.

## Commands you will need

| Purpose | Command | Expected result |
|---|---|---|
| Version strings | `strings openssl/libstatic/linux/x86-64/libcrypto.a | grep 'OpenSSL 1'` | Observed baseline 1.1.1s, explicitly different from header 1.1.1f |
| API candidates | `grep -rhoE 'RSA_[A-Za-z_]+|EVP_PKEY_get1_RSA|SSL_CTX_[A-Za-z_]+' microstack meshcore microscript | sort -u` | Sorted candidate list, classified using actual call sites |
| Call-site evidence | `rg -n 'EVP_PKEY_get1_RSA|RSA_(new|free|generate_key_ex|private_decrypt|public_encrypt|sign|verify|size|print_fp)|SSL_CTX_' microstack meshcore microscript` | File:line evidence for classifications |
| Link intent | `rg -n 'ARCHID|ARCHNAME|LINUXSSL|MACSSL|BSDSSL|DYNAMICTLS|NOTLS|FIPS' makefile` | Per-target/mode mapping |
| Source subset | `git ls-files meshcore/zlib` | Eighteen tracked files listed below, or explicit drift |
| Source immutability | `git diff --name-only` | No source, workflow, header or archive changed by this spike |

No builds, installs or archive rewrites are required to complete this spike. `make linux ARCHID=6` is a future implementation gate, not a command to run during inventory. Even make dry-runs can generate commit metadata; read the makefile instead.

## Scope

**In scope** (writable): `plans/016-report.md` and the plan's status row in `plans/README.md`.

**Read-only evidence**: makefile; OpenSSL headers/archive directories; meshcore/zlib; lib-jpeg-turbo header; microstack/meshcore/microscript API call sites; `.github/workflows/*.yml`.

**Out of scope**: rebuilding OpenSSL for 20+ architectures, modifying dependency files, selecting new runtime crypto policies, changing TLS wire compatibility, implementing an OpenSSL 3 migration, changing FIPS certification claims, actually bumping zlib or JPEG, running production agents.

## Git workflow

- Branch: `advisor/016-vendored-crypto-deps-inventory`.
- Documentation commit style: `deps: inventory vendored dependency migration risks (#016)`; substitute an assigned issue number if available.
- Do not push or open a PR unless instructed. A separate approved plan must authorize any implementation.

## Steps

### Step 1: Complete the target and artifact inventory

Populate the provided 016-report.md template with one row per implemented ARCHID, exact ARCHNAME, compiler/sysroot, CI job, expected OpenSSL library path, header path and availability. Include 5, 6, 7, 9, 13, 15, 16, 18, 19, 20, 24, 25, 26, 27, 28, 29, 30, 32, 33, 35, 36, 37, 40, 41, 44 and 45. Record 31 as reserved, not an implemented target. Include separate pi recipe behavior and DYNAMICTLS=1, FIPS=1 and NOTLS=1 modes. Inspect Windows job linkage only far enough to state whether it belongs to this inventory; do not infer Windows uses the POSIX directory scheme.

Record declared vendored linkage separately from confirmed archive presence and actual binary linkage (unverified without a build). Count architecture directories, inspect both libssl.a/libcrypto.a where present, record SHA-256 hashes and available version strings. A missing archive is an inventory result, not permission to silently fall back to host libraries. Document header/archive differences prominently.

**Verify**: Run the link-intent and source-subset commands above. `rg -n '1.1.1f|1.1.1s|DYNAMICTLS|FIPS|NOTLS|44|armvirt32' plans/016-report.md` must find the mismatch, all mode distinctions and the missing/unconfirmed target archive case.

### Step 2: Classify API migration work without rewriting it

Run the exact API-candidate command. For each real call, record symbol, file:line, role, OpenSSL 3 deprecation status and proposed replacement class. Low-level RSA access/operations and EVP_PKEY_get1_RSA need review against current OpenSSL 3 documentation; provider-aware EVP APIs are the migration direction. Separate deprecated calls, supported calls, macros and false positives. In particular, do not claim SSL_CTX_new/free/set_verify are deprecated merely because the regex matched them. Note ownership changes for get1/refcounted keys and error propagation requirements.

Use primary OpenSSL migration/API documentation and link dated sources in the report. Record provider/FIPS and algorithm-availability questions separately from API compilation changes. Do not disable deprecation warnings as the migration solution.

**Verify**: `grep -rhoE 'RSA_[A-Za-z_]+|EVP_PKEY_get1_RSA|SSL_CTX_[A-Za-z_]+' microstack meshcore microscript | sort -u` must be fully accounted for by report classifications or explicit grouped false positives. `rg -n 'EVP_PKEY_get1_RSA|RSA_private_decrypt|SSL_CTX_new|ownership' plans/016-report.md` must find concrete assessments and ownership notes.

### Step 3: Compare supported OpenSSL release tracks and rollout constraints

Complete a decision matrix for OpenSSL 3.0 LTS versus a currently supported later 3.x release (prefer a supported LTS track if appropriate). “3.x” is not a pin: record exact candidate version, upstream support end date, source URL/date, compiler floor, license, provider model, FIPS implications, binary size/performance uncertainty and per-architecture feasibility. Verify current lifecycle dates rather than assuming 3.0 remains supported as of November 2026. If 3.0 support has ended, retain it only as a rejected comparison row; do not recommend an EOL baseline.

Map available CI/toolchains to pilot targets. Propose Linux x86-64 first for a future crypto migration, then configured CI targets, with unsupported legacy toolchains requiring explicit retain/drop/rebuild decisions. Describe rollback as reverting a whole dependency/API change with matching headers and archives, not mixing old headers with new libraries. Preserve identity/certificate formats and existing TLS interoperability as required future acceptance criteria. Missing cross-toolchains are unverified feasibility, not automatic target retirement.

**Verify**: `rg -n '3.0|3.x|support|rollback|glibc|FIPS|license' plans/016-report.md` must find a sourced comparison, exact candidate pin or explicit decision pending, and a staged rollback plan. Every implemented ARCHID has a toolchain availability/unknown entry.

### Step 4: Propose the first PR as a bounded zlib refresh

Do not replace files in this spike. In the report, specify a future zlib PR updating the existing subset together, against one verified upstream release and checksum. Exact existing files under meshcore/zlib:

| File | Opened evidence |
|---|---|
| README | `README:3`: `zlib 1.2.11 is a general purpose data compression library.` |
| zlib.h | `zlib.h:40`: `#define ZLIB_VERSION "1.2.11"` |
| zconf.h | `zconf.h:1`: `/* zconf.h -- configuration of the zlib compression library` |
| zutil.c | `zutil.c:1`: `/* zutil.c -- target dependent utility functions for the compression library` |
| zutil.h | `zutil.h:1`: `/* zutil.h -- internal interface and configuration of the compression library` |
| adler32.c | `adler32.c:1`: `/* adler32.c -- compute the Adler-32 checksum of a data stream` |
| deflate.c | `deflate.c:1`: `/* deflate.c -- compress data using the deflation algorithm` |
| deflate.h | `deflate.h:1`: `/* deflate.h -- internal compression state` |
| gzguts.h | `gzguts.h:1`: `/* gzguts.h -- zlib internal header definitions for gz* operations` |
| inffast.c | `inffast.c:1`: `/* inffast.c -- fast decoding` |
| inffast.h | `inffast.h:1`: `/* inffast.h -- header to use inffast.c` |
| inffixed.h | `inffixed.h:1-2`: `/* inffixed.h -- table for decoding fixed codes`, `* Generated automatically by makefixed().` |
| inflate.c | `inflate.c:1`: `/* inflate.c -- zlib decompression` |
| inflate.h | `inflate.h:1`: `/* inflate.h -- internal inflate state definition` |
| inftrees.c | `inftrees.c:1`: `/* inftrees.c -- generate Huffman trees for efficient decoding` |
| inftrees.h | `inftrees.h:1`: `/* inftrees.h -- header to use inftrees.c` |
| trees.c | `trees.c:1`: `/* trees.c -- output deflated data using Huffman coding` |
| trees.h | `trees.h:1`: `/* header created automatically with -DGEN_TREES_H */` |

The evidence paths in this table are relative to meshcore/zlib. `makefile:188` compiles adler32.c, deflate.c, inffast.c, inflate.c, inftrees.c, trees.c and zutil.c with ILibDuktape_CompressedStream.c. Audit local patches and configuration before proposing replacement; preserve notices and document the upstream diff. Do not promise that replacing those eighteen files alone suffices for an arbitrary new release: identify any newly required internal files as an explicit follow-up scope decision. This is the lowest-risk proposed first PR, not a claim it is risk-free.

Specify future tests: raw/zlib deflate/inflate interoperability, empty/large data, malformed/truncated inputs, incremental streams, existing compression consumers, sanitizer run where supported, `make clean && make linux ARCHID=6`, and Windows/macOS CI. Include a revertable single-dependency commit; do not combine crypto/JPEG changes. Record JPEG as a separate inventory item pending archive version confirmation.

**Verify**: `git ls-files meshcore/zlib` matches the eighteen-file report list. `rg -n 'zlib|checksum|local patches|truncated|revert' plans/016-report.md` finds a bounded first-PR proposal with provenance, tests and rollback. No vendored file changes appear in `git diff --name-only`.

### Step 5: Close the spike with evidence and explicit unknowns

Complete the report sections, preserving observed versus inferred labels. Every unsupported/unavailable toolchain must have a disposition; unknown is valid if evidence cannot establish feasibility. Document what requires a maintainer decision. Update the index row to DONE for the inventory only; no dependency is considered upgraded. Do not create implementation scaffolds or build archives.

**Verify**: `rg -n '^## ' plans/016-report.md` lists inventory, archive evidence, API classification, decision matrix, toolchains, first PR, rollback and unverified results. `git diff --name-only` contains only the two writable paths for this assignment (preserve and disclose any unrelated preexisting changes).

## Test plan

This documentation-only spike adds no runtime tests. Reproduce read-only inventory/API/string commands and correlate their outputs with report rows. Future zlib and crypto PR tests are specified, not executed here. Missing Windows/macOS builds, absent live agent/server and unavailable cross compilers must be reported as unverified; they do not prevent a complete evidence-based inventory.

## Done criteria

- [ ] All implemented ARCHIDs and override modes have separate link-intent/artifact/toolchain status.
- [ ] Header 1.1.1f versus x86-64 archive 1.1.1s mismatch is explicitly recorded with the observed command.
- [ ] Every API sweep candidate is classified with call-site evidence or a false-positive explanation.
- [ ] OpenSSL 3.0 versus a supported later 3.x candidate is compared with dated primary sources and no unsupported lifecycle assumptions.
- [ ] First proposed PR is zlib-only, lists all eighteen current files, provenance requirements, test gates and rollback.
- [ ] No code/archive/workflow changes, builds or installs occurred; index status means spike completed, not migration completed.
- [ ] Unknowns and unavailable-platform results are explicit in plans/016-report.md.

## STOP conditions

Stop if the requested work expands into an actual dependency upgrade or rebuild. Stop if source drift invalidates the current link model, if raw output appears to contain credentials (omit values and report the location), or if a decision would silently retire a supported architecture/change identity or certificate formats. Repeated command failure requires reporting exact missing evidence, not fabricating versions. Missing documentation, Windows/macOS build access, live agent/server or legacy compilers are not STOP conditions: report as unverified and complete the report.

## Maintenance notes

Keep archive version/hash and header version as separate inventory fields. Revisit the matrix when a toolchain, static library or supported OS floor changes. `.github/PULL_REQUEST_TEMPLATE.md:29` requires dependency changes to be listed and explained in future PRs. This plan intentionally defers every OpenSSL rebuild and the actual zlib upgrade. The report template is an evidence collection contract, not a claim that the migration spike has already run.
