Moonphaser SoC
==============

[![License: Zlib](https://img.shields.io/badge/License-Zlib-blue.svg)](LICENSE)

`Moonphaser SoC` is a low-power desktop SoC for
[zedBSD](https://github.com/awemorris/zedBSD).  It joins a
[Sukuna RISC](https://github.com/awemorris/sukuna-risc) CPU and a
[Lumiere GPU](https://github.com/awemorris/lumiere-gpu) around one shared
memory, and comes with its own boot ROM, boot loader and SBI firmware.

It is being developed by co-design with zedBSD: the hardware, the firmware
and the operating system change together.  Everything here is under
development.

## Moonphaser SoC v1 (`mp1`)

| Part | Generation | Directory |
| :--- | :--- | :--- |
| CPU: 64-bit RISC-V (RV64G, Sv39), 2 harts | `SR1` | `rtl/mp1/mpu/` |
| GPU: Vulkan 1.3 class, GHCI 1.1 | `ATG3` | `rtl/mp1/gpu/` |
| Interconnect: AXI4, 256-bit path to the shared memory | | `rtl/mp1/axi/` |
| Boot ROM and on-chip SRAM | | `rtl/mp1/bootrom/` |
| SD card controller (4-bit SDIO, SDHC/SDXC) | | `rtl/mp1/sdio/` |
| Ethernet MAC (GMII, 1000/100M) | | `rtl/mp1/eth/` |
| PCIe root port (Gen3 x4) | | `rtl/mp1/pcierp/` |
| UART (16550) | | `rtl/mp1/uart/` |
| System registers, fan control, memory error record | | `rtl/mp1/sysregs/` |
| JTAG debug bridge | | `rtl/mp1/jtag/` |

The GPU generations are `ATG1`, `ATG2` and `ATG3`, which are `v001`, `v002`
and `v003` of the Lumiere GPU repository.

### Memory map

| Base | Size | Target |
| :--- | :--- | :--- |
| `0x0001_0000` | 32 KiB | Boot ROM (reset address) |
| `0x0002_0000` | 32 KiB | On-chip SRAM |
| `0x0200_0000` | 64 KiB | CLINT |
| `0x0C00_0000` | 64 MiB | PLIC |
| `0x1000_0000` | 4 KiB | UART |
| `0x1001_0000` | 64 KiB | System registers |
| `0x1002_0000` | 64 KiB | SD card controller |
| `0x1004_0000` | 64 KiB | Ethernet MAC |
| `0x1005_0000` | 64 KiB | PCIe root port registers |
| `0x2000_0000` | 1 MiB | GPU registers |
| `0x3000_0000` | 256 MiB | PCIe configuration space |
| `0x4000_0000` | 512 MiB | PCIe 32-bit memory |
| `0x8000_0000` | 1 GiB | Main memory, shared by the CPU and the GPU |
| `0x4_0000_0000` | 16 GiB | PCIe 64-bit memory |
| `0x8_4000_0000` | 1 GiB | Uncached alias of the main memory (CPU only) |

## Layout

```
fw/
  mp1-bootrom/        the program of the boot ROM
  mp1-bootloader/     stage 1, stage 2 and the device tree
  mp1-sbi/            the machine-mode firmware (SBI)
  mp1-common/         what the loader and the SBI share
  gpu/images/         the program of the GPU's command processor (built from
                      fw/gpu-v003 of the Lumiere GPU repository)
rtl/mp1/
  gpu/                gpu-asic/ and gpu-ultrascale+/
  mpu/                mpu-ultrascale+/, sukuna_top.v, tb/
  lib/                lib-asic/ and lib-ultrascale+/: arithmetic, memories, buses
  include/            headers of the GPU, with the GPU configuration of mp1
  axi/ bootrom/ eth/ jtag/ pcierp/ sdio/ sysregs/ uart/
boards/soc-mp1-xcku5p/  the top, the constraints and the build of the FPGA board
mk/                   the Vivado batch build
sim/lint/             stand-ins for the Xilinx primitives, for lint only
```

`gpu-asic` and `lib-asic` are for an ASIC, and the `-ultrascale+` trees for the
Xilinx UltraScale+ FPGAs.  `make lint` does not cover `gpu-asic`: Verilator
stops there on MULTIDRIVEN warnings, for registers whose bits are written in
separate always blocks.  The CPU has no ASIC tree now; it will be made again
from the FPGA one after the CPU's next revision.

`rtl/mp1/include/atg_config.vh` is the GPU configuration of mp1: one shader
unit, sized for an XCKU5P.

## Building

The firmware needs `make`, `riscv64-linux-gnu-gcc`, `dtc` and Python 3; its
tests also need mtools and a C compiler for the host.  Lint needs Verilator 5.

```sh
make            # boot ROM, boot loader and SBI firmware, into build/mp1/
make fw-check   # the firmware's tests on the host
make lint       # the RTL of the UltraScale+ trees (some minutes)
make -C rtl/mp1/mpu/tb run    # the CPU's test programs, in simulation
```

[`fw/mp1-bootloader/README.md`](fw/mp1-bootloader/README.md) tells how to
write an SD card and what the machine can boot, and
[`fw/mp1-sbi/README.md`](fw/mp1-sbi/README.md) describes the firmware.

The board top, the constraints and the Vivado build for the HamGeek XCKU5P
board are in [`boards/soc-mp1-xcku5p/`](boards/soc-mp1-xcku5p/README.md).  With
Vivado 2026.1 this makes a bitstream in about an hour:

```sh
make -C boards/soc-mp1-xcku5p all
```

The result is `build/vivado/moonphaser_xcku5p_top/moonphaser_xcku5p_top.bit`.
By default it has the CPU, the SD card, Ethernet and the UART, without the GPU
and the PCIe root port; the board's README lists the options.

Comments in this tree that name files under `spec/`, `docs/`, `include/` or
`mk/` and do not exist here mean the files of the Lumiere GPU repository.

## License

[zlib License](LICENSE).  See the headers of the files.
