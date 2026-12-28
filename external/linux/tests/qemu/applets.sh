#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Runs programs of busybox on made-up data and prints one line for each.  The
# same script runs on the host, and the two outputs must be the same.
#
#     applets.sh DIR      DIR is an empty directory for the data
set -u
LC_ALL=C
export LC_ALL
cd "$1" || exit 1
result() { echo "$1: $(md5sum | cut -d' ' -f1)"; }

seq 1 20000 > n
awk '{ print ($1 * 7919) % 10007, "line", $1 }' n > t; result awk < t
sort -n -k1,1 -k3,3 t > s; result sort < s
sha256sum < t | result sha256sum
sha512sum < t | result sha512sum
sha1sum < t | result sha1sum
cksum < t | result cksum
gzip -c t | gzip -dc | result gzip
bzip2 -c t | bzip2 -dc | result bzip2
sed 's/line \([0-9]*\)5$/<\1>/' t | result sed
grep -c '9.*7$' t | result grep
cut -d' ' -f1 t | sort | uniq -c | awk '{ print $1, $2 }' | result uniq
tr 'a-z0-4' 'A-Z5-9' < t | result tr
head -n 1234 t | tail -n 77 | result head-tail
wc -c < t | awk '{ print $1 }' | result wc
od -An -tx1 -v < t | tr -d ' \n' | result od
base64 -w 76 < t | result base64
expr 123456789 \* 987654321 | result expr
factor 1000000016000000063 | result factor
mkdir -p a/b a/c; cp t a/b/1; cp s a/c/2
find a -type f | sort | xargs md5sum | result find-xargs
tar cf - a | tar xOf - a/c/2 | result tar
dd if=t bs=1000 skip=3 count=9 2> /dev/null | result dd
echo 'scale=40; 355/113; 2^200' | bc | result bc
