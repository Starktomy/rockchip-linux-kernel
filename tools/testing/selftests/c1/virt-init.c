// SPDX-License-Identifier: GPL-2.0
/* Static PID 1 for a diskless QEMU virt smoke test. Not for installation. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/loop.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define REQUIRE(expr) do { if (!(expr)) { \
	printf("C1-FAIL line %d: %s errno=%d\n", __LINE__, #expr, errno); \
	reboot(RB_POWER_OFF); _exit(1); } } while (0)

static int opened(const char *path, int flags)
{
	int fd = open(path, flags | O_CLOEXEC, 0600);

	if (fd < 0)
		perror(path);
	REQUIRE(fd >= 0);
	return fd;
}

static void run_test(const char *path, const char *arg, int expected)
{
	int status;
	pid_t pid = fork();

	REQUIRE(pid >= 0);
	if (!pid) {
		execl(path, path, arg, NULL);
		_exit(127);
	}
	REQUIRE(waitpid(pid, &status, 0) == pid);
	REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == expected);
}

#ifdef C1_XH2A
static void xh2a_no_card(void)
{
	const unsigned int commands[] = {0x401863a0, 0x401863a1};
	unsigned long long request[3] = {0};
	struct stat st;
	char count[4];
	int fd = opened("/sys/class/xh2a_ctl/xh2a_ctl0/detected_functions", O_RDONLY);

	REQUIRE(read(fd, count, sizeof(count)) == 2 && !memcmp(count, "0\n", 2));
	close(fd);
	fd = opened("/dev/xh2a_ctl0", O_RDWR);
	REQUIRE(!fstat(fd, &st) && S_ISCHR(st.st_mode) && (st.st_mode & 0777) == 0660);
	for (int i = 0; i < 2; i++) {
		request[0] = 0;
		REQUIRE(!ioctl(fd, commands[i], request));
		request[0] = 1;
		REQUIRE(ioctl(fd, commands[i], request) == -1 && errno == ENODEV);
		REQUIRE(ioctl(fd, commands[i], NULL) == -1 && errno == EFAULT);
	}
	REQUIRE(ioctl(fd, _IO('c', 0xa0), request) == -1 && errno == ENOTTY);
	close(fd);
	puts("C1-OK xh2a: no card, empty lock/unlock, absent device and ABI errors");
}
#endif

static void dm(int ctl, unsigned long cmd)
{
	union {
		struct dm_ioctl io;
		unsigned char bytes[4096];
	} req = {0};
	struct dm_ioctl *io = &req.io;

	io->version[0] = 4;
	io->data_size = sizeof(req);
	io->data_start = sizeof(*io);
	strcpy(io->name, "c1-test");
	if (cmd == DM_TABLE_LOAD) {
		struct dm_target_spec *target = (void *)(req.bytes + io->data_start);
		char *params = (char *)(target + 1);

		io->target_count = 1;
		target->length = 32768; /* 16 MiB in sectors */
		strcpy(target->target_type, "linear");
		strcpy(params, "7:0 0");
		target->next = (sizeof(*target) + strlen(params) + 8) & ~7UL;
	}
	REQUIRE(ioctl(ctl, cmd, io) == 0);
}

#ifdef C1_MYT_FS
#include <sys/xattr.h>
#ifdef C1_LAYER_PARAMS
#include <sys/vfs.h>
#define MYT "/sys/module/mytfs/parameters/"
#define OVL "/sys/module/overlay/parameters/"

static void parameter(const char *path, const char *value)
{
	char data[16] = {0};
	int fd = opened(path, O_RDONLY);

	REQUIRE(read(fd, data, sizeof(data) - 1) > 0 && !strcmp(data, value));
	close(fd);
}

