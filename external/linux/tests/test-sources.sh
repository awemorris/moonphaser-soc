#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Tries tools/check-external.sh, sources.sh and the Makefile on a repository
# made for the test, with small repositories in place of the real submodules.
# No network is used.
#
#     test-sources.sh DIR    works in a new directory below DIR, and leaves it
set -u
unset MAKEFLAGS MFLAGS MAKELEVEL GIT_DIR GIT_WORK_TREE OUT OFFLINE LIB_RTL_DIR
here=$(cd "$(dirname -- "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)

[ $# -eq 1 ] || { echo "usage: test-sources.sh DIR" >&2; exit 1; }
mkdir -p "$1" || exit 1
work=$(mktemp -d "$(cd "$1" && pwd -P)/sources.XXXXXX") || exit 1

cat > "$work/gitconfig" <<CONFIG
[user]
	name = test
	email = test@localhost
[init]
	defaultBranch = main
[protocol "file"]
	allow = always
CONFIG
GIT_CONFIG_GLOBAL=$work/gitconfig
GIT_CONFIG_NOSYSTEM=1
export GIT_CONFIG_GLOBAL GIT_CONFIG_NOSYSTEM

checks=0
fail() {
	echo "test-sources: FAIL: $*" >&2
	echo "test-sources: the last output:" >&2
	cat "$work/log" >&2
	echo "test-sources: the files are in $work" >&2
	exit 1
}
ok() {
	checks=$((checks + 1))
}
# run NAME COMMAND...: the command must succeed.
run() {
	what=$1
	shift
	"$@" > "$work/log" 2>&1 || fail "$what"
	ok
}
# refuse NAME TEXT COMMAND...: the command must fail and print TEXT.
refuse() {
	what=$1
	text=$2
	shift 2
	if "$@" > "$work/log" 2>&1; then
		fail "$what: it succeeded"
	fi
	grep -qF -- "$text" "$work/log" || fail "$what: no '$text' in the output"
	ok
}
# is NAME GOT WANTED
is() {
	[ "$2" = "$3" ] || fail "$1: '$2', not '$3'"
	ok
}
setup() {
	"$@" > "$work/log" 2>&1 || fail "setting up: $*"
}
upstream() {
	setup git init -q "$work/up/$1"
	mkdir -p "$(dirname -- "$work/up/$1/$2")"
	printf 'one\ntwo\nthree\n' > "$work/up/$1/$2"
	setup git -C "$work/up/$1" add -A
	setup git -C "$work/up/$1" commit -q -m first
}

: > "$work/log"
upstream sukuna-risc rtl/mpu-ultrascale+/lib/a.v
upstream zedBSD src/a.c
upstream linux file
upstream busybox file
upstream musl file
# An annotated tag and two that are not.
setup git -C "$work/up/linux" tag -a -m v1 v1
setup git -C "$work/up/busybox" tag v1
setup git -C "$work/up/musl" tag v1

super=$work/super
setup git init -q "$super"
mkdir -p "$super/tools" "$super/external/linux/linux-patches" "$super/external/linux/busybox-patches" "$super/lib"
cp "$top/tools/check-external.sh" "$super/tools/"
cp "$here/../Makefile" "$here/../sources.sh" "$super/external/linux/"
echo patches > "$super/external/linux/linux-patches/README.md"
echo patches > "$super/external/linux/busybox-patches/README.md"
cp "$work/up/sukuna-risc/rtl/mpu-ultrascale+/lib/a.v" "$super/lib/"
echo '/build/' > "$super/.gitignore"
for path in sukuna-risc zedBSD linux/linux linux/busybox linux/musl; do
	name=${path##*/}
	setup git -C "$super" submodule add -q "file://$work/up/$name" "external/$path"
done
for name in linux busybox musl; do
	key=submodule.external/linux/$name
	setup git config -f "$super/.gitmodules" "$key.shallow" true
	setup git config -f "$super/.gitmodules" "$key.update" none
done
setup git -C "$super" add -A
setup git -C "$super" commit -q -m first

# A clone takes none of the optional submodules.
clone=$work/clone
run "clone" git clone -q --recurse-submodules --shallow-submodules "file://$super" "$clone"
for name in linux busybox musl; do
	[ ! -e "$clone/external/linux/$name/.git" ] || fail "the clone took $name"
	ok
done
run "update" git -C "$clone" submodule update --init --depth 1
[ ! -e "$clone/external/linux/linux/.git" ] || fail "submodule update took linux"
ok

check() {
	LIB_RTL_DIR=$clone/lib "$clone/tools/check-external.sh"
}
build() {
	make -C "$clone/external/linux" "$@"
}
linux=$clone/external/linux/linux
patches=$clone/external/linux/linux-patches
tree=$clone/build/linux/src/linux

# The check of the submodules: not fetched, fetched, another commit, changes.
run "check, not fetched" check
for name in linux busybox musl; do
	grep -qF "external/linux/$name: not fetched (optional)" "$work/log" ||
		fail "check, not fetched: no line for $name"
	ok
done
run "fetch" build fetch
run "check, fetched" check
if grep -qF 'not fetched' "$work/log"; then
	fail "check, fetched: something is not fetched"
fi
ok
run "fetch again" build fetch
if grep -qF 'sources: fetching' "$work/log"; then
	fail "fetch again fetched"
fi
ok
for name in linux busybox musl; do
	setup git -C "$clone/external/linux/$name" commit -q --allow-empty -m other
	refuse "check, another commit of $name" "external/linux/$name is not at the recorded commit" check
	run "fetch after another commit of $name" build fetch
	run "check again" check
done
echo more >> "$linux/file"
refuse "check, changes" "external/linux/linux has changes" check
setup git -C "$linux" checkout -q -- file
run "check, changes undone" check

# A recorded commit that no tag has.
setup git -C "$linux" commit -q --allow-empty -m untagged
setup git -C "$clone" add external/linux/linux
refuse "check, no tag" "is not the commit of a tag" check
setup git -C "$clone" reset -q
run "fetch back" build fetch

# The patches: two commits made into files, as refresh writes them.
scratch=$work/scratch
setup git clone -q "file://$work/up/linux" "$scratch"
printf 'ONE\ntwo\nthree\n' > "$scratch/file"
setup git -C "$scratch" commit -q -a -m 'change one'
echo new > "$scratch/added"
setup git -C "$scratch" add added
setup git -C "$scratch" commit -q -m 'add a file'
setup git -C "$scratch" format-patch -q -N --zero-commit --no-signature -o "$patches" HEAD~2

# Settings of the user that would change what git am makes.
setup git config --global apply.whitespace fix
setup git config --global am.threeWay true

run "tree without patches of busybox" "$clone/external/linux/sources.sh" tree busybox "$clone/build/linux"
is "busybox tree" "$(git -C "$clone/build/linux/src/busybox" rev-parse HEAD)" \
	"$(git -C "$work/up/busybox" rev-parse HEAD)"

run "tree" build linux-tree
is "patched file" "$(head -n 1 "$tree/file")" ONE
is "added file" "$(cat "$tree/added")" new
is "top of the tree" "$(git -C "$tree" rev-parse --show-toplevel)" "$tree"
is "submodule untouched" "$(git -C "$linux" status --porcelain)" ""
run "check with a tree" check
first=$(git -C "$tree" rev-parse HEAD)
first_tree=$(git -C "$tree" rev-parse 'HEAD^{tree}')
run "tree again" build linux-tree
is "nothing done again" "$(git -C "$tree" rev-parse HEAD)" "$first"
run "another OUT" build linux-tree "OUT=$work/out2"
is "same commit from an empty tree" "$(git -C "$work/out2/src/linux" rev-parse HEAD)" "$first"

# A removed tree, then a moved repository.
mv "$tree" "$work/removed-tree"
run "removed tree" build linux-tree
is "tree made again" "$(git -C "$tree" rev-parse HEAD)" "$first"
mv "$clone" "$work/moved"
clone=$work/moved
linux=$clone/external/linux/linux
patches=$clone/external/linux/linux-patches
tree=$clone/build/linux/src/linux
run "moved repository" build linux-tree
is "moved tree" "$(git -C "$tree" rev-parse HEAD)" "$first"

# A change by hand stays.  It does not stop the build until the patches change.
echo hand >> "$tree/file"
run "changed tree, same patches" build linux-tree
mv "$patches"/0002-*.patch "$work/second.patch"
refuse "changed tree, other patches" "has changes or commits of its own" build linux-tree
is "the change stays" "$(tail -n 1 "$tree/file")" hand
setup git -C "$tree" checkout -q -- file
run "one patch less" build linux-tree
[ ! -e "$tree/added" ] || fail "the file of the removed patch stays"
ok
# The files of the GPU's driver, which the build copies in, are not changes.
mkdir -p "$tree/drivers/gpu/drm/ghci"
echo copy > "$tree/drivers/gpu/drm/ghci/copied.c"
mv "$work/second.patch" "$patches/0002-add-a-file.patch"
run "the patch back" build linux-tree
is "same tree" "$(git -C "$tree" rev-parse 'HEAD^{tree}')" "$first_tree"
is "the copy stays" "$(cat "$tree/drivers/gpu/drm/ghci/copied.c")" copy
mv "$tree/drivers" "$work/copied-drivers"

# A commit of its own stays, and refresh makes a patch of it.
echo third > "$tree/third"
setup git -C "$tree" add third
refuse "refresh with changes" "commit the changes" build refresh-patches
setup git -C "$tree" commit -q -m 'add a third file'
own=$(git -C "$tree" rev-parse HEAD)
refuse "commit of its own" "has changes or commits of its own" build linux-tree
is "the commit stays" "$(git -C "$tree" rev-parse HEAD)" "$own"
run "refresh" build refresh-patches
is "number of patches" "$(ls "$patches" | grep -c '\.patch$')" 3
[ -f "$patches/README.md" ] || fail "refresh removed README.md"
ok
run "after refresh" build linux-tree
is "refresh keeps the tree" "$(git -C "$tree" rev-parse HEAD)" "$own"
run "refreshed patches from an empty tree" build linux-tree "OUT=$work/out3"
is "same tree from the refreshed patches" "$(git -C "$work/out3/src/linux" rev-parse 'HEAD^{tree}')" \
	"$(git -C "$tree" rev-parse 'HEAD^{tree}')"

# A patch that does not apply is named, and the tree is left at the base.
sed 's/^-one$/-none/' "$patches"/0001-*.patch > "$patches/0004-bad.patch"
refuse "bad patch" "0004-bad.patch does not apply" build linux-tree
is "tree at the base" "$(git -C "$tree" rev-parse HEAD)" "$(git -C "$linux" rev-parse HEAD)"
is "tree clean" "$(git -C "$tree" status --porcelain)" ""
[ ! -e "$(git -C "$tree" rev-parse --path-format=absolute --git-path rebase-apply)" ] ||
	fail "git am is left in progress"
ok
mv "$patches/0004-bad.patch" "$work/bad.patch"
run "without the bad patch" build linux-tree

echo "test-sources: OK ($checks checks)"
