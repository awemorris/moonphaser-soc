# Moonphaser SoC v1 — the configuration of zedBSD for the SD card (make card)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

PLATFORM := mp1

# The GPU, the Vulkan library and its test programs, and the desktop.
CONFIG_DRIVER_GPU := y
CONFIG_DRIVER_FDT_GHCI := y
CONFIG_USERLAND_PROGRAMS += libwayland-client libvulkan libwayland \
	vkcompute vkstage mview wayland terminal files textedit

CONFIG_DRIVER_MP1_ETHERNET := y

# A small card with its root on the card itself: no ramdisk and no swap.
RAMDISK_ROOT_MIB := 0
MP1_BOOT_MIB := 129
ROOT_MIB := 128
ROOT_INODES := 8192
SWAP_MIB := 0

# Both harts.
MP1_BOOTARGS = rootpart=PARTLABEL=zedBSD-root-sd cpus=2
