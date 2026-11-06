# Plan 016 report: Dependency inventory and migration decision

Spike executed 2026-11-05 against commit `0e6b4f7` (worktree branch `advisor/016-vendored-crypto-deps-inventory`). Documentation only: no source, header, archive or workflow file changed, nothing was built, installed or run. Labels: **[observed]** = a command in this session produced it; **[inferred]** = reasoned from observed facts; **[decision]** = needs maintainer approval.

## Inventory

| Dependency | Header/source version | Artifact version | Evidence | Disposition |
|---|---|---|---|---|
| OpenSSL (POSIX archives) | 1.1.1f (`0x1010106fL`, `"OpenSSL 1.1.1f  31 Mar 2020"`) [observed] | Mixed: 1.1.1c, g, i, l and s, plus one `1.1.1x-dev` (see Archive evidence) [observed] | `openssl/include/openssl/opensslv.h:42-43`; `strings … \| grep 'OpenSSL 1'` | **Header and archives disagree.** Every archive reports a different (mostly newer) patch level than the header. Headers were not rewritten. |
| OpenSSL (Windows `.lib`) | same header | x86/x64 `.lib`: 1.1.1s; ARM64 `.lib`: 1.1.1n [observed] | `openssl/libstatic/*.lib`; `meshservice/MeshService-2022.vcxproj` | Separate item (see Windows). Not part of the POSIX directory scheme. |
| zlib | 1.2.11 (`meshcore/zlib/zlib.h:40`; `README:3`; Jan 15th 2017 banner) [observed] | Compiled from source subset (`makefile:188`) | `git ls-files meshcore/zlib` = 18 files | Propose separate zlib-only refresh (First PR). Upstream is at 1.4 (see below). |
| libjpeg-turbo | 1.5.2 header (`lib-jpeg-turbo/includes/jconfig.h:8,11`, `JPEG_LIB_VERSION 62`) [observed] | Archives embed `libjpeg-turbo-1.4.2/simd` build paths and "Copyright (C) 1991-2015" in 8 of 9 `.a` files (the 9th, `macos/osx-x86-64`, printed no matching string) [observed] | `strings -a` on the nine `lib-jpeg-turbo/**/libturbojpeg.a` | **Separate item, not upgraded here.** Header (1.5.2) and archive build tree (1.4.2) disagree; the `libturbojpeg.a` hashes are listed in Appendix B. |

### How the makefile selects OpenSSL (read-only, `makefile`)

- Default: `INCDIRS = -I. -Iopenssl/include …` (`makefile:237`, header path `openssl/include`). `LINUXSSL/MACSSL/BSDSSL = -Lopenssl/libstatic/{linux,macos,bsd}/$(ARCHNAME)` (`:651-653`), `CFLAGS += -DMICROSTACK_TLS_DETECT`, `LDEXTRA += -lssl -lcrypto` (`:654-655`).
- `-L` is intent only. If the directory or archive is missing, the linker will silently resolve `-lssl -lcrypto` from the host search path. That is exactly the failure mode for ARCHID 44 and `make pi` below. Actual linkage is **unverified** for every row (no build).
- Modes (independent of ARCHID):

| Mode | Makefile evidence | Effect | Archive used |
|---|---|---|---|
| default | `:650-656` | vendored `-L` path + `-lssl -lcrypto`, headers `openssl/include` | per-ARCHNAME archive (table below) |
| `NOTLS=1` | `:644-649` | adds `microstack/nossl/{sha384-512,sha224-256,md5,sha1}.c`, `-DMICROSTACK_NOTLS`, clears `LINUXSSL/MACSSL/BSDSSL`, no `-lssl -lcrypto` | none |
| `DYNAMICTLS=1` | `:658-662` | clears the three `-L` variables and sets `INCDIRS = -I. -I/usr/include/openssl …` (the three assignments carry trailing whitespace in source) | host `libssl`/`libcrypto` via `-lssl -lcrypto`; version = whatever the build host has [inferred] |
| `FIPS=1` | `:264-267` sets `DYNAMICTLS = 1` and `NOWEBRTC = 1`; `:727-729` adds `-DFIPSMODE` | host libraries; `NOWEBRTC` adds `-DNO_WEBRTC -DOLDSSL` | host libraries. `-DFIPSMODE` enables `FIPS_mode()/FIPS_mode_set(1)` at `microstack/ILibCrypto.c:484-492`, which OpenSSL 3 removed (migration guide). |
| `make pi` | `:853-854` | `LDFLAGS="-Lopenssl/libstatic/linux/pi … $(LINUXSSL) …"`, `-DMESH_AGENTID=25` | **`openssl/libstatic/linux/pi` does not exist** [observed]. `$(LINUXSSL)` also depends on `ARCHNAME`, which `make pi` does not set unless `ARCHID` is given. Link outcome is a silent fallback to host libraries (e.g. when built on a Pi) [inferred]. |

`DYNAMICTLS` is a build-mode override and does not correspond to a fixed subset of ARCHIDs.

### Per-ARCHID inventory

Header path is `openssl/include` for every row in default mode (and `/usr/include/openssl` under `DYNAMICTLS=1`/`FIPS=1`). "Archive" = `openssl/libstatic/<platform>/<ARCHNAME>/{libssl,libcrypto}.a` present [observed]; version = `strings` result from Appendix A. Actual binary linkage is **unverified** for all rows. Compiler column is the makefile default; CI overrides it with `CC=…` where listed.

