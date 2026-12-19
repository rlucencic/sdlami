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
     64 MB Z3), and Pi 5 smoke test `a3000`. Left: **Amiga 4000** (68040 /
     68EC030, AGA, A4000 IDE, Kickstart 3.0/3.1, and the 53 A4000 demo
     RP9s).
