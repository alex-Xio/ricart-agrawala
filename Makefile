CC = clang
CFLAGS = -Wall -Wextra

all: server client

server: server.c msg.c msg.h
	$(CC) $(CFLAGS) server.c msg.c -o server

client: client.c msg.c msg.h
	$(CC) $(CFLAGS) client.c msg.c -o client

clean:
	rm -f server client
