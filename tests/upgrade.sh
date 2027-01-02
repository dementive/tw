#!/bin/sh
# data/tw-gate, which pacman runs to try a transaction on tw before making it,
# against a made-up install, stand-ins for pacman and ldd, real package files
# of a few bytes, and a stand-in for tw-gate-run that says what the test wants
# said of a build. What it cannot show: that tw-gate-run's view of the system
# and build work (CI runs pacman's hooks for real), or that pacman runs them.
# $1 = the data/ directory of the source tree.
set -eu
data=$1
here=$PWD
tmp=$(mktemp -d "$PWD/upgrade-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
prefix=$tmp/usr/local
gate=$prefix/libexec/tw-gate
state=$tmp/state
mkdir -p "$prefix/bin" "$prefix/libexec" "$tmp/tools" "$tmp/lib" "$tmp/cache" \
	"$tmp/scratch" "$tmp/root"
cp "$data/tw-gate" "$gate"
chmod +x "$gate"

fail() {
	echo "FAIL: $*" >&2
	[ -s "$tmp/out" ] && sed 's/^/  said: /' "$tmp/out" >&2
	[ -s "$tmp/runs" ] && sed 's/^/  runs: /' "$tmp/runs" >&2
	exit 1
}

# An installed program that loads libfoo (of package foo) and libold (old).
printf '\177ELF' >"$prefix/bin/tw"
printf '#!/bin/sh\n' >"$prefix/bin/tw-session"
for lib in libfoo.so.1 libold.so.1; do
	: >"$tmp/lib/$lib"
done
cat >"$tmp/tools/ldd" <<END
#!/bin/sh
echo "	libfoo.so.1 => $tmp/lib/libfoo.so.1 (0x0)"
echo "	libold.so.1 => $tmp/lib/libold.so.1 (0x0)"
END

# The package database: db/local/<name> the version installed, db/files/<name>
# its files, db/sync/<name> "version|file" in a repository, and db/sync/<repo>/<name>
# the same in one that does not come first.
db=$tmp/db
mkdir -p "$db/local" "$db/files" "$db/sync" "$db/backup"
cat >"$tmp/tools/pacman" <<END
#!/bin/sh
db='$db'
case \$1 in
-Qoq)
	shift
	for file; do
		case \$file in */libfoo.so.1) echo foo ;; */libold.so.1) echo old ;; esac
	done ;;
-Qlq) cat "\$db/files/\$2" ;;
-Q) [ -f "\$db/local/\$2" ] && echo "\$2 \$(cat "\$db/local/\$2")" ;;
-Qii)
	echo "Name            : \$2"
	[ ! -f "\$db/backup/\$2" ] || cat "\$db/backup/\$2"
	echo "Extended Data   : pkgtype=pkg" ;;
-Sddp)
	[ -f "\$db/sync/\$4" ] || { echo "error: target not found: \$4" >&2; exit 1; }
	echo "\${4##*/}|\$(cat "\$db/sync/\$4")" ;;
*) # a transaction: the hooks run, the one for removals first and only when
	# there are any, with their targets; pacman stands in "/" meanwhile, the
	# directory it was started in held open
	exec 7<.
	cd /
	[ ! -s '$tmp/removing' ] || '$gate' removing <'$tmp/removing'
	'$gate' pre <'$tmp/targets' ;;
esac
END
cat >"$tmp/tools/pacman-conf" <<END
#!/bin/sh
echo '$tmp/cache/'
END
# What a run says: says/<new|old>, a line each.
cat >"$tmp/tools/runner" <<END
#!/bin/sh
dir=\$1 source=\$2 options=\$3 view=\$4
shift 5
echo "\${dir##*/} view=\${view##*/} tests=\$*" >>'$tmp/runs'
[ -f "\$source/meson.build" ] || exit 1
if [ "\$view" != - ]; then
	rm -rf '$tmp/seen'
	cp -R "\$view" '$tmp/seen'