static void set_parameter(const char *path, char value)
{
	int fd = opened(path, O_WRONLY);

	REQUIRE(write(fd, &value, 1) == 1);
	close(fd);
}
#endif
static void check_data(const char *path, const char *expected)
{
	char data[5] = {0};
	int fd = opened(path, O_RDONLY);

	REQUIRE(read(fd, data, 4) == 4 && !strcmp(data, expected));
	close(fd);
}

#ifdef C1_LAYER_PARAMS
/* Exercise the stock C1 option matrix on fresh ext4 directories. */
static void test_multilayer(const char *type, const char *opaque)
{
	const char *dirs[] = { "top", "bottom", "merged", "write", "scratch" };
	const char *bad[] = {
		"lowerdir=top", "lowerdir=top:bottom,upperdir=write",
		"lowerdir=top:bottom,upperdir=write,workdir=scratch,redirect_dir=off,metacopy=on",
		"lowerdir=top:bottom,upperdir=write,workdir=scratch,override_creds=off",
	};
	const char *rw = "lowerdir=top:bottom,upperdir=write,workdir=scratch";
	const char *user = "lowerdir=top:bottom,upperdir=write,workdir=scratch,userxattr";
	const char *files[] = { "top/both", "bottom/both", "bottom/only", "bottom/sub/old" };
	const char *contents[] = { "top1", "low2", "only", "old!" };
	struct stat before, after;
	char value[5];
	int fd;

	REQUIRE(!chdir("/mnt") && !mkdir(type, 0700) && !chdir(type));
	for (unsigned int i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
		REQUIRE(!mkdir(dirs[i], 0700));
	REQUIRE(!mkdir("bottom/sub", 0700));
	for (unsigned int i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		fd = opened(files[i], O_WRONLY | O_CREAT | O_EXCL);
		REQUIRE(write(fd, contents[i], 4) == 4);
		close(fd);
	}
	REQUIRE(!setxattr("top/both", "user.keep", "value", 5, 0));
	for (unsigned int i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		REQUIRE(mount("c1", "merged", type, i ? 0 : MS_RDONLY, bad[i]) < 0);
		REQUIRE(errno == EINVAL);
	}
	REQUIRE(!mount("c1", "merged", type, MS_RDONLY, "lowerdir=top:bottom"));
	check_data("merged/both", "top1");
	check_data("merged/only", "only");
	REQUIRE(open("merged/only", O_WRONLY) == -1 && errno == EROFS);
	REQUIRE(!umount("merged"));
	REQUIRE(!mount("c1", "merged", type, 0, user));
	REQUIRE(!umount("merged"));
	REQUIRE(!mount("c1", "merged", type, 0, rw));
	REQUIRE(!stat("merged/both", &before));
	fd = opened("merged/both", O_WRONLY | O_TRUNC);
	REQUIRE(write(fd, "copy", 4) == 4);
	close(fd);
	REQUIRE(!stat("merged/both", &after) && before.st_ino == after.st_ino);
	REQUIRE(getxattr("merged/both", "user.keep", value, sizeof(value)) == 5);
	REQUIRE(!memcmp(value, "value", 5));
	REQUIRE(!unlink("merged/sub/old") && !rmdir("merged/sub") && !mkdir("merged/sub", 0700));
	REQUIRE(getxattr("write/sub", opaque, value, sizeof(value)) == 1 && value[0] == 'y');
	REQUIRE(access("merged/sub/old", F_OK) < 0 && errno == ENOENT);
	REQUIRE(!umount("merged"));
	REQUIRE(!mount("c1", "merged", type, 0, rw));
	REQUIRE(access("merged/sub/old", F_OK) < 0 && errno == ENOENT);
	check_data("merged/both", "copy");
	check_data("top/both", "top1");
	check_data("bottom/sub/old", "old!");
	REQUIRE(!umount("merged") && !chdir("/"));
	printf("C1-OK %s: lower priority, read-only, option errors, inode, xattr and opaque remount\n",
	       type);
}
#endif

static void test_layers(void)
{
	const char *dirs[] = {"lower", "upper", "work", "view", "normal", "temp"};
	const char opts[] = "lowerdir=/mnt/lower,upperdir=/mnt/upper,workdir=/mnt/work";
	const char normal[] = "lowerdir=/mnt/lower,upperdir=/mnt/normal,workdir=/mnt/temp";
	char path[80];
	int fd;

	for (unsigned int i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		snprintf(path, sizeof(path), "/mnt/%s", dirs[i]);
		REQUIRE(!mkdir(path, 0700));
	}
	fd = opened("/mnt/lower/base", O_CREAT | O_WRONLY | O_EXCL);
	REQUIRE(write(fd, "orig", 4) == 4);
	close(fd);
	REQUIRE(!mkdir("/mnt/lower/dir", 0700));
#ifdef C1_LAYER_PARAMS
	struct statfs fs;

	test_multilayer("erofs", "trusted.erofs.opaque");
	test_multilayer("overlay", "trusted.overlay.opaque");
	parameter(MYT "metacopy", "Y\n");
	parameter(MYT "redirect_dir", "Y\n");
	parameter(MYT "redirect_always_follow", "N\n");
	parameter(MYT "index", "Y\n");
	parameter(MYT "xino_auto", "Y\n");
	parameter(MYT "nfs_export", "N\n");
	parameter(MYT "redirect_max", "256\n");
	parameter(MYT "check_copy_up", "N\n");
	REQUIRE(!link("/mnt/lower/base", "/mnt/lower/hard"));
	close(opened("/mnt/lower/gone", O_CREAT | O_WRONLY));
#endif
	REQUIRE(!mount("c1", "/mnt/view", "erofs", MS_NODEV | MS_NOSUID, opts));
	REQUIRE(!chmod("/mnt/view/base", 0640));
	REQUIRE(getxattr("/mnt/upper/base", "trusted.erofs.metacopy", NULL, 0) >= 0);
	REQUIRE(getxattr("/mnt/view/base", "trusted.erofs.metacopy", NULL, 0) == -1);
	REQUIRE(setxattr("/mnt/view/base", "trusted.erofs.redirect", "/x", 2, 0) == -1);
	check_data("/mnt/view/base", "orig");
	REQUIRE(!rename("/mnt/view/dir", "/mnt/view/moved"));
	REQUIRE(getxattr("/mnt/upper/moved", "trusted.erofs.redirect", NULL, 0) > 0);
	fd = opened("/mnt/view/base", O_WRONLY);
	REQUIRE(write(fd, "copy", 4) == 4 && !fsync(fd));
	close(fd);
#ifdef C1_LAYER_PARAMS
	REQUIRE(!statfs("/mnt/view", &fs) && fs.f_type == 0xe0f5e1e2);
	check_data("/mnt/view/hard", "copy");
	REQUIRE(!unlink("/mnt/view/gone") && !access("/mnt/lower/gone", F_OK));
#endif
	REQUIRE(!umount("/mnt/view"));
	check_data("/mnt/lower/base", "orig");
	check_data("/mnt/upper/base", "copy");
	REQUIRE(!mount("c1", "/mnt/view", "erofs", MS_NODEV | MS_NOSUID, opts));
	check_data("/mnt/view/base", "copy");
	REQUIRE(!access("/mnt/view/moved", F_OK) && access("/mnt/view/dir", F_OK));
	REQUIRE(!umount("/mnt/view"));
#ifdef C1_LAYER_PARAMS
	set_parameter(MYT "metacopy", 'N');
	set_parameter(MYT "index", 'N');
	parameter(MYT "index", "N\n");
	parameter(OVL "metacopy", "Y\n");
	parameter(OVL "index", "N\n");
	fd = opened("/mnt/lower/extra", O_CREAT | O_WRONLY);
	REQUIRE(write(fd, "full", 4) == 4);
	close(fd);
	REQUIRE(!mount("c1", "/mnt/view", "erofs", 0, opts));
	REQUIRE(access("/mnt/view/gone", F_OK) == -1 && errno == ENOENT);
	REQUIRE(!chmod("/mnt/view/extra", 0640));
	check_data("/mnt/upper/extra", "full");
	REQUIRE(getxattr("/mnt/upper/extra", "trusted.erofs.metacopy", NULL, 0) < 0);
	REQUIRE(!umount("/mnt/view"));
	set_parameter(MYT "index", 'Y');
	parameter(OVL "index", "N\n");
#endif
	REQUIRE(!mount("overlay", "/mnt/view", "overlay", 0, normal));
#ifdef C1_LAYER_PARAMS
	REQUIRE(!statfs("/mnt/view", &fs) && fs.f_type == 0x794c7630);
	set_parameter(MYT "metacopy", 'Y');
	puts("C1-OK mytfs: independent defaults, type, hard links, whiteout and full copy");
#endif
	REQUIRE(!chmod("/mnt/view/base", 0640));
	REQUIRE(getxattr("/mnt/normal/base", "trusted.overlay.metacopy", NULL, 0) >= 0);
	REQUIRE(getxattr("/mnt/normal/base", "trusted.erofs.metacopy", NULL, 0) < 0);
	REQUIRE(!umount("/mnt/view"));
	puts("C1-OK layered mounts: metacopy, redirect, copy-up, remount, separate overlay xattrs");
}
#endif

#ifdef C1_NS_ISOLATION
static ino_t ns_id(const char *path)
{
	struct stat st;

	REQUIRE(!stat(path, &st));
	return st.st_ino;
}

static long long realtime_ns(void)
{
	struct timespec ts;

	REQUIRE(!clock_gettime(CLOCK_REALTIME, &ts));
	return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Run only on the diskless virt machine. No host mounts or clock changes. */
static void namespace_isolation(void)
{
	ino_t mnt = ns_id("/proc/self/ns/mnt");
	ino_t time = ns_id("/proc/self/ns/time");
	long long start = realtime_ns(), sample;
	int fds[2], release[2], status;
	pid_t pid;

	REQUIRE(!pipe(fds) && !pipe(release));
	pid = fork();
	REQUIRE(pid >= 0);
	if (!pid) {
		ino_t next;
		pid_t worker;

		close(fds[0]);
		close(release[1]);
		REQUIRE(!unshare(CLONE_NEWNS | CLONE_NEWTIME));
		REQUIRE(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
		REQUIRE(ns_id("/proc/self/ns/mnt") != mnt);
		REQUIRE(ns_id("/proc/self/ns/time") == time);
		next = ns_id("/proc/self/ns/time_for_children");
		REQUIRE(next != time);
		REQUIRE(!mount("tmpfs", "/mnt", "tmpfs", MS_NODEV | MS_NOSUID, "size=1m"));
		close(opened("/mnt/private", O_CREAT | O_EXCL | O_WRONLY));
		REQUIRE(!mount(NULL, "/mnt", NULL, MS_REMOUNT | MS_RDONLY | MS_NODEV |
			       MS_NOSUID, NULL));
		worker = fork();
		REQUIRE(worker >= 0);
		if (!worker) {
			REQUIRE(ns_id("/proc/self/ns/time") == next);
			REQUIRE(!access("/mnt/private", R_OK));
			REQUIRE(open("/mnt/private", O_WRONLY) == -1 && errno == EROFS);
			sample = realtime_ns();
			REQUIRE(write(fds[1], &sample, sizeof(sample)) == sizeof(sample));
			_exit(0);
		}
		REQUIRE(waitpid(worker, &status, 0) == worker);
		REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		REQUIRE(read(release[0], &sample, 1) == 0);
		REQUIRE(!umount("/mnt"));
		_exit(0);
	}
	close(fds[1]);
	REQUIRE(read(fds[0], &sample, sizeof(sample)) == sizeof(sample));
	close(fds[0]);
	REQUIRE(sample >= start && sample <= realtime_ns());
	/* The other namespace still has the mount at this point. */
	REQUIRE(access("/mnt/private", F_OK) == -1 && errno == ENOENT);
	close(release[0]);
	close(release[1]);
	REQUIRE(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
	REQUIRE(ns_id("/proc/self/ns/mnt") == mnt && ns_id("/proc/self/ns/time") == time);
	REQUIRE(access("/mnt/private", F_OK) == -1 && errno == ENOENT);
	puts("C1-OK namespaces: private read-only mount, distinct time namespace, shared realtime");
}
#endif

static void storage(void)
{
	int img = opened("/disk", O_RDWR), loop = opened("/dev/loop0", O_RDWR);
	int ctl = opened("/dev/mapper/control", O_RDWR);
	char value[4] = {0};
	int fd;

	REQUIRE(!ioctl(loop, LOOP_SET_FD, img));
	dm(ctl, DM_DEV_CREATE);
	dm(ctl, DM_TABLE_LOAD);
	dm(ctl, DM_DEV_SUSPEND); /* resume */
	REQUIRE(!mount("/dev/dm-0", "/mnt", "ext4", 0, NULL));
#ifdef C1_MYT_FS
	test_layers();
#endif
	fd = opened("/mnt/probe", O_WRONLY | O_CREAT | O_EXCL);
	REQUIRE(write(fd, "C1!", 3) == 3);
	REQUIRE(!fsync(fd));
	close(fd);
	REQUIRE(!umount("/mnt"));
	REQUIRE(!mount("/dev/dm-0", "/mnt", "ext4", MS_RDONLY, NULL));
	fd = opened("/mnt/probe", O_RDONLY);
	REQUIRE(read(fd, value, 3) == 3 && !strcmp(value, "C1!"));
	close(fd);
	REQUIRE(!umount("/mnt"));
	dm(ctl, DM_DEV_REMOVE);
	REQUIRE(!ioctl(loop, LOOP_CLR_FD, 0));
	close(ctl);
	close(loop);
	close(img);
	puts("C1-OK loop -> dm-linear -> ext4: rw/fsync/unmount/ro/read");
}

int main(void)
{
	char vers[16] = {0};

	if (getpid() != 1 || access("/c1-virt-only", F_OK))
		return 2;
	setbuf(stdout, NULL);
	REQUIRE(!mount("devtmpfs", "/dev", "devtmpfs", 0, NULL));
	REQUIRE(!mount("proc", "/proc", "proc", 0, NULL));
	REQUIRE(!mount("sysfs", "/sys", "sysfs", 0, NULL));
	REQUIRE(!mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, NULL));
	int fd = opened("/sys/fs/selinux/policyvers", O_RDONLY);
	REQUIRE(read(fd, vers, sizeof(vers)-1) > 0 && atoi(vers) >= 33);
	close(fd);
	printf("C1-OK global SELinux policyvers=%s (no namespace test)\n", vers);
	run_test("/c1-uapi", NULL, 0);
#ifdef C1_RADIO
	run_test("/c1-radio", NULL, 0);
#endif
#ifdef C1_INPUT
	run_test("/c1-input-map", "0", 0);
	run_test("/c1-input-map", "15", 0);
	run_test("/c1-input-map", "29", 0);
	run_test("/c1-input-map", "30", 2);
	REQUIRE(!unlink("/dev/myinput29"));
	run_test("/c1-input-map", "29", 1);
	puts("C1-VM map: slots 0/15/29, rejected 30 and missing controller");
#endif
#ifdef C1_XH2A
	xh2a_no_card();
#endif
#ifdef C1_NS_ISOLATION
	namespace_isolation();
#endif
#ifdef C1_EXTRAS
	run_test("/c1-extras", NULL, 0);
#endif
	storage();
	puts("C1-VIRT-PASS");
	reboot(RB_POWER_OFF);
	return 0;
}
