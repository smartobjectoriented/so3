/*
 * Copyright (C) 2014-2019 Daniel Rossier <daniel.rossier@heig-vd.ch>
 * Copyright (C) 2016-2017 Alexandre Malki <alexandre.malki@heig-vd.ch>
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

#include <common.h>
#include <errno.h>
#include <log.h>

#include <fat/fat.h>
#include <fat/ff.h>
#include <dirent.h>
#include <heap.h>

#include <device/timer.h>
#include <device/serial.h>
#include <device/rtc.h>

#define TYPE_FILE 0
#define TYPE_FOLDER 1

#define MOUNT_LATER 0
#define MOUNT_NOW 1

/*
 * The epoch of FAT timestamp is 1980.
 *     :  bits :     value
 * date:  0 -  4: day	(1 -  31)
 * date:  5 -  8: month	(1 -  12)
 * date:  9 - 15: year	(0 - 127) from 1980
 * time:  0 -  4: sec	(0 -  29) 2sec counts
 * time:  5 - 10: min	(0 -  59)
 * time: 11 - 15: hour	(0 -  23)
 */
#define SECS_PER_MIN 60
#define SECS_PER_HOUR (60 * 60)
#define SECS_PER_DAY (SECS_PER_HOUR * 24)
/* days between 1.1.70 and 1.1.80 (2 leap days) */
#define DAYS_DELTA (365 * 10 + 2)
/* 120 (2100 - 1980) isn't leap year */
#define YEAR_2100 120
#define IS_LEAP_YEAR(y) (!((y) & 3) && (y) != YEAR_2100)

/* Linear day numbers of the respective 1sts in non-leap years. */
static time_t days_in_year[] = {
	/* Jan  Feb  Mar  Apr  May  Jun  Jul  Aug  Sep  Oct  Nov  Dec */
	0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 0, 0, 0,
};

struct stream {
	DIR dir_ctx;
};

struct fat_entry {
	/* Type of entry */
	int tentry;

	/* O_APPEND: every write goes to the end of the file */
	bool append;

	union {
		FIL file;
		struct stream dir;
	} entry;
};

struct fat_mount {
	int mounted;
	FATFS mp;
};

static struct fat_mount volumes[4];

static int fresult_to_errno(FRESULT result)
{
	switch (result) {
	case FR_OK:
		return ESUCCESS;

	case FR_DISK_ERR:
	case FR_NOT_READY:
	case FR_NOT_ENABLED:
	case FR_NO_FILESYSTEM:
	case FR_MKFS_ABORTED:
	case FR_TIMEOUT:
		return EIO;

	case FR_NO_FILE:
	case FR_NO_PATH:
		return ENOENT;

	case FR_DENIED:
	case FR_LOCKED:
		return EACCES;

	case FR_WRITE_PROTECTED:
		return EROFS;

	case FR_EXIST:
		return EEXIST;

	case FR_NOT_ENOUGH_CORE:
		return ENOMEM;

	case FR_TOO_MANY_OPEN_FILES:
		return EMFILE;

	case FR_INT_ERR:
	case FR_INVALID_NAME:
	case FR_INVALID_OBJECT:
	case FR_INVALID_DRIVE:
	case FR_INVALID_PARAMETER:
	default:
		return EINVAL;
	}
}

static int open_fat_file(int fd, const char *path, struct fat_entry *ptrent)
{
	uint32_t flags = vfs_get_open_mode(fd);
	uint8_t fat_flags = 0;
	FRESULT rc;

	flags |= vfs_get_access_mode(fd);
	flags |= vfs_get_operating_mode(fd);

	/* O_CREAT alone opens an existing file as is; O_TRUNC is applied below,
	 * so that it also truncates a file opened without O_CREAT. */

	if (O_CREAT & flags)
		fat_flags |= (O_EXCL & flags) ? FA_CREATE_NEW : FA_OPEN_ALWAYS;
	else
		fat_flags |= FA_OPEN_EXISTING;

	/* At least */
	fat_flags |= FA_READ;

	if ((O_WRONLY | O_RDWR) & flags)
		fat_flags |= FA_WRITE;

	rc = f_open(&ptrent->entry.file, path, fat_flags);
	if (rc)
		return -fresult_to_errno(rc);

	if ((O_TRUNC & flags) && (fat_flags & FA_WRITE)) {
		rc = f_truncate(&ptrent->entry.file);
		if (rc) {
			f_close(&ptrent->entry.file);
			return -fresult_to_errno(rc);
		}
	}

	ptrent->append = !!(O_APPEND & flags);

	return 0;
}

