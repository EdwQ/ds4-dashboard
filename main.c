/* main.c - Standalone dashboard server for ds4-server metrics
 *
 * A simple HTTP server that serves the DS4 real-time dashboard.
 * Connects to a running ds4-server and proxies /metrics, /status, /config,
 * or runs standalone with simulated/forwarded data.
 *
 * Usage: ./ds4-dashboard [port]
 *   Default port: 9333
 *
 * The dashboard page is at http://localhost:<port>/dashboard
 */

#include "ds4_dashboard.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define DS4_WEB_DEFAULT_PORT 9333
#define MAX_CLIENTS 64
#define BUF_SIZE 65536

static volatile bool server_running = true;

/* ─── Signal handler ─── */

static void handle_signal(int sig) {
    (void)sig;
    server_running = false;
}

/* ─── Growable string buffer ─── */

typedef struct {
    char *ptr;
    size_t len;
    size_t cap;
} sbuf;

static void sbuf_init(sbuf *b) {
    b->ptr = NULL;
    b->len = 0;
    b->cap = 0;
}

static void sbuf_reserve(sbuf *b, size_t add) {
    if (b->len + add > b->cap) {
        size_t newcap = b->cap ? b->cap : 4096;
        while (newcap < b->len + add) newcap *= 2;
        char *p = realloc(b->ptr, newcap);
        if (!p) return;
        b->ptr = p;
        b->cap = newcap;
    }
}

static void sbuf_append(sbuf *b, const char *s, size_t n) {
    if (!s || n == 0) return;
    sbuf_reserve(b, n);
    if (b->ptr) {
        memcpy(b->ptr + b->len, s, n);
        b->len += n;
    }
}

static void sbuf_printf(sbuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    sbuf_reserve(b, (size_t)n);
    if (b->ptr) {
        va_start(ap, fmt);
        vsnprintf(b->ptr + b->len, (size_t)n + 1, fmt, ap);
        va_end(ap);
        b->len += (size_t)n;
    }
}

static void sbuf_free(sbuf *b) {
    free(b->ptr);
    b->ptr = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ─── HTTP client for proxying requests to ds4-server ─── */

static int http_proxy_request(const char *host, int port, const char *path,
                              sbuf *response) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    struct hostent *he = gethostbyname(host);
    if (!he) { close(sock); return -1; }
    memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        return -1;
    }

    char req[4096];
    int len = snprintf(req, sizeof(req),
        "GET %s HTTP/1.0\r\n"
        "Host: %s:%d\r\n"
        "Connection: close\r\n\r\n",
        path, host, port);

    if (write(sock, req, len) != len) { close(sock); return -1; }

    char buf[8192];
    ssize_t n;
    while ((n = read(sock, buf, sizeof(buf))) > 0) {
        sbuf_append(response, buf, (size_t)n);
    }
    close(sock);
    return 0;
}

/* Extract HTTP body after header */
static const char *http_body(const char *response, size_t len) {
    const char *p = response;
    const char *end = response + len;
    /* Find \r\n\r\n or \n\n */
    while (p < end) {
        if (*p == '\r' && p + 4 <= end && p[1] == '\n' && p[2] == '\r' && p[3] == '\n')
            return p + 4;
        if (*p == '\n' && p + 2 <= end && p[1] == '\n')
            return p + 2;
        p++;
    }
    return NULL;
}

/* ─── Main server ─── */

