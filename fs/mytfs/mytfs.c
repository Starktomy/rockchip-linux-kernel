// SPDX-License-Identifier: GPL-2.0-only
/* C1 directory layers. This ABI is mutually exclusive with block EROFS. */
#include <linux/fs.h>
#include <linux/module.h>
#include "../overlayfs/params.h"

struct ovl_defaults mytfs_defaults = {
	.redirect_dir = IS_ENABLED(CONFIG_MYT_FS_REDIRECT_DIR),
	.redirect_always_follow = IS_ENABLED(CONFIG_MYT_FS_REDIRECT_ALWAYS_FOLLOW),
	.index = IS_ENABLED(CONFIG_MYT_FS_INDEX),
	.xino_auto = IS_ENABLED(CONFIG_MYT_FS_XINO_AUTO),
	.metacopy = IS_ENABLED(CONFIG_MYT_FS_METACOPY),
	.redirect_max = 256,
};

module_param_named(redirect_dir, mytfs_defaults.redirect_dir, bool, 0644);
module_param_named(redirect_always_follow, mytfs_defaults.redirect_always_follow, bool, 0644);
module_param_named(index, mytfs_defaults.index, bool, 0644);
module_param_named(nfs_export, mytfs_defaults.nfs_export, bool, 0644);
module_param_named(xino_auto, mytfs_defaults.xino_auto, bool, 0644);
module_param_named(metacopy, mytfs_defaults.metacopy, bool, 0644);
module_param_named(redirect_max, mytfs_defaults.redirect_max, ushort, 0644);
module_param_cb(check_copy_up, &ovl_check_copy_up_ops, NULL, 0644);
MODULE_PARM_DESC(check_copy_up, "Obsolete; does nothing");

/* ovl_init supplies the mount operation once its caches are ready. */
struct file_system_type c1_layer_type = {
	.owner		= THIS_MODULE,
	.name		= "erofs",
	.kill_sb	= kill_anon_super,
};

MODULE_ALIAS_FS("erofs");
MODULE_DESCRIPTION("C1 layered directory filesystem");
MODULE_LICENSE("GPL");
