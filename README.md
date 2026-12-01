# kr232

A 32-bit teaching virtual machine: `kr216` 1.0 widened to 32-bit registers and a 4 GiB address
space, with a protected kernel mode and a host-rendered display, console, keyboard and graphics
command set shaped after `kr32`.

**Status.** The machine is implemented and the two drafts are frozen: `kr232-isa.md` and
`kr232-devices.md` are at 1.0, tagged `isa-1.0` and `devices-1.0`; milestones M0–M5 are complete.
The Windows debug gate builds the emulator, the disassembler and the guest kernel, and runs 42
CTest rows, the kernel, package and display rows included. The emulator presents its own display
through `krc::presenter` (ADR 0074) instead of relying on a debugger: `--display` opens a window or
runs the null backend, `--display-source` selects the committed frame or the terminal grid, and
`--screenshot` writes the presented image as a PPM.

| Document | Version | Holds |
|---|---|---|
| [kr232-isa.md](kr232-isa.md) | 1.0 | the machine: registers, encodings, traps, the memory map, `SYS` |
| [kr232-devices.md](kr232-devices.md) | 1.0 | device registers, the display, the guest packages |
| [kr232-plan.md](kr232-plan.md) | 0.18 | milestone scope, order and exit criteria |
| [kr232-impl.md](kr232-impl.md) | 0.1 | tasks, commands, hosts, the log and gate records |

## Check it

The spec lint is the check that the two drafts still agree with each other. Node is its only
requirement:

```sh
node tools/check-isa.mjs
```

It prints one line and exits 0 when Appendix A's encoding vectors round-trip, Appendix B covers
every first byte, Appendix C tiles the 4 GiB map, both device page tables tile their window, and
every table is well formed.

## Build it

The host build needs CMake 3.28 or newer, Ninja, and MSVC on Windows or GCC on Linux. It links the
installed `krc::display`, `krc::vmcli` and `krc::presenter` packages from the compiler prefix
(`KR232_KRC_PREFIX`; a headless-only machine can configure with `-DKR232_WITH_PRESENTER=OFF`). The
guest kernel and the test fixtures also need `krc` and `krld` from the sibling `krcompiler` tree.
From a Visual Studio developer environment on Windows:

```sh
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug -j 10
ctest --preset windows-msvc-debug
```

`scripts/gate-windows.ps1` is the one-command gate: it runs the lint, configures and builds the
host tree, runs the default suite, and with `-Krc` and `-Krld` it also builds the kernel tree and
runs its 42 rows. On Linux, `bash scripts/gate-linux.sh linux-gcc-debug` runs the same checks
against `krc` and `krld` on `PATH`. `AGENTS.local.md` carries the host and toolchain notes;
`kr232-impl.md` §1 carries every preset and the mirror rule.

## Read next

[AGENTS.md](AGENTS.md) carries the standing rules; [AGENTS.local.md](AGENTS.local.md) carries this
repository's own. The two drafts are the authority for the machine, the plan for the milestones, and
the implementation plan for the work in front of you.