| ARCHID | ARCHNAME | Platform | Compiler / sysroot (makefile) | Archive present, version | CI coverage (configured, not proven passing) | Toolchain availability / disposition |
|---|---|---|---|---|---|---|
| 5 | `x86` | linux | `gcc -m32` | yes, 1.1.1s | `linux-build.yml:43` (Bootlin glibc 2.24 x86 sysroot, `CC=$SYSROOT_CC32`) | Available in CI. Retain; pilot candidate after x86-64. |
| 6 | `x86-64` | linux | `gcc` | yes, 1.1.1s | `linux-build.yml:45` (Bootlin glibc 2.24 sysroot, `$SYSROOT_CC64`); `codeql-analysis.yml:53` | Available in CI. **First pilot target.** |
| 7 | `mips` | linux | `$(PATH_MIPS)mipsel-linux-gcc` (`../ToolChains/ddwrt/3.4.6-uclibc-0.9.28/bin/`) | yes, 1.1.1i (hashes identical to `mipsel/`; ARCHID 7 compiles with `mipsel-linux-gcc` but links `mips/`) | none | Legacy external toolchain (gcc 3.4.6/uclibc): availability unknown. Decision needed. |
| 9 | `arm` | linux | `$(PATH_ARM5)arm-none-linux-gnueabi-gcc` | yes, 1.1.1i | none | Legacy ARM5 toolchain: availability unknown. Decision needed. |
| 13 | `pogo` | linux | `$(PATH_POGO)arm-none-linux-gnueabi-gcc` | yes, 1.1.1i (4 bytes different from `arm/`) | none | PogoPlug toolchain: availability unknown. Decision needed. |
| 15 | `poky` | linux | `$(PATH_POKY)i586-poky-linux-uclibc-gcc --sysroot=…/Galileo/…` | yes, 1.1.1i | none | Intel Galileo SDK: availability unknown. Decision needed. |
| 16 | `osx-x86-64` | macos | `gcc -arch x86_64` | yes, 1.1.1s (`libssl.a` printed no string; `libcrypto.a` did) | `mac-build.yml:34` (macos-15-intel) | Available in CI. Link via `-Lopenssl/libstatic/macos/osx-x86-64`. Retain. |
| 18 | `poky64` | linux | `$(PATH_POKY64)x86_64-poky-linux-gcc` (`/opt/poky/1.6.1/…`) | yes, 1.1.1i | none | Poky 1.6.1 SDK: availability unknown. Decision needed. |
| 19 | `x86` | linux | `gcc -m32` (NOKVM) | shares `x86/` archive with 5 | `linux-build.yml:47` | Available in CI. Same archive as 5. |
| 20 | `x86-64` | linux | `gcc` (NOKVM) | shares `x86-64/` archive with 6 | `linux-build.yml:49` | Available in CI. Same archive as 6. |
| 24 | `arm-linaro` | linux | `$(PATH_LINARO)arm-linux-gnueabihf-gcc` | yes, 1.1.1i | none | Linaro toolchain: availability unknown. Decision needed. |
| 25 | `armhf` | linux | `gcc` native, or with `CROSS=1` `$(PATH_RPI)bin/arm-linux-gnueabihf-gcc --sysroot=…` | yes, 1.1.1s | `linux-build.yml:104` (`CC=$SYSROOT_CC_ARMV6`, Bootlin armv6 hf glibc 2.24) | Available in CI. Retain. |
| 26 | `arm64` | linux | `gcc` (cross compiler line commented out) | yes, 1.1.1i | `linux-build.yml:98` (`$SYSROOT_CC_AARCH64`) | Available in CI. Note: still on 1.1.1i, older than `aarch64/` (1.1.1s). |
| 27 | `armhf2` | linux | `gcc` (cross line commented out); Raspbian 7 2015 build | yes, 1.1.1c (`linux/state.txt`: built on a Pi 1, Raspbian 7) | none | Needs the original old-OS environment. Decision needed. |
| 28 | `mips24kc` | linux | `$(PATH_MIPS24KC)bin/mips-openwrt-linux-musl-gcc --sysroot=…` (gcc 7.3.0 musl) | yes, 1.1.1s (`libcrypto.a`; `libssl.a` printed no string) | none | OpenWrt SDK: availability unknown. |
| 29 | `osx-arm-64` | macos | `gcc -arch arm64` | yes, 1.1.1s (`libcrypto.a`; `libssl.a` printed no string) | `mac-build.yml:19` (macos-15) | Available in CI. Retain. |
| 30 | `freebsd_x86-64` | bsd | `clang` (+ `-I/usr/local/include`) | yes, 1.1.1s | `freebsd-build.yml:85` (clang/lld cross, FreeBSD sysroot) | Available in CI. Retain. |
| 31 | — | — | **Reserved** for FreeBSD x86 32-bit (`makefile:118`); no `ifeq ($(ARCHID),31)` block, no archive | none | none | Not an implemented target. |
| 32 | `aarch64` | linux | native gcc; with `CROSS=1` Bootlin `$(PATH_AARCH64)bin/aarch64-linux-gcc` | yes, 1.1.1s | `linux-build.yml:100` | Available in CI. Retain. |
| 33 | `alpine-x86-64` | linux | `$(MUSL_CC)` (host gcc if musl, else `musl-gcc -idirafter …`) | yes, **1.1.1l** | `linux-build.yml:51` | Available in CI. Archive is older than most others. |
| 35 | `linux-armada370-hf` | linux | `$(PATH_ARMADA370_HF)bin/arm-unknown-linux-gnueabi-gcc` (`/home/dev/arm-unknown-linux-gnueabi/`) | yes, 1.1.1s | none | Absolute `/home/dev` toolchain path: availability unknown. `makefile:312` adds `-I$(PATH_AARCH64_CORTEXA53)include` (looks copy-pasted from 41; reported, not changed). |
| 36 | `openwrt_x86_64` | linux | `$(PATH_OPENWRT_X86_64)bin/x86_64-openwrt-linux-musl-gcc --sysroot=…` (`/home/dev/openwrt/…`, gcc 7.3.0) | yes, 1.1.1s | none | Availability unknown. |
| 37 | `openbsd_x86-64` | bsd | `clang` (+ `-I/usr/local/include`) | yes, 1.1.1s | none (no OpenBSD CI job) | Needs OpenBSD host/sysroot: unknown. Decision needed. |
| 40 | `mipsel24kc` | linux | `$(PATH_MIPSEL24KC)bin/mipsel-openwrt-linux-musl-gcc --sysroot=…` (gcc 7.3.0 musl) | yes, 1.1.1s | none | OpenWrt SDK: availability unknown. |
| 41 | `aarch64-cortex-a53` | linux | `$(PATH_AARCH64_CORTEXA53)bin/aarch64-openwrt-linux-gcc` (gcc 7.5.0 musl) | yes, 1.1.1s | none | OpenWrt SDK: availability unknown. |
| 44 | `armvirt32` | linux | `$(PATH_OPENWRT_ARMVIRT32)bin/arm-openwrt-linux-gcc --sysroot=…` (gcc 8.4.0 musl eabi) | **NO archive directory** (`openssl/libstatic/linux/armvirt32` absent [observed]; the directory contains only an `openssl-armvirt32` helper script). Declared vendored linkage is unconfirmed. | none | **Unconfirmed linkage.** Without the directory, `-lssl -lcrypto` resolves from the compiler sysroot if present, else fails [inferred]. Not confirmed as system linkage either. Maintainer must say where its OpenSSL comes from. |
| 45 | `riscv64` | linux | `$(PATH_RISCV64)bin/riscv64-unknown-linux-musl-gcc` (gcc 10.2.0 musl) | yes, version string `1.1.1x-dev  xx XXX xxxx` (no real patch level; likely built from a git snapshot) [inferred] | none | Toolchain availability unknown. `makefile:430` writes `$(PATH_RISKV64)` (typo) in the `PATH` line; reported, not changed. |

Archive directories with **no ARCHID**: `linux/arm2` (1.1.1g) [observed]. Everything else under `openssl/libstatic/linux/` that is not a directory (`compileall`, `deleteall`, `openssl-*`, `state.txt`) is helper text, not an archive. `state.txt` states "openssl-1.1.1g.tar.gz in use on everything here", which contradicts the strings (Appendix A) [observed]; treat the strings as stronger evidence.

Counts [observed]: 25 architecture directories (21 linux, 2 macos, 2 bsd); 50 `.a` files (25 × `libssl.a` + 25 × `libcrypto.a`); 12 Windows `.lib` files. The 26 ARCHIDs required by the plan (5, 6, 7, 9, 13, 15, 16, 18, 19, 20, 24, 25, 26, 27, 28, 29, 30, 32, 33, 35, 36, 37, 40, 41, 44, 45) are in the table; ARCHID 31 is reserved. Of those 26, 25 map to an existing archive directory (19 and 20 share the directories of 5 and 6; 24 distinct directories are used, `arm2` is unused) and 1 (44) has none. 11 ARCHIDs have a configured CI build: 5, 6, 16, 19, 20, 25, 26, 29, 30, 32, 33.

