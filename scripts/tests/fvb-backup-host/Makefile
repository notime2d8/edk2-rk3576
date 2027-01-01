# SPDX-License-Identifier: BSD-2-Clause-Patent
CFLAGS = -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
SRC = ../../../Silicon/Rockchip/Drivers/RkFvbDxe/FvbBackup.h

run: fvb-backup-host
	./fvb-backup-host

fvb-backup-host: test.c $(SRC)
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f fvb-backup-host

.PHONY: run clean
