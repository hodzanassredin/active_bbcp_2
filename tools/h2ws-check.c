/* Клиент Extended CONNECT (RFC 8441) на libnghttp2: внешняя проверка WebSocket по HTTP/2 нашего WebServer (ADR 0122).
 *
 *   gcc -O1 -o h2ws-check tools/h2ws-check.c -I$P/include -L$P/lib -lnghttp2 -lz   (P — префикс сборки nghttp2)
 *   h2ws-check <порт>            — h2c по приглашению клиента, туннель на /ws (эхо), PING/PONG, закрытие
 *   h2ws-check <порт> deflate    — то же с permessage-deflate (RFC 7692, ADR 0131): в запрос идёт Sec-WebSocket-Extensions,
 *                                  в ответе он обязателен; сообщения сжимает и распаковывает zlib (raw, sync flush, хвост
 *                                  00 00 FF FF снят), сервер должен запускаться с WS_DEFLATE=6 (Web_devH2Serve.ServeWs)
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
#include <zlib.h>

static int fd, fails;
static int status, stream_ended;
static unsigned char rx[4096]; static size_t rxn;       /* принятые байты туннеля */
static unsigned char tx[4096]; static size_t txn, txpos; /* байты туннеля к отправке */
static char extresp[256];                                /* значение Sec-WebSocket-Extensions ответа */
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
  if (nl == 24 && !memcmp(n, "sec-websocket-extensions", 24) && vl < sizeof extresp) { memcpy(extresp, v, vl); extresp[vl] = 0; }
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

/* кадр клиента: op с RSV1 (rsv1 = 0x40), полезная нагрузка pl[0, n), n < 65536, маска 1,2,3,4 */
static void ws_frame_raw(int op, int rsv1, const unsigned char *pl, size_t n) {
  unsigned char f[70000]; size_t h = 0, i;
  f[h++] = 0x80 | rsv1 | op;
  if (n < 126) f[h++] = 0x80 | n; else { f[h++] = 0x80 | 126; f[h++] = n >> 8; f[h++] = n & 255; }
  f[h++] = 1; f[h++] = 2; f[h++] = 3; f[h++] = 4;
  for (i = 0; i < n; i++) f[h + i] = pl[i] ^ f[h - 4 + i % 4];
  put(f, h + n);
}

/* сообщение deflate: zs упаковывает (sync flush), хвост 00 00 FF FF снимается */
static size_t deflate_msg(z_stream *zs, const unsigned char *m, size_t n, unsigned char *out, size_t cap) {
  zs->next_in = (unsigned char *)m; zs->avail_in = n; zs->next_out = out; zs->avail_out = cap;
  deflate(zs, Z_SYNC_FLUSH);
  size_t k = cap - zs->avail_out;
  return (k >= 4 && !memcmp(out + k - 4, "\x00\x00\xff\xff", 4)) ? k - 4 : 0;
}

/* кадр сервера в rx[at...]: 1 — разобран; payload и длина, rsv1 */
static int ws_read(size_t at, int *op, int *rsv1, const unsigned char **pl, size_t *n, size_t *total) {
  if (rxn < at + 2) return 0;
  size_t l = rx[at + 1] & 127, h = 2;
  if (l == 126) { if (rxn < at + 4) return 0; l = rx[at + 2] << 8 | rx[at + 3]; h = 4; }
  if (rxn < at + h + l) return 0;
  *op = rx[at] & 15; *rsv1 = (rx[at] & 0x40) != 0; *pl = rx + at + h; *n = l; *total = h + l;
  return 1;
}

static int deflate_main(void) {
  z_stream zs, is; unsigned char out[4096], msg[800], back[4096]; size_t k1, k2, at = 0, n, total, i;
  int op, rsv1; const unsigned char *pl;
  memset(&zs, 0, sizeof zs); memset(&is, 0, sizeof is);
  deflateInit2(&zs, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY); inflateInit2(&is, -15);
  check("в ответе Sec-WebSocket-Extensions: permessage-deflate", !strncmp(extresp, "permessage-deflate", 18));
  for (i = 0; i < sizeof msg; i++) msg[i] = 'a' + (i * i / 5) % 11;
  for (int round = 1; round <= 3; round++) {
    msg[0] = 'A' + round;
    k1 = deflate_msg(&zs, msg, sizeof msg, out, sizeof out);
    ws_frame_raw(1, 0x40, out, k1); pump(300);
    int got = ws_read(at, &op, &rsv1, &pl, &n, &total);
    check(round == 1 ? "сжатое эхо: кадр text с RSV1" : round == 2 ? "второе сообщение с общим окном" : "третье сообщение", got && op == 1 && rsv1);
    if (!got) break;
    k2 = n;
    unsigned char in[4100]; memcpy(in, pl, n); memcpy(in + n, "\x00\x00\xff\xff", 4);
    is.next_in = in; is.avail_in = n + 4; is.next_out = back; is.avail_out = sizeof back;
    int r = inflate(&is, Z_SYNC_FLUSH);
    check(round == 1 ? "zlib распаковывает ответ сервера" : "zlib распаковывает ответ с историей", (r == Z_OK || r == Z_BUF_ERROR) && sizeof back - is.avail_out == sizeof msg && !memcmp(back, msg, sizeof msg));
    if (round == 3) check("ответы с общим окном короче первого", k2 < 200);
    at += total;
  }
  { /* несжатое сообщение при согласованном расширении допустимо; короткое эхо идёт без сжатия */
    ws_frame(1, "hi"); pump(300);
    int got = ws_read(at, &op, &rsv1, &pl, &n, &total);
    check("короткое несжатое сообщение: эхо без RSV1", got && op == 1 && !rsv1 && n == 2 && !memcmp(pl, "hi", 2));
    at += total;
  }
  { unsigned char c[8] = { 0x88, 0x82, 1, 2, 3, 4, 3 ^ 1, 232 ^ 2 }; put(c, 8); }
  pump(500);
  check("сервер ответил Close и закончил поток", stream_ended);
  printf("%s\n", fails ? "tests: failed" : "tests: failed 0");
  return fails != 0;
}

int main(int argc, char **argv) {
  int def = argc > 2 && !strcmp(argv[2], "deflate");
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
    { (uint8_t *)"sec-websocket-version", (uint8_t *)"13", 21, 2, 0 },
    { (uint8_t *)"sec-websocket-extensions", (uint8_t *)"permessage-deflate; client_max_window_bits", 24, 42, 0 } };
  nghttp2_data_provider dp = { .read_callback = body };
  sid = nghttp2_submit_request(sess, NULL, nva, def ? 7 : 6, &dp, NULL);
  check("CONNECT :protocol websocket принят библиотекой", sid > 0);
  pump(300);
  check("ответ 200 без конца потока", status == 200 && !stream_ended);
  if (def) return deflate_main();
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
