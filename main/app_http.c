// The network for programs (bevel.h API version 5): a web server of their own on a port, UDP sockets,
// and the board's address.
//
// A program's web server is an esp_http_server instance whose handlers do not answer by themselves:
// each request is put in a list for the program, and the server's task waits until the program has
// answered it (http_next, then http_reply) or 10 s have passed without the program taking it (503).
// The answer is copied, so the program goes on while the server sends it.
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "net.h"
#include "os.h"
#include "app_http.h"

static const char *TAG = "apphttp";

#define MAX_SERVERS 2
#define MAX_BODY (512 * 1024)
#define WAIT_MS 10000
#define MAX_UDP 8

typedef struct job {
    struct job *next;
    SemaphoreHandle_t done;
    bv_http_req_t req;
    uint8_t *body;
    // the answer
    char status[40];
    char type[96];
    char *headers;      // "Name: value\r\n"..., parsed in place
    uint8_t *out;
    int out_len;
} job_t;

typedef struct {
    void *owner;
    httpd_handle_t h;
    int port;
    SemaphoreHandle_t avail;    // counts the requests in the list
    job_t *list, *cur;          // waiting; taken by the program and not answered yet
    bool closing;
} server_t;

static server_t s_srv[MAX_SERVERS];
static struct { void *owner; int fd; } s_udp[MAX_UDP];
static SemaphoreHandle_t s_lock;

