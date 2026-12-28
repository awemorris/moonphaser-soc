# Linux for mp1

This directory gets the sources of Linux, busybox and musl and applies the
changes for `mp1` to them.

| Path | What | License |
| :--- | :--- | :--- |
| `linux/` | Linux v6.18.71, a submodule | GPL-2.0 |
| `linux-patches/` | patches for that kernel | GPL-2.0-only |
| `busybox/` | busybox 1.38.0, a submodule | GPL-2.0 |
| `busybox-patches/` | changes for that busybox | GPL-2.0-only |
| `musl/` | musl 1.2.6, a submodule | MIT |
| `Makefile`, `sources.sh`, `tests/` | the scripts | Zlib |

## Getting the sources

The three submodules are optional: a clone of the repository, with or without
`--recurse-submodules`, does not get them.  `make` gets the ones it needs, and
`external/zedBSD` too if it is missing.  Linux is the large one: about 600 MB
to download and 4 GB of disk, with the patched tree, before a build.

```sh
make -C external/linux fetch       # the sources only
make -C external/linux             # the sources and the patched kernel tree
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
`OUT=DIR` puts the outputs in another directory.

Nothing made by hand in that tree is thrown away: `make` stops at a tree with
commits of its own, and at a changed tree if it would have to apply the patches
again.  To work on a patch, commit in `build/linux/src/linux` and run:

```sh
make -C external/linux refresh-patches
```

This writes `linux-patches/` again from the commits; the patches from before
are moved into a `refresh.*` directory of the outputs.

## Tests

`make -C external/linux check` tries the submodule check and the patching on
small repositories of its own.  It needs no network.
