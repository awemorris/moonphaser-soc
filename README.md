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

## On the board

The RTL of revision `9d087dea`, built with the GPU and without the PCIe root
port, has run on the HamGeek XCKU5P board on 2026-12-28, with the two harts and
the GPU at 200 MHz.  With an SD card of zedBSD and the firmware of the same
revision:

- it starts from the boot ROM through the loader and the SBI firmware to a login;
- Vulkan test programs (a compute shader, a clear, a copy and a triangle) give
  the expected pixels and words;
- the zedBSD desktop, with its file manager and terminal, shows on the HDMI
  display;
- Ethernet at 1000 Mbps answers pings without a loss, and 32 MiB go each way
  over TCP without an error.  It is slow: about 25 Mbit/s in and 19 Mbit/s out;
- four programs check floating-point results for 300 seconds on the two harts
  without an error.

After these the memory error record was empty.

What was added since that revision is checked by lint and simulation only.  In
a build without the PCIe root port it changes no function of the RTL: the bits
16 to 8 of the system registers' `STATUS`, which tell about the root port, read
as zero there, as before.

Not seen on the board yet:

- a PCIe device behind the root port.  An earlier revision with the root port
  has run without a card, and its status bits told that there was no reference
  clock;
- long runs under load with both harts, longer than the 300 seconds above;
- Ethernet at 100 Mbps.

## Moonphaser SoC v1 (`mp1`)

| Part | Generation | Directory |
| :--- | :--- | :--- |
| CPU: 64-bit RISC-V (RV64G, Sv39), 2 harts | `SR1` | `external/sukuna-risc/rtl/` |
| GPU: Vulkan 1.3 class, GHCI 1.1 | `ATG3` | `external/lumiere-gpu/rtl/gpu/` |
| Interconnect: AXI4, 256-bit path to the shared memory | | `rtl/mp1/axi/` |
| Boot ROM and on-chip SRAM | | `rtl/mp1/bootrom/` |
| SD card controller (4-bit SDIO, SDHC/SDXC) | | `rtl/mp1/sdio/` |
| Ethernet MAC (GMII, 1000/100M) | | `rtl/mp1/eth/` |
| PCIe root port (Gen3 x4) | | `rtl/mp1/pcierp/` |
| UART (16550) | | `rtl/mp1/uart/` |
| System registers, fan control, memory error record | | `rtl/mp1/sysregs/` |
| JTAG debug bridge | | `rtl/mp1/jtag/` |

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
external/
  sukuna-risc/        the CPU, a git subtree of the Sukuna RISC repository
  lumiere-gpu/        the GPU, a git subtree of the Lumiere GPU repository
fw/
  mp1-bootrom/        the program of the boot ROM
  mp1-bootloader/     stage 1, stage 2 and the device tree
  mp1-sbi/            the machine-mode firmware (SBI)
  mp1-common/         what the loader and the SBI share
rtl/mp1/              the SoC's own blocks:
                      axi/ bootrom/ eth/ jtag/ pcierp/ sdio/ sysregs/ uart/
boards/soc-mp1-xcku5p/  the top, the constraints and the build of the FPGA board
sim/                  the SoC's testbenches (sim/run.sh)
tools/mp1-jtag/       the host program of the JTAG debug bridge
mk/                   the Vivado batch build and its tests
```

The CPU's RTL is `external/sukuna-risc/rtl/mpu-ultrascale+/` and
`sukuna_top.v`; the GPU's is `external/lumiere-gpu/rtl/gpu/atg3-ultrascale+/`,
with the library of arithmetic, memories and buses in its `lib/`.  The SoC
reads the library of the GPU; the CPU's own copy of it (also in a `lib/`) is
only compared with it.

### The external repositories

Do not change the files under `external/` here: a change belongs to the CPU's
or the GPU's repository.  To take a newer version from there, with a clean
working tree:

```sh
git subtree pull --squash --prefix external/sukuna-risc URL-or-path main
git subtree pull --squash --prefix external/lumiere-gpu URL-or-path main
make external-check
```

`make external-check` checks that `external/` is what the last pull brought and
that the CPU's copy of the library is the same as the GPU's.

## Building

The firmware needs `make`, `riscv64-linux-gnu-gcc`, `dtc` and Python 3; its
tests also need mtools and a C compiler for the host.  Lint needs Verilator 5,
the testbenches Icarus Verilog too, and `board-tcl-check` Tcl.  A clone needs
no further step: the external repositories are part of it.

```sh
make                  # boot ROM, boot loader and SBI firmware, into build/mp1/
make fw-check         # the firmware's tests on the host
make lint             # the RTL: peripherals, CPU, GPU and board top (some minutes)
make sim              # the SoC's testbenches
make board-tcl-check  # board.tcl and the Vivado scripts, without Vivado
make -C external/sukuna-risc/tb run    # the CPU's test programs, in simulation
```

`make gpu-config` makes the GPU's configuration header
(`external/lumiere-gpu/include/atg_config.vh`, not in git) for the GPU on this
board; the targets that need it do so.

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
`mk/` and do not exist here mean the files in `external/lumiere-gpu/`.

## License

[zlib License](LICENSE).  See the headers of the files.
