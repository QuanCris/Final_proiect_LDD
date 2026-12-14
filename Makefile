# Makefile tong: bien dich driver va bo test, chay toan bo test
.PHONY: all driver tests test clean

all: driver tests

driver:
	$(MAKE) -C driver

tests:
	$(MAKE) -C tests

test: all
	sudo ./run_tests.sh

clean:
	$(MAKE) -C driver clean
	$(MAKE) -C tests clean
	rm -rf build
