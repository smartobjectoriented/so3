/*
 * Copyright (C) 2014-2019 Daniel Rossier <daniel.rossier@heig-vd.ch>
 * Copyright (C) 2018 David Truan <david.truan@heig-vd.ch>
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

#include <signal.h>
#include <schedule.h>
#include <process.h>
#include <thread.h>
#include <types.h>
#include <softirq.h>
#include <log.h>

#include <asm/processor.h>

SYSCALL_DEFINE0(sigreturn)
{
	/* Nothing at the moment ... */

	/* We should actually verify if sigreturn is called by the libc during
	 * a signal handler processing, or whether it is called by the user itself.
	 * The latter case should lead to returning -1. Will be implemented later on.
	 */

	/*
	 * Cleaning the stack frame used for signal handling will be carried out
	 * during along the return path to the user space.
	 */

	return 0;
}

/**
 * rt_sigreturn isn't different from sigreturn for SO3 use case.
 */
SYSCALL_DEFINE0(rt_sigreturn)
{
	return sys_do_sigreturn();
}

/*
 * Default actions. Without job control, the stop signals are ignored like
 * SIGCHLD, SIGCONT, SIGURG and SIGWINCH; every other signal terminates.
 */

static bool sig_default_ignored(int sig)
{
	switch (sig) {
	case SIGCHLD:
	case SIGCONT:
	case SIGURG:
	case SIGWINCH:
	case SIGSTOP:
	case SIGTSTP:
	case SIGTTIN:
	case SIGTTOU:
		return true;
	default:
		return false;
	}
}

static bool sig_fatal(pcb_t *pcb, int sig)
{
	return (sig == SIGKILL) || ((pcb->sa[sig].sa_handler == SIG_DFL) && !sig_default_ignored(sig));
}

static bool sig_ignored(pcb_t *pcb, int sig)
{
	if ((sig == SIGKILL) || (sig == SIGSTOP))
		return false;

	return (pcb->sa[sig].sa_handler == SIG_IGN) || ((pcb->sa[sig].sa_handler == SIG_DFL) && sig_default_ignored(sig));
}

/**
 * Checks if signals were set and executes their handlers if so.
 */
__sigaction_t *sig_check(void)
{
	size_t i;
	size_t sig_nr;
	sigset_t *signal;
	sigset_t *blocked;
	unsigned long pending;
	unsigned long bit_pos;

	if (!current() || (current()->pcb == NULL))
		return NULL;

	signal = &current()->pcb->sigset_map;
	blocked = &current()->sig_mask;

	for (i = 0; i < _NSIG_NB_ENTRY; i++) {
		/* Find if any unmasked signal is pending */
		pending = signal->sigmap[i] & ~blocked->sigmap[i];

		while (pending != 0) {
			/* Get number of the next pending signal */
			bit_pos = find_first_bit(&pending, _NSIG_BPE);
			sig_nr = bit_pos + (i * _NSIG_BPE) + 1;

			/* Always advance our local working copy so the loop
			 * terminates, even when we leave the signal pending below. */
			pending &= ~(1UL << bit_pos);

			/* A fatal default action terminates the *whole* process via
			 * sys_do_exit_group(), whose multi-thread teardown
			 * (discard_tcb_in_pcb) is only performed when driven by the
			 * process main thread. sig_check() runs on whichever thread
			 * happens to return to user space first, so if a spawned
			 * thread (e.g. an LVGL/slv tick pthread, which wakes far more
			 * often than the main loop) handled it, it would exit_group
			 * from a non-main thread: it would zombie only itself and the
			 * main thread would survive (with its pages already freed) —
			 * i.e. Ctrl-C would appear to do nothing. Defer such signals
			 * to the main thread by leaving them pending; the main thread
			 * will act on its next return to user space. */
			if (sig_fatal(current()->pcb, sig_nr)) {
				if (current() != current()->pcb->main_thread)
					continue; /* keep signal->sigmap bit set for the main thread */
			}

			/* Reset pending state of the handled signal. */
			signal->sigmap[i] &= ~(1UL << bit_pos);

			/* The parent's wait4() sees the process killed by this signal. */
			if (sig_fatal(current()->pcb, sig_nr))
				process_exit(sig_nr);

			if ((current()->pcb->sa[sig_nr].sa_handler != SIG_DFL) &&
			    (current()->pcb->sa[sig_nr].sa_handler != SIG_IGN)) {
				/* User set handler, let return in it */
				current()->pcb->__sa[sig_nr].sa = &current()->pcb->sa[sig_nr];
				current()->pcb->__sa[sig_nr].signum = sig_nr;

				return &current()->pcb->__sa[sig_nr];
			}
		}
	}
	return NULL;
}

#if 0 /* Debugging purposes */
void __log(int i, int j) {

	lprintk("## LOG %d %x\n", i, j);
}

static char stack[100];
static char *addr = NULL;
void __mem(int a, char *adr, int log) {

	int i;
	if ((addr == NULL) && (a == 0))
		return ;

	lprintk("## test mem %d\n", log);
	if (a == 1) {
		for (i = 0; i < 100; i++)
			stack[i] = *(adr+i);
		addr = adr;
	} else {
		for (i = 0; i < 100; i++)
			if (stack[i] != *(addr+i))
				lprintk("################ MEM DIFF %d old: %x  new: %x !!\n", i, stack[i], *(addr+i));


	}
}
#endif /* 0 */

