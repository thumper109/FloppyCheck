# FloppyCheck

A lightweight, non-blocking **dual-drive 880 KB DD floppy formatter and verifier** for classic Amiga hardware (68000+, AmigaOS 2.04–3.2). Built with `gadtools.library` and asynchronous `trackdisk.device` I/O (`SendIO()` / `Wait()`), allowing two drives (e.g. `DF0:` and `DF1:`) to be tested and formatted concurrently while keeping the GUI responsive.

## Features
- **Concurrent Dual-Drive Testing:** Two independent drive slots (`DF0:`–`DF3:`) with separate status bars and abort controls.
- **Full Surface Verification:** Low-level formats and verifies all 160 tracks with `0xAA` and `0x55` bit patterns.
- **Silent AmigaDOS Formatting:** Automatically formats passing disks as openable `Empty:` volumes using AmigaDOS `Format`, capturing stdout directly into an internal scrollable log pane (no popup console window).
- **Classic Hardware Friendly:** Uses ~22 KB of Chip RAM for both drives active simultaneously and targets a stock Motorola 68000.

## Building (Cross-Compile on Linux)
Requires the [`m68k-amigaos-gcc`](https://github.com/AmigaPorts/m68k-amigaos-gcc) toolchain in your `PATH`:

```bash
make
```

This produces the standalone executable `FloppyCheck`. Place it alongside `FloppyCheck.info` to launch via double-click from Workbench.

## Testing with FS-UAE
Mount your project directory as a directory hard drive in FS-UAE and attach a blank 880 KB ADF to `DF0:`/`DF1:` for safe format testing without touching real floppy disks.

## License
Released under the **GNU General Public License v3.0 (GPLv3)**. See `LICENSE` for details.