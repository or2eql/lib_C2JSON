CC       = gcc
CFLAGS   = -Wall -Wextra -g -O0 -pthread
INCLUDES = -I../../network -I../../c2json -I../../state-machine -I../../hotplugging -I../../llist -I../../dllist
LDFLAGS  = -rdynamic -ldl -lm -lcjson -pthread

LIB_SRCS = ../../network/http_buf.c \
           ../../network/http_routes.c \
           ../../network/http_server.c \
           ../../network/http_internal.c \
           ../../network/http_client.c \
           ../../network/http_client_container.c \
           ../../hotplugging/hotplug.c \
           ../../state-machine/state_machine.c \
           ../../state-machine/cllist-2.c \
           ../../c2json/c2json.c \
           ../../c2json/atoms.c ../../c2json/policy.c \
           ../../llist/llist.c \
           ../../dllist/dllist.c

all: plugin_sensor.so test-all-cases

plugin_sensor.so: ../hotplugging/plugin_sensor.c
	$(CC) $(CFLAGS) -shared -fPIC $< -o $@

test-all-cases: test-all-cases.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

run: all
	./test-all-cases

valgrind: all
	valgrind --leak-check=full --error-exitcode=1 --trace-children=yes ./test-all-cases

clean:
	rm -f test-all-cases plugin_sensor.so *.o

.PHONY: all run valgrind clean
