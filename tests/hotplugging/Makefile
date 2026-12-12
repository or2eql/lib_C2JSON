CC       = gcc
CFLAGS   = -Wall -Wextra -g -O0 -pthread
INCLUDES = -I../../hotplugging -I../../state-machine -I../../c2json -I../../llist -I../../dllist
LDFLAGS  = -ldl

LIB_SRCS = ../../hotplugging/hotplug.c \
           ../../state-machine/state_machine.c \
           ../../state-machine/cllist-2.c \
           ../../c2json/c2json.c \
           ../../c2json/atoms.c ../../c2json/policy.c \
           ../../llist/llist.c \
           ../../dllist/dllist.c

all: plugin_sensor.so test_hotplug

plugin_sensor.so: plugin_sensor.c
	$(CC) $(CFLAGS) -shared -fPIC $< -o $@

test_hotplug: test_hotplug.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

run: all
	./test_hotplug

valgrind: all
	valgrind --leak-check=full --error-exitcode=1 ./test_hotplug

clean:
	rm -f test_hotplug plugin_sensor.so *.o

.PHONY: all run valgrind clean
