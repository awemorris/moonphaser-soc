#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Starts the kernel, the initial ramdisk and the SBI firmware on QEMU's virt
machine with harts that have no compressed instructions, and works at the shell.

    qemu-check.py --sbi F --image F --ramdisk F --cpio-tool F --work DIR
        --release VERSION --compressed F --unaligned F --switch F [--seconds N]

QEMU's machine has none of the devices of mp1, so this checks the instructions
the programs are made of and the calls between kernel and firmware, nothing of
the card, the network or the bus.  The whole run takes 400 seconds at most.
"""

import argparse
import os
import re
import select
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
LIMIT = 400
PROMPT = b"~ # "

# What the kernel says when something is wrong.
TROUBLE = re.compile(r"oops|stall|bug:|warning|hung|panic|call trace", re.IGNORECASE)

# The harts of mp1 are rv64imafd with cache block operations and Sv39.
CPU = ",".join(["rv64", "sv39=on"] + [name + "=false" for name in (
    "c", "v", "h", "zba", "zbb", "zbc", "zbs", "sstc", "zicboz", "zicbop", "zicond", "zfa", "zawrs", "svadu")])


class CheckError(Exception):
    """The machine did not do what the check waits for."""


class Machine:
    """QEMU, with the console of its machine."""

    def __init__(self, args, ramdisk, log):
        self.end = time.monotonic() + LIMIT
        self.text = b""
        self.log = log.open("wb")
        self.process = subprocess.Popen(
            ["qemu-system-riscv64", "-name", "mp1-linux-check", "-machine", "virt", "-smp", "2", "-m", "1G",
             "-cpu", CPU, "-display", "none", "-monitor", "none", "-serial", "stdio", "-no-reboot",
             "-bios", args.sbi, "-kernel", args.image, "-initrd", str(ramdisk),
             "-append", "console=ttyS0,115200 earlycon=sbi rdinit=/init"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def wait(self, pattern, what):
        """Returns the match of pattern in what the console says next."""
        while True:
            match = re.search(pattern, self.text)
            if match:
                self.text = self.text[match.end():]
                return match
            left = self.end - time.monotonic()
            if left <= 0:
                raise CheckError("no %s in %d seconds" % (what, LIMIT))
            if select.select([self.process.stdout], [], [], min(left, 1))[0]:
                data = os.read(self.process.stdout.fileno(), 65536)
                if not data:
                    raise CheckError("the machine stopped before %s" % what)
                self.log.write(data)
                self.log.flush()
                self.text += data

    def type(self, line):
        """Types a line at the shell."""
        self.process.stdin.write(line.encode() + b"\n")
        self.process.stdin.flush()

    def run(self, command):
        """Runs a short command and returns its output and status."""
        # The console repeats the line, which has no digits after the word.  The
        # shell breaks a line of 80 characters, which would hide the end.
        if len(PROMPT) + len(command) + len("; echo status=$?") >= 80:
            raise CheckError("the command is too long: " + command)
        self.type(command + "; echo status=$?")
        match = self.wait(rb"(?s)status=\$\?\r*\n(.*?)status=(\d+)\r*\n", "end of " + command)
        self.wait(re.escape(PROMPT), "prompt")
        return match.group(1).decode(errors="replace").replace("\r", ""), int(match.group(2))

    def stop(self):
        """Ends QEMU if it still runs."""
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        self.log.close()


def make_ramdisk(args, work):
    """Appends the programs of the check to the ramdisk of the card."""
    listing = work / "list"
    files = [("applets.sh", HERE / "qemu/applets.sh"), ("load.sh", HERE / "qemu/load.sh"),
             ("compressed", args.compressed), ("unaligned", args.unaligned), ("switch", args.switch)]
    listing.write_text("dir /test 0755 0 0\n" + "".join("file /test/%s %s 0755 0 0\n" % (name, os.path.abspath(path)) for name, path in files))
    added = subprocess.run([args.cpio_tool, str(listing)], stdout=subprocess.PIPE, check=True).stdout
    ramdisk = work / "ramdisk.img"
    # The kernel takes archives one after another, each from a multiple of 4.
    first = Path(args.ramdisk).read_bytes()
    ramdisk.write_bytes(first + bytes(-len(first) % 4) + added)
    return ramdisk


def checks(machine, args):
    """Does the steps and yields the name, the result and what was seen of each."""
    machine.wait(re.escape(PROMPT), "prompt")
    machine.run("dmesg -n 1")

    text, _ = machine.run("uname -r; nproc")
    yield "release and harts", text.split() == [args.release, "2"], text

    text, _ = machine.run("grep '^isa' /proc/cpuinfo")
    bases = re.findall(r"rv64([a-z]*)", text)
    yield "no compressed instructions in the harts", len(bases) == 2 and all("c" not in base for base in bases), text

    begin = time.monotonic()
    text, _ = machine.run("date +%s; sleep 10; date +%s")
    passed = time.monotonic() - begin
    times = [int(word) for word in text.split()]
    yield "the clock", len(times) == 2 and times[1] - times[0] in (10, 11) and 9 < passed < 13, "%s%.1f s here" % (text, passed)

    text, status = machine.run("mp1-sample")
    yield "mp1-sample", status == 0, text

    text, status = machine.run("mkdir /tmp/applets; sh /test/applets.sh /tmp/applets")
    data = tempfile.mkdtemp(prefix="applets.", dir=args.work)
    host = subprocess.run(["sh", str(HERE / "qemu/applets.sh"), data], capture_output=True, text=True, check=True).stdout
    different = [line for line in text.splitlines() if line not in host.splitlines()]
    yield "%d programs of busybox" % len(host.splitlines()), status == 0 and text == host, "\n".join(different)

    text, status = machine.run("sh /test/load.sh %d" % args.seconds)
    numbers = "".join("%d\n" % number for number in range(1, 1000001)).encode()
    wanted = subprocess.run(["sha256sum"], input=numbers, capture_output=True, check=True).stdout.decode().split()[0]
    yield "both harts for %d seconds" % args.seconds, status == 0 and wanted in text, text

    text, status = machine.run("/test/compressed")
    yield "a compressed instruction stops a program", status == 128 + 4, "%sstatus %d" % (text, status)

    text, status = machine.run("/test/unaligned")
    yield "loads and stores at every place", status == 0, text

    text, status = machine.run("/test/switch %d" % args.seconds)
    yield "32 processes at the same addresses for %d seconds" % args.seconds, status == 0, text

    text, _ = machine.run("dmesg")
    lines = [line for line in text.splitlines() if TROUBLE.search(line)]
    yield "nothing wrong in the kernel's messages", "Linux version" in text and not lines, "\n".join(lines)

    machine.type("poweroff -f")
    machine.process.wait(timeout=20)
    yield "power off", machine.process.returncode == 0, "status %d" % machine.process.returncode


def main():
    """Runs the check and returns the exit status."""
    parser = argparse.ArgumentParser(usage="qemu-check.py options")
    for option in ("sbi", "image", "ramdisk", "cpio-tool", "work", "release", "compressed", "unaligned", "switch"):
        parser.add_argument("--" + option, required=True)
    parser.add_argument("--seconds", type=int, default=60)
    args = parser.parse_args()
    work = Path(args.work)
    work.mkdir(parents=True, exist_ok=True)

    # The program with compressed instructions must run where they exist.
    if subprocess.run(["qemu-riscv64", args.compressed], check=False).returncode != 0:
        print("qemu-check: %s does not run on a hart with compressed instructions" % args.compressed, file=sys.stderr)
        return 1

    failed = 0
    machine = Machine(args, make_ramdisk(args, work), work / "console.txt")
    try:
        for name, good, seen in checks(machine, args):
            print("%s: %s" % ("ok" if good else "FAILED", name), flush=True)
            if not good:
                failed += 1
                print(seen)
    except (CheckError, subprocess.TimeoutExpired, BrokenPipeError) as error:
        print("FAILED: %s" % error)
        failed += 1
    finally:
        machine.stop()
    print("qemu-check: %s; the console is in %s" % ("%d failed" % failed if failed else "all passed", work / "console.txt"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
