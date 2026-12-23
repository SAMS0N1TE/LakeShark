/* See lap_httpd.h. */
#include "lap_httpd.h"
#if defined(LAP_API_217)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PART 4096                       /* the most lap_tcp_send and _recv take at once */
#define WAIT_MS 8000                    /* a caller that says nothing, or stops reading */

int lap_httpd_start(lap_httpd_t *s, int port, lap_http_fn page)
{
    lap_httpd_stop(s);
    s->c = calloc(LAP_HTTPD_CLIENTS, sizeof(*s->c));
    if (!s->c) return s->state = LAP_NET_EBUSY;
    s->page = page;
    s->port = port;
    s->listener = lap_tcp_listen(port);
    s->state = s->listener > 0 ? 0 : s->listener;
    if (s->listener < 0) s->listener = 0;
    s->lost = lap_millis();
    return s->state;
}
static void done(struct lap_http_conn *c, bool cut)
{
    if (cut) lap_tcp_close(c->handle); else lap_tcp_finish(c->handle);
    free(c->copy);
    c->copy = NULL;
    c->handle = 0;
}
void lap_httpd_stop(lap_httpd_t *s)
{
    if (s->c) for (int i = 0; i < LAP_HTTPD_CLIENTS; i++) if (s->c[i].handle) done(&s->c[i], true);
    if (s->listener > 0) lap_tcp_close(s->listener);
    free(s->c);
    s->c = NULL;
    s->listener = s->state = 0;
}
int lap_httpd_state(const lap_httpd_t *s) { return s->listener > 0 ? lap_tcp_state(s->listener) : s->state; }

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool begins(const char *a, const char *b)
{
    for (; *b; a++, b++) if (lower(*a) != *b) return false;
    return true;
}
static void answer(struct lap_http_conn *c, int status, const char *type, const char *data, int len)
{
    static const struct { int code; const char *word; } W[] = { { 200, "OK" }, { 204, "No Content" }, { 303, "See Other" }, { 400, "Bad Request" },
        { 403, "Forbidden" }, { 404, "Not Found" }, { 405, "Method Not Allowed" }, { 413, "Too Large" }, { 429, "Too Many Requests" }, { 503, "Busy" } };
    const char *word = "Error";
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++) if (W[i].code == status) word = W[i].word;
    c->data = data;
    c->len = len < 0 ? 0 : len;
    c->sent = c->head_sent = 0;
    c->head_len = snprintf(c->head, sizeof(c->head), "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n", status, word, type, c->len);
    c->answered = true;
}
void lap_http_send_const(lap_http_t *r, int status, const char *type, const void *data, int len)
{
    if (!r->conn->answered) answer(r->conn, status, type, data, len);
}
void lap_http_send(lap_http_t *r, int status, const char *type, const void *data, int len)
{
    if (r->conn->answered) return;
    char *copy = len > 0 ? malloc((size_t)len) : NULL;
    if (len > 0 && !copy) { answer(r->conn, 503, "text/plain", "busy", 4); return; }
    if (copy) memcpy(copy, data, (size_t)len);
    r->conn->copy = copy;
    answer(r->conn, status, type, copy, len);
}

