CC = gcc
CFLAGS = -g -Wall -Wextra -pthread
TARGETS = server client

.PHONY: all vuln clean
.DEFAULT_GOAL := all

all: $(TARGETS)

server: server.c common.h
	$(CC) $(CFLAGS) server.c -o server

client: client.c common.h
	$(CC) $(CFLAGS) client.c -o client

# Intentionally vulnerable version (no filter, root allowed): only for relationship testing
vuln: server.c common.h
	$(CC) $(CFLAGS) -DVULNERABLE server.c -o server_vuln

clean:
	rm -f $(TARGETS) server_vuln *.o
