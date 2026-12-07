// SPDX-License-Identifier: GPL-2.0
/*
 * adaptive_sched - behaviour-driven CPU hog regulation for Linux
 *
 * Problem: Linux gives every CPU-bound task a fair share of the CPU. When
 * several CPU hogs run together, short interactive tasks have to compete
 * with them, so their response time grows. The kernel has no automatic
 * policy for this; the only lever is a static "nice" value that a human
 * must set by hand.
 *
 * Idea: classify every task by how it behaves, not by its name.
 *   - A task that is runnable (running or waiting for a CPU) almost 100% of
 *     the time and never sleeps voluntarily is a CPU hog.
 *   - When hogs outnumber the online CPUs (real contention), lower the
 *     priority of the hogs. Interactive tasks keep their priority.
 *   - When a task stops behaving like a hog, or the contention goes away,
 *     restore its original priority automatically.
 *
 * Signals used (all from struct task_struct):
 *   se.sum_exec_runtime  ns the task has actually run on a CPU
 *   sched_info.run_delay ns the task has spent waiting on a run queue
 *   nvcsw                voluntary context switches (task chose to sleep)
 *
 * Live state and counters: /proc/adaptive_sched
 * Tunables:                /sys/module/adaptive_sched/parameters/
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/workqueue.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/vmalloc.h>
#include <linux/hash.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mutex.h>
#include <linux/cpumask.h>
#include <linux/rcupdate.h>
#include <linux/string.h>

/* ---- tunables ---------------------------------------------------------- */
static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Enable regulation (false restores all priorities)");

static unsigned int sample_ms = 500;
module_param(sample_ms, uint, 0644);
MODULE_PARM_DESC(sample_ms, "Sampling window in ms (min 100)");

static unsigned int hog_pct = 90;
module_param(hog_pct, uint, 0644);
MODULE_PARM_DESC(hog_pct, "Runnable%% of the window at or above which a task looks like a hog");

static unsigned int release_pct = 50;
module_param(release_pct, uint, 0644);
MODULE_PARM_DESC(release_pct, "Runnable%% below which a throttled task is restored");

static unsigned int vcsw_max = 3;
module_param(vcsw_max, uint, 0644);
MODULE_PARM_DESC(vcsw_max, "Max voluntary sleeps per window for a task to count as a hog");

static unsigned int confirm = 2;
module_param(confirm, uint, 0644);
MODULE_PARM_DESC(confirm, "Consecutive windows needed before throttling / restoring");

static int throttle_nice = 19;
module_param(throttle_nice, int, 0644);
MODULE_PARM_DESC(throttle_nice, "Nice value given to throttled hogs (1..19)");

/* ---- per-task tracking table ------------------------------------------ */
#define TBL_BITS	14
#define TBL_SIZE	(1U << TBL_BITS)
#define PROBE_LEN	8

struct ent {
	pid_t		pid;
	u64		start;		/* start_boottime: guards against pid reuse */
	u64		last_rt;
	u64		last_delay;
	unsigned long	last_vcsw;
	u32		gen;		/* last sample generation this task was seen */
	u32		hog_streak;
	u32		calm_streak;
	bool		throttled;
	int		orig_nice;
	int		applied_nice;
	char		comm[TASK_COMM_LEN];
};

static struct ent *tbl;
static DEFINE_MUTEX(lock);
static u32 gen = 2;	/* starts at 2 so a zeroed entry (gen 0) never looks "seen last pass" */
static u64 last_ns;
static bool contended;
static unsigned int hogs_last;
static unsigned int cur_throttled;
static u64 samples, total_throttled, total_restored;
static bool stopping;
static struct proc_dir_entry *proc_ent;

static struct ent *find_ent(pid_t pid, u64 start, bool create)
{
	u32 h = hash_32(pid, TBL_BITS);
	struct ent *slot = NULL;
	int i;

	for (i = 0; i < PROBE_LEN; i++) {
		struct ent *e = &tbl[(h + i) & (TBL_SIZE - 1)];

		if (e->pid == pid && e->start == start)
			return e;
		if (!slot && (e->pid == 0 ||
			      (!e->throttled && (u32)(gen - e->gen) > 2)))
			slot = e;
	}
	if (!create || !slot)
		return NULL;

