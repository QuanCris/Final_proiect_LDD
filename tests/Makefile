CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra
LDLIBS  += -pthread

PROGS := func_test stress_test

.PHONY: all clean
all: $(PROGS)

func_test: func_test.c common.h
	$(CC) $(CFLAGS) -pthread -o $@ func_test.c $(LDLIBS)

stress_test: stress_test.c common.h
	$(CC) $(CFLAGS) -pthread -o $@ stress_test.c $(LDLIBS)

clean:
	rm -f $(PROGS)
