// SPDX-License-Identifier: GPL-2.0
/* Reference PID 1 wrapper for the C1 selinuxfs unshare ABI. */
#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <sched.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

/* include/linux/proc_ns.h in this BSP. Never run as the board's init. */
#define PROC_PID_INIT_INO 0xeffffffcU

static void check_pid_namespace(void)
{
	struct stat st;
	struct statfs fs;
	int fd;

	if (getpid() != 1 || geteuid() != 0)
		errx(125, "requires container PID 1 and uid 0");
	fd = open("/proc/self/ns/pid", O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st) || fstatfs(fd, &fs))
		err(125, "pid namespace");
	if (fs.f_type != NSFS_MAGIC || st.st_ino == PROC_PID_INIT_INO)
		errx(125, "requires a non-initial PID namespace");
	close(fd);
}

/*
 * Keep both mounts detached. No writable host selinuxfs bind is needed,
 * and Android first-stage init still gets to mount its own selinuxfs.
 */
static int open_state(dev_t *dev)
{
	struct stat st;
	int ctx, fd;

	ctx = fsopen("selinuxfs", FSOPEN_CLOEXEC);
	if (ctx < 0 || fsconfig(ctx, FSCONFIG_CMD_CREATE, NULL, NULL, 0))
		err(125, "create selinuxfs");
	fd = fsmount(ctx, FSMOUNT_CLOEXEC,
		     MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC);
	if (fd < 0 || fstat(fd, &st))
		err(125, "mount selinuxfs");
	close(ctx);
	*dev = st.st_dev;
	return fd;
}

static void expect_flag(int state, const char *name, char expected)
{
	int fd = openat(state, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	char value;

	if (fd < 0 || read(fd, &value, 1) != 1)
		err(125, "read %s", name);
	if (value != expected)
		errx(125, "unexpected %s state", name);
	close(fd);
}

static void set_flag(int state, const char *name)
{
	int fd = openat(state, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);

	if (fd < 0 || write(fd, "1", 1) != 1)
		err(125, "set %s", name);
	close(fd);
}

int main(int argc, char **argv)
{
	dev_t host_dev, child_dev;
	int host, child;

	if (argc < 2 || strcmp(argv[1], "/init"))
		errx(125, "usage: c1-preinit /init [original init arguments...]");
	check_pid_namespace();
	/* Block outbound propagation, preserving rslave input from the host. */
	if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_SLAVE, NULL))
		err(125, "isolate mounts");

	host = open_state(&host_dev);
	expect_flag(host, "unshare", '0');
	set_flag(host, "unshare");
	child = open_state(&child_dev);
	if (child_dev == host_dev)
		errx(125, "selinuxfs still belongs to the parent");
	close(host);
	expect_flag(child, "unshare", '1');
	set_flag(child, "enforce");
	expect_flag(child, "enforce", '1');
	close(child);

	execv("/init", argv + 1);
	err(126, "exec /init");
}
