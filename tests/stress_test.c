/*
 * stress_test.c - stress test nhieu luong cho sbpipe (TC16).
 *
 *   ./stress_test -d /dev/sbpipe0 -w 4 -r 4 -t 60 -s 48 -n TC16a
 *
 * Moi writer ghi ban ghi kich thuoc co dinh S byte (S <= 64 nen moi write()
 * la nguyen khoi). Ban ghi tu kiem chung:
 *
 *   0       4    5     6      8        16             S-4     S
 *   | magic |tag |wid  |size  |  seq   |  payload ... | fnv32 |
 *
 * payload sinh tu (wid, seq). Reader doc boi so cua S, kiem tra tung ban ghi
 * va danh dau (wid, seq) vao bitmap dung chung:
 *   - hong/tron lan : sai magic, size, tag, payload hoac checksum
 *   - doc hai lan   : bit (wid, seq) da duoc bat truoc do
 *   - mat           : sau khi ket thuc, seq < so ban ghi da ghi ma bit chua bat
 *   - sai thu tu    : trong cung mot reader, seq cua mot writer khong tang
 * Writer dong fd khi het gio, reader phai nhan EOF (read() = 0) sau khi doc het.
 */
#include "common.h"

#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>

#define MAGIC		0x53425031u	/* "SBP1" */
#define MAX_WRITERS	16
#define MAX_READERS	16
#define SEQ_BITS	27		/* toi da 2^27 ban ghi moi writer */
#define MAX_BATCH	16

static const char *dev = DEV0;
static int nwriters = 4, nreaders = 4, seconds = 60;
static size_t S = 48;
static const char *name = "STRESS";
static unsigned char tag;

static atomic_int stop_writers, stop_readers;
static atomic_ullong g_written, g_read;
static uint64_t *seen[MAX_WRITERS];

struct wstat {
	int id;
	int fd;
	pthread_t th;
	uint64_t records;
	uint64_t short_writes;
	int write_errno;
	atomic_int finished;
};

struct rstat {
	int id;
	pthread_t th;
	uint64_t records;
	uint64_t bytes;
	uint64_t corrupt, dup, order, misaligned;
	int eof;
	int read_errno;
	atomic_int finished;
};

static struct wstat ws[MAX_WRITERS];
static struct rstat rs[MAX_READERS];

static uint64_t splitmix64(uint64_t *x)
{
	uint64_t z = (*x += 0x9e3779b97f4a7c15ull);

	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
	return z ^ (z >> 31);
}

static uint32_t fnv32(const unsigned char *p, size_t n)
{
	uint32_t h = 2166136261u;

	while (n--) {
		h ^= *p++;
		h *= 16777619u;
	}
	return h;
}

static void make_record(unsigned char *r, int wid, uint64_t seq)
{
	uint32_t magic = MAGIC, sum;
	uint16_t size = (uint16_t)S;
	uint64_t x = ((uint64_t)wid << 48) ^ seq ^ ((uint64_t)tag << 56);

	memcpy(r, &magic, 4);
	r[4] = tag;
	r[5] = (unsigned char)wid;
	memcpy(r + 6, &size, 2);
	memcpy(r + 8, &seq, 8);
	for (size_t i = 16; i < S - 4; i += 8) {
		uint64_t v = splitmix64(&x);
		size_t k = S - 4 - i < 8 ? S - 4 - i : 8;

		memcpy(r + i, &v, k);
	}
	sum = fnv32(r, S - 4);
	memcpy(r + S - 4, &sum, 4);
}

/* 0 = hop le; dien wid/seq */
static int check_record(const unsigned char *r, int *wid, uint64_t *seq)
{
	unsigned char exp[ATOMIC_MAX];
	uint32_t magic;
	uint16_t size;

	memcpy(&magic, r, 4);
	memcpy(&size, r + 6, 2);
	if (magic != MAGIC || size != S || r[4] != tag || r[5] >= nwriters)
		return -1;
	*wid = r[5];
	memcpy(seq, r + 8, 8);
	if (*seq >= (1ull << SEQ_BITS))
		return -1;
	make_record(exp, *wid, *seq);
	return memcmp(exp, r, S) ? -1 : 0;
}

static void on_signal(int sig)
{
	(void)sig;
}

