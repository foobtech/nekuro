#!/bin/sh
# Build build/nekuro.img: GPT disk with one EFI system partition.
set -e
mkdir -p build
objs=""
for src in bootloader/boot.c kernel/kernel.c kernel/fs.c kernel/shell.c kernel/pmm.c kernel/proc.c kernel/crypt.c kernel/edit.c kernel/pci.c kernel/usb.c kernel/net.c kernel/ehci.c kernel/save.c kernel/arch/x86_64/arch.c kernel/arch/x86_64/acpi.c; do
    obj=build/$(basename $src .c).obj
    clang --target=x86_64-unknown-windows -ffreestanding -fno-builtin -fshort-wchar -mno-red-zone \
        -mgeneral-regs-only -fno-stack-protector -mstack-probe-size=65536 -O1 -Wall -c $src -o $obj
    objs="$objs $obj"
done
lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /out:build/BOOTX64.EFI $objs
img=build/nekuro.img
rm -f $img; truncate -s 32M $img
sgdisk -n 1:2048:+14M -t 1:ef00 -c 1:EFI \
    -n 2:0:0 -t 2:6E656B75-726F-4673-A001-6B75726F6673 -c 2:nekuro-data $img >/dev/null
mformat -i $img@@1M -T $((14*2048)) -h 64 -s 32 ::
mmd -i $img@@1M ::/EFI ::/EFI/BOOT
mcopy -i $img@@1M build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI
echo "built $img"
