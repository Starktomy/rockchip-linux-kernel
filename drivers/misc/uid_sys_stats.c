// SPDX-License-Identifier: GPL-2.0-only
/* drivers/misc/uid_sys_stats.c
 *
 * Copyright (C) 2014 - 2015 Google, Inc.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */

/* Android's proc ABI, scoped to the active PID namespace on C1. */
#include <linux/hashtable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid_namespace.h>
#include <linux/proc_fs.h>
#include <linux/sched/cputime.h>
#include <linux/sched/signal.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/uid_sys_stats.h>

struct io_stats {
	u64 rchar, wchar, read_bytes, write_bytes, fsync;
};

struct totals {
	struct io_stats io;
	u64 utime, stime;
};

struct uid_entry {
	struct hlist_node hash;
	kuid_t uid;
	bool background;
	struct io_stats io[2];
	struct totals exited, sample;
	struct io_stats last;
};

struct uid_sys_stats {
	struct mutex lock;
	DECLARE_HASHTABLE(entries, 8);
};

/* The current task pins its active pidns. No back reference is needed. */
static struct uid_sys_stats *current_stats(void)
{
	struct pid_namespace *ns = task_active_pid_ns(current);
	/* Pairs with publication of the initialized lock by cmpxchg below. */
	struct uid_sys_stats *stats = smp_load_acquire(&ns->uid_stats);
	struct uid_sys_stats *old;

	if (stats)
		return stats;
	stats = kzalloc(sizeof(*stats), GFP_KERNEL_ACCOUNT);
	if (!stats)
		return NULL;
	mutex_init(&stats->lock);
	old = cmpxchg(&ns->uid_stats, NULL, stats);
	if (old) {
		kfree(stats);
		return old;
	}
	return stats;
}

void uid_sys_stats_free(struct pid_namespace *ns)
{
	struct uid_sys_stats *stats = ns->uid_stats;
	struct uid_entry *entry;
	struct hlist_node *tmp;
	unsigned int bkt;

	if (!stats)
		return;
	hash_for_each_safe(stats->entries, bkt, tmp, entry, hash) {
		hash_del(&entry->hash);
		kfree(entry);
	}
	kfree(stats);
}

static struct uid_entry *get_entry(struct uid_sys_stats *stats, kuid_t uid,
				   gfp_t gfp)
{
	struct uid_entry *entry;

	hash_for_each_possible(stats->entries, entry, hash, __kuid_val(uid))
		if (uid_eq(entry->uid, uid))
			return entry;
	entry = kzalloc(sizeof(*entry), gfp | __GFP_ACCOUNT);
	if (entry) {
		entry->uid = uid;
		hash_add(stats->entries, &entry->hash, __kuid_val(uid));
	}
	return entry;
}

static void account(struct totals *total, struct task_struct *task)
{
	struct task_io_accounting *io = &task->ioac;
	u64 utime, stime, written, cancelled;

	task_cputime_adjusted(task, &utime, &stime);
	total->utime += utime;
	total->stime += stime;
	total->io.rchar += READ_ONCE(io->rchar);
	total->io.wchar += READ_ONCE(io->wchar);
	total->io.read_bytes += READ_ONCE(io->read_bytes);
	written = READ_ONCE(io->write_bytes);
	cancelled = READ_ONCE(io->cancelled_write_bytes);
	if (written > cancelled)
		total->io.write_bytes += written - cancelled;
	total->io.fsync += READ_ONCE(io->syscfs);
}

/* do_exit() calls here after PF_EXITING, before releasing task credentials. */
void uid_sys_stats_exit(struct task_struct *task)
{
	struct uid_sys_stats *stats = current_stats();
	struct uid_entry *entry;

	if (!stats)
		return;
	mutex_lock(&stats->lock);
	entry = get_entry(stats, task_uid(task), GFP_KERNEL);
	if (entry)
		account(&entry->exited, task);
	mutex_unlock(&stats->lock);
}

static void charge(u64 *bucket, u64 *last, u64 value)
{
	/* A task changing uid or exiting mid-sample can lower the live sum. */
	if (value > *last) {
		*bucket += value - *last;
		*last = value;
	}
}

static void settle(struct uid_entry *entry)
{
	struct io_stats *bucket = &entry->io[entry->background];
	struct io_stats *last = &entry->last, *now = &entry->sample.io;

	charge(&bucket->rchar, &last->rchar, now->rchar);
	charge(&bucket->wchar, &last->wchar, now->wchar);
	charge(&bucket->read_bytes, &last->read_bytes, now->read_bytes);
	charge(&bucket->write_bytes, &last->write_bytes, now->write_bytes);
	charge(&bucket->fsync, &last->fsync, now->fsync);
}

/* One task walk per read, or just the affected UID on a state transition. */
static int sample(struct uid_sys_stats *stats, struct uid_entry *only)
{
	struct pid_namespace *ns = task_active_pid_ns(current);
	struct task_struct *group, *task;
	struct uid_entry *entry;
	unsigned int bkt;

	if (only)
		only->sample = only->exited;
	else
		hash_for_each(stats->entries, bkt, entry, hash)
			entry->sample = entry->exited;

	rcu_read_lock();
	for_each_process_thread(group, task) {
		kuid_t uid;

		if (task_active_pid_ns(task) != ns || (READ_ONCE(task->flags) & PF_EXITING))
			continue;
		uid = task_uid(task);
		if (only && !uid_eq(only->uid, uid))
			continue;
		entry = only ?: get_entry(stats, uid, GFP_ATOMIC);
		if (!entry) {
			rcu_read_unlock();
			return -ENOMEM;
		}
		account(&entry->sample, task);
	}
	rcu_read_unlock();
	return 0;
}

