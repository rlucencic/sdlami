# sdlami to do

Proposed work. Changes to the Amiga itself go into
[esp32ami](https://github.com/rlucencic/esp32ami)'s core
(`components/amiga`); its `TODO.md` has the core's and the boards' lists.
This one is the desktop's.

Where it stands (2026-12-19): the A500, A2000 and A600 (OCS/ECS, a 68000 at
7.09 MHz) and the A1200 (AGA, a 68EC020 at 14.19 MHz), Kickstart 1.2 to 3.1
and AROS, the same machines as on the boards.

1. **The Amiga 3000 and 4000** (the user's request, 2026-12-19). Desktop
   first, as sdltt's TT and Falcon and sdlpc's 386: behind a flag in
   esp32ami's core, so the boards' objects stay as they are; whether the
   Tab5 can run them is a later question. What it takes:
   - **The CPUs**: the A3000's 68030 at 16 or 25 MHz with a 68881 or
     68882, the A4000's 68040 at 25 MHz (the A4000/030's 68EC030).
     esp32emu's Musashi has the 68030 with its MMU and FPU (sdlmac3,
     sdltt); its 68040 (the FPU's subset, the 040's MMU and caches) is
     untried. The core's chip bus slots and its translating core are the
     68000's and the 68EC020's.
   - **32-bit memory**: the motherboard's fast RAM behind Ramsey (up to
     16 MB) and Zorro III RAM above 16 MB; the core's map is 24-bit today.
   - **The A3000**: ECS (the core has it), Fat Gary and Buster, SCSI
     through the SDMAC and a WD33C93 (esp32emu's `components/scsi` has the
     disks, as sdltt's TT uses them), its battery-backed clock.
   - **The A4000**: AGA (the A1200's), its own IDE port (Gayle's drive at
     the A4000's addresses), its clock.
   - **Kickstart**: the A3000's and A4000's 3.1 (and the A3000's 2.04, the
     A4000's 3.0) from `~/sdlemu/amiga/roms/`; the setup screen's Model
     row with the Kickstart and RAM rows following it, as sdltt's Model row.
   - **Checks**: the 53 A4000 demo RP9s esp32ami's survey left out of
     scope (Z3 RAM and the 68040), Workbench 3.1 from a hard disk image,
     a system information tool naming the CPU, FPU and chips.
   - **A3000 done (2026-12-19)**: 68030 at 25 MHz + 68882 FPU, 32-bit
     motherboard Fast RAM (up to 16 MB via Ramsey `$0F`), Zorro III Fast
     RAM (`None` / 16 / 32 / 64 MB via Autoconfig), Fat Gary (`$90`),
     RP5C01A RTC, SuperDMAC + WD33C93A SCSI, Kickstart 2.04 (37.175) and
     3.1 (40.68). Checked: Workbench 3.1 and 2.05, SCSI RDB `.hdf`
     (`DH0: 49M`, 0 errors), SysInfo 4.4 (68030, 68882, MMU, ECS Agnus
     2 MB, ECS Denise, Ramsey `$F`, Gary `$90`, Clock FOUND, 6.66 MIPS),
     AmigaTestKit 1.21, 80 MB total Fast RAM (`avail`: 16 MB motherboard +
     64 MB Z3), and Pi 5 smoke test `a3000`.
   - **A4000 done (2026-12-19)**: 68040 at 25 MHz with built-in FPU
     (`M68K_RUNTIME_040`, 68040 `CACR` `0x80008000` mask, `CINV`/`CPUSH`
     `$F4xx`, `PFLUSH`/`PTEST` `$F500-$F57F`, 4-byte `$41000000` IDLE
     `FSAVE` frame), AGA (Alice 2 MB + Lisa), Ramsey `$0F`, Fat Gary `$90`,
     RP5C01A RTC, A4000 IDE at `$DD2020`, up to 16 MB motherboard + 64 MB
     Zorro III Fast RAM, Kickstart 3.0 (39.106) and 3.1 (40.68). Checked:
     Workbench 3.1 on Kickstart 3.1 and 3.0, A4000 IDE RDB `.hdf`
     (`DH0: 49M`, 0 errors), SysInfo 4.4 (`68040`, `68040` FPU `3.86 MFlops`,
     `68040` MMU, `AGA ALICE - 2Meg`, `AGA LISA CHIP`, `Ramsey rev $F`,
     `Gary rev $90`, `CLOCK FOUND`), 80 MB total Fast RAM, and Pi 5 smoke
     test `a4000`.
   - **Amix on the A3000 (2026-12-22/23, the user's request)**: Amiga
     UNIX 2.03 installed from its two floppies and its tape onto a new
     400 MB SCSI disk (root 367 MB ufs, swap 30 MB, boot 2 MB), booted
     from it to `login:`. The tape is a SIMH .tap (esp32ami's
     `tools/mktap.py` from archive.org's 27 files) in the SDMAC's new tape
     drive at ID 4: CD0: takes a `.tap` on the A3000. On the way:
     Musashi's 68030 (accesses over a page's end, PC-relative faults as
     data faults, instruction faults' stages, a table walk's limit, the
     ATC's write protection: esp32emu's CLAUDE.md), the WD33C93A's 85h
     after 16h by EDI, the tape's QIC-02 sense bytes. Amix takes no year
     past 1999 (`date: bad conversion` at boot): since 2026-12-23 the
     setup screen's Clock year row has **Before 2000**, the clock showing
     the last year before 2000 with this year's calendar (1998 for 2026;
     the core's `rtc_before_2000`, esp32ami's CLAUDE.md), and Amix boots
     with the clock's date (checked in sdlami and the host build;
     `/etc/clkzone` set to `:CET` gives the host's hour, GMT otherwise).
     What's left: the archive.org tape's
     gnusrc (file 25) is cut short, so it is left out; 2.1 needs its own
     tape (the 2.1 floppies install the 2.03 tape's system, kernel and
     all, and 2.1p2a wants a 2.1 kernel); the A4000 can't run it (Amix
     knows the A3000's and A2091's SCSI and the 68030 alone).
   - **A4000 demo RP9 survey done (2026-12-19)**: wired `a-3000`/`a-4000`
     and Z3 RAM in `rp9.c` and `sdlami`, and added 68040 `PFLUSH`/`PFLUSHA`/
     `PTEST` (`$F500-$F57F`) in Musashi's `m68k_op_1111()` (fixing the
     `8000 000B` Line-1111 Guru from `workbench-311.hdf`'s `68040.library`).
     All 53 A4000 demo RP9s from `Amiga Files/Titles/Demoscene` surveyed
     with `workbench-311.hdf`: **0 crashes / 0 Gurus**, 45+ actively
     running AGA + 68040 + Z3 visuals & audio (including *Starstruck*,
     *Alien 2*, *Silkcut*, *Ocean Machine*, *Perfect Circle*, *Magia*,
     *Aphrodisiae*, *Concrete*, *Nexus 7*, *Tribute*), and the remainder
     completing cleanly back to Workbench during the warp window.

## Roadmap (2026-12-30)

- [x] Add IPF (SPS) floppy image support. (Done 2026-12-30: CAPS/SPS IPF chunk & block-stream decoder converting directly into `UAE-1ADF` raw MFM tracks in `esp32ami/floppy.c`; `.ipf` extension in `sdlami`.)
- [x] Add serial over TCP (`SERDAT`/`SERDATR` + `INT_RBF` in `esp32ami`, TCP `127.0.0.1:2330` in `sdlami`, done 2026-12-30).
- [x] Add MIDI over TCP. (Done 2026-12-30: Paula serial port bridged to TCP `127.0.0.1:2334` for MIDI alongside `127.0.0.1:2330` for serial in `sdlami`.)
- [x] Add RTG / Picasso96 graphics card for A3000/A4000 high-res Workbench. (Done 2026-12-30: Ingenieurbüro Helfrich Piccolo SD64 / Cirrus Logic CL-GD5434 4 MB Zorro III RTG card with Autoconfig RAM+Reg boards, 8/15/16/24/32bpp modes, 2D BitBLT engine, hardware cursor, and monitor switch in `esp32ami/rtg.c` + `sdlami`.)
- [x] Verify untested DMS compression modes (quick, medium, deep, heavy 1). (Already validated in `esp32ami/docs/architecture.md#dms-compression-mode-validation-2026-11-23` against DiskMasher 1.01/1.11 and xDMS 1.3.2.)
