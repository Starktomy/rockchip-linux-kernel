/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_SELINUX_PIDNS_H
#define _LINUX_SELINUX_PIDNS_H

struct task_struct;
struct cred;

#ifdef CONFIG_SECURITY_SELINUX_PIDNS
int selinux_pidns_init(struct task_struct *child);
int selinux_pidns_unshare(struct cred **new);
#else
static inline int selinux_pidns_init(struct task_struct *child)
{
	return 0;
}

static inline int selinux_pidns_unshare(struct cred **new)
{
	return 0;
}
#endif

#endif
