#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Keeps two harts busy: two loops take the SHA-256 of the same data for the
# seconds given.  Every sum must be the first one.
set -u
seconds=$1
data=/tmp/load.data
seq 1 1000000 > $data
first=$(sha256sum < $data)
end=$(($(date +%s) + seconds))

loop() {
	sums=0
	while [ "$(date +%s)" -lt "$end" ]; do
		[ "$(sha256sum < $data)" = "$first" ] || { echo "load: a wrong sum"; return 1; }
		sums=$((sums + 1))
	done
	echo "load: $sums sums"
	[ "$sums" -gt 0 ]
}

loop &
one=$!
loop &
two=$!
wait $one; a=$?
wait $two; b=$?
echo "load: ${first%% *}"
[ $a -eq 0 ] && [ $b -eq 0 ]
