CC = clang
CFLAGS = -Wall -Wextra -fsanitize=address -g

all: node

node: node.c msg.c msg.h
	$(CC) $(CFLAGS) node.c msg.c -o node

clean:
	rm -f node
