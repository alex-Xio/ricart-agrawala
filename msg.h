#ifndef MSG_H
#define MSG_H

#include <stdint.h>
#include <stdlib.h>
#include <netinet/in.h>

enum msg_type { REQUEST, REPLY, UPDATE, ACK, JOIN, JOIN_ACK };

struct msg {
    enum msg_type type;
    int id;
    int clk;
    int var;
};
struct wire_msg {
    uint32_t type;
    uint32_t id;
    uint32_t clk;
    uint32_t var;
};

struct wire_member {
    uint32_t id;
    uint32_t port;
    char ip[INET_ADDRSTRLEN];
};

void set_delay(int d);

int send_all(int fd, void *buf, size_t len);
int send_msg(int fd, struct msg message);
int recv_all(int fd, void *buf, size_t len);
int recv_msg(int fd, struct msg *msg_out);

#endif /* ifndef MSG_H */
