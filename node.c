#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/wait.h>
#include <poll.h>
#include <stdbool.h>
#include "msg.h"
#include "node.h"
#include "rest.h"

#define BACKLOG 10

struct node_info node_list[MAX_ID];
int node_count = 0;

int load_config(const char *path) {
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        perror(path);
        return -1;
    }

    char line[128];
    int count = 0;
    while (fgets(line, sizeof line, f) != NULL) {
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }

        struct node_info x = {0};
        int scan = sscanf(line, "%hu %15s %5s %5s", &x.id, x.ip, x.port, x.api_port);

        if (scan != 4 || x.id < 1 || x.id >= MAX_ID || node_list[x.id].used) {
            fprintf(stderr, "bad config line: %s", line);
            fclose(f);
            return -1;
        }
        x.used = true;
        node_list[x.id] = x;
        count++;
    }
    fclose(f);
    return count;
}

void log_event(struct node *n, const char *text, int value) {
    printf("[clk %d] node %d: %s %d\n", n->clk, n->my_id, text, value);
    fprintf(n->log, "[clk %d] node %d: %s %d\n", n->clk, n->my_id, text, value);
    fflush(n->log);
}

void *get_in_addr(struct sockaddr *sa) {
    return &(((struct sockaddr_in *)sa)->sin_addr);
}

int listen_on(char *my_port) {
    int sockfd;
    struct addrinfo hints, *servinfo, *p;
    int yes = 1;
    int rv;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE; // use my IP

    if ((rv = getaddrinfo(NULL, my_port, &hints, &servinfo)) != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rv));
        return -1;
    }

    for (p = servinfo; p != NULL; p = p->ai_next) {
        if ((sockfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol)) == -1) {
            perror("server: socket");
            continue;
        }

        if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(int)) == -1) {
            perror("setsockopt");
            exit(1);
        }

        if (bind(sockfd, p->ai_addr, p->ai_addrlen) == -1) {
            close(sockfd);
            perror("server: bind");
            continue;
        }

        break;
    }

    freeaddrinfo(servinfo);

    if (p == NULL) {
        fprintf(stderr, "server: failed to bind\n");
        exit(1);
    }

    if (listen(sockfd, BACKLOG) == -1) {
        perror("listen");
        exit(1);
    }

    printf("server: waiting for connections...\n");

    return sockfd;
}
int connect_to(char *host, char *port) {
    int sockfd;
    struct addrinfo hints, *servinfo, *p;
    int rv;
    char s[INET_ADDRSTRLEN];

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if ((rv = getaddrinfo(host, port, &hints, &servinfo)) != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rv));
        return -1;
    }

    for (p = servinfo; p != NULL; p = p->ai_next) {
        if ((sockfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol)) == -1) {
            perror("client: socket");
            continue;
        }

        inet_ntop(p->ai_family, get_in_addr((struct sockaddr *)p->ai_addr), s, sizeof s);
        printf("client: attempting connection to %s:%s\n", s, port);

        if (connect(sockfd, p->ai_addr, p->ai_addrlen) == -1) {
            perror("client: connect");
            close(sockfd);
            continue;
        }

        break;
    }

    if (p == NULL) {
        fprintf(stderr, "client: failed to connect\n");
        freeaddrinfo(servinfo);
        return -1;
    }

    inet_ntop(p->ai_family, get_in_addr((struct sockaddr *)p->ai_addr), s, sizeof s);
    printf("client: connected to %s\n", s);

    freeaddrinfo(servinfo);

    return sockfd;
}

void check_enter(struct node *n) {
    if (n->state != WANTED) {
        return;
    }
    for (int i = 1; i < MAX_ID; i++) {
        if (n->waiting_for[i]) {
            return;
        }
    }
    n->state = HELD;
    log_event(n, "enter critical section, var =", n->var);
}

void on_enter(struct node *n) {
    if (n->state != RELEASED) {
        log_event(n, "enter refused - already waiting or inside critical section, var =", n->var);
        return;
    }
    if (!n->in_system) {
        log_event(n, "not entering - not in system, id =", n->my_id);
        return;
    }
    n->state = WANTED;
    n->req_clk = ++n->clk;

    struct msg req = {REQUEST, n->my_id, n->req_clk, n->var};
    for (int i = 1; i < MAX_ID; i++) {
        n->waiting_for[i] = (n->con_sock[i] != -1);
        if (n->waiting_for[i]) {
            log_event(n, "send REQUEST to", i);
            if (send_msg(n->con_sock[i], req) != 1) {
                perror("send REQUEST");
            }
        }
    }
    check_enter(n);
}

