/*
 * func_test.c - cac test case chuc nang cho sbpipe.
 *
 *   ./func_test TC05            chay mot test case
 *   ./func_test                 chay tat ca test case trong file nay
 *
 * Moi test case in "[TCxx] PASS" hoac "[TCxx] FAIL" va ma thoat la so test
 * khong dat. Truoc moi test, ca hai thiet bi duoc lam rong bang drain().
 */
#include "common.h"

#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/mman.h>

static size_t cap;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		int e_ = errno;						\
		printf("    FAIL at line %d: %s (errno=%d %s)\n    ",	\
		       __LINE__, #cond, e_, strerror(e_));		\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		return 1;						\
	}								\
} while (0)

#define NOTE(...) do { printf("    "); printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ */
/* Thao tac read()/write() chay trong mot thread rieng                 */

struct op {
	pthread_t th;
	int fd;
	int is_write;
	char *buf;
	size_t len;
	ssize_t ret;
	int err;
	pid_t tid;
	double t_start, t_done;
	atomic_int started;
	atomic_int done;
};

static void *op_main(void *arg)
{
	struct op *o = arg;

	o->tid = gettid();
	o->t_start = now_ms();
	atomic_store(&o->started, 1);
	if (o->is_write)
		o->ret = write(o->fd, o->buf, o->len);
	else
		o->ret = read(o->fd, o->buf, o->len);
	o->err = errno;
	o->t_done = now_ms();
	atomic_store(&o->done, 1);
	return NULL;
}

static void op_start(struct op *o, int fd, int is_write, char *buf, size_t len)
{
	memset(o, 0, sizeof(*o));
	o->fd = fd;
	o->is_write = is_write;
	o->buf = buf;
	o->len = len;
	pthread_create(&o->th, NULL, op_main, o);
	while (!atomic_load(&o->started))
		sleep_ms(1);
}

/* Cho thao tac ket thuc trong timeout_ms; 1 = da xong */
static int op_wait(struct op *o, int timeout_ms)
{
	double end = now_ms() + timeout_ms;

	while (!atomic_load(&o->done)) {
		if (now_ms() > end)
			return 0;
		sleep_ms(1);
	}
	pthread_join(o->th, NULL);
	return 1;
}

/* Trang thai thread trong /proc: 'S' = ngu co the ngat */
static char task_state(pid_t tid, char *wchan, size_t wlen)
{
	char path[64], line[512], *p;
	FILE *f;
	char st = '?';

	snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
	f = fopen(path, "r");
	if (f) {
		if (fgets(line, sizeof(line), f)) {
			p = strrchr(line, ')');
			if (p && p[1] == ' ')
				st = p[2];
		}
		fclose(f);
	}
	if (wchan) {
		snprintf(wchan, wlen, "?");
		snprintf(path, sizeof(path), "/proc/self/task/%d/wchan", tid);
		f = fopen(path, "r");
		if (f) {
			if (!fgets(wchan, wlen, f))
				snprintf(wchan, wlen, "?");
			fclose(f);
		}
	}
	return st;
}

/* Sau delay_ms, thao tac phai van chua tra ve va thread o trang thai S */
static int is_blocked(struct op *o, int delay_ms, char *wchan, size_t wlen)
{
	sleep_ms(delay_ms);
	return !atomic_load(&o->done) && task_state(o->tid, wchan, wlen) == 'S';
}

static void fill_pattern(char *buf, size_t len, unsigned int seed)
{
	for (size_t i = 0; i < len; i++)
		buf[i] = (char)((seed + i * 7) % 251);
}

/* Ghi khong chan cho den khi day; tra ve so byte da ghi */
static size_t fill_full(int wfd_nonblock, char c)
{
	char tmp[1024];
	size_t total = 0;
	ssize_t n;

	memset(tmp, c, sizeof(tmp));
	while ((n = write(wfd_nonblock, tmp, sizeof(tmp))) > 0)
		total += n;
	return total;
}

static atomic_int sig_hits;

static void on_sigusr1(int sig)
{
	(void)sig;
	atomic_fetch_add(&sig_hits, 1);
}

static void set_sigusr1(int restart)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigusr1;
	sa.sa_flags = restart ? SA_RESTART : 0;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, NULL);
}

/* ------------------------------------------------------------------ */

/* TC02 - S4: open() goi stream_open(), lseek()/pread()/pwrite() -> ESPIPE */
static int tc02(void)
{
	int fd = open_dev(DEV0, O_RDWR);
	char c;

	errno = 0;
	CHECK(lseek(fd, 0, SEEK_SET) == -1 && errno == ESPIPE, "lseek(SEEK_SET)");
	NOTE("lseek(fd, 0, SEEK_SET)  = -1 errno=ESPIPE");
	errno = 0;
	CHECK(lseek(fd, 5, SEEK_CUR) == -1 && errno == ESPIPE, "lseek(SEEK_CUR)");
	errno = 0;
	CHECK(lseek(fd, 0, SEEK_END) == -1 && errno == ESPIPE, "lseek(SEEK_END)");
	NOTE("lseek SEEK_CUR/SEEK_END = -1 errno=ESPIPE");
	errno = 0;
	CHECK(pwrite(fd, "x", 1, 0) == -1 && errno == ESPIPE, "pwrite");
	errno = 0;
	CHECK(pread(fd, &c, 1, 0) == -1 && errno == ESPIPE, "pread");
	NOTE("pread/pwrite            = -1 errno=ESPIPE");
	close(fd);
	return 0;
}