/* The request is all here: take it apart where it lies and hand it over. */
static void serve(lap_httpd_t *s, struct lap_http_conn *c)
{
    lap_http_t r = { .query = "", .ip = c->ip, .conn = c, .method = c->in, .body = c->in + c->body_at, .body_len = c->want };
    char *p = strchr(c->in, ' ');
    if (p) {
        *p++ = 0;
        char *e = p;
        while (*e && *e != ' ' && *e != '\r' && *e != '\n') e++;
        *e = 0;
        r.path = p;
        char *q = strchr(p, '?');
        if (q) { *q = 0; r.query = q + 1; }
    }
    c->in[c->body_at + c->want] = 0;
    if (!p || *r.path != '/') answer(c, 400, "text/plain", "bad request", 11);
    else {
        s->page(&r);
        if (!c->answered) answer(c, 404, "text/plain", "not found", 9);
        s->served++;
    }
}
static void read_more(lap_httpd_t *s, struct lap_http_conn *c)
{
    const int room = LAP_HTTPD_REQUEST - c->len;
    const int n = lap_tcp_recv(c->handle, c->in + c->len, (size_t)(room > PART ? PART : room));
    if (n == LAP_NET_EAGAIN) return;
    if (n <= 0) { done(c, true); return; }
    c->len += n;
    c->in[c->len] = 0;
    if (!c->body_at) {
        const char *e = strstr(c->in, "\r\n\r\n");
        if (e) {
            c->body_at = (int)(e - c->in) + 4;
            for (const char *l = strstr(c->in, "\r\n"); l && l < e; l = strstr(l + 2, "\r\n"))
                if (begins(l + 2, "content-length:")) c->want = atoi(l + 17);
        }
    }
    if (c->want < 0 || c->want > LAP_HTTPD_REQUEST - c->body_at || (!c->body_at && c->len >= LAP_HTTPD_REQUEST)) {
        s->refused++;
        answer(c, 413, "text/plain", "too large", 9);
    } else if (c->body_at && c->len >= c->body_at + c->want) serve(s, c);
}
static bool push(struct lap_http_conn *c, const char *data, int len, int *sent)
{
    while (*sent < len) {
        const int n = lap_tcp_send(c->handle, data + *sent, (size_t)(len - *sent > PART ? PART : len - *sent));
        if (n == LAP_NET_EAGAIN || n == 0) return false;
        if (n < 0) { *sent = -1; return true; }
        *sent += n;
        c->since = lap_millis();
    }
    return true;
}
void lap_httpd_step(lap_httpd_t *s)
{
    if (!s->c) return;
    int st = s->listener > 0 ? lap_tcp_state(s->listener) : s->state;
    if (s->listener > 0 && st < 0) {            /* no, taken, or the network went away */
        lap_tcp_close(s->listener);
        s->listener = 0;
        s->state = st;
        s->lost = lap_millis();
    } else if (s->listener <= 0 && st != LAP_NET_EACCES && lap_millis() - s->lost > 3000) {
        s->listener = lap_tcp_listen(s->port);
        if (s->listener < 0) { s->state = s->listener; s->listener = 0; }
        s->lost = lap_millis();
    }
    for (int i = 0; i < LAP_HTTPD_CLIENTS; i++) {
        struct lap_http_conn *c = &s->c[i];
        if (!c->handle) {
            if (st != LAP_TCP_LISTENING) continue;
            char ip[16] = "";
            const int h = lap_tcp_accept(s->listener, ip, sizeof(ip));
            if (h <= 0) continue;
            c->handle = h;
            c->len = c->want = c->body_at = 0;
            c->answered = false;
            c->since = lap_millis();
            memcpy(c->ip, ip, sizeof(ip));
        }
        if (!c->answered) read_more(s, c);
        if (!c->handle) continue;
        if (c->answered && push(c, c->head, c->head_len, &c->head_sent)) {
            if (c->head_sent < 0) done(c, true);
            else if (push(c, c->data, c->len, &c->sent)) done(c, c->sent < 0);
        }
        if (c->handle && lap_millis() - c->since > WAIT_MS) done(c, true);
    }
}

static int hex(int c) { c = lower(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
int lap_http_field(const char *form, const char *name, char *out, size_t cap)
{
    const size_t want = strlen(name);
    if (!cap) return -1;
    out[0] = 0;
    for (const char *p = form; p && *p; p = strchr(p, '&'), p += p != NULL) {
        if (strncmp(p, name, want) || p[want] != '=') continue;
        size_t n = 0;
        for (p += want + 1; *p && *p != '&' && n + 1 < cap; p++) {
            int c = (unsigned char)*p;
            if (c == '+') c = ' ';
            else if (c == '%' && hex(p[1]) >= 0 && hex(p[2]) >= 0) { c = hex(p[1]) << 4 | hex(p[2]); p += 2; }
            if (c) out[n++] = (char)c;
        }
        out[n] = 0;
        return (int)n;
    }
    return -1;
}
int lap_http_escape(char *out, size_t cap, const char *text)
{
    size_t n = 0;
    if (!cap) return 0;
    for (; *text; text++) {
        const char *e = *text == '&' ? "&amp;" : *text == '<' ? "&lt;" : *text == '>' ? "&gt;" : *text == '"' ? "&quot;" : *text == '\'' ? "&#39;" : NULL;
        const size_t k = e ? strlen(e) : 1;
        if (n + k >= cap) break;
        if (e) memcpy(out + n, e, k); else out[n] = *text;
        n += k;
    }
    out[n] = 0;
    return (int)n;
}
#endif
