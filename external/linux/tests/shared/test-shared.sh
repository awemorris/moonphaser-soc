#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Exercises the shared musl sysroot and mp1-linux-cc-shared across all four
# link modes (PIE, -no-pie, -static and -static-pie), checks compressed
# instructions and dynamic symbol exports, and runs every binary under
# qemu-riscv64 with compressed instructions disabled.
#
#     test-shared.sh OUT WORK [CROSS]
#
# OUT is the build output directory containing musl-shared/, runtime-shared/
# and bin/mp1-linux-cc-shared.  WORK is where a new test directory is made and
# left.  CROSS is the cross-tool prefix, riscv64-linux-gnu- by default.
set -u
LC_ALL=C
export LC_ALL

here=$(cd "$(dirname -- "$0")" && pwd)
linux=$(cd "$here/../.." && pwd)
top=$(cd "$here/../../../.." && pwd)
PYTHON=${PYTHON:-/usr/bin/python3}
QEMU=${QEMU:-/usr/bin/qemu-riscv64}

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
	echo "usage: test-shared.sh OUT WORK [CROSS]" >&2
	exit 1
fi

out=$(cd "$1" && pwd -P) || exit 1
mkdir -p "$2" || exit 1
work=$(mktemp -d "$(cd "$2" && pwd -P)/shared.XXXXXX") || exit 1
cross=${3:-riscv64-linux-gnu-}

cc="$out/bin/mp1-linux-cc-shared"
sysroot="$out/musl-shared"
rtlib="$out/runtime-shared/libmp1rt-pic.a"
libc_so="$sysroot/usr/lib/libc.so"
no_compressed="$top/fw/mp1-common/no-compressed.py"
check_objects="$linux/check-objects.py"
cflags="-O2 -Wall -Wextra -Werror"

checks=0
fail() {
	echo "test-shared: FAIL: $*" >&2
	echo "test-shared: last output:" >&2
	cat "$work/log" >&2
	echo "test-shared: files are in $work" >&2
	exit 1
}
ok() {
	checks=$((checks + 1))
}
run() {
	what=$1
	shift
	"$@" > "$work/log" 2>&1 || fail "$what"
	ok
}
expect_line() {
	what=$1
	text=$2
	grep -qF -- "$text" "$work/log" || fail "$what: missing '$text'"
	ok
}
: > "$work/log"

[ -x "$cc" ] || fail "missing compiler wrapper $cc"
[ -f "$libc_so" ] || fail "missing $libc_so"
[ -f "$rtlib" ] || fail "missing $rtlib"
[ -x "$QEMU" ] || fail "missing $QEMU"

# Check the relative loader symlink inside the sysroot.
ldso_target=$(readlink "$sysroot/lib/ld-musl-riscv64.so.1") || fail "missing loader symlink"
[ "$ldso_target" = "../usr/lib/libc.so" ] || fail "loader symlink is '$ldso_target', want '../usr/lib/libc.so'"
ok

# Check libc.so and the runtime/musl archives and CRT objects for RVC.
run "no-compressed libc.so" "$PYTHON" -I "$no_compressed" "$libc_so"
run "check-objects runtime and musl" "$PYTHON" -I "$check_objects" --cross "$cross" \
	"$rtlib" "$sysroot/usr/lib/libc.a" \
	"$sysroot/usr/lib/crt1.o" "$sysroot/usr/lib/Scrt1.o" "$sysroot/usr/lib/rcrt1.o" \
	"$sysroot/usr/lib/crti.o" "$sysroot/usr/lib/crtn.o"

# Check that libc.so has no undefined dynamic symbols and exports no runtime symbols.
"${cross}nm" -D -u "$libc_so" > "$work/libc-undef" 2>"$work/log" || fail "nm -D -u libc.so"
[ ! -s "$work/libc-undef" ] || { cat "$work/libc-undef" > "$work/log"; fail "libc.so has undefined dynamic symbols"; }
ok

"${cross}nm" --defined-only "$rtlib" | awk 'NF == 3 && $2 ~ /^[A-Z]$/ { print $3 }' | sort -u > "$work/rt-syms"
[ -s "$work/rt-syms" ] || fail "no defined symbols found in $rtlib"

check_no_rt_exports() {
	what=$1
	elf=$2
	"${cross}nm" -D --defined-only "$elf" | awk 'NF == 3 { print $3 }' | sort -u > "$work/dyn-syms"
	comm -12 "$work/rt-syms" "$work/dyn-syms" > "$work/leaked"
	if [ -s "$work/leaked" ]; then
		cat "$work/leaked" > "$work/log"
		fail "$what exports compiler runtime symbols"
	fi
	ok
}
check_no_rt_exports "libc.so" "$libc_so"

