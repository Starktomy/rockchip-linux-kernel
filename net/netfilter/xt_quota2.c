// SPDX-License-Identifier: GPL-2.0-only
/*
 * xt_quota2 - enhanced xt_quota that can count upwards and in packets
 * as a minimal accounting match.
 * by Jan Engelhardt <jengelh@medozas.de>, 2008
 *
 * Originally based on xt_quota.c:
 *	netfilter module to enforce network quotas
 *	Sam Johnston <samj@samj.net>
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License; either
 *	version 2 of the License, as published by the Free Software Foundation.
 */
#include <linux/list.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/refcount.h>
#include <net/netns/generic.h>
#include <net/netlink.h>

#include <linux/netfilter/x_tables.h>
#include <linux/netfilter/xt_quota2.h>

#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
/* Preserve the legacy ipt_ULOG.h wire layout used by Android. */
#define ULOG_MAC_LEN	80
#define ULOG_PREFIX_LEN	32

/* Format of the ULOG packets passed through netlink */
struct ulog_packet_msg {
	unsigned long mark;
	long timestamp_sec;
	long timestamp_usec;
	unsigned int hook;
	char indev_name[IFNAMSIZ];
	char outdev_name[IFNAMSIZ];
	size_t data_len;
	char prefix[ULOG_PREFIX_LEN];
	unsigned char mac_len;
	unsigned char mac[ULOG_MAC_LEN];
	unsigned char payload[];
};
#endif

struct xt_quota_counter {
	u64 quota;
	spinlock_t lock; /* packet and proc updates */
	struct list_head list;
	refcount_t ref;
	char name[sizeof(((struct xt_quota_mtinfo2 *)NULL)->name)];
	struct proc_dir_entry *procfs_entry;
};

#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
static unsigned int qlog_nl_event = 112;
module_param_named(event_num, qlog_nl_event, uint, 0644);
MODULE_PARM_DESC(event_num, "NETLINK_NFLOG event number (0 disables logging)");
#endif

struct quota_net {
	struct list_head counters;
	struct mutex lock;
	struct proc_dir_entry *dir;
#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
	struct sock *nflognl;
#endif
};

static unsigned int quota_net_id;
static unsigned int quota_list_perms = 0644;
module_param_named(perms, quota_list_perms, uint, 0644);

static void quota2_log(const struct xt_action_param *par, const char *prefix)
{
#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
	struct quota_net *qn = net_generic(xt_net(par), quota_net_id);
	unsigned int event = READ_ONCE(qlog_nl_event);
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	struct ulog_packet_msg *pm;

	if (!event)
		return;
	skb = nlmsg_new(sizeof(*pm), GFP_ATOMIC);
	if (!skb)
		return;
	nlh = nlmsg_put(skb, 0, 0, event, sizeof(*pm), 0);
	if (!nlh) {
		kfree_skb(skb);
		return;
	}
	pm = nlmsg_data(nlh);
	memset(pm, 0, sizeof(*pm));
	pm->hook = xt_hooknum(par);
	strscpy(pm->prefix, prefix, sizeof(pm->prefix));
	if (xt_in(par))
		strscpy(pm->indev_name, xt_in(par)->name, sizeof(pm->indev_name));
	if (xt_out(par))
		strscpy(pm->outdev_name, xt_out(par)->name, sizeof(pm->outdev_name));
	nlmsg_multicast(qn->nflognl, skb, 0, 1, GFP_ATOMIC);
#endif
}

static ssize_t quota_proc_read(struct file *file, char __user *buf,
			   size_t size, loff_t *ppos)
{
	struct xt_quota_counter *e = pde_data(file_inode(file));
	char tmp[24];
	size_t tmp_size;

	spin_lock_bh(&e->lock);
	tmp_size = scnprintf(tmp, sizeof(tmp), "%llu\n", e->quota);
	spin_unlock_bh(&e->lock);
	return simple_read_from_buffer(buf, size, ppos, tmp, tmp_size);
}

static ssize_t quota_proc_write(struct file *file, const char __user *input,
			    size_t size, loff_t *ppos)
{
	struct xt_quota_counter *e = pde_data(file_inode(file));
	u64 quota;
	int err;

	if (size > 21)
		return -EINVAL;
	err = kstrtou64_from_user(input, size, 0, &quota);
	if (err)
		return err;
	spin_lock_bh(&e->lock);
	e->quota = quota;
	spin_unlock_bh(&e->lock);
	return size;
}

static const struct proc_ops q2_counter_fops = {
	.proc_read	= quota_proc_read,
	.proc_write	= quota_proc_write,
	.proc_lseek	= default_llseek,
};

static int quota_mt2_check(const struct xt_mtchk_param *par)
{
	struct quota_net *qn = net_generic(par->net, quota_net_id);
	struct xt_quota_mtinfo2 *q = par->matchinfo;
	struct xt_quota_counter *e;
	int ret = 0;

	if ((q->flags & ~XT_QUOTA_MASK) || !memchr(q->name, 0, sizeof(q->name)) ||
	    q->name[0] == '.' || strchr(q->name, '/'))
		return -EINVAL;

	mutex_lock(&qn->lock);
	if (q->name[0]) {
		list_for_each_entry(e, &qn->counters, list) {
			if (!strcmp(e->name, q->name)) {
				refcount_inc(&e->ref);
				q->master = e;
				goto out;
			}
		}
	}
	e = kzalloc(sizeof(*e), GFP_KERNEL_ACCOUNT);
	if (!e) {
		ret = -ENOMEM;
		goto out;
	}
	e->quota = q->quota;
	spin_lock_init(&e->lock);
	if (q->name[0]) {
		refcount_set(&e->ref, 1);
		strscpy(e->name, q->name, sizeof(e->name));
		e->procfs_entry = proc_create_data(e->name, quota_list_perms & 0777,
						   qn->dir, &q2_counter_fops, e);
		if (!e->procfs_entry) {
			kfree(e);
			ret = -ENOMEM;
			goto out;
		}
		list_add_tail(&e->list, &qn->counters);
	}
	q->master = e;
out:
	mutex_unlock(&qn->lock);
	return ret;
}

