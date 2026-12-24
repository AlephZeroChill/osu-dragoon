/* Plain HTTP/1.1 client over POSIX TCP sockets for Linux (used by net_results.c and net_discord.c to talk to the
 * official lobbies' HTTP endpoints, which serve plain HTTP on their TCP port without TLS). */
#pragma once

#ifdef __linux__
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

static int net_http_connect(const char *host, int port, int timeout_ms) {
    char port_s[16];
    snprintf(port_s, sizeof port_s, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_s, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        int flags = fcntl(s, F_GETFL, 0);
        int ok = flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
        if (ok && connect(s, ai->ai_addr, ai->ai_addrlen) != 0) {
            if (errno == EINPROGRESS) {
                struct pollfd p = {s, POLLOUT, 0};
                int err = 0;
                socklen_t elen = sizeof err;
                ok = poll(&p, 1, timeout_ms) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0;
            } else {
                ok = 0;
            }
        }
        if (ok && fcntl(s, F_SETFL, flags) == 0) { fd = s; break; }
        close(s);
    }
    freeaddrinfo(res);
    return fd;
}

static int net_http_send_all(int fd, const char *data, size_t n) {
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = send(fd, data + sent, n - sent, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (w == 0) return 0;
        sent += (size_t)w;
    }
    return 1;
}

static int net_http_contains_ci(const char *hay, size_t hay_len, const char *needle) {
    size_t nlen = strlen(needle);
    if (!nlen || hay_len < nlen) return 0;
    for (size_t i = 0; i + nlen <= hay_len; i++)
        if (strncasecmp(hay + i, needle, nlen) == 0) return 1;
    return 0;
}

/* Decode Transfer-Encoding: chunked body; sets *complete=1 if the terminating 0-length chunk was seen. */
static char *net_http_decode_chunked(const char *src, size_t src_len, size_t max_body, int *complete) {
    if (complete) *complete = 0;
    char *out = malloc(max_body + 1);
    if (!out) return NULL;
    size_t o = 0, pos = 0;
    while (pos < src_len) {
        size_t line_end = pos;
        while (line_end + 1 < src_len && !(src[line_end] == '\r' && src[line_end + 1] == '\n')) line_end++;
        if (line_end + 1 >= src_len) break;
        char size_buf[32];
        size_t slen = line_end - pos;
        if (slen >= sizeof size_buf) slen = sizeof size_buf - 1;
        memcpy(size_buf, src + pos, slen);
        size_buf[slen] = 0;
        char *semi = strchr(size_buf, ';');
        if (semi) *semi = 0;
        char *end = NULL;
        unsigned long long chunk = strtoull(size_buf, &end, 16);
        if (end == size_buf) break;
        pos = line_end + 2;
        if (chunk == 0) {
            if (complete) *complete = 1;
            break;
        }
        if (pos + chunk > src_len) {
            size_t avail = src_len - pos;
            size_t take = avail < max_body - o ? avail : max_body - o;
            if (take) { memcpy(out + o, src + pos, take); o += take; }
            break;
        }
        size_t take = (size_t)chunk < max_body - o ? (size_t)chunk : max_body - o;
        if (take) { memcpy(out + o, src + pos, take); o += take; }
        pos += (size_t)chunk;
        if (pos + 1 < src_len && src[pos] == '\r' && src[pos + 1] == '\n') pos += 2;
    }
    out[o] = 0;
    return out;
}

static int net_http_chunked_complete(const char *src, size_t src_len) {
    size_t pos = 0;
    while (pos < src_len) {
        size_t line_end = pos;
        while (line_end + 1 < src_len && !(src[line_end] == '\r' && src[line_end + 1] == '\n')) line_end++;
        if (line_end + 1 >= src_len) return 0;
        char size_buf[32];
        size_t slen = line_end - pos;
        if (slen >= sizeof size_buf) slen = sizeof size_buf - 1;
        memcpy(size_buf, src + pos, slen);
        size_buf[slen] = 0;
        char *semi = strchr(size_buf, ';');
        if (semi) *semi = 0;
        char *end = NULL;
        unsigned long long chunk = strtoull(size_buf, &end, 16);
        if (end == size_buf) return 0;
        pos = line_end + 2;
        if (chunk == 0) {
            /* Terminating chunk followed by optional trailers and final CRLF. */
            if (pos + 1 < src_len && src[pos] == '\r' && src[pos + 1] == '\n') return 1;
            for (size_t k = pos; k + 3 < src_len; k++)
                if (src[k] == '\r' && src[k + 1] == '\n' && src[k + 2] == '\r' && src[k + 3] == '\n') return 1;
            return 0;
        }
        if (pos + chunk + 2 > src_len) return 0;
        pos += (size_t)chunk + 2;
    }
    return 0;
}

/* Perform a plain HTTP/1.1 request. Returns a heap-allocated NUL-terminated response body on HTTP response
 * (even non-200 status, setting *status_out), or NULL on network/protocol failure (*status_out = 0). */
