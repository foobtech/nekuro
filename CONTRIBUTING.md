# Contributing

1. Fork the repository on GitHub and clone your fork.
2. Make a branch: `git checkout -b fix-something`
3. Change one thing at a time. Run `make img` and `make test`.
4. Boot it (QEMU or a spare USB stick) and check your change.
5. Push the branch and open a pull request. Say what you tested and on what.

## Where things are
- `bootloader/` UEFI loader and image script
- `kernel/` console, shell, file system, drivers; CPU code in `kernel/arch/`
- `compiler/` nkc0
- `bin/` programs written in `.nk`
- `tools/` host-side tools

## Style
- Small and readable beats clever. No new dependencies without discussing it.
- No bundled fonts or images.
- Command names follow what's common across operating systems.
- Code that writes to disks must say what it can overwrite, and needs testing
  on a spare drive.

## Bugs
Open an issue with the version (`uname -r`), your hardware, the steps, and a
photo of the screen if it panicked.
