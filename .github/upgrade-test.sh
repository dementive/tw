#!/bin/sh
# The real thing, as no test on a developer's machine can have it: pacman runs
# tw's hooks, which build tw against the packages about to be installed on an
# overlay of the system. Run by CI as root in a throwaway Arch container, with
# tw installed; it changes the system's packages, so never run it anywhere else.
set -eu
[ -f /.dockerenv ] || { echo "only for a throwaway container" >&2; exit 2; }
work=$(mktemp -d /root/upgrade.XXXXXX)
cd "$work"
log=/var/log/tw-gate.log

fail() {
	echo "FAIL: $*" >&2
	[ -s out ] && sed 's/^/  pacman: /' out >&2
	[ -s "$log" ] && tail -n 150 "$log" | sed 's/^/  gate: /' >&2
	exit 1
}
# pacman_does <arguments...>: its status in $status, what it said in out.
pacman_does() {
	status=0
	pacman --noconfirm "$@" >out 2>&1 || status=$?
	sed 's/^/    /' out
}
said() { grep -q "$1" out; }
tried_and_installed() {
	[ "$status" -eq 0 ] || fail "$1: pacman failed"
	said 'tw stands up to it' || fail "$1: tw was not tried and found to stand up"
	said 'installed the tw that was built' || fail "$1: the rebuilt tw was not installed"
}
version() { pacman -Q libxkbcommon | cut -d' ' -f2; }
needs() { ldd /usr/local/bin/tw | grep -q "$1 => /"; }

[ -f /var/lib/tw/source/meson.build ] || fail "meson install kept no copy of the source"

echo "--- a package tw loads, installed again"
pacman_does -S libxkbcommon
tried_and_installed "installed again"
real=$(version)
package=$(ls /var/cache/pacman/pkg/libxkbcommon-"$real"-*.pkg.tar.zst)

echo "--- a package that is nothing to tw"
pacman_does -S tree
[ "$status" -eq 0 ] || fail "an unrelated package could not be installed"
! said 'trying this on tw' || fail "tw was tried for a package that is nothing to it"

# repackage <version>: the real libxkbcommon unpacked into ./p, to be changed
# and packed again by `pack <version>`.
repackage() {
	rm -rf p
	mkdir p
	bsdtar -xpf "$package" -C p
	rm -f p/.MTREE
	sed -i "s/^pkgver = .*/pkgver = $1/" p/.PKGINFO
}
pack() {
	(cd p && bsdtar --zstd -cf "../libxkbcommon-$1-x86_64.pkg.tar.zst" .PKGINFO .BUILDINFO usr)
}

echo "--- an upgrade that renames a library, as a new version of one does"
repackage 98-1
real_file=$(basename "$(readlink -f p/usr/lib/libxkbcommon.so.0)")
mv "p/usr/lib/$real_file" p/usr/lib/libxkbcommon.so.98.0.0
rm p/usr/lib/libxkbcommon.so.0 p/usr/lib/libxkbcommon.so
patchelf --set-soname libxkbcommon.so.98 p/usr/lib/libxkbcommon.so.98.0.0
ln -s libxkbcommon.so.98.0.0 p/usr/lib/libxkbcommon.so.98
ln -s libxkbcommon.so.98 p/usr/lib/libxkbcommon.so
pack 98-1
needs libxkbcommon.so.0 || fail "tw does not need the library before"
# libmpv, which tw-view plays video with, asks for the old name too, and one
# package alone does not rebuild it: that upgrade breaks video, which tw's
# tests find. (If mpv stops linking it, there is no such upgrade to try.)
if ldd /usr/lib/libmpv.so.2 | grep -q 'libxkbcommon\.so\.0'; then
	echo "--- one that leaves another library tw loads behind"
	pacman_does -U libxkbcommon-98-1-x86_64.pkg.tar.zst
	[ "$status" -ne 0 ] || fail "pacman went on with an upgrade that breaks video"
	said "break these of tw's tests" && said 'nothing on the system has changed' ||
		fail "it did not say why"
	[ "$(version)" = "$real" ] || fail "the package was changed all the same"
fi
# As a real rename comes, with all else rebuilt in the same transaction; here
# the old name stays for them.
ln -s libxkbcommon.so.98.0.0 p/usr/lib/libxkbcommon.so.0
sed -i 's/^pkgver = .*/pkgver = 98-2/' p/.PKGINFO
pack 98-2
pacman_does -U libxkbcommon-98-2-x86_64.pkg.tar.zst
tried_and_installed "a renamed library"
needs libxkbcommon.so.98 || fail "the installed tw was not built against the new name"
/usr/local/bin/tw-check || fail "something of tw cannot load after the upgrade"

echo "--- and back"
pacman_does -S libxkbcommon
tried_and_installed "going back"
needs libxkbcommon.so.0 || fail "the installed tw was not built against the old name again"

# headers <name> [<conflicts with>]: the headers of libxkbcommon as a package of
# their own, <name>-1-1-any.
headers() {
	rm -rf h
	mkdir h
	bsdtar -xpf "$package" -C h usr/include/xkbcommon
	printf 'pkgname = %s\npkgver = 1-1\narch = any\n' "$1" >h/.PKGINFO
	[ -z "${2:-}" ] || echo "conflict = $2" >>h/.PKGINFO
	(cd h && bsdtar --zstd -cf "../$1-1-1-any.pkg.tar.zst" .PKGINFO usr)
}

echo "--- files that move to another package"
repackage 97-1
rm -r p/usr/include/xkbcommon
pack 97-1
headers tw-test-headers
pacman_does -U libxkbcommon-97-1-x86_64.pkg.tar.zst tw-test-headers-1-1-any.pkg.tar.zst
tried_and_installed "files moved to another package"

echo "--- and that package replaced by one that conflicts with it"
# Only the hook for removals can say that it goes: it is in no repository.
repackage 97-2
rm -r p/usr/include/xkbcommon
pack 97-2
headers tw-test-headers-new tw-test-headers
status=0
yes | pacman -U libxkbcommon-97-2-x86_64.pkg.tar.zst tw-test-headers-new-1-1-any.pkg.tar.zst >out 2>&1 ||
	status=$?
sed 's/^/    /' out
tried_and_installed "a package replaced"
! pacman -Q tw-test-headers >/dev/null 2>&1 || fail "the package in conflict is still there"
pacman_does -Rdd tw-test-headers-new
pacman_does -S libxkbcommon
tried_and_installed "the files back where they were"

echo "--- an upgrade tw cannot be built against"
repackage 99-1
rm -r p/usr/include/xkbcommon
pack 99-1
inode=$(stat -c %i /usr/local/bin/tw)
pacman_does -U libxkbcommon-99-1-x86_64.pkg.tar.zst
[ "$status" -ne 0 ] || fail "pacman went on with an upgrade that breaks tw"
said 'no longer builds' && said 'nothing on the system has changed' || fail "it did not say why"
[ "$(version)" = "$real" ] || fail "the package was changed all the same"
[ -f /usr/include/xkbcommon/xkbcommon.h ] || fail "a file of the system's went with the copy"
[ "$(stat -c %i /usr/local/bin/tw)" = "$inode" ] || fail "tw was replaced"

echo "--- removing what tw loads"
pacman_does -Rdd libxkbcommon
[ "$status" -ne 0 ] || fail "pacman removed a library tw loads"
said 'cannot do without' || fail "it did not say why"
[ "$(version)" = "$real" ] || fail "the package was removed all the same"

echo "--- let through when asked"
/usr/local/libexec/tw-gate allow
pacman_does -U libxkbcommon-99-1-x86_64.pkg.tar.zst
[ "$status" -eq 0 ] && [ "$(version)" = 99-1 ] || fail "the allowed upgrade did not go through"
pacman_does -S libxkbcommon
tried_and_installed "mending it"

[ -z "$(ls -d /var/tmp/tw-gate.* 2>/dev/null)" ] || fail "a working directory was left behind"
echo "ok: pacman runs tw's hooks: a rename is built for and installed, a break is refused"
