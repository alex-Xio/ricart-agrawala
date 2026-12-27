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
    enum state state;
    int clk;
    int req_clk;
    bool waiting_for[MAX_ID];
    bool deferred[MAX_ID];
};

struct node_info test_array[] = {
    {"127.0.0.1", 1, "5001"}, {"127.0.0.1", 2, "5002"}, {"127.0.0.1", 3, "5003"}};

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
        printf("client: attempting connection to %s\n", s);

        if (connect(sockfd, p->ai_addr, p->ai_addrlen) == -1) {
            perror("client: connect");
            close(sockfd);
            continue;
        }

        break;
    }

    if (p == NULL) {
        fprintf(stderr, "client: failed to connect\n");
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
    printf("[clk %d] node %d: enter critical section\n", n->clk, n->my_id);
}

void on_enter(struct node *n) {
    if (n->state != RELEASED) {
        printf("[clk %d] already waiting or inside\n", n->clk);
        return;
    }
    n->state = WANTED;
    n->req_clk = ++n->clk;

    struct msg req = {REQUEST, n->my_id, n->req_clk, 0};
    for (int i = 1; i < MAX_ID; i++) {
        n->waiting_for[i] = (n->con_sock[i] != -1);
        if (n->waiting_for[i]) {
            printf("[clk %d] send REQUEST to %d\n", n->clk, i);
            if (send_msg(n->con_sock[i], req) != 1) {
                perror("send REQUEST");
            }
        }
    }
    check_enter(n);
}

void on_request(struct node *n, int from, int ts) {
    if (n->clk > ts) {
        n->clk += 1;
    } else {
        n->clk = ts + 1;
    }
    bool inside = n->state == HELD;
    bool my_request_wins = n->req_clk < ts || (n->req_clk == ts && n->my_id < from);
    bool defer = inside || (n->state == WANTED && my_request_wins);

    if (defer) {
        n->deferred[from] = true;
        printf("[clk %d] defer REQUEST from %d\n", n->clk, from);
    } else {
        ++n->clk;
        struct msg resp = {REPLY, n->my_id, n->clk, 0};
        printf("[clk %d] send RESPONSE to %d\n", n->clk, from);
        if (send_msg(n->con_sock[from], resp) != 1) {
            perror("send RESPONSE");
        }
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        perror("no node id");
        exit(1);
    }
    uint16_t my_id = atoi(argv[1]);
    char my_ip[INET_ADDRSTRLEN];
    char my_port[6];
    int listen_sock;
    int con_sock[MAX_ID];
    memset(con_sock, -1, sizeof con_sock);
    struct node_info to_connect[MAX_ID];
    struct node_info *p = to_connect;
    for (size_t i = 0; i < NELEMS(test_array); i++) {
        if (test_array[i].id == my_id) {
            strcpy(my_port, test_array[i].port);
            strcpy(my_ip, test_array[i].ip);
            break;
        } else if (test_array[i].id < my_id) {
            *(p++) = test_array[i];
        }
    }
    listen_sock = listen_on(my_port);
    struct msg test_msg = {HELLO, my_id, 0, 0};
    for (struct node_info *pi = to_connect; pi < p; pi++) {
        con_sock[pi->id] = connect_to(pi->ip, pi->port);
        if (con_sock[pi->id] != -1) {
            send_msg(con_sock[pi->id], test_msg);
        }
    }
    for (size_t i = 0; i < NELEMS(test_array); i++) {
        if (test_array[i].id > my_id) {
            int fd = accept(listen_sock, NULL, NULL);
            if (fd == -1) {
                fprintf(stderr, "could not accept %d\n", test_array[i].id);
                break;
            }
            struct msg recieved;
            if (recv_msg(fd, &recieved) == 1) {
                if (recieved.type == HELLO) {
                    if (recieved.id < MAX_ID && recieved.id >= 0) {
                        con_sock[recieved.id] = fd;
                        continue;
                    }
                }
            }
            fprintf(stderr, "could not get hello from %d\n", test_array[i].id);
            break;
        }
    }
    printf("connected to ids: ");
    for (int i = 1; i < MAX_ID; i++) {
        if (con_sock[i] != -1) {
            printf("%d ", i);
        }
    }
    printf("\n");

    struct pollfd fds[MAX_ID + 1] = {
        {.fd = STDIN_FILENO, .events = POLLIN},
    };
    int peer_id[MAX_ID + 1];
    int cnt = 1;
    for (int i = 1; i < MAX_ID; i++) {
        if (con_sock[i] != -1) {
            struct pollfd fd = {con_sock[i], POLLIN, 0};
            peer_id[cnt] = i;
            fds[cnt++] = fd;
        }
    }
    struct node node = {.my_id = my_id, .con_sock = con_sock};
    while (1) {
        if (poll(fds, cnt, -1) == -1) {
            break;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            char line[64];
            if (fgets(line, sizeof line, stdin) == NULL) {
                break;
            }
            if (strcmp(line, "enter\n") == 0) {
                on_enter(&node);
            }
        }
        for (int i = 1; i < cnt; i++) {
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                struct msg new_msg;
                if (recv_msg(fds[i].fd, &new_msg) == 1) {
                    printf("got msg %d, %d, %d, %d\n", new_msg.type, new_msg.id, new_msg.clk,
                           new_msg.var);
                } else {
                    printf("peer %d disconnected\n", peer_id[i]);
                    close(fds[i].fd);
                    con_sock[peer_id[i]] = -1;
                    fds[i].fd = -1;
                    node.waiting_for[peer_id[i]] = false;
                    check_enter(&node);
                    node.deferred[peer_id[i]] = false;
                }
            }
        }
    }

    return 0;
}
