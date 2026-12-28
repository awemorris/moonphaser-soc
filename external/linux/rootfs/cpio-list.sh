#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Writes the list from which the kernel's gen_init_cpio makes the initial
# ramdisk.  Every file belongs to root.
#
#     cpio-list.sh INIT BUSYBOX LINKS SAMPLE UDHCPC [PATH=FILE]...
#
# INIT becomes /init, BUSYBOX /bin/busybox, SAMPLE /usr/bin/mp1-sample and
# UDHCPC, the script of udhcpc, /usr/share/udhcpc/default.script.  LINKS is
# busybox.links: each of its lines becomes a link to busybox.  Each PATH=FILE
# puts FILE at PATH, a path under /usr/share/licenses.
set -u
LC_ALL=C
export LC_ALL

[ $# -ge 5 ] || { echo "usage: cpio-list.sh INIT BUSYBOX LINKS SAMPLE UDHCPC [PATH=FILE]..." >&2; exit 1; }
init=$1
busybox=$2
links=$3
sample=$4
udhcpc=$5
shift 5

for f in "$init" "$busybox" "$links" "$sample" "$udhcpc"; do
	[ -r "$f" ] || { echo "cpio-list: cannot read $f" >&2; exit 1; }
done
for entry in "$@"; do
	case $entry in
	/usr/share/licenses/*/*=*) ;;
	*) echo "cpio-list: $entry is not PATH=FILE under /usr/share/licenses" >&2; exit 1 ;;
	esac
	[ -r "${entry#*=}" ] || { echo "cpio-list: cannot read ${entry#*=}" >&2; exit 1; }
done
while read -r link; do
	case $link in
	/*) ;;
	*) echo "cpio-list: $links: $link is not a path" >&2; exit 1 ;;
	esac
done < "$links"

# The directories of the links and the license files, with the ones the system
# needs, each before what it holds.
{
	printf '%s\n' /bin /dev /etc /proc /root /sbin /sys /tmp /usr /usr/bin /usr/sbin /usr/share /usr/share/licenses \
		/usr/share/udhcpc
	sed 's|/[^/]*$||' "$links"
	for entry in "$@"; do
		path=${entry%%=*}
		echo "${path%/*}"
	done
} | sed '/^$/d' | sort -u | while read -r dir; do
	case $dir in
	/tmp) echo "dir $dir 1777 0 0" ;;
	/root) echo "dir $dir 0700 0 0" ;;
	*) echo "dir $dir 0755 0 0" ;;
	esac
done

# The kernel opens the console for init before anything is mounted.
echo "nod /dev/console 0600 0 0 c 5 1"
echo "file /init $init 0755 0 0"
echo "file /bin/busybox $busybox 0755 0 0"
echo "file /usr/bin/mp1-sample $sample 0755 0 0"
echo "file /usr/share/udhcpc/default.script $udhcpc 0755 0 0"
sort "$links" | while read -r link; do
	[ "$link" = /bin/busybox ] || echo "slink $link /bin/busybox 0777 0 0"
done
for entry in "$@"; do
	echo "file ${entry%%=*} ${entry#*=} 0644 0 0"
done