static int show_stats(struct seq_file *m, bool cpu)
{
	struct uid_sys_stats *stats = current_stats();
	struct uid_entry *entry;
	unsigned int bkt;
	int ret;

	if (!stats)
		return -ENOMEM;
	mutex_lock(&stats->lock);
	ret = sample(stats, NULL);
	if (ret)
		goto out;
	hash_for_each(stats->entries, bkt, entry, hash) {
		struct io_stats *fg = &entry->io[0], *bg = &entry->io[1];
		uid_t uid = from_kuid(current_user_ns(), entry->uid);

		if (uid == (uid_t)-1)
			continue;
		if (cpu) {
			seq_printf(m, "%u: %llu %llu\n", uid,
				   div_u64(entry->sample.utime, NSEC_PER_USEC),
				   div_u64(entry->sample.stime, NSEC_PER_USEC));
		} else {
			settle(entry);
			seq_printf(m, "%u %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
				   uid, fg->rchar, fg->wchar, fg->read_bytes,
				   fg->write_bytes, bg->rchar, bg->wchar,
				   bg->read_bytes, bg->write_bytes, fg->fsync, bg->fsync);
		}
	}
out:
	mutex_unlock(&stats->lock);
	return ret;
}

static int uid_cputime_show(struct seq_file *m, void *v)
{
	return show_stats(m, true);
}

static int uid_io_show(struct seq_file *m, void *v)
{
	return show_stats(m, false);
}

static ssize_t update_stats(const char __user *buf, size_t len, bool remove)
{
	struct uid_sys_stats *stats;
	struct uid_entry *entry;
	struct hlist_node *tmp;
	unsigned int bkt, first, last;
	char input[64], *left, *right;
	kuid_t uid;
	int ret = 0;

	if (!len || len >= sizeof(input))
		return -EINVAL;
	if (copy_from_user(input, buf, len))
		return -EFAULT;
	if (memchr(input, '\0', len))
		return -EINVAL;
	input[len] = '\0';
	right = strim(input);
	left = strsep(&right, remove ? "-" : " \t");
	if (!right || kstrtouint(left, 10, &first) ||
	    kstrtouint(skip_spaces(right), 10, &last) ||
	    (remove ? first > last : last > 1))
		return -EINVAL;
	uid = make_kuid(current_user_ns(), first);
	if (!uid_valid(uid))
		return -EINVAL;
	stats = current_stats();
	if (!stats)
		return -ENOMEM;
	mutex_lock(&stats->lock);
	if (remove) {
		/* Bound the work by existing entries, not the supplied range. */
		hash_for_each_safe(stats->entries, bkt, tmp, entry, hash) {
			uid_t id = from_kuid(current_user_ns(), entry->uid);

			if (id != (uid_t)-1 && id >= first && id <= last) {
				hash_del(&entry->hash);
				kfree(entry);
			}
		}
	} else {
		entry = get_entry(stats, uid, GFP_KERNEL);
		if (!entry) {
			ret = -ENOMEM;
		} else if (entry->background != last) {
			ret = sample(stats, entry);
			if (!ret) {
				settle(entry);
				entry->background = last;
			}
		}
	}
	mutex_unlock(&stats->lock);
	if (ret)
		return ret;
	return len;
}

static ssize_t uid_remove_write(struct file *file, const char __user *buf,
				size_t len, loff_t *pos)
{
	return update_stats(buf, len, true);
}

static ssize_t uid_procstat_write(struct file *file, const char __user *buf,
				  size_t len, loff_t *pos)
{
	return update_stats(buf, len, false);
}

static const struct proc_ops uid_remove_ops = { .proc_write = uid_remove_write };
static const struct proc_ops uid_procstat_ops = { .proc_write = uid_procstat_write };

static int __init proc_uid_sys_stats_init(void)
{
	struct proc_dir_entry *cpu, *io, *state, *set, *remove;

	cpu = proc_mkdir("uid_cputime", NULL);
	if (!cpu)
		return -ENOMEM;
	io = proc_mkdir("uid_io", NULL);
	if (!io)
		goto err_cpu;
	state = proc_mkdir("uid_procstat", NULL);
	if (!state)
		goto err_io;
	remove = proc_create("remove_uid_range", 0220, cpu, &uid_remove_ops);
	set = proc_create("set", 0220, state, &uid_procstat_ops);
	if (!remove || !set ||
	    !proc_create_single("show_uid_stat", 0444, cpu, uid_cputime_show) ||
	    !proc_create_single("stats", 0444, io, uid_io_show))
		goto err_state;
	/* Android's system_server runs as AID_SYSTEM, not root. */
	proc_set_user(remove, GLOBAL_ROOT_UID, KGIDT_INIT(1000));
	proc_set_user(set, GLOBAL_ROOT_UID, KGIDT_INIT(1000));
	return 0;

err_state:
	proc_remove(state);
err_io:
	proc_remove(io);
err_cpu:
	proc_remove(cpu);
	return -ENOMEM;
}
fs_initcall(proc_uid_sys_stats_init);

MODULE_DESCRIPTION("Android per-UID CPU and I/O statistics");
MODULE_LICENSE("GPL v2");
