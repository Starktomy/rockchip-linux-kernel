// SPDX-License-Identifier: GPL-2.0-only
/* C1 diskless guest only. No physical UDC or external network required. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netfilter_ipv4/ip_tables.h>
#include <linux/netfilter_ipv6/ip6_tables.h>
#include <linux/netlink.h>
#include <linux/if.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <linux/usbdevice_fs.h>
#include <unistd.h>
#include "xt_quota2.h"
#include "f_accessory.h"

#define CHECK(x) do { \
	if (!(x)) { \
		printf("C1-FAIL extras:%d %s errno=%d\n", __LINE__, #x, errno); \
		_exit(1); \
	} \
} while (0)

static void finish(pid_t pid)
{
	int status;

	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFEXITED(status) && !WEXITSTATUS(status));
}

static void put(const char *path, const char *value, int error)
{
	int fd = open(path, O_WRONLY);
	ssize_t n;

	CHECK(fd >= 0);
	n = write(fd, value, strlen(value));
	CHECK(error ? n == -1 && errno == error : n == (ssize_t)strlen(value));
	close(fd);
}

static void expect(const char *path, const char *value)
{
	char buf[80] = {};
	int fd = open(path, O_RDONLY);

	CHECK(fd >= 0 && read(fd, buf, sizeof(buf) - 1) == (ssize_t)strlen(value));
	CHECK(!strcmp(buf, value));
	close(fd);
}

#define CONFIG "/sys/kernel/config"
#define GADGET CONFIG "/usb_gadget/c1"
#define ACC GADGET "/functions/accessory.test"
#define AUDIO GADGET "/functions/audio_source.test"
#define PCM "/sys/class/android_usb/f_audio_source/pcm"
#define DEV "/dev/usb_accessory"
#define CFG GADGET "/configs/c.1"

/* Linux 6.1 dummy_hcd has bulk endpoints but no isochronous endpoints. */
static void bind_gadget(int fd)
{
	unsigned short proto = 0;
	struct usbdevfs_ctrltransfer control = {
		.bRequestType = 0xc0, .bRequest = ACCESSORY_GET_PROTOCOL,
		.wLength = sizeof(proto), .timeout = 1000, .data = &proto,
	};
	char path[64];
	int host = -1;

	put(GADGET "/idVendor", "0x18d1", 0);
	put(GADGET "/idProduct", "0x2d00", 0);
	/* Fail the composite bind and verify the PCM is rolled back. */
	put(GADGET "/UDC", "dummy_udc.0", EBUSY);
	expect(PCM, "-1 -1\n");
	CHECK(!unlink(CFG "/audio"));
	put(GADGET "/UDC", "dummy_udc.0", 0);
	for (int i = 0; i < 150 && host < 0; i++) {
		FILE *fp;
		int num;

		usleep(20000);
		fp = fopen("/sys/bus/usb/devices/1-1/devnum", "r");
		if (!fp)
			continue;
		if (fscanf(fp, "%d", &num) == 1) {
			snprintf(path, sizeof(path), "/dev/bus/usb/001/%03d", num);
			host = open(path, O_RDWR);
		}
		fclose(fp);
	}
	CHECK(host >= 0);
	CHECK(ioctl(host, USBDEVFS_CONTROL, &control) == 2 && proto == 2);
	control = (struct usbdevfs_ctrltransfer) {
		.bRequestType = 0x40, .bRequest = ACCESSORY_SET_AUDIO_MODE,
		.wValue = 1, .timeout = 1000,
	};
	CHECK(!ioctl(host, USBDEVFS_CONTROL, &control));
	CHECK(ioctl(fd, ACCESSORY_GET_AUDIO_MODE) == 1);
	close(host);
	put(GADGET "/UDC", "\n", 0);
	for (int i = 0; i < 100 && !access(path, F_OK); i++)
		usleep(20000);
	CHECK(access(path, F_OK) < 0 && errno == ENOENT);
}

static void gadgets(void)
{
	int module = open("/dummy_hcd.ko", O_RDONLY);

	/* The stock C1 config enables g_serial, which would claim our UDC. */
	put("/sys/module/g_serial/parameters/enable", "0", 0);
	CHECK(module >= 0 && !syscall(SYS_finit_module, module, "", 0));
	close(module);
	CHECK(!mount("configfs", CONFIG, "configfs", 0, NULL));
	for (int i = 0; i < 3; i++) {
		int fd;

		CHECK(!mkdir(GADGET, 0700));
		CHECK(!mkdir(ACC, 0700));
		CHECK(!mkdir(AUDIO, 0700));
		CHECK(mkdir(ACC "2", 0700) < 0 && errno == EBUSY);
		CHECK(mkdir(AUDIO "2", 0700) < 0 && errno == EBUSY);
		expect(PCM, "-1 -1\n");
		fd = open(DEV, O_RDWR | O_CLOEXEC);
		CHECK(fd >= 0 && open(DEV, O_RDWR) < 0 && errno == EBUSY);
		CHECK(!ioctl(fd, ACCESSORY_IS_START_REQUESTED));
		CHECK(!ioctl(fd, ACCESSORY_GET_AUDIO_MODE));
		CHECK(!mkdir(CFG, 0700));
		CHECK(!symlink(ACC, CFG "/acc"));
		CHECK(!symlink(AUDIO, CFG "/audio"));
		bind_gadget(fd);
		CHECK(!unlink(CFG "/acc"));
		CHECK(!rmdir(CFG));
		CHECK(!rmdir(AUDIO) && !rmdir(ACC));
		CHECK(access(DEV, F_OK) < 0 && errno == ENOENT);
		CHECK(access(PCM, F_OK) < 0 && errno == ENOENT);
		close(fd);
		CHECK(!rmdir(GADGET));
	}
	CHECK(!umount(CONFIG));
	puts("C1-OK USB: AOA v2, audio mode, exclusive open, PCM rollback, three dummy UDC cycles");
}

