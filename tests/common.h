/* Ham dung chung cho func_test.c va stress_test.c */
#ifndef SBPIPE_TEST_COMMON_H
#define SBPIPE_TEST_COMMON_H

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"
#define ATOMIC_MAX 64

static inline double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static inline void sleep_ms(int ms)
{
	struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };

	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

static inline int open_dev(const char *path, int flags)
{
	int fd = open(path, flags);

	if (fd < 0) {
		fprintf(stderr, "open(%s): %s\n", path, strerror(errno));
		exit(2);
	}
	return fd;
}

/* Dung luong hien tai, doc tu tham so module */
static inline size_t sbpipe_capacity(void)
{
	FILE *f = fopen("/sys/module/sbpipe/parameters/capacity", "r");
	unsigned long cap = 0;

	if (!f || fscanf(f, "%lu", &cap) != 1) {
		fprintf(stderr, "cannot read sbpipe capacity (module loaded?)\n");
		exit(2);
	}
	fclose(f);
	return cap;
}

/*
 * Lay het du lieu con lai trong thiet bi, tra ve so byte da bo. Driver dung
 * khong bao gio giu qua capacity byte; doc toi DRAIN_LIMIT ma chua rong tuc
 * la trang thai ben trong da hong (vd. count bi tran).
 */
#define DRAIN_LIMIT (16u << 20)

static inline size_t drain(const char *path)
{
	char tmp[4096];
	size_t total = 0;
	ssize_t n;
	int fd = open_dev(path, O_RDONLY | O_NONBLOCK);

	while (total < DRAIN_LIMIT && (n = read(fd, tmp, sizeof(tmp))) > 0)
		total += n;
	close(fd);
	return total;
}

#endif