	memset(slot, 0, sizeof(*slot));
	slot->pid = pid;
	slot->start = start;
	return slot;
}

static void throttle_task(struct task_struct *t, struct ent *e, unsigned int pct)
{
	int cur = task_nice(t);
	int target = max(cur, clamp(throttle_nice, 1, 19));

	if (target == cur)
		return;

	e->orig_nice = cur;
	e->applied_nice = target;
	e->throttled = true;
	e->calm_streak = 0;
	strscpy(e->comm, t->comm, sizeof(e->comm));
	set_user_nice(t, target);
	cur_throttled++;
	total_throttled++;
	pr_info("adaptive_sched: THROTTLE pid=%d comm=%s runnable=%u%% nice %d -> %d\n",
		e->pid, e->comm, pct, cur, target);
}

static void restore_task(struct task_struct *t, struct ent *e, const char *why)
{
	/* Only undo our own change; respect a nice the user set meanwhile. */
	if (task_nice(t) == e->applied_nice)
		set_user_nice(t, e->orig_nice);
	e->throttled = false;
	e->hog_streak = 0;
	e->calm_streak = 0;
	if (cur_throttled)
		cur_throttled--;
	total_restored++;
	pr_info("adaptive_sched: RESTORE  pid=%d comm=%s nice -> %d (%s)\n",
		e->pid, e->comm, e->orig_nice, why);
}

/* Restore every throttled task. Caller holds @lock. */
static void restore_all_locked(const char *why)
{
	struct task_struct *g, *t;
	u32 i;

	if (!cur_throttled)
		return;

	rcu_read_lock();
	for_each_process_thread(g, t) {
		struct ent *e = find_ent(t->pid, t->start_boottime, false);

		if (e && e->throttled)
			restore_task(t, e, why);
	}
	rcu_read_unlock();

	/* Entries whose task already exited: just drop the flag. */
	for (i = 0; i < TBL_SIZE; i++)
		tbl[i].throttled = false;
	cur_throttled = 0;
}

/* ---- the sampler -------------------------------------------------------- */
static void sample_fn(struct work_struct *w);
static DECLARE_DELAYED_WORK(sampler, sample_fn);

static void sample_fn(struct work_struct *w)
{
	struct task_struct *g, *t;
	unsigned int cpus = num_online_cpus();
	unsigned int hogs = 0, win_ms;
	u64 now, dt;
	u32 i;

	mutex_lock(&lock);

	if (!enabled) {
		restore_all_locked("disabled");
		last_ns = 0;
		goto rearm;
	}

	now = ktime_get_ns();
	dt = last_ns ? now - last_ns : 0;
	last_ns = now;

	rcu_read_lock();
	for_each_process_thread(g, t) {
		struct ent *e;
		u64 rt, dl, run_ns;
		unsigned long vcsw, dv;
		unsigned int pct;
		bool hog;

		if (t->flags & (PF_KTHREAD | PF_EXITING))
			continue;
		if (t->policy != SCHED_NORMAL && t->policy != SCHED_BATCH)
			continue;	/* leave RT / deadline / idle tasks alone */
		if (t->tgid == 1)
			continue;

		e = find_ent(t->pid, t->start_boottime, true);
		if (!e)
			continue;

		rt = READ_ONCE(t->se.sum_exec_runtime);
#ifdef CONFIG_SCHED_INFO
		dl = READ_ONCE(t->sched_info.run_delay);
#else
		dl = 0;
#endif
		vcsw = READ_ONCE(t->nvcsw);

		/* No baseline yet (new task or first pass): just record it. */
		if (!dt || e->gen != gen - 1 ||
		    rt < e->last_rt || dl < e->last_delay) {
			e->gen = gen;
			e->last_rt = rt;
			e->last_delay = dl;
			e->last_vcsw = vcsw;
			continue;
		}

		run_ns = (rt - e->last_rt) + (dl - e->last_delay);
		dv = vcsw - e->last_vcsw;
		pct = (unsigned int)min_t(u64, div64_u64(run_ns * 100, dt), 100);

		e->gen = gen;
		e->last_rt = rt;
		e->last_delay = dl;
		e->last_vcsw = vcsw;

		hog = pct >= hog_pct && dv <= vcsw_max;
		if (hog)
			hogs++;

		if (!e->throttled) {
			e->hog_streak = hog ? e->hog_streak + 1 : 0;
			if (contended && e->hog_streak >= max(confirm, 1U))
				throttle_task(t, e, pct);
		} else if (task_nice(t) != e->applied_nice) {
			/* Someone (the user) changed it: stop managing this task. */
			e->throttled = false;
			if (cur_throttled)
				cur_throttled--;
		} else {
			bool calm = !contended || pct < release_pct || dv > vcsw_max;

			e->calm_streak = calm ? e->calm_streak + 1 : 0;
			if (e->calm_streak >= max(confirm, 1U))
				restore_task(t, e, !contended ? "no contention"
							      : "behaviour changed");
		}
	}
	rcu_read_unlock();

	/* Drop entries of tasks that were not seen in this pass (exited). */
	for (i = 0; i < TBL_SIZE; i++) {
		struct ent *e = &tbl[i];

		if (e->pid && e->gen != gen) {
			if (e->throttled && cur_throttled)
				cur_throttled--;
			memset(e, 0, sizeof(*e));
		}
	}

	hogs_last = hogs;
	contended = hogs >= cpus;
	samples++;
	gen++;

rearm:
	win_ms = max(sample_ms, 100U);
	mutex_unlock(&lock);
	if (!READ_ONCE(stopping))
		schedule_delayed_work(&sampler, msecs_to_jiffies(win_ms));
}

