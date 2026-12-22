/* SPDX-License-Identifier: GPL-2.0 */
#ifndef C1_NS_TEST_H
#define C1_NS_TEST_H

#include <errno.h>
#include <stdio.h>
#include <sys/reboot.h>
#include <unistd.h>

#define MUST(e) do { if (!(e)) { \
	printf("NS-FAIL pid=%d %s:%d %s errno=%d\n", getpid(), __FILE__, __LINE__, #e, errno); \
	if (getpid() == 1) reboot(RB_POWER_OFF); \
	_exit(1); } } while (0)

void binder_test(void);

#endif
