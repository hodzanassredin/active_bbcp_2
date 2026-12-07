/* Клиент Extended CONNECT (RFC 8441) на libnghttp2: внешняя проверка WebSocket по HTTP/2 нашего WebServer (ADR 0122).
 *
 *   gcc -O1 -o h2ws-check tools/h2ws-check.c -I$P/include -L$P/lib -lnghttp2   (P — префикс сборки nghttp2)
 *   h2ws-check <порт>    — h2c по приглашению клиента, туннель на /ws (эхо), PING/PONG, закрытие
 *
 * Печатает «PASS …» / «FAIL …» по шагам, код выхода 0 — всё прошло. */
#include <nghttp2/nghttp2.h>
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fd, fails;
static int status, stream_ended;
static unsigned char rx[4096]; static size_t rxn;       /* принятые байты туннеля */
static unsigned char tx[4096]; static size_t txn, txpos; /* байты туннеля к отправке */
static int32_t sid = -1;
static nghttp2_session *sess;

static void check(const char *name, int ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); if (!ok) fails++; }

static ssize_t on_send(nghttp2_session *s, const uint8_t *d, size_t n, int fl, void *u) {
  ssize_t w = send(fd, d, n, 0);
  if (w < 0) return (errno == EAGAIN) ? NGHTTP2_ERR_WOULDBLOCK : NGHTTP2_ERR_CALLBACK_FAILURE;
  return w;
}
static int on_header(nghttp2_session *s, const nghttp2_frame *f, const uint8_t *n, size_t nl, const uint8_t *v, size_t vl, uint8_t fl, void *u) {
  if (nl == 7 && !memcmp(n, ":status", 7)) status = atoi((const char *)v);
  return 0;
}
static int on_data(nghttp2_session *s, uint8_t fl, int32_t id, const uint8_t *d, size_t n, void *u) {
  if (rxn + n <= sizeof rx) { memcpy(rx + rxn, d, n); rxn += n; }
  return 0;
}
static int on_close(nghttp2_session *s, int32_t id, uint32_t code, void *u) { stream_ended = 1; return 0; }
static ssize_t body(nghttp2_session *s, int32_t id, uint8_t *buf, size_t len, uint32_t *flags, nghttp2_data_source *src, void *u) {
  size_t n = txn - txpos;
  if (n == 0) return NGHTTP2_ERR_DEFERRED;
  if (n > len) n = len;
  memcpy(buf, tx + txpos, n); txpos += n;
  return n;
}
static void pump(int ms) {
  struct pollfd p = { fd, POLLIN, 0 };
  while (ms > 0) {
    int want = nghttp2_session_want_write(sess);
    if (want) nghttp2_session_send(sess);
    int r = poll(&p, 1, 20); ms -= 20;
    if (r > 0 && (p.revents & POLLIN)) {
      unsigned char b[4096]; ssize_t n = recv(fd, b, sizeof b, 0);
      if (n <= 0) { stream_ended = 1; return; }
      if (nghttp2_session_mem_recv(sess, b, n) < 0) { fails++; printf("FAIL mem_recv\n"); return; }
    }
  }
  nghttp2_session_send(sess);
}
static void put(const unsigned char *d, size_t n) {   /* кадр WebSocket клиента в туннель */
  memcpy(tx + txn, d, n); txn += n;
  nghttp2_session_resume_data(sess, sid);
}
static void ws_frame(int op, const char *pl) {
  unsigned char f[256]; size_t n = strlen(pl), i;
  f[0] = 0x80 | op; f[1] = 0x80 | n; f[2] = 1; f[3] = 2; f[4] = 3; f[5] = 4;
  for (i = 0; i < n; i++) f[6 + i] = pl[i] ^ f[2 + i % 4];
  put(f, 6 + n);
}

int main(int argc, char **argv) {
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(atoi(argv[1])) };
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (connect(fd, (void *)&a, sizeof a)) { perror("connect"); return 2; }
  nghttp2_session_callbacks *cb; nghttp2_session_callbacks_new(&cb);
  nghttp2_session_callbacks_set_send_callback(cb, on_send);
  nghttp2_session_callbacks_set_on_header_callback(cb, on_header);
  nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cb, on_data);
  nghttp2_session_callbacks_set_on_stream_close_callback(cb, on_close);
  nghttp2_session_client_new(&sess, cb, NULL);
  nghttp2_submit_settings(sess, NGHTTP2_FLAG_NONE, NULL, 0);
  pump(300);
  check("сервер объявил SETTINGS_ENABLE_CONNECT_PROTOCOL", nghttp2_session_get_remote_settings(sess, NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL) == 1);
  nghttp2_nv nva[] = {
    { (uint8_t *)":method", (uint8_t *)"CONNECT", 7, 7, 0 }, { (uint8_t *)":protocol", (uint8_t *)"websocket", 9, 9, 0 },
    { (uint8_t *)":scheme", (uint8_t *)"http", 7, 4, 0 }, { (uint8_t *)":path", (uint8_t *)"/ws", 5, 3, 0 },
    { (uint8_t *)":authority", (uint8_t *)"127.0.0.1", 10, 9, 0 },
    { (uint8_t *)"sec-websocket-version", (uint8_t *)"13", 21, 2, 0 } };
  nghttp2_data_provider dp = { .read_callback = body };
  sid = nghttp2_submit_request(sess, NULL, nva, 6, &dp, NULL);
  check("CONNECT :protocol websocket принят библиотекой", sid > 0);
  pump(300);
  check("ответ 200 без конца потока", status == 200 && !stream_ended);
  ws_frame(1, "hello"); pump(300);
  check("эхо text «hello»", rxn >= 7 && rx[0] == 0x81 && rx[1] == 5 && !memcmp(rx + 2, "hello", 5));
  ws_frame(9, "p"); pump(300);
  check("pong на ping", rxn >= 10 && rx[7] == 0x8a && rx[8] == 1 && rx[9] == 'p');
  { unsigned char c[8] = { 0x88, 0x82, 1, 2, 3, 4, 3 ^ 1, 232 ^ 2 }; put(c, 8); }
  pump(500);
  check("сервер ответил Close и закончил поток", rxn >= 14 && rx[10] == 0x88 && stream_ended);
  printf("%s\n", fails ? "tests: failed" : "tests: failed 0");
  return fails != 0;
}
