// The network for programs: their own web server, UDP sockets, the board's address (app_http.c).
// The owner is the program (app_loader.c's app_t); everything it opened goes with nethttp_release_owner().
#pragma once
#include <stdint.h>
#include "../apps/bevel.h"

int  nethttp_addr(char *ip, int size, uint8_t mac[6]);
int  nethttp_open(void *owner, int port);
int  nethttp_next(void *owner, bv_http_req_t *req, int timeout_ms);
int  nethttp_reply(void *owner, int status, const char *type, const char *headers, const void *body, int len);
int  nethttp_udp_open(void *owner, int port, uint32_t group);
int  nethttp_udp_recv(void *owner, int sock, void *buf, int size, uint32_t *ip, uint16_t *port);
int  nethttp_udp_send(void *owner, int sock, uint32_t ip, uint16_t port, const void *buf, int len);
void nethttp_udp_close(void *owner, int sock);
void nethttp_release_owner(void *owner);
