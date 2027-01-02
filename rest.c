#include "rest.h"
#include "node.h"
#include <string.h>
#include <unistd.h>

static int add_list(char *out, int size, int used, const char *label, const bool *set) {
    if (used < size) {
        used += snprintf(out + used, size - used, "%s:", label);
    }
    for (int i = 1; i < MAX_ID; i++) {
        if (set[i] && used < size) {
            used += snprintf(out + used, size - used, " %d", i);
        }
    }
    if (used < size)
        used += snprintf(out + used, size - used, "\n");
    return used;
}

static void format_status(struct node *n, char *out, int size) {
    const char *names[] = {"RELEASED", "WANTED", "HELD"};
    bool connected[MAX_ID] = {false};
    for (int i = 1; i < MAX_ID; i++) {
        connected[i] = n->con_sock[i] != -1;
    }

    int used = snprintf(out, size, "node=%d clk=%d state=%s var=%d in_system=%d\n", n->my_id,
                        n->clk, names[n->state], n->var, n->in_system);
    used = add_list(out, size, used, "connected", connected);
    used = add_list(out, size, used, "waiting_for", n->waiting_for);
    add_list(out, size, used, "deferred", n->deferred);
}

void handle_api(struct node *n, int api_sock) {
    int fd = accept(api_sock, NULL, NULL);
    if (fd == -1)
        return;

    char buf[1024];
    set_recv_timeout(fd, 2);
    ssize_t len = recv(fd, buf, sizeof buf - 1, 0);
    if (len <= 0) {
        close(fd);
        return;
    }
    buf[len] = '\0';

    char method[8], path[64];
    const char *status = "200 OK";
    int value;
    if (sscanf(buf, "%7s %63s", method, path) != 2 || strcmp(method, "POST") != 0)
        status = "400 Bad Request";
    else if (strcmp(path, "/entercs") == 0) {
        on_enter(n);
    } else if (strcmp(path, "/leavecs") == 0) {
        on_leave(n);
    } else if (strcmp(path, "/read") == 0) {
        on_read(n);
    } else if (strcmp(path, "/join") == 0) {
        join_system(n);
    } else if (strcmp(path, "/leave") == 0) {
        on_system_leave(n);
    } else if (strcmp(path, "/kill") == 0) {
        on_kill(n);
    } else if (strcmp(path, "/revive") == 0) {
        on_revive(n);
    } else if (sscanf(path, "/write/%d", &value) == 1) {
        on_write(n, value);
    } else if (sscanf(path, "/delay/%d", &value) == 1) {
        set_delay(value);
    } else if (strcmp(path, "/status") == 0) {
    } else {
        status = "404 Not Found";
    }

    char body[512], resp[1024];
    format_status(n, body, sizeof body);
    int resp_len = snprintf(resp, sizeof resp,
                            "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                            status, strlen(body), body);
    send_all(fd, resp, resp_len);
    close(fd);
}
