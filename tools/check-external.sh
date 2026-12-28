#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Checks that every directory of external/ is what its last git subtree add or
# pull brought, with no change in the working tree, and that the CPU's copy of
# the library is the same as the GPU's.
set -u
root=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$root" || exit 1
LIB_RTL_DIR=${LIB_RTL_DIR:-external/lumiere-gpu/rtl/lib/lib-v003-ultrascale+}
cpu_lib=external/sukuna-risc/rtl/mpu-ultrascale+/lib
fail=0

error() {
	echo "external-check: $*" >&2
	fail=1
}

for dir in external/*; do
	squash=$(git log -1 --topo-order --grep="^git-subtree-dir: $dir\$" --format=%H)
	if [ -z "$squash" ]; then
		error "no subtree commit for $dir"
		continue
	fi
	if [ "$(git rev-parse "$squash^{tree}")" != "$(git rev-parse "HEAD:$dir")" ]; then
		error "$dir differs from its subtree commit $squash"
	fi
	if [ -n "$(git status --porcelain -- "$dir")" ]; then
		error "$dir has changes in the working tree"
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
