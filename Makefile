CC = clang
CFLAGS = -Wall -Wextra -fsanitize=address -g

all: server client node

server: server.c msg.c msg.h
	$(CC) $(CFLAGS) server.c msg.c -o server

client: client.c msg.c msg.h
	$(CC) $(CFLAGS) client.c msg.c -o client

node: node.c msg.c msg.h
	$(CC) $(CFLAGS) node.c msg.c -o node

clean:
	rm -f server client node
