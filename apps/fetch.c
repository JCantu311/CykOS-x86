/* fetch - download a URL over HTTP/1.0 and write the body to stdout or a file.
 *
 *   fetch [-i] [-o FILE] URL
 *     -i       also print the response headers
 *     -o FILE  save the body to FILE instead of printing it
 *
 * Follows up to five http:// redirects. https:// needs TLS, which CykOS does
 * not provide yet. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define MAX_BODY (1024 * 1024)
#define IO_TIMEOUT_MS 20000

typedef struct {
    char host[256];
    char port[8];
    char path[1024];
} url_t;

static int parse_url(const char* in, url_t* u) {
    const char* p = in;
    if (strncmp(p, "https://", 8) == 0) {
        fprintf(stderr, "fetch: https is not supported yet (CykOS has no TLS)\n");
        return -1;
    }
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strstr(p, "://")) {
        fprintf(stderr, "fetch: unsupported URL scheme: %s\n", in);
        return -1;
    }
    const char* host_end = p;
    while (*host_end && *host_end != '/' && *host_end != ':' && *host_end != '?') host_end++;
    size_t hl = (size_t)(host_end - p);
    if (hl == 0 || hl >= sizeof(u->host)) {
        fprintf(stderr, "fetch: invalid host in URL\n");
        return -1;
    }
    memcpy(u->host, p, hl);
    u->host[hl] = '\0';
    strcpy(u->port, "80");
    p = host_end;
    if (*p == ':') {
        p++;
        size_t n = 0;
        while (*p >= '0' && *p <= '9' && n < sizeof(u->port) - 1) u->port[n++] = *p++;
        u->port[n] = '\0';
        if (n == 0) { fprintf(stderr, "fetch: invalid port\n"); return -1; }
    }
    if (*p == '\0') strcpy(u->path, "/");
    else if (*p == '?') snprintf(u->path, sizeof(u->path), "/%s", p);
    else snprintf(u->path, sizeof(u->path), "%s", p);
    return 0;
}

static int wait_fd(int fd, short events, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    int r = poll(&pfd, 1, timeout_ms);
    if (r < 0) return -1;
    if (r == 0) { errno = ETIMEDOUT; return -1; }
    return 0;
}

static int open_connection(const url_t* u) {
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(u->host, u->port, &hints, &res);
    if (g != 0) {
        fprintf(stderr, "fetch: %s: %s\n", u->host, gai_strerror(g));
        return -1;
    }
    struct sockaddr_in* sin = (struct sockaddr_in*)res->ai_addr;
    fprintf(stderr, "Connecting to %s (%s):%s... ", u->host, inet_ntoa(sin->sin_addr), u->port);

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) { perror("socket"); freeaddrinfo(res); return -1; }
    int r = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (r < 0 && errno != EINPROGRESS) {
        fprintf(stderr, "failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (r < 0) {
        int err = 0;
        socklen_t len = sizeof(err);
        if (wait_fd(fd, POLLOUT, IO_TIMEOUT_MS) < 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
            fprintf(stderr, "failed: %s\n", strerror(err ? err : errno));
            close(fd);
            return -1;
        }
    }
    fprintf(stderr, "connected.\n");
    /* Back to blocking mode for the simple request/response exchange. */
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    return fd;
}

