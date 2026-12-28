#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Checks a kernel .config against the configuration fragment it was made from.
#
#     check-config.sh FRAGMENT CONFIG
#
# Every line "CONFIG_X=value" of the fragment must be a line of CONFIG, and no
# X of a line "# CONFIG_X is not set" may be y or m in it: a setting that is
# off and cannot be chosen has no line at all.  Other comments and blank lines
# are passed over, and any other line of the fragment is an error.
set -u
LC_ALL=C
export LC_ALL

[ $# -eq 2 ] || { echo "usage: check-config.sh FRAGMENT CONFIG" >&2; exit 1; }
for f in "$1" "$2"; do
	[ -r "$f" ] || { echo "check-config: cannot read $f" >&2; exit 1; }
done

awk '
	function bad(text) {
		print "check-config: " config ": " text > "/dev/stderr"
		failed = 1
	}
	BEGIN { config = ARGV[1] }
	# The first file is the .config.
	FILENAME == config {
		lines[$0] = 1
		if (match($0, /^CONFIG_[A-Za-z0-9_]+=/))
			value[substr($0, 1, RLENGTH - 1)] = substr($0, RLENGTH + 1)
		next
	}
	/^CONFIG_[A-Za-z0-9_]+=/ {
		settings++
		if (!($0 in lines))
			bad("no line " $0)
		next
	}
	/^# CONFIG_[A-Za-z0-9_]+ is not set$/ {
		settings++
		if (value[$2] == "y" || value[$2] == "m")
			bad($2 " is " value[$2] ", and must not be set")
		next
	}
	/^#/ || /^[ \t]*$/ { next }
	{ bad("the fragment has a line that is not a setting: " $0) }
	END {
		if (!settings)
			bad("the fragment has no setting")
		exit failed
	}
' "$2" "$1"