/* TC03 - B1: read() tra toi da so byte yeu cau, FIFO, va xoa khoi buffer */
static int tc03(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	char buf[128];
	ssize_t n;

	CHECK(write(w, "ABCDEFGHIJ", 10) == 10, "write 10");
	CHECK(write(w, "KLM", 3) == 3, "write 3");
	n = read(r, buf, 4);
	CHECK(n == 4 && !memcmp(buf, "ABCD", 4), "read(4) got %zd", n);
	NOTE("write \"ABCDEFGHIJ\",\"KLM\"; read(4)   = 4 \"ABCD\"");
	n = read(r, buf, 100);
	CHECK(n == 9 && !memcmp(buf, "EFGHIJKLM", 9), "read(100) got %zd", n);
	NOTE("read(100) = 9 \"EFGHIJKLM\" (chi tra so byte dang co)");
	errno = 0;
	n = read(r, buf, 1);
	CHECK(n == -1 && errno == EAGAIN, "data must be removed, got %zd", n);
	NOTE("read(1)   = -1 EAGAIN: byte da doc bi xoa khoi buffer");
	close(r);
	close(w);
	return 0;
}

/* TC04 - B1/B4: quay vong ring buffer, chua toi da dung capacity byte */
static int tc04(void)
{
	int w = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	size_t big = cap + 1024;
	char *src = malloc(big), *dst = malloc(big);
	size_t first = cap - 96, keep = 10, more = 200;
	ssize_t n;

	fill_pattern(src, big, 3);
	n = write(w, src, first);
	CHECK(n == (ssize_t)first, "write %zu got %zd", first, n);
	n = read(r, dst, first - keep);
	CHECK(n == (ssize_t)(first - keep) && !memcmp(dst, src, n), "read");
	/* tail dang o cap-96: 200 byte tiep theo phai quay ve dau mang */
	n = write(w, src + first, more);
	CHECK(n == (ssize_t)more, "wrap write got %zd", n);
	n = read(r, dst, big);
	CHECK(n == (ssize_t)(keep + more) &&
	      !memcmp(dst, src + first - keep, keep + more), "wrap read got %zd", n);
	NOTE("ghi %zu, doc %zu, ghi %zu qua bien mang: doc lai %zd byte dung thu tu",
	     first, first - keep, more, n);

	n = write(w, src, big);
	CHECK(n == (ssize_t)cap, "fill: expected %zu got %zd", cap, n);
	errno = 0;
	CHECK(write(w, "z", 1) == -1 && errno == EAGAIN, "full write");
	n = read(r, dst, big);
	CHECK(n == (ssize_t)cap && !memcmp(dst, src, cap), "read full got %zd", n);
	NOTE("write(%zu) = %zd (= capacity), write(1) = EAGAIN, read = %zd",
	     big, (ssize_t)cap, n);
	free(src);
	free(dst);
	close(r);
	close(w);
	return 0;
}

/* TC05 - B2: buffer rong, con writer -> read() ngu cho den khi co du lieu */
static int tc05(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY);
	char buf[32] = { 0 }, wchan[64];
	struct op o;

	op_start(&o, r, 0, buf, sizeof(buf));
	CHECK(is_blocked(&o, 300, wchan, sizeof(wchan)), "reader must sleep");
	NOTE("sau 300 ms: read() chua tra ve, thread o trang thai S, wchan=%s", wchan);
	double t0 = now_ms();
	CHECK(write(w, "wake", 4) == 4, "write");
	CHECK(op_wait(&o, 2000), "reader not woken within 2 s");
	CHECK(o.ret == 4 && !memcmp(buf, "wake", 4), "reader got %zd", o.ret);
	NOTE("write(\"wake\") -> reader thuc day sau %.2f ms, read = %zd \"wake\"",
	     o.t_done - t0, o.ret);
	close(r);
	close(w);
	return 0;
}

static void *close_main(void *arg)
{
	close((int)(intptr_t)arg);
	return NULL;
}