SYSCALL_DEFINE4(rt_sigaction, int, signum, const sigaction_t *, action, sigaction_t *, old_action, size_t, sigsize)
{
	if (sigsize != sizeof(sigset_t)) {
		LOG_WARNING("Invalid sigset size\n");
		return -EINVAL;
	}

	if (signum <= 0 || signum >= _NSIG) {
		LOG_ERROR("signum not valid!\n");
		return -EINVAL;
	}

	if (old_action != NULL)
		*old_action = current()->pcb->sa[signum];

	if (action && ((signum == SIGKILL) || (signum == SIGSTOP)))
		return -EINVAL;

	/* Copy action into the process sigaction_t array */
	if (action)
		current()->pcb->sa[signum] = *action;

	return 0;
}

SYSCALL_DEFINE4(rt_sigprocmask, int, how, const sigset_t *, set, sigset_t *, old, size_t, sigsize)
{
	size_t i;

	if (sigsize != sizeof(sigset_t)) {
		LOG_WARNING("Invalid sigset size\n");
		return -EINVAL;
	}

	if (old != NULL)
		*old = current()->sig_mask;

	if (set != NULL) {
		switch (how) {
		case SIG_BLOCK:
			for (i = 0; i < _NSIG_NB_ENTRY; i++) {
				current()->sig_mask.sigmap[i] |= set->sigmap[i];
			}
			break;
		case SIG_UNBLOCK:
			for (i = 0; i < _NSIG_NB_ENTRY; i++) {
				current()->sig_mask.sigmap[i] &= ~set->sigmap[i];
			}
			break;
		case SIG_SETMASK:
			current()->sig_mask = *set;
			break;

		default:
			return -EINVAL;
		}

		/* SIGKILL and SIGSTOP cannot be blocked */
		current()->sig_mask.sigmap[(SIGKILL - 1) / _NSIG_BPE] &= ~(1UL << ((SIGKILL - 1) % _NSIG_BPE));
		current()->sig_mask.sigmap[(SIGSTOP - 1) / _NSIG_BPE] &= ~(1UL << ((SIGSTOP - 1) % _NSIG_BPE));
	}

	return 0;
}

bool signal_pending(struct tcb *tcb)
{
	size_t i;
	int sig;
	unsigned long pending;

	if ((tcb == NULL) || (tcb->pcb == NULL))
		return false;

	for (i = 0; i < _NSIG_NB_ENTRY; i++) {
		pending = tcb->pcb->sigset_map.sigmap[i] & ~tcb->sig_mask.sigmap[i];

		while (pending) {
			sig = find_first_bit(&pending, _NSIG_BPE);
			pending &= ~(1UL << sig);
			sig += i * _NSIG_BPE + 1;

			/* A fatal signal is left to the main thread (see sig_check()). */
			if ((tcb == tcb->pcb->main_thread) || !sig_fatal(tcb->pcb, sig))
				return true;
		}
	}

	return false;
}

/*
 * Wake the threads of <proc> that are parked in an interruptible wait, so they
 * observe the signal we just raised instead of sleeping until their own
 * condition happens to occur. The primitive re-checks signal_pending() when it
 * resumes, unwinds its wait state and returns -EINTR.
 *
 * Same shape as discard_tcb_in_pcb()'s handling of kernel-blocked threads, and
 * likewise deliberately selective: only waiters that advertised themselves as
 * interruptible are touched. The other primitives (mutex, semaphore) keep a
 * stack-allocated queue entry linked in a wait list and must not be resumed
 * from the outside.
 *
 * pcb->threads holds the spawned threads only, hence the separate main_thread.
 */
static void wake_interruptible_threads(pcb_t *proc)
{
	tcb_t *cur;

	if (proc->main_thread && proc->main_thread->interruptible && (proc->main_thread->state == THREAD_STATE_WAITING))
		wake_up(proc->main_thread);

	list_for_each_entry(cur, &proc->threads, list)
		if (cur->interruptible && (cur->state == THREAD_STATE_WAITING))
			wake_up(cur);
}

SYSCALL_DEFINE2(kill, int, pid, int, sig)
{
	pcb_t *proc;
	unsigned long flags;

	flags = local_irq_save();

	if (sig < 0 || sig >= _NSIG) {
		LOG_ERROR("<kernel> %s: signal number not valid!\n", __func__);
		local_irq_restore(flags);
		return -EINVAL;
	}

	proc = find_proc_by_pid(pid);
	if (proc == NULL) {
		LOG_ERROR("<kernel> %s: No process having the PID %d found!\n", __func__, pid);
		local_irq_restore(flags);
		return -ESRCH;
	}

	/*
	 * Can send the signal only to living process. Signal 0 only checks that
	 * the process exists: it has no bit, and (sig - 1) would shift by -1.
	 */

	/* An ignored signal is discarded, so it never interrupts a wait. */
	if (sig && (proc->state != PROC_STATE_ZOMBIE) && !sig_ignored(proc, sig)) {
		/* Set the corresponding bit in the pcb signals bitmap */
		proc->sigset_map.sigmap[(sig - 1) / _NSIG_BPE] |= 1UL << (sig - 1) % _NSIG_BPE;

		/* A thread blocked in an interruptible primitive is off the ready
		 * list, so a reschedule alone would never get it back to the
		 * point where sig_check() runs: wake it explicitly. */
		wake_interruptible_threads(proc);

		/* Depending on the scheduling policy, the signal handler will be processed soon. */
		raise_softirq(SCHEDULE_SOFTIRQ);
	}

	local_irq_restore(flags);

	return 0;
}
