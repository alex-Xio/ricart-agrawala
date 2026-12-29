#include "rest.h"
#include <string.h>
#include <unistd.h>

void handle_api(struct node *n, int api_sock) {
    int fd = accept(api_sock, NULL, NULL);
    if (fd == -1)
        return;

    char buf[1024];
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
    } else {
        status = "404 Not Found";
    }

    char body[64], resp[256];
    int body_len = snprintf(body, sizeof body, "state=%d var=%d\n", n->state, n->var);
    int resp_len = snprintf(resp, sizeof resp,
                            "HTTP/1.1 %s\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                            status, body_len, body);
    send_all(fd, resp, resp_len);
    close(fd);
}
