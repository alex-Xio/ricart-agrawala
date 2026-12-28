#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/wait.h>
#include <signal.h>
#include <poll.h>
#include "msg.h"
#include <stdbool.h>

#define BACKLOG 10
#define MAX_ID 4
#define NELEMS(x) (sizeof(x) / sizeof((x)[0]))

struct node_info {
    char ip[INET_ADDRSTRLEN];
    uint16_t id;
    char port[6];
};

enum state { RELEASED, WANTED, HELD };

struct node {
    int my_id;
    int *con_sock;
    int lis_sock;
    enum state state;
    int clk;
    int req_clk;
    int var;
    bool waiting_for[MAX_ID];
    bool waiting_ack[MAX_ID];
    bool deferred[MAX_ID];
    bool in_system;
    FILE *log;
};

struct node_info test_array[] = {
    {"127.0.0.1", 1, "5001"}, {"127.0.0.1", 2, "5002"}, {"127.0.0.1", 3, "5003"}};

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
int join_system(struct node *n) {
    if (n->in_system) {
        log_event(n, "can't join - already in system, id =", n->my_id);
        return -1;
    }
    int joined = 0;
    for (size_t i = 0; i < NELEMS(test_array); i++) {
        struct node_info *peer = &test_array[i];
        if (peer->id == n->my_id)
            continue;

        int fd = connect_to(peer->ip, peer->port);
        if (fd == -1)
            continue;

        struct msg join = {JOIN, n->my_id, ++n->clk, 0};
        struct msg ack;
        if (send_msg(fd, join) != 1 || recv_msg(fd, &ack) != 1 || ack.type != JOIN_ACK) {
            log_event(n, "join failed with node", peer->id);
            close(fd);
            continue;
        }

        n->clk = (n->clk > ack.clk ? n->clk : ack.clk) + 1;
        n->var = ack.var;
        n->con_sock[peer->id] = fd;
        log_event(n, "joined node", peer->id);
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
    if (fgets(line, sizeof line, stdin) == NULL) {
        return false;
    }
    if (strcmp(line, "entercs\n") == 0) {
        on_enter(n);
    }
    if (strcmp(line, "leavecs\n") == 0) {
        on_leave(n);
    }
    if (strcmp(line, "read\n") == 0) {
        on_read(n);
    }
    if (strcmp(line, "join\n") == 0) {
        join_system(n);
    }
    if (strcmp(line, "leave\n") == 0) {
        on_system_leave(n);
    }
    if (strcmp(line, "kill\n") == 0) {
        on_kill(n);
    }
    if (strcmp(line, "revive\n") == 0) {
        on_revive(n);
    }
    int value;
    if (sscanf(line, "write %d", &value) == 1) {
        on_write(n, value);
    }
    if (sscanf(line, "delay %d", &value) == 1) {
        set_delay(value);
    }
    return true;
}

struct node_info *find_config(int id) {
    for (size_t i = 0; i < NELEMS(test_array); i++) {
        if (test_array[i].id == id)
            return &test_array[i];
    }
    return NULL;
}

int setup_mesh(struct node_info *me, int *con_sock) {
    int listen_sock = listen_on(me->port);
    if (listen_sock == -1) {
        return -1;
    }

    struct msg hello = {JOIN, me->id, 0, 0};
    for (size_t i = 0; i < NELEMS(test_array); i++) {
        struct node_info *peer = &test_array[i];
        if (peer->id >= me->id)
            continue;
        int fd = connect_to(peer->ip, peer->port);
        if (fd == -1 || send_msg(fd, hello) != 1)
            return -1;
        con_sock[peer->id] = fd;
    }

    for (size_t i = 0; i < NELEMS(test_array); i++) {
        if (test_array[i].id <= me->id)
            continue;
        int fd = accept(listen_sock, NULL, NULL);
        struct msg m;
        if (fd == -1 || recv_msg(fd, &m) != 1 || m.type != JOIN || m.id <= me->id || m.id >= MAX_ID)
            return -1;
        con_sock[m.id] = fd;
    }
    return listen_sock;
}
void handle_join(struct node *n) {
    int fd = accept(n->lis_sock, NULL, NULL);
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
    int status = recv_msg(fd, &recieved);
    if (status != 1 || recieved.type != JOIN || recieved.id < 1 || recieved.id >= MAX_ID ||
        recieved.id == n->my_id || n->con_sock[recieved.id] != -1) {
        log_event(n, "connection on listening socket was rejected. lis_sock fd:", n->lis_sock);
        close(fd);
        return;
    }
    n->con_sock[recieved.id] = fd;
    n->clk = (n->clk > recieved.clk ? n->clk : recieved.clk) + 1;
    log_event(n, "node joined with id", recieved.id);
    struct msg join_ack = {JOIN_ACK, n->my_id, ++n->clk, n->var};

    log_event(n, "send JOIN_ACK to", recieved.id);
    int join_status = send_msg(n->con_sock[recieved.id], join_ack);
    if (join_status != 1) {
        perror("send JOIN_ACK");
    }
}

void run_loop(struct node *n) {
    struct pollfd fds[MAX_ID + 1] = {{.fd = STDIN_FILENO, .events = POLLIN},
                                     {n->lis_sock, POLLIN, 0}};
    int peer_id[MAX_ID + 1], cnt;
    for (int i = 1; i < MAX_ID; i++) {
        if (n->con_sock[i] != -1) {
            log_event(n, "connected to", i);
        }
    }
    while (1) {
        cnt = 2;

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
            for (int i = 2; i < cnt; i++) {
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
    bool join = argc == 3 && strcmp(argv[2], "join") == 0;
    struct node_info *me = (argc == 2 || join) ? find_config(atoi(argv[1])) : NULL;
    if (me == NULL) {
        fprintf(stderr, "usage: node <id> [join]\n");
        return 1;
    }

    int con_sock[MAX_ID];
    memset(con_sock, -1, sizeof con_sock);
    int lis_sock = listen_on(me->port);
    if (lis_sock == -1) {
        return 1;
    }

    struct node node = {
        .my_id = me->id, .con_sock = con_sock, .lis_sock = lis_sock, .var = 0, .in_system = false};

    char name[32];
    snprintf(name, sizeof name, "node%d.log", me->id);
    node.log = fopen(name, "a");
    if (node.log == NULL) {
        perror("fopen");
        return 1;
    }

    if (join && join_system(&node) == 0) {
        fprintf(stderr, "nobody to join\n");
        return 1;
    }

    run_loop(&node);
    return 0;
}
