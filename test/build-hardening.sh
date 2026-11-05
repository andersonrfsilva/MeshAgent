#!/bin/sh
# Post-build ELF hardening check: sh test/build-hardening.sh <binary>
# Asserts full RELRO, immediate binding, non-executable stack and stack-protector use.
# PIE is intentionally not checked (deferred, see readme.md).
export LC_ALL=C
bin="$1"
fail=0

[ -n "$bin" ] || { echo "usage: $0 <elf-binary>" >&2; exit 2; }
[ -f "$bin" ] || { echo "build-hardening: file not found: $bin" >&2; exit 2; }
command -v readelf >/dev/null 2>&1 || { echo "build-hardening: readelf not found" >&2; exit 2; }

check() {
	if [ "$2" = ok ]; then echo "PASS: $1"; else echo "FAIL: $1" >&2; fail=1; fi
}

phdrs=$(readelf -lW "$bin") || { echo "build-hardening: readelf failed on $bin" >&2; exit 2; }
dyn=$(readelf -dW "$bin")
syms=$(readelf -sW "$bin")

if echo "$phdrs" | grep -q 'GNU_RELRO'; then r=ok; else r=no; fi
check "GNU_RELRO present" $r

if echo "$dyn" | grep -Eq 'BIND_NOW|FLAGS.*NOW'; then r=ok; else r=no; fi
check "immediate binding (BIND_NOW/NOW)" $r

# GNU_STACK flags column must be RW and never contain E
if echo "$phdrs" | awk '/GNU_STACK/ { ok = ($(NF-1) == "RW") } END { exit !ok }'; then r=ok; else r=no; fi
check "GNU_STACK is RW (non-executable)" $r

if echo "$syms" | grep -q '__stack_chk_fail'; then r=ok; else r=no; fi
check "__stack_chk_fail referenced (stack protector)" $r

exit $fail