### Windows (ARCHIDs 1-4)

`windows-build.yml:20,26` builds `MeshAgent-2022.sln` for x64/x86/ARM64 with MSBuild. `meshservice/MeshService-2022.vcxproj` links `..\openssl\libstatic\libcrypto{32MT,64MT,ARM64}[d].lib`/`libssl…` and includes `..\openssl\include` [observed]. So Windows uses the same vendored headers (1.1.1f) with separate `.lib` files (1.1.1s for x86/x64, **1.1.1n for ARM64**), not the POSIX `libstatic/<platform>/<arch>` scheme. It belongs to the same dependency inventory and rollback unit but is not rebuilt by the Linux/BSD procedure. The makefile ARCHIDs 1-4 are Windows (`makefile:98-101`) and are not a Make-built target here.

## Archive evidence

Observed command (baseline, reproduced):

```sh
strings openssl/libstatic/linux/x86-64/libcrypto.a | grep 'OpenSSL 1'
```

Output:

```text
OpenSSL 1.1.1s  1 Nov 2022
```

The vendored header says `"OpenSSL 1.1.1f  31 Mar 2020"` (`openssl/include/openssl/opensslv.h:43`). **The header (1.1.1f) does not match the x86-64 archive (1.1.1s).** Headers are older than most archives; compiling against 1.1.1f headers while linking 1.1.1s objects is an ABI-compatible mismatch within 1.1.1 but means struct/macro definitions seen by the compiler are not the ones the library was built with [inferred]. Both values are recorded; headers were not edited.

Evidence date: 2026-11-05. Each version string comes from `strings <file> | grep -E '^OpenSSL 1|^OpenSSL 3'`. A single string is not proof of homogeneous object provenance. `libssl.a` of `linux/mips24kc` and `macos/osx-arm-64` printed no `OpenSSL` string; their version is **not assessed**.

Version distribution across the 25 `libcrypto.a` files [observed]:

| Version | Directories |
|---|---|
| 1.1.1s (1 Nov 2022) | aarch64, aarch64-cortex-a53, armhf, linux-armada370-hf, mips24kc, mipsel24kc, openwrt_x86_64, x86, x86-64, osx-arm-64, osx-x86-64, freebsd_x86-64, openbsd_x86-64 |
| 1.1.1l (24 Aug 2021) | alpine-x86-64 |
| 1.1.1i (8 Dec 2020) | arm, arm-linaro, arm64, mips, mipsel, pogo, poky, poky64 |
| 1.1.1g (21 Apr 2020) | arm2 |
| 1.1.1c (28 May 2019) | armhf2 |
| 1.1.1x-dev (snapshot) | riscv64 |

Windows `.lib`: x86/x64 1.1.1s, ARM64 1.1.1n (15 Mar 2022).

Directory inventory [observed]:

- linux (21): aarch64, aarch64-cortex-a53, alpine-x86-64, arm, arm-linaro, arm2, arm64, armhf, armhf2, linux-armada370-hf, mips, mips24kc, mipsel, mipsel24kc, openwrt_x86_64, pogo, poky, poky64, riscv64, x86, x86-64.
- macos (2): osx-arm-64, osx-x86-64.
- bsd (2): freebsd_x86-64, openbsd_x86-64.

Notable: `linux/mips` and `linux/mipsel` are byte-identical (same SHA-256 for both `.a`); `linux/arm` and `linux/pogo` `libssl.a` are byte-identical, `libcrypto.a` differs by 4 bytes. Full SHA-256 hashes are in Appendix A.

### Appendix A: SHA-256 and version strings (observed 2026-11-05)