static void *writer_main(void *arg)
{
	struct wstat *w = arg;
	unsigned char rec[ATOMIC_MAX];
	uint64_t seq = 0;
	ssize_t n;

	while (!atomic_load_explicit(&stop_writers, memory_order_relaxed) &&
	       seq < (1ull << SEQ_BITS)) {
		make_record(rec, w->id, seq);
		n = write(w->fd, rec, S);
		if (n == (ssize_t)S) {
			seq++;
			atomic_fetch_add_explicit(&g_written, 1, memory_order_relaxed);
			continue;
		}
		if (n < 0 && errno == EINTR)
			break;
		if (n < 0) {
			w->write_errno = errno;
			break;
		}
		w->short_writes++;	/* tra thieu: vi pham ghi nguyen khoi */
	}
	w->records = seq;
	close(w->fd);			/* writer cuoi cung dong -> reader thay EOF */
	atomic_store(&w->finished, 1);
	return NULL;
}

static void *reader_main(void *arg)
{
	struct rstat *r = arg;
	unsigned char *buf = malloc(MAX_BATCH * S);
	int64_t last[MAX_WRITERS];
	unsigned int seed = 777 + r->id;
	int fd = open_dev(dev, O_RDONLY);
	ssize_t n;

	for (int i = 0; i < MAX_WRITERS; i++)
		last[i] = -1;

	while (!atomic_load_explicit(&stop_readers, memory_order_relaxed)) {
		size_t want = (1 + rand_r(&seed) % MAX_BATCH) * S;

		n = read(fd, buf, want);
		if (n == 0) {
			r->eof = 1;
			break;
		}
		if (n < 0) {
			if (errno != EINTR)
				r->read_errno = errno;
			break;
		}
		r->bytes += n;
		if (n % S)
			r->misaligned++;
		for (size_t off = 0; off + S <= (size_t)n; off += S) {
			int wid;
			uint64_t seq, bit;

			if (check_record(buf + off, &wid, &seq)) {
				r->corrupt++;
				continue;
			}
			bit = 1ull << (seq & 63);
			if (__atomic_fetch_or(&seen[wid][seq >> 6], bit,
					      __ATOMIC_RELAXED) & bit)
				r->dup++;
			if ((int64_t)seq <= last[wid])
				r->order++;
			last[wid] = seq;
			r->records++;
			atomic_fetch_add_explicit(&g_read, 1, memory_order_relaxed);
		}
	}
	close(fd);
	free(buf);
	atomic_store(&r->finished, 1);
	return NULL;
}

/* Cho tat ca thread trong mang ket thuc; qua han thi gui SIGUSR1 de ngat */
static int wait_all(atomic_int *flags[], pthread_t *th, int n, int timeout_ms)
{
	double end = now_ms() + timeout_ms;
	int done, kicked = 0;

	for (;;) {
		done = 0;
		for (int i = 0; i < n; i++)
			done += atomic_load(flags[i]);
		if (done == n)
			return 1;
		if (now_ms() > end) {
			if (kicked)
				return 0;
			for (int i = 0; i < n; i++)
				if (!atomic_load(flags[i]))
					pthread_kill(th[i], SIGUSR1);
			kicked = 1;
			end = now_ms() + 3000;
		}
		sleep_ms(10);
	}
}

static void usage(const char *p)
{
	fprintf(stderr, "usage: %s [-d dev] [-w writers] [-r readers] [-t sec] "
		"[-s recsize 24..64] [-n name]\n", p);
	exit(2);
}

