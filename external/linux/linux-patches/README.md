# Patches for Linux

The files `NNNN-*.patch` here are applied, in the order of their names, to the
commit of the `linux/` submodule, in a worktree of it (see
[`../README.md`](../README.md)).  They are changes to the Linux kernel and are
licensed under GPL-2.0-only, as the kernel is.

Nothing of them is to be copied into the zlib-licensed parts of this
repository.

| Patch | What it adds | Linux code its shape follows |
| :--- | :--- | :--- |
| `0001` | the SD host controller, `drivers/mmc/host/mp1-sdio.c` | `drivers/mmc/host/mmc_spi.c`, a request run to its end in `->request` |
