// SPDX-License-Identifier: GPL-2.0
/* Print Docker device arguments for one C1 input pair on the host. */
#include <glob.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static int node_matches(const char *sys, const char *node, int index)
{
	char path[128];
	struct stat st;
	unsigned int maj, min;
	FILE *fp;
	int ret;

	snprintf(path, sizeof(path), "%s/dev", sys);
	fp = fopen(path, "r");
	if (!fp)
		return 0;
	ret = fscanf(fp, "%u:%u", &maj, &min);
	fclose(fp);
	return ret == 2 && (index < 0 || min == (unsigned int)index) && !lstat(node, &st) &&
	       S_ISCHR(st.st_mode) && major(st.st_rdev) == maj && minor(st.st_rdev) == min;
}

static int resolve(int slot)
{
	char sys[80], ctl[48], root[PATH_MAX], names[2][48], nodes[2][64] = {0};
	glob_t paths;
	int ret = 1;

	if (slot)
		snprintf(ctl, sizeof(ctl), "/dev/myinput%d", slot);
	else
		strcpy(ctl, "/dev/myinput");
	snprintf(sys, sizeof(sys), "/sys/class/myinput/%s", ctl + 5);
	if (!node_matches(sys, ctl, slot) || !realpath(sys, root))
		return 1;
	snprintf(names[0], sizeof(names[0]), "LG TouchScreen:%d\n", slot);
	snprintf(names[1], sizeof(names[1]), "LG KeyBoard:%d\n", slot);
	if (glob("/sys/class/input/event[0-9]*", 0, NULL, &paths))
		return 1;
	for (size_t i = 0; i < paths.gl_pathc; i++) {
		const char *entry = paths.gl_pathv[i];
		char actual[PATH_MAX], path[128], name[80];
		int event, type;
		FILE *fp;

		snprintf(path, sizeof(path), "%s/device/name", entry);
		fp = fopen(path, "r");
		if (!fp)
			goto out;
		if (!fgets(name, sizeof(name), fp)) {
			fclose(fp);
			goto out;
		}
		fclose(fp);
		if (!strcmp(name, names[0]))
			type = 0;
		else if (!strcmp(name, names[1]))
			type = 1;
		else
			continue;
		/* A matching name alone does not prove controller ownership. */
		if (nodes[type][0] || !realpath(entry, actual) ||
		    strncmp(actual, root, strlen(root)) || actual[strlen(root)] != '/' ||
		    sscanf(entry, "/sys/class/input/event%d", &event) != 1)
			goto out;
		snprintf(nodes[type], sizeof(nodes[type]), "/dev/input/event%d", event);
		if (!node_matches(entry, nodes[type], -1))
			goto out;
	}
	if (!nodes[0][0] || !nodes[1][0])
		goto out;
	printf("--device=%s:/dev/myinput:rw\n", ctl);
	printf("--device=%s:/dev/input/event1:rw\n", nodes[0]);
	printf("--device=%s:/dev/input/event2:rw\n", nodes[1]);
	ret = fflush(stdout) != 0;
out:
	globfree(&paths);
	return ret;
}

int main(int argc, char **argv)
{
	if (argc != 2 || !argv[1][0] || strlen(argv[1]) > 2 ||
	    strspn(argv[1], "0123456789") != strlen(argv[1]) || atoi(argv[1]) >= 30) {
		fprintf(stderr, "usage: c1-input-map SLOT (0..29)\n");
		return 2;
	}
	if (resolve(atoi(argv[1]))) {
		fprintf(stderr, "No unique matching C1 controller and evdev pair\n");
		return 1;
	}
	return 0;
}