/* @brief: This remove the last occurence the char '/'
 * at the end of a string */
static void last_delim_remove(char *path)
{
	int len = strlen(path);

	if (len <= 0) {
		return;
	}

	while (path[len] == '/') {
		if (&path[len] == path) {
			break;
		}

		path[len] = '\0';
		len--;
	}
}

/* This function was in part taken from linux */
static void time_fat_fat2so3(unsigned short date, unsigned short time, struct timespec *ts)
{
	time_t second, day, leap_day, month, year;

	year = date >> 9;
	month = max(1, (date >> 5) & 0xf);
	day = max(1, date & 0x1f) - 1;

	leap_day = (year + 3) / 4;
	if (year > YEAR_2100) /* 2100 isn't leap year */
		leap_day--;
	if (IS_LEAP_YEAR(year) && month > 2)
		leap_day++;

	second = (time & 0x1f) << 1;
	second += ((time >> 5) & 0x3f) * SECS_PER_MIN;
	second += (time >> 11) * SECS_PER_HOUR;
	second += (year * 365 + leap_day + days_in_year[month] + day + DAYS_DELTA) * SECS_PER_DAY;

#if 0
	if (!sbi->options.tz_set)
		second += sys_tz.tz_minuteswest * SECS_PER_MIN;
	else
		second -= sbi->options.time_offset * SECS_PER_MIN;
#endif

	ts->tv_sec = second;
	ts->tv_nsec = 0;
}

int fat_read(int fd, void *buffer, int count)
{
	struct fat_entry *ptrent = (struct fat_entry *) vfs_get_priv(fd);
	FRESULT rc = FR_OK;
	int bread = 0;

	if (!ptrent) {
		LOG_ERROR("Error while reading fd %d\n", fd);
		return -EBADFD;
	}

	if (ptrent->tentry != TYPE_FILE) {
		return -EINVAL;
	}

	if ((rc = f_read(&ptrent->entry.file, buffer, count, (unsigned *) &bread))) {
		return -fresult_to_errno(rc);
	}

	return bread;
}

int fat_write(int fd, const void *buffer, int count)
{
	struct fat_entry *ptrent = (struct fat_entry *) vfs_get_priv(fd);
	FRESULT rc = 0;
	int bwritten = 0;

	if (!ptrent) {
		LOG_ERROR("Error while writing fd %d\n", fd);
		return -1;
	}

	if (ptrent->tentry != TYPE_FILE) {
		return -EINVAL;
	}

	if (ptrent->append && (rc = f_lseek(&ptrent->entry.file, f_size(&ptrent->entry.file))))
		return -fresult_to_errno(rc);

	if ((rc = f_write(&ptrent->entry.file, buffer, count, (unsigned *) &bwritten))) {
		return -fresult_to_errno(rc);
	}

	if ((rc = f_sync(&ptrent->entry.file))) {
		return -fresult_to_errno(rc);
	}

	return bwritten;
}

/* @brief This function will open a file or folder depending on the
 *		kind of type provided
 *
 */
int fat_open(int fd, const char *path)
{
	struct fat_entry *ptrent;
	FRESULT res;
	int rc;
	uint32_t open_flags = vfs_get_open_mode(fd);

	ptrent = (struct fat_entry *) malloc(sizeof(struct fat_entry));
	if (!ptrent) {
		LOG_CRITICAL("%s: heap overflow...\n", __func__);
		kernel_panic();
	}

	switch (open_flags & O_DIRECTORY) {
	case O_DIRECTORY:
		/* This is a directory */
		last_delim_remove((char *) path);
		if ((res = f_opendir(&ptrent->entry.dir.dir_ctx, path))) {
			rc = -fresult_to_errno(res);
			goto open_fail;
		}

		ptrent->tentry = TYPE_FOLDER;
		break;
	default:
		/* Default is a file */
		if ((rc = open_fat_file(fd, path, ptrent))) {
			goto open_fail;
		}

		ptrent->tentry = TYPE_FILE;
		break;
	}

	vfs_set_priv(fd, (void *) ptrent);
	return 0;

open_fail:
	free(ptrent);
	return rc;
}