/* TC06 - B3: buffer rong, khong con writer -> read() tra 0 */
static int tc06(void)
{
	char buf[32];
	struct op o;
	ssize_t n;
	int r, w;
	double t0;

	r = open_dev(DEV0, O_RDONLY);
	t0 = now_ms();
	n = read(r, buf, sizeof(buf));
	CHECK(n == 0, "no writer: expected 0, got %zd", n);
	NOTE("(a) khong co writer: read() = 0 sau %.2f ms", now_ms() - t0);

	w = open_dev(DEV0, O_WRONLY);
	CHECK(write(w, "tail", 4) == 4, "write");
	close(w);
	n = read(r, buf, sizeof(buf));
	CHECK(n == 4 && !memcmp(buf, "tail", 4), "left data got %zd", n);
	n = read(r, buf, sizeof(buf));
	CHECK(n == 0, "EOF after data got %zd", n);
	NOTE("(b) writer dong khi con 4 byte: read() = 4 \"tail\", lan sau = 0");

	w = open_dev(DEV0, O_WRONLY);
	op_start(&o, r, 0, buf, sizeof(buf));
	CHECK(is_blocked(&o, 300, NULL, 0), "reader must sleep while writer open");
	t0 = now_ms();
	/* dong trong thread phu: neu driver loi, close() co the bi ket */
	pthread_t ct;
	pthread_create(&ct, NULL, close_main, (void *)(intptr_t)w);
	CHECK(op_wait(&o, 2000), "reader not woken by last close");
	pthread_join(ct, NULL);
	CHECK(o.ret == 0, "expected EOF, got %zd", o.ret);
	NOTE("(c) reader dang ngu, writer cuoi dong -> read() = 0 sau %.2f ms",
	     o.t_done - t0);
	close(r);
	return 0;
}

/* TC07 - B4: con cho trong -> luu nhieu nhat co the, tra so byte da luu */
static int tc07(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	size_t pre = cap - 96;
	char *src = malloc(cap + 600), *dst = malloc(cap + 600);
	ssize_t n;
	double t0;

	fill_pattern(src, cap + 600, 11);
	CHECK(write(w, src, pre) == (ssize_t)pre, "prefill");
	t0 = now_ms();
	n = write(w, src + pre, 500);
	CHECK(n == 96, "expected partial 96, got %zd", n);
	NOTE("con 96 byte trong: write(500) (fd chan) = %zd sau %.2f ms, khong ngu",
	     n, now_ms() - t0);
	n = read(r, dst, cap + 600);
	CHECK(n == (ssize_t)cap && !memcmp(dst, src, cap), "read back %zd", n);
	NOTE("doc lai %zd byte dung noi dung", n);
	free(src);
	free(dst);
	close(r);
	close(w);
	return 0;
}

/* TC08 - B5: buffer day -> write() ngu cho den khi reader giai phong cho */
static int tc08(void)
{
	int wn = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int wb = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	char msg[] = "0123456789", *dst = malloc(cap + 64), wchan[64];
	struct op o;
	ssize_t n;
	double t0;

	CHECK(fill_full(wn, 'F') == cap, "fill");
	op_start(&o, wb, 1, msg, 10);
	CHECK(is_blocked(&o, 300, wchan, sizeof(wchan)), "writer must sleep");
	NOTE("buffer day: write(10) chua tra ve sau 300 ms, trang thai S, wchan=%s",
	     wchan);
	t0 = now_ms();
	CHECK(read(r, dst, 100) == 100, "read 100");
	CHECK(op_wait(&o, 2000), "writer not woken");
	CHECK(o.ret == 10, "writer returned %zd", o.ret);
	NOTE("read(100) -> writer thuc day sau %.2f ms, write = %zd", o.t_done - t0,
	     o.ret);
	n = read(r, dst, cap + 64);
	CHECK(n == (ssize_t)(cap - 100 + 10) && !memcmp(dst + n - 10, msg, 10),
	      "tail check, got %zd", n);
	NOTE("du lieu sau cung trong buffer la \"0123456789\"");
	free(dst);
	close(r);
	close(wb);
	close(wn);
	return 0;
}

/* TC09 - B6: write() <= 64 byte luu nguyen khoi, khong xen ke */
#define T9_WRITERS 8
#define T9_RECORDS 3000

struct t9_writer {
	int id;
	int fd;
	int bad_ret;
};

static void t9_record(unsigned char *rec, int id, uint32_t seq, size_t len)
{
	rec[0] = (unsigned char)len;
	rec[1] = (unsigned char)id;
	memcpy(rec + 2, &seq, 4);
	for (size_t i = 6; i < len; i++)
		rec[i] = (unsigned char)(id * 37 + seq * 11 + i);
}

static void *t9_writer_main(void *arg)
{
	struct t9_writer *wr = arg;
	unsigned int rs = 1234 + wr->id;
	unsigned char rec[ATOMIC_MAX];

	for (uint32_t seq = 0; seq < T9_RECORDS; seq++) {
		size_t len = 8 + rand_r(&rs) % (ATOMIC_MAX - 8 + 1);

		if (seq % 100 == 0)
			len = ATOMIC_MAX;
		t9_record(rec, wr->id, seq, len);
		if (write(wr->fd, rec, len) != (ssize_t)len)
			wr->bad_ret++;
	}
	close(wr->fd);
	return NULL;
}

