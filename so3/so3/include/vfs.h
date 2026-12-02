/*
 * Copyright (C) 2014-2019 Daniel Rossier <daniel.rossier@heig-vd.ch>
 * Copyright (C) 2017 Xavier Ruppen <xavier.ruppen@heig-vd.ch>
 * 
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 */

#ifndef VFS_H
#define VFS_H

/* File access mode flags */
#define O_SEARCH O_PATH
#define O_EXEC O_PATH

#define O_ACCMODE (03 | O_SEARCH)
#define O_RDONLY 00
#define O_WRONLY 01
#define O_RDWR 02

/* Operating mode flags */

#define O_CREAT 0100
#define O_EXCL 0200
#define O_NOCTTY 0400
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_NONBLOCK 04000
#define O_DSYNC 010000
#define O_SYNC 04010000
#define O_RSYNC 04010000
/* These four differ between the ARM and the generic (x86_64) Linux ABI. */

#ifdef CONFIG_ARCH_X86_64
#define O_DIRECTORY 0200000
#define O_NOFOLLOW 0400000
#else
#define O_DIRECTORY 040000
#define O_NOFOLLOW 0100000
#endif
#define O_CLOEXEC 02000000

#define O_ASYNC 020000
#ifdef CONFIG_ARCH_X86_64
#define O_DIRECT 040000
#define O_LARGEFILE 0100000
#else
#define O_DIRECT 0200000
#define O_LARGEFILE 0400000
#endif
#define O_NOATIME 01000000
#define O_PATH 010000000
#define O_TMPFILE 020040000
#define O_NDELAY O_NONBLOCK

/* fcntl command and args for masking CLOEXEC */
#define F_SETFD 2
#define FD_CLOEXEC 1

#define MAX_FDS 128

#define FILENAME_MAX 100

#define STDIN 0
#define STDOUT 1
#define STDERR 2

/* Types of lseek whence */
#define SEEK_SET 0 /* seek relative to beginning of file */
#define SEEK_CUR 1 /* seek relative to current file position */
#define SEEK_END 2 /* seek relative to end of file */
#define SEEK_DATA 3 /* seek to the next data */
#define SEEK_HOLE 4 /* seek to the next hole */
#define SEEK_MAX SEEK_HOLE

/* Types of entry */
#define VFS_TYPE_FILE 0
#define VFS_TYPE_DIR 1

#define VFS_TYPE_PIPE 2
#define VFS_TYPE_IO 3 /* stdin/stdout/stderr */

#define VFS_TYPE_DEV_FB 4 /* framebuffer device */
#define VFS_TYPE_DEV_INPUT 5 /* input device (e.g. mouse) */
#define VFS_TYPE_DEV_CHAR 6 /* Generic character device */
#define VFS_TYPE_DEV_SOCK 7 /* Sockets */
#define VFS_TYPE_DEV_NIC 8 /* Network Interface Cards (NIC) */

/* Device type (borrowed from Linux) */
#define DT_UNKNOWN 0
#define DT_FIFO 1 /* Like pipe */
#define DT_CHR 2 /* Char device */
#define DT_DIR 4 /* DIR entry */
#define DT_BLK 6 /* Block device */
#define DT_REG 8 /* Regular file */
#define DT_LNK 10 /* Symbolic link */
#define DT_SOCK 12 /* Socket device */

/* mmap flags options  */
#define MAP_ANONYMOUS 0x20 /* don't use a file */

/* Special value for dirfd used to indicate openat
   should use the current working directory. */
#define AT_FDCWD (-100)

/* unlinkat() flag: operate on a directory (rmdir) rather than a file. */
#define AT_REMOVEDIR 0x200

/* Return error values */
#define MAP_FAILED ((void *) -1) /* mmap fail */

#ifndef __ASSEMBLY__

#include <generated/autoconf.h>
#include <types.h>
#include <stat.h>
#include <dirent.h>
#include <syscall.h>

typedef uint32_t mode_t;

struct iovec {
	void *iov_base;
	size_t iov_len;
};

#define iovec iovec

struct file_operations {
	int (*open)(int fd, const char *path);
	int (*close)(int fd);
	int (*read)(int fd, void *buffer, int count);
	int (*write)(int fd, const void *buffer, int count);
	off_t (*lseek)(int fd, off_t off, int whence);
	int (*ioctl)(int fd, unsigned long cmd, unsigned long args);
	int (*readdir)(int fd, struct dirent *dent);
	int (*mkdir)(int fd, void *);
	int (*stat)(const char *path, struct stat *st);
	int (*mmap)(int fd, addr_t virt_addr, uint32_t page_count, off_t offset);
	int (*unlink)(int fd, void *);
	int (*rename)(const char *oldpath, const char *newpath);
	int (*utime)(const char *path, time_t mtime);
	int (*mount)(const char *);
	int (*unmount)(const char *);
	void (*clone)(int fd);
};

