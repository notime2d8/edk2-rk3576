pd-test: test.c ../../UsbPd.c ../../UsbPd.h Base.h
	$(CC) -std=c11 -Wall -Wextra -O2 -I. -o $@ test.c ../../UsbPd.c

clean:
	rm -f pd-test