# Build the shared library and all four executable forms, plus 1 MiB stack variants.
run "build libshared.so" "$cc" $cflags -fPIC -shared -Wl,-soname,libshared.so -Wl,-z,defs \
	-o "$work/libshared.so" "$here/libshared.c"
check_no_rt_exports "libshared.so" "$work/libshared.so"

run "build PIE (default)" "$cc" $cflags -pthread \
	-o "$work/test-pie" "$here/main.c" -L"$work" -lshared -lm
run "build PIE (1 MiB stack)" "$cc" $cflags -pthread -Wl,-z,stack-size=0x100000 \
	-o "$work/test-pie-stack" "$here/main.c" -L"$work" -lshared -lm
run "build -no-pie" "$cc" $cflags -no-pie -pthread \
	-o "$work/test-nopie" "$here/main.c" -L"$work" -lshared -lm
run "build -static" "$cc" $cflags -static -pthread \
	-o "$work/test-static" "$here/main.c" "$here/libshared.c" -lm
run "build -static (1 MiB stack)" "$cc" $cflags -static -pthread -Wl,-z,stack-size=0x100000 \
	-o "$work/test-static-stack" "$here/main.c" "$here/libshared.c" -lm
run "build -static-pie" "$cc" $cflags -static-pie -pthread \
	-o "$work/test-static-pie" "$here/main.c" "$here/libshared.c" -lm

# Verify zero compressed instructions across every generated ELF.
run "no-compressed test outputs" "$PYTHON" -I "$no_compressed" \
	"$work/libshared.so" \
	"$work/test-pie" "$work/test-pie-stack" "$work/test-nopie" \
	"$work/test-static" "$work/test-static-stack" "$work/test-static-pie"

# Verify ELF type and PT_INTERP for each link mode.
check_elf_kind() {
	bin=$1
	want_type=$2
	want_interp=$3
	"${cross}readelf" -h "$bin" > "$work/log" 2>&1 || fail "readelf -h $bin"
	grep -q "Type:.*${want_type}" "$work/log" || fail "$bin is not $want_type"
	"${cross}readelf" -l "$bin" > "$work/log" 2>&1 || fail "readelf -l $bin"
	if [ "$want_interp" = "yes" ]; then
		grep -qF "/lib/ld-musl-riscv64.so.1" "$work/log" || fail "$bin missing musl PT_INTERP"
	else
		if grep -q "INTERP" "$work/log"; then
			fail "$bin unexpectedly has PT_INTERP"
		fi
	fi
	ok
}
check_elf_kind "$work/test-pie" "DYN" "yes"
check_elf_kind "$work/test-nopie" "EXEC" "yes"
check_elf_kind "$work/test-static" "EXEC" "no"
check_elf_kind "$work/test-static-pie" "DYN" "no"

# Run each executable under qemu-riscv64 with compressed instructions off.
qemu_run() {
	what=$1
	shift
	run "$what" "$QEMU" -cpu rv64,c=false,zca=false,zcd=false -L "$sysroot" "$@"
	expect_line "$what" "shared-test: PASS"
	expect_line "$what" "libshared: destructor ok"
	echo "  $what: $(grep 'shared-test: PASS' "$work/log")"
}

# Default stack size on musl is 128 KiB (131072 bytes); allow page rounding around it.
qemu_run "PIE (default stack)" -E "LD_LIBRARY_PATH=$work" "$work/test-pie" \
	--dlopen libshared.so --min-stack 122880 --max-stack 163840
qemu_run "PIE (1 MiB stack)" -E "LD_LIBRARY_PATH=$work" "$work/test-pie-stack" \
	--dlopen libshared.so --min-stack 1048576
qemu_run "-no-pie (default stack)" -E "LD_LIBRARY_PATH=$work" "$work/test-nopie" \
	--dlopen libshared.so --min-stack 122880 --max-stack 163840
qemu_run "-static (default stack)" "$work/test-static" \
	--min-stack 122880 --max-stack 163840
qemu_run "-static (1 MiB stack)" "$work/test-static-stack" \
	--min-stack 1048576
qemu_run "-static-pie (default stack)" "$work/test-static-pie" \
	--min-stack 122880 --max-stack 163840

echo "test-shared: OK ($checks checks)"
