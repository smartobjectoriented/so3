#!/bin/bash

set -e

echo "-------------------mount ramfs ---------------"

# mount the rootfs
mkdir -p fs

DEVLOOP=$(sudo losetup --partscan --find --show ./rootfs.fat)

if ! sudo mount ${DEVLOOP}p1 fs; then
	sudo losetup -d ${DEVLOOP}
	exit 1
fi
