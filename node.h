#ifndef NODE_H
#define NODE_H
#include <netinet/in.h>
#include <stdio.h>
#include <stdbool.h>
#include "msg.h"

#define MAX_ID 32
#define REST_PORT_BASE 8000

struct node_info {
    char ip[INET_ADDRSTRLEN];
    uint16_t id;
    char port[6];
    char api_port[6];
    bool used;
};

enum state { RELEASED, WANTED, HELD };

struct node {
    int my_id;
    int *con_sock;
    int lis_sock;
    int api_sock;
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

void log_event(struct node *n, const char *text, int value);
void *get_in_addr(struct sockaddr *sa);
int listen_on(char *my_port);
int connect_to(char *host, char *port);
void on_enter(struct node *n);
void on_request(struct node *n, int from, int ts);
void on_reply(struct node *n, int from, int ts);
void on_leave(struct node *n);
void on_write(struct node *n, int new_var);
void on_read(struct node *n);
void on_update(struct node *n, int from, int ts, int value);
void on_ack(struct node *n, int from, int ts);
void on_system_leave(struct node *n);
int join_system(struct node *n);
void on_kill(struct node *n);
void on_revive(struct node *n);
bool handle_stdin(struct node *n);
struct node_info *find_config(int id);
int setup_mesh(struct node_info *me, int *con_sock);
void handle_join(struct node *n);
void set_recv_timeout(int fd, int seconds);

#endif /* ifndef NODE_H */