static int send_all(int fd, const char* buf, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, buf, len, 0);
        if (n < 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Returns the HTTP status, fills body/body_len and the Location header. */
static int http_get(const url_t* u, char** body, size_t* body_len, char* location,
                    size_t loc_size, int show_headers) {
    int fd = open_connection(u);
    if (fd < 0) return -1;

    char req[1536];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: CykOS-fetch/1.0\r\n"
                     "Accept: */*\r\nConnection: close\r\n\r\n", u->path, u->host);
    if (send_all(fd, req, (size_t)n) < 0) {
        fprintf(stderr, "fetch: send failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    size_t cap = 16384, len = 0;
    char* buf = (char*)malloc(cap + 1);
    if (!buf) { close(fd); return -1; }
    for (;;) {
        if (wait_fd(fd, POLLIN, IO_TIMEOUT_MS) < 0) {
            fprintf(stderr, "fetch: timed out waiting for data\n");
            break;
        }
        if (len == cap) {
            if (cap >= MAX_BODY) { fprintf(stderr, "fetch: response truncated at 1 MiB\n"); break; }
            char* nb = (char*)realloc(buf, cap * 2 + 1);
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        ssize_t r = recv(fd, buf + len, cap - len, 0);
        if (r < 0) { fprintf(stderr, "fetch: receive failed: %s\n", strerror(errno)); break; }
        if (r == 0) break;
        len += (size_t)r;
    }
    close(fd);
    buf[len] = '\0';

    char* hdr_end = strstr(buf, "\r\n\r\n");
    size_t hdr_len = hdr_end ? (size_t)(hdr_end - buf) + 4 : len;
    int status = 0;
    if (strncmp(buf, "HTTP/", 5) == 0) {
        const char* sp = strchr(buf, ' ');
        if (sp) status = atoi(sp + 1);
    }
    const char* eol = strstr(buf, "\r\n");
    fprintf(stderr, "Response: %.*s (%u bytes)\n", eol ? (int)(eol - buf) : 0, buf,
            (unsigned int)(len - hdr_len));

    location[0] = '\0';
    for (char* line = buf; line && line < buf + hdr_len; ) {
        char* next = strstr(line, "\r\n");
        if (strncmp(line, "Location:", 9) == 0 || strncmp(line, "location:", 9) == 0) {
            const char* v = line + 9;
            while (*v == ' ') v++;
            size_t vl = next ? (size_t)(next - v) : strlen(v);
            if (vl >= loc_size) vl = loc_size - 1;
            memcpy(location, v, vl);
            location[vl] = '\0';
        }
        line = next ? next + 2 : 0;
    }

    if (show_headers) fwrite(buf, 1, hdr_len, stdout);
    *body = buf;
    *body_len = len;
    memmove(buf, buf + hdr_len, len - hdr_len);
    *body_len = len - hdr_len;
    return status;
}

int main(int argc, char** argv) {
    const char* out_file = 0;
    const char* url_arg = 0;
    int show_headers = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out_file = argv[++i];
        else if (strcmp(argv[i], "-i") == 0) show_headers = 1;
        else url_arg = argv[i];
    }
    if (!url_arg) {
        fprintf(stderr, "Usage: fetch [-i] [-o FILE] http://host[:port]/path\n");
        return 2;
    }

    char url_buf[1280];
    snprintf(url_buf, sizeof(url_buf), "%s", url_arg);
    for (int redirects = 0; ; redirects++) {
        url_t u;
        if (parse_url(url_buf, &u) != 0) return 1;
        char* body = 0;
        size_t body_len = 0;
        char location[1024];
        int status = http_get(&u, &body, &body_len, location, sizeof(location), show_headers);
        if (status < 0) return 1;
        if (status >= 300 && status < 400 && location[0] && redirects < 5) {
            free(body);
            fprintf(stderr, "Redirected to %s\n", location);
            if (location[0] == '/') snprintf(url_buf, sizeof(url_buf), "http://%s:%s%s", u.host, u.port, location);
            else snprintf(url_buf, sizeof(url_buf), "%s", location);
            continue;
        }
        if (out_file) {
            int fd = open(out_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || write(fd, body, body_len) != (ssize_t)body_len) {
                fprintf(stderr, "fetch: cannot write %s\n", out_file);
                if (fd >= 0) close(fd);
                free(body);
                return 1;
            }
            close(fd);
            fprintf(stderr, "Saved %u bytes to %s\n", (unsigned int)body_len, out_file);
        } else {
            fwrite(body, 1, body_len, stdout);
            if (body_len && body[body_len - 1] != '\n') putchar('\n');
        }
        free(body);
        return (status >= 200 && status < 300) ? 0 : 1;
    }
}