| Archive path (under `openssl/libstatic/`) | Bytes | SHA-256 | Version string |
|---|---|---|---|
| bsd/freebsd_x86-64/libcrypto.a | 4355964 | 07cad684a356505cb3519c2f0e34c3db69015493a563c90ce5737ddec948a24d | 1.1.1s |
| bsd/freebsd_x86-64/libssl.a | 886394 | 5ce5f77478b8e024f65b3c6e75d9979517fd78391ffddbe20db59f9b92829703 | 1.1.1s |
| bsd/openbsd_x86-64/libcrypto.a | 6180514 | 08a6219cd180b64f7deaa6e85de3e92ac6f2779fad8c1d6c3019175bcfd2209a | 1.1.1s |
| bsd/openbsd_x86-64/libssl.a | 1179690 | 7cbc6d758da82652fe7ac9f2696055cd2fb8def875714bd47d92629f8d1980c5 | 1.1.1s |
| linux/aarch64-cortex-a53/libcrypto.a | 4237444 | 4740925abeff9f002a5273bd1f21ee3e24a2fe6a79f21a90f5dcc590a36eb397 | 1.1.1s |
| linux/aarch64-cortex-a53/libssl.a | 770498 | 22d0f37946516fe7bcd7b558937ec35a5b41cfeb170285f254d1209878aba450 | 1.1.1s |
| linux/aarch64/libcrypto.a | 4172500 | 87cdc0f4e620f048dcaf1806c1fb35acd5508f05d01594c10d119ef1fb69a565 | 1.1.1s |
| linux/aarch64/libssl.a | 757490 | d35dee5f66a79a637426633f61f00789f9df0d0750003b54cfce0833fcd1e4da | 1.1.1s |
| linux/alpine-x86-64/libcrypto.a | 4770914 | c7c53b9b7775c72254d31ffae0cc893d5c6bf2d12a0ee9ebe89635497cb88dd0 | 1.1.1l |
| linux/alpine-x86-64/libssl.a | 935494 | 7f1f28a49d2851ae5fa75c4814e762c32668eb73eb79cd5e4b9891e13c2dad20 | 1.1.1l |
| linux/arm2/libcrypto.a | 2871230 | 3a439ec1dac769243d1a146a151d2df5f0c39a9af92b9036aa741755311a0b11 | 1.1.1g |
| linux/arm2/libssl.a | 492108 | e16fa7258c709ecc3e9d340cc2bfae6888a44c7feb9247bb9a7a5e84182f743a | 1.1.1g |
| linux/arm64/libcrypto.a | 4346494 | 300889bdd5c76a337070ebba3b8948ba13d52cc9da02a3f37de452c1d4e50401 | 1.1.1i |
| linux/arm64/libssl.a | 792488 | 09239c4f332969fd94a361562ee002b64def80c0bab94b862381312492a789f8 | 1.1.1i |
| linux/armhf2/libcrypto.a | 3227604 | cd17e1d9507aa742d1c6e66f2f403bd50c3e5c811b0faefbf36fb32ae73b24d6 | 1.1.1c |
| linux/armhf2/libssl.a | 583508 | 8754b476c587e3afcfb18ec67ba787e6be411b5bd5e95641cac8e89f9f3d71d8 | 1.1.1c |
| linux/armhf/libcrypto.a | 3329052 | e9cff3459207205759a14298cec9dedde1760032722e9588883ad84fb1095ef0 | 1.1.1s |
| linux/armhf/libssl.a | 598898 | 96f13d5e3cdfae64b1af89a17b3e3b5184a4c9d68a09cc292cbafd2845a66869 | 1.1.1s |
| linux/arm/libcrypto.a | 3397424 | f4413db7ba7935602548a2fcf7bf100fc27c26076667ae9c88c89ad522fa9422 | 1.1.1i |
| linux/arm/libssl.a | 607880 | 47c30289b0a52c2f6426e0b191c285a6af02c96a7a59aa6ab0ddc7e6ce5e612e | 1.1.1i |
| linux/arm-linaro/libcrypto.a | 2895308 | 59c9e03ee6b3119f6e7c6e7bbb888c7249ad913bbf81034308c3885d606cc0b2 | 1.1.1i |
| linux/arm-linaro/libssl.a | 492264 | 2176bc81da87edca9362dd9445668be3a0fc96b8d7c7d2c00ff7fdf4131cf3de | 1.1.1i |
| linux/linux-armada370-hf/libcrypto.a | 3288648 | 40fd463535e3c17792c0d267e066c6f239ecf2247ee2eeecea3d4298bf044ee6 | 1.1.1s |
| linux/linux-armada370-hf/libssl.a | 586698 | 86d688dc3da02a241dd2589df4b92f49370cd34d8be86b7c53b496126a004965 | 1.1.1s |
| linux/mips24kc/libcrypto.a | 4500212 | 88f023c5f69636a750e90816455248f77535b714b69d47011a04fa9f16699774 | 1.1.1s |
| linux/mips24kc/libssl.a | 815634 | 9d827ec0225535e60fa859e181fe35db74eab9cabcd6f69badb4128faebf61d3 | not assessed (no string) |
| linux/mipsel24kc/libcrypto.a | 4492020 | 2bc050d8684466ec4250009d7a8dfdf1b1cbe3750fd49dbc508dda03c6475645 | 1.1.1s |
| linux/mipsel24kc/libssl.a | 817666 | 1a0be38e47294be2467125cd963b74d25918de5139a8040b51429136b0fa7154 | 1.1.1s |
| linux/mipsel/libcrypto.a | 4060556 | d683f8af9eebe1407be5466a7ffc0736fccc36c4d8731e232222e5b4a188f992 | 1.1.1i |
| linux/mipsel/libssl.a | 756504 | 31bf25241efe4ba0a4138736af1cc74bd4e1e8537d892d33f59cd01ba2ff4861 | 1.1.1i |
| linux/mips/libcrypto.a | 4060556 | d683f8af9eebe1407be5466a7ffc0736fccc36c4d8731e232222e5b4a188f992 | 1.1.1i (identical to mipsel) |
| linux/mips/libssl.a | 756504 | 31bf25241efe4ba0a4138736af1cc74bd4e1e8537d892d33f59cd01ba2ff4861 | 1.1.1i (identical to mipsel) |
| linux/openwrt_x86_64/libcrypto.a | 4695362 | 6497033fee2b0bb6473913a4309bbd9c5bdfef4223bc60d7df23a149d930a374 | 1.1.1s |
| linux/openwrt_x86_64/libssl.a | 903578 | 41dc57adc4e9dca7407969f409f5e68910c88eb9060024f9423eb2123dcd5ff7 | 1.1.1s |
| linux/pogo/libcrypto.a | 3397428 | 4b79a8946f96b33c2cc624bee7628934bc46187926c881f06ebcbc1c66828b75 | 1.1.1i |
| linux/pogo/libssl.a | 607880 | b676e0c782f7c9da80a9609026cfe5ad14608dc04537f22ddd333d4b4e672fd4 | 1.1.1i |
| linux/poky64/libcrypto.a | 4612486 | 88981774ca53c532c5d3279c4cabfbaf4c150b65cddd39bca1e760243d4ec0cc | 1.1.1i |
| linux/poky64/libssl.a | 888860 | d1afa33feb6fcd9227366624054ccfeb85f3c819fc73e45a04a2ed2309ac5aed | 1.1.1i |
| linux/poky/libcrypto.a | 3945064 | 81f1452fb7750a5f04fd7b9d976611aeefc09e53912d4047f50b4dd3fcee1837 | 1.1.1i |
| linux/poky/libssl.a | 754476 | 3e63336cdf798eee82147ce94b5ee554bbb21a2353bab95b2064a60e8c14b362 | 1.1.1i |
| linux/riscv64/libcrypto.a | 8958204 | 6351e6bf21a6cc63eca7f73cc48a6093c1643bc2d23fc8dc1c833f5cf3b71c2a | 1.1.1x-dev (snapshot) |
| linux/riscv64/libssl.a | 2136050 | 37e235be67605bf0b1c411e90c4f6651da5d5b91227869ef52a6c1f2497a30d7 | 1.1.1x-dev (snapshot) |
| linux/x86-64/libcrypto.a | 4523044 | fdb753730da79f291063d002131673644bd9cf4c31b425e0201c5a4530bf1447 | 1.1.1s |
| linux/x86-64/libssl.a | 887670 | 42cd1732a1f8c9a88f90aac42a32370a8f5ff6202841bcc0d1a371431e577686 | 1.1.1s |
| linux/x86/libcrypto.a | 3561452 | 31fc7c8041e2da9a4d50c1e44d142f5f31f0fadb2c16420d760d08babd541efe | 1.1.1s |
| linux/x86/libssl.a | 685490 | 838ba7ccb9186dbaf9aa48ba24fd4434e5ae75c79a5c8822e80e8383f6312930 | 1.1.1s |
| macos/osx-arm-64/libcrypto.a | 3315984 | c06d1c9098aee5acf70e7462adc7ae26628bed1c366653e1d7e5930cd00890c1 | 1.1.1s |
| macos/osx-arm-64/libssl.a | 642848 | ce4e6f961bc4e3d62ebd645486ca5628dd635e84633a63d7465a1186582e93df | not assessed (no string) |
| macos/osx-x86-64/libcrypto.a | 3175480 | 0da98c937bed7ddbe4676b1465ee8452b133c6841544f4cbb35d3d7b3b820455 | 1.1.1s |
| macos/osx-x86-64/libssl.a | 633224 | ef582c427d39f18392add4dfef75ccb3bc1a8717496fbe86925c1846eb6cf007 | 1.1.1s |

Windows `.lib` (SHA-256 truncated to the first 16 hex digits; full hashes can be regenerated with `sha256sum openssl/libstatic/*.lib`): libcrypto32MT 7191c7d53a88f949, libcrypto32MTd f669861ea0257f67, libcrypto64MT 883dfe583eb76197, libcrypto64MTd 7f5d861f609fad11, libcryptoARM64 9bfd67e1e5e41e63, libcryptoARM64d 9b7ea52162978701, libssl32MT 5354732d7d46b65a, libssl32MTd 64b385c3fb826680, libssl64MT f9093a62fedea65d, libssl64MTd c24f233b9c525515, libsslARM64 e2d6789ff64de837, libsslARM64d a35263e97f8c473d.

