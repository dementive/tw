#!/bin/sh
# data/tw-check, which pacman and tw-session run to say which of tw's programs
# have lost a library, against a made-up install and a stand-in ldd. What it
# cannot show: that pacman runs the hook.
# $1 = the data/ directory of the source tree.
set -eu
data=$1
tmp=$(mktemp -d "$PWD/check-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
prefix=$tmp/usr/local
bin=$prefix/bin
modules=$prefix/lib/tw/view
mkdir -p "$bin" "$modules" "$tmp/tools" "$tmp/says"

fail() {
	echo "FAIL: $*" >&2
	[ -s "$tmp/out" ] && sed 's/^/  said: /' "$tmp/out" >&2
	exit 1
}

cp "$data/tw-check" "$bin/tw-check"
for file in "$bin/tw" "$bin/tw-view" "$bin/tw-lock" "$bin/tw-other" "$modules/view-raw.so"; do
	: >"$file"
done
# ldd says what $tmp/says/<name> holds of a file, and notes how it was asked.
cat >"$tmp/tools/ldd" <<END
#!/bin/sh
echo "\$*" >>'$tmp/asked'
for file; do :; done
echo "	libc.so.6 => /usr/lib/libc.so.6 (0x0)"
cat "$tmp/says/\${file##*/}" 2>/dev/null
true
END
chmod +x "$tmp/tools/ldd"

check() { # [PATH]: runs it, leaving what it said in $tmp/out
	: >"$tmp/asked"
	status=0
	env -i PATH="${1:-$tmp/tools:$PATH}" /bin/sh "$bin/tw-check" >"$tmp/out" 2>&1 || status=$?
}
said() { grep -q "$1" "$tmp/out"; }

check
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "it had something to say although nothing is broken"
grep -qx -- "-r $bin/tw" "$tmp/asked" || fail "tw was not asked about its symbols"
grep -q "view-raw.so" "$tmp/asked" || fail "the modules were not looked at"
! grep -q -- "-r .*view-raw" "$tmp/asked" || fail "a module was asked about symbols it takes from tw-view"
! grep -q tw-other "$tmp/asked" || fail "it looked at a program that is not tw's"

# One format's library moved on.
printf '\tlibraw.so.23 => not found\n' >"$tmp/says/view-raw.so"
check
[ "$status" -eq 1 ] || fail "a missing library did not fail it ($status)"
said 'view-raw.so' && said 'libraw.so.23 => not found' || fail "it did not name the module and its library"
said 'meson setup --wipe build-release' || fail "it did not say how to build again"
! said 'DO NOT LOCK' && ! said 'text console' || fail "it warned of more than was broken"

# The lock screen.
rm "$tmp/says/view-raw.so"
echo "$bin/tw-lock: /usr/lib/libpam.so.0: version \`LIBPAM_9' not found (required by $bin/tw-lock)" >"$tmp/says/tw-lock"
check
[ "$status" -eq 1 ] && said "LIBPAM_9" || fail "a library too old was not reported"
said 'DO NOT LOCK' || fail "it did not warn off locking with a lock screen that cannot start"
! said 'tw itself' || fail "it took tw-lock for tw"

# tw itself, by a symbol a library no longer has.
rm "$tmp/says/tw-lock"
printf 'undefined symbol: wl_gone\t(%s)\n' "$bin/tw" >"$tmp/says/tw"
check
[ "$status" -eq 1 ] && said 'wl_gone' || fail "a symbol gone from a library was not reported"
said 'tw itself cannot start' || fail "it did not say that tw cannot start"
! said 'DO NOT LOCK' || fail "it took tw for tw-lock"

# No ldd to ask: nothing to say.
mkdir -p "$tmp/none"
for tool in dirname grep sed head; do
	ln -s "$(command -v $tool)" "$tmp/none/$tool"
done
check "$tmp/none"
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "it did not keep quiet with no ldd"

# The real ldd on a program that is whole.
cp /bin/true "$bin/tw"
rm "$tmp/says/tw"
check "$PATH"
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "the real ldd had tw-check report a whole program"

echo "ok: tw-check quiet when all is found, naming a module, a lock screen and tw itself when not, and what to do"