static int tc09(void)
{
	int wn = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int wb = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	char blk[ATOMIC_MAX], *dst = malloc(cap + 64);
	struct op o;
	ssize_t n;

	/* (a) con 30 byte: ghi 31..64 byte khong duoc ghi mot phan */
	memset(blk, 'Q', sizeof(blk));
	CHECK(write(wn, dst, cap - 30) == (ssize_t)(cap - 30), "prefill");
	errno = 0;
	CHECK(write(wn, blk, 64) == -1 && errno == EAGAIN, "64 into 30 free");
	errno = 0;
	CHECK(write(wn, blk, 31) == -1 && errno == EAGAIN, "31 into 30 free");
	NOTE("(a) con 30 byte: write(64), write(31) voi O_NONBLOCK = EAGAIN, khong ghi mot phan");
	op_start(&o, wb, 1, blk, 64);
	CHECK(is_blocked(&o, 300, NULL, 0), "blocking 64-byte write must sleep");
	CHECK(read(r, dst, 33) == 33, "free 63 bytes");
	CHECK(is_blocked(&o, 200, NULL, 0), "63 free: still must sleep");
	CHECK(read(r, dst, 1) == 1, "free 64 bytes");
	CHECK(op_wait(&o, 2000) && o.ret == 64, "64-byte write ret %zd", o.ret);
	n = read(r, dst, cap + 64);
	CHECK(n == (ssize_t)(cap - 30 - 34 + 64) && !memcmp(dst + n - 64, blk, 64),
	      "tail %zd", n);
	NOTE("    write(64) chan: van ngu khi con 63 byte, ghi ca khoi khi du 64 byte");
	close(wb);
	close(wn);
	close(r);

	/* (b) 8 writer ghi ban ghi 8..64 byte, mot reader phan tich luong byte */
	struct t9_writer wr[T9_WRITERS];
	pthread_t th[T9_WRITERS];
	uint32_t next[T9_WRITERS] = { 0 };
	unsigned char *stream = malloc(1 << 16);
	size_t have = 0, records = 0, bad = 0;
	unsigned int rs = 99;

	for (int i = 0; i < T9_WRITERS; i++) {
		wr[i].id = i;
		wr[i].bad_ret = 0;
		wr[i].fd = open_dev(DEV0, O_WRONLY);
	}
	r = open_dev(DEV0, O_RDONLY);
	for (int i = 0; i < T9_WRITERS; i++)
		pthread_create(&th[i], NULL, t9_writer_main, &wr[i]);
	for (;;) {
		n = read(r, stream + have, 1 + rand_r(&rs) % 300);
		if (n <= 0)
			break;
		if (bad)	/* da hong: chi doc tiep de writer khong bi ket */
			continue;
		have += n;
		size_t pos = 0;
		while (have - pos >= 1 && have - pos >= stream[pos]) {
			unsigned char *rec = stream + pos;
			size_t len = rec[0];
			uint32_t seq;
			unsigned char exp[ATOMIC_MAX];

			if (len < 8 || len > ATOMIC_MAX || rec[1] >= T9_WRITERS) {
				bad++;
				break;
			}
			memcpy(&seq, rec + 2, 4);
			t9_record(exp, rec[1], seq, len);
			if (seq != next[rec[1]] || memcmp(rec, exp, len))
				bad++;
			next[rec[1]] = seq + 1;
			records++;
			pos += len;
		}
		memmove(stream, stream + pos, have - pos);
		have -= pos;
	}
	int bad_ret = 0;

	for (int i = 0; i < T9_WRITERS; i++) {
		pthread_join(th[i], NULL);
		bad_ret += wr[i].bad_ret;
	}
	close(r);
	NOTE("(b) %d writer x %d ban ghi (8..64 byte), 1 reader: doc %zu ban ghi, "
	     "hong/xen ke=%zu, write tra thieu=%d, du=%zu byte",
	     T9_WRITERS, T9_RECORDS, records, bad, bad_ret, have);
	CHECK(bad == 0 && bad_ret == 0 && have == 0 &&
	      records == (size_t)T9_WRITERS * T9_RECORDS, "interleaving detected");
	free(stream);
	free(dst);
	return 0;
}

/* TC10 - B7: O_NONBLOCK va le ra phai ngu -> -EAGAIN */
static int tc10(void)
{
	int w = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	int rb = open_dev(DEV0, O_RDONLY);
	char buf[16];
	double t0;
	ssize_t n;

	t0 = now_ms();
	errno = 0;
	n = read(r, buf, sizeof(buf));
	CHECK(n == -1 && errno == EAGAIN, "empty read got %zd", n);
	NOTE("buffer rong, con writer: read() = -1 EAGAIN sau %.3f ms", now_ms() - t0);

	CHECK(fill_full(w, 'N') == cap, "fill");
	t0 = now_ms();
	errno = 0;
	n = write(w, "x", 1);
	CHECK(n == -1 && errno == EAGAIN, "full write got %zd", n);
	NOTE("buffer day: write() = -1 EAGAIN sau %.3f ms", now_ms() - t0);

	drain(DEV0);
	CHECK(fcntl(rb, F_SETFL, O_NONBLOCK) == 0, "fcntl");
	errno = 0;
	CHECK(read(rb, buf, 1) == -1 && errno == EAGAIN, "after F_SETFL");
	NOTE("bat O_NONBLOCK bang fcntl(F_SETFL) tren fd dang chan: read() = EAGAIN");
	close(rb);
	close(r);
	close(w);
	return 0;
}

