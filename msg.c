#include "msg.h"
#include <sys/socket.h>
#include <errno.h>
#include <arpa/inet.h>
#include <unistd.h>

static int delay = 0;

void set_delay(int d) {
    if (d < 0) {
        return;
    }
    delay = d;
}

int send_all(int fd, void *buf, size_t len) {
    char *p = buf;
    size_t count = 0;

    while (count < len) {
        ssize_t n = send(fd, p + count, len - count, MSG_NOSIGNAL);
        if (n == -1) {
            if (errno == EINTR) // signal
                continue;
            return -1;
        }
        count += n;
    }
    return 1;
}

int send_msg(int fd, struct msg message) {
    struct wire_msg wire_message = {htonl(message.type), htonl(message.id), htonl(message.clk),
                                    htonl(message.var)};
    usleep(1000 * delay);
    return send_all(fd, &wire_message, sizeof(struct wire_msg));
}

int recv_all(int fd, void *buf, size_t len) {
    char *p = buf;
    size_t count = 0;

    while (count < len) {
        ssize_t n = recv(fd, p + count, len - count, 0);
        if (n == 0)
            return 0;
        if (n == -1) {
            if (errno == EINTR) // signal
                continue;
            return -1;
        }
        count += n;
    }
    return 1;
}
int recv_msg(int fd, struct msg *msg_out) {
    struct wire_msg wire_message;
    int n;
    n = recv_all(fd, &wire_message, sizeof(struct wire_msg));
    if (n != 1)
        return n;
    msg_out->type = ntohl(wire_message.type);
    msg_out->id = ntohl(wire_message.id);
    msg_out->clk = ntohl(wire_message.clk);
    msg_out->var = ntohl(wire_message.var);
    return n;
}
