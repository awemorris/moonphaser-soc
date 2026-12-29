# Linux for mp1

This directory gets the sources of Linux, busybox and musl, applies the changes
for `mp1` to them, and builds the SD card image of Linux on `mp1`: the boot
loader, the SBI firmware, the device tree, the kernel and an initial ramdisk
with busybox.

| Path | What | License |
| :--- | :--- | :--- |
| `linux/` | Linux v6.18.71, a submodule | GPL-2.0 |
| `linux-patches/` | patches and the configuration of that kernel | GPL-2.0-only |
| `busybox/` | busybox 1.38.0, a submodule | GPL-2.0 |
| `busybox-patches/` | the configuration of that busybox | GPL-2.0-only |
| `musl/` | musl 1.2.6, a submodule | MIT |
| `rootfs/` | the files of the initial ramdisk and of the ext4 root, and how they are listed | Zlib |
| `Makefile`, `*.sh`, `*.py`, `runtime/`, `tests/` | the scripts, the compiler wrapper and the test programs | Zlib |

The texts of the licenses are in `LICENSES/`.

## What is needed

The cross compiler of Debian or Ubuntu, `gcc-riscv64-linux-gnu`, which brings
its binutils; this tree was built with gcc 14.2.0.  `CROSS=` takes another
prefix.  The kernel and the firmware also need a compiler for the host,
`make`, `flex`, `bison`, `bc`, `dtc` and `fdtput` (the device tree compiler),
mtools and `gzip`, the scripts need `/usr/bin/python3`, and `card-ext4` needs
e2fsprogs.  Nothing needs root.

## Building

```sh
make -C external/linux -j4         # everything, up to build/linux/card.img
make -C external/linux -j4 check   # the same, then the tests on the host
```

| Target | What it makes, in `build/linux/` |
| :--- | :--- |
| `fw` | the loader's stages, the SBI firmware and the device tree in `fw/`, and the boot ROM in `fw/bootrom/` |
| `kernel`, `modules` | `linux/arch/riscv/boot/Image`, `linux/vmlinux` and the modules |
| `test-modules` | `linux-test/lib/test_riscv_uncached_alias.ko`, from a kernel built with `linux-patches/test.config` too |
| `musl` | musl in `musl/` |
| `runtime` | the compiler runtime, `runtime/libmp1rt.a`, and `bin/mp1-linux-cc` |
| `musl-shared` | shared musl sysroot in `musl-shared/` (`usr/include/`, `usr/lib/`, `lib/ld-musl-riscv64.so.1`) |
| `runtime-shared` | the PIC compiler runtime, `runtime-shared/libmp1rt-pic.a`, and `bin/mp1-linux-cc-shared` |
| `headers` | the userland kernel headers in `linux-headers/` |
| `busybox` | `busybox/busybox` |
| `rootfs` | `rootfs.cpio.gz` |
| `dtb` | `card/mp1.dtb` |
| `card` | `card.img` |
| `rootfs-ext4` | `rootfs.ext4`, the root file system for the card |
| `card-ext4` | `card-ext4.img`, the card with that root file system |