/*
 * TC11 - B8: dang ngu thi nhan signal -> -ERESTARTSYS.
 * Khong SA_RESTART: user thay EINTR. Co SA_RESTART: kernel tu goi lai
 * read()/write(), loi goi chi ket thuc khi co du lieu/cho trong.
 * Hai hanh vi nay chi cung xay ra khi driver tra -ERESTARTSYS.
 */
static int tc11(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int wn = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r = open_dev(DEV0, O_RDONLY);
	int rn = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	char buf[32] = { 0 }, *tmp = malloc(cap + 64);
	struct op o;

	set_sigusr1(0);
	atomic_store(&sig_hits, 0);
	op_start(&o, r, 0, buf, sizeof(buf));
	CHECK(is_blocked(&o, 200, NULL, 0), "reader must sleep");
	pthread_kill(o.th, SIGUSR1);
	CHECK(op_wait(&o, 2000), "read not interrupted");
	CHECK(o.ret == -1 && o.err == EINTR && sig_hits == 1, "read ret %zd err %d",
	      o.ret, o.err);
	NOTE("read ngu + SIGUSR1 (khong SA_RESTART): read() = -1 EINTR");

	set_sigusr1(1);
	atomic_store(&sig_hits, 0);
	op_start(&o, r, 0, buf, sizeof(buf));
	CHECK(is_blocked(&o, 200, NULL, 0), "reader must sleep");
	pthread_kill(o.th, SIGUSR1);
	CHECK(is_blocked(&o, 300, NULL, 0) && sig_hits == 1,
	      "with SA_RESTART read must be restarted and sleep again");
	CHECK(write(w, "ok", 2) == 2, "write");
	CHECK(op_wait(&o, 2000) && o.ret == 2 && !memcmp(buf, "ok", 2),
	      "restarted read got %zd", o.ret);
	NOTE("read ngu + SIGUSR1 (SA_RESTART): handler chay 1 lan, read() tu goi lai,"
	     " tra 2 \"ok\" khi co du lieu");

	CHECK(fill_full(wn, 'S') == cap, "fill");
	set_sigusr1(0);
	atomic_store(&sig_hits, 0);
	op_start(&o, w, 1, "abc", 3);
	CHECK(is_blocked(&o, 200, NULL, 0), "writer must sleep");
	pthread_kill(o.th, SIGUSR1);
	CHECK(op_wait(&o, 2000), "write not interrupted");
	CHECK(o.ret == -1 && o.err == EINTR, "write ret %zd err %d", o.ret, o.err);
	NOTE("write ngu (buffer day) + SIGUSR1 (khong SA_RESTART): write() = -1 EINTR");

	set_sigusr1(1);
	atomic_store(&sig_hits, 0);
	op_start(&o, w, 1, "abc", 3);
	CHECK(is_blocked(&o, 200, NULL, 0), "writer must sleep");
	pthread_kill(o.th, SIGUSR1);
	CHECK(is_blocked(&o, 300, NULL, 0) && sig_hits == 1, "write must restart");
	CHECK(read(rn, tmp, 10) == 10, "free space");
	CHECK(op_wait(&o, 2000) && o.ret == 3, "restarted write got %zd", o.ret);
	CHECK(read(rn, tmp, cap + 64) == (ssize_t)(cap - 10 + 3), "count after");
	NOTE("write ngu + SIGUSR1 (SA_RESTART): write() tu goi lai, tra 3 khi co cho;"
	     " lan EINTR truoc do khong ghi byte nao");
	signal(SIGUSR1, SIG_DFL);
	free(tmp);
	close(rn);
	close(r);
	close(wn);
	close(w);
	return 0;
}

/*
 * Tao con tro tu mot so nguyen qua bien volatile de compiler khong biet gia
 * tri (tranh canh bao fortify cho con tro co y sai).
 */
static void *user_ptr(uintptr_t addr)
{
	void *volatile p = (void *)addr;

	return p;
}