fi
cat "$tmp/says/\${dir##*/}" >"\$dir/result" 2>/dev/null
if grep -qx 'build ok' "\$dir/result"; then
	mkdir -p "\$dir/stage/usr/local/bin" "\$dir/stage/etc/pacman.d/hooks"
	echo rebuilt >"\$dir/stage/usr/local/bin/tw"
	chmod 755 "\$dir/stage/usr/local/bin/tw"
	echo hook >"\$dir/stage/etc/pacman.d/hooks/20-tw-gate.hook"
fi
true
END
chmod +x "$tmp/tools/ldd" "$tmp/tools/pacman" "$tmp/tools/pacman-conf" "$tmp/tools/runner"

# says <new|old> <line...>: what that run will say.
says() {
	mkdir -p "$tmp/says"
	name=$1
	shift
	: >"$tmp/says/$name"
	for line; do
		echo "$line" >>"$tmp/says/$name"
	done
}
good() { says new 'build ok' 'tests ok'; says old; }

# installed <package> <version> <file...>
installed() {
	name=$1
	echo "$2" >"$db/local/$name"
	shift 2
	printf '%s\n' /usr/ /usr/lib/ "$@" >"$db/files/$name"
}
# offered <package> <version> [<file...>]: in a repository, its file cached.
offered() {
	name=$1 version=$2
	shift 2
	file=$name-$version-x86_64.pkg.tar.zst
	echo "$version|$file" >"$db/sync/$name"
	rm -rf "$tmp/package"
	mkdir -p "$tmp/package"
	printf 'pkgname = %s\npkgver = %s\n' "$name" "$version" >"$tmp/package/.PKGINFO"
	for path; do
		mkdir -p "$tmp/package$(dirname "$path")"
		echo "$version" >"$tmp/package$path"
	done
	(cd "$tmp/package" && bsdtar --zstd -cf "$tmp/cache/$file" .PKGINFO $([ $# -gt 0 ] && echo usr))
}
installed foo 1-1 /usr/lib/libfoo.so.1 /usr/include/foo.h /usr/lib/libfoo.so
installed old 3-1 /usr/lib/libold.so.1
installed ffmpeg 9-1 /usr/bin/ffmpeg
installed gcc 16-1 /usr/bin/gcc
installed cowsay 1-1 /usr/bin/cowsay

# gate_run <command...>: leaves what was said in $tmp/out.
gate_run() {
	: >"$tmp/runs"
	status=0
	env -i PATH="$tmp/tools:$PATH" TW_GATE_STATE="$state" TW_GATE_LOG="$tmp/log" \
		TW_GATE_ROOT="$tmp/root" TW_GATE_RUN="$tmp/tools/runner" \
		TW_GATE_TMP="$tmp/scratch" "$@" >"$tmp/out" 2>&1 || status=$?
}
# transaction <how pacman was run> <target...>: those in $removes are removed
# by it.
removes=
transaction() {
	how=$1
	shift
	printf '%s\n' "$@" >"$tmp/targets"
	: >"$tmp/removing"
	# shellcheck disable=SC2086 # names, a line each
	[ -z "$removes" ] || printf '%s\n' $removes >"$tmp/removing"
	# shellcheck disable=SC2086 # pacman's arguments
	gate_run "$tmp/tools/pacman" $how
	removes=
}
said() { grep -q "$1" "$tmp/out"; }
ran() { grep -qx "$1" "$tmp/runs"; }
passed() { [ "$status" -eq 0 ] || fail "$1: pacman was stopped"; }
stopped() { [ "$status" -ne 0 ] || fail "$1: pacman was let through"; }
untouched() { [ ! -s "$tmp/runs" ] || fail "$1: tw was tried"; }
nothing_left() {
	[ -z "$(ls "$tmp/scratch")" ] || fail "$1: the working directory was left behind"
}

offered foo 2-1 /usr/lib/libfoo.so.2 /usr/include/foo.h /usr/lib/libfoo.so
offered cowsay 2-1 /usr/bin/cowsay

# --- Before a copy of the source is kept ----------------------------------------
good
transaction -Syu foo
passed "with no source kept"
untouched "with no source kept"
said 'no copy' || fail "it did not say why nothing was tried"

# --- Keeping the source ----------------------------------------------------------
src=$tmp/tree
mkdir -p "$src/apps" "$src/data" "$src/protocols" "$src/src" "$src/tests" \
	"$src/subprojects/wlroots/.git" "$src/subprojects/packagefiles" "$src/.git" "$src/build"
echo project >"$src/meson.build"
: >"$src/meson.options"
: >"$src/LICENSE"
echo code >"$src/src/main.c"
echo secret >"$src/subprojects/wlroots/.git/config"
: >"$src/subprojects/wlroots/meson.build"
: >"$src/subprojects/wlroots.wrap"
mkdir "$src/subprojects/libvterm-0.3.3"
: >"$src/subprojects/libvterm-0.3.3/meson.build"
: >"$src/build/leftover"
chmod 600 "$src/src/main.c"
mkdir -p "$src/build/meson-private"
printf '[options]\nbuildtype = release\nb_lto = true\n\n[properties]\n\n' >"$src/build/meson-private/cmd_line.txt"
gate_run "$gate" source "$src" "$src/build"
passed "keeping the source"
[ "$(cat "$state/source/src/main.c")" = code ] || fail "the source was not copied"
[ -f "$state/source/subprojects/wlroots/meson.build" ] || fail "the subprojects were not copied"
[ -f "$state/source/subprojects/libvterm-0.3.3/meson.build" ] || fail "the terminal library was not copied"
[ ! -e "$state/source/subprojects/wlroots/.git" ] && [ ! -e "$state/source/.git" ] &&
	[ ! -e "$state/source/build" ] || fail "history or a build was copied along"
[ -z "$(find "$state/source" -type f ! -perm -004)" ] || fail "nobody cannot read the copy"
[ "$(cat "$state/options")" = "$(printf -- '-Dbuildtype=release\n-Db_lto=true')" ] ||
	fail "the build's options were not kept: $(cat "$state/options")"
# Again, without a build directory: the options stay.
gate_run "$gate" source "$src"
passed "keeping the source again"
grep -qx -- -Db_lto=true "$state/options" || fail "the options were lost"
gate_run "$gate" source "$tmp/lib"
stopped "a directory that is not tw's source"
[ -f "$state/source/meson.build" ] || fail "a bad source replaced the good one"

# --- What is tried, and what is not ---------------------------------------------
transaction -Syu cowsay
passed "a package that is nothing to tw"
untouched "a package that is nothing to tw"

# --- An upgrade that tw stands up to ---------------------------------------------
good
transaction -Syu cowsay foo
passed "a good upgrade"
ran 'new view=view tests=' || fail "tw was not tried against the new packages"
! grep -q '^old' "$tmp/runs" || fail "it was tried without them too, with nothing wrong"
grep -qx "$tmp/cache/foo-2-1-x86_64.pkg.tar.zst" "$tmp/seen/packages" &&
	grep -q cowsay "$tmp/seen/packages" || fail "not every new package is in the view"
[ "$(cat "$tmp/seen/gone")" = /usr/lib/libfoo.so.1 ] ||
	fail "what goes away in the view is wrong: $(cat "$tmp/seen/gone")"
[ -f "$state/staged/usr/local/bin/tw" ] || fail "the tw that passed was not kept"
[ ! -s "$tmp/seen/keep" ] || fail "something was to be kept with nothing changed by hand"
[ ! -e "$tmp/root/usr" ] || fail "it was installed before the upgrade"
nothing_left "a good upgrade"
mkdir -p "$tmp/root/usr/local/bin"
echo before >"$tmp/root/usr/local/bin/tw"
gate_run "$gate" post
passed "after the upgrade"
[ "$(cat "$tmp/root/usr/local/bin/tw")" = rebuilt ] || fail "the tw that was tried was not installed"
[ -x "$tmp/root/usr/local/bin/tw" ] || fail "it cannot be run"
[ -f "$tmp/root/etc/pacman.d/hooks/20-tw-gate.hook" ] || fail "not all of it was installed"
[ ! -e "$state/staged" ] || fail "what was installed was kept to be installed again"
gate_run "$gate" post
passed "after a transaction that was not tried"
[ ! -s "$tmp/out" ] || fail "it had something to say with nothing to do"

# A file that cannot be written whole (a full disk; here a limit on the size of
# a file) leaves the old one as it was, and what was tried is kept.
mkdir -p "$state/staged/usr/local/bin"
head -c 100000 /dev/zero >"$state/staged/usr/local/bin/tw"
gate_run sh -c 'trap "" XFSZ; ulimit -f 16; exec "$0" post' "$gate"
stopped "a tw that could not be written"
[ "$(cat "$tmp/root/usr/local/bin/tw")" = rebuilt ] || fail "the old tw did not survive a failed install"
[ ! -e "$tmp/root/usr/local/bin/tw.tw-new" ] || fail "part of the new tw was left behind"
! said 'installed the tw' || fail "it said the new tw was installed"
gate_run "$gate" post
passed "installing once there is room"
[ "$(wc -c <"$tmp/root/usr/local/bin/tw")" -eq 100000 ] || fail "what had been kept was not installed"

# Configuration changed by hand is not replaced in the view.
printf 'Backup Files    : /etc/foo.conf [modified]\n                  /etc/foo.d/new [unmodified]\n                  /etc/foo.d/mine [modified]\n' >"$db/backup/foo"
good
transaction -Syu foo
[ "$(cat "$tmp/seen/keep")" = "$(printf '/etc/foo.conf\n/etc/foo.d/mine')" ] ||
	fail "what was changed by hand is not what is kept: $(cat "$tmp/seen/keep")"
rm "$db/backup/foo"

# A password check the new packages break stops pacman, whatever is built.
cat >"$prefix/bin/tw-check" <<END
#!/bin/sh
[ ! -e '$tmp/pam-broken-already' ]
END
chmod +x "$prefix/bin/tw-check"
says new 'pam no' 'build ok' 'tests ok'
transaction -Syu foo
stopped "a password check the upgrade breaks"
said 'could not check your password' || fail "it did not say that unlocking would fail"
: >"$tmp/pam-broken-already"
transaction -Syu foo
passed "a password check broken as things are"
rm "$tmp/pam-broken-already" "$prefix/bin/tw-check"

# --- Packages that go ------------------------------------------------------------
# One replaced: in the transaction, in no repository.
good
removes=old
transaction -Syu foo old
passed "a replaced package"
grep -qx /usr/lib/libold.so.1 "$tmp/seen/gone" || fail "the files of a package on its way out stay in the view"
! grep -qx /usr/lib/ "$tmp/seen/gone" || fail "a directory was to be removed"
[ ! -e "$state/removing" ] || fail "the names of the removed were left for the next transaction"
# One in a conflict, still in a repository: as installed, or newer there and
# so not downloaded.
for version in 3-1 4-1; do
	offered old "$version" /usr/lib/libold.so.1
	[ "$version" = 3-1 ] || mv "$tmp/cache/old-$version-x86_64.pkg.tar.zst" "$tmp/away"
	removes=old
	transaction '-S foo' foo old
	passed "a package removed for a conflict, $version in the repository"
	grep -qx /usr/lib/libold.so.1 "$tmp/seen/gone" && ! grep -q old- "$tmp/seen/packages" ||
		fail "a package removed for a conflict stays in the view"
done
rm "$tmp/away"
# The same version, not asked for by name and not removed: installed again, as
# every member of a group is.
offered old 3-1 /usr/lib/libold.so.1
transaction '-S group' old
! grep -qx /usr/lib/libold.so.1 "$tmp/seen/gone" && grep -q old-3-1 "$tmp/seen/packages" ||
	fail "a package installed again was taken for one removed"
# What a transaction with nothing to try it with removes is forgotten.
mv "$state/source" "$tmp/kept-source"
removes=old
transaction -Syu foo old
passed "a removal with no source kept"
[ ! -e "$state/removing" ] || fail "the removal was remembered"
mv "$tmp/kept-source" "$state/source"
rm "$db/sync/old"

# One asked for from a repository that does not come first is that one.
mkdir -p "$db/sync/extra"
offered foo 2-9 /usr/lib/libfoo.so.2
mv "$db/sync/foo" "$db/sync/extra/foo"
offered foo 2-1 /usr/lib/libfoo.so.2 /usr/include/foo.h /usr/lib/libfoo.so
transaction '-S extra/foo' foo
passed "a package asked for from another repository"
[ "$(cat "$tmp/seen/packages")" = "$tmp/cache/foo-2-9-x86_64.pkg.tar.zst" ] ||
	fail "the other repository's package is not what was tried: $(cat "$tmp/seen/packages")"

# Removing by hand: no build, a plain answer.
transaction -Rns old
stopped "removing a library tw loads"
untouched "a removal"
said 'cannot do without.* old' || fail "it did not name what tw needs"
transaction -R gcc
stopped "removing what tw is built with"
transaction -Rs cowsay
passed "removing what is nothing to tw"
transaction -R ffmpeg
passed "removing what only a feature uses"
untouched "removing what only a feature uses"

# A package file installed by hand.
offered foo 3-1 /usr/lib/libfoo.so.3
cp "$tmp/cache/foo-3-1-x86_64.pkg.tar.zst" "$tmp/foo-3-1-x86_64.pkg.tar.zst"
offered foo 2-1 /usr/lib/libfoo.so.2 /usr/include/foo.h /usr/lib/libfoo.so
good
transaction "-U $tmp/foo-3-1-x86_64.pkg.tar.zst" foo
passed "pacman -U"
[ "$(cat "$tmp/seen/packages")" = "$tmp/foo-3-1-x86_64.pkg.tar.zst" ] ||
	fail "the file given to -U is not what was tried: $(cat "$tmp/seen/packages")"
grep -qx /usr/include/foo.h "$tmp/seen/gone" || fail "-U: what goes away is wrong"
# Named from where pacman was started, as one is.
mkdir -p "$tmp/downloads"
cp "$tmp/foo-3-1-x86_64.pkg.tar.zst" "$tmp/downloads/"
cd "$tmp/downloads"
transaction "-U foo-3-1-x86_64.pkg.tar.zst" foo
cd "$here"
passed "pacman -U with a file named from its directory"
[ "$(cat "$tmp/seen/packages")" = "$tmp/downloads/foo-3-1-x86_64.pkg.tar.zst" ] ||
	fail "the file was not found: $(cat "$tmp/seen/packages")"

# --- An upgrade that breaks tw ---------------------------------------------------
says new 'build failed'
says old 'build ok'
transaction -Syu foo
stopped "tw no longer builds"
ran 'old view=- tests=none' || fail "it did not ask whether tw builds without the upgrade"
said 'no longer builds' && said 'nothing on the system has changed' || fail "it did not say what happened"
said 'tw-gate allow' && said 'tw-gate source' || fail "it did not say what to do"
[ ! -e "$state/staged" ] || fail "something was kept to be installed"
nothing_left "a refused upgrade"

# It does not build either way: only whether the installed one still loads.
says old 'build failed'
transaction -Syu foo
passed "tw cannot be built anyway"
said 'with or without' || fail "it did not warn that tw cannot be built"
[ ! -e "$state/staged" ] || fail "nothing was built, yet something is to be installed"
says new 'loads no' 'build failed'
transaction -Syu foo
stopped "the installed tw cannot load either"

# A test fails because of the upgrade.
says new 'build ok' 'failed tw:files' 'failed tw:view' 'tests ok'
says old 'build ok' 'failed tw:view' 'tests ok'
transaction -Syu foo
stopped "a test the upgrade breaks"
ran 'old view=- tests=tw:files tw:view' || fail "the failed tests were not tried without the upgrade"
said 'break these of tw.s tests: tw:files,' || fail "it did not name the test the upgrade breaks"
# Tests that fail anyway are not the upgrade's doing.
says new 'build ok' 'failed tw:view' 'tests ok'
transaction -Syu foo
passed "a test that fails anyway"
said 'not to blame' || fail "it did not say that a test fails anyway"
[ -f "$state/staged/usr/local/bin/tw" ] || fail "the rebuilt tw was not kept"
says new 'build ok' 'flaky tw:idle' 'tests ok'
transaction -Syu foo
passed "a test that passes the second time"
said 'tw:idle' || fail "a flaky test went unmentioned"

# --- Trying that does not come to an end ------------------------------------------
says new
transaction -Syu foo
stopped "a run that said nothing"
says new 'build ok'
transaction -Syu foo
stopped "tests that never finished"
says new 'view failed'
transaction -Syu foo
stopped "no view of the system"
says new 'build failed'
says old
transaction -Syu foo
stopped "a second run that said nothing"
good
mv "$tmp/cache/foo-2-1-x86_64.pkg.tar.zst" "$tmp/away"
transaction -Syu foo
stopped "a new package that is not in the cache"
mv "$tmp/away" "$tmp/cache/foo-2-1-x86_64.pkg.tar.zst"

# A tw that was built and could not be kept whole (a full disk; here an mv that
# has none left) stops the upgrade, and is not installed in part.
good
cat >"$tmp/tools/mv" <<END
#!/bin/sh
case \$2 in
*/staged.new) mkdir -p "\$2/usr"; echo "mv: No space left on device" >&2; exit 1 ;;
esac
PATH=/usr/bin:/bin
exec mv "\$@"
END
chmod +x "$tmp/tools/mv"
transaction -Syu foo
stopped "a new tw that could not be kept"
[ ! -e "$state/staged" ] && [ ! -e "$state/staged.new" ] || fail "part of it was kept"
rm "$tmp/tools/mv"

# --- Ctrl-C while tw is being tried ----------------------------------------------
# The terminal sends it to pacman's whole process group, the gate and all it
# runs: none may have left that group, or the gate waits for it to end.
cat >"$tmp/tools/slow-runner" <<END
#!/bin/sh
: >'$tmp/trying'
exec sleep 60
END
chmod +x "$tmp/tools/slow-runner"
good
echo foo >"$tmp/targets"
status=0
env -i PATH="$tmp/tools:$PATH" TW_GATE_STATE="$state" TW_GATE_LOG="$tmp/log" \
	TW_GATE_RUN="$tmp/tools/slow-runner" TW_GATE_TMP="$tmp/scratch" \
	python3 -I -c '
import os, signal, subprocess, sys, time
# A group of its own, and SIGINT as a terminal program has it.
gate = subprocess.Popen(["sh", sys.argv[1], "-Syu"], start_new_session=True,
    preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
try:
    for _ in range(400):
        if os.path.exists(sys.argv[2]):
            break
        time.sleep(0.05)
    else:
        sys.exit("the runner was not started")
    time.sleep(0.2)
    os.killpg(gate.pid, signal.SIGINT)
    code = gate.wait(30)
    sys.exit(0 if code == 130 else "the gate ended with %d" % code)
finally:
    try:
        os.killpg(gate.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
' "$tmp/tools/pacman" "$tmp/trying" <"$tmp/targets" >"$tmp/out" 2>&1 || status=$?
[ "$status" -eq 0 ] || fail "Ctrl-C did not end the trial"
nothing_left "an interrupted trial"

# --- Letting one through ----------------------------------------------------------
says new 'build failed'
says old 'build ok'
gate_run "$gate" allow
passed "allow"
transaction -Syu foo
passed "the upgrade that was allowed"
untouched "the upgrade that was allowed"
transaction -Syu foo
stopped "the upgrade after it"
nothing_left "at the end"

# --- No source kept -----------------------------------------------------------------
gate_run "$gate" forget
passed "forgetting the source"
[ ! -e "$state/source" ] || fail "the source was not forgotten"
says new 'build failed'
transaction -Syu foo
passed "an upgrade with no source to try it on"
