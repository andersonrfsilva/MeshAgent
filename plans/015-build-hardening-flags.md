# Plan 015: Preserve supported hardening flags across build targets

> **Executor instructions**: Follow each step and its verification command. Stop and report on a STOP condition rather than improvising. Update your status row in `plans/README.md` unless a reviewer maintains the index.
>
> **Drift check (run first)**: `git diff --stat 0e6b4f7..HEAD -- makefile readme.md test/build-hardening.sh plans/README.md`
> Compare changed implementation against Current state before editing; stop for mismatches, not unrelated index updates.

## Status

- **Priority**: P2
- **Effort**: S
- **Risk**: MED
- **Depends on**: none
- **Category**: deps
- **Planned at**: commit `0e6b4f7`, 2026-11-05

## Why this matters

Architecture overrides silently discard security flags from the shared build settings. Some targets also skip the link flags containing RELRO, while a compiler probe explicitly disables PIE. Keep supported protection flags separate from target-specific defines and document real legacy exceptions instead of weakening all builds.

## Current state

Run from `/home/anderson/Desenvolvimento/oss/meshagent`. Preserve make syntax, tabs in recipes and existing architecture definitions.

`makefile:240-243`:
```make
CFLAGS ?= -std=gnu99 -g -Wall -D_POSIX -D_FILE_OFFSET_BITS=64 -DMICROSTACK_PROXY $(CWEBLOG) $(CWATCHDOG) -fno-strict-aliasing $(INCDIRS) -DDUK_USE_INTERRUPT_COUNTER
LDFLAGS ?= -L. -lpthread -lutil -lm
CEXTRA = -D_FORTIFY_SOURCE=2 -Wformat -Wformat-security -fstack-protector -fno-strict-aliasing
LDEXTRA =
```
(The LDEXTRA line has trailing whitespace in the source.)

`makefile:735-738`:
```make
GCCTEST := $(shell $(CC) meshcore/dummy.c -o /dev/null -no-pie > /dev/null 2>&1 ; echo $$? )
ifeq ($(GCCTEST),0)
LDFLAGS += -no-pie
endif
```

`makefile:752-755` omits ADDITIONALFLAGS when SKIPFLAGS is set:
```make
ifeq ($(SKIPFLAGS), 1)
	$(V)$(CC) $^ $(LDFLAGS) -lrt -o $@
else
	$(V)$(CC) $^ $(LDFLAGS) $(ADDITIONALFLAGS) -o $@
```
`makefile:858` supplies `ADDITIONALFLAGS="-lrt -z noexecstack -z relro -z now $(DRMLIBS)"` to the recursive Linux build. `makefile:248-262` sets SKIPFLAGS for AID 7, 28, 9, 13 and 25. AID is passed by the linux recipe. `makefile:672` already adds `CFLAGS += -O2` in non-debug builds; do not invent a missing optimization issue.

Current declared flags, not measured binary properties:

| ARCHID | CEXTRA evidence | Fortify + Wformat + Wformat-security | Stack protector | Linux ADDITIONALFLAGS |
|---|---|---|---|---|
| 5, 6, 18, 19, 20, 33 | default :242; :481 is commented | Present | Present | Included |
| 16, 29 | default :242; macOS :335-350 | Present | Present | Not Linux; macOS recipe :863 |
| 30, 37 | default :242; BSD :547-563 | Present | Present | Not supplied by BSD recipes :868/:873 |
| 32, 41, 35 | overrides :287/:298/:311 | Present | Missing | Included |
| 7 | override :358 | Present | Missing | Skipped |
| 36 | override :374 | Present | Missing | Included |
| 28 | override :389 | Present | Missing | Skipped |
| 40, 44, 45 | overrides :404/:419/:434 | Present | Missing | Included |
| 9 | override :449 | Missing | Missing | Skipped |
| 13 | override :459 | Present | Missing | Skipped |
| 15 | override :470 | Present | Missing | Included |
| 24 | override :509 | Missing | Missing | Included |
| 25 | override :521 | Missing | Missing | Skipped |
| 26, 27 | overrides :533/:544 | Missing | Missing | Included |

Every `CEXTRA =` override was searched. ARCHID 31 is only a reserved identifier, not an implemented branch. The separate `pi` recipe at `makefile:854` constructs CFLAGS without CEXTRA and needs explicit coverage. Windows uses another build system and is out of scope. PIE is explicitly disabled whenever the current -no-pie probe succeeds; do not assume defaults rescue it.