### Appendix B: libjpeg-turbo archives (observed, truncated SHA-256)

`linux/aarch64` 067d0b9fee46dd0a, `linux/arm64` aaa01b6ee64df52c, `linux/armhf` 102c104b321ff77f, `linux/x86-64` b953c08fb96c305e, `linux/x86-64/v80` 22387f756e71c348, `linux/x86` 528915318448834a, `linux/x86/v80` fc1c48ab985b6613, `macos/osx-arm-64` 56e842456a0743e4, `macos/osx-x86-64` e5bb6514b2e875c8. Strings show `libjpeg-turbo-1.4.2/simd` in the three ARM `.a` files; the x86/macOS archives only show "Copyright (C) 1991-2015". Exact archive version is therefore **not confirmed**; do not infer it from the 1.5.2 header.

## API classification

Command (exact, from the plan):

```sh
grep -rhoE 'RSA_[A-Za-z_]+|EVP_PKEY_get1_RSA|SSL_CTX_[A-Za-z_]+' microstack meshcore microscript | sort -u
```

Observed unique candidates (35): `EVP_PKEY_get1_RSA RSA_AES RSA_ALGORITHM RSA_F RSA_free RSA_generate_key_ex RSA_new RSA_PKCS RSA_print_fp RSA_private_decrypt RSA_public_encrypt RSA_PUSH RSA_SHA RSA_sign RSA_Sign RSA_size RSA_verify RSA_Verify SSL_CTX_add_extra_chain_cert SSL_CTX_free SSL_CTX_get_ex_data SSL_CTX_get_ex_new_index SSL_CTX_new SSL_CTX_set_alpn_protos SSL_CTX_set_alpn_select_cb SSL_CTX_set_cert_store SSL_CTX_set_default_verify_paths SSL_CTX_set_ecdh_auto SSL_CTX_set_ex_data SSL_CTX_set_options SSL_CTX_set_read_ahead SSL_CTX_set_session_cache_mode SSL_CTX_set_tlsext_servername_callback SSL_CTX_set_verify SSL_CTX_use_certificate SSL_CTX_use_PrivateKey`.

Primary sources (fetched 2026-11-05): OpenSSL 3.5 migration guide <https://docs.openssl.org/3.5/man7/migration_guide/> ("Low Level APIs", "Functions that return an internal key should be treated as read only"); man pages <https://docs.openssl.org/3.5/man3/RSA_new/>, `RSA_sign`, `RSA_public_encrypt`, `RSA_size`, `RSA_print`, `RSA_generate_key`, `EVP_PKEY_set1_RSA` (each states "deprecated since OpenSSL 3.0"; same pages under `https://docs.openssl.org/3.5/man3/<name>/`), and `SSL_CTX_new` (<https://docs.openssl.org/3.5/man3/SSL_CTX_new/>: "All version-specific methods were deprecated in OpenSSL 1.1.0").

### Deprecated in OpenSSL 3.0 (need replacement before an OpenSSL 3 build can be warning-clean)

| Symbol | Call sites (file:line) | Role | Status (3.0+) | Replacement class | Ownership / error notes |
|---|---|---|---|---|---|
| `EVP_PKEY_get1_RSA` | `microstack/ILibCrypto.c:1103, 1128, 1456, 1474, 1497`; `meshcore/agentcore.c:3069, 3147`; `microscript/ILibDuktape_SHA256.c:370, 394, 396` | Extract an `RSA*` from `EVP_PKEY` to feed low-level RSA calls | Deprecated 3.0 | Operate on the `EVP_PKEY` directly with `EVP_PKEY_CTX`/`EVP_DigestSign*`/`EVP_PKEY_encrypt/decrypt` | **get1 returns a new reference the caller must free** (`RSA_free`). With a provider-held key it returns a read-only cached copy (migration guide). Call sites that never free: `ILibCrypto.c:1103` (`RSA_print_fp(stdout, EVP_PKEY_get1_RSA(...))` leaks the reference [observed]); `ILibDuktape_SHA256.c:394` (only under `OLDSSL`) passes `X509_get_pubkey(...)` (a new reference) straight into `EVP_PKEY_get1_RSA`, so the `EVP_PKEY` reference is never freed on that path [observed]; the non-`OLDSSL` path at `:396` uses `X509_get0_pubkey` and does not leak the `EVP_PKEY`. A replacement must not carry these over unchecked. NULL is not checked at any site before use [observed]. |
| `RSA_new` / `RSA_free` | `ILibCrypto.c:1138, 1142, 1151, 1457, 1461, 1505`; `agentcore.c:3076, 3164`; `ILibDuktape_SHA256.c:380, 383, 400` | Allocate/free `RSA` (key generation; release of get1 reference) | Deprecated 3.0 | Provider-aware keygen: `EVP_PKEY_Q_keygen` / `EVP_PKEY_CTX_new_from_name("RSA")` + `EVP_PKEY_keygen`; free `EVP_PKEY` | Ownership at `ILibCrypto.c:1148-1151`: `EVP_PKEY_assign_RSA` (also deprecated, not in the regex sweep) transfers ownership, then `rsa = NULL`. Keep this ownership transfer when replacing. |
| `RSA_generate_key_ex` | `ILibCrypto.c:1140` | Generate certificate key pair (`bits`, F4); error path calls `abort()` | Deprecated 3.0 | `EVP_PKEY_keygen` with `bits`/`e` params | Error propagation: current code aborts the process on failure; a replacement must preserve fail-closed behavior. Key generation is slower in 3.0+ (migration guide). Generated identity key format must stay RSA with the same size. |
| `RSA_size` | `ILibCrypto.c:1457-1462`; `ILibDuktape_SHA256.c:371` | Output buffer size | Deprecated 3.0 | `EVP_PKEY_get_size()` | **Existing bug [observed]:** `ILibCrypto.c:1461-1462` calls `RSA_free(rsa)` and then `RSA_size(rsa)` (use after free). The error path at `:1457` also frees `pkey` and `rsa` while `*encdata` was not allocated. Fix as part of migration, not in this spike. |
| `RSA_public_encrypt` | `ILibCrypto.c:1459` | OAEP encrypt with the node cert key | Deprecated 3.0 | `EVP_PKEY_encrypt_init` + `EVP_PKEY_CTX_set_rsa_padding(RSA_PKCS1_OAEP_PADDING)` + `EVP_PKEY_encrypt` | Padding must remain OAEP with SHA-1 defaults to stay wire compatible [inferred]. |
| `RSA_private_decrypt` | `ILibCrypto.c:1476` | OAEP decrypt | Deprecated 3.0 | `EVP_PKEY_decrypt_init` + `EVP_PKEY_decrypt` | Same padding/hash defaults; no NULL check on `rsa` or on the malloc result [observed]. |
| `RSA_sign` | `agentcore.c:3071`; `ILibDuktape_SHA256.c:375` | PKCS#1 v1.5 signature over a precomputed digest with `NID_sha384` / caller-supplied NID (agent auth to server, JS `RSA.sign`) | Deprecated 3.0 | `EVP_PKEY_sign_init` + `EVP_PKEY_CTX_set_rsa_padding(RSA_PKCS1_PADDING)` + `EVP_PKEY_CTX_set_signature_md` + `EVP_PKEY_sign` (digest already computed) | Signature bytes must be identical to preserve the agent↔server handshake (`agentcore.c:3071`). `RSA_sign` returns 1 on success; keep the check. Error from `ILibDuktape_SHA256.c:381` uses `ERR_get_error` string; keep the error propagation. |
| `RSA_verify` | `ILibCrypto.c:1500, 1502`; `agentcore.c:3148`; `ILibDuktape_SHA256.c:398` | Verify digest signatures (SHA-1 at `ILibCrypto.c:1500`, SHA-384 in auth) | Deprecated 3.0 | `EVP_PKEY_verify_init` + `EVP_PKEY_verify` | **SHA-1 verification** (`ILibCrypto.c:1500`) may be restricted in FIPS/security-level configurations: separate algorithm-availability question. |
| `RSA_print_fp` | `ILibCrypto.c:1103` (`:1102` is a commented-out copy) | Debug dump of key | Deprecated 3.0 | `EVP_PKEY_print_private_fp` | Debug helper only (`util_printcert_pk`); can be removed instead of ported [decision]. |