#define SET "/proc/uid_procstat/set"
#define REMOVE "/proc/uid_cputime/remove_uid_range"
#define CPU "/proc/uid_cputime/show_uid_stat"
#define IO "/proc/uid_io/stats"

static int row(const char *path, unsigned int uid, unsigned long long *values, int count)
{
	char line[512];
	FILE *f = fopen(path, "r");
	int found = 0;

	CHECK(f);
	while (fgets(line, sizeof(line), f)) {
		char *next;
		unsigned long id = strtoul(line, &next, 10);

		if (id != uid)
			continue;
		CHECK(!found++);
		if (*next == ':')
			next++;
		for (int i = 0; i < count; i++) {
			char *prev = next;

			values[i] = strtoull(prev, &next, 10);
			CHECK(prev != next);
		}
		CHECK(*next == '\n');
	}
	CHECK(!ferror(f));
	fclose(f);
	return found;
}

static void uid_io(int fd)
{
	pid_t pid = fork();

	CHECK(pid >= 0);
	if (!pid) {
		CHECK(!setuid(12345));
		CHECK(write(fd, "uidstats", 8) == 8 && !fsync(fd));
		for (int i = 0; i < 5000; i++)
			CHECK(getpid() > 0);
		_exit(0);
	}
	finish(pid);
}

static void accounting(void)
{
	unsigned long long data[10];
	int fd = open("/uid-test", O_CREAT | O_RDWR, 0600);
	pid_t pid;

	CHECK(fd >= 0);
	put(SET, "12345 2", EINVAL);
	put(REMOVE, "12346-12345", EINVAL);
	put(SET, "12345 0", 0);
	uid_io(fd);
	put(SET, "12345 1", 0);
	uid_io(fd);
	close(fd);
	CHECK(row(IO, 12345, data, 10));
	CHECK(data[1] >= 8 && data[5] >= 8 && data[8] == 1 && data[9] == 1);
	CHECK(row(CPU, 12345, data, 2) && data[0] + data[1] > 0);
	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		CHECK(!unshare(CLONE_NEWPID));
		pid = fork();
		CHECK(pid >= 0);
		if (!pid) {
			CHECK(getpid() == 1 && !row(IO, 12345, data, 10));
			put(SET, "12345 1", 0);
			CHECK(row(IO, 12345, data, 10) && !data[8] && !data[9]);
			put(REMOVE, "0-4294967295", 0);
			_exit(0);
		}
		finish(pid);
		_exit(0);
	}
	finish(pid);
	CHECK(row(IO, 12345, data, 10) && data[8] == 1 && data[9] == 1);
	put(REMOVE, "12345-12345", 0);
	CHECK(!row(IO, 12345, data, 10) && !row(CPU, 12345, data, 2));
	puts("C1-OK uid_sys_stats: CPU, foreground/background IO, fsync, exit, range and PID isolation");
}

#define COUNTER "/proc/net/xt_quota/c1"
#define RULE_SIZE (sizeof(struct ipt_entry) + sizeof(struct xt_entry_match) + \
		   sizeof(struct xt_quota_mtinfo2) + sizeof(struct xt_standard_target))

static void revision(int family, int level, int opt)
{
	struct xt_get_revision rev = { .name = "quota2", .revision = 3 };
	socklen_t len = sizeof(rev);
	int fd = socket(family, SOCK_RAW, IPPROTO_RAW);

	CHECK(fd >= 0 && !getsockopt(fd, level, opt, &rev, &len));
	close(fd);
}

