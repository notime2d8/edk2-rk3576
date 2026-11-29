all: pd-test dp-test

pd-test: test.c ../../UsbPd.c ../../UsbPd.h Base.h
	$(CC) -std=c11 -Wall -Wextra -O2 -I. -o $@ test.c ../../UsbPd.c

dp-test: test_dp.c ../../UsbPdDpSrc.c ../../UsbPdDpSrc.h Base.h
	$(CC) -std=c11 -Wall -Wextra -O2 -g -fsanitize=address,undefined -I. -o $@ test_dp.c ../../UsbPdDpSrc.c

clean:
	rm -f pd-test dp-test