/* ---- /proc/adaptive_sched ---------------------------------------------- */
static int ads_show(struct seq_file *m, void *v)
{
	u32 i;

	mutex_lock(&lock);
	seq_printf(m, "adaptive_sched: %s\n", enabled ? "enabled" : "disabled");
	seq_printf(m, "online_cpus=%u  hog_candidates=%u  contended=%s\n",
		   num_online_cpus(), hogs_last, contended ? "yes" : "no");
	seq_printf(m, "samples=%llu  throttled_now=%u  total_throttled=%llu  total_restored=%llu\n",
		   samples, cur_throttled, total_throttled, total_restored);
	seq_printf(m, "params: sample_ms=%u hog_pct=%u release_pct=%u vcsw_max=%u confirm=%u throttle_nice=%d\n",
		   sample_ms, hog_pct, release_pct, vcsw_max, confirm, throttle_nice);
	seq_puts(m, "\n  PID  COMM             NICE(orig->now)\n");
	for (i = 0; i < TBL_SIZE; i++) {
		struct ent *e = &tbl[i];

		if (e->pid && e->throttled)
			seq_printf(m, "%5d  %-16s %d -> %d\n", e->pid, e->comm,
				   e->orig_nice, e->applied_nice);
	}
	mutex_unlock(&lock);
	return 0;
}

/* ---- module init / exit ------------------------------------------------- */
static int __init ads_init(void)
{
	tbl = vzalloc(array_size(TBL_SIZE, sizeof(*tbl)));
	if (!tbl)
		return -ENOMEM;

	proc_ent = proc_create_single("adaptive_sched", 0444, NULL, ads_show);
	if (!proc_ent) {
		vfree(tbl);
		return -ENOMEM;
	}

	schedule_delayed_work(&sampler, msecs_to_jiffies(max(sample_ms, 100U)));
	pr_info("adaptive_sched: loaded (%u CPUs online)\n", num_online_cpus());
	return 0;
}

static void __exit ads_exit(void)
{
	WRITE_ONCE(stopping, true);
	cancel_delayed_work_sync(&sampler);
	proc_remove(proc_ent);

	mutex_lock(&lock);
	restore_all_locked("module unloaded");
	mutex_unlock(&lock);

	vfree(tbl);
	pr_info("adaptive_sched: unloaded\n");
}

module_init(ads_init);
module_exit(ads_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Behaviour-driven CPU hog regulation");
MODULE_AUTHOR("Musk");