void on_request(struct node *n, int from, int ts) {
    n->clk = (n->clk > ts ? n->clk : ts) + 1;
    bool inside = n->state == HELD;
    bool my_request_wins = n->req_clk < ts || (n->req_clk == ts && n->my_id < from);
    bool defer = inside || (n->state == WANTED && my_request_wins);

    if (defer) {
        n->deferred[from] = true;
        log_event(n, "defer REQUEST from", from);
    } else {
        ++n->clk;
        struct msg rep = {REPLY, n->my_id, n->clk, n->var};
        log_event(n, "send REPLY to", from);
        if (send_msg(n->con_sock[from], rep) != 1) {
            perror("send REPLY");
        }
    }
}

void on_reply(struct node *n, int from, int ts) {
    n->clk = (n->clk > ts ? n->clk : ts) + 1;
    n->waiting_for[from] = false;
    log_event(n, "got REPLY from", from);
    check_enter(n);
}

bool write_pending(struct node *n) {
    for (int i = 0; i < MAX_ID; i++) {
        if (n->waiting_ack[i] == true) {
            return true;
        }
    }
    return false;
}

void on_leave(struct node *n) {
    if (n->state != HELD) {
        log_event(n, "not inside critical section yet, var =", n->var);
        return;
    }
    if (write_pending(n)) {
        log_event(n, "can't leave - write is pending, var =", n->var);
        return;
    }
    if (!n->in_system) {
        log_event(n, "can't leave - not in system, id =", n->my_id);
        return;
    }
    n->state = RELEASED;
    for (int i = 1; i < MAX_ID; i++) {
        if (n->deferred[i]) {
            n->deferred[i] = false;
            ++n->clk;
            log_event(n, "send REPLY to", i);
            struct msg rep = {REPLY, n->my_id, n->clk, n->var};
            if (send_msg(n->con_sock[i], rep) != 1) {
                perror("send REPLY");
            }
        }
    }
    log_event(n, "leave critical section, var =", n->var);
}

void on_write(struct node *n, int new_var) {
    if (n->state != HELD) {
        log_event(n, "can't write while not inside critical section, var =", n->var);
        return;
    }
    if (write_pending(n)) {
        log_event(n, "can't write while a write is pending, var =", n->var);
        return;
    }

    log_event(n, "write var =", new_var);
    n->var = new_var;
    ++n->clk;

    struct msg upd = {UPDATE, n->my_id, n->clk, n->var};
    for (int i = 1; i < MAX_ID; i++) {
        if (n->con_sock[i] != -1) {
            log_event(n, "send UPDATE to", i);
            n->waiting_ack[i] = true;
            if (send_msg(n->con_sock[i], upd) != 1) {
                perror("send UPDATE");
            }
        }
    }
}

void on_read(struct node *n) {
    if (n->state != HELD) {
        log_event(n, "can't read while not inside critical section, var =", n->var);
        return;
    }
    log_event(n, "read var =", n->var);
}

void on_update(struct node *n, int from, int ts, int value) {
    n->clk = (n->clk > ts ? n->clk : ts) + 1;
    ++n->clk;
    log_event(n, "update var =", value);
    n->var = value;
    struct msg ack = {ACK, n->my_id, n->clk, n->var};
    log_event(n, "send ACK to", from);
    if (send_msg(n->con_sock[from], ack) != 1) {
        perror("send ACK");
    }
}

void on_ack(struct node *n, int from, int ts) {
    n->clk = (n->clk > ts ? n->clk : ts) + 1;
    n->waiting_ack[from] = false;
    log_event(n, "got ACK from", from);
    if (!write_pending(n)) {
        log_event(n, "write complete, var =", n->var);
    }
}
void disconnect_peer(struct node *n, struct pollfd *pfd, int from) {
    log_event(n, "peer disconnected with id:", from);
    close(pfd->fd);
    pfd->fd = -1;
    n->con_sock[from] = -1;
    n->waiting_for[from] = false;
    n->waiting_ack[from] = false;
    n->deferred[from] = false;
    check_enter(n);
}

