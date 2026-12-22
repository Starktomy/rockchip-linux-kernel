// SPDX-License-Identifier: GPL-2.0
/* Only for fresh, diskless VMs testing policy namespace isolation. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "ns-test.h"

#define SE "/sys/fs/selinux"

static dev_t se_dev(void)
{
	struct stat st;
	MUST(!stat(SE, &st));
	return st.st_dev;
}

static int read_flag(const char *path)
{
	char v;
	int fd = open(path, O_RDONLY);
	MUST(fd >= 0 && read(fd, &v, 1) == 1);
	close(fd);
	return v - '0';
}

static int initial_mount(void)
{
#ifdef C1_PIDNS
	char v;
	int fd = open(SE "/unshare", O_RDONLY);

	MUST(fd >= 0 && read(fd, &v, 1) == -1 && errno == EINVAL);
	close(fd);
	return !access(SE "/maxns", F_OK) && !access(SE "/maxnsdepth", F_OK);
#else
	return read_flag(SE "/unshare") == 0;
#endif
}

static int private_mount(void)
{
#ifdef C1_PIDNS
	return access(SE "/unshare", F_OK) < 0 && errno == ENOENT &&
	       access(SE "/maxns", F_OK) < 0 && errno == ENOENT &&
	       access(SE "/maxnsdepth", F_OK) < 0 && errno == ENOENT;
#else
	return read_flag(SE "/unshare") == 1;
#endif
}

static void one(const char *path)
{
	int fd = open(path, O_WRONLY);
	MUST(fd >= 0 && write(fd, "1", 1) == 1);
	close(fd);
}

static void write_policy(const char *path)
{
	static char data[1024 * 1024];
	struct stat st;
	int fd = open(path, O_RDONLY);

	MUST(fd >= 0 && !fstat(fd, &st) && st.st_size > 0 && st.st_size < (off_t)sizeof(data));
	MUST(read(fd, data, st.st_size) == st.st_size);
	close(fd);
	fd = open(SE "/load", O_WRONLY);
	MUST(fd >= 0 && write(fd, data, st.st_size) == st.st_size);
	close(fd);
}

static void load_policy(const char *path)
{
	write_policy(path);
	one(SE "/enforce");
	MUST(read_flag(SE "/enforce") == 1);
}

static void rights(int slot)
{
	/* The parent forbids unlink; only A forbids chmod; only B forbids mkdir. */
	const char *dir[] = {"/parent", "/a", "/b", "/after"};
	int ret = chmod("/target", 0600);
	MUST(slot == 1 ? (ret == -1 && errno == EACCES) : ret == 0);
	ret = mkdir(dir[slot], 0700);
	MUST(slot == 2 ? (ret == -1 && errno == EACCES) : ret == 0);
	MUST(unlink("/target") == -1 && errno == EACCES);
	printf("NS-OK slot=%d enforcing=1 chmod=%s mkdir=%s unlink=denied\n",
	       slot, slot == 1 ? "denied" : "allowed", slot == 2 ? "denied" : "allowed");
}