### Supported / not deprecated by this change (do not treat as migration work)

`SSL_CTX_new` (with `TLS_method()`, `DTLS_method()`) at `ILibDuktape_net.c:2637-2697`, `ILibWrapperWebRTC.c:452`; `SSL_CTX_free` (`ILibWebClient.c:543`, `ILibWebServer.c:213`, `ILibWrapperWebRTC.c:486`, `ILibDuktape_net.c:2615`); `SSL_CTX_set_verify`, `SSL_CTX_set_options`, `SSL_CTX_use_certificate`, `SSL_CTX_use_PrivateKey`, `SSL_CTX_add_extra_chain_cert`, `SSL_CTX_set_alpn_protos`, `SSL_CTX_set_alpn_select_cb`, `SSL_CTX_set_tlsext_servername_callback`, `SSL_CTX_set_session_cache_mode`, `SSL_CTX_set_read_ahead`, `SSL_CTX_set_cert_store`, `SSL_CTX_set_default_verify_paths`, `SSL_CTX_get_ex_new_index`, `SSL_CTX_set_ex_data`, `SSL_CTX_get_ex_data`. I did not find any of these listed as deprecated in 3.0 and I did not fetch every man page individually, so treat each as "not flagged by this inventory", to be confirmed by a compile with `-DOPENSSL_API_COMPAT`/deprecation warnings on. Ownership: `SSL_CTX_use_PrivateKey`/`use_certificate` take references (no transfer); `SSL_CTX_add_extra_chain_cert(ctx, X509_dup(...))` transfers ownership of the duplicate to the context on success (`ILibWebClient.c:3617`, `ILibWebServer.c:1005`); on failure the caller owns it (not checked [observed]).

### Deprecated earlier or otherwise worth a note

| Item | Site | Note |
|---|---|---|
| `SSLv23_client_method()` / `SSLv23_server_method()` | `ILibWebClient.c:3602`, `ILibWebServer.c:990` | Version-specific/legacy method names deprecated since 1.1.0 (`SSL_CTX_new` man page); in 1.1.x and later they are aliases to `TLS_method` family, so replace with `TLS_client_method()`/`TLS_server_method()`. |
| `DTLSv1_method()` | `ILibWrapperWebRTC.c:450` (only under `_MINCORE`) | Version-specific method, deprecated 1.1.0; DTLS 1.0 only. Needs a decision whether `_MINCORE` is still a target. |
| `SSL_MODE_*` flags passed to `SSL_CTX_set_options` | `ILibWebClient.c:3609`, `ILibWebServer.c:997`, `ILibDuktape_net.c:2638-2693` | `SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER`/`ENABLE_PARTIAL_WRITE` are `SSL_set_mode` flags, not options. Existing behavior [observed]; changing it alters TLS behavior, so leave as-is in any API migration. |
| `FIPS_mode()` / `FIPS_mode_set()` | `ILibCrypto.c:484-492` (under `-DFIPSMODE`) | **Removed** in OpenSSL 3.0; use `EVP_default_properties_enable_fips` / provider loading (migration guide). Outside the regex sweep but blocks `FIPS=1`. |
| `SSL_CTX_set_ecdh_auto` | `ILibWebRTC.c:6477`, `ILibWrapperWebRTC.c:453` | Commented out; comment text only. Not a call. |

### False positives (grouped)

- Windows crypto constants: `PROV_RSA_AES` (`meshcore/wincrypto-dualmode.cpp:43,692,694,827`), `BCRYPT_RSA_ALGORITHM` (`wincrypto.cpp:246,591,593`; `wincrypto-dualmode.cpp:263,265,679,681`) → matched `RSA_AES`, `RSA_ALGORITHM`.
- JavaScript binding names in `microscript/ILibDuktape_SHA256.c`: `ILibDuktape_RSA_Sign` (`:363`), `ILibDuktape_RSA_Verify` (`:386`), `ILibDuktape_RSA_PUSH` (`:403, 725`) → matched `RSA_Sign`, `RSA_Verify`, `RSA_PUSH`. They wrap `RSA_sign`/`RSA_verify` above.
- `RSA_F` (substring of `RSA_F4`, `ILibCrypto.c:1139`): `RSA_F4` is a macro for the public exponent 65537, not a function; it remains available but is only used with `RSA_generate_key_ex`.
- `RSA_PKCS` (substring of `RSA_PKCS1_OAEP_PADDING`, `ILibCrypto.c:1459, 1476`, and a commented `RSA_PKCS1_PADDING`, `:1498`): padding macro, kept for the EVP replacement (`EVP_PKEY_CTX_set_rsa_padding`).
- `RSA_SHA`: substring of the Windows CryptoAPI constant `szOID_RSA_SHA384RSA` (`meshcore/wincrypto.cpp:321,413,634`; `meshcore/wincrypto-dualmode.cpp:343,491,733`); not an OpenSSL call.

### Provider/FIPS and algorithm-availability questions (separate from API compilation)