/* TC12 - B9: con tro user khong hop le -> -EFAULT, buffer khong doi */
static int tc12(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	long pg = sysconf(_SC_PAGESIZE);
	char *map = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	char buf[64], *edge;
	char *src = malloc(cap), *dst = malloc(cap);
	size_t step;
	ssize_t n;

	CHECK(map != MAP_FAILED, "mmap");
	CHECK(mprotect(map + pg, pg, PROT_NONE) == 0, "mprotect");
	edge = map + pg - 4;	/* 4 byte hop le, phan sau thuoc trang PROT_NONE */

	CHECK(write(w, "KEEPME12", 8) == 8, "write");
	errno = 0;
	CHECK(read(r, user_ptr(1), 8) == -1 && errno == EFAULT, "read bad ptr");
	errno = 0;
	CHECK(read(r, user_ptr(0), 8) == -1 && errno == EFAULT, "read NULL");
	errno = 0;
	CHECK(read(r, edge, 8) == -1 && errno == EFAULT, "read half-valid");
	n = read(r, buf, sizeof(buf));
	CHECK(n == 8 && !memcmp(buf, "KEEPME12", 8), "data changed, got %zd", n);
	NOTE("read() vao (void*)1, NULL, vung 4 hop le + 4 PROT_NONE: deu EFAULT;"
	     " doc lai van du 8 byte \"KEEPME12\"");

	CHECK(write(w, "KEEPME12", 8) == 8, "write");
	errno = 0;
	CHECK(write(w, user_ptr(1), 8) == -1 && errno == EFAULT, "write bad ptr");
	errno = 0;
	CHECK(write(w, edge, 8) == -1 && errno == EFAULT, "write half-valid");
	errno = 0;
	CHECK(write(w, map + pg - 100, 200) == -1 && errno == EFAULT,
	      "write >64 half-valid");
	n = read(r, buf, sizeof(buf));
	CHECK(n == 8 && !memcmp(buf, "KEEPME12", 8), "buffer changed, got %zd", n);
	errno = 0;
	CHECK(read(r, buf, 1) == -1 && errno == EAGAIN, "garbage appended");
	NOTE("write() tu (void*)1, vung nua hop le (8 va 200 byte): deu EFAULT;"
	     " buffer chi con \"KEEPME12\", sau do EAGAIN");

	/*
	 * EFAULT khi du lieu vat qua cuoi mang vong. Test khong biet head dang o
	 * dau, nen lap lai voi head dich di 20 byte moi lan cho het mot vong:
	 * moi vi tri head deu duoc thu, ke ca khi 60 byte du lieu vat qua cuoi
	 * mang (head > cap - 60) va khi loi roi vao lan chep thu hai (head >
	 * cap - 30, vi user buffer chi hop le 30 byte dau).
	 */
	fill_pattern(src, cap, 5);
	memset(map, 0, pg);
	for (step = 0; step <= cap / 20; step++) {
		CHECK(write(w, src, 60) == 60, "data, step %zu", step);
		errno = 0;
		CHECK(read(r, map + pg - 30, 60) == -1 && errno == EFAULT,
		      "read with fault after 30 byte, step %zu", step);
		n = read(r, dst, cap);
		CHECK(n == 60 && !memcmp(dst, src, 60),
		      "data changed after EFAULT, step %zu, got %zd", step, n);
		/* doi head them cap - 40 byte: tong cong dich 20 byte moi vong */
		CHECK(write(w, src, cap - 40) == (ssize_t)(cap - 40), "advance");
		CHECK(read(r, dst, cap) == (ssize_t)(cap - 40), "advance");
	}
	NOTE("60 byte du lieu, head dich 20 byte x %zu lan (ca vong, gom cac vi tri"
	     " vat qua bien mang), user buffer loi sau 30 byte: deu EFAULT,"
	     " doc lai van du 60 byte", step);
	munmap(map, 2 * pg);
	free(src);
	free(dst);
	close(r);
	close(w);
	return 0;
}

/* TC13 - B10: poll() bao doc duoc khi co du lieu, ghi duoc khi con cho */
static short poll1(int fd, short ev, int timeout)
{
	struct pollfd p = { .fd = fd, .events = ev };

	if (poll(&p, 1, timeout) < 0)
		return -1;
	return p.revents;
}

struct t13 {
	int fd;
	short ev;
	short rev;
	double t;
};

static void *t13_main(void *arg)
{
	struct t13 *t = arg;
	double t0 = now_ms();

	t->rev = poll1(t->fd, t->ev, 3000);
	t->t = now_ms() - t0;
	return NULL;
}

static int tc13(void)
{
	int w = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	char *tmp = malloc(cap + 64);
	struct t13 t;
	pthread_t th;
	short rev;

	rev = poll1(r, POLLIN, 0);
	CHECK(rev == 0, "empty: POLLIN must be clear, revents=%#x", rev);
	rev = poll1(w, POLLOUT, 0);
	CHECK(rev == POLLOUT, "empty: POLLOUT expected, revents=%#x", rev);
	NOTE("rong:        POLLIN=0  POLLOUT=1");
	CHECK(write(w, "0123456789", 10) == 10, "write");
	CHECK(poll1(r, POLLIN, 0) == POLLIN, "10 bytes: POLLIN");
	CHECK(poll1(w, POLLOUT, 0) == POLLOUT, "10 bytes: POLLOUT");
	NOTE("10 byte:     POLLIN=1  POLLOUT=1");
	CHECK(fill_full(w, 'P') == cap - 10, "fill");
	CHECK(poll1(r, POLLIN, 0) == POLLIN, "full: POLLIN");
	rev = poll1(w, POLLOUT, 0);
	CHECK(rev == 0, "full: POLLOUT must be clear, revents=%#x", rev);
	NOTE("day:         POLLIN=1  POLLOUT=0");
	CHECK(read(r, tmp, 1) == 1, "read 1");
	CHECK(poll1(w, POLLOUT, 0) == POLLOUT, "cap-1: POLLOUT");
	NOTE("day - 1:     POLLIN=1  POLLOUT=1");

	/* poll() chan phai thuc day khi trang thai doi */
	CHECK(write(w, "x", 1) == 1, "refill");
	t = (struct t13){ .fd = w, .ev = POLLOUT };
	pthread_create(&th, NULL, t13_main, &t);
	sleep_ms(200);
	CHECK(read(r, tmp, 100) == 100, "read 100");
	pthread_join(th, NULL);
	CHECK(t.rev == POLLOUT && t.t < 1500, "poll POLLOUT wake: rev=%#x", t.rev);
	NOTE("poll(POLLOUT) chan khi day, reader doc 100 byte -> tra POLLOUT sau %.1f ms",
	     t.t);
	drain(DEV0);
	t = (struct t13){ .fd = r, .ev = POLLIN };
	pthread_create(&th, NULL, t13_main, &t);
	sleep_ms(200);
	CHECK(write(w, "y", 1) == 1, "write");
	pthread_join(th, NULL);
	CHECK(t.rev == POLLIN && t.t < 1500, "poll POLLIN wake: rev=%#x", t.rev);
	NOTE("poll(POLLIN) chan khi rong, writer ghi 1 byte -> tra POLLIN sau %.1f ms",
	     t.t);
	drain(DEV0);
	close(w);
	rev = poll1(r, POLLIN, 0);
	CHECK(rev & POLLHUP, "no writer: POLLHUP expected, revents=%#x", rev);
	NOTE("rong va khong con writer: revents=POLLHUP (read() se tra 0)");
	free(tmp);
	close(r);
	return 0;
}

