#!/bin/sh
# What the build did to the programs: position independent, relocations done
# at start and then read-only, a stack that cannot run code. A toolchain or a
# change of flags that drops one fails here instead of going unseen.
# Arguments: the programs.
set -eu

[ "$#" -gt 0 ] || { echo "FAIL: no program given" >&2; exit 1; }
command -v readelf >/dev/null 2>&1 || { echo "skip: no readelf"; exit 77; }

for program in "$@"; do
	name=$(basename "$program")
	readelf -h "$program" | grep -q 'Type:.*DYN' || { echo "FAIL: $name is not position independent" >&2; exit 1; }
	readelf -lW "$program" | grep -q 'GNU_RELRO' || { echo "FAIL: $name has no read-only relocations (RELRO)" >&2; exit 1; }
	readelf -d "$program" | grep -q 'BIND_NOW\|Flags:.*NOW' || { echo "FAIL: $name binds lazily (no -z now)" >&2; exit 1; }
	if readelf -lW "$program" | grep 'GNU_STACK' | grep -q 'RWE'; then
		echo "FAIL: $name has an executable stack" >&2
		exit 1
	fi
done
echo "ok: $# program(s): PIE, full RELRO, no executable stack"