Legacy compiler paths at `makefile:200-214`: PATH_MIPS points at GCC 3.4.6/uClibc; PATH_ARM5, PATH_POGO and PATH_LINARO identify older external toolchains without versions in their path. PATH_POKY/PATH_POKY64 identify Galileo/Poky SDKs. PATH_RPI identifies GCC 4.9.3; modern OpenWrt paths identify GCC 7.3/7.5/8.4. Native ARM builds must not inherit exclusions merely because a cross-compiler option exists.

Documentation mismatch: `makefile:3` says `# Get the file "libjpeg-turbo-1.4.2.tar.gz", extract it. For Linux 64bit compile:` while `lib-jpeg-turbo/includes/jconfig.h:8,11` says `#define LIBJPEG_TURBO_VERSION 1.5.2` and `#define LIBJPEG_TURBO_VERSION_NUMBER 1005002`. The header proves a header version, not every archive's provenance.

## Commands you will need

| Purpose | Command | Expected on success |
|---|---|---|
| Audit overrides | `rg -n 'CEXTRA =|SKIPFLAGS|ADDITIONALFLAGS|no-pie' makefile` | Every override accounted for |
| Build | `make clean && make linux ARCHID=6` | Exit 0 |
| Program headers | `readelf -lW meshagent_x86-64 | grep -E 'GNU_RELRO|GNU_STACK'` | GNU_RELRO present; GNU_STACK RW, never RWE |
| PIE | `readelf -h meshagent_x86-64 | grep Type` | Type is DYN, not EXEC |
| Immediate binding | `readelf -dW meshagent_x86-64 | grep -E 'BIND_NOW|FLAGS.*NOW'` | BIND_NOW or NOW shown |
| Stack protection | `readelf -sW meshagent_x86-64 | grep __stack_chk_fail` | At least one matching symbol |
| Regression | `sh test/build-hardening.sh meshagent_x86-64` | Exit 0; all ELF expectations pass |

## Scope

**In scope**: `makefile`, `readme.md`, new `test/build-hardening.sh`, `plans/README.md` status row.

**Out of scope**: vendored archive rebuilding, ABI floor changes, Windows project files, toolchain installation/upgrades, altering KVM/LMS/architecture defines, disabling warnings, unrelated make cleanup. Read version headers and CI for evidence only.

## Git workflow

- Branch: `advisor/015-build-hardening-flags`.
- Commit style `<area>: <summary> (#NNN)`, for example `build: preserve supported hardening flags (#015)`; substitute actual issue number when assigned.
- Do not push or open a PR unless instructed. Do not overwrite unrelated generated or local changes.

## Steps

### Step 1: Separate security flags from architecture overrides

Retain each architecture-specific define/CPU/ABI option. Put shared security flags in a small common variable consumed after architecture selection and by recursive recipes, rather than relying on a CEXTRA value an ARCHID overwrites. For modern GCC targets require `-fstack-protector -D_FORTIFY_SOURCE=2 -Wformat -Wformat-security`. Keep release -O2; do not force optimization into DEBUG=1 merely to activate fortify. Cover linux, pi and the supported non-Linux recipes without passing ELF-only options to Mach-O.

Use the existing compile/link exit-status probe style with the actual selected CC, sysroot/target options and meshcore/dummy.c. Probe compile hardening and ELF link options separately so unsupported linker flags do not disable supported compiler protection. Avoid a generic runtime dependency or per-source probes. Do not run produced cross-target binaries. Ensure recursive command-line CFLAGS/LDFLAGS do not suppress the new flags or duplicate them repeatedly.

For PATH_MIPS (GCC 3.4.6), retain legacy fallback only when the protection probe actually fails. PATH_POGO, PATH_ARM5, PATH_LINARO and PATH_POKY/PATH_POKY64 are candidate legacy exceptions, not proven failures: record compiler version, probe result and reason before excluding them. Missing toolchains are unverified, not evidence of unsupported flags. PATH_RPI cross builds and modern OpenWrt/GCC builds receive supported flags; native ARCHID 25/26/27/32 must not use a blanket ARM exception.

**Verify**: `make clean && make linux ARCHID=6` must exit 0; inspect emitted compile lines for all four required flags and release -O2. `rg -n 'CEXTRA =|HARDEN|stack-protector|FORTIFY_SOURCE' makefile` must show shared protection independent of all listed overrides.

