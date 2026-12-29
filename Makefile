CC = clang
CFLAGS = -Wall -Wextra -fsanitize=address -g

all: node

node: node.c node.h msg.c msg.h rest.c rest.h
	$(CC) $(CFLAGS) node.c msg.c rest.c -o node

clean:
	rm -f node
