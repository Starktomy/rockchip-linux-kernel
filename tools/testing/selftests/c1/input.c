// SPDX-License-Identifier: GPL-2.0
/* Board: metadata only. All controller traffic runs inside diskless virt. */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(expr) do { \
	if (!(expr)) { \
		printf("C1-FAIL input line %d: %s errno=%d\n", __LINE__, #expr, errno); \
		exit(1); \
	} \
} while (0)

#define BIT64(n) (UINT64_C(1) << ((n) % 64))
#define SIZE_CMD _IOW('r', 1, uint32_t[2])
#define PAIRS 30

static const int keycodes[] = {
	KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_BACK, KEY_HOME, KEY_MENU,
};

static void axis(int fd, int code, int maximum)
{
	struct input_absinfo info;

	CHECK(!ioctl(fd, EVIOCGABS(code), &info));
	CHECK(!info.minimum && info.maximum == maximum &&
	      !info.fuzz && !info.flat && !info.resolution);
}

static void metadata(int fd, int n, int kb, const char *name)
{
	char actual[80];
	struct input_id id;
	uint64_t bits = 0, prop = 0;

	CHECK(ioctl(fd, EVIOCGNAME(sizeof(actual)), actual) > 0 && !strcmp(name, actual));
	CHECK(!ioctl(fd, EVIOCGID, &id));
	CHECK(id.bustype == n && id.vendor == 0x1234 + n + kb &&
	      id.product == 0x5678 + n && id.version == 1);
	CHECK(ioctl(fd, EVIOCGPROP(sizeof(prop)), &prop) > 0);
	CHECK(prop == (kb ? 0 : BIT64(INPUT_PROP_DIRECT)));
	CHECK(ioctl(fd, EVIOCGBIT(0, sizeof(bits)), &bits) > 0);
	CHECK(bits == (BIT64(EV_SYN) | BIT64(kb ? EV_KEY : EV_ABS)));
	if (kb) {
		uint64_t keys[KEY_CNT / 64] = {0}, expected[KEY_CNT / 64] = {0};

		for (int i = 0; i < 5; i++)
			expected[keycodes[i] / 64] |= BIT64(keycodes[i]);
		CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) > 0);
		CHECK(!memcmp(keys, expected, sizeof(keys)));
	} else {
		CHECK(ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(bits)), &bits) > 0);
		CHECK(bits == (BIT64(ABS_MT_SLOT) | BIT64(ABS_MT_TRACKING_ID) |
			       BIT64(ABS_MT_POSITION_X) | BIT64(ABS_MT_POSITION_Y) |
			       BIT64(ABS_MT_TOUCH_MAJOR) | BIT64(ABS_MT_WIDTH_MAJOR)));
		axis(fd, ABS_MT_SLOT, 9);
		axis(fd, ABS_MT_TRACKING_ID, 10);
		axis(fd, ABS_MT_POSITION_X, 720);
		axis(fd, ABS_MT_POSITION_Y, 1280);
		axis(fd, ABS_MT_TOUCH_MAJOR, 255);
		axis(fd, ABS_MT_WIDTH_MAJOR, 255);
	}
}

static void quiet(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };

	CHECK(!poll(&p, 1, 0));
}

static void event(int fd, int type, int code, int value)
{
	struct input_event e;

	CHECK(read(fd, &e, sizeof(e)) == sizeof(e));
	CHECK(e.type == type && e.code == code && e.value == value);
}

static void sync_end(int fd)
{
	event(fd, EV_SYN, SYN_REPORT, 0);
	quiet(fd);
}

static void down(int fd, int id, int x, int y, int size)
{
	event(fd, EV_ABS, ABS_MT_TRACKING_ID, id);
	event(fd, EV_ABS, ABS_MT_POSITION_X, x);
	event(fd, EV_ABS, ABS_MT_POSITION_Y, y);
	event(fd, EV_ABS, ABS_MT_TOUCH_MAJOR, size);
	event(fd, EV_ABS, ABS_MT_WIDTH_MAJOR, size);
}