void on_system_leave(struct node *n) {
    if (!n->in_system) {
        log_event(n, "can't leave - not in system, id =", n->my_id);
        return;
    }
    if (n->state != RELEASED) {
        log_event(n, "can't leave while waiting or inside critical section, id =", n->my_id);
        return;
    }
    for (int i = 1; i < MAX_ID; i++) {
        if (n->con_sock[i] != -1) {
            close(n->con_sock[i]);
            n->con_sock[i] = -1;
        }
    }

    n->in_system = false;
    log_event(n, "left network, id =", n->my_id);
}

void handle_peer(struct node *n, struct pollfd *pfd, int from) {
    struct msg m;
    if (recv_msg(pfd->fd, &m) != 1) {
        disconnect_peer(n, pfd, from);
        return;
    }
    switch (m.type) {
    case REQUEST:
        on_request(n, from, m.clk);
        break;
    case REPLY:
        on_reply(n, from, m.clk);
        break;
    case UPDATE:
        on_update(n, from, m.clk, m.var);
        break;
    case ACK:
        on_ack(n, from, m.clk);
        break;
    default:
        log_event(n, "unexpected message from", from);
    }
}
bool in_list(int id, int newcomer) {
    return node_list[id].used && id != newcomer;
}

bool send_members(int fd, int newcomer) {
    uint32_t count = 0;
    for (int i = 1; i < MAX_ID; i++) {
        if (in_list(i, newcomer)) {
            count++;
        }
    }

    uint32_t wire_count = htonl(count);
    if (send_all(fd, &wire_count, sizeof wire_count) != 1) {
        return false;
    }

    for (int i = 1; i < MAX_ID; i++) {
        if (!in_list(i, newcomer)) {
            continue;
        }
        struct wire_member w = {0};
        w.id = htonl(node_list[i].id);
        w.port = htonl(atoi(node_list[i].port));
        snprintf(w.ip, sizeof w.ip, "%s", node_list[i].ip);
        if (send_all(fd, &w, sizeof w) != 1) {
            return false;
        }
    }
    return true;
}

bool recv_members(int fd) {
    uint32_t wire_count;
    if (recv_all(fd, &wire_count, sizeof wire_count) != 1) {
        return false;
    }

    uint32_t count = ntohl(wire_count);
    if (count >= MAX_ID) {
        return false;
    }

    for (uint32_t i = 0; i < count; i++) {
        struct wire_member w;
        if (recv_all(fd, &w, sizeof w) != 1) {
            return false;
        }

        uint32_t id = ntohl(w.id);
        uint32_t port = ntohl(w.port);
        w.ip[sizeof w.ip - 1] = '\0';
        if (id < 1 || id >= MAX_ID || port < 1 || port > 65535) {
            return false;
        }

        struct node_info *m = &node_list[id];
        m->id = id;
        snprintf(m->ip, sizeof m->ip, "%s", w.ip);
        snprintf(m->port, sizeof m->port, "%u", (unsigned)port);
        m->used = true;
    }
    return true;
}

void set_recv_timeout(int fd, int seconds) {
    struct timeval tv = {.tv_sec = seconds, .tv_usec = 0};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == -1)
        perror("setsockopt SO_RCVTIMEO");
}

