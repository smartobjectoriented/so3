/*
 * Copyright (C) 2014-2019 Daniel Rossier <daniel.rossier@heig-vd.ch>
 * Copyright (C) 2017 Alexandre Malki <alexandre.malki@heig-vd.ch>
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

#include <errno.h>
#include <heap.h>
#include <list.h>
#include <log.h>
#include <pipe.h>
#include <process.h>
#include <vfs.h>
#include <schedule.h>
#include <signal.h>
#include <string.h>

/*
 * Get the other end (extremity) based on a gfd.
 */
static int otherend(uint32_t gfd)
{
	struct pipe_desc *pd = (struct pipe_desc *) vfs_get_priv(gfd);

	if (!pd)
		return -EINVAL;

	return ((pd->gfd[0] == gfd) ? pd->gfd[1] : pd->gfd[0]);
}

/*
 * Check if the pipe is full
 */
bool pipe_full(pipe_desc_t *pd)
{
	return (((pd->pos_write + 1) % PIPE_SIZE) == pd->pos_read);
}

/*
 * Check if the pipe is empty
 */
bool pipe_empty(pipe_desc_t *pd)
{
	return (pd->pos_write == pd->pos_read);
}

/*
 * Read some bytes from the pipe associated to @gfd
 * @suspend tells if the thread must be suspended if there is no data (actually,
 * it may be the case that the thread has already consumed some bytes, in this case
 * it will proceed with the available bytes).
 * Returns 0 when there is nothing to read, which is end of file once the
 * writer is gone.
 * The pd->lock mutex is hold by the calling function.
 */
static int pipe_read_byte(int gfd, char *value, bool suspend)
{
	pipe_desc_t *pd = (pipe_desc_t *) vfs_get_priv(gfd);

	/* While no data to read, place thread in waiting state */
	while (suspend && pipe_empty(pd) && (otherend(gfd) != -1)) {
		/* Release the lock, we will wait for available bytes or a termination. */
		mutex_unlock(&pd->lock);

		wait_for_completion(&pd->wait_for_writer);

		/* Re-acquiring the lock before proceeding. */
		mutex_lock(&pd->lock);
	}

	if (pipe_empty(pd))
		return 0;

	value[0] = ((char *) pd->pipe_buf)[pd->pos_read]; /* Read value from buffer */

	/* Update circular read index */
	pd->pos_read = (pd->pos_read + 1) % PIPE_SIZE;

	return 1; /* One byte read successfully */
}

static int pipe_read(int gfd, void *buffer, int count)
{
	int pos, ret;
	bool first;
	pipe_desc_t *pd = (pipe_desc_t *) vfs_get_priv(gfd);

	/* Sanity checks*/
	if (!buffer || (count <= 0)) {
		return -EPIPE;
	}

	mutex_lock(&pd->lock);

	first = true;
	pos = 0;
	do {
		ret = pipe_read_byte(gfd, (char *) buffer + pos, first);

		first = false;

		if (ret)
			pos++;

	} while (ret && (pos < count));

	complete(&pd->wait_for_reader);

	mutex_unlock(&pd->lock);

	return pos; /* Effective number of read bytes */
}

/*
 * Write some bytes into the pipe associated to @gfd
 *
 * The pipe_desc lock is hold before at the entry of this function.
 */
static int pipe_write_byte(pipe_desc_t *pd, int gfd, char value)
{
	/*
	 * While no empty locations, place thread in waiting state. A wake-up
	 * may be a stale credit (every read completes wait_for_reader, even
	 * when it freed no space), so loop until there is actually room;
	 * only give up when the read end is closed.
	 */

	while (pipe_full(pd) && (otherend(gfd) != -1)) {
		/* Let a reader asleep on an empty pipe drain what is already written. */
		complete(&pd->wait_for_writer);

		mutex_unlock(&pd->lock);

		wait_for_completion(&pd->wait_for_reader);

		mutex_lock(&pd->lock);
	}

	if (pipe_full(pd))
		/* No readers left, error */
		return -1;

	((char *) pd->pipe_buf)[pd->pos_write] = value; /* Set new buffer value */

	/* Update circular write index */
	pd->pos_write = (pd->pos_write + 1) % PIPE_SIZE;

	return 1; /* 1 bytes successfully written */
}