/* TC15 - S3: hai thiet bi doc lap, dung luong = tham so capacity */
static int tc15(void)
{
	int w0 = open_dev(DEV0, O_WRONLY | O_NONBLOCK);
	int r0 = open_dev(DEV0, O_RDONLY | O_NONBLOCK);
	int w1 = open_dev(DEV1, O_WRONLY | O_NONBLOCK);
	int r1 = open_dev(DEV1, O_RDONLY | O_NONBLOCK);
	char *src = malloc(cap + 100), *dst = malloc(cap + 100);
	ssize_t n;

	memset(src, 'A', cap + 100);
	n = write(w0, src, cap + 100);
	CHECK(n == (ssize_t)cap, "sbpipe0 holds capacity, got %zd", n);
	NOTE("capacity=%zu: write(capacity+100) vao sbpipe0 = %zd", cap, n);
	errno = 0;
	CHECK(read(r1, dst, 1) == -1 && errno == EAGAIN, "sbpipe1 must be empty");
	CHECK(poll1(w1, POLLOUT, 0) == POLLOUT, "sbpipe1 must be writable");
	CHECK(write(w1, "B1", 2) == 2, "write sbpipe1");
	NOTE("sbpipe0 day nhung sbpipe1 van rong (read=EAGAIN) va ghi duoc");
	n = read(r1, dst, 100);
	CHECK(n == 2 && !memcmp(dst, "B1", 2), "sbpipe1 data %zd", n);
	n = read(r0, dst, cap + 100);
	CHECK(n == (ssize_t)cap && !memcmp(dst, src, cap), "sbpipe0 data %zd", n);
	NOTE("doc sbpipe1 = \"B1\", doc sbpipe0 = %zd byte 'A': khong lan du lieu", n);
	free(src);
	free(dst);
	close(r1);
	close(w1);
	close(r0);
	close(w0);
	return 0;
}

/*
 * TC17 - C2: khong ngu khi giu lock ma phia danh thuc can.
 * (a) reader dang ngu, write() phai hoan thanh ngay;
 * (b) ping-pong chan qua hai thiet bi, moi vong deu phai co tien trien.
 */
#define T17_ROUNDS 5000

struct t17 {
	int in, out;
	int initiator;
	atomic_long progress;
	int error;
};

static void *t17_main(void *arg)
{
	struct t17 *t = arg;
	uint32_t v, got;

	for (v = 0; v < T17_ROUNDS; v++) {
		if (t->initiator) {
			if (write(t->out, &v, 4) != 4 || read(t->in, &got, 4) != 4 ||
			    got != v) {
				t->error = 1;
				break;
			}
		} else {
			if (read(t->in, &got, 4) != 4 || got != v ||
			    write(t->out, &got, 4) != 4) {
				t->error = 1;
				break;
			}
		}
		atomic_fetch_add(&t->progress, 1);
	}
	return NULL;
}