bool join_one(struct node *n, char *ip, char *port) {
    int fd = connect_to(ip, port);
    if (fd == -1) {
        return false;
    }
    set_recv_timeout(fd, 10);

    struct msg join = {JOIN, n->my_id, ++n->clk, atoi(node_list[n->my_id].port)};
    struct msg ack;
    if (send_msg(fd, join) != 1 || recv_msg(fd, &ack) != 1 || ack.type != JOIN_ACK || ack.id < 1 ||
        ack.id >= MAX_ID || ack.id == n->my_id || n->con_sock[ack.id] != -1 || !recv_members(fd)) {
        log_event(n, "join failed, my id =", n->my_id);
        close(fd);
        return false;
    }
    set_recv_timeout(fd, 0);

    n->clk = (n->clk > ack.clk ? n->clk : ack.clk) + 1;
    n->var = ack.var;
    n->con_sock[ack.id] = fd;
    log_event(n, "joined node", ack.id);

    struct sockaddr_in local;
    socklen_t len = sizeof local;
    struct node_info *self = &node_list[n->my_id];
    if (getsockname(fd, (struct sockaddr *)&local, &len) == 0) {
        inet_ntop(AF_INET, &local.sin_addr, self->ip, sizeof self->ip);
    }
    return true;
}
int join_system(struct node *n) {
    if (n->in_system) {
        log_event(n, "can't join - already in system, id =", n->my_id);
        return -1;
    }
    int joined = 0;
    for (int i = 1; i < MAX_ID; i++) {
        struct node_info *peer = &node_list[i];
        if (!peer->used || i == n->my_id || n->con_sock[i] != -1)
            continue;
        if (join_one(n, peer->ip, peer->port))
            joined++;
    }
    n->in_system = true;
    return joined;
}

void on_kill(struct node *n) {
    n->in_system = false;
    n->state = RELEASED;
    for (int i = 0; i < MAX_ID; i++) {
        n->deferred[i] = false;
        n->waiting_ack[i] = false;
        n->waiting_for[i] = false;
        if (n->con_sock[i] != -1) {
            close(n->con_sock[i]);
            n->con_sock[i] = -1;
        }
    }
    log_event(n, "killed node, id = ", n->my_id);
}

void on_revive(struct node *n) {
    log_event(n, "revive node, id = ", n->my_id);
    join_system(n);
}
bool handle_stdin(struct node *n) {
    char line[64];
    int value;
    if (fgets(line, sizeof line, stdin) == NULL) {
        return false;
    } else if (strcmp(line, "entercs\n") == 0) {
        on_enter(n);
    } else if (strcmp(line, "leavecs\n") == 0) {
        on_leave(n);
    } else if (strcmp(line, "read\n") == 0) {
        on_read(n);
    } else if (strcmp(line, "join\n") == 0) {
        join_system(n);
    } else if (strcmp(line, "leave\n") == 0) {
        on_system_leave(n);
    } else if (strcmp(line, "kill\n") == 0) {
        on_kill(n);
    } else if (strcmp(line, "revive\n") == 0) {
        on_revive(n);
    } else if (sscanf(line, "write %d", &value) == 1) {
        on_write(n, value);
    } else if (sscanf(line, "delay %d", &value) == 1) {
        set_delay(value);
    }
    return true;
}

struct node_info *find_config(int id) {
    if (id >= MAX_ID || id < 1 || !node_list[id].used) {
        return NULL;
    }
    return &node_list[id];
}

void handle_join(struct node *n) {
    struct sockaddr_in addr;
    socklen_t len = sizeof addr;
    int fd = accept(n->lis_sock, (struct sockaddr *)&addr, &len);
    if (fd == -1) {
        log_event(n, "could not accept connection on listening socket:", n->lis_sock);
        return;
    }
    if (!n->in_system) {
        log_event(n, "not handling join - not in system, id =", n->my_id);
        close(fd);
        return;
    }

    struct msg recieved;
    set_recv_timeout(fd, 2);
    int status = recv_msg(fd, &recieved);
    if (status != 1 || recieved.type != JOIN || recieved.id < 1 || recieved.id >= MAX_ID ||
        recieved.id == n->my_id || n->con_sock[recieved.id] != -1 || recieved.var < 1 ||
        recieved.var > 65535) {
        log_event(n, "connection on listening socket was rejected. lis_sock fd:", n->lis_sock);
        close(fd);
        return;
    }
    set_recv_timeout(fd, 0);
    n->con_sock[recieved.id] = fd;
    n->clk = (n->clk > recieved.clk ? n->clk : recieved.clk) + 1;

    struct node_info *peer = &node_list[recieved.id];
    peer->id = recieved.id;
    inet_ntop(AF_INET, &addr.sin_addr, peer->ip, sizeof peer->ip);
    snprintf(peer->port, sizeof peer->port, "%u", (unsigned)recieved.var);
    peer->used = true;
    printf("recorded node %u at %s:%s\n", (unsigned)peer->id, peer->ip, peer->port);

    log_event(n, "node joined with id", recieved.id);
    struct msg join_ack = {JOIN_ACK, n->my_id, ++n->clk, n->var};

    log_event(n, "send JOIN_ACK to", recieved.id);
    int join_status = send_msg(n->con_sock[recieved.id], join_ack);
    if (join_status != 1) {
        perror("send JOIN_ACK");
    }

    struct node_info *self = &node_list[n->my_id];
    if (self->ip[0] == '\0') {
        struct sockaddr_in local;
        socklen_t local_len = sizeof local;
        if (getsockname(fd, (struct sockaddr *)&local, &local_len) == 0) {
            inet_ntop(AF_INET, &local.sin_addr, self->ip, sizeof self->ip);
        }
    }

    if (!send_members(fd, recieved.id)) {
        log_event(n, "could not send member list to", recieved.id);
    }
}

