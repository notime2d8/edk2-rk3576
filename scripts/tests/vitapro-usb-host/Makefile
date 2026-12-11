# Host simulation of the Vita Pro firmware USB-C power policy. Run with make run.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=c11 -Wall -Wextra -Werror
BOARD = ../../../Platform/Anbernic/VitaPro
SOURCE = $(BOARD)/Drivers/BatteryRuntimeDxe/BatteryRuntimeDxe.c

.PHONY: run
run:
	@set -eu; \
	  work=$$(mktemp -d); \
	  trap 'rm -rf "$$work"' EXIT; \
	  python3 extract-policy.py "$(SOURCE)" "$$work/policy.inc"; \
	  $(CC) $(CFLAGS) -I "$(BOARD)/Include" -I ../../../Silicon/Rockchip/Include \
	    -I "$$work" test.c -o "$$work/test"; \
	  "$$work/test"
