# Linux for mp1

This directory gets the sources of Linux, busybox and musl, applies the changes
for `mp1` to them, and builds the Linux kernel, musl and a C compiler for
programs on `mp1`.

| Path | What | License |
| :--- | :--- | :--- |
| `linux/` | Linux v6.18.71, a submodule | GPL-2.0 |
| `linux-patches/` | patches and the configuration of that kernel | GPL-2.0-only |
| `busybox/` | busybox 1.38.0, a submodule | GPL-2.0 |
| `busybox-patches/` | changes for that busybox | GPL-2.0-only |
| `musl/` | musl 1.2.6, a submodule | MIT |
| `Makefile`, `*.sh`, `check-objects.py`, `runtime/`, `tests/` | the scripts and the compiler wrapper | Zlib |

## What is needed

The cross compiler of Debian or Ubuntu, `gcc-riscv64-linux-gnu`, which brings
its binutils; this tree was built with gcc 14.2.0.  `CROSS=` takes another
prefix.  The kernel build also needs a compiler for the host, `make`, `flex`,
`bison` and `bc`, and the checks need `/usr/bin/python3`.

## Building

```sh
make -C external/linux -j4         # the kernel, musl and the compiler
make -C external/linux -j4 check   # the same, then the tests on the host
```

| Target | What it makes, in `build/linux/` |
| :--- | :--- |
| `kernel`, `modules` | `linux/arch/riscv/boot/Image`, `linux/vmlinux` and the modules |
| `musl` | musl in `musl/` |
| `runtime` | the compiler runtime, `runtime/libmp1rt.a`, and `bin/mp1-linux-cc` |

`OUT=DIR` puts the outputs in another directory.

The harts of `mp1` have no compressed instructions, and the libraries of a
RISC-V host compiler do.  So the userland uses none of them:

```sh
build/linux/bin/mp1-linux-cc -O2 -o hello hello.c
```

`mp1-linux-cc` is the cross gcc for `rv64imafd_zicsr_zifencei`, linking
statically with musl and with a compiler runtime compiled from the sources of
`external/zedBSD` in place of `libgcc`.  It compiles C only.

The configuration of the kernel is `linux-patches/mp1.config`, the whole of
what is chosen: the build makes `.config` from it with `allnoconfig` and stops
if a line of it did not take effect.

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

## Tests

`make -C external/linux check` builds, and then:

- tries the submodule check, the patching and the checks below on small files
  of its own;
- compares `.config` with `linux-patches/mp1.config`;
- looks for compressed instructions in the kernel, its vdso and modules, musl,
  the compiler runtime and a sample program (`tests/sample.c`);
- fails on a warning of the builds of the kernel, the runtime and the sample.

`.head.text` and `.init.pi` of `vmlinux` hold data among their code, so the
object files they are linked from are looked at instead.  The warnings are
those in the logs under `build/linux/`; the log of the kernel holds every build
of that directory, so a warning stays in it until a build into a new `OUT=`.
