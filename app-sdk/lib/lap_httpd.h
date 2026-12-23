/* A small web server for an app, over API 2.17's lap_tcp_listen: pages, forms
   and little JSON answers for the phones and computers on the same network.

       static lap_httpd_t web;                          // zeroed
       static void page(lap_http_t *r)
       {
           if (!strcmp(r->path, "/")) lap_http_send(r, 200, "text/html", PAGE, sizeof(PAGE) - 1);
           else lap_http_send(r, 404, "text/plain", "no such page", 12);
       }
       enter():  lap_httpd_start(&web, 8080, page);
       tick():   lap_httpd_step(&web);                  // or draw(), every time
       leave():  lap_httpd_stop(&web);

   The board asks its owner before the first port opens; lap_httpd_state says
   how that went. A network that goes away and comes back is taken up again by
   lap_httpd_step. HTTP/1.1, one request a connection, up to five at once, a
   request of up to LAP_HTTPD_REQUEST bytes with its body. No TLS: whoever is
   on the network can read what goes by, and can send anything. */
#ifndef LAP_HTTPD_H
#define LAP_HTTPD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lakeshark_app.h"
#if defined(LAP_API_217)

#ifdef __cplusplus
extern "C" {
#endif

#ifndef LAP_HTTPD_REQUEST
#define LAP_HTTPD_REQUEST 6144
#endif
#define LAP_HTTPD_CLIENTS 5

typedef struct lap_http {
    const char *method, *path, *query;      /* "GET", "/add", "a=1&b=2" (never NULL) */
    const char *body;                       /* NUL after it */
    int body_len;
    const char *ip;                         /* who asks */
    struct lap_http_conn *conn;
} lap_http_t;
typedef void (*lap_http_fn)(lap_http_t *request);

struct lap_http_conn {
    int handle, len, sent, head_len, head_sent, body_at, want;
    uint32_t since;
    char ip[16], head[256];
    char *copy;
    const char *data;
    bool answered;
    char in[LAP_HTTPD_REQUEST + 1];
};
typedef struct {
    int listener, state, port;
    uint32_t lost;
    lap_http_fn page;
    uint32_t served, refused;
    struct lap_http_conn *c;
} lap_httpd_t;

/* 0, or a LAP_NET_* error: EACCES without LAP_CAP_NETWORK. After any other,
   lap_httpd_step tries again every three seconds. */
int  lap_httpd_start(lap_httpd_t *s, int port, lap_http_fn page);
void lap_httpd_step(lap_httpd_t *s);
void lap_httpd_stop(lap_httpd_t *s);
/* LAP_TCP_PENDING while the owner is asked, LAP_TCP_LISTENING, or an error:
   EACCES he said no, EBUSY the port is taken. */
int  lap_httpd_state(const lap_httpd_t *s);

/* Answer a request, once, inside the page function; a request it leaves gets a
   404. The data is copied. lap_http_send_const keeps the pointer instead: for
   constant pages of any size. */
void lap_http_send(lap_http_t *r, int status, const char *type, const void *data, int len);
void lap_http_send_const(lap_http_t *r, int status, const char *type, const void *data, int len);
/* A field of a form body or a query, decoded. Its length, -1 when absent. */
int  lap_http_field(const char *form, const char *name, char *out, size_t cap);
/* Text for a page: & < > " ' as entities, so what somebody typed stays text.
   How many bytes it wrote; it stops before one that does not fit. */
int  lap_http_escape(char *out, size_t cap, const char *text);

#ifdef __cplusplus
}
#endif
#endif /* LAP_API_217 */
#endif
