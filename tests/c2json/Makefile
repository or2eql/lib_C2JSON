CC       = gcc
CFLAGS   = -Wall -Wextra -g -O0 -pthread
INCLUDES = -I../../c2json -I../../llist

LIB_SRCS = ../../c2json/c2json.c ../../c2json/atoms.c ../../c2json/policy.c ../../llist/llist.c

all: test-01 test-02 test-edge-cases

test-01: test-01.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^

test-02: test-02.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^

test-edge-cases: test-edge-cases.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^

run: all
	./test-01
	./test-02
	./test-edge-cases

valgrind: all
	valgrind --leak-check=full --error-exitcode=1 ./test-01
	valgrind --leak-check=full --error-exitcode=1 ./test-02
	valgrind --leak-check=full --error-exitcode=1 ./test-edge-cases

clean:
	rm -f test-01 test-02 test-edge-cases *.o

.PHONY: all run valgrind clean