static char *net_http_request(const char *host, int port, const char *verb, const char *path,
                              const char *headers, const char *body, size_t max_body, unsigned long *status_out) {
    if (status_out) *status_out = 0;
    if (!host || !*host || port <= 0 || port > 65535 || !verb || !path) return NULL;
    int fd = net_http_connect(host, port, 5000);
    if (fd < 0) return NULL;
    struct timeval snd_tv = {8, 0}, rcv_tv = {10, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof snd_tv);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof rcv_tv);

    size_t hlen = headers ? strlen(headers) : 0;
    size_t blen = body ? strlen(body) : 0;
    size_t req_cap = strlen(verb) + strlen(path) + strlen(host) + hlen + 256;
    char *req = malloc(req_cap);
    if (!req) { close(fd); return NULL; }
    int ipv6 = strchr(host, ':') != NULL;
    int rn = snprintf(req, req_cap, "%s %s HTTP/1.1\r\nHost: %s%s%s:%d\r\nUser-Agent: OpenSmash\r\nConnection: close\r\n",
                      verb, path, ipv6 ? "[" : "", host, ipv6 ? "]" : "", port);
    if (rn <= 0 || (size_t)rn >= req_cap) { free(req); close(fd); return NULL; }
    size_t pos = (size_t)rn;
    if (body) {
        int cn = snprintf(req + pos, req_cap - pos, "Content-Length: %zu\r\n", blen);
        if (cn <= 0 || pos + (size_t)cn >= req_cap) { free(req); close(fd); return NULL; }
        pos += (size_t)cn;
    }
    if (hlen) {
        if (pos + hlen + 4 >= req_cap) { free(req); close(fd); return NULL; }
        memcpy(req + pos, headers, hlen);
        pos += hlen;
        if (hlen < 2 || headers[hlen - 2] != '\r' || headers[hlen - 1] != '\n') {
            req[pos++] = '\r';
            req[pos++] = '\n';
        }
    }
    req[pos++] = '\r';
    req[pos++] = '\n';

    int sent_ok = net_http_send_all(fd, req, pos) && (!blen || net_http_send_all(fd, body, blen));
    free(req);
    if (!sent_ok) { close(fd); return NULL; }

    const size_t hdr_limit = 16384;
    size_t raw_cap = 4096, raw_len = 0, raw_max = hdr_limit + max_body + 64;
    char *raw = malloc(raw_cap + 1);
    if (!raw) { close(fd); return NULL; }

    int parsed_hdr = 0, has_cl = 0, chunked = 0;
    size_t body_off = 0, content_len = 0;
    unsigned long status = 0;

    for (;;) {
        if (raw_len == raw_cap) {
            if (raw_cap >= raw_max) break;
            size_t next = raw_cap * 2;
            if (next > raw_max) next = raw_max;
            char *grown = realloc(raw, next + 1);
            if (!grown) { free(raw); close(fd); return NULL; }
            raw = grown;
            raw_cap = next;
        }
        ssize_t n = recv(fd, raw + raw_len, raw_cap - raw_len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        raw_len += (size_t)n;
        raw[raw_len] = 0;

        if (!parsed_hdr) {
            char *sep = strstr(raw, "\r\n\r\n");
            if (!sep) {
                if (raw_len >= hdr_limit) break;
                continue;
            }
            parsed_hdr = 1;
            body_off = (size_t)(sep - raw) + 4;
            /* Status line: HTTP/1.x <code> ... */
            char *sp = memchr(raw, ' ', (size_t)(sep - raw));
            if (sp) status = strtoul(sp + 1, NULL, 10);
            /* Scan header lines */
            char *line = strstr(raw, "\r\n");
            while (line && line < sep) {
                line += 2;
                if (line >= sep) break;
                char *eol = strstr(line, "\r\n");
                if (!eol || eol > sep) eol = sep;
                size_t llen = (size_t)(eol - line);
                if (llen > 15 && strncasecmp(line, "Content-Length:", 15) == 0) {
                    const char *v = line + 15;
                    while (v < eol && (*v == ' ' || *v == '\t')) v++;
                    content_len = (size_t)strtoull(v, NULL, 10);
                    has_cl = 1;
                } else if (llen > 18 && strncasecmp(line, "Transfer-Encoding:", 18) == 0) {
                    if (net_http_contains_ci(line + 18, llen - 18, "chunked")) chunked = 1;
                }
                line = eol;
            }
        }
        if (parsed_hdr) {
            size_t got = raw_len - body_off;
            if (chunked) {
                if (net_http_chunked_complete(raw + body_off, got)) break;
            } else if (has_cl) {
                size_t want = content_len < max_body ? content_len : max_body;
                if (got >= want) break;
            } else if (got >= max_body) {
                break;
            }
        }
    }
    close(fd);

    if (!parsed_hdr || status == 0) {
        free(raw);
        return NULL;
    }
    if (status_out) *status_out = status;

    size_t got = raw_len - body_off;
    char *out = NULL;
    if (chunked) {
        out = net_http_decode_chunked(raw + body_off, got, max_body, NULL);
    } else {
        size_t take = got;
        if (has_cl && take > content_len) take = content_len;
        if (take > max_body) take = max_body;
        out = malloc(take + 1);
        if (out) {
            if (take) memcpy(out, raw + body_off, take);
            out[take] = 0;
        }
    }
    free(raw);
    return out;
}
#endif
