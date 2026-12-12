CC       = gcc
CFLAGS   = -Wall -Wextra -g -O0 -pthread
INCLUDES = -I../../state-machine -I../../c2json -I../../llist -I../../dllist -I../../hotplugging
LDFLAGS  = -ldl

LIB_SRCS = ../../state-machine/state_machine.c \
           ../../state-machine/cllist-2.c \
           ../../hotplugging/hotplug.c \
           ../../c2json/c2json.c \
           ../../c2json/atoms.c ../../c2json/policy.c \
           ../../llist/llist.c \
           ../../dllist/dllist.c

all: test-01 test-02 test-edge-cases

test-01: test-01.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

test-02: test-02.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

test-edge-cases: test-edge-cases.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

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