static void quota_mt2_destroy(const struct xt_mtdtor_param *par)
{
	struct quota_net *qn = net_generic(par->net, quota_net_id);
	struct xt_quota_mtinfo2 *q = par->matchinfo;
	struct xt_quota_counter *e = q->master;

	if (!q->name[0]) {
		kfree(e);
		return;
	}
	mutex_lock(&qn->lock);
	if (refcount_dec_and_test(&e->ref)) {
		list_del(&e->list);
		if (qn->dir)
			proc_remove(e->procfs_entry);
		kfree(e);
	}
	mutex_unlock(&qn->lock);
}

static bool
quota_mt2(const struct sk_buff *skb, struct xt_action_param *par)
{
	struct xt_quota_mtinfo2 *q = (void *)par->matchinfo;
	struct xt_quota_counter *e = q->master;
	unsigned int charge = (q->flags & XT_QUOTA_PACKET) ? 1 : skb->len;
	bool no_change = q->flags & XT_QUOTA_NO_CHANGE;
	bool ret = q->flags & XT_QUOTA_INVERT;

	spin_lock_bh(&e->lock);
	if (q->flags & XT_QUOTA_GROW) {
		/*
		 * While no_change is pointless in "grow" mode, we will
		 * implement it here simply to have a consistent behavior.
		 */
		if (!no_change)
			e->quota += charge;
		ret = true; /* Android always matches a growing counter. */
	} else {
		if (e->quota > charge) {
			if (!no_change)
				e->quota -= charge;
			ret = !ret;
		} else if (e->quota) {
			/* We are transitioning, log that fact. */
			quota2_log(par, q->name);
			/* we do not allow even small packets from now on */
			e->quota = 0;
		}
	}
	spin_unlock_bh(&e->lock);
	return ret;
}

static struct xt_match quota_mt2_reg[] __read_mostly = {
	{
		.name       = "quota2",
		.revision   = 3,
		.family     = NFPROTO_IPV4,
		.checkentry = quota_mt2_check,
		.match      = quota_mt2,
		.destroy    = quota_mt2_destroy,
		.matchsize  = sizeof(struct xt_quota_mtinfo2),
		.usersize   = offsetof(struct xt_quota_mtinfo2, master),
		.me         = THIS_MODULE,
	},
	{
		.name       = "quota2",
		.revision   = 3,
		.family     = NFPROTO_IPV6,
		.checkentry = quota_mt2_check,
		.match      = quota_mt2,
		.destroy    = quota_mt2_destroy,
		.matchsize  = sizeof(struct xt_quota_mtinfo2),
		.usersize   = offsetof(struct xt_quota_mtinfo2, master),
		.me         = THIS_MODULE,
	},
};

static int __net_init quota_net_init(struct net *net)
{
	struct quota_net *qn = net_generic(net, quota_net_id);

	INIT_LIST_HEAD(&qn->counters);
	mutex_init(&qn->lock);
	qn->dir = proc_mkdir("xt_quota", net->proc_net);
	if (!qn->dir)
		return -ENOMEM;
#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
	qn->nflognl = netlink_kernel_create(net, NETLINK_NFLOG, NULL);
	if (!qn->nflognl) {
		proc_remove(qn->dir);
		return -ENOMEM;
	}
#endif
	return 0;
}

static void __net_exit quota_net_exit(struct net *net)
{
	struct quota_net *qn = net_generic(net, quota_net_id);

	/* Table destruction can follow pernet exit. Remove proc entries once. */
	mutex_lock(&qn->lock);
	proc_remove(qn->dir);
	qn->dir = NULL;
	mutex_unlock(&qn->lock);
#ifdef CONFIG_NETFILTER_XT_MATCH_QUOTA2_LOG
	netlink_kernel_release(qn->nflognl);
#endif
}

static struct pernet_operations quota_net_ops = {
	.init = quota_net_init,
	.exit = quota_net_exit,
	.id = &quota_net_id,
	.size = sizeof(struct quota_net),
};

static int __init quota_mt2_init(void)
{
	int ret;

	ret = register_pernet_subsys(&quota_net_ops);
	if (ret)
		return ret;
	ret = xt_register_matches(quota_mt2_reg, ARRAY_SIZE(quota_mt2_reg));
	if (ret)
		unregister_pernet_subsys(&quota_net_ops);
	return ret;
}

static void __exit quota_mt2_exit(void)
{
	xt_unregister_matches(quota_mt2_reg, ARRAY_SIZE(quota_mt2_reg));
	unregister_pernet_subsys(&quota_net_ops);
}

module_init(quota_mt2_init);
module_exit(quota_mt2_exit);
MODULE_DESCRIPTION("Xtables: countdown quota match; up counter");
MODULE_AUTHOR("Sam Johnston <samj@samj.net>");
MODULE_AUTHOR("Jan Engelhardt <jengelh@medozas.de>");
MODULE_LICENSE("GPL");
MODULE_ALIAS("ipt_quota2");
MODULE_ALIAS("ip6t_quota2");