### Step 2: Enable supported PIE and full RELRO without SKIPFLAGS bypass

Replace the -no-pie probe/policy with a positive probe for `-fPIE -pie -Wl,-z,relro,-z,now` on applicable ELF toolchains. Pass -fPIE at compilation and -pie plus linker flags at final executable linking. Preserve noexecstack where supported. Keep these security flags outside ADDITIONALFLAGS so SKIPFLAGS cannot discard them; do not remove SKIPFLAGS wholesale because its non-security exclusions may be intentional. Apply platform-aware probes to BSD instead of assuming GNU linker support. Do not add -pie to shared-library linking or ELF -z options to macOS.

A dummy compile succeeding does not prove prebuilt static archives are PIE-compatible. The full agent link is the acceptance gate. If the ARCHID=6 link reports unsupported relocations in vendored archives, report the archive/object and required rebuild as blocked; do not silently revert -no-pie or add text-relocation allowances.

**Verify**: `make clean && make linux ARCHID=6`, then all four readelf commands in the table must pass their stated expectations. `rg -n -- '-no-pie' makefile` must have no active forced-disable setting.

### Step 3: Add an ELF regression check and document exceptions

Create `test/build-hardening.sh` accepting one binary path. Use readelf and checked grep/awk predicates to assert DYN, GNU_RELRO, NOW and non-executable GNU_STACK; fail clearly when the binary/tool is absent. Also check stack-protector symbol evidence for the Linux reference build. Keep it a simple POSIX shell script, not a build framework. Add a readme section with this command and an ARCHID/compiler protection table. Record unavailable cross-toolchains as unverified and actual unsupported probes as exceptions with the exact reason.

Correct the makefile libjpeg instructions: explicitly label 1.4.2 as stale, document the checked-in 1.5.2 header baseline, and avoid asserting every library archive was rebuilt from 1.5.2 without evidence. No dependency bump belongs here.

**Verify**: `sh -n test/build-hardening.sh && sh test/build-hardening.sh meshagent_x86-64` must exit 0. `rg -n '1.4.2|1.5.2|hardening|PATH_MIPS|PATH_POGO' makefile readme.md` must show the corrected version guidance and explicit exception policy. Test the script with a nonexistent file: it must exit nonzero with a useful diagnostic.

## Test plan

The new shell test is a narrow post-build ELF check; no existing checksec harness was established in recon. Run it on the ARCHID=6 release output after make clean. For available modern cross-toolchains, compile the affected ARCHIDs and inspect their ELF files without executing them. Compare compile/link command flags on 25 and 28 specifically because both skipped ADDITIONALFLAGS. Windows/macOS builds unavailable on Linux are unverified, not assumed passing. Makefile evaluation generates ILibDuktape_Commit.h even for some dry-run commands: use the executor's working branch and do not mistake generated metadata for intentional scope.

## Done criteria

- [ ] ARCHID=6 clean build exits 0 and post-build script passes.
- [ ] ELF type DYN, GNU_RELRO, immediate binding and non-executable stack are observed.
- [ ] Modern supported targets retain stack protection, fortify and format-security flags despite CEXTRA overrides.
- [ ] SKIPFLAGS cannot bypass supported security linker flags; pi is covered.
- [ ] No forced -no-pie remains; unsupported legacy probes have explicit reasons, missing toolchains say unverified.
- [ ] Header/documentation libjpeg mismatch is explained without claiming archive provenance.
- [ ] Only scoped files intentionally changed; readme and index row updated.

## STOP conditions

Stop for source drift, two failed verification attempts, or a required out-of-scope change. Stop if PIE requires rebuilding precompiled libraries or raising the glibc/CPU compatibility floor. Stop if a supported modern compiler still loses required flags through recursive make. Missing documentation, unavailable cross-toolchains or unavailable Windows/macOS builds are not STOP conditions: report as unverified and complete the native gates.

## Maintenance notes

New ARCHIDs must inherit common hardening rather than copy CEXTRA security flags. Review compiler flag acceptance and complete archive linkage separately. Fortify requires optimization; debug binaries are not equivalent evidence to release binaries. This plan does not rebuild old OpenSSL/JPEG archives; the inventory spike handles provenance and upgrade decisions. No JavaScript changes or re-embedding are needed.
