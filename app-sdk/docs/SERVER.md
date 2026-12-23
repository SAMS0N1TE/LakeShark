# A server in an app (API 2.17)

Phones and computers on the board's network can connect to an app: a page it
serves, a control panel, a chat. Declared in `include/lakeshark_app.h` under
`LAP_API_217`, with a small web server in `lib/lap_httpd.h`.

| Call | Does |
|---|---|
| `lap_tcp_listen(port)` | opens a port, 1024 to 65535, after the owner's yes |
| `lap_tcp_accept(listener, ip, cap)` | the next caller's handle, or `LAP_NET_EAGAIN` |
| `lap_tcp_finish(handle)` | sends what is queued, then hangs up |
| `lap_tcp_unsent(handle)` | bytes taken that have not gone out yet |

Reading and writing are `lap_tcp_recv` and `lap_tcp_send`, up to 4096 bytes a
call. The manifest needs `.flags = LAP_CAP_NETWORK`, and the first listen of
every launch asks the owner in the board's own words. `lap_tcp_state(listener)`
is `LAP_TCP_PENDING` until he answers, then `LAP_TCP_LISTENING` or
`LAP_NET_EACCES`. Closing the app closes the port and every caller.

## A page

```c
#include "lakeshark_app.h"
#include "lap_httpd.h"
#include <string.h>

static lap_httpd_t web;
static void page(lap_http_t *r)
{
    static const char HELLO[] = "<!doctype html><title>Board</title><h1>Hello from the board</h1>";
    if (!strcmp(r->path, "/")) lap_http_send_const(r, 200, "text/html", HELLO, sizeof(HELLO) - 1);
}
static void enter(void) { lap_httpd_start(&web, 8080, page); }
static void leave(void) { lap_httpd_stop(&web); }
static void draw(void)  { lap_httpd_step(&web); }
```

`lap_wifi_status` has the address to show, and `lib/lap_qr.h` turns it into a
code to scan. With the board's own Wi-Fi on, the address is `192.168.4.1`.

## What to keep in mind

- Anybody on that network can connect. Keep what they send short, check it, and
  show it as text: `lap_http_escape` for a page, `textContent` in a script.
- It is plain HTTP. Whoever is on the network can read it.
- Five callers at once, and the sixth waits. Answer and finish; do not keep a
  connection open to wait for news. Ask again every few seconds instead.
- Limit how often one address may do something that costs you anything.

## On the PC

In `lssim` the port opens on 127.0.0.1 only, so nothing but this PC reaches it.