static int tc17(void)
{
	int w = open_dev(DEV0, O_WRONLY);
	int r = open_dev(DEV0, O_RDONLY);
	char buf[8];
	struct op ro, wo;
	double worst = 0;

	for (int i = 0; i < 20; i++) {
		op_start(&ro, r, 0, buf, 1);
		CHECK(is_blocked(&ro, 50, NULL, 0), "reader must sleep");
		op_start(&wo, w, 1, "k", 1);
		CHECK(op_wait(&wo, 1000), "round %d: write blocked > 1 s while a "
		      "reader sleeps (lock held while sleeping?)", i);
		CHECK(op_wait(&ro, 1000) && ro.ret == 1, "reader round %d", i);
		if (wo.t_done - wo.t_start > worst)
			worst = wo.t_done - wo.t_start;
	}
	NOTE("(a) 20 lan: reader dang ngu, write(1) xong toi da sau %.2f ms", worst);
	close(r);
	close(w);

	struct t17 a = { 0 }, b = { 0 };
	pthread_t ta, tb;
	long last = -1;
	double stall_start = now_ms(), t0 = now_ms();

	a.out = open_dev(DEV0, O_WRONLY);
	b.in = open_dev(DEV0, O_RDONLY);
	b.out = open_dev(DEV1, O_WRONLY);
	a.in = open_dev(DEV1, O_RDONLY);
	a.initiator = 1;
	pthread_create(&ta, NULL, t17_main, &a);
	pthread_create(&tb, NULL, t17_main, &b);
	while (atomic_load(&a.progress) < T17_ROUNDS && !a.error && !b.error) {
		long p = atomic_load(&a.progress);

		if (p != last) {
			last = p;
			stall_start = now_ms();
		} else if (now_ms() - stall_start > 3000) {
			NOTE("ping-pong dung o vong %ld qua 3 s", p);
			CHECK(0, "deadlock or lost wake-up");
		}
		sleep_ms(5);
	}
	pthread_join(ta, NULL);
	pthread_join(tb, NULL);
	CHECK(!a.error && !b.error, "ping-pong data error");
	NOTE("(b) ping-pong %d vong qua sbpipe0 -> sbpipe1 bang fd chan: xong sau %.0f ms",
	     T17_ROUNDS, now_ms() - t0);
	close(a.in);
	close(a.out);
	close(b.in);
	close(b.out);
	return 0;
}

/* ------------------------------------------------------------------ */

static const struct {
	const char *id;
	const char *title;
	int (*fn)(void);
} tests[] = {
	{ "TC02", "stream_open: lseek/pread/pwrite -> ESPIPE", tc02 },
	{ "TC03", "read(): FIFO, toi da count byte, xoa byte da doc", tc03 },
	{ "TC04", "ring buffer quay vong, chua dung capacity byte", tc04 },
	{ "TC05", "read() ngu khi rong va con writer", tc05 },
	{ "TC06", "read() = 0 khi rong va khong con writer", tc06 },
	{ "TC07", "write() luu nhieu nhat co the khi con cho", tc07 },
	{ "TC08", "write() ngu khi buffer day", tc08 },
	{ "TC09", "write() <= 64 byte nguyen khoi, khong xen ke", tc09 },
	{ "TC10", "O_NONBLOCK -> EAGAIN", tc10 },
	{ "TC11", "signal khi dang ngu -> ERESTARTSYS", tc11 },
	{ "TC12", "con tro user loi -> EFAULT, buffer khong doi", tc12 },
	{ "TC13", "poll(): POLLIN/POLLOUT dung trang thai", tc13 },
	{ "TC15", "hai thiet bi doc lap, capacity theo tham so", tc15 },
	{ "TC17", "khong ngu khi giu lock phia danh thuc can", tc17 },
};

/*
 * Watchdog: test nao chay qua TEST_LIMIT giay coi nhu bi treo (deadlock hoac
 * mat wake-up). Handler chi dung write()/_exit() vi chay trong signal handler.
 */
#define TEST_LIMIT 30
static char timeout_msg[128];

static void on_alarm(int sig)
{
	(void)sig;
	if (write(STDOUT_FILENO, timeout_msg, strlen(timeout_msg)) < 0)
		_exit(3);
	_exit(1);
}

static int run_one(int i)
{
	int rc;

	printf("[%s] %s\n", tests[i].id, tests[i].title);
	fflush(stdout);
	snprintf(timeout_msg, sizeof(timeout_msg),
		 "    test bi treo qua %d s (deadlock/lost wake-up?)\n[%s] FAIL\n",
		 TEST_LIMIT, tests[i].id);
	signal(SIGALRM, on_alarm);
	alarm(TEST_LIMIT);
	if (drain(DEV0) >= DRAIN_LIMIT || drain(DEV1) >= DRAIN_LIMIT) {
		printf("    thiet bi khong rong sau khi doc %u byte: trang thai hong\n",
		       DRAIN_LIMIT);
		printf("[%s] FAIL\n", tests[i].id);
		return 1;
	}
	rc = tests[i].fn();
	alarm(0);
	printf("[%s] %s\n", tests[i].id, rc ? "FAIL" : "PASS");
	fflush(stdout);
	return rc ? 1 : 0;
}

int main(int argc, char **argv)
{
	int failed = 0, found;
	size_t ntests = sizeof(tests) / sizeof(tests[0]);

	setvbuf(stdout, NULL, _IOLBF, 0);
	cap = sbpipe_capacity();

	if (argc == 1) {
		for (size_t i = 0; i < ntests; i++)
			failed += run_one(i);
		return failed;
	}
	for (int a = 1; a < argc; a++) {
		found = 0;
		for (size_t i = 0; i < ntests; i++) {
			if (!strcmp(argv[a], tests[i].id)) {
				failed += run_one(i);
				found = 1;
			}
		}
		if (!found) {
			fprintf(stderr, "unknown test %s\n", argv[a]);
			failed++;
		}
	}
	return failed;
}
