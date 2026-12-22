/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_UID_SYS_STATS_H
#define _LINUX_UID_SYS_STATS_H

struct pid_namespace;
struct task_struct;

#ifdef CONFIG_UID_SYS_STATS
void uid_sys_stats_exit(struct task_struct *task);
void uid_sys_stats_free(struct pid_namespace *ns);
#else
static inline void uid_sys_stats_exit(struct task_struct *task) {}
static inline void uid_sys_stats_free(struct pid_namespace *ns) {}
#endif

#endif
