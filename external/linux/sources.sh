#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Gets the sources of Linux, busybox and musl, and makes their patched trees.
#
#     sources.sh fetch             gets the submodules that are not at the
#                                  recorded commit, and zedBSD if it is absent
#     sources.sh tree NAME OUT     makes OUT/src/NAME, the submodule NAME with
#                                  the patches of NAME-patches/
#     sources.sh refresh NAME OUT  makes NAME-patches/ again from the commits
#                                  of OUT/src/NAME
#
# The submodule is never changed.  The patches are applied in a git worktree of
# it, and OUT/src/NAME.stamp records what that tree was made from: the commit,
# the hash of the patches and the commit they led to.  A tree with changes or
# commits of its own is never thrown away.
set -u
LC_ALL=C
export LC_ALL

here=$(cd "$(dirname -- "$0")" && pwd)
root=$(cd "$here/../.." && pwd)

die() {
	echo "sources: $*" >&2
	exit 1
}

# The commit of the submodule $1 recorded here.
recorded() {
	git -C "$root" rev-parse -q --verify ":$1"
}

present() {
	[ -e "$root/$1/.git" ]
}

fetch() {
	missing=
	for name in linux busybox musl; do
		path=external/linux/$name
		commit=$(recorded $path) || die "$path is not recorded as a submodule"
		if ! present $path || [ "$(git -C "$root/$path" rev-parse HEAD)" != "$commit" ]; then
			missing="$missing $path"
		fi
	done
	if [ -n "$missing" ]; then
		echo "sources: fetching$missing (Linux is about 600 MB to download and 4 GB of disk before a build)"
		for path in $missing; do
			git -C "$root" submodule update --init --checkout --depth 1 "$path" ||
				die "cannot fetch $path"
		done
	fi
	# The C runtime of the userland is compiled from sources of zedBSD.
	if ! present external/zedBSD; then
		git -C "$root" submodule update --init --depth 1 external/zedBSD ||
			die "cannot fetch external/zedBSD"
	fi
}

# The commands that make commits and patches take nothing from the settings of
# the user, so that the same patches give the same commits everywhere.
plain_git() {
	GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 \
		GIT_COMMITTER_NAME=mp1 GIT_COMMITTER_EMAIL=mp1@localhost \
		git -c user.name=mp1 -c user.email=mp1@localhost -c core.hooksPath=/dev/null "$@"
}

# The hash of the names and the contents of the patches.
series_hash() {
	(
		cd "$patches" || exit 1
		for f in *.patch; do
			if [ -e "$f" ]; then
				sha256sum "$f"
			fi
		done
	) | sha256sum | cut -d ' ' -f 1
}

write_stamp() {
	echo "$1 $2 $3" > "$stamp"
}

am_in_progress() {
	[ -e "$(git -C "$dir" rev-parse --path-format=absolute --git-path rebase-apply)" ]
}

changed() {
	# The driver of the GPU that the build copies into the tree is not a
	# change.  Its .gitignore is one of the patches, so it shows up while the
	# tree is at the base commit, or after a patch that does not apply.
	git -C "$dir" status --porcelain --untracked-files=all | grep -qv '^?? drivers/gpu/drm/ghci/'
}

# Sets the paths of the component $1 with the output directory $2.
component() {
	name=$1
	src=$root/external/linux/$name
	patches=$here/$name-patches
	dir=$2/src/$name
	stamp=$dir.stamp
	[ -d "$patches" ] || die "no directory $patches"
	present "external/linux/$name" || die "external/linux/$name is not fetched: make fetch"
	base=$(recorded "external/linux/$name") || die "external/linux/$name is not recorded"
}

