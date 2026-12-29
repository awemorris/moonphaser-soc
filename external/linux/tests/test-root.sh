#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Tries tree-list.py, check-root.py, rootfs-tar.py and the files under
# rootfs/keiland/ on small synthetic staging trees made for the test, checking
# that a valid tree passes and that each single fault is reported with its name
# and exit status 1.
#
#     test-root.sh DIR [CROSS]
#
# DIR is where a new directory is made and left, and CROSS is the prefix of
# the RISC-V cross tools (riscv64-linux-gnu- by default).
set -u
here=$(cd "$(dirname -- "$0")" && pwd)
linux=$(cd "$here/.." && pwd)
keiland_dir="$linux/rootfs/keiland"
PYTHON=${PYTHON:-/usr/bin/python3}
BUSYBOX=${BUSYBOX:-busybox}

[ $# -ge 1 ] && [ $# -le 2 ] || { echo "usage: test-root.sh DIR [CROSS]" >&2; exit 1; }
cross=${2:-riscv64-linux-gnu-}
mkdir -p "$1" || exit 1
work=$(mktemp -d "$(cd "$1" && pwd -P)/root.XXXXXX") || exit 1
TMPDIR=$work
export TMPDIR

checks=0
fail() {
	echo "test-root: FAIL ($checks checks passed before failure): $*" >&2
	echo "test-root: the last output:" >&2
	cat "$work/log" >&2
	echo "test-root: the files are in $work" >&2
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

ARCH_FLAGS="-march=rv64imafd_zicsr_zifencei -mabi=lp64d -mno-relax -mstrict-align"
RELEASE="6.18.71"
BUILD_MARKER="$work/fake-build-dir"

# 1. Syntax checks of the boot and launcher scripts with busybox sh.
run "busybox sh -n on rootfs/keiland/rcS" "$BUSYBOX" sh -n "$keiland_dir/rcS"
run "busybox sh -n on rootfs/keiland/keiland" "$BUSYBOX" sh -n "$keiland_dir/keiland"

# Build minimal real RISC-V ELF64 objects and binaries without compressed
# instructions so check-root.py exercises real ELF parsing, NEEDED/RUNPATH,
# PT_INTERP, no-compressed.py and check-objects.py.
mkdir -p "$work/src" "$work/bin" || exit 1

cat > "$work/src/busybox.c" <<'CODE'
void _start(void)
{
	for (;;)
		;
}
CODE

cat > "$work/src/libc.c" <<'CODE'
int mp1_libc_fn(void)
{
	return 1;
}
CODE

cat > "$work/src/gles.c" <<'CODE'
extern int mp1_libc_fn(void);
int mp1_gles_fn(void)
{
	return mp1_libc_fn() + 1;
}
CODE

cat > "$work/src/keiland_lib.c" <<'CODE'
extern int mp1_libc_fn(void);
int mp1_keiland_fn(void)
{
	return mp1_libc_fn() + 2;
}
CODE

cat > "$work/src/wayland.c" <<'CODE'
extern int mp1_keiland_fn(void);
void _start(void)
{
	volatile int x = mp1_keiland_fn();
	(void)x;
	for (;;)
		;
}
CODE

cat > "$work/src/rvc.c" <<'CODE'
int rvc_fn(int a)
{
	return a + 1;
}
CODE

cat > "$work/src/ikvf.c" <<'CODE'
static const char modinfo[] __attribute__((section(".modinfo"), used)) =
	"name=ikvf\0"
	"license=GPL and additional rights\0"
	"depends=\0"
	"vermagic=6.18.71 SMP mod_unload riscv\0";
int ikvf_init(void)
{
	return 0;
}
CODE

cat > "$work/src/ikvf_ghci.c" <<'CODE'
static const char modinfo[] __attribute__((section(".modinfo"), used)) =
	"name=ikvf_ghci\0"
	"license=GPL and additional rights\0"
	"depends=ikvf\0"
	"vermagic=6.18.71 SMP mod_unload riscv\0";
int ikvf_ghci_init(void)
{
	return 0;
}
CODE

cat > "$work/src/ikvf_bad_vermagic.c" <<'CODE'
static const char modinfo[] __attribute__((section(".modinfo"), used)) =
	"name=ikvf\0"
	"license=GPL and additional rights\0"
	"depends=\0"
	"vermagic=6.18.70 SMP mod_unload riscv\0";
int ikvf_init(void)
{
	return 0;
}
CODE

cat > "$work/src/ikvf_bad_license.c" <<'CODE'
static const char modinfo[] __attribute__((section(".modinfo"), used)) =
	"name=ikvf\0"
	"license=Proprietary\0"
	"depends=\0"
	"vermagic=6.18.71 SMP mod_unload riscv\0";
int ikvf_init(void)
{
	return 0;
}
CODE

cat > "$work/src/ikvf_ghci_nodep.c" <<'CODE'
static const char modinfo[] __attribute__((section(".modinfo"), used)) =
	"name=ikvf_ghci\0"
	"license=GPL and additional rights\0"
	"depends=\0"
	"vermagic=6.18.71 SMP mod_unload riscv\0";
int ikvf_ghci_init(void)
{
	return 0;
}
CODE

cat > "$work/src/ikvf_rvc.S" <<'CODE'
	.section .modinfo, "a"
	.asciz "name=ikvf"
	.asciz "license=GPL and additional rights"
	.asciz "depends="
	.asciz "vermagic=6.18.71 SMP mod_unload riscv"
	.text
	.globl ikvf_init
ikvf_init:
	.insn 2, 0x0001
	.insn 2, 0x0001
	ret
CODE

setup "${cross}gcc" $ARCH_FLAGS -O2 -nostdlib -static "$work/src/busybox.c" -o "$work/bin/busybox"
setup "${cross}gcc" $ARCH_FLAGS -O2 -nostdlib -shared -fPIC -Wl,-soname,libc.so \
	"$work/src/libc.c" -o "$work/bin/libc.so"
setup "${cross}gcc" $ARCH_FLAGS -O2 -nostdlib -shared -fPIC -Wl,-soname,libGLESv2.so.2 \
	-Wl,--no-as-needed "$work/src/gles.c" "$work/bin/libc.so" -o "$work/bin/libGLESv2.so.2"
setup "${cross}gcc" $ARCH_FLAGS -O2 -nostdlib -shared -fPIC -Wl,-soname,libkeiland.so \
	-Wl,-rpath,/opt/keiland-ikvf/lib -Wl,--enable-new-dtags -Wl,--no-as-needed \
	"$work/src/keiland_lib.c" "$work/bin/libc.so" -o "$work/bin/libkeiland.so"
setup "${cross}gcc" $ARCH_FLAGS -O2 -nostdlib -pie -fPIE \
	-Wl,--dynamic-linker,/lib/ld-musl-riscv64.so.1 \
	-Wl,-rpath,/opt/keiland-ikvf/lib -Wl,--enable-new-dtags -Wl,--no-as-needed \
	"$work/src/wayland.c" "$work/bin/libkeiland.so" "$work/bin/libc.so" -o "$work/bin/wayland"
setup "${cross}gcc" -march=rv64gc -mabi=lp64d -O2 -nostdlib -shared -fPIC \
	"$work/src/rvc.c" -o "$work/bin/rvc.so"
setup "${cross}gcc" $ARCH_FLAGS -O2 -c "$work/src/ikvf.c" -o "$work/bin/ikvf.ko"
setup "${cross}gcc" $ARCH_FLAGS -O2 -c "$work/src/ikvf_ghci.c" -o "$work/bin/ikvf_ghci.ko"
setup "${cross}gcc" $ARCH_FLAGS -O2 -c "$work/src/ikvf_bad_vermagic.c" -o "$work/bin/ikvf_bad_vermagic.ko"
setup "${cross}gcc" $ARCH_FLAGS -O2 -c "$work/src/ikvf_bad_license.c" -o "$work/bin/ikvf_bad_license.ko"
setup "${cross}gcc" $ARCH_FLAGS -O2 -c "$work/src/ikvf_ghci_nodep.c" -o "$work/bin/ikvf_ghci_nodep.ko"
setup "${cross}gcc" $ARCH_FLAGS -c "$work/src/ikvf_rvc.S" -o "$work/bin/ikvf_rvc.ko"

# Synthetic base list matching the ramdisk/ext4 base, using the real
# rootfs/keiland/{exclude.txt,licenses.txt,passwd,group,rcS,keiland}.
mkdir -p "$work/base-files" || exit 1
echo "license text" > "$work/base-files/lic.txt"

cat > "$work/base.list" <<LINES
dir /bin 0755 0 0
dir /dev 0755 0 0
dir /etc 0755 0 0
dir /etc/init.d 0755 0 0
dir /proc 0755 0 0
dir /root 0700 0 0
dir /run 0755 0 0
dir /sbin 0755 0 0
dir /sys 0755 0 0
dir /tmp 1777 0 0
dir /usr 0755 0 0
dir /usr/bin 0755 0 0
dir /usr/sbin 0755 0 0
dir /usr/share 0755 0 0
dir /usr/share/licenses 0755 0 0
dir /usr/share/licenses/linux 0755 0 0
dir /usr/share/licenses/busybox 0755 0 0
dir /usr/share/licenses/musl 0755 0 0
dir /usr/share/licenses/zedbsd-runtime 0755 0 0
dir /usr/share/licenses/moonphaser 0755 0 0
dir /usr/share/udhcpc 0755 0 0
nod /dev/console 0600 0 0 c 5 1
file /bin/busybox $work/bin/busybox 0755 0 0
slink /bin/sh /bin/busybox 0777 0 0
slink /sbin/init /bin/busybox 0777 0 0
file /usr/bin/mp1-sample $work/bin/busybox 0755 0 0
file /usr/share/udhcpc/default.script $linux/rootfs/udhcpc.script 0755 0 0
file /etc/inittab $linux/rootfs/inittab 0644 0 0
file /usr/share/licenses/linux/COPYING $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/linux/GPL-2.0 $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/linux/Linux-syscall-note $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/busybox/LICENSE $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/musl/COPYRIGHT $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/zedbsd-runtime/LICENSE $work/base-files/lic.txt 0644 0 0
file /usr/share/licenses/moonphaser/LICENSE $work/base-files/lic.txt 0644 0 0
LINES

make_good_tree() {
	dst=$1
	mkdir -p \
		"$dst/etc/init.d" \
		"$dst/lib/modules/$RELEASE/extra" \
		"$dst/usr/bin" \
		"$dst/usr/lib" \
		"$dst/usr/share/licenses/zedbsd" \
		"$dst/usr/share/licenses/khronos" \
		"$dst/usr/share/licenses/wayland" \
		"$dst/usr/share/licenses/lumiere-gpu" \
		"$dst/opt/keiland-ikvf/bin" \
		"$dst/opt/keiland-ikvf/libexec" \
		"$dst/opt/keiland-ikvf/lib" \
		"$dst/opt/keiland-ikvf/sbin" \
		"$dst/opt/keiland-ikvf/etc/keiland" \
		"$dst/opt/keiland-ikvf/share/fonts" \
		"$dst/opt/keiland-ikvf/share/keiland/wallpapers" \
		"$dst/opt/keiland-ikvf/share/keiland/ime/ja" \
		"$dst/opt/keiland-ikvf/share/keiland/ime/skk" \
		"$dst/opt/keiland-ikvf/share/keiland/locale/ja" \
		"$dst/opt/keiland-ikvf/share/licenses/keiland" \
		"$dst/opt/keiland-ikvf/share/licenses/unicode" \
		"$dst/opt/keiland-ikvf/share/licenses/keiland-fonts" \
		"$dst/opt/keiland-ikvf/share/licenses/noto-color-emoji" || exit 1
	chmod 0755 \
		"$dst/etc" "$dst/etc/init.d" "$dst/usr" "$dst/usr/bin" "$dst/usr/lib" \
		"$dst/usr/share" "$dst/usr/share/licenses" || exit 1

	cp "$keiland_dir/passwd" "$dst/etc/passwd"
	cp "$keiland_dir/group" "$dst/etc/group"
	cp "$keiland_dir/rcS" "$dst/etc/init.d/rcS"
	cp "$keiland_dir/keiland" "$dst/usr/bin/keiland"
	chmod 0644 "$dst/etc/passwd" "$dst/etc/group"
	chmod 0755 "$dst/etc/init.d/rcS" "$dst/usr/bin/keiland"

	cp "$work/bin/libc.so" "$dst/usr/lib/libc.so"
	chmod 0755 "$dst/usr/lib/libc.so"
	ln -s ../usr/lib/libc.so "$dst/lib/ld-musl-riscv64.so.1"
	cp "$work/bin/libGLESv2.so.2" "$dst/usr/lib/libGLESv2.so.2"
	chmod 0755 "$dst/usr/lib/libGLESv2.so.2"
	ln -s libGLESv2.so.2 "$dst/usr/lib/libGLESv2.so"

	cp "$work/bin/libkeiland.so" "$dst/opt/keiland-ikvf/lib/libkeiland.so"
	chmod 0755 "$dst/opt/keiland-ikvf/lib/libkeiland.so"
	cp "$work/bin/wayland" "$dst/opt/keiland-ikvf/bin/wayland"
	cp "$work/bin/wayland" "$dst/opt/keiland-ikvf/bin/terminal"
	cp "$work/bin/wayland" "$dst/opt/keiland-ikvf/libexec/keiland-ime"
	chmod 0755 "$dst/opt/keiland-ikvf/bin/wayland" "$dst/opt/keiland-ikvf/bin/terminal" \
		"$dst/opt/keiland-ikvf/libexec/keiland-ime"
	cp "$work/bin/busybox" "$dst/opt/keiland-ikvf/sbin/passkey"
	chmod 0500 "$dst/opt/keiland-ikvf/sbin/passkey"
	printf '#!/bin/sh\nexec /opt/keiland-ikvf/bin/wayland "$@"\n' > "$dst/opt/keiland-ikvf/bin/keiland-desktop"
	chmod 0755 "$dst/opt/keiland-ikvf/bin/keiland-desktop"
	printf 'Terminal|/opt/keiland-ikvf/bin/terminal|term|323a4e|terminal\n' \
		> "$dst/opt/keiland-ikvf/etc/keiland/apps.conf"

	echo "dawn" > "$dst/opt/keiland-ikvf/share/keiland/wallpaper.png"
	echo "dict" > "$dst/opt/keiland-ikvf/share/keiland/ime/ja/SKK-JISYO.ja"
	echo "dict" > "$dst/opt/keiland-ikvf/share/keiland/ime/skk/SKK-JISYO.X"
	echo "dict" > "$dst/opt/keiland-ikvf/share/keiland/ime/skk/SKK-JISYO.remacs"
	echo "tr" > "$dst/opt/keiland-ikvf/share/keiland/locale/ja/wayland.tr"

	# Populate all 25 bundled fonts and their license texts so the real
	# licenses.txt table is exercised end-to-end.
	for pair in \
		keiland.ttf:keiland-fonts/Mahora-LICENSE.txt \
		keiland-bold.ttf:keiland-fonts/Mahora-LICENSE.txt \
		keiland-mono.ttf:keiland-fonts/Mahora-LICENSE.txt \
		keiland-fallback-mono.ttf:keiland-fonts/JetBrainsMono-OFL.txt \
		keiland-fallback.ttf:keiland-fonts/DroidSansFallback-LICENSE.txt \
		keiland-arabic.ttf:keiland-fonts/NotoSansArabic-OFL.txt \
		keiland-hebrew.ttf:keiland-fonts/NotoSansHebrew-OFL.txt \
		keiland-thai.ttf:keiland-fonts/NotoSansThai-OFL.txt \
		keiland-hangul.ttf:keiland-fonts/GothicA1-OFL.txt \
		keiland-symbols2.ttf:keiland-fonts/NotoSansSymbols2-OFL.txt \
		keiland-symbols.ttf:keiland-fonts/NotoSansSymbols-OFL.txt \
		keiland-math.ttf:keiland-fonts/NotoSansMath-OFL.txt \
		keiland-latin.ttf:keiland-fonts/NotoSans-OFL.txt \
		keiland-yi.ttf:keiland-fonts/NotoSansYi-OFL.txt \
		keiland-devanagari.ttf:keiland-fonts/NotoSansDevanagari-OFL.txt \
		keiland-bengali.ttf:keiland-fonts/NotoSansBengali-OFL.txt \
		keiland-kannada.ttf:keiland-fonts/NotoSansKannada-OFL.txt \
		keiland-canadian.ttf:keiland-fonts/NotoSansCanadianAboriginal-OFL.txt \
		keiland-tibetan.ttf:keiland-fonts/NotoSerifTibetan-OFL.txt \
		keiland-armenian.ttf:keiland-fonts/NotoSansArmenian-OFL.txt \
		keiland-georgian.ttf:keiland-fonts/NotoSansGeorgian-OFL.txt \
		keiland-ethiopic.ttf:keiland-fonts/NotoSansEthiopic-OFL.txt \
		keiland-lao.ttf:keiland-fonts/NotoSansLao-OFL.txt \
		keiland-thaana.ttf:keiland-fonts/NotoSansThaana-OFL.txt \
		keiland-emoji.ttf:noto-color-emoji/OFL-1.1.txt; do
		font=${pair%%:*}
		lic=${pair#*:}
		echo "font" > "$dst/opt/keiland-ikvf/share/fonts/$font"
		echo "license" > "$dst/opt/keiland-ikvf/share/licenses/$lic"
	done

	# Populate every path listed in rootfs/keiland/exclude.txt.
	for name in printtest vkdemo wltest; do
		echo "$name" > "$dst/opt/keiland-ikvf/bin/$name"
	done
	for wp in Aurora.png Birch-Lake.png Lagoon.png Lakeside.png Meadow.png \
		Tokyo-Dawn.jpg Tokyo-Morning.jpg Tokyo-Night.jpg Tokyo.png Twilight.png; do
		echo "$wp" > "$dst/opt/keiland-ikvf/share/keiland/wallpapers/$wp"
	done

	cp "$work/bin/ikvf.ko" "$dst/lib/modules/$RELEASE/extra/ikvf.ko"
	cp "$work/bin/ikvf_ghci.ko" "$dst/lib/modules/$RELEASE/extra/ikvf_ghci.ko"

	echo "zlib" > "$dst/usr/share/licenses/zedbsd/LICENSE"
	echo "mit" > "$dst/usr/share/licenses/khronos/LICENSE-API"
	echo "vulkan" > "$dst/usr/share/licenses/khronos/VULKAN-PROVENANCE.md"
	echo "egl" > "$dst/usr/share/licenses/khronos/EGL-PROVENANCE.md"
	echo "apache" > "$dst/usr/share/licenses/khronos/Apache-2.0.txt"
	echo "wayland" > "$dst/usr/share/licenses/wayland/WAYLAND-PROVENANCE.md"
	echo "zlib" > "$dst/usr/share/licenses/lumiere-gpu/LICENSE"
	echo "gpl" > "$dst/usr/share/licenses/lumiere-gpu/LICENSES.md"
	echo "mpl" > "$dst/opt/keiland-ikvf/share/licenses/keiland/Public-Suffix-List-MPL-2.0"
	echo "unicode" > "$dst/opt/keiland-ikvf/share/licenses/unicode/Unicode-License-V3"
}

tree_list() {
	"$PYTHON" -I "$linux/tree-list.py" "$@"
}

check_root() {
	"$PYTHON" -I "$linux/check-root.py" --cross "$cross" --kernel-release "$RELEASE" \
		--forbid-path "$BUILD_MARKER" "$@"
}

# 2. Valid stage passes tree-list.py, rootfs-tar.py (reproducible), and check-root.py.
make_good_tree "$work/good"
run "tree-list valid stage (1)" tree_list --base "$work/base.list" --tree "$work/good" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/good1.list"
run "tree-list valid stage (2)" tree_list --base "$work/base.list" --tree "$work/good" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/good2.list"
run "tree-list deterministic" cmp -s "$work/good1.list" "$work/good2.list"

run "rootfs-tar reads tree-list output (1)" "$PYTHON" -I "$linux/rootfs-tar.py" \
	"$work/good1.list" 1700000000 "$work/good1.tar"
run "rootfs-tar reads tree-list output (2)" "$PYTHON" -I "$linux/rootfs-tar.py" \
	"$work/good2.list" 1700000000 "$work/good2.tar"
run "rootfs-tar deterministic" cmp -s "$work/good1.tar" "$work/good2.tar"

run "check-root valid stage" check_root --list "$work/good1.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt" --root-mib 512

# 3. Break one thing at a time in check-root.py.

# 3a. Missing NEEDED library (libkeiland.so).
grep -v '^file /opt/keiland-ikvf/lib/libkeiland.so ' "$work/good1.list" > "$work/no-needed.list"
refuse "missing NEEDED library" "libkeiland.so" check_root --list "$work/no-needed.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3b. Broken loader symlink and missing loader symlink (/lib/ld-musl-riscv64.so.1).
sed 's|^slink /lib/ld-musl-riscv64.so.1 .*|slink /lib/ld-musl-riscv64.so.1 ../usr/lib/missing.so 0777 0 0|' \
	"$work/good1.list" > "$work/bad-loader.list"
refuse "broken loader symlink" "ld-musl-riscv64.so.1" check_root --list "$work/bad-loader.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"
grep -v '^slink /lib/ld-musl-riscv64.so.1 ' "$work/good1.list" > "$work/no-loader.list"
refuse "missing loader symlink" "PT_INTERP /lib/ld-musl-riscv64.so.1" check_root --list "$work/no-loader.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3c. Missing libGLESv2.so.
grep -v '^slink /usr/lib/libGLESv2.so ' "$work/good1.list" > "$work/no-gles.list"
refuse "missing libGLESv2.so" "libGLESv2.so" check_root --list "$work/no-gles.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3d. Compressed instructions in ELF (.so) and in kernel module (.ko).
cp "$work/good1.list" "$work/rvc-so.list"
printf 'file /opt/keiland-ikvf/lib/librvc.so %s 0755 0 0\n' "$work/bin/rvc.so" >> "$work/rvc-so.list"
refuse "compressed ELF shared library" "librvc.so" check_root --list "$work/rvc-so.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

sed "s|$work/good/lib/modules/$RELEASE/extra/ikvf.ko|$work/bin/ikvf_rvc.ko|" \
	"$work/good1.list" > "$work/rvc-ko.list"
refuse "compressed kernel module" "ikvf.ko" check_root --list "$work/rvc-ko.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3e. Script with missing #! interpreter.
printf '#!/usr/bin/no-such-shell\necho hi\n' > "$work/bad-script.sh"
chmod 0755 "$work/bad-script.sh"
cp "$work/good1.list" "$work/bad-shebang.list"
printf 'file /opt/keiland-ikvf/bin/bad-script %s 0755 0 0\n' "$work/bad-script.sh" >> "$work/bad-shebang.list"
refuse "missing #! interpreter" "bad-script" check_root --list "$work/bad-shebang.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3f. Excluded file leaked into list.
cp "$work/good1.list" "$work/leaked-excluded.list"
printf 'file /opt/keiland-ikvf/bin/vkdemo %s 0755 0 0\n' "$work/good/opt/keiland-ikvf/bin/vkdemo" \
	>> "$work/leaked-excluded.list"
refuse "excluded file leaked into image" "/opt/keiland-ikvf/bin/vkdemo" \
	check_root --list "$work/leaked-excluded.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3g. File with no matching rule in licenses.txt (including an unexpected wallpaper).
echo "surprise" > "$work/unlicensed.png"
cp "$work/good1.list" "$work/unlicensed.list"
printf 'file /opt/keiland-ikvf/share/keiland/wallpapers/Surprise.png %s 0644 0 0\n' "$work/unlicensed.png" \
	>> "$work/unlicensed.list"
refuse "unexpected wallpaper missing from licenses.txt" "Surprise.png" check_root --list "$work/unlicensed.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3h. Required license text missing.
grep -v '^file /opt/keiland-ikvf/share/licenses/keiland/Public-Suffix-List-MPL-2.0 ' \
	"$work/good1.list" > "$work/no-mpl.list"
refuse "missing license text file" "Public-Suffix-List-MPL-2.0" check_root --list "$work/no-mpl.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3i. Leftover build path in a file.
printf 'built in %s/out\n' "$BUILD_MARKER" > "$work/leaked-path.dat"
cp "$work/good1.list" "$work/build-path.list"
printf 'file /opt/keiland-ikvf/bin/leaked %s 0644 0 0\n' "$work/leaked-path.dat" >> "$work/build-path.list"
refuse "leftover build path in file" "/opt/keiland-ikvf/bin/leaked" \
	check_root --list "$work/build-path.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3j. Kernel module vermagic, license, and depends faults.
sed "s|$work/good/lib/modules/$RELEASE/extra/ikvf.ko|$work/bin/ikvf_bad_vermagic.ko|" \
	"$work/good1.list" > "$work/bad-vermagic.list"
refuse "wrong vermagic in .ko" "vermagic" check_root --list "$work/bad-vermagic.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

sed "s|$work/good/lib/modules/$RELEASE/extra/ikvf.ko|$work/bin/ikvf_bad_license.ko|" \
	"$work/good1.list" > "$work/bad-modlic.list"
refuse "wrong license in .ko" "Proprietary" check_root --list "$work/bad-modlic.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

sed "s|$work/good/lib/modules/$RELEASE/extra/ikvf_ghci.ko|$work/bin/ikvf_ghci_nodep.ko|" \
	"$work/good1.list" > "$work/bad-moddep.list"
refuse "ikvf_ghci missing depends=ikvf" "ikvf_ghci" check_root --list "$work/bad-moddep.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3k. passkey wrong mode (0755 instead of 0500).
sed 's|^file /opt/keiland-ikvf/sbin/passkey \([^ ]*\) 0500 0 0|file /opt/keiland-ikvf/sbin/passkey \1 0755 0 0|' \
	"$work/good1.list" > "$work/bad-passkey.list"
refuse "passkey wrong mode" "passkey" check_root --list "$work/bad-passkey.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 3l. qs40 forbidden when KEILAND_MODEL=0 (default), allowed when KEILAND_MODEL=1.
echo "model" > "$work/model.txt"
cp "$work/good1.list" "$work/with-qs40.list"
printf 'dir /opt/keiland-ikvf/share/mview 0755 0 0\n' >> "$work/with-qs40.list"
printf 'dir /opt/keiland-ikvf/share/mview/qs40 0755 0 0\n' >> "$work/with-qs40.list"
printf 'file /opt/keiland-ikvf/share/mview/qs40/model.txt %s 0644 0 0\n' "$work/model.txt" \
	>> "$work/with-qs40.list"
refuse "qs40 forbidden by default" "qs40" check_root --list "$work/with-qs40.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"
run "qs40 allowed with KEILAND_MODEL=1" check_root --list "$work/with-qs40.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt" --keiland-model 1

# 3m. Total size exceeding 70% of ROOT_MIB.
dd if=/dev/zero of="$work/big.bin" bs=1024 count=800 > /dev/null 2>&1 || exit 1
cp "$work/good1.list" "$work/oversize.list"
printf 'file /opt/keiland-ikvf/bin/big %s 0644 0 0\n' "$work/big.bin" >> "$work/oversize.list"
refuse "total size exceeds 70% of ROOT_MIB" "exceeds 70%" check_root --list "$work/oversize.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt" --root-mib 1

# 3n. Multiple faults are all reported in one run before returning 1.
grep -v '^slink /usr/lib/libGLESv2.so ' "$work/no-needed.list" > "$work/multi-fault.list"
refuse "multiple faults report NEEDED" "libkeiland.so" check_root --list "$work/multi-fault.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"
grep -qF -- "libGLESv2.so" "$work/log" || fail "multiple faults did not also report libGLESv2.so"
ok

# 3o. apps.conf referencing mview fails when KEILAND_MODEL=0.
printf 'Model viewer|/opt/keiland-ikvf/bin/mview --windowed|3d|e07a5a|\n' > "$work/apps-mview.conf"
sed "s|$work/good/opt/keiland-ikvf/etc/keiland/apps.conf|$work/apps-mview.conf|" \
	"$work/good1.list" > "$work/apps-mview.list"
refuse "apps.conf mview entry with KEILAND_MODEL=0" "mview" check_root --list "$work/apps-mview.list" \
	--licenses "$keiland_dir/licenses.txt" --exclude "$keiland_dir/exclude.txt"

# 4. tree-list.py negative checks and multi-tree support.
mkdir -p "$work/extra-tree/usr/share/licenses/extra"
chmod 0755 "$work/extra-tree/usr" "$work/extra-tree/usr/share" "$work/extra-tree/usr/share/licenses" \
	"$work/extra-tree/usr/share/licenses/extra"
echo "extra" > "$work/extra-tree/usr/share/licenses/extra/LICENSE"
run "tree-list accepts multiple trees after one --tree" \
	tree_list --base "$work/base.list" --tree "$work/good" "$work/extra-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/multi-tree.list"

# 4a. Path in exclude.txt does not exist in inputs.
cat "$keiland_dir/exclude.txt" > "$work/missing-exclude.txt"
echo "/opt/keiland-ikvf/share/keiland/wallpapers/No-Such-File.png" >> "$work/missing-exclude.txt"
refuse "missing exclude.txt path" "No-Such-File.png" \
	tree_list --base "$work/base.list" --tree "$work/good" \
	--exclude "$work/missing-exclude.txt" --output "$work/out-bad.list"

# 4b. Duplicate file path across two trees.
mkdir -p "$work/dup-tree/etc"
printf 'dup\n' > "$work/dup-tree/etc/passwd"
refuse "duplicate path" "/etc/passwd" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/dup-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

# 4c. Duplicate directory with different mode.
mkdir -p "$work/bad-dirmode/root"
chmod 0755 "$work/bad-dirmode/root"
refuse "duplicate dir with different mode" "/root" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/bad-dirmode" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

# 4d. Name with whitespace.
mkdir -p "$work/space-tree/opt"
echo "bad" > "$work/space-tree/opt/bad name.txt"
refuse "name with whitespace" "bad name.txt" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/space-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

# 4e. Setuid and setgid modes.
mkdir -p "$work/suid-tree/opt"
echo "suid" > "$work/suid-tree/opt/suid-bin"
chmod 4755 "$work/suid-tree/opt/suid-bin"
refuse "setuid file" "/opt/suid-bin" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/suid-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

mkdir -p "$work/sgid-tree/opt"
echo "sgid" > "$work/sgid-tree/opt/sgid-bin"
chmod 2755 "$work/sgid-tree/opt/sgid-bin"
refuse "setgid file" "/opt/sgid-bin" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/sgid-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

# 4f. Unsupported file type (FIFO).
mkdir -p "$work/fifo-tree/opt"
mkfifo "$work/fifo-tree/opt/my-fifo" || exit 1
refuse "unsupported file type (FIFO)" "/opt/my-fifo" \
	tree_list --base "$work/base.list" --tree "$work/good" --tree "$work/fifo-tree" \
	--exclude "$keiland_dir/exclude.txt" --output "$work/out-bad.list"

# 5. Runtime checks of rootfs/keiland/keiland failure messages.
if [ "$(id -u)" != "0" ]; then
	refuse "keiland refuses non-root user" "must be run as root" \
		env KEILAND_GPU="$work/no-such-gpu" "$keiland_dir/keiland"
fi

echo "not a device" > "$work/not-a-chardev"
run "unshare -r for root checks" unshare -r id -u
refuse "keiland missing GPU device" "does not exist" \
	env KEILAND_GPU="$work/no-such-gpu" unshare -r "$keiland_dir/keiland"
refuse "keiland regular file as GPU device" "is not a character device" \
	env KEILAND_GPU="$work/not-a-chardev" unshare -r "$keiland_dir/keiland"

echo "test-root: OK ($checks checks)"
