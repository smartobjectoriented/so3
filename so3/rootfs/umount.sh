#!/bin/bash

set -e

sudo umount fs

# Only this image's loop devices: losetup -D would detach every one on the
# host.

for dev in $(sudo losetup --noheadings --output NAME --associated ./rootfs.fat); do
	sudo losetup -d "$dev"
done

rmdir fs
