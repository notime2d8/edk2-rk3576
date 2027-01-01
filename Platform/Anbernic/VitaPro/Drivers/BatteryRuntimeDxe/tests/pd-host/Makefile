# SPDX-License-Identifier: BSD-2-Clause-Patent
all: pd-test dp-test temp-test dphot-test

pd-test: test.c ../../UsbPd.c ../../UsbPd.h Base.h
	$(CC) -std=c11 -Wall -Wextra -O2 -I. -o $@ test.c ../../UsbPd.c

dp-test: test_dp.c ../../UsbPdDpSrc.c ../../UsbPdDpSrc.h Base.h
	$(CC) -std=c11 -Wall -Wextra -O2 -g -fsanitize=address,undefined -I. -o $@ test_dp.c ../../UsbPdDpSrc.c

temp-test: test_temp.c ../../ChargeTemp.h
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined -I. -o $@ test_temp.c

dphot-test: test_dphot.c ../../DpHotPlug.h Base.h
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined -I. -o $@ test_dphot.c

run: all
	./pd-test
	./dp-test
	./temp-test
	./dphot-test

clean:
	rm -f pd-test dp-test temp-test dphot-test