static int pipe_write(int gfd, const void *buffer, int count)
{
	int pos, ret;
	pipe_desc_t *pd = (pipe_desc_t *) vfs_get_priv(gfd);

	/* Do Sanity checks */
	if (!buffer || (count <= 0)) {
		return -EPIPE;
	}

	mutex_lock(&pd->lock);

	/* Nobody can ever read what would be written now. */
	if (otherend(gfd) == -1) {
		mutex_unlock(&pd->lock);
		goto broken;
	}

	for (pos = 0; pos < count; pos++) {
		ret = pipe_write_byte(pd, gfd, *((char *) buffer + pos));
		if (ret < 0)
			break;
	}

	/* Waking up sleeping threads */
	complete(&pd->wait_for_writer);

	mutex_unlock(&pd->lock);

	/* A reader gone in the middle of the write leaves a short count. */
	if (pos)
		return pos; /* Effective number of written bytes */

broken:
#ifdef CONFIG_IPC_SIGNAL
	sys_do_kill(current()->pcb->pid, SIGPIPE);
#endif
	return -EPIPE;
}

/* 
 * Close the reader or writer when the refcount is equal to 0.
 */
static int pipe_close(int gfd)
{
	struct pipe_desc *pd = vfs_get_priv(gfd);
	uint32_t opflags = vfs_get_access_mode(gfd);
	int other_gfd;
	void *privdata;

	privdata = vfs_get_priv(gfd);
	ASSERT(privdata != NULL);

	/* Remember the other end now: otherend() resolves it through
	 * pd->gfd[], and once this end's slot is cleared below it would
	 * report -1 and free the pipe while the other end is still open.
	 */

	other_gfd = otherend(gfd);

	/* Mark this end closed before signalling the other side, so a woken
	 * reader or writer observes the closed end in its wait condition and
	 * stops waiting instead of sleeping again on a credit nobody will ever
	 * re-issue.
	 */

	if (pd->gfd[0] == gfd)
		pd->gfd[0] = -1;
	else
		pd->gfd[1] = -1;

	if (opflags == O_RDONLY)
		complete(&pd->wait_for_reader);

	if (opflags == O_WRONLY)
		complete(&pd->wait_for_writer);

	/* If there is no reader/writer anymore, we can destroy the pipe. */
	if (other_gfd == -1) {
		free(pd->pipe_buf);
		free(pd); /* Finally, free the main pipe descriptor */
	}

	return 0;
}

/*
 * Pipe file operations
 */
struct file_operations pipe_fops = { .read = pipe_read, .write = pipe_write, .close = pipe_close };

/*
 * @brief This is the syscall interface
 *
 * @return an array of two file descriptors (in/out) to access the pipe.
 */

SYSCALL_DEFINE1(pipe, int *, pipefd)
{
	/* Allocated two file descriptor */
	pipe_desc_t *pd = (struct pipe_desc *) memalign(sizeof(pipe_desc_t), 2);

	if (!pd) {
		printk("%s: heap overflow...\n", __func__);
		kernel_panic();
	}
	memset(pd, 0, sizeof(pipe_desc_t));

	/* Init internal structure members */

	mutex_init(&pd->lock);

	mutex_lock(&pd->lock);

	pd->pipe_buf = malloc(PIPE_SIZE);
	if (pd->pipe_buf == NULL) {
		return -ENOMEM;
	}

	init_completion(&pd->wait_for_reader);
	init_completion(&pd->wait_for_writer);

	/* For next part use functions available in
	 * the vfs file.
	 * */

	/* Register ops in the gfd table
	 * open file descriptor for both side of
	 * the pipe 
	 * */
	pipefd[0] = vfs_open(NULL, &pipe_fops, VFS_TYPE_PIPE);
	pipefd[1] = vfs_open(NULL, &pipe_fops, VFS_TYPE_PIPE);

	/* Keep a reference to the two gfd of this pipe:
	 * set the global fd inside the pipe descriptor
	 * for both side of the pipe
	 * */
	pd->gfd[0] = vfs_get_gfd(pipefd[0]);
	pd->gfd[1] = vfs_get_gfd(pipefd[1]);

	/* Set direction of the pipes
	 * Set access mode to to both side:
	 * One side is read only, the other write only
	 * */
	vfs_set_access_mode(pd->gfd[0], O_RDONLY);
	vfs_set_access_mode(pd->gfd[1], O_WRONLY);

	/* Set private data of both global fds to
	 * pd to not loose track of the structure
	 */
	vfs_set_priv(pd->gfd[0], pd);
	vfs_set_priv(pd->gfd[1], pd);

	mutex_unlock(&pd->lock);

	return 0;
}

/**
 * Simple pipe2 implementation ignoring flags for aarch64.
 */
SYSCALL_DEFINE2(pipe2, int *, pipefd, int, flags)
{
	if (flags != 0) {
		LOG_WARNING("Flags not supported.\n");
		return -ENOSYS;
	}

	return sys_do_pipe(pipefd);
}
