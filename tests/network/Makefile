CC       = gcc
CFLAGS   = -Wall -Wextra -g -O0 -pthread
INCLUDES = -I../../network -I../../c2json -I../../state-machine -I../../hotplugging -I../../llist -I../../dllist
LDFLAGS  = -rdynamic -ldl -lm -lcjson -pthread

TARGET   = c2json_server

LIB_SRCS = ../../network/http_buf.c \
           ../../network/http_routes.c \
           ../../network/http_server.c \
           ../../network/http_internal.c \
           ../../network/http_client.c \
           ../../network/http_client_container.c \
           ../../llist/llist.c \
           ../../dllist/dllist.c \
           ../../c2json/c2json.c \
           ../../c2json/atoms.c ../../c2json/policy.c \
           ../../state-machine/state_machine.c \
           ../../state-machine/cllist-2.c \
           ../../hotplugging/hotplug.c

CLIENT   = test-client
CLIENT_SRCS = ../../network/http_buf.c \
              ../../network/http_client.c \
              ../../network/http_client_container.c \
              ../../c2json/c2json.c \
              ../../c2json/atoms.c ../../c2json/policy.c \
              ../../llist/llist.c \
              ../../dllist/dllist.c \
              ../../state-machine/state_machine.c \
              ../../state-machine/cllist-2.c \
              ../../hotplugging/hotplug.c

SHLIB    = libc2json_client.so
PLUGIN   = plugin_sensor.so
DLTEST   = test-dlclose
EXITTEST = test-exit
THRDTEST = test-threads

all: $(TARGET) $(CLIENT) $(SHLIB) $(PLUGIN) $(DLTEST) $(EXITTEST) $(THRDTEST)

$(PLUGIN): ../hotplugging/plugin_sensor.c
	$(CC) $(CFLAGS) -shared -fPIC $< -o $@

$(SHLIB): $(CLIENT_SRCS)
	$(CC) $(CFLAGS) -fPIC -shared $(INCLUDES) -o $@ $^ -ldl -lm -pthread

$(DLTEST): test-dlclose.c
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $< -ldl -pthread

$(EXITTEST): test-exit.c $(SHLIB)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test-exit.c -L. -lc2json_client -Wl,-rpath,'$$ORIGIN' -pthread

$(CLIENT): test-client.c $(CLIENT_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

$(THRDTEST): test-threads.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

test: $(TARGET) $(CLIENT) $(SHLIB) $(PLUGIN) $(DLTEST) $(EXITTEST) $(THRDTEST)
	./$(CLIENT)
	./$(DLTEST)
	./$(THRDTEST)

$(TARGET): test-final-beta-01.c $(LIB_SRCS)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

valgrind: $(TARGET) $(CLIENT) $(SHLIB) $(PLUGIN) $(DLTEST) $(EXITTEST) $(THRDTEST)
	@echo "--- valgrind: c2json_server ---"
	@valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 ./$(TARGET) & \
	SERVER_PID=$$!; \
	sleep 1; \
	curl -s http://127.0.0.1:8080/server > /dev/null; \
	curl -s http://127.0.0.1:8080/quit > /dev/null; \
	wait $$SERVER_PID
	@echo "--- valgrind: test-client (Client-API + Container) ---"
	@valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 ./$(CLIENT)
	@echo "--- valgrind: test-dlclose (dlopen/dlclose der Shared Library) ---"
	@valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 ./$(DLTEST)
	@echo "--- valgrind: test-exit (atexit-Cleanup bei gelinkter Bibliothek) ---"
	@valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 ./$(EXITTEST)
	@echo "--- valgrind: test-threads (POSIX Thread-Sicherheit & Init/Destroy) ---"
	@valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 ./$(THRDTEST)

clean:
	rm -f $(TARGET) $(CLIENT) $(SHLIB) $(PLUGIN) $(DLTEST) $(EXITTEST) $(THRDTEST) *.o

.PHONY: all test run valgrind clean
