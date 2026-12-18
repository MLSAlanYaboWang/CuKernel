PYTHON ?= python

.PHONY: all run test uefi test-uefi test-reload aarch64 run-aarch64 test-aarch64 test-uefi-aarch64 test-reload-aarch64 clean

all:
	$(PYTHON) build.py

run:
	$(PYTHON) build.py --run

test:
	$(PYTHON) build.py --test

uefi:
	$(PYTHON) build.py --uefi

test-ahci:
	$(PYTHON) build.py --test-ahci

test-uefi:
	$(PYTHON) build.py --test-uefi

test-reload:
	$(PYTHON) build.py --test-reload

aarch64:
	$(PYTHON) build.py --arch aarch64

run-aarch64:
	$(PYTHON) build.py --arch aarch64 --run

test-aarch64:
	$(PYTHON) build.py --arch aarch64 --test

test-uefi-aarch64:
	$(PYTHON) build.py --arch aarch64 --test-uefi-aarch64

test-reload-aarch64:
	$(PYTHON) build.py --arch aarch64 --test-reload

clean:
	$(PYTHON) build.py --clean