int main(int argc, char **argv)
{
	atomic_int *wflags[MAX_WRITERS], *rflags[MAX_READERS];
	pthread_t wth[MAX_WRITERS], rth[MAX_READERS];
	struct sigaction sa;
	int opt, ok, writers_done, readers_done;
	uint64_t tot_w = 0, tot_r = 0, missing = 0, corrupt = 0, dup = 0;
	uint64_t order = 0, shortw = 0, misaligned = 0, bytes_r = 0;
	int no_eof = 0, errs = 0;
	double t0;

	while ((opt = getopt(argc, argv, "d:w:r:t:s:n:")) != -1) {
		switch (opt) {
		case 'd': dev = optarg; break;
		case 'w': nwriters = atoi(optarg); break;
		case 'r': nreaders = atoi(optarg); break;
		case 't': seconds = atoi(optarg); break;
		case 's': S = strtoul(optarg, NULL, 0); break;
		case 'n': name = optarg; break;
		default: usage(argv[0]);
		}
	}
	if (nwriters < 1 || nwriters > MAX_WRITERS || nreaders < 1 ||
	    nreaders > MAX_READERS || S < 24 || S > ATOMIC_MAX || seconds < 1)
		usage(argv[0]);
	tag = (unsigned char)dev[strlen(dev) - 1];

	setvbuf(stdout, NULL, _IOLBF, 0);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;	/* khong SA_RESTART: dung de go thread bi ket */
	sigaction(SIGUSR1, &sa, NULL);

	for (int i = 0; i < nwriters; i++) {
		seen[i] = calloc((1ull << SEQ_BITS) / 64, sizeof(uint64_t));
		if (!seen[i]) {
			perror("calloc");
			return 2;
		}
	}

	printf("[%s] stress %s: %d writer, %d reader, %d s, record %zu byte\n",
	       name, dev, nwriters, nreaders, seconds, S);

	/* mo fd ghi truoc de reader khong gap EOF ngay tu dau */
	for (int i = 0; i < nwriters; i++) {
		ws[i].id = i;
		ws[i].fd = open_dev(dev, O_WRONLY);
	}
	for (int i = 0; i < nreaders; i++) {
		rs[i].id = i;
		pthread_create(&rth[i], NULL, reader_main, &rs[i]);
		rflags[i] = &rs[i].finished;
	}
	t0 = now_ms();
	for (int i = 0; i < nwriters; i++) {
		pthread_create(&wth[i], NULL, writer_main, &ws[i]);
		ws[i].th = wth[i];
		wflags[i] = &ws[i].finished;
	}

	for (int s = 1; s <= seconds; s++) {
		while (now_ms() - t0 < s * 1000.0)
			sleep_ms(20);
		if (s % 10 == 0 || s == seconds)
			printf("    t=%3ds  written=%10llu  read=%10llu records\n", s,
			       (unsigned long long)atomic_load(&g_written),
			       (unsigned long long)atomic_load(&g_read));
	}
	atomic_store(&stop_writers, 1);
	writers_done = wait_all(wflags, wth, nwriters, 10000);
	readers_done = wait_all(rflags, rth, nreaders, 20000);
	if (!readers_done) {
		atomic_store(&stop_readers, 1);
		readers_done = wait_all(rflags, rth, nreaders, 3000);
	}
	if (!writers_done || !readers_done) {
		printf("    thread bi ket: writers_done=%d readers_done=%d\n",
		       writers_done, readers_done);
		printf("[%s] FAIL\n", name);
		_exit(1);
	}
	for (int i = 0; i < nwriters; i++)
		pthread_join(wth[i], NULL);
	for (int i = 0; i < nreaders; i++)
		pthread_join(rth[i], NULL);

	for (int i = 0; i < nwriters; i++) {
		uint64_t got = 0;

		for (uint64_t k = 0; k < (ws[i].records + 63) / 64; k++) {
			uint64_t word = seen[i][k];

			if (k == ws[i].records / 64)
				word &= (1ull << (ws[i].records % 64)) - 1;
			got += __builtin_popcountll(word);
		}
		missing += ws[i].records - got;
		tot_w += ws[i].records;
		shortw += ws[i].short_writes;
		if (ws[i].write_errno)
			errs++;
		printf("    writer %d: %10llu records, short=%llu%s%s\n", i,
		       (unsigned long long)ws[i].records,
		       (unsigned long long)ws[i].short_writes,
		       ws[i].write_errno ? ", error " : "",
		       ws[i].write_errno ? strerror(ws[i].write_errno) : "");
	}
	for (int i = 0; i < nreaders; i++) {
		tot_r += rs[i].records;
		bytes_r += rs[i].bytes;
		corrupt += rs[i].corrupt;
		dup += rs[i].dup;
		order += rs[i].order;
		misaligned += rs[i].misaligned;
		no_eof += !rs[i].eof;
		if (rs[i].read_errno)
			errs++;
		printf("    reader %d: %10llu records, %12llu bytes, eof=%d\n", i,
		       (unsigned long long)rs[i].records,
		       (unsigned long long)rs[i].bytes, rs[i].eof);
	}
	printf("    total written=%llu records (%llu bytes), total read=%llu records"
	       " (%llu bytes)\n", (unsigned long long)tot_w,
	       (unsigned long long)(tot_w * S), (unsigned long long)tot_r,
	       (unsigned long long)bytes_r);
	printf("    lost=%llu duplicated=%llu corrupt/mixed=%llu out_of_order=%llu"
	       " misaligned_reads=%llu short_writes=%llu no_eof=%d errors=%d\n",
	       (unsigned long long)missing, (unsigned long long)dup,
	       (unsigned long long)corrupt, (unsigned long long)order,
	       (unsigned long long)misaligned, (unsigned long long)shortw,
	       no_eof, errs);

	ok = missing == 0 && dup == 0 && corrupt == 0 && order == 0 &&
	     misaligned == 0 && shortw == 0 && no_eof == 0 && errs == 0 &&
	     tot_w == tot_r && bytes_r == tot_w * S && tot_w > 0;
	printf("[%s] %s\n", name, ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
