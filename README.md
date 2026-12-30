```
               __
   ____  ___  / /____  ___________
  / __ \/ _ \/ //_/ / / / ___/ __ \
 / / / /  __/ ,< / /_/ / /  / /_/ /
/_/ /_/\___/_/|_|\__,_/_/   \____/
```

A from-scratch, non-Linux operating system for x86_64 UEFI PCs, with its own
file system (kurofs) and its own language (`.nk`). Early days: expect bugs.

## What works
- UEFI boot, framebuffer console using the firmware font
- Shell with pipes, redirects, wildcards, history, Tab completion and an editor
- Users, passwords, permissions, background processes
- kurofs, saved to a USB drive (xHCI and EHCI drivers)
- Wired networking on Realtek RTL8111/8168: DHCP, DNS, `ping`
- `nkc0`, a small bootstrap compiler for `.nk` (aarch64 and x86_64)

## Not there yet
Separate user-space processes (drivers and the shell are still in the kernel),
the aarch64 port, `kuropkg`, an installer, Wi-Fi. The kernel is C until `nkc`
can build it.

## Build
    sudo apt install clang lld make mtools gdisk
    make img        # build/nekuro.img
    make test       # compiler self-test

## Run
Flash `build/nekuro.img` to a spare USB stick (**this erases it**, including any
saved nekuro files) and boot it with Secure Boot off. It also boots in QEMU with
OVMF firmware.

`tools/kurofs.py` reads and writes a nekuro drive from Linux.