static void lock(void)
{
    if (!s_lock) {
        static StaticSemaphore_t buf;
        s_lock = xSemaphoreCreateMutexStatic(&buf);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

// ---------------------------------------------------------------- the address

int nethttp_addr(char *ip, int size, uint8_t mac[6])
{
    net_status_t st;
    net_status(&st);
    const char *a = NULL;
    esp_mac_type_t mt = ESP_MAC_WIFI_STA;
    if (st.eth_link && st.eth_ip[0]) { a = st.eth_ip; mt = ESP_MAC_ETH; }
    else if (st.state == NET_CONNECTED && st.ip[0]) a = st.ip;
    if (ip && size > 0) snprintf(ip, size, "%s", a ? a : "");
    if (mac && esp_read_mac(mac, mt) != ESP_OK) esp_read_mac(mac, ESP_MAC_BASE);
    return a ? 1 : 0;
}

// ---------------------------------------------------------------- the web server

static int method_bit(int m)
{
    switch (m) {
    case HTTP_GET: return BV_HTTP_GET;
    case HTTP_POST: return BV_HTTP_POST;
    case HTTP_DELETE: return BV_HTTP_DELETE;
    case HTTP_PUT: return BV_HTTP_PUT;
    case HTTP_PATCH: return BV_HTTP_PATCH;
    case HTTP_HEAD: return BV_HTTP_HEAD;
    case HTTP_OPTIONS: return BV_HTTP_OPTIONS;
    default: return 0;
    }
}

static uint32_t peer_ip(httpd_req_t *r)
{
    struct sockaddr_storage sa;
    socklen_t len = sizeof(sa);
    if (getpeername(httpd_req_to_sockfd(r), (struct sockaddr *)&sa, &len) != 0) return 0;
    if (sa.ss_family == AF_INET) return ((struct sockaddr_in *)&sa)->sin_addr.s_addr;
#if CONFIG_LWIP_IPV6
    if (sa.ss_family == AF_INET6) {     // an IPv4 address mapped into IPv6: the last four bytes
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&sa;
        uint32_t v; memcpy(&v, &s6->sin6_addr.s6_addr[12], 4);
        return v;
    }
#endif
    return 0;
}

static void job_free(job_t *j)
{
    if (!j) return;
    if (j->done) vSemaphoreDelete(j->done);
    free(j->body);
    free(j->headers);
    free(j->out);
    free(j);
}

static void job_answer_locked(job_t *j, const char *status)
{
    snprintf(j->status, sizeof(j->status), "%s", status);
    j->type[0] = 0;
    xSemaphoreGive(j->done);
}

static esp_err_t send_plain(httpd_req_t *r, const char *status, const char *text)
{
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_send(r, text, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handler(httpd_req_t *r)
{
    server_t *s = r->user_ctx;
    job_t *j = heap_caps_calloc(1, sizeof(job_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j) return send_plain(r, "503 Service Unavailable", "Out of memory");
    j->done = xSemaphoreCreateBinary();
    j->req.method = method_bit(r->method);
    snprintf(j->req.uri, sizeof(j->req.uri), "%s", r->uri);
    httpd_req_get_hdr_value_str(r, "Content-Type", j->req.type, sizeof(j->req.type));
    httpd_req_get_hdr_value_str(r, "Host", j->req.host, sizeof(j->req.host));
    httpd_req_get_hdr_value_str(r, "If-None-Match", j->req.if_none_match, sizeof(j->req.if_none_match));
    j->req.client_ip = peer_ip(r);
    if (r->content_len > MAX_BODY) { job_free(j); return send_plain(r, "413 Content Too Large", "Too large"); }
    if (r->content_len > 0) {
        j->body = heap_caps_malloc(r->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!j->body || !j->done) { job_free(j); return send_plain(r, "503 Service Unavailable", "Out of memory"); }
        int got = 0;
        while (got < (int)r->content_len) {
            int n = httpd_req_recv(r, (char *)j->body + got, r->content_len - got);
            if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (n <= 0) { job_free(j); return ESP_FAIL; }
            got += n;
        }
        j->body[got] = 0;
        j->req.body = j->body;
        j->req.body_len = got;
    }

    lock();
    if (s->closing) { unlock(); job_free(j); return send_plain(r, "503 Service Unavailable", "The program has ended"); }
    job_t **e = &s->list;
    while (*e) e = &(*e)->next;
    *e = j;
    unlock();
    xSemaphoreGive(s->avail);

    if (xSemaphoreTake(j->done, pdMS_TO_TICKS(WAIT_MS)) != pdTRUE) {
        lock();
        bool waiting = false;
        for (job_t **p = &s->list; *p; p = &(*p)->next)
            if (*p == j) { *p = j->next; waiting = true; break; }
        unlock();
        if (waiting) {      // the program never took it
            job_free(j);
            return send_plain(r, "503 Service Unavailable", "The program is busy");
        }
        xSemaphoreTake(j->done, portMAX_DELAY);     // taken: its answer is on the way
    }

    httpd_resp_set_status(r, j->status[0] ? j->status : "500 Internal Server Error");
    if (j->type[0]) httpd_resp_set_type(r, j->type);
    for (char *h = j->headers; h && *h;) {
        char *eol = strstr(h, "\r\n");
        char *next = eol ? eol + 2 : h + strlen(h);
        if (eol) *eol = 0;
        char *colon = strchr(h, ':');
        if (colon) {
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ') v++;
            httpd_resp_set_hdr(r, h, v);
        }
        h = next;
    }
    esp_err_t err;
    if (r->method == HTTP_HEAD) err = httpd_resp_send(r, NULL, 0);
    else err = httpd_resp_send(r, (const char *)j->out, j->out_len);
    job_free(j);
    return err;
}

static server_t *server_of(void *owner)
{
    for (int i = 0; i < MAX_SERVERS; i++) if (s_srv[i].owner == owner && s_srv[i].h) return &s_srv[i];
    return NULL;
}

int nethttp_open(void *owner, int port)
{
    if (port <= 0 || port > 65535 || port == 80 || port == 443) return -1;
    if (server_of(owner)) return -1;
    server_t *s = NULL;
    int idx = 0;
    for (int i = 0; i < MAX_SERVERS; i++) {
        if (s_srv[i].h && s_srv[i].port == port) return -1;
        if (!s_srv[i].h && !s) { s = &s_srv[i]; idx = i; }
    }
    if (!s) return -1;
    memset(s, 0, sizeof(*s));
    s->avail = xSemaphoreCreateCounting(64, 0);
    if (!s->avail) return -1;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = port;
    cfg.ctrl_port = 32769 + idx;            // the system's own server has 32768
    cfg.stack_size = 6144;
    cfg.core_id = SYS_CORE;
    cfg.task_priority = 3;
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 8;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t h = NULL;
    if (httpd_start(&h, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "no web server on port %d", port);
        vSemaphoreDelete(s->avail);
        s->avail = NULL;
        return -1;
    }
    static const int methods[] = {HTTP_GET, HTTP_POST, HTTP_DELETE, HTTP_PUT, HTTP_PATCH, HTTP_HEAD, HTTP_OPTIONS};
    for (int i = 0; i < (int)(sizeof(methods) / sizeof(methods[0])); i++) {
        httpd_uri_t u = {.uri = "/*", .method = methods[i], .handler = handler, .user_ctx = s};
        httpd_register_uri_handler(h, &u);
    }
    s->owner = owner;
    s->port = port;
    s->h = h;
    ESP_LOGI(TAG, "program web server on port %d", port);
    return 0;
}

int nethttp_next(void *owner, bv_http_req_t *req, int timeout_ms)
{
    server_t *s = server_of(owner);
    if (!s) return 0;
    lock();
    if (s->cur) { job_answer_locked(s->cur, "500 Internal Server Error"); s->cur = NULL; }   // never answered
    unlock();
    if (xSemaphoreTake(s->avail, timeout_ms > 0 ? pdMS_TO_TICKS(timeout_ms) : 0) != pdTRUE) return 0;
    lock();
    job_t *j = s->list;
    if (j) { s->list = j->next; j->next = NULL; s->cur = j; }
    unlock();
    if (!j) return 0;       // it timed out and went away
    *req = j->req;
    return 1;
}

static const char *reason(int status)
{
    switch (status) {
    case 200: return "OK"; case 201: return "Created"; case 202: return "Accepted"; case 204: return "No Content";
    case 301: return "Moved Permanently"; case 302: return "Found"; case 303: return "See Other"; case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 400: return "Bad Request"; case 401: return "Unauthorized"; case 403: return "Forbidden"; case 404: return "Not Found";
    case 405: return "Method Not Allowed"; case 409: return "Conflict"; case 413: return "Content Too Large";
    case 500: return "Internal Server Error"; case 501: return "Not Implemented"; case 503: return "Service Unavailable";
    default: return "";
    }
}

int nethttp_reply(void *owner, int status, const char *type, const char *headers, const void *body, int len)
{
    server_t *s = server_of(owner);
    if (!s) return -1;
    lock();
    job_t *j = s->cur;
    s->cur = NULL;
    unlock();
    if (!j) return -1;
    snprintf(j->status, sizeof(j->status), "%d %s", status, reason(status));
    snprintf(j->type, sizeof(j->type), "%s", type ? type : "");
    if (headers && *headers) j->headers = strdup(headers);
    if (body && len > 0) {
        j->out = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (j->out) { memcpy(j->out, body, len); j->out_len = len; }
        else snprintf(j->status, sizeof(j->status), "503 Service Unavailable");
    }
    xSemaphoreGive(j->done);
    return 0;
}

static void server_close(server_t *s)
{
    lock();
    s->closing = true;
    for (job_t *j = s->list; j; j = j->next) job_answer_locked(j, "503 Service Unavailable");
    s->list = NULL;
    if (s->cur) { job_answer_locked(s->cur, "503 Service Unavailable"); s->cur = NULL; }
    unlock();
    httpd_stop(s->h);           // its handlers have all been answered, so its task can stop
    vSemaphoreDelete(s->avail);
    memset(s, 0, sizeof(*s));
}

// ---------------------------------------------------------------- UDP

static int udp_fd(void *owner, int sock)
{
    return sock >= 0 && sock < MAX_UDP && s_udp[sock].owner == owner ? s_udp[sock].fd : -1;
}

int nethttp_udp_open(void *owner, int port, uint32_t group)
{
    lock();
    int n = -1;
    for (int i = 0; i < MAX_UDP; i++) if (!s_udp[i].owner) { n = i; break; }
    if (n < 0) { unlock(); return -1; }
    s_udp[n].owner = owner;     // reserved
    unlock();
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { s_udp[n].owner = NULL; return -1; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
        ESP_LOGW(TAG, "UDP port %d: bind failed", port);
        close(fd);
        s_udp[n].owner = NULL;
        return -1;
    }
    if (group) {
        struct ip_mreq m = {.imr_multiaddr.s_addr = group, .imr_interface.s_addr = htonl(INADDR_ANY)};
        if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) != 0) ESP_LOGW(TAG, "UDP port %d: no multicast", port);
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    s_udp[n].fd = fd;
    return n;
}

int nethttp_udp_recv(void *owner, int sock, void *buf, int size, uint32_t *ip, uint16_t *port)
{
    int fd = udp_fd(owner, sock);
    if (fd < 0 || !buf || size <= 0) return 0;
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    int n = recvfrom(fd, buf, size, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
    if (n <= 0) return 0;
    if (ip) *ip = from.sin_addr.s_addr;
    if (port) *port = ntohs(from.sin_port);
    return n;
}

int nethttp_udp_send(void *owner, int sock, uint32_t ip, uint16_t port, const void *buf, int len)
{
    int fd = udp_fd(owner, sock);
    if (fd < 0) return -1;
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip};
    return sendto(fd, buf, len, 0, (struct sockaddr *)&to, sizeof(to)) == len ? 0 : -1;
}

void nethttp_udp_close(void *owner, int sock)
{
    int fd = udp_fd(owner, sock);
    if (fd < 0) return;
    close(fd);
    s_udp[sock].owner = NULL;
    s_udp[sock].fd = 0;
}

// ---------------------------------------------------------------- a program ended

void nethttp_release_owner(void *owner)
{
    if (!owner) return;
    for (int i = 0; i < MAX_SERVERS; i++) if (s_srv[i].owner == owner && s_srv[i].h) server_close(&s_srv[i]);
    for (int i = 0; i < MAX_UDP; i++) if (s_udp[i].owner == owner) nethttp_udp_close(owner, i);
}
