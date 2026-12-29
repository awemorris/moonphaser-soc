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
| `0002` | non-cacheable memory through the uncached alias of the RAM (`CONFIG_RISCV_UNCACHED_ALIAS`), the changes to the page table headers of `arch/riscv` and `arch/riscv/mm/uncached-alias.c` | the Svpbmt memory types in `arch/riscv/include/asm/pgtable-64.h` |
| `0003` | a test of that alias, `lib/test_riscv_uncached_alias.c` | `lib/test_free_pages.c`, a test run while the module is loaded |
| `0004` | the Ethernet MAC, `drivers/net/ethernet/lumiere/mp1-gmac.c` | `drivers/net/ethernet/litex/litex_liteeth.c`, a small platform network driver; NAPI and descriptor rings as network drivers in general use them |
| `0005` | the PCI Express root port, `drivers/pci/controller/pcie-mp1.c` | `drivers/pci/controller/plda/pcie-plda-host.c`, an MSI parent domain with a chained handler; `drivers/pci/controller/pcie-mediatek-gen3.c`, a parent domain that masks its own vectors |
| `0006` | the build of the GPU's driver, `CONFIG_DRM_GHCI` and `drivers/gpu/drm/ghci/Kconfig`; the driver itself is not in the patch | the DRM drivers' entries in `drivers/gpu/drm/Kconfig` and `Makefile` |

`mp1.config` is the configuration of the kernel.  With `GPU=1` the settings of
`gpu.config` take the place of those of the same symbols.  With `VENDOR_GPU=1`
the settings of `vendor-gpu.config` take the place of those of the same
symbols for out-of-tree vendor GPU modules without DRM.  `test.config` is
added by `make test-modules`, which builds the test of `0003`; the kernel on the
card does not hold the test.