int fat_close(int fd)
{
	FRESULT rc;
	struct fat_entry *ptrent = (struct fat_entry *) vfs_get_priv(fd);

	switch (ptrent->tentry) {
	case TYPE_FILE:
		if ((rc = f_close(&ptrent->entry.file))) {
			return -fresult_to_errno(rc);
		}
		break;
	case TYPE_FOLDER:
		if ((rc = f_closedir(&ptrent->entry.dir.dir_ctx))) {
			return -fresult_to_errno(rc);
		}
		break;
	default:
		return -EBADFD;
	}

	free(ptrent);
	return 0;
}

int fat_mount(const char *mount_point)
{
	int i;
	FRESULT rc = 0;

	for (i = 0; i < ARRAY_SIZE(volumes); i++) {
		if (!volumes[i].mounted) {
			if ((rc = f_mount(&volumes[i].mp, mount_point, MOUNT_NOW))) {
				LOG_ERROR("Error %d while mounting volume %s\n", rc, mount_point);
				return -fresult_to_errno(rc);
			}

			return 0;
		}
	}

	/* FIXME : find appropriate errno */
	return -1;
}

int fat_unmount(const char *mount_point)
{
	return 0;
}

/*
 * Read the next directory entry into dent. Returns 1 when an entry was
 * stored, 0 at the end of the directory, a negative errno on error.
 */

int fat_readdir(int fd, struct dirent *dent)
{
	struct fat_entry *ptrent = (struct fat_entry *) vfs_get_priv(fd);
	DIR *tmp_dir;
	FILINFO fno;
	char *fn;
	FRESULT rc;

	if (ptrent->tentry != TYPE_FOLDER)
		return -ENOTDIR;

	tmp_dir = &ptrent->entry.dir.dir_ctx;

	rc = f_readdir(tmp_dir, &fno);
	if (rc)
		return -fresult_to_errno(rc);

	LOG_DEBUG("altname = %s , fname = %s\n", fno.altname, fno.fname);
	if (fno.fname[0] == 0)
		return 0;

	/* Depending if altname or fname is used */
	fn = *fno.fname ? fno.fname : fno.altname;
	memset(dent, 0, sizeof(*dent));

	if (fno.fattrib & AM_DIR)
		dent->d_type = DT_DIR;
	else
		dent->d_type = DT_REG;

	strcpy(dent->d_name, fn);

	return 1;
}

int fat_unlink(int fd, void *path)
{
	FRESULT res;

	(void) fd;

	if (!path)
		return -EINVAL;

	/* f_unlink removes a file or an *empty* directory (FR_DENIED on a
	 * non-empty one), which gives rm / rmdir their expected semantics. */
	if ((res = f_unlink((const char *) path)))
		return -fresult_to_errno(res);

	return 0;
}

int fat_mkdir(int fd, void *path)
{
	FRESULT res;

	(void) fd;

	if (!path)
		return -EINVAL;

	if ((res = f_mkdir((const char *) path)))
		return -fresult_to_errno(res);

	return 0;
}

int fat_rename(const char *oldpath, const char *newpath)
{
	FRESULT res;

	if (!oldpath || !newpath)
		return -EINVAL;

	if ((res = f_rename(oldpath, newpath)))
		return -fresult_to_errno(res);

	return 0;
}

/*
 * Convert Unix epoch seconds (UTC) to the FAT date/time word pair. Uses the
 * standard civil-from-days algorithm; clamps to 1980-01-01 (FAT epoch) below.
 */
static void epoch_to_fat(uint32_t epoch, WORD *fdate, WORD *ftime)
{
	uint32_t rem = epoch % 86400;
	int hh = rem / 3600, mm = (rem % 3600) / 60, ss = rem % 60;
	long z = (long) (epoch / 86400) + 719468;
	long era = (z >= 0 ? z : z - 146096) / 146097;
	unsigned long doe = z - era * 146097;
	unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	long y = (long) yoe + era * 400;
	unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	unsigned long mp = (5 * doy + 2) / 153;
	unsigned long d = doy - (153 * mp + 2) / 5 + 1;
	unsigned long m = mp < 10 ? mp + 3 : mp - 9;

	y += (m <= 2);

	if (y < 1980) {
		y = 1980;
		m = 1;
		d = 1;
		hh = mm = ss = 0;
	}

	*fdate = (WORD) (((y - 1980) << 9) | (m << 5) | d);
	*ftime = (WORD) ((hh << 11) | (mm << 5) | (ss >> 1));
}

