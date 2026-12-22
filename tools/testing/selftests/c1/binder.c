// SPDX-License-Identifier: GPL-2.0
/* Two independent handle-zero endpoints in the enforcing PID 1 test. */
#include <fcntl.h>
#include <linux/android/binder.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "ns-test.h"

#define MAP_SIZE (128 * 1024)

static int endpoint(const char *path)
{
	int fd = open(path, O_RDWR | O_CLOEXEC);

	MUST(fd >= 0);
	MUST(mmap(NULL, MAP_SIZE, PROT_READ, MAP_PRIVATE, fd, 0) != MAP_FAILED);
	return fd;
}

/* Commands are packed on the wire, including on a 64-bit ABI. */
static void send_cmd(int fd, uint32_t cmd, const void *payload)
{
	char data[sizeof(cmd) + sizeof(struct binder_transaction_data)];
	struct binder_write_read wr = {
		.write_buffer = (uintptr_t)data,
		.write_size = sizeof(cmd) + _IOC_SIZE(cmd),
	};

	MUST(wr.write_size <= sizeof(data));
	memcpy(data, &cmd, sizeof(cmd));
	if (_IOC_SIZE(cmd))
		memcpy(data + sizeof(cmd), payload, _IOC_SIZE(cmd));
	MUST(!ioctl(fd, BINDER_WRITE_READ, &wr));
	MUST(wr.write_consumed == wr.write_size);
}

static struct binder_transaction_data receive(int fd, uint32_t expected)
{
	struct binder_transaction_data tr;
	char data[256];

	for (;;) {
		struct binder_write_read wr = {
			.read_buffer = (uintptr_t)data, .read_size = sizeof(data),
		};

		MUST(!ioctl(fd, BINDER_WRITE_READ, &wr));
		MUST(wr.read_consumed && wr.read_consumed <= sizeof(data));
		for (size_t i = 0; i < wr.read_consumed;) {
			uint32_t cmd;

			MUST(i + sizeof(cmd) <= wr.read_consumed);
			memcpy(&cmd, data + i, sizeof(cmd));
			i += sizeof(cmd);
			if (cmd == BR_TRANSACTION_COMPLETE && cmd == expected) {
				MUST(i == wr.read_consumed);
				return (struct binder_transaction_data){0};
			}
			if (cmd == BR_NOOP || cmd == BR_TRANSACTION_COMPLETE ||
			    cmd == BR_SPAWN_LOOPER)
				continue;
			MUST(cmd == expected && i + sizeof(tr) == wr.read_consumed);
			memcpy(&tr, data + i, sizeof(tr));
			return tr;
		}
	}
}

static void call_manager(const char *path, uint32_t tag)
{
	int fd = endpoint(path);
	int file = open("/target", O_RDONLY | O_CLOEXEC);
	struct binder_fd_object obj = {
		.hdr.type = BINDER_TYPE_FD, .fd = file,
	};
	binder_size_t offset = 0;
	struct binder_transaction_data tr = {
		.code = tag, .data_size = sizeof(obj), .offsets_size = sizeof(offset),
		.data.ptr.buffer = (uintptr_t)&obj, .data.ptr.offsets = (uintptr_t)&offset,
	};

	MUST(file >= 0);
	MUST(ioctl(fd, BINDER_SET_CONTEXT_MGR, 0) == -1 && errno == EBUSY);
	send_cmd(fd, BC_TRANSACTION, &tr);
	close(file);
	tr = receive(fd, BR_REPLY);
	MUST(tr.data_size == sizeof(tag) && !tr.offsets_size);
	MUST(*(uint32_t *)(uintptr_t)tr.data.ptr.buffer == ~tag);
	send_cmd(fd, BC_FREE_BUFFER, &tr.data.ptr.buffer);
	close(fd);
}

static void serve(int fd, pid_t client, uint32_t tag)
{
	struct binder_transaction_data tr = receive(fd, BR_TRANSACTION);
	struct binder_fd_object *obj = (void *)(uintptr_t)tr.data.ptr.buffer;
	struct stat src, dst;
	uint32_t answer = ~tag;
	struct binder_transaction_data reply = {
		.data_size = sizeof(answer), .data.ptr.buffer = (uintptr_t)&answer,
	};

	MUST(tr.code == tag && tr.sender_pid == client);
	MUST(tr.data_size == sizeof(*obj) && tr.offsets_size == sizeof(binder_size_t));
	MUST(!*(binder_size_t *)(uintptr_t)tr.data.ptr.offsets);
	MUST(obj->hdr.type == BINDER_TYPE_FD);
	MUST(!stat("/target", &src) && !fstat(obj->fd, &dst));
	MUST(src.st_dev == dst.st_dev && src.st_ino == dst.st_ino);
	MUST(fchmod(obj->fd, 0600) == -1 && errno == EACCES);
	close(obj->fd);
	send_cmd(fd, BC_REPLY, &reply);
	send_cmd(fd, BC_FREE_BUFFER, &tr.data.ptr.buffer);
	receive(fd, BR_TRANSACTION_COMPLETE);
}

void binder_test(void)
{
	const char *paths[] = { "/dev/binder1", "/dev/binder4" };
	struct flat_binder_object mgr = {
		.hdr.type = BINDER_TYPE_BINDER, .flags = FLAT_BINDER_FLAG_ACCEPTS_FDS,
	};
	int servers[2], status;
	pid_t client;

	MUST(!mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID | MS_NOEXEC, NULL));
	for (int i = 0; i < 2; i++) {
		servers[i] = endpoint(paths[i]);
		MUST(!ioctl(servers[i], BINDER_SET_CONTEXT_MGR_EXT, &mgr));
		send_cmd(servers[i], BC_ENTER_LOOPER, NULL);
	}
	client = fork();
	MUST(client >= 0);
	if (!client) {
		close(servers[0]);
		close(servers[1]);
		for (int i = 0; i < 2; i++)
			call_manager(paths[i], i + 1);
		_exit(0);
	}
	for (int i = 0; i < 2; i++)
		serve(servers[i], client, i + 1);
	MUST(waitpid(client, &status, 0) == client && WIFEXITED(status) && !WEXITSTATUS(status));
	close(servers[0]);
	close(servers[1]);
	puts("NS-OK binder1 + binder4: independent managers, request/reply, PID and FD checks");
}