With `GPU=1` the kernel is in `linux-gpu/`, not in `linux/`; with
`VENDOR_GPU=1` the kernel is in `linux-vendor-gpu/` (see
[The GPU](#the-gpu)).

`OUT=DIR` puts the outputs in another directory; a relative `DIR`, or a
relative `CARD=`, is taken from `external/linux`.  Nothing is written in the
source trees: the boot ROM is built from copies of its sources.

The harts of `mp1` have no compressed instructions, and the libraries of a
RISC-V host compiler do.  So the userland uses none of them:

```sh
build/linux/bin/mp1-linux-cc -O2 -o hello hello.c
```

`mp1-linux-cc` is the cross gcc for `rv64imafd_zicsr_zifencei`, linking
statically with musl and with a compiler runtime compiled from the sources of
`external/zedBSD` in place of `libgcc`.  It compiles C only.

For dynamically linked programs and shared libraries, build `musl-shared` and
`runtime-shared` (neither is called from `all` or `card`) and use
`mp1-linux-cc-shared`, which compiles C only and supports `-shared`, PIE (the
default), `-no-pie`, `-static` and `-static-pie`:

```sh
build/linux/bin/mp1-linux-cc-shared -O2 -fPIC -shared -Wl,-soname,libfoo.so -o libfoo.so foo.c
build/linux/bin/mp1-linux-cc-shared -O2 -o app app.c -L. -lfoo
```

Programs that need a larger default thread stack than musl's 128 KiB pass
`-Wl,-z,stack-size=N` when linking.  On the board, install
`musl-shared/usr/lib/libc.so` at `/usr/lib/libc.so` and
`/lib/ld-musl-riscv64.so.1` as a symlink to `../usr/lib/libc.so`.

The configuration of the kernel is `linux-patches/mp1.config`, the whole of
what is chosen: the build makes `.config` from it with `allnoconfig` and stops
if a line of it did not take effect.  busybox is configured with its
`defconfig` and the lines of `busybox-patches/mp1.config`, checked the same
way.

## Coherent memory for DMA

The harts have no Svpbmt, so their page tables cannot make a page
non-cacheable.  `mp1` shows its 1 GiB of RAM, at `0x80000000`, a second time at
`0x840000000`, where no cache holds it.  With `CONFIG_RISCV_UNCACHED_ALIAS`
(`linux-patches/`), the kernel maps coherent DMA memory and write-combining
memory in the RAM at those addresses.  It stops while it starts, with
`the uncached alias of RAM is missing`, on a machine whose system registers do
not report the alias.  Atomic instructions, and LR and SC, fault on the alias,
so memory mapped this way holds no locks or atomic variables.

To test the alias on the board, copy the module that `make test-modules` builds
to the machine and load it:

```sh
insmod test_riscv_uncached_alias.ko
```

It writes 1 MiB of coherent memory on each side and reads it on the other,
prints how many words or pages differ in each step, and then `PASS` or `FAIL`.
The last step is a control: what is written through the caches and not flushed
must differ, or the memory is cached after all.  `insmod` fails when the test
does.

## The initial ramdisk

`/init` is the shell script `rootfs/init`: it mounts `proc`, `sysfs` and
`devtmpfs`, prints the version of the kernel, the number of harts and the
memory, and starts a shell on the console, a new one when that one ends.
Power the machine off or restart it with `reboot -f`.  The ramdisk holds
busybox and the links to its programs, `/usr/bin/mp1-sample` (`tests/sample.c`,
which checks the compiler runtime) and the license texts in
`/usr/share/licenses/`.

## Ethernet

The Ethernet MAC of `mp1` is built into the kernel, and its interface is
`eth0`.  The management pins of the PHY are not wired to the chip, so the link
is taken as always up at 1000 Mbit/s full duplex: a pulled cable is not
noticed, and a partner that does not run at 1000 Mbit/s does not work.  The MTU
is 1500, and there are no checksum or segmentation offloads.  The address is
the one the boot loader writes into the device tree, or a random one if there
is none.  `udhcpc -i eth0` takes an address by DHCP;
`/usr/share/udhcpc/default.script` then sets it, the default route and
`/etc/resolv.conf`.

## PCI Express

The PCI Express root port of `mp1` is built into the kernel, and so are the
drivers of what may be in its slot: NVMe drives, and USB 3 controllers (xHCI)
with USB storage devices and with keyboards and pointers (HID), whose events
the programs read from `/dev/input`.

The device tree leaves the root port off.  `PCIE=1` turns it on in the device
tree of the card, for a bitstream that has the root port.  The driver then
reads the system registers first: without a root port, or without a link after
a second, it says so and leaves the port alone.  A card in the slot is found
when the kernel starts; one put in or taken out while it runs is not handled.
The port's counters of errors are in `debugfs`:

```sh
mount -t debugfs none /sys/kernel/debug
cat /sys/kernel/debug/30000000.pcie/errors
```

## The GPU

The GPU of `mp1` is driven by the GHCI driver of lumiere-gpu, a DRM driver
under the zlib License.  `GPU=1` builds a kernel with it and turns the GPU on in
the device tree of the card:

```sh
make -C external/linux -j4 card GPU=1 GHCI_SOURCE=/path/to/lumiere-gpu
```

`GHCI_SOURCE=` is a tree of lumiere-gpu, `external/lumiere-gpu` by default; a
relative path is taken from `external/linux`.  Its driver must take a GPU named
by the device tree, `drivers/linux-dri/ghci_platform.c`; `make GPU=1` stops at a
tree without it.  The build copies the driver into the patched tree, under
`drivers/gpu/drm/ghci`, where `linux-patches/` has only its `Kconfig`, and builds
that kernel in `build/linux/linux-gpu/`, apart from the one without the GPU, with
`linux-patches/gpu.config` and 128 MiB of contiguous memory set aside for large
buffers.  `gpu.config` also turns on the DRM framebuffer console, virtual
terminals, the 8x16 console font and the boot logo so kernel messages and a
console appear on the display.  Give `GPU=1` to every target of that build:
`card`, `card-ext4`, `check`, `source-bundle` and `check-source-bundle`.

For the out-of-tree vendor GPU modules (`ikvf.ko` and `ikvf_ghci.ko`), pass
`VENDOR_GPU=1` instead of `GPU=1` (`GPU=1` and `VENDOR_GPU=1` cannot be set
together).  `VENDOR_GPU=1` requires no `GHCI_SOURCE=`, merges
`linux-patches/vendor-gpu.config` (256 MiB CMA, `SYNC_FILE`/`DMA_SHARED_BUFFER`,
`PREEMPT_LAZY`, `VMAP_STACK`, stack usage checks, `VT`, `INPUT_EVDEV`, no DRM),
turns on `/soc/gpu@20000000` in the card device tree, and builds the kernel in
`build/linux/linux-vendor-gpu/` with UART console only.

The root file systems of `GPU=1` have `/bin/gpu-check` (`tests/gpu-check.c`),
which tries the render node, `/dev/dri/renderD128`, without any library:

```sh
gpu-check                 # 100 rounds
gpu-check -n 1000 /dev/dri/renderD128
```

It prints what the driver says of the GPU, has the GPU fill both ends of an
8 MiB buffer, then in every round fills and copies buffers of 1 MiB and reads
every word of them.  It ends with `gpu-check: PASS n rounds` and status 0, or
with one line that says where the first wrong thing was, and status 1.  It
needs the rights of root, as the driver lets only root submit commands to a GPU
with no memory protection.

The 3D demo, `gpu-scene`, is in [`tests/`](tests/) with a `Makefile` of its own:

```sh
make -C external/linux/tests         # builds gpu-scene for this machine
make -C external/linux/tests check   # tests of the demo that need no GPU
make -C external/linux/tests card    # the card image for mp1, with /bin/gpu-scene
```

It needs the kernel's DRM headers (`linux-libc-dev` on Debian) and the submodule
`external/lumiere-gpu`.  `make run` shows the cube with the digits 1 to 6 on a
Linux machine that has the GPU and its driver.

They also have `/bin/gpu-scene` (`tests/gpu-scene.c`,
`tests/gpu-scene-render.c`, `tests/gpu-scene-edit.c`, and
`tests/gpu-scene-ref.c`), which opens `/dev/dri/card0`, chooses the preferred
mode of the connected output, drives double- or triple-buffered page flips, and
restores the original CRTC configuration on exit or on `SIGINT`/`SIGTERM`:

```sh
gpu-scene pattern                          # pure KMS dumb-buffer test pattern
gpu-scene cube -n 120                      # GPU-rendered rotating 6-color cube
gpu-scene torus -t 10 --save /tmp/out.ppm  # GPU-rendered smooth-shaded torus
gpu-scene texcube -n 120                   # rotating textured cube (nearest texl)
gpu-scene texcube-smooth -n 120            # rotating textured cube (interpolation of four texels in the shader)
gpu-scene --buffers=2 texcube -n 120       # serial two-buffer render and page flip
gpu-scene --background=draw texcube -n 120 # redraw background quad each frame instead of copying
gpu-scene --depth=on --region=full cube -n 120 # force depth and full-screen background copy
gpu-scene --profile -n 20 texcube          # measure per-stage timing across baseline and fast variants
gpu-scene --check-fast -n 24 texcube       # verify fast path frame-by-frame against full render
gpu-scene --profile-mem                    # measure GPU BLT fill/copy/rect cycles with display on/off
```

`pattern` uses only standard DRM/KMS dumb buffers and page-flip ioctls (no GHCI
ioctls), drawing color bars, a grid, a moving square and a 1-pixel border.
`cube`, `torus`, `texcube`, and `texcube-smooth` render onto two or three
`DRM_GHCI_BO_SCANOUT` buffers registered via `AddFB2` (`XRGB8888`), transforming
vertices in a GSI1 vertex shader driven by `CMD_LOAD_CONST`; `torus` uses an
indexed procedural mesh (512 vertices, 1024 triangles).  `texcube` and
`texcube-smooth` draw six procedurally generated 64x64 linear `R8G8B8A8_UNORM`
face textures (digits 1 to 6, per-face checkerboard colors, orthogonal U/V
channel gradients, an outer frame, and red/green/blue/yellow corner markers) on
the same rotation path as `cube`: `texcube` samples one texel with `texl`
(nearest, ClampToEdge), while `texcube-smooth` performs interpolation of four
texels in the shader using clamped integer `texf` lookups.

Common options are `-d DEVICE` (default `/dev/dri/card0`), `-n FRAMES` (`0`
runs until stopped; default `20` with `--profile`, `24` with `--check-fast`),
`-t SECONDS`, `--background=copy|draw` (default `copy`), `--buffers=2|3`
(default `3` for normal 3D scenes with `--background=copy` and `--check-fast`;
default `2` for `--background=draw`), `--depth=auto|on|off` (default `auto`),
`--region=object|full` (default `object`), `--profile`, `--check-fast`,
`--profile-mem`, `--gpu-mhz N`, `--save FILE` (writes the last frame as binary
P6 PPM) and `--hold` (keeps the last frame displayed until stopped).

For normal 3D scene runs, the default is `--background=copy --buffers=3
--depth=auto --region=object`.  `--background=copy` renders the background
gradient once on the GPU into color buffer 0, copies it into a dedicated
background buffer with the same row pitch, and then replaces each frame's color
clear and background draw with a GPU copy plus a BLT barrier before
`CMD_BEGIN_RENDER_PASS`; if allocating the background buffer fails, `gpu-scene`
exits with an error instead of falling back to `draw`.  `--background=draw`
submits the original unedited command stream with full-screen background
rendering every frame, defaults to two buffers, and rejects `--buffers=3`,
`--depth`, or `--region` on the command line.

`--buffers=3` overlaps GPU rendering with display vblank waiting across three
scanout buffers.  After setting the initial CRTC mode to buffer 2, frame `N`
renders into buffer `N % 3`: `gpu-scene` builds and submits frame `N` without
waiting for GPU completion (except frame 0, which waits for the initial
foreground check), waits for flip `N - 1`'s event, and immediately issues page
flip `N` so the kernel display commit waits on the framebuffer's write fence.
On exit or signal, `gpu-scene` receives the final pending flip event and waits
for GPU completion before running final checks or releasing buffers.
`--buffers=2` keeps the serial double-buffered loop (submit, `BO_WAIT`, page
flip, event wait).  `--buffers` is not accepted with `--profile`,
`--profile-mem`, or `pattern`.

`--depth=auto` disables depth/stencil clears and zeroes the pipeline
`depth_stencil_state` on convex backface-culled scenes (`cube`, `texcube`,
`texcube-smooth`), while keeping depth active on `torus`; passing `--depth=off`
with `torus` exits with usage.  Each 3D run prints one line at startup using
the single-token scene name:

```text
gpu-scene: <scene> depth on|off
```

`--region=object` projects the mesh vertices through the same per-frame MVP
matrix used by the GPU command builder, expands the screen-space bounding box
by 2 pixels on every side, rounds the left and right edges outward to 16-pixel
(64-byte) boundaries, clamps to the framebuffer, and falls back to the full
screen if any vertex has clip `w <= 0`.  Each scanout color buffer (two or
three) tracks the rectangle drawn on its previous use (initially the full
screen), copies the union of its previous and current rectangles from the
captured background with one linear `CMD_COPY_IMAGE` (`B8G8R8A8_UNORM`, same
pitch, `src_xy = dst_xy`), and narrows `CMD_BEGIN_RENDER_PASS` `render_area`
and `CMD_SET_SCISSOR` to the current frame's rectangle while leaving the
viewport at the full screen.  `--region=full` copies the whole framebuffer via
`CMD_COPY_BUFFER` and keeps full-screen `render_area` and scissor.

Each normal run prints `gpu-scene: SHOWING <scene> <W>x<H>` after the first flip
event, progress every five seconds
(`gpu-scene: <scene> frame N, F fps, gpu G ms` with `--buffers=2` and on
`pattern`, or `gpu-scene: <scene> frame N, F fps` with `--buffers=3`), and
`gpu-scene: PASS <scene> N frames` after verifying non-background pixels on the
first and last frames, or one error line and status 1.  For `texcube-smooth`,
normal output lines print
`texcube-smooth (interpolation of four texels in the shader)` as `<scene>`.
All waits are capped at ten seconds.

For normal 3D scenes (both `--buffers=2` and `--buffers=3`), `gpu-scene` prints
a pacing breakdown line immediately after each five-second progress line and a
run-wide summary line at the end, using the single-token scene name:

```text
gpu-scene: <scene> pace buffers K frames N intervals 1:a 2:b 3+:c build B submit S gpu-wait G flip F event-wait E ms
gpu-scene: <scene> pace-total buffers K frames N intervals 1:a 2:b 3+:c build B submit S gpu-wait G flip F event-wait E ms
```

`buffers K` is the active scanout buffer count (`2` or `3`), `frames N` is the
number of completed frames in the reporting interval (or entire run for
`pace-total`), and `intervals 1:a 2:b 3+:c` counts consecutive flip-event
vblank sequence differences (`1` vblank, `2` vblanks, or `3+` vblanks),
skipping the first completed frame.  The five trailing numbers are per-frame
averages in milliseconds: `build` covers angle, dirty-rect, and command packet
assembly; `submit` is `DRM_IOCTL_GHCI_SUBMIT`; `gpu-wait` is
`DRM_IOCTL_GHCI_BO_WAIT` (expected to be near `0.00` in steady state with
`--buffers=3`); `flip` is `DRM_IOCTL_MODE_PAGE_FLIP`; and `event-wait` is
waiting for `DRM_EVENT_FLIP_COMPLETE`.

With `--profile`, `gpu-scene` stays double-buffered, fixes the rotation at the
scene's starting angle and runs the seven baseline packet variants in unchanged
order (`full`,
`clears`, `background`, `object`, `no-color-clear`, `no-depth`, and
`copy-background`) followed by the fast-path variants (`copy-no-depth`,
`copy-object`, and `copy-object-no-depth`; the two `*-no-depth` variants are
omitted on `torus`) on `cube`, `torus`, `texcube`, or `texcube-smooth`.  For
each variant it first times `N` frames (`-n FRAMES`, default `20`) without
timestamps from submit to GPU completion (still page-flipping each frame, with
flip wait excluded from wall time), then renders three additional frames with
five `CMD_WRITE_TIMESTAMP` (`BOTTOM`) stamps (frame start, after
`CMD_BEGIN_RENDER_PASS`, after the background draw slot, before
`CMD_END_RENDER_PASS`, and after the final barrier) and reports the last
frame's intervals.  Before running `copy-object` and `copy-object-no-depth`,
both scanout buffers are primed from the captured background.  Cycles are
converted to milliseconds using `--gpu-mhz N` if given, otherwise the queried
device `timestamp_hz` or `gclk_hz`, or `200 MHz` if neither is reported
(printed once as `gpu-scene: clock <MHz> MHz (<source>)`).  Each variant prints
one line using the single-token scene name:

```text
gpu-scene: PROFILE <scene> <variant> frames N wall-avg A ms wall-min M ms gpu-total T ms clears C background B object O flush F
```

`wall-avg` and `wall-min` are the average and minimum host submit-to-completion
times across the `N` untimestamped frames; `gpu-total`, `clears`, `background`,
`object`, and `flush` are GPU timestamp intervals in milliseconds (`clears`
includes `CMD_COPY_BUFFER` or `CMD_COPY_IMAGE` and its barrier in the `copy-*`
variants).  For `no-color-clear` and every `copy-*` variant, the last frame is
compared pixel-for-pixel against a cached CPU copy of `full` and prints:

```text
gpu-scene: PROFILE <scene> <variant> picture same|differs N
```

If any pixels differ, up to four mismatch coordinates with expected and actual
values are printed, the remaining variants still run, and `gpu-scene` exits with
status 1 without printing `PASS`.  Otherwise it prints
`gpu-scene: PASS profile <scene>` and exits with status 0.

With `--check-fast [-n FRAMES] [--buffers=2|3] <scene>` (default `24` frames
and `3` buffers; works with `cube`, `torus`, `texcube`, `texcube-smooth`),
`gpu-scene` renders each frame serially on the normal fast path (cycling
through three scanout buffers by default, or two with `--buffers=2`, with page
flips) and then renders the same rotation angle with unedited `full` packets
into a separate reference buffer.  The first half of the frames advance by the normal per-frame
angle step, while the second half jump by 37 frames per step so bounding
rectangles shift sharply and expose any stale pixels.  Both framebuffers are
read once per frame row-by-row through cached host staging buffers and compared
pixel-for-pixel, printing one line per frame:

```text
gpu-scene: CHECK <scene> frame N rect X Y W H picture same|differs D
```

`rect X Y W H` is the union rectangle copied from the background for frame `N`,
and `D` is the differing pixel count (`0` when `same`).  If any frame differs,
up to four mismatch coordinates are printed for that frame, remaining frames
still run, and `gpu-scene` exits with status 1.  When all frames match, it
prints `gpu-scene: PASS check-fast <scene>` and exits with status 0.

With `--profile-mem` (takes no scene name; only `-d DEVICE` is accepted),
`gpu-scene` benchmarks the GPU memory path using pairs of `BOTTOM` timestamps
with a `GHCI_STAGE_BLT` `WAIT_IDLE` barrier between the measured operation and
the second timestamp.  It measures an `empty` baseline (barrier only, not
subtracted from other rows), `fill` (`CMD_FILL_BUFFER`), `copy`
(`CMD_COPY_BUFFER`), and `rect` (`CMD_COPY_IMAGE`, 640-pixel width, 2560-byte
pitch, row count rounded to the nearest multiple of 2560 bytes) across target
sizes of `4096`, `16384`, `65536`, `262144`, and `1228800` bytes.  For
`1228800`-byte `fill` and `copy`, it also measures destination offsets `64` and
`4096` bytes; for `1228800`-byte `copy`, it additionally aligns the actual GPU
address difference between source and destination to a multiple of `0x200000`
(2 MiB) plus `0`, `8192`, and `65536` bytes.  The entire suite runs twice:
first with display scanout enabled (`display on`) and then with the CRTC
disabled via `DRM_IOCTL_MODE_SETCRTC` (`display off`), restoring the original
CRTC on exit.  Each condition runs five times and prints:

```text
gpu-scene: MEM display on|off op fill|copy|rect|empty bytes B dst-offset O src-dst-delta D min M max X cycles per64 P
```

`B` is the actual bytes transferred (`0` for `empty`; exact `rows * 2560` for
`rect`), `O` is the byte offset inside the destination buffer, `D` is the GPU
address delta `dst_va - src_va` in hex (`0x0` for `empty` and `fill`), `M` and
`X` are the minimum and maximum cycle counts across the five runs, and `P` is
`min / (B / 64)` to one decimal place (`0.0` for `empty`).  Transferred bytes
and fill patterns are verified once per case on the CPU via cached chunk reads;
any mismatch exits with status 1, otherwise it prints
`gpu-scene: PASS profile-mem` and exits with status 0.

Before printing `PASS`, `texcube` and `texcube-smooth` compare the last
rendered framebuffer against an independent analytical ray-cube CPU reference
and print one summary line:

```text
gpu-scene: COMPARE <scene> face <faces> pixels N skipped S bad B max-diff M PASS|FAIL
```

`face` lists the visible 1-based face numbers (`1..6`) that contributed
compared pixels, `pixels` is the number of interior cube pixels compared,
`skipped` counts cube pixels excluded because their 3x3 neighborhood crosses a
silhouette or face seam (plus, for `texcube`, pixels within 1/16 texel of a
texel edge), `bad` counts compared pixels exceeding the per-channel tolerance
(±2 for `texcube`, ±3 for `texcube-smooth`), and `max-diff` is the largest
per-channel absolute difference observed.  `COMPARE` passes when at least 99.9%
of compared pixels are within tolerance, compared pixels cover at least 50% of
all cube pixels, and at least one face is visible.  On `FAIL`, up to four
differing pixels are printed with coordinates, face number, expected RGB and
actual RGB, `PASS` is omitted, and `gpu-scene` exits with status 1.

The GSI1 shader sources live in `tests/gpu-scene-vs.gsi1`,
`tests/gpu-scene-fs.gsi1`, `tests/gpu-scene-tex-vs.gsi1`,
`tests/gpu-scene-tex-fs.gsi1`, and `tests/gpu-scene-tex-smooth-fs.gsi1`.  The
build compiles the pre-assembled header `tests/gpu-scene-shaders.h`; to
regenerate it from a lumiere-gpu tree:

```sh
python3 external/linux/tests/gen-gpu-scene-shaders.py --ghci-source /path/to/lumiere-gpu
```

## The card

`card.img` has a GPT, the loader before the first partition and one FAT32
partition with these files:

| File | What |
| :--- | :--- |
| `sbi.bin` | the SBI firmware |
| `mp1.dtb` | the device tree |
| `Image` | the kernel |
| `ramdisk.img` | the initial ramdisk |
| `zedbsd.cfg` | the configuration of the loader |

The configuration is the line `kernel=Image` and then one argument of the
kernel a line, `name=value`; the loader takes no other form.  `CMDLINE=` gives
the arguments, by default

    console=ttyS0,115200 earlycon=sbi rdinit=/init panic=10

With `GPU=1`, the default puts `console=tty0` before `console=ttyS0,115200`:

    console=tty0 console=ttyS0,115200 earlycon=sbi rdinit=/init panic=10

so kernel messages also appear on the display while `ttyS0` remains
`/dev/console`.  Passing `CMDLINE=` overrides this default.

The loader puts `boot0=UUID=...` before them, and the whole command line may be
1023 bytes at most.  `PCIE=1` and `GPU=1` turn on the PCI Express root port and
the GPU in the device tree of the card; both are off by default, as not every
bitstream has them, and the kernel stops at a GPU that is not there.  `GPU=1`
also needs the driver of the GPU (see [The GPU](#the-gpu)).

```sh
make -C external/linux card CARD="$PWD/my.img" \
    CMDLINE='console=ttyS0,115200 earlycon=sbi rdinit=/init panic=10 loglevel=4'
sudo dd if=build/linux/card.img of=/dev/sdX bs=4M conv=fsync
```

Replace `/dev/sdX` with the card's device, which must not be a disk you want to
keep.  `fw/mp1-bootloader/README.md` describes the card and the loader.

## The card with an ext4 root

```sh
make -C external/linux -j4 card-ext4   # build/linux/card-ext4.img
sudo dd if=build/linux/card-ext4.img of=/dev/sdX bs=4M conv=fsync
```

`card-ext4.img` has a second partition, `linux-root`, with an ext4 file system
of `ROOT_MIB=` MiB, 512 by default, and no ramdisk.  The kernel mounts that
partition itself, through the SD host driver built into it, and runs busybox
init: `rootfs/inittab` has it run `rootfs/rcS`, which remounts the root
writable and mounts `proc` and `sysfs`, and then a shell on the console.
On `reboot`, init remounts the root read-only first; `reboot -f` does not.
`CARD_EXT4=` names the image and `CMDLINE_EXT4=` gives the kernel's arguments,
by default

    console=ttyS0,115200 earlycon=sbi root=/dev/mmcblk0p2 rootfstype=ext4 rootwait=30 panic=10

With `GPU=1`, the default similarly puts `console=tty0` before
`console=ttyS0,115200`:

    console=tty0 console=ttyS0,115200 earlycon=sbi root=/dev/mmcblk0p2 rootfstype=ext4 rootwait=30 panic=10

Passing `CMDLINE_EXT4=` overrides this default.

The file system is made with `mke2fs` of e2fsprogs 1.47.1 or newer, from a tar
archive that `rootfs-tar.py` writes, so that no step needs root.

The counters of the SD host driver are in `debugfs`:

```sh
mount -t debugfs none /sys/kernel/debug
cat /sys/kernel/debug/mmc0/rx_full_reads /sys/kernel/debug/mmc0/crc_errors
```

## Getting the sources

The three submodules are optional: a clone of the repository, with or without
`--recurse-submodules`, does not get them.  `make` gets the ones it needs, and
`external/zedBSD` too if it is missing.  Linux is the large one: about 600 MB
to download and 4 GB of disk, with the patched tree, before a build.

```sh
make -C external/linux fetch       # the sources only
make -C external/linux linux-tree  # the sources and the patched kernel tree
```

If `git.kernel.org` cannot be reached, the same tag and commit are in a mirror
on GitHub:

```sh
git config submodule.external/linux/linux.url https://github.com/gregkh/linux.git
make -C external/linux fetch
```

## The patched tree

The submodule is not changed.  `make linux-tree` makes a git worktree of it in
`build/linux/src/linux` and applies the patches there with `git am`.  When the
patches or the recorded commit change, the next `make` applies them again.

Nothing made by hand in that tree is thrown away: `make` stops at a tree with
commits of its own, and at a changed tree if it would have to apply the patches
again.  To work on a patch, commit in `build/linux/src/linux` and run:

```sh
make -C external/linux refresh-patches
```

This writes `linux-patches/` again from the commits; the patches from before
are moved into a `refresh.*` directory of the outputs.

## Licenses and sources

The kernel and busybox are GPL-2.0, and so are the patches and configurations
for them in `linux-patches/` and `busybox-patches/`; no other file of this
repository holds code of theirs.  The other files here are under the zlib
License, musl is MIT, and the compiler runtime comes from zedBSD under the zlib
License.

To give the card image to others, put its sources beside it:

```sh
make -C external/linux source-bundle         # build/linux/source-bundle.tar.gz
make -C external/linux check-source-bundle   # the same, and compares the files
```

The archive holds the patched Linux tree, busybox, musl, the files of zedBSD
the compiler runtime is compiled from, the Makefiles and scripts of this
directory and of `fw/`, the two configurations and a list of the commits.  With
`GPU=1` it also holds the files of the GPU's driver, which are under the zlib
License, in the Linux tree where they were built.
Publish the archive of the same build at the same place as the image.

## Tests

`make -C external/linux check` builds, and then:

- tries the submodule check, the patching and the checks below on small files
  of its own;
- with `GPU=1`, builds `gpu-check` and `gpu-scene` (and includes both in the
  compressed-instruction check), runs the host textured-cube reference and
  comparator tests (`tests/test-gpu-scene-ref.c`) and the host `gpu-scene`
  packet-editing, target-2 descriptor and packet validation, bounding-rect,
  double- and triple-buffer dirty-rect models, triple-buffer loop ordering and
  pacing checks, memory benchmark packet, and GHCI validator checks
  (`tests/test-checks.sh`), and checks the kernel with the GPU's driver instead
  of the one without it;
- compares the `.config` of the kernel and of busybox with their fragments;
- tries the addresses and memory types of page table entries with the uncached
  alias, with the functions of the patched headers compiled for the host;
- looks for compressed instructions in the kernel, its vdso and modules,
  busybox, musl, the compiler runtime and the sample program;
- reads both card images back and compares every file of them with what it was
  made from, with the limits of the loader for the kernel and the command line;
- checks the ext4 root file system with `e2fsck`;
- fails on a warning of the builds of the kernel, its headers, the runtime and
  the sample.

`.head.text` and `.init.pi` of `vmlinux` hold data among their code, so the
object files they are linked from are looked at instead.  The warnings are
those in the logs under `build/linux/`; the log of the kernel holds every build
of that directory, so a warning stays in it until a build into a new `OUT=`.
busybox's own sources give warnings, so its build log, `log/busybox.log`, keeps
them and the check does not look at it: with gcc 14.2.0 there are 43, of which
34 discard a `const` in `sysklogd/syslogd_and_logger.c`, 4 may cut a string in
`miscutils/i2c_tools.c`, and one each is in `miscutils/less.c`,
`modutils/modutils.c`, `networking/tftp.c`, `procps/powertop.c` and
`shell/hush.c`.

`make -C fw/mp1-bootloader check` tests the card tool.

`make -C external/linux qemu-check` needs `qemu-system-riscv64` and
`qemu-riscv64`.  It builds a second kernel, in `linux-qemu/`, whose
configuration differs only in that it does not use the uncached alias, which
QEMU does not have.  It then takes about three minutes: it boots that kernel,
the ramdisk and the SBI firmware on two harts without compressed instructions,
compares programs of busybox with those of the host, keeps both harts busy for
a minute, switches between many processes for another and powers the machine
off.  QEMU has none of the devices of `mp1`, so this says nothing of the card,
the network, the bus or the alias.