/* FatFS timestamp hook (FF_FS_NORTC == 0): current time for written objects. */
DWORD get_fattime(void)
{
	WORD fdate, ftime;
	uint32_t epoch = rtc_get_time();

	if (epoch == 0) /* no RTC: a fixed but valid FAT timestamp (1980-01-01) */
		return (DWORD) 0x00210000;

	epoch_to_fat(epoch, &fdate, &ftime);

	return ((DWORD) fdate << 16) | ftime;
}

int fat_utime(const char *path, time_t mtime)
{
	FILINFO fno;
	FRESULT res;

	if (!path)
		return -EINVAL;

	memset(&fno, 0, sizeof(fno));
	epoch_to_fat((uint32_t) mtime, &fno.fdate, &fno.ftime);

	if ((res = f_utime(path, &fno)))
		return -fresult_to_errno(res);

	return 0;
}

int fat_stat(const char *path, struct stat *st)
{
	FILINFO finfo;
	struct timespec tm;
	int res;

	if (!path || !st) {
		return -EINVAL;
	}

	memset(st, 0, sizeof(struct stat));

	if ((res = f_stat(path, &finfo))) {
		return -fresult_to_errno(res);
	}

	time_fat_fat2so3(finfo.fdate, finfo.ftime, &tm);
	st->st_mtime = tm.tv_sec;
	st->st_size = finfo.fsize;
	st->st_mode = (finfo.fattrib & AM_DIR) ? S_IFDIR : S_IFREG;

	return 0;
}

/* Request an ioctl from user space */
static int fat_ioctl(int fd, unsigned long cmd, unsigned long args)
{
	int rc;

	switch (cmd) {
	case TIOCGWINSZ:
		rc = serial_gwinsize((struct winsize *) args);
		break;
	default:
		rc = -EINVAL;
		break;
	}

	return rc;
}

/**
 * lseek implementation for FAT filesystem
 * @whence can have the following value:
 *
 * - SEEK_SET        seek relative to beginning of file
 * - SEEK_CUR        seek relative to current file position
 * - SEEK_END        seek relative to end of file
 * - SEEK_DATA       seek to the next data
 * - SEEK_HOLE       seek to the next hole
 *
 * Upon  successful  completion,  lseek() returns the resulting offset location as measured in bytes
 * from the beginning of the file. On error, a negative error code is returned.
 *
 */
static off_t fat_lseek(int fd, off_t off, int whence)
{
	struct fat_entry *ptrent = (struct fat_entry *) vfs_get_priv(fd);
	FRESULT ret;
	uint32_t eof, cur;

	if (!ptrent)
		return -EBADF;

	/* A directory can only be rewound (rewinddir()). */

	if (ptrent->tentry == TYPE_FOLDER) {
		if ((whence != SEEK_SET) || (off != 0))
			return -EINVAL;

		ret = f_rewinddir(&ptrent->entry.dir.dir_ctx);
		return ret ? -fresult_to_errno(ret) : 0;
	}

	/* Get the size of the file (eof) */
	eof = ptrent->entry.file.obj.objsize;

	/* Get the current position */
	cur = ptrent->entry.file.fptr;

	switch (whence) {
	case SEEK_END:
		off += eof;
		break;

	case SEEK_CUR:
		/*
			 * Here we special-case the lseek(fd, 0, SEEK_CUR)
			 * position-querying operation.  Avoid rewriting the "same"
			 * f_pos value back to the file because a concurrent read(),
			 * write() or lseek() might have altered it
			 */
		if (off == 0)
			return ptrent->entry.file.fptr;

		off += cur;
		if (off >= eof) {
			return -EINVAL;
		}
		break;

	case SEEK_DATA:
		if (off >= eof)
			return -ENXIO;
		break;

	case SEEK_HOLE:
		/*
			 * There is a virtual hole at the end of the file, so as long as
			 * offset isn't i_size or larger, return i_size.
			 */
		if (off >= eof)
			return -ENXIO;
		off = eof;
		break;
	}

	ret = f_lseek(&ptrent->entry.file, off);
	if (ret) {
		return -fresult_to_errno(ret);
	}

	return off;
}

static struct file_operations fatops = { .open = fat_open,
					 .close = fat_close,
					 .read = fat_read,
					 .write = fat_write,
					 .mount = fat_mount,
					 .readdir = fat_readdir,
					 .stat = fat_stat,
					 .ioctl = fat_ioctl,
					 .mkdir = fat_mkdir,
					 .unlink = fat_unlink,
					 .rename = fat_rename,
					 .utime = fat_utime,
					 .lseek = fat_lseek };

struct file_operations *register_fat(void)
{
	return &fatops;
}