/* Insert one UDP accounting rule ahead of the fresh OUTPUT policy. */
static void quota_rule(int fd, int add)
{
	struct ipt_getinfo info = { .name = "filter" };
	struct xt_counters counters[8];
	struct ipt_get_entries *all;
	struct ipt_replace *table;
	socklen_t len = sizeof(info);
	unsigned int pos;
	int delta = add ? (int)RULE_SIZE : -(int)RULE_SIZE;
	char *src, *dst;

	CHECK(!getsockopt(fd, SOL_IP, IPT_SO_GET_INFO, &info, &len));
	CHECK(info.num_entries == (add ? 4U : 5U));
	len = sizeof(*all) + info.size;
	all = calloc(1, len);
	CHECK(all);
	strcpy(all->name, info.name);
	all->size = info.size;
	CHECK(!getsockopt(fd, SOL_IP, IPT_SO_GET_ENTRIES, all, &len));
	pos = info.hook_entry[NF_INET_LOCAL_OUT];
	CHECK(info.underflow[NF_INET_LOCAL_OUT] == pos + (add ? 0 : RULE_SIZE));
	table = calloc(1, sizeof(*table) + info.size + delta);
	CHECK(table);
	strcpy(table->name, info.name);
	table->valid_hooks = info.valid_hooks;
	table->num_entries = info.num_entries + (add ? 1 : -1);
	table->size = info.size + delta;
	table->num_counters = info.num_entries;
	table->counters = counters;
	for (int i = 0; i < NF_INET_NUMHOOKS; i++) {
		table->hook_entry[i] = info.hook_entry[i];
		if (info.hook_entry[i] > pos)
			table->hook_entry[i] += delta;
		table->underflow[i] = info.underflow[i];
		if (info.underflow[i] >= pos)
			table->underflow[i] += delta;
	}
	src = (char *)all->entrytable;
	dst = (char *)table->entries;
	memcpy(dst, src, pos);
	if (add) {
		struct ipt_entry *entry = (void *)(dst + pos);
		struct xt_entry_match *match = (void *)entry->elems;
		struct xt_quota_mtinfo2 *q = (void *)match->data;
		struct xt_standard_target *target;

		match->u.user.match_size = sizeof(*match) + sizeof(*q);
		strcpy(match->u.user.name, "quota2");
		match->u.user.revision = 3;
		strcpy(q->name, "c1");
		q->flags = XT_QUOTA_PACKET;
		q->quota = 5;
		entry->ip.proto = IPPROTO_UDP;
		entry->next_offset = RULE_SIZE;
		entry->target_offset = RULE_SIZE - sizeof(*target);
		target = (void *)ipt_get_target(entry);
		target->target.u.user.target_size = sizeof(*target);
		target->verdict = -NF_ACCEPT - 1;
		memcpy(dst + pos + RULE_SIZE, src + pos, info.size - pos);
	} else {
		memcpy(dst + pos, src + pos + RULE_SIZE, table->size - pos);
	}
	CHECK(!setsockopt(fd, SOL_IP, IPT_SO_SET_REPLACE, table, sizeof(*table) + table->size));
	free(table);
	free(all);
}

static void quota(void)
{
	struct sockaddr_in peer = { .sin_family = AF_INET, .sin_port = htons(9876),
				    .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	struct sockaddr_nl addr = { .nl_family = AF_NETLINK, .nl_groups = 1 };
	struct ifreq lo = { .ifr_name = "lo", .ifr_flags = IFF_UP };
	struct pollfd pfd = { .events = POLLIN };
	_Alignas(8) char msg[512];
	int fd, udp;
	pid_t pid;

	CHECK(!unshare(CLONE_NEWNET));
	revision(AF_INET, SOL_IP, IPT_SO_GET_REVISION_MATCH);
	revision(AF_INET6, SOL_IPV6, IP6T_SO_GET_REVISION_MATCH);
	fd = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
	udp = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(fd >= 0 && udp >= 0 && !ioctl(udp, SIOCSIFFLAGS, &lo));
	pfd.fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_NFLOG);
	CHECK(pfd.fd >= 0 && !bind(pfd.fd, (void *)&addr, sizeof(addr)));
	quota_rule(fd, 1);
	expect(COUNTER, "5\n");
	put(COUNTER, "bad", EINVAL);
	put(COUNTER, "2\n", 0);
	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		int other;

		CHECK(!unshare(CLONE_NEWNET));
		CHECK(access(COUNTER, F_OK) == -1 && errno == ENOENT);
		other = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
		CHECK(other >= 0);
		quota_rule(other, 1);
		expect(COUNTER, "5\n");
		close(other);
		_exit(0); /* Exercise namespace teardown with an installed rule. */
	}
	finish(pid);
	expect(COUNTER, "2\n");
	for (int i = 0; i < 3; i++) {
		CHECK(sendto(udp, "u", 1, 0, (void *)&peer, sizeof(peer)) == 1);
		expect(COUNTER, i ? "0\n" : "1\n");
	}
	CHECK(poll(&pfd, 1, 200) == 1);
	CHECK(recv(pfd.fd, msg, sizeof(msg), 0) >= (ssize_t)sizeof(struct nlmsghdr));
	CHECK(((struct nlmsghdr *)msg)->nlmsg_type == 112);
	CHECK(!poll(&pfd, 1, 10));
	quota_rule(fd, 0);
	CHECK(access(COUNTER, F_OK) == -1 && errno == ENOENT);
	close(udp);
	close(fd);
	close(pfd.fd);
	puts("C1-OK quota2: IPv4/IPv6 rev3, UDP countdown, single NFLOG event, netns isolation and removal");
}

int main(void)
{
	if (access("/c1-virt-only", F_OK) || getppid() != 1)
		return 2;
	setbuf(stdout, NULL);
	gadgets();
	accounting();
	quota();
	return 0;
}
