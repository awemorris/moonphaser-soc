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

## Target frequency

On the XCKU5P (`-2` speed grade) the target is **400 MHz** for both the CPU and
the GPU.  The clocks in the sections below are those of revisions that have run
on the board so far.

## Releases for the board

Each tag below is a revision that has run on a board, with the CPU, the GPU and
the operating system it ran with as submodules.  To build one and run it,
follow [the board's README](boards/soc-mp1-xcku5p/README.md#build-and-run).
For the GPU alone, as a PCIe card, take a tag of
[Lumiere GPU](https://github.com/awemorris/lumiere-gpu#releases-for-the-board)
instead.

| Tag | Board | CPU / GPU clock | CPU | GPU | OS | Vulkan | Runs | Vivado |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| [`mp1-xcku5p-200mhz`](https://github.com/awemorris/moonphaser-soc/tree/mp1-xcku5p-200mhz) | HamGeek XCKU5P | 200 / 200 MHz | [`5c4c6d04`](https://github.com/awemorris/sukuna-risc/tree/5c4c6d04f753d4f7cc89bb67603d48becaa243a5) | [`a4e8121c`](https://github.com/awemorris/lumiere-gpu/tree/a4e8121c6b2c9905ec1730ab0bed43cbf9699826) | [`984f007a`](https://github.com/awemorris/zedBSD/tree/984f007a9faf0dedccb1884f77bf0d76c2f55de7) | 1.0 | zedBSD on two harts, desktop on HDMI, Vulkan programs, Ethernet at 1000 Mbps | 2026.1 |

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
  sukuna-risc/        the CPU, a submodule of the Sukuna RISC repository
  lumiere-gpu/        the GPU, a submodule of the Lumiere GPU repository
  zedBSD/             the operating system, a submodule of the zedBSD repository
  linux/              Linux, busybox and musl (optional submodules) and the
                      changes for mp1; see external/linux/README.md;
                      the 3D demo is in external/linux/tests/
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

The CPU, the GPU and the operating system are git submodules, each at a commit
of its public repository.  Get them with the clone, or afterwards:

```sh
git clone --recurse-submodules --shallow-submodules https://github.com/awemorris/moonphaser-soc.git
git submodule update --init --depth 1      # in a clone made without them
```

GitHub's "Download ZIP" does not contain the submodules.

The submodules of Linux, busybox and musl under
[`external/linux/`](external/linux/README.md) are optional: these commands do
not get them, and `make -C external/linux` does.

Do not change the files under `external/` here: a change belongs to the
repository it comes from.  To take another version, check out its commit in
the submodule and commit the new reference:

```sh
git -C external/lumiere-gpu fetch origin main
git -C external/lumiere-gpu checkout COMMIT
git add external/lumiere-gpu
make external-check
```

`make external-check` checks that each submodule is at the recorded commit
without changes, that the commit is in the main branch or a tag of the public
repository, and that the CPU's copy of the library is the same as the GPU's.
An optional submodule is checked when it has been fetched, and its commit must
be the one of a tag.

## Building

The firmware needs `make`, `riscv64-linux-gnu-gcc`, `dtc` and Python 3; its
tests also need mtools and a C compiler for the host.  Lint needs Verilator 5,
the testbenches Icarus Verilog too, and `board-tcl-check` Tcl.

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
and the PCIe root port; the board's README lists the options, and
[tells how to build and run](boards/soc-mp1-xcku5p/README.md#build-and-run) the
SoC with the GPU and zedBSD.

Comments in this tree that name files under `spec/`, `docs/`, `include/` or
`mk/` and do not exist here mean the files in `external/lumiere-gpu/`.

## License

[zlib License](LICENSE).  See the headers of the files.
