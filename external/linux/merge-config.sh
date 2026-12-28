#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Puts the settings of a configuration fragment into a .config, in place of the
# lines for the same symbols.
#
#     merge-config.sh FRAGMENT CONFIG
#
# A setting is a line "CONFIG_X=value" or "# CONFIG_X is not set".
set -u
LC_ALL=C
export LC_ALL

[ $# -eq 2 ] || { echo "usage: merge-config.sh FRAGMENT CONFIG" >&2; exit 1; }
for f in "$1" "$2"; do
	[ -r "$f" ] || { echo "merge-config: cannot read $f" >&2; exit 1; }
done

awk '
	function symbol(line) {
		if (match(line, /^CONFIG_[A-Za-z0-9_]+=/))
			return substr(line, 1, RLENGTH - 1)
		if (line ~ /^# CONFIG_[A-Za-z0-9_]+ is not set$/) {
			split(line, word, " ")
			return word[2]
		}
		return ""
	}
	BEGIN { fragment = ARGV[1] }
	FILENAME == fragment {
		if ((name = symbol($0)) != "") {
			chosen[name] = 1
			setting[++count] = $0
		}
		next
	}
	{
		name = symbol($0)
		if (name == "" || !(name in chosen))
			print
	}
	END {
		for (i = 1; i <= count; i++)
			print setting[i]
	}
' "$1" "$2" > "$2.merged" || { echo "merge-config: awk failed" >&2; exit 1; }
mv "$2.merged" "$2"
