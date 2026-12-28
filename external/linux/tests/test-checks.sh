#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Tries the checks of the build on small files made for the test, so that each
# of them is seen to fail: check-config.sh, check-objects.py and the --data
# option of fw/mp1-common/no-compressed.py.
#
#     test-checks.sh DIR CROSS FRAGMENT CONFIG
#
# DIR is where a new directory is made and left, CROSS the prefix of the cross
# tools, FRAGMENT the configuration of the kernel and CONFIG the .config that
# came of it.
set -u
here=$(cd "$(dirname -- "$0")" && pwd)
linux=$(cd "$here/.." && pwd)
top=$(cd "$here/../../.." && pwd)
PYTHON=${PYTHON:-/usr/bin/python3}

[ $# -eq 4 ] || { echo "usage: test-checks.sh DIR CROSS FRAGMENT CONFIG" >&2; exit 1; }
cross=$2
fragment=$3
config=$4
mkdir -p "$1" || exit 1
work=$(mktemp -d "$(cd "$1" && pwd -P)/checks.XXXXXX") || exit 1

checks=0
fail() {
	echo "test-checks: FAIL: $*" >&2
	echo "test-checks: the last output:" >&2
	cat "$work/log" >&2
	echo "test-checks: the files are in $work" >&2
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
setup() {
	"$@" > "$work/log" 2>&1 || fail "setting up: $*"
}
: > "$work/log"

# check-config.sh: small files, with each of the lines that keep the
# compressed instructions out changed in turn.
cat > "$work/fragment" <<'LINES'
# A comment.

CONFIG_NONPORTABLE=y
# CONFIG_EFI is not set
# CONFIG_RISCV_ISA_C is not set
CONFIG_NR_CPUS=2
LINES
cat > "$work/good" <<'LINES'
CONFIG_NONPORTABLE=y
# CONFIG_EFI is not set
CONFIG_NR_CPUS=2
LINES
check_config() {
	"$linux/check-config.sh" "$work/fragment" "$1"
}
run "the settings are there" check_config "$work/good"
grep -v NONPORTABLE "$work/good" > "$work/bad"
refuse "NONPORTABLE missing" "no line CONFIG_NONPORTABLE=y" check_config "$work/bad"
sed 's/^# CONFIG_EFI is not set$/CONFIG_EFI=y/' "$work/good" > "$work/bad"
refuse "EFI=y" "CONFIG_EFI is y" check_config "$work/bad"
{ cat "$work/good"; echo CONFIG_RISCV_ISA_C=y; } > "$work/bad"
refuse "RISCV_ISA_C=y" "CONFIG_RISCV_ISA_C is y" check_config "$work/bad"
{ cat "$work/good"; echo CONFIG_RISCV_ISA_C=m; } > "$work/bad"
refuse "RISCV_ISA_C=m" "CONFIG_RISCV_ISA_C is m" check_config "$work/bad"
sed 's/^CONFIG_NR_CPUS=2$/CONFIG_NR_CPUS=8/' "$work/good" > "$work/bad"
refuse "another value" "no line CONFIG_NR_CPUS=2" check_config "$work/bad"
echo 'CONFIG_EFI=' > "$work/odd-fragment"
echo 'CONFIG_EFI n' >> "$work/odd-fragment"
refuse "an odd line of the fragment" "not a setting" "$linux/check-config.sh" "$work/odd-fragment" "$work/good"

# The configuration of this build, and the same with one value dropped.
run "the configuration of the build" "$linux/check-config.sh" "$fragment" "$config"
grep -v '^CONFIG_NR_CPUS=' "$config" > "$work/bad"
refuse "a value dropped" "no line CONFIG_NR_CPUS=2" "$linux/check-config.sh" "$fragment" "$work/bad"

# check-objects.py
cat > "$work/code.c" <<'CODE'
__attribute__((section(".head.text"))) int head(int a)
{
	return a + 1;
}
__attribute__((section(".init.pi.text"))) int early(int a, int b)
{
	return a * b + 1;
}
CODE
cat > "$work/half.S" <<'CODE'
	.section .init.pi.text, "ax"
	.insn 2, 0x0001
	.insn 2, 0x0001
CODE
check_tree() {
	"$PYTHON" "$linux/check-objects.py" --cross "$cross" --tree "$1" --section .head.text --section .init.pi
}
mkdir "$work/g" "$work/gc" "$work/half" "$work/none" || exit 1
setup "${cross}gcc" -march=rv64g -mabi=lp64d -O2 -c "$work/code.c" -o "$work/g/code.o"
run "no compressed instruction" check_tree "$work/g"
setup "${cross}gcc" -march=rv64gc -mabi=lp64d -O2 -c "$work/code.c" -o "$work/gc/code.o"
refuse "an object of rv64gc" "RVC" check_tree "$work/gc"
cp "$work/g/code.o" "$work/half/code.o" || exit 1
setup "${cross}gcc" -march=rv64g -mabi=lp64d -c "$work/half.S" -o "$work/half/half.o"
refuse "a halfword among the instructions" "a compressed instruction" check_tree "$work/half"
setup "${cross}gcc" -march=rv64g -mabi=lp64d -O2 -c -x c /dev/null -o "$work/none/empty.o"
refuse "no object with the sections" "no object has code in .head.text" check_tree "$work/none"
setup "${cross}ar" rcs "$work/code.a" "$work/g/code.o"
run "an archive" "$PYTHON" "$linux/check-objects.py" --cross "$cross" "$work/code.a"
setup "${cross}ar" rcs "$work/half.a" "$work/half/half.o" "$work/g/code.o"
refuse "an archive with a compressed instruction" "a compressed instruction" \
	"$PYTHON" "$linux/check-objects.py" --cross "$cross" "$work/half.a"

# no-compressed.py --data
cat > "$work/link.ld" <<'LINES'
SECTIONS
{
	. = 0x10000;
	.head.text : { *(.head.text) }
	.text : { *(.text) }
}
LINES
cat > "$work/data.S" <<'CODE'
	.section .head.text, "ax"
	.globl _start
_start:
	nop
	.word 0x00200000
	.text
	nop
CODE
{ cat "$work/data.S"; printf '\t.insn 2, 0x0001\n\t.insn 2, 0x0001\n'; } > "$work/short.S"
link() {
	setup "${cross}gcc" -march="$1" -mabi=lp64d -c "$work/$2.S" -o "$work/$2-$1.o"
	setup "${cross}ld" -m elf64lriscv -T "$work/link.ld" "$work/$2-$1.o" -o "$work/$2-$1.elf"
}
scan() {
	"$PYTHON" "$top/fw/mp1-common/no-compressed.py" "$@"
}
link rv64g data
link rv64g short
link rv64gc data
refuse "data among the code" "a compressed instruction" scan "$work/data-rv64g.elf"
run "data in a section of --data" scan --data .head.text "$work/data-rv64g.elf"
refuse "--data of another section" "a compressed instruction" scan --data .text "$work/data-rv64g.elf"
refuse "a halfword outside --data" "a compressed instruction" scan --data .head.text "$work/short-rv64g.elf"
refuse "RVC in e_flags" "RVC" scan --data .head.text "$work/data-rv64gc.elf"
refuse "--data with no file" "usage" scan --data .head.text

echo "test-checks: OK ($checks checks)"