# Applies the patches to the tree, which is at the base commit.
apply_patches() {
	set --
	for f in "$patches"/*.patch; do
		if [ -e "$f" ]; then
			set -- "$@" "$f"
		fi
	done
	[ $# -gt 0 ] || return 0
	if plain_git -C "$dir" am -q --no-gpg-sign --no-3way --whitespace=nowarn \
		--committer-date-is-author-date "$@"; then
		return 0
	fi
	failed="a patch of $patches"
	next=$(git -C "$dir" rev-parse --path-format=absolute --git-path rebase-apply/next)
	if [ -f "$next" ]; then
		shift $(($(cat "$next") - 1))
		failed=$1
	fi
	if am_in_progress; then
		plain_git -C "$dir" am --abort || die "cannot abort git am in $dir"
	fi
	die "$failed does not apply"
}

tree() {
	component "$1" "$2"
	mkdir -p "$2/src" || die "cannot make $2/src"
	# The links between the submodule and the tree break when the repository
	# is moved.
	if [ -e "$dir/.git" ]; then
		git -C "$src" worktree repair "$dir" ||
			die "$dir is not a tree of this repository: use another OUT="
	fi
	if [ ! -d "$dir" ]; then
		# -f: the directory may have been removed while git still lists it.
		git -C "$src" -c core.hooksPath=/dev/null worktree add -q -f --detach "$dir" "$base" ||
			die "cannot make the tree $dir"
		write_stamp "$base" - "$base"
	fi
	[ -e "$dir/.git" ] || die "$dir is not a git worktree: use another OUT="
	head=$(git -C "$dir" rev-parse -q --verify HEAD) || die "no commit in $dir: use another OUT="
	if [ ! -f "$stamp" ]; then
		if [ "$head" != "$base" ] || changed || am_in_progress; then
			die "$dir has no stamp and is not a clean tree of $base: use another OUT="
		fi
		write_stamp "$base" - "$base"
	fi
	read -r made_base made_series made_head < "$stamp" || die "cannot read $stamp"
	series=$(series_hash)
	if [ "$made_base $made_series $made_head" = "$base $series $head" ]; then
		return 0
	fi
	if [ "$head" != "$made_head" ] || changed || am_in_progress; then
		die "$dir has changes or commits of its own: commit them and run 'make refresh-patches', or use another OUT="
	fi
	git -C "$dir" -c core.hooksPath=/dev/null checkout -q --detach "$base" ||
		die "cannot check out $base in $dir"
	write_stamp "$base" - "$base"
	apply_patches
	write_stamp "$base" "$series" "$(git -C "$dir" rev-parse HEAD)"
}

refresh() {
	component "$1" "$2"
	[ -e "$dir/.git" ] && [ -f "$stamp" ] || die "no tree in $dir: make $name-tree first"
	read -r made_base made_series made_head < "$stamp" || die "cannot read $stamp"
	if changed || am_in_progress; then
		die "commit the changes of $dir first"
	fi
	head=$(git -C "$dir" rev-parse HEAD) || die "no commit in $dir"
	# The commits of the patches follow the recorded commit, or the one the
	# tree was made from if the recorded one has moved since.
	if git -C "$dir" merge-base --is-ancestor "$base" "$head" 2> /dev/null; then
		from=$base
	elif git -C "$dir" merge-base --is-ancestor "$made_base" "$head"; then
		from=$made_base
	else
		die "HEAD of $dir does not follow $base"
	fi
	[ -z "$(git -C "$dir" rev-list --merges "$from..$head")" ] ||
		die "$dir has merge commits, which patches cannot hold"
	work=$(mktemp -d "$2/refresh.XXXXXX") || die "cannot make a directory in $2"
	mkdir "$work/new" "$work/old" || die "cannot make directories in $work"
	plain_git -C "$dir" format-patch -q -N --zero-commit --no-signature \
		-o "$work/new" "$from..$head" || die "git format-patch failed"
	# The old patches are kept aside, not removed.
	for f in "$patches"/*.patch; do
		if [ -e "$f" ]; then
			mv "$f" "$work/old/" || die "cannot move $f"
		fi
	done
	count=0
	for f in "$work"/new/*.patch; do
		if [ -e "$f" ]; then
			mv "$f" "$patches/" || die "cannot move $f"
			count=$((count + 1))
		fi
	done
	series=$(series_hash)
	write_stamp "$from" "$series" "$head"
	echo "sources: patches written to $patches: $count; the ones before are in $work/old"
}

case "${1:-}" in
fetch)
	[ $# -eq 1 ] || die "usage: sources.sh fetch"
	fetch
	;;
tree | refresh)
	[ $# -eq 3 ] || die "usage: sources.sh $1 NAME OUT"
	case $3 in
	/*) ;;
	*) die "OUT must be an absolute path" ;;
	esac
	"$1" "$2" "$3"
	;;
*)
	die "usage: sources.sh fetch | tree NAME OUT | refresh NAME OUT"
	;;
esac
