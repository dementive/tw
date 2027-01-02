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
for file in "$bin/tw" "$bin/tw-view" "$bin/tw-term" "$bin/tw-lock" "$bin/tw-other" "$modules/view-raw.so"; do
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

# The PAM stack the lock screen asks: login, which includes another.
system=$tmp/system
mkdir -p "$system/etc/pam.d" "$system/usr/lib/pam.d" "$system/usr/lib/security"
cat >"$system/etc/pam.d/login" <<END
#%PAM-1.0
auth       requisite    pam_nologin.so
auth       include      system-auth
-auth      optional     pam_missing_but_optional.so
END
cat >"$system/usr/lib/pam.d/system-auth" <<END
auth  [success=1 default=bad]  pam_unix.so  try_first_pass
# auth required pam_commented_out.so
END
: >"$system/usr/lib/security/pam_nologin.so"
: >"$system/usr/lib/security/pam_unix.so"

check() { # [PATH [argument]]: runs it, leaving what it said in $tmp/out
	: >"$tmp/asked"
	status=0
	env -i PATH="${1:-$tmp/tools:$PATH}" TW_CHECK_ROOT="$tmp/system" /bin/sh "$bin/tw-check" ${2:-} \
		>"$tmp/out" 2>&1 || status=$?
}
said() { grep -q "$1" "$tmp/out"; }

check
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "it had something to say although nothing is broken"
grep -qx -- "-r $bin/tw" "$tmp/asked" || fail "tw was not asked about its symbols"
grep -qx -- "-r $bin/tw-term" "$tmp/asked" || fail "the terminal was skipped"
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

rm -f "$tmp/says/tw"

# The password check: a module the stack names that is gone, one that misses
# a library, an included service that is gone.
check "$tmp/tools:$PATH" pam
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "pam: it had something to say although the stack is whole"
mv "$system/usr/lib/security/pam_unix.so" "$tmp/away"
check
[ "$status" -eq 1 ] && said 'pam_unix.so, which is not there' && said 'DO NOT LOCK' ||
	fail "a PAM module that is gone was not reported"
! said 'pam_missing_but_optional' || fail "a module the stack may do without was reported"
! said 'meson setup' || fail "it advised building again, which mends no PAM"
check "$tmp/tools:$PATH" pam
[ "$status" -eq 1 ] && said 'pam_unix.so' || fail "pam alone did not fail"
mv "$tmp/away" "$system/usr/lib/security/pam_unix.so"
printf '\tlibcrypt.so.9 => not found\n' >"$tmp/says/pam_unix.so"
check
[ "$status" -eq 1 ] && said 'pam_unix.so misses a library' || fail "a module that cannot load was not reported"
rm "$tmp/says/pam_unix.so"
mv "$system/usr/lib/pam.d/system-auth" "$tmp/away"
check
[ "$status" -eq 1 ] && said 'system-auth is not there' || fail "an included service that is gone was not reported"
mv "$tmp/away" "$system/usr/lib/pam.d/system-auth"
grep -q 'pam_service\[\] = "login"' "$data/../apps/lock/config.h" && grep -qx 'service=login' "$data/tw-check" ||
	fail "tw-check does not ask about the service tw-lock asks"

# A stack includes the same service on every line, as the distribution's do:
# each service is read and each module asked about once. Asked afresh at each
# include, the real stack took a thousand questions and 15 seconds at login.
cp "$system/etc/pam.d/login" "$tmp/login.whole"
for kind in auth account session password; do
	echo "$kind include system-auth" >>"$system/etc/pam.d/login"
	echo "$kind required pam_unix.so" >>"$system/etc/pam.d/login"
done
echo "auth include login" >>"$system/etc/pam.d/login" # and one that loops
check "$tmp/tools:$PATH" pam
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "pam: a stack with includes repeated had something to say"
[ "$(grep -c 'pam_unix.so' "$tmp/asked")" = 1 ] || fail "a module the stack names often was asked about $(grep -c 'pam_unix.so' "$tmp/asked") times"
cp "$tmp/login.whole" "$system/etc/pam.d/login"

# No ldd to ask: nothing to say.
mkdir -p "$tmp/none"
for tool in dirname grep sed head; do
	ln -s "$(command -v $tool)" "$tmp/none/$tool"
done
check "$tmp/none"
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "it did not keep quiet with no ldd"

# The real ldd on a program that is whole.
cp /bin/true "$bin/tw"
rm -f "$tmp/says/tw"
check "$PATH"
[ "$status" -eq 0 ] && [ ! -s "$tmp/out" ] || fail "the real ldd had tw-check report a whole program"

echo "ok: tw-check quiet when all is found, naming a module, a lock screen and tw itself when not, and what to do"
