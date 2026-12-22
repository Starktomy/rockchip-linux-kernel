/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _OVL_PARAMS_H
#define _OVL_PARAMS_H

struct ovl_defaults {
	bool redirect_dir;
	bool redirect_always_follow;
	bool index;
	bool nfs_export;
	bool xino_auto;
	bool metacopy;
	unsigned short redirect_max;
};

extern struct ovl_defaults ovl_defaults;
extern const struct kernel_param_ops ovl_check_copy_up_ops;

#ifdef CONFIG_MYT_FS
extern struct ovl_defaults mytfs_defaults;
extern struct file_system_type c1_layer_type;
#endif

static inline const struct ovl_defaults *ovl_params(bool c1)
{
#ifdef CONFIG_MYT_FS
	if (c1)
		return &mytfs_defaults;
#endif
	return &ovl_defaults;
}

#endif