struct fd {
	/* Filename */
	char *filename;

	/*  FD number */
	uint32_t val;
	uint32_t flags_operating_mode;
	uint32_t flags_access_mode;
	uint32_t flags_open;
	uint32_t type;

	/* Reference counter to keep the object alive when greater than 0. */
	uint32_t ref_count;

	/* List of callbacks */
	struct file_operations *fops;

	/* Private data of fd */
	void *priv;
};

typedef enum {

	FS_FAT,
	FS_DEV,
	MAX_FS_REGISTERED,
} filesystems_t;

/* Syscall accessible from userspace */

struct timespec; /* for utimensat() below */

SYSCALL_DECLARE(openat, int dirfd, const char *filename, int flags, mode_t mode)
SYSCALL_DECLARE(open, const char *filename, int flags, mode_t mode);
SYSCALL_DECLARE(read, int fd, void *buffer, size_t count);
SYSCALL_DECLARE(write, int fd, const void *buffer, size_t count);
SYSCALL_DECLARE(getdents64, int fd, struct dirent *buf, size_t count);
SYSCALL_DECLARE(close, int fd);
SYSCALL_DECLARE(dup, int oldfd);
SYSCALL_DECLARE(dup2, int oldfd, int newfd);
SYSCALL_DECLARE(dup3, int oldfd, int newfd, int flags);
SYSCALL_DECLARE(stat64, const char *path, struct stat64 *st);
SYSCALL_DECLARE(fstatat64, int fd, const char *filename, struct stat64 *statbuf, int flag);
SYSCALL_DECLARE(newfstatat, int fd, const char *filename, struct stat *statbuf, int flag);
SYSCALL_DECLARE(mmap, addr_t start, size_t length, int prot, int flags, int fd, off_t offset);
SYSCALL_DECLARE(mmap2, addr_t start, size_t length, int prot, int flags, int fd, off_t pgoffset);
SYSCALL_DECLARE(ioctl, int fd, unsigned long cmd, unsigned long args);
SYSCALL_DECLARE(lseek, int fd, off_t off, int whence);
SYSCALL_DECLARE(_llseek, int fd, unsigned long offset_high, unsigned long offset_low, off_t *result, unsigned whence);
SYSCALL_DECLARE(writev, unsigned long fd, const struct iovec *vec, unsigned long vlen);
SYSCALL_DECLARE(readv, unsigned long fd, const struct iovec *vec, unsigned long vlen);
SYSCALL_DECLARE(fcntl, unsigned int fd, unsigned int cmd, unsigned long arg);
SYSCALL_DECLARE(chdir, const char *path);
SYSCALL_DECLARE(getcwd, char *buf, size_t size);
SYSCALL_DECLARE(mkdirat, int dirfd, const char *path, mode_t mode);
SYSCALL_DECLARE(unlinkat, int dirfd, const char *path, int flags);
SYSCALL_DECLARE(renameat, int olddirfd, const char *oldpath, int newdirfd, const char *newpath);
SYSCALL_DECLARE(renameat2, int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags);

#ifdef CONFIG_ARCH_X86_64
SYSCALL_DECLARE(stat, const char *path, struct stat *st);
SYSCALL_DECLARE(lstat, const char *path, struct stat *st);
SYSCALL_DECLARE(mkdir, const char *path, mode_t mode);
SYSCALL_DECLARE(rmdir, const char *path);
SYSCALL_DECLARE(unlink, const char *path);
SYSCALL_DECLARE(rename, const char *oldpath, const char *newpath);
#endif
SYSCALL_DECLARE(utimensat, int dirfd, const char *path, const struct timespec *times, int flags);

/* Special tv_nsec values for utimensat() (matching Linux/musl). */
#define UTIME_NOW 0x3fffffff
#define UTIME_OMIT 0x3ffffffe

/* VFS common interface */

/* Longest absolute path the VFS manipulates (must be >= PCB_CWD_MAX). */
#define VFS_PATH_MAX 256

char *vfs_get_filename(int gfd);
int vfs_get_gfd(int localfd);
struct file_operations *vfs_get_fops(uint32_t gfd);
int vfs_refcount(int gfd);
void vfs_init(void);
int vfs_open(const char *filename, struct file_operations *fops, uint32_t type);
int vfs_close(int gfd);
void vfs_set_priv(int gfd, void *data);
void *vfs_get_priv(int gfd);
int vfs_clone_fd(int *gfd_src, int *gfd_dst);

uint32_t vfs_get_access_mode(int gfd);
uint32_t vfs_get_open_mode(int gfd);
uint32_t vfs_get_operating_mode(int gfd);

void vfs_set_access_mode(int gfd, uint32_t flags_access_mode);
int vfs_set_open_mode(int gfd, uint32_t flags_open_mode);
int vfs_set_operating_mode(int gfd, uint32_t flags_operating_mode);

#endif /* __ASSEMBLY__ */

#endif /* VFS_H */
