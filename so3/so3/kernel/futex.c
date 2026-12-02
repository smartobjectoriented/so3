/*
 * Copyright (C) 2025 Jean-Pierre Miceli <jean-pierre.miceli@heig-vd.ch>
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

#include <process.h>
#include <heap.h>
#include <errno.h>
#include <futex.h>
#include <delay.h>
#include <signal.h>

/*
 * A thread blocked on a futex. It records the futex it is queued on, since a
 * requeue may move it to another one while it sleeps.
 */

typedef struct {
	struct list_head list;
	tcb_t *tcb;
	futex_t *futex;
} futex_waiter_t;

static futex_t *futex_lookup(pcb_t *pcb, uint32_t *futex_w, bool create)
{
	futex_t *futex;

	list_for_each_entry(futex, &pcb->futex, list)
		if ((uintptr_t) futex_w == futex->key)
			return futex;

	if (!create)
		return NULL;

	futex = (futex_t *) calloc(1, sizeof(futex_t));
	if (futex == NULL)
		BUG();

	futex->key = (uintptr_t) futex_w;

	INIT_LIST_HEAD(&futex->f_element);
	list_add_tail(&futex->list, &pcb->futex);

	return futex;
}

/* The last waiter gone, so goes the futex. */

static void futex_put(futex_t *futex)
{
	if (list_empty(&futex->f_element)) {
		list_del(&futex->list);
		free(futex);
	}
}

/**
 * do_futex_wait - block on futex_w
 *
 * @param futex_w address of the futex word
 * @param val expected value of the futex word
 * @param utime relative timeout, or NULL to wait forever
 * @return 0 when woken by FUTEX_WAKE, -EAGAIN, -ETIMEDOUT, -EINTR or -EINVAL
 */
static int do_futex_wait(uint32_t *futex_w, uint32_t val, const struct long_timespec *utime)
{
	unsigned long flags;
	pcb_t *pcb = current()->pcb;
	futex_waiter_t waiter;
	struct timer timer;
	u64 deadline = 0;
	int ret = 0;

	if (utime && ((utime->tv_sec < 0) || (utime->tv_nsec < 0) || (utime->tv_nsec >= NSECS)))
		return -EINVAL;

	flags = local_irq_save();

	/*
	 * Armed before queueing: set_timer() may run the softirqs, and a thread
	 * scheduled out while queued would miss its FUTEX_WAKE.
	 */

	if (utime) {
		deadline = NOW() + SECONDS(utime->tv_sec) + utime->tv_nsec;
		init_timer(&timer, delay_handler, current(), smp_processor_id());
		current()->timeout = deadline;
		set_timer(&timer, deadline);
	}

	spin_lock(&pcb->futex_lock);

	if (*futex_w != val)
		ret = -EAGAIN;
	else if (signal_pending(current()))
		ret = -EINTR;
	else if (utime && (timer.status != TIMER_STATUS_in_list))
		ret = -ETIMEDOUT;

	if (ret) {
		spin_unlock(&pcb->futex_lock);
		goto out;
	}

	waiter.tcb = current();
	waiter.futex = futex_lookup(pcb, futex_w, true);
	list_add_tail(&waiter.list, &waiter.futex->f_element);

	spin_unlock(&pcb->futex_lock);

	/* Woken by FUTEX_WAKE, by the timer, or by a signal (see wake_interruptible_threads()). */

	current()->interruptible = true;
	waiting();
	current()->interruptible = false;

	BUG_ON(local_irq_is_enabled());

	spin_lock(&pcb->futex_lock);

	/* Still queued: nobody woke us through the futex. */
	if (!list_empty(&waiter.list)) {
		list_del(&waiter.list);
		futex_put(waiter.futex);

		ret = (utime && (NOW() >= deadline)) ? -ETIMEDOUT : -EINTR;
	}

	spin_unlock(&pcb->futex_lock);

out:
	if (utime)
		stop_timer(&timer);

	local_irq_restore(flags);

	/* The process is being torn down: do not return to its user space. */
	if (current()->killed)
		thread_exit(0);

	return ret;
}