int main(int argc, char **argv) {
    /* Parse port */
    int port = DS4_WEB_DEFAULT_PORT;
    if (argc > 1) {
        port = atoi(argv[1]);
        if (port <= 0 || port > 65535) {
            fprintf(stderr, "Invalid port: %s\n", argv[1]);
            return 1;
        }
    }

    /* Parse optional ds4-server host:port */
    const char *ds4_host = "localhost";
    int ds4_port = 9333;
    if (argc > 2) {
        char *colon = strchr(argv[2], ':');
        if (colon) {
            *colon = '\0';
            ds4_host = argv[2];
            ds4_port = atoi(colon + 1);
        } else {
            ds4_host = argv[2];
        }
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    /* Create socket */
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(server_fd);
        return 1;
    }

    if (listen(server_fd, 10) < 0) {
        perror("listen");
        close(server_fd);
        return 1;
    }

    printf("DS4 Dashboard server listening on http://localhost:%d\n", port);
    if (ds4_host) printf("Proxying metrics from ds4-server at %s:%d\n", ds4_host, ds4_port);
    printf("Open http://localhost:%d/dashboard in your browser\n", port);
    fflush(stdout);

    /* Initialize dashboard with default config */
    ds4_dashboard_config cfg = {
        .ctx_size = 0,
        .default_tokens = 0,
        .kv_disk_dir = "",
        .kv_disk_space_mb = 0,
        .kv_cache_min_tokens = 0,
        .kv_cache_cold_max_tokens = 0,
        .kv_cache_continued_interval_tokens = 0,
        .kv_cache_boundary_trim_tokens = 0,
        .kv_cache_boundary_align_tokens = 0,
        .backend_name = "standalone",
        .mtp_enabled = false,
        .mtp_draft_tokens = 0,
        .mtp_margin = 0.0f,
    };

    void *dash = ds4_dashboard_init(&cfg);
    if (!dash) {
        fprintf(stderr, "Failed to initialize dashboard\n");
        close(server_fd);
        return 1;
    }

    /* Poll loop */
    struct pollfd pollfds[MAX_CLIENTS];
    int nfds = 1;

    while (server_running) {
        /* Wait for activity */
        pollfds[0].fd = server_fd;
        pollfds[0].events = POLLIN;
        int ret = poll(pollfds, nfds, 500);

        if (ret < 0 && errno != EINTR) break;
        if (ret == 0) continue;

        if (pollfds[0].revents & POLLIN) {
            struct sockaddr_in cli_addr;
            socklen_t cli_len = sizeof(cli_addr);
            int client_fd = accept(server_fd, (struct sockaddr *)&cli_addr, &cli_len);
            if (client_fd < 0) continue;

            /* Read request */
            char buf[BUF_SIZE];
            ssize_t n = read(client_fd, buf, sizeof(buf) - 1);
            if (n <= 0) { close(client_fd); continue; }
            buf[n] = '\0';

            /* Parse request line */
            char method[32], path[4096];
            if (sscanf(buf, "%31s %4095s", method, path) != 2) {
                close(client_fd);
                continue;
            }

            /* For /dashboard or /, serve the embedded page directly */
            if (!strcmp(path, "/dashboard") || !strcmp(path, "/")) {
                ds4_dashboard_handle_http(dash, method, path, client_fd, true);
                close(client_fd);
                continue;
            }

            /* For /metrics, /status, /config: proxy to ds4-server or return empty */
            if (!strcmp(path, "/metrics") || !strcmp(path, "/status") || !strcmp(path, "/config")) {
                sbuf resp;
                sbuf_init(&resp);

                /* Try proxying to ds4-server */
                if (http_proxy_request(ds4_host, ds4_port, path, &resp) == 0) {
                    const char *body = http_body(resp.ptr, resp.len);
                    if (body) {
                        /* Forward the response back to client */
                        /* Find status line to get content-type */
                        char *hdr_end = strstr(resp.ptr, "\r\n\r\n");
                        if (!hdr_end) hdr_end = strstr(resp.ptr, "\n\n");
                        if (hdr_end) {
                            /* Write the entire response */
                            write(client_fd, resp.ptr, resp.len);
                        } else {
                            /* Fallback */
                            ds4_dashboard_handle_http(dash, method, path, client_fd, true);
                        }
                    } else {
                        ds4_dashboard_handle_http(dash, method, path, client_fd, true);
                    }
                } else {
                    /* No connection to ds4-server - use dashboard's own data */
                    ds4_dashboard_handle_http(dash, method, path, client_fd, true);
                }

                sbuf_free(&resp);
                close(client_fd);
                continue;
            }

            /* 404 for everything else */
            const char *not_found = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            write(client_fd, not_found, strlen(not_found));
            close(client_fd);
        }
    }

    ds4_dashboard_free(dash);
    close(server_fd);
    printf("\nServer stopped.\n");
    return 0;
}
