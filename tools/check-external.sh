#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Checks that every submodule of external/ is at the commit recorded here, with
# no change in its working tree; that the commit can be reached from the main
# branch or a tag of the submodule's public repository, so that a clone can
# always get it; and that the CPU's copy of the library is the same as the
# GPU's.  The second check needs a network; OFFLINE=1 leaves it out.
set -u
root=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$root" || exit 1
LIB_RTL_DIR=${LIB_RTL_DIR:-external/lumiere-gpu/rtl/gpu/atg3-ultrascale+/lib}
cpu_lib=external/sukuna-risc/rtl/mpu-ultrascale+/lib
work=$root/build/external-check
fail=0

error() {
	echo "external-check: $*" >&2
	fail=1
}

# Whether the commit $2 is in main or a tag of the repository $1.  Only the
# commits are fetched, into a repository of the check's own.
is_public() {
	repo=$work/$(basename "$1" .git).git
	[ -d "$repo" ] || git init -q --bare "$repo" || return 1
	git -C "$repo" fetch -q --force --filter=tree:0 "$1" \
		'+refs/heads/main:refs/heads/main' '+refs/tags/*:refs/tags/*' || return 1
	[ -n "$(git -C "$repo" for-each-ref --contains "$2" refs/heads/main refs/tags 2>/dev/null)" ]
}

for name in $(git config -f .gitmodules --name-only --get-regexp '^submodule\..*\.path$' | sed 's/\.path$//'); do
	dir=$(git config -f .gitmodules "$name.path")
	url=$(git config -f .gitmodules "$name.url")
	commit=$(git rev-parse -q --verify ":$dir")
	if [ ! -e "$dir/.git" ]; then
		error "$dir is empty: git submodule update --init"
		continue
	fi
	if [ "$(git -C "$dir" rev-parse HEAD)" != "$commit" ]; then
		error "$dir is not at the recorded commit $commit"
	fi
	if [ -n "$(git -C "$dir" status --porcelain)" ]; then
		error "$dir has changes in the working tree"
	fi
	if [ "${OFFLINE:-0}" != 1 ] && ! is_public "$url" "$commit"; then
		error "$commit of $dir is not in main or a tag of $url"
	fi
done

count=0
for f in $(find "$cpu_lib" -type f | sort); do
	other=$LIB_RTL_DIR/${f#"$cpu_lib"/}
	count=$((count + 1))
	cmp -s "$f" "$other" || error "$f differs from $other"
done
[ "$count" -gt 0 ] || error "no file in $cpu_lib"

if [ "$fail" -eq 0 ]; then
	echo "external-check: OK ($count library files)"
fi
exit $fail