static void exercise(int touch, int keys, int other_touch, int other_keys)
{
	uint8_t frame[81] = {2, 1, 1, 1, 25, 0x23, 1, 0x56, 4,
			     1, 10, 1, 33, 0x89, 2, 0x23, 3};
	uint8_t reply[81], zero[81] = {0};
	uint32_t size[2] = {1080, 1920};
	int ctl = open("/dev/myinput29", O_RDWR);
	int other = open("/dev/myinput", O_RDONLY);

	CHECK(ctl >= 0 && other >= 0);
	CHECK(!ioctl(ctl, SIZE_CMD, size));
	axis(touch, ABS_MT_POSITION_X, 1080);
	axis(touch, ABS_MT_POSITION_Y, 1920);
	axis(other_touch, ABS_MT_POSITION_X, 720);
	axis(other_touch, ABS_MT_POSITION_Y, 1280);
	size[0] = 65536;
	CHECK(ioctl(ctl, SIZE_CMD, size) == -1 && errno == EINVAL);
	axis(touch, ABS_MT_POSITION_X, 1080);
	CHECK(!write(ctl, frame, 80) && !read(ctl, reply, 80));
	frame[10] = 11;
	CHECK(write(ctl, frame, 81) == -1 && errno == EINVAL);
	quiet(touch);
	CHECK(read(ctl, reply, 81) == 81 && !memcmp(reply, zero, 81));
	frame[10] = 10;
	CHECK(!write(ctl, frame, 81));
	CHECK(read(ctl, reply, 81) == 81 && !memcmp(reply, frame, 81));
	CHECK(read(other, reply, 81) == 81 && !memcmp(reply, zero, 81));
	down(touch, 0, 0x123, 0x456, 25);
	event(touch, EV_ABS, ABS_MT_SLOT, 9);
	down(touch, 9, 0x289, 0x323, 33);
	sync_end(touch);
	frame[5]++;
	frame[11] = 2;
	CHECK(!write(ctl, frame, 81));
	event(touch, EV_ABS, ABS_MT_SLOT, 0);
	event(touch, EV_ABS, ABS_MT_POSITION_X, 0x124);
	event(touch, EV_ABS, ABS_MT_SLOT, 9);
	event(touch, EV_ABS, ABS_MT_TRACKING_ID, -1);
	sync_end(touch);
	for (int i = 0; i < 5; i++) {
		uint8_t key[81] = {1, i + 1, 1};

		for (int state = 1; state >= 0; state--) {
			key[2] = state;
			CHECK(!write(ctl, key, 81));
			event(keys, EV_KEY, keycodes[i], state);
			sync_end(keys);
		}
	}
	CHECK(!close(ctl));
	event(touch, EV_ABS, ABS_MT_SLOT, 0);
	event(touch, EV_ABS, ABS_MT_TRACKING_ID, -1);
	sync_end(touch);
	ctl = open("/dev/myinput29", O_RDONLY);
	CHECK(ctl >= 0 && read(ctl, reply, 81) == 81 && !memcmp(reply, zero, 81));
	quiet(other_touch);
	quiet(other_keys);
	close(ctl);
	close(other);
	puts("C1-VM input: resize, two contacts, five keys, bounds, isolation and release");
}

void test_input(int isolated)
{
	int devices[PAIRS][2] = {0};
	struct stat st;
	glob_t paths;

	CHECK(!stat("/dev/myinput", &st) && S_ISCHR(st.st_mode));
	CHECK(!glob("/sys/class/input/event*/device/name", 0, NULL, &paths));
	for (size_t i = 0; i < paths.gl_pathc; i++) {
		char name[80], label[80], path[64];
		int index, n, kb;
		FILE *fp = fopen(paths.gl_pathv[i], "r");

		CHECK(fp && fgets(name, sizeof(name), fp));
		fclose(fp);
		name[strcspn(name, "\n")] = 0;
		if (sscanf(name, "LG TouchScreen:%d", &n) == 1)
			kb = 0;
		else if (sscanf(name, "LG KeyBoard:%d", &n) == 1)
			kb = 1;
		else
			continue;
		CHECK(n >= 0 && n < PAIRS && !devices[n][kb]);
		snprintf(label, sizeof(label), "LG %s:%d", kb ? "KeyBoard" : "TouchScreen", n);
		CHECK(!strcmp(name, label));
		CHECK(sscanf(paths.gl_pathv[i], "/sys/class/input/event%d/", &index) == 1);
		snprintf(path, sizeof(path), "/dev/input/event%d", index);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

		CHECK(fd >= 0);
		metadata(fd, n, kb, name);
		devices[n][kb] = fd + 1;
	}
	globfree(&paths);
	for (int n = 0; n < PAIRS; n++)
		CHECK(devices[n][0] && devices[n][1]);
	puts("C1-OK input: 30 pairs, IDs, capabilities, 10 contacts, 720x1280, five keys");
	if (isolated)
		exercise(devices[29][0] - 1, devices[29][1] - 1,
			 devices[0][0] - 1, devices[0][1] - 1);
	for (int n = 0; n < PAIRS; n++)
		for (int kb = 0; kb < 2; kb++)
			close(devices[n][kb] - 1);
}