1. After moving to EVP APIs, every digest/cipher fetch can fail if the provider is missing; callers must check return values (migration guide, "Providers and FIPS support"). `OpenSSL_add_all_*()` at `ILibCrypto.c:481-483` are no-ops under 1.1+/3.x; the default provider is auto-loaded.
2. Legacy algorithms (MD2, DES, RC4, …) are not in the default provider; need an inventory of any legacy cipher/digest use, none of which is in this sweep [not assessed].
3. FIPS: `-DFIPSMODE` code uses removed APIs; `FIPS=1` already forces `DYNAMICTLS=1`, i.e. host libraries. A future FIPS claim depends on a validated provider module version and operating-environment support, which this report does not assess; no change to certification claims is proposed.
4. Keys/certs on disk and on the wire (RSA identity key, X.509 certificate formats, PKCS#12 if used) must remain readable. Default PKCS#12 algorithms changed in 3.0 (migration guide).
5. Key generation is slower in 3.0 (Miller-Rabin 64 rounds, different method). Affects first-run latency on slow MIPS/ARM parts [inferred].
6. Deprecation warnings must not be silenced as the migration (`OPENSSL_SUPPRESS_DEPRECATED` and `-Wno-deprecated-declarations` are explicitly not the solution).

## Decision matrix

Sources (fetched 2026-11-05): <https://openssl-library.org/policies/releasestrat> (page "Last modified 07 May 2026"), GitHub releases API for `openssl/openssl` (published dates below), <https://docs.openssl.org/3.5/man7/migration_guide/>.

| Candidate | Exact version and source date | Upstream support end | Compiler/ABI floor | Provider/FIPS implications | License | Per-architecture feasibility | Decision |
|---|---|---|---|---|---|---|---|
| OpenSSL 3.0 LTS | 3.0.22 (GitHub release 2026-08-25) | Policy page: "Versions 3.0, 1.1.1 and 1.0.2 are no longer supported" (extended support only via <https://openssl-corporation.org/support>) | not assessed (3.x requires C99-ish toolchain; not verified per target) | Provider model; FIPS provider needs a separate validated module build | Apache-2.0 (migration guide) | Not assessed | **Rejected.** Upstream-unsupported: do not use as baseline. Comparison row only. |
| OpenSSL 3.5 LTS | **3.5.9** (GitHub release 2026-09-29) [observed latest 3.5.x at fetch time] | **2030-04-08** (policy page: "Version 3.5 will be supported until 2030-04-08 (LTS)") | Not assessed per toolchain. Floors for gcc 4.9/5.4/7.x/8.x musl and uclibc toolchains in the makefile were **not tested**. | Same provider model as 3.0. 3.5 FIPS provider validation status is not assessed; `fips=yes` property query is required for approved-only operation (migration guide, 3.1 note). | Apache-2.0 | Linux x86-64 expected feasible (host/Bootlin toolchain in CI) [inferred]; legacy toolchains unknown | **Recommended candidate, decision pending.** Not an approved pin: the maintainer must approve `3.5.x` and re-check the patch release at implementation time. |
| OpenSSL 4.0 / 4.1 | 4.0.3 (2026-09-29), 4.1.0 (2026-10-23) | 4.0: 2027-05-14; 4.1: 2027-11-23 (policy page) | not assessed | not assessed | Apache-2.0 | not assessed | **Rejected for this plan:** short non-LTS support (13 months), 4.x is a new major version (API/ABI breaks not reviewed here), and 4.1.0 lists open DTLS issues that matter to this agent's WebRTC/DTLS use. |

Binary size and performance of 3.5 static builds versus 1.1.1s are **unknown**; no benchmark was run and none is invented. The motivation is that OpenSSL 1.1.1 reached upstream end of life (policy page: no longer supported; EOL September 2023), not an exploitable vulnerability identified in this repository.

## Toolchains and CI

Observed configuration (not proof of recent green runs):

| Targets | Configured environment | Evidence |
|---|---|---|
| 5, 6, 19, 20 | `ubuntu-24.04` host GCC with Bootlin x86 glibc 2.24 sysroots (`CC=$SYSROOT_CC32/$SYSROOT_CC64`), `make clean` after each | `.github/workflows/linux-build.yml:13-49` |
| 33 | native musl selection (`MUSL_CC`), `make -s -j4 linux ARCHID=33` | `linux-build.yml:51`; `makefile:222-233` |
| 25, 26, 32 | Cross GCC with Bootlin glibc 2.24 sysroots (aarch64 and armv6 hf) | `linux-build.yml:67-104` |
| 16 | `macos-15-intel`, `make -j4 macos ARCHID=16` | `.github/workflows/mac-build.yml:28-34` |
| 29 | `macos-15`, `make -j4 macos ARCHID=29` | `mac-build.yml:13-19` |
| 30 | `ubuntu-24.04`, clang/lld with FreeBSD sysroot `-target x86_64-unknown-freebsd$FREEBSD_REL` | `.github/workflows/freebsd-build.yml:42-85` |
| 6 (CodeQL) | `make -j4 linux ARCHID=6` | `.github/workflows/codeql-analysis.yml:53` |
| Windows x64/x86/ARM64 | MSBuild Release, `MeshAgent-2022.sln` | `.github/workflows/windows-build.yml:16-26` |
| 7, 9, 13, 15, 18, 24, 27, 28, 35, 36, 37, 40, 41, 44, 45 | **No CI job.** Compiler paths are relative/absolute external toolchain paths (`makefile:200-214`): `../ToolChains/...`, `/home/dev/...`, `/opt/poky/...`, `../Galileo/...`. None was installed or invoked. | feasibility **unknown** |

Disposition per target (nothing is retired by this report; unknown ≠ drop):

| Group | ARCHIDs | Disposition |
|---|---|---|
| Pilot / CI-covered, modern host toolchain | 6, 20 (x86-64), 5, 19 (x86) | **Retain.** 6 is the pilot. |
| CI-covered cross/other OS | 25, 26, 32, 16, 29, 30, 33 | **Retain**, migrate after the pilot, one by one. |
| OpenWrt/musl SDK toolchains, no CI | 28, 36, 40, 41, 44, 45 | **Decision needed:** rebuild with OpenSSL 3.5 (needs the exact SDK), freeze on 1.1.1 with documented risk, or drop. 44 has no archive today. |
| Legacy toolchains, no CI | 7, 9, 13, 15, 18, 24, 27, 35, 37 | **Decision needed:** very old toolchains/OS targets (gcc 3.4.6/uclibc, Raspbian 7, Poky 1.6.1, Galileo, PogoPlug). 3.5 may not build; unknown. |

Compiler floor for OpenSSL 3.5 versus these compilers is unverified. Check by a dry configure on each SDK before committing to a pin.

## First PR: zlib-only refresh proposal

Proposal only. No file under `meshcore/zlib` was changed.

**Upstream:** zlib.net lists current release **1.4** (page fetched 2026-11-05): `zlib-1.4.tar.gz` SHA-256 `02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584` (also `.tar.xz` `4f11c512053d7bab8d9e9b89bde3575add3e4c50a383b42ef6cb837035fc5a7c`, zip `38bc7ed1c8ac3c870a159623deacf74a46c393ae1ad23f1dca1ed8e272deb058`). The same page lists in the 1.4 release notes a fixed `inflateGetDictionary()` over-write affecting 1.3.1/1.3.2, restored truncated-gzip detection, and `z_off_t` reverting to `long` (Windows apps built on 1.3.2 headers need recompile). The exact version to pin remains a **maintainer decision**; re-verify the checksum from the signed upstream release (or a pinned archive) at PR time. Known 1.2.11-era advisories (e.g. CVE-2018-25032, CVE-2022-37434) are from memory, not checked in this session [INFERENCE].

**Current vendored set**: `git ls-files meshcore/zlib` returned exactly 18 files, matching the plan (observed):

```text
README
adler32.c
deflate.c
deflate.h
gzguts.h
inffast.c
inffast.h
inffixed.h
inflate.c
inflate.h
inftrees.c
inftrees.h
trees.c
trees.h
zconf.h
zlib.h
zutil.c
zutil.h
```

`makefile:188` compiles seven of them with `microscript/ILibDuktape_CompressedStream.c` (`adler32.c deflate.c inffast.c inflate.c inftrees.c trees.c zutil.c`). Consumers: `microscript/ILibDuktape_CompressedStream.c:28` (`#include "meshcore/zlib/zlib.h"`); Visual Studio projects list `zlib.h` (`meshservice/*.vcxproj`, `meshconsole/*.vcxproj`). A second copy of the zlib 1.2.11 license banner is embedded in `microstack/ILibWebRTC.c:7626`. macOS and FreeBSD link lines also pass system `-lz` (`makefile:863,868`) even though sources are compiled in [observed]; which zlib wins at link time is **unverified** and should be checked by the PR author.

**Local patches:** A grep over the subset for Mesh/patch markers found none beyond ordinary upstream comments [observed]; a full diff against pristine 1.2.11 was **not performed**, so "no local patches" is unproven. The PR author must diff the vendored files against upstream `zlib-1.2.11` first and record any difference.

**Scope notes:** Do not promise that replacing only these 18 files suffices for 1.4: new upstream releases may add or rename internal files (e.g. `crc32.c`, `crc32.h`, `infback.c`, `compress.c`, `uncompr.c`, `gzclose.c`/`gzlib.c`/`gzread.c`/`gzwrite.c`); the real set for 1.4 must be derived from the tarball and `makefile:188` extended explicitly. Treat additions as a follow-up scope decision. `zconf.h` and `zlib.h` configuration (Windows/POSIX macros, `z_off_t`) must be reviewed against the `-D_FILE_OFFSET_BITS=64` build flags.

**PR shape:** one commit that only touches `meshcore/zlib/*`, `makefile:188` (if files are added), project files if needed and the PR template's "vendored dependencies" checklist item (`.github/PULL_REQUEST_TEMPLATE.md:29`). Commit message names upstream version, source URL and SHA-256. No OpenSSL or JPEG change in the same commit.

**Future tests (specified, not run):**
- zlib and raw-deflate round trip with the existing compressed-stream JS consumers (`ILibDuktape_CompressedStream.c`); interop with an independently produced `gzip`/`zlib` stream.
- Empty input, large input (> 2^32 bytes where feasible), incremental/streaming in small chunks.
- Malformed and **truncated** input must return an error and not crash (1.4 changes truncated-gzip detection).
- Sanitizer (ASan/UBSan) build on Linux x86-64 where supported.
- `make clean && make linux ARCHID=6` and CI for 5, 19, 20, 25, 26, 32, 33, 16, 29, 30; Windows x64/x86/ARM64 MSBuild CI.
- Compare binary size before/after (informational).

**Rollback:** `git revert` of the single zlib commit restores 1.2.11 completely (it is isolated by design). The commit must be revertable without touching OpenSSL or JPEG.

This is the lowest-risk first PR, not a risk-free one.

## Rollback and rollout

Proposed order [decision]:

1. Approve and land the standalone zlib refresh (above).
2. Resolve the OpenSSL policy: pin choice (3.5.x LTS is the only supported LTS found), disposition of each legacy ARCHID, and where ARCHID 44 and `make pi` really get OpenSSL.
3. Prepare one complete dependency/API unit: updated `openssl/include`, rebuilt `.a`/`.lib` files, and the RSA/FIPS code changes, on a single branch.
4. Pilot on Linux x86-64 (ARCHID 6, which also covers CodeQL) with a build that uses `-DOPENSSL_API_COMPAT`/deprecation warnings as errors, not suppressions.
5. Extend to the other CI-covered targets (5, 19, 20, 25, 26, 32, 33, 16, 29, 30, then Windows), then to legacy targets only after an explicit retain/rebuild/drop decision for each.

Acceptance criteria for every step: identity key and certificate formats remain readable and unchanged; agent↔server handshake and signatures stay byte-compatible; TLS/DTLS interoperability with existing servers and browsers is preserved (existing minimum-protocol options kept); no silent fallback to host libraries (the link must fail if an archive directory is missing; this likely needs a makefile guard, which is out of scope here).

Rollback: revert the **whole** unit (headers + archives + API changes) in one `git revert`. Reverting only headers, or restoring old headers against new archives (or the reverse), is not an acceptable rollback; it recreates the existing 1.1.1f-header/1.1.1s-archive mismatch. Do not retire any architecture silently: a drop requires an explicit maintainer decision. Archives are binary; rollout and rollback commits should state the tarball version and checksum of the OpenSSL source used, and the SHA-256 of each produced archive.

No OpenSSL archive rebuilding is authorized by plan 016.

## Unverified results and decisions

Unverified (not assessed, no evidence obtainable without a build or other platform):

- Actual linkage of any target binary (no build). `make pi` and ARCHID 44 may fall back to host libraries; not confirmed.
- Whether any archive is ABI-identical to the vendored 1.1.1f headers.
- `libssl.a` versions for `linux/mips24kc` and `macos/osx-arm-64` (no string).
- libjpeg-turbo archive versions (header 1.5.2, archive build trees 1.4.2 on ARM; x86/macOS unknown).
- Windows: no MSBuild run; the `.lib` versions come from `strings` only. ARM64 `.lib` is 1.1.1n versus 1.1.1s for x86/x64.
- macOS and FreeBSD builds were not run; CI green status was not checked (configuration only).
- Availability of every legacy cross-toolchain (no compiler was installed or invoked).
- OpenSSL 3.5 compiler floor and size/performance on each architecture; FIPS validation status of any 3.x provider.
- zlib local-patch diff; exact file set needed for zlib 1.4; which zlib is linked on macOS/FreeBSD where `-lz` is also passed.
- The `RSA_SHA` match location (not located).
- Dates for support from the OpenSSL policy page and GitHub releases API as fetched 2026-11-05. zlib 1.4 information is from the zlib.net home page fetched that day.
- No live agent/server test was run.

Needs maintainer decision:

1. Approve the OpenSSL track (3.5 LTS, exact patch release at implementation time).
2. Retain / rebuild / drop for ARCHIDs 7, 9, 13, 15, 18, 24, 27, 28, 35, 36, 37, 40, 41, 44, 45 (and the unused `arm2` directory).
3. Source of OpenSSL for ARCHID 44 and for `make pi`.
4. Whether `_MINCORE`/DTLS 1.0 (`DTLSv1_method`) and `-DFIPSMODE` stay supported.
5. zlib pin (1.4 per current upstream, or another) and whether libjpeg-turbo gets its own spike.
6. Existing defects found while reading (reported, not fixed): use-after-free of `rsa` at `microstack/ILibCrypto.c:1461-1462`; leaked `EVP_PKEY_get1_RSA` reference at `ILibCrypto.c:1103`; `PATH_RISKV64` typo at `makefile:430`; `makefile:312` uses `PATH_AARCH64_CORTEXA53` for ARCHID 35; `state.txt` says 1.1.1g everywhere while the archives report otherwise.