void run_loop(struct node *n) {
    struct pollfd fds[MAX_ID + 2] = {
        {.fd = STDIN_FILENO, .events = POLLIN}, {n->lis_sock, POLLIN, 0}, {n->api_sock, POLLIN, 0}};
    int peer_id[MAX_ID + 2], cnt;
    for (int i = 1; i < MAX_ID; i++) {
        if (n->con_sock[i] != -1) {
            log_event(n, "connected to", i);
        }
    }
    while (1) {
        cnt = 3;

        for (int i = 1; i < MAX_ID; i++) {
            if (n->con_sock[i] != -1) {
                fds[cnt] = (struct pollfd){.fd = n->con_sock[i], .events = POLLIN};
                peer_id[cnt++] = i;
            }
        }
        if (poll(fds, cnt, -1) != -1) {
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (!handle_stdin(n)) {
                    break;
                }
                continue;
            }
            if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
                handle_join(n);
            }
            if (fds[2].revents & (POLLIN | POLLHUP | POLLERR)) {
                handle_api(n, n->api_sock);
                continue;
            }
            for (int i = 3; i < cnt; i++) {
                if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                    handle_peer(n, &fds[i], peer_id[i]);
                }
            }
        } else {
            perror("failed to poll");
            break;
        }
    }
}

int main(int argc, char *argv[]) {
    bool first = argc == 4;
    bool contact = argc == 7 && strcmp(argv[4], "join") == 0;
    bool join = argc == 3 && strcmp(argv[2], "join") == 0;
    struct node_info *me = NULL;
    if (first || contact) {
        int id = atoi(argv[1]);
        if (id >= 1 && id < MAX_ID) {
            me = &node_list[id];
            me->id = id;
            snprintf(me->port, sizeof me->port, "%s", argv[2]);
            snprintf(me->api_port, sizeof me->api_port, "%s", argv[3]);
            me->used = true;
        }
    } else if (argc == 2 || join) {
        if (load_config("nodes.conf") < 1)
            return 1;
        me = find_config(atoi(argv[1]));
    }
    if (me == NULL) {
        fprintf(stderr, "usage: node <id> [join]\n"
                        "       node <id> <port> <api_port> join <ip> <port>\n"
                        "       node <id> <port> <api_port>\n");
        return 1;
    }

    int con_sock[MAX_ID];
    memset(con_sock, -1, sizeof con_sock);
    int lis_sock = listen_on(me->port);
    if (lis_sock == -1) {
        return 1;
    }

    int api_sock = listen_on(me->api_port);
    if (api_sock == -1) {
        return 1;
    }

    struct node node = {.my_id = me->id,
                        .con_sock = con_sock,
                        .lis_sock = lis_sock,
                        .api_sock = api_sock,
                        .var = 0,
                        .in_system = !join && !contact};

    char name[32];
    snprintf(name, sizeof name, "node%d.log", me->id);
    node.log = fopen(name, "a");
    if (node.log == NULL) {
        perror("fopen");
        return 1;
    }

    if (contact) {
        if (!join_one(&node, argv[5], argv[6])) {
            fprintf(stderr, "could not join the contact\n");
            return 1;
        }
        join_system(&node); /* the rest; 0 is fine */
    } else if (join && join_system(&node) < 1) {
        fprintf(stderr, "nobody to join\n");
        return 1;
    }

    run_loop(&node);
    return 0;
}
