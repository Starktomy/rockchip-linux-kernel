// SPDX-License-Identifier: GPL-2.0
/* Read-only probe for the two default C1 software radios. */
#include <err.h>
#include <linux/genetlink.h>
#include <linux/rtnetlink.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) errx(1, "radio:%d: %s", __LINE__, #x); } while (0)
#define FAMILY "CNSS_PCI"

/* mac80211_hwsim.h is not a UAPI header. These numbers are the wire ABI. */
enum {
	GET_RADIO = 6,
	CHANNELS = 9,
	RADIO_ID = 10,
	P2P = 14,
	RADIO_NAME = 17,
};

static void request(int fd, uint16_t family, uint8_t cmd)
{
	struct {
		struct nlmsghdr h;
		struct genlmsghdr g;
		struct rtattr attr;
		char name[RTA_ALIGN(sizeof(FAMILY))];
	} req = {
		.h = {
			.nlmsg_type = family, .nlmsg_seq = cmd,
			.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN),
			.nlmsg_flags = NLM_F_REQUEST,
		},
		.g = { .cmd = cmd, .version = 1 },
		.attr = { .rta_len = RTA_LENGTH(sizeof(FAMILY)),
			  .rta_type = CTRL_ATTR_FAMILY_NAME },
		.name = FAMILY,
	};

	if (family == GENL_ID_CTRL)
		req.h.nlmsg_len = sizeof(req);
	else
		req.h.nlmsg_flags |= NLM_F_DUMP;
	CHECK(send(fd, &req, req.h.nlmsg_len, 0) == req.h.nlmsg_len);
}

static unsigned int check_reply(int fd, unsigned int family, unsigned int cmd)
{
	_Alignas(struct nlmsghdr) char buf[16384];
	unsigned int seen = 0;

	for (;;) {
		struct nlmsghdr *h = (void *)buf;
		int len = recv(fd, buf, sizeof(buf), 0);

		CHECK(len > 0);
		for (; NLMSG_OK(h, len); h = NLMSG_NEXT(h, len)) {
			struct genlmsghdr *g = NLMSG_DATA(h);
			struct rtattr *a = (void *)(g + 1);
			unsigned int id = ~0U, channels = 0, version = 0, max = 0;
			char name[16] = {0}, path[100];
			int n = NLMSG_PAYLOAD(h, GENL_HDRLEN);
			int p2p = 0;

			CHECK(h->nlmsg_seq == cmd && !(h->nlmsg_flags & NLM_F_DUMP_INTR));
			if (h->nlmsg_type == NLMSG_DONE) {
				CHECK(family != GENL_ID_CTRL && seen == 3);
				return seen;
			}
			CHECK(h->nlmsg_type == family && n >= 0);
			CHECK(g->cmd == (family == GENL_ID_CTRL ? CTRL_CMD_NEWFAMILY : GET_RADIO));
			for (; RTA_OK(a, n); a = RTA_NEXT(a, n)) {
				void *data = RTA_DATA(a);
				size_t size = RTA_PAYLOAD(a);
				int type = a->rta_type;

				if (family == GENL_ID_CTRL) {
					if (type == CTRL_ATTR_FAMILY_ID && size == 2)
						id = *(uint16_t *)data;
					if (type == CTRL_ATTR_VERSION && size == 4)
						memcpy(&version, data, 4);
					if (type == CTRL_ATTR_MAXATTR && size == 4)
						memcpy(&max, data, 4);
				} else if (type == RADIO_ID && size == 4) {
					memcpy(&id, data, 4);
				} else if (type == CHANNELS && size == 4) {
					memcpy(&channels, data, 4);
				} else if (type == P2P && !size) {
					p2p = 1;
				} else if (type == RADIO_NAME && size < sizeof(name)) {
					memcpy(name, data, size);
				}
			}
			CHECK(n == 0);
			if (family == GENL_ID_CTRL) {
				CHECK(id > GENL_ID_CTRL && id <= UINT16_MAX);
				CHECK(version == 1 && max == 25);
				return id;
			}
			CHECK(id < 2 && !(seen & (1U << id)) && channels == 1 && p2p);
			CHECK(!strcmp(name, id ? "phy1" : "phy0"));
			snprintf(path, sizeof(path),
				 "/sys/class/common_qcwcn/qcwcn%u/ieee80211/%s", id, name);
			CHECK(!access(path, F_OK));
			seen |= 1U << id;
		}
		CHECK(!len);
	}
}

int main(void)
{
	struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
	unsigned int family;

	alarm(5);
	CHECK(fd >= 0 && !connect(fd, (void *)&kernel, sizeof(kernel)));
	request(fd, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
	family = check_reply(fd, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
	request(fd, family, GET_RADIO);
	check_reply(fd, family, GET_RADIO);
	close(fd);
	CHECK(!access("/sys/class/net/qcwcn0", F_OK));
	CHECK(!access("/sys/class/net/wlan0", F_OK));
	CHECK(!access("/sys/class/net/wlan1", F_OK));
	puts("C1-OK radio: CNSS_PCI v1 maxattr 25, phy0/phy1, channels=1, P2P");
	return 0;
}