/*
 * Wake up to nr_wake waiters of futex, then move up to nr_requeue of the
 * remaining ones to futex_w2. Returns the number of waiters woken and requeued.
 */

static int futex_wake_requeue(pcb_t *pcb, futex_t *futex, uint32_t nr_wake, uint32_t *futex_w2, uint32_t nr_requeue)
{
	futex_waiter_t *waiter, *tmp;
	futex_t *futex2 = NULL;
	int woken = 0, requeued = 0;

	list_for_each_entry_safe(waiter, tmp, &futex->f_element, list) {
		if (woken < nr_wake) {
			list_del_init(&waiter->list);

			/* A waiter already readied by its timer or a signal is not queued twice. */
			wake_up(waiter->tcb);
			woken++;

		} else if (requeued < nr_requeue) {
			if (!futex2)
				futex2 = futex_lookup(pcb, futex_w2, true);

			list_move_tail(&waiter->list, &futex2->f_element);
			waiter->futex = futex2;
			requeued++;

		} else {
			break;
		}
	}

	futex_put(futex);

	return woken + requeued;
}

/**
 * do_futex_wake - wake one or more tasks blocked on uaddr
 *
 * @nr_wake wake up to this many tasks
 * @return the number of waiters that were woken up
 */
static int do_futex_wake(uint32_t *futex_w, uint32_t nr_wake)
{
	unsigned long flags;
	pcb_t *pcb = current()->pcb;
	futex_t *futex;
	int ret = 0;

	flags = spin_lock_irqsave(&pcb->futex_lock);

	futex = futex_lookup(pcb, futex_w, false);
	if (futex)
		ret = futex_wake_requeue(pcb, futex, nr_wake, NULL, 0);

	spin_unlock_irqrestore(&pcb->futex_lock, flags);

	return ret;
}

/**
 * do_futex_requeue - wake nr_wake waiters of futex_w and move up to nr_requeue
 * of the others to futex_w2
 *
 * @param cmp_val for FUTEX_CMP_REQUEUE, value *futex_w must still hold
 * @return the number of waiters woken and requeued
 */

static int do_futex_requeue(uint32_t *futex_w, uint32_t nr_wake, uint32_t *futex_w2, uint32_t nr_requeue, bool cmp,
			    uint32_t cmp_val)
{
	unsigned long flags;
	pcb_t *pcb = current()->pcb;
	futex_t *futex;
	int ret = 0;

	flags = spin_lock_irqsave(&pcb->futex_lock);

	if (cmp && (*futex_w != cmp_val)) {
		spin_unlock_irqrestore(&pcb->futex_lock, flags);
		return -EAGAIN;
	}

	/* Requeueing onto the same futex leaves the remaining waiters where they are. */
	futex = futex_lookup(pcb, futex_w, false);
	if (futex)
		ret = futex_wake_requeue(pcb, futex, nr_wake, futex_w2, (futex_w2 == futex_w) ? 0 : nr_requeue);

	spin_unlock_irqrestore(&pcb->futex_lock, flags);

	return ret;
}

SYSCALL_DEFINE6(futex, uint32_t *, uaddr, int, op, uint32_t, val, const struct timespec *, utime, uint32_t *, uaddr2, uint32_t,
		val3)
{
	int cmd = op & FUTEX_CMD_MASK;

	switch (cmd) {
	case FUTEX_WAIT:
		return do_futex_wait(uaddr, val, (const struct long_timespec *) utime);
	case FUTEX_WAKE:
		return do_futex_wake(uaddr, val);
	case FUTEX_REQUEUE:
	case FUTEX_CMP_REQUEUE:
		/* The requeue count travels in the timeout argument. */
		return do_futex_requeue(uaddr, val, uaddr2, (uint32_t) (uintptr_t) utime, cmd == FUTEX_CMP_REQUEUE, val3);
	case FUTEX_FD:
	case FUTEX_WAKE_OP:
	case FUTEX_LOCK_PI:
	case FUTEX_UNLOCK_PI:
	case FUTEX_TRYLOCK_PI:
	case FUTEX_WAIT_BITSET:
		printk("Futex cmd '%d' not supported !\n", cmd);
		return -ENOSYS;
	}

	return -ENOSYS;
}