static void mount_state(void)
{
	MUST(!mount("selinuxfs", SE, "selinuxfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL));
}

#ifdef C1_NS61
static void write_expect(const char *path, const char *value, int error)
{
	int fd = open(path, O_WRONLY);
	ssize_t len = strlen(value);
	MUST(fd >= 0);
	ssize_t n = write(fd, value, len);
	MUST(error ? (n == -1 && errno == error) : n == len);
	close(fd);
}

/* Exercise file_receive on a descriptor opened by the parent. */
static void pass_fd(int sock, int slot)
{
	char c = 'x';
	struct iovec vec = {.iov_base = &c, .iov_len = 1};
	union { struct cmsghdr hdr; char buf[CMSG_SPACE(sizeof(int))]; } u = {0};
	struct msghdr msg = {
		.msg_iov = &vec, .msg_iovlen = 1,
		.msg_control = u.buf, .msg_controllen = sizeof(u.buf),
	};
	struct cmsghdr *h = CMSG_FIRSTHDR(&msg);
	int fd;

	if (!slot) {
		fd = open("/target", O_RDONLY | O_CLOEXEC);
		MUST(fd >= 0);
		h->cmsg_level = SOL_SOCKET;
		h->cmsg_type = SCM_RIGHTS;
		h->cmsg_len = CMSG_LEN(sizeof(fd));
		memcpy(CMSG_DATA(h), &fd, sizeof(fd));
		MUST(sendmsg(sock, &msg, 0) == 1);
	} else {
		MUST(recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) == 1);
		h = CMSG_FIRSTHDR(&msg);
		MUST(h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS &&
		     h->cmsg_len == CMSG_LEN(sizeof(fd)) && !(msg.msg_flags & MSG_CTRUNC));
		memcpy(&fd, CMSG_DATA(h), sizeof(fd));
		int ret = fchmod(fd, 0600);
		MUST(slot == 1 ? (ret == -1 && errno == EACCES) : ret == 0);
	}
	close(fd);
	close(sock);
}

/* Race superblock publication, lookup and removal in sibling namespaces. */
static void mount_churn(dev_t host)
{
	struct stat st;

	MUST(!mkdir("/second", 0700) || errno == EEXIST);
	for (int i = 0; i < 24; i++) {
		mount_state();
		dev_t id = se_dev();
		MUST(id != host);
		MUST(!mount("selinuxfs", "/second", "selinuxfs",
			    MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL));
		MUST(!stat("/second", &st) && st.st_dev == id);
		MUST(!umount("/second"));
		MUST(se_dev() == id);
		MUST(!umount(SE));
		MUST(se_dev() == host);
	}
}

static void reuse_slot(void)
{
	int status;
	pid_t pid = fork();
	MUST(pid >= 0);
	if (!pid) {
		MUST(!unshare(CLONE_NEWNS));
		MUST(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
		for (int i = 0; i < 120; i++) {
			int fd = open(SE "/unshare", O_WRONLY);
			MUST(fd >= 0);
			ssize_t n = write(fd, "1", 1);
			MUST(n == 1 || (n == -1 && errno == ENOSPC));
			close(fd);
			if (n == 1)
				break;
			usleep(25000);
		}
		mount_state();
		MUST(private_mount());
		load_policy("/a.bin");
		MUST(chmod("/target", 0600) == -1 && errno == EACCES);
		_exit(0);
	}
	MUST(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

/*
 * Simulate an OCI runtime: private PID/mount namespaces, a
 * container procfs and no host selinuxfs bind. The next exec is our test
 * double for first-stage init; it must own the first visible mount.
 */
struct launch {
	dev_t host;
	int guest;
};

static int start_container(void *arg)
{
	const struct launch *test = arg;
	char host[32];

	MUST(getpid() == 1);
	MUST(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
	MUST(!mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL));
#ifdef C1_PIDNS
	/* The inherited mount is still the parent's superblock. */
	MUST(se_dev() == test->host && initial_mount());
	write_expect(SE "/enforce", "1", EPERM);
#endif
	MUST(!umount(SE));
	snprintf(host, sizeof(host), "%llu", (unsigned long long)test->host);
#ifdef C1_PIDNS
	execl("/init", "/init", "--first-stage", host,
#else
	execl("/c1-preinit", "/c1-preinit", "/init", "--first-stage", host,
#endif
	      "androidboot.c1=test value", test->guest ? "guest" : "synthetic", NULL);
	MUST(0);
	return 1;
}

static void container_test(dev_t host, int expected, int guest)
{
	static _Alignas(16) char stack[128 * 1024];
	struct launch test = {host, guest};
	int status;
	pid_t pid = clone(start_container, stack + sizeof(stack),
			  CLONE_NEWPID | CLONE_NEWNS | SIGCHLD, &test);

#ifdef C1_PIDNS
	if (expected) {
		MUST(pid == -1 && errno == ENOSPC);
		MUST(se_dev() == host && initial_mount());
		return;
	}
#endif
	MUST(pid > 0);
	MUST(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
	MUST(WEXITSTATUS(status) == expected);
	MUST(se_dev() == host && read_flag(SE "/enforce") == 1);
	MUST(initial_mount());
	MUST(!chmod("/target", 0600));
	MUST(unlink("/target") == -1 && errno == EACCES);
}

#ifdef C1_PIDNS
/* An unloaded host policy must not prevent Android from loading its own. */
static int early_child(void *arg)
{
	dev_t parent = *(dev_t *)arg;

	MUST(getpid() == 1 && se_dev() == parent);
	MUST(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
	mount_state();
	MUST(se_dev() != parent && read_flag(SE "/enforce") == 0);
	MUST(access(SE "/maxns", F_OK) == -1 && errno == ENOENT);
	MUST(access(SE "/maxnsdepth", F_OK) == -1 && errno == ENOENT);
	load_policy("/a.bin");
	MUST(chmod("/target", 0600) < 0 && errno == EACCES);
	return 0;
}

static void check_creation(int denied)
{
	static _Alignas(16) char stack[128 * 1024];
	dev_t parent = se_dev();
	int status, enforcing = read_flag(SE "/enforce");
	pid_t pid = clone(early_child, stack + sizeof(stack),
			  CLONE_NEWPID | CLONE_NEWNS | SIGCHLD, &parent);

	if (denied) {
		MUST(pid < 0 && errno == EACCES);
		MUST(unshare(CLONE_NEWPID) == -1 && errno == EACCES);
		puts("NS-OK parent security:unshare denial stopped clone and unshare");
	} else {
		MUST(pid > 0 && waitpid(pid, &status, 0) == pid);
		MUST(WIFEXITED(status) && !WEXITSTATUS(status));
		puts("NS-OK child policy loaded before host policy");
	}
	MUST(se_dev() == parent && read_flag(SE "/enforce") == enforcing);
	MUST(initial_mount());
}

static void unshare_test(dev_t host)
{
	int status;
	pid_t supervisor = fork();

	MUST(supervisor >= 0);
	if (!supervisor) {
		pid_t child;
		dev_t fresh;

		MUST(!unshare(CLONE_NEWNS | CLONE_NEWPID));
		MUST(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
		MUST(se_dev() == host && initial_mount());
		write_expect(SE "/enforce", "1", EPERM);
		mount_state();
		fresh = se_dev();
		MUST(fresh != host && private_mount() && read_flag(SE "/enforce") == 0);
		load_policy("/b.bin");
		child = fork();
		MUST(child >= 0);
		if (!child) {
			pid_t worker;

			MUST(getpid() == 1 && private_mount());
			MUST(se_dev() == fresh && read_flag(SE "/enforce") == 1);
			MUST(mkdir("/blocked", 0700) < 0 && errno == EACCES);
			MUST(!umount(SE));
			mount_state();
			MUST(se_dev() == fresh && private_mount());
			worker = fork();
			MUST(worker >= 0);
			if (!worker) {
				MUST(se_dev() == fresh && read_flag(SE "/enforce") == 1);
				MUST(mkdir("/blocked", 0700) < 0 && errno == EACCES);
				MUST(unlink("/target") < 0 && errno == EACCES);
				_exit(0);
			}
			MUST(waitpid(worker, &status, 0) == worker);
			MUST(WIFEXITED(status) && !WEXITSTATUS(status));
			MUST(unshare(CLONE_NEWPID) == -1 && errno == ENOSPC);
			MUST(mkdir("/blocked", 0700) < 0 && errno == EACCES);
			MUST(read_flag(SE "/enforce") == 1);
			_exit(0);
		}
		MUST(waitpid(child, &status, 0) == child && WIFEXITED(status));
		MUST(!WEXITSTATUS(status) && private_mount());
		MUST(se_dev() == fresh && read_flag(SE "/enforce") == 1);
		MUST(mkdir("/blocked", 0700) < 0 && errno == EACCES);
		_exit(0);
	}
	MUST(waitpid(supervisor, &status, 0) == supervisor && WIFEXITED(status));
	MUST(!WEXITSTATUS(status) && se_dev() == host);
	puts("NS-OK unshare: private before fork, inherited by PID 1, retained after exit");
}
#endif

static void first_stage(int argc, char **argv)
{
	MUST(argc == 5 && !strcmp(argv[0], "/init"));
	MUST(!strcmp(argv[3], "androidboot.c1=test value"));
	MUST(access(SE "/unshare", F_OK) == -1 && errno == ENOENT);
	mount_state();
	MUST(se_dev() != (dev_t)strtoull(argv[2], NULL, 10));
#ifdef C1_PIDNS
	MUST(read_flag(SE "/enforce") == 0);
	one(SE "/enforce");
	puts("NS-OK clone: direct /init received private SELinux state without wrapper");
#endif
	MUST(private_mount() && read_flag(SE "/enforce") == 1);
	if (!strcmp(argv[4], "guest")) {
		write_policy("/guest.bin");
		_exit(0);
	}
	MUST(!strcmp(argv[4], "synthetic"));
	write_policy("/a.bin");
	execl("/init", "/init", "--second-stage", NULL);
	MUST(0);
}

static void second_stage(void)
{
	MUST(private_mount() && read_flag(SE "/enforce") == 1);
	MUST(chmod("/target", 0600) == -1 && errno == EACCES);
	MUST(unlink("/target") == -1 && errno == EACCES);
	binder_test();
	_exit(0);
}
#endif

int main(int argc, char **argv)
{
	int release[2], ready[2], status;
	dev_t host, ids[2];

	if (getpid() != 1 || access("/ns-virt-only", F_OK))
		return 2;
	setbuf(stdout, NULL);
#ifdef C1_NS61
	if (argc > 1 && !strcmp(argv[1], "--first-stage"))
		first_stage(argc, argv);
	if (argc == 2 && !strcmp(argv[1], "--second-stage"))
		second_stage();
#else
	(void)argv;
#endif
	MUST(argc == 1);
	MUST(!mount("sysfs", "/sys", "sysfs", 0, NULL));
	mount_state();
	MUST(initial_mount());
#ifdef C1_PIDNS
	MUST(!access(SE "/maxns", F_OK) && !access(SE "/maxnsdepth", F_OK));
#ifdef C1_POLICY33
	char version[8] = {0};
	int fd = open(SE "/policyvers", O_RDONLY);

	MUST(fd >= 0 && read(fd, version, sizeof(version)) == 2);
	MUST(!strcmp(version, "33"));
	close(fd);
#endif
	check_creation(0);
	load_policy("/deny.bin");
	check_creation(1);
#endif
	load_policy("/parent.bin");
	host = se_dev();
	rights(0);
#ifdef C1_NS61
	int pair[2][2];
	int guest = !access("/guest.bin", F_OK);

	write_expect(SE "/maxnsdepth", "33", ERANGE);
	write_expect(SE "/maxns", "65536", ERANGE);
	write_expect(SE "/maxnsdepth", "1", 0);
	write_expect(SE "/maxns", "3", 0);
	for (int i = 0; i < 2; i++)
		MUST(!socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, pair[i]));
#endif
	MUST(!pipe(release) && !pipe(ready));
	for (int i = 1; i <= 2; i++) {
		pid_t pid = fork();
		MUST(pid >= 0);
		if (pid)
			continue;
		close(ready[0]);
		close(release[1]);
		MUST(!unshare(CLONE_NEWNS));
		MUST(!mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL));
		one(SE "/unshare");
		MUST(se_dev() == host);
#ifdef C1_NS61
		write_expect(SE "/load", "x", EPERM);
		write_expect(SE "/enforce", "1", EPERM);
		write_expect(SE "/unshare", "1", EPERM);
		write_expect(SE "/maxns", "4", EPERM);
		mount_churn(host);
#endif
		mount_state();
		dev_t child = se_dev();
		MUST(child != host && private_mount());
		load_policy(i == 1 ? "/a.bin" : "/b.bin");
#ifdef C1_NS61
#ifdef C1_PIDNS
		MUST(unshare(CLONE_NEWPID) == -1 && errno == ENOSPC);
#else
		write_expect(SE "/unshare", "1", ENOSPC);
#endif
		MUST(se_dev() == child && read_flag(SE "/enforce") == 1);
#endif
		MUST(write(ready[1], &child, sizeof(child)) == sizeof(child));
		close(ready[1]);
		char token;
		MUST(read(release[0], &token, 1) == 1);
		rights(i);
#ifdef C1_NS61
		pass_fd(pair[i - 1][1], i);
		load_policy(i == 1 ? "/b.bin" : "/a.bin");
		int ret = chmod("/target", 0600);
		MUST(i == 2 ? (ret == -1 && errno == EACCES) : ret == 0);
		MUST(unlink("/target") == -1 && errno == EACCES);
		MUST(se_dev() == child);
#endif
		_exit(0);
	}
	close(ready[1]);
	close(release[0]);
	for (int i = 0; i < 2; i++)
		MUST(read(ready[0], &ids[i], sizeof(dev_t)) == sizeof(dev_t));
	MUST(ids[0] != ids[1]);
	MUST(read_flag(SE "/enforce") == 1 && initial_mount() && se_dev() == host);
	puts("NS-OK two concurrent children, three distinct selinuxfs instances");
#ifdef C1_NS61
	write_expect(SE "/unshare", "1", ENOSPC);
	MUST(se_dev() == host && initial_mount());
	for (int i = 0; i < 2; i++) {
		close(pair[i][1]);
		pass_fd(pair[i][0], 0);
	}
#endif
	MUST(write(release[1], "go", 2) == 2);
	for (int i = 0; i < 2; i++)
		MUST(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status));
	MUST(se_dev() == host && read_flag(SE "/enforce") == 1);
	rights(3);
#ifdef C1_NS61
	puts("NS-OK siblings completed 48 double mount/unmount cycles");
	puts("NS-OK parent writes blocked, namespace/depth limits, SCM_RIGHTS and child policy reload");
	write_expect(SE "/maxns", "2", 0);
	for (int i = 0; i < 6; i++)
		reuse_slot();
	MUST(se_dev() == host && read_flag(SE "/enforce") == 1);
	puts("NS-OK reused one child slot six times");
	write_expect(SE "/maxns", "1", 0);
	container_test(host, 125, guest);
#ifdef C1_PIDNS
	puts("NS-OK clone refused on exhausted namespace quota");
	write_expect(SE "/maxns", "6", 0);
	unshare_test(host);
#else
	puts("NS-OK PID 1 refused exec on exhausted namespace quota");
	write_expect(SE "/maxns", "3", 0);
#endif
	container_test(host, 0, guest);
	puts("NS-OK PID 1 exec, first selinuxfs mount, child enforcing and parent denial");
	if (guest)
		puts("NS-OK supplied binary policy loaded under enforcing child; parent denial intact");
	else
		puts("NS-OK second exec retained child and parent restrictions");
	puts("C1-NS61-PASS");
#else
	puts("C1-NS-REFERENCE-PASS");
#endif
	reboot(RB_POWER_OFF);
	return 0;
}
