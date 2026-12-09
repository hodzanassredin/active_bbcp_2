MODULE Web_devH3Serve;
(** Сервер HTTP/3 для внешних клиентов (curl --http3, aioquic): UDP-порт WEB_PORT (по умолчанию 18443); tools/test-web-h3.sh.
	Тикеты TLS с 0-RTT (ADR 0145); ServeNoEarly и ServeDgram — отказ в 0-RTT по тикету Serve (ADR 0189), WEB_TLS_MUT — порчи CryptoTLS. Маршруты: /hello, /echo (тело в ответ), /big (1 МБ по Source), /sse (поток: «tick N» каждые 200 мс, пять строк),
	/up (тело потоком в Handler.Chunk, ответ «got N»; заключительное поле x-sum, увиденное в последнем пустом Chunk, — « tr=…»),
	/hdr (своё поле x-trace), /zero (счётчики 0-RTT: «early N pkts M»), /drain (плавная остановка: GOAWAY всем соединениям, WebQuicServer.Drain), остальные 404. Сертификат и ключ тестовые (localhost).
	Linux (amd64, i386) и Windows (wine). *)

	IMPORT S := SYSTEM, Strings, Services, WebServer, Os, QS := WebQuicServer, CryptoTLS, Console;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Up = POINTER TO RECORD (WebServer.Handler) got: INTEGER; tr: ARRAY 32 OF SHORTCHAR END;
		Ticker = POINTER TO RECORD (Services.Action) c: WebServer.Conn; n: INTEGER END;

	CONST bigLen = 1000000;

	VAR
		srv: WebServer.Server;
		qs: QS.Server;
		cert, key: ARRAY 2048 OF SHORTCHAR;

	PROCEDURE Add (VAR d: ARRAY OF SHORTCHAR; IN line: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE d[n] # 0X DO INC(n) END;
		i := 0; WHILE line[i] # 0X DO d[n + i] := line[i]; INC(i) END;
		d[n + i] := 0AX; d[n + i + 1] := 0X
	END Add;


	PROCEDURE Pems;
	BEGIN
		cert[0] := 0X; key[0] := 0X;
		Add(cert, "-----BEGIN CERTIFICATE-----");
		Add(cert, "MIIBlDCCATugAwIBAgIUT6WGCV1t/NfvmcnMP+mnIe8bNBwwCgYIKoZIzj0EAwIw");
		Add(cert, "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwMzAwMjU0N1oYDzIxMjYxMTA5");
		Add(cert, "MDAyNTQ3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO");
		Add(cert, "PQMBBwNCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+9zjK+Ox5X0Xp1cPQ9UVexyT0");
		Add(cert, "2YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78Xo2kwZzAdBgNVHQ4EFgQUMApNgJdfhhER");
		Add(cert, "H7Hgb0arGhqaJuQwHwYDVR0jBBgwFoAUMApNgJdfhhERH7Hgb0arGhqaJuQwDwYD");
		Add(cert, "VR0TAQH/BAUwAwEB/zAUBgNVHREEDTALgglsb2NhbGhvc3QwCgYIKoZIzj0EAwID");
		Add(cert, "RwAwRAIgKqwVG2XW7l7xU8mK1m7HkrrfmUcpxysmUysfqOO/pW0CIAPa+MwGYm4f");
		Add(cert, "K/tai9+UIqSJ4Ejx/g3adRTUNqwnK45N");
		Add(cert, "-----END CERTIFICATE-----");
		Add(key, "-----BEGIN PRIVATE KEY-----");
		Add(key, "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg+Lntls2sQ973CvS1");
		Add(key, "i0lkX8btLG8KTA6HpK5wS/X7GoqhRANCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+");
		Add(key, "9zjK+Ox5X0Xp1cPQ9UVexyT02YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78X");
		Add(key, "-----END PRIVATE KEY-----");
	END Pems;


	PROCEDURE (g: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		n := max; IF n > bigLen - g.pos THEN n := bigLen - g.pos END;
		FOR i := 0 TO n - 1 DO x[beg + i] := S.VAL(BYTE, SHORT((g.pos + i) MOD 251)) END;
		INC(g.pos, n); eof := g.pos >= bigLen
	END Fill;

	PROCEDURE (t: Ticker) Do;
		VAR b: ARRAY 16 OF BYTE;
	BEGIN
		b[0] := ORD("t"); b[1] := ORD("i"); b[2] := ORD("c"); b[3] := ORD("k"); b[4] := ORD(" ");
		b[5] := S.VAL(BYTE, 48 + t.n); b[6] := 10;
		t.c.StreamWrite(b, 0, 7);
		INC(t.n);
		IF t.n = 5 THEN t.c.StreamEnd ELSE Services.DoLater(t, Services.Ticks() + 200 * Services.resolution DIV 1000) END
	END Do;

	PROCEDURE (h: Up) BodyLimit (c: WebServer.Conn): INTEGER;
	BEGIN
		h.got := 0; h.tr := "";
		RETURN 100000000
	END BodyLimit;

	PROCEDURE (h: Up) Chunk (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
		VAR v: ARRAY 32 OF SHORTCHAR;
	BEGIN
		INC(h.got, end - beg);
		IF (beg = end) & c.RequestTrailer("x-sum", v) THEN h.tr := v$ END
	END Chunk;

	PROCEDURE (h: Up) Serve (c: WebServer.Conn);
		VAR s: ARRAY 80 OF SHORTCHAR; d: ARRAY 12 OF SHORTCHAR; i, k, v: INTEGER;
	BEGIN
		v := h.got; i := 0;
		REPEAT d[i] := SHORT(CHR(48 + v MOD 10)); v := v DIV 10; INC(i) UNTIL v = 0;
		s := "got "; k := 4;
		WHILE i > 0 DO DEC(i); s[k] := d[i]; INC(k) END;
		s[k] := 0X;
		IF h.tr # "" THEN
			s[k] := " "; s[k + 1] := "t"; s[k + 2] := "r"; s[k + 3] := "="; INC(k, 4);
			i := 0; WHILE h.tr[i] # 0X DO s[k] := h.tr[i]; INC(k); INC(i) END;
			s[k] := 0X
		END;
		c.ReplyStr(200, "text/plain", s)
	END Serve;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; g: Gen; t: Ticker; n, m: LONGINT; a, b: ARRAY 24 OF CHAR; r: ARRAY 64 OF CHAR; rs: ARRAY 64 OF SHORTCHAR;
	BEGIN
		w := c.w;
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h3")
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/sse") THEN
			c.BeginStream(200, "text/plain", NIL);
			NEW(t); t.c := c; t.n := 0; Services.DoLater(t, Services.Ticks() + 200 * Services.resolution DIV 1000)
		ELSIF c.PathIs("/drain") THEN
			c.ReplyStr(200, "text/plain", "draining");
			IF qs # NIL THEN qs.Drain END
		ELSIF c.PathIs("/zero") & (qs # NIL) THEN		(* счётчики 0-RTT сервера (ADR 0189): «early N pkts M» *)
			qs.Early(n, m);
			Strings.IntToString(n, a); Strings.IntToString(m, b);
			r := "early " + a$ + " pkts " + b$; rs := SHORT(r$); c.ReplyStr(200, "text/plain", rs)
		ELSIF c.PathIs("/hdr") THEN
			c.AddHeader("x-trace", "abcdefgh"); c.ReplyStr(200, "text/plain", "hdr")
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Port (): INTEGER;
		VAR v: LONGINT;
	BEGIN
		v := Os.hook.EnvInt("WEB_PORT");
		IF (v <= 0) OR (v > 65535) THEN v := 18443 END;
		RETURN SHORT(v)
	END Port;

	PROCEDURE Run (early, dgram: INTEGER; retry: BOOLEAN);
		(* сервер на 127.0.0.1:WEB_PORT; early — SetEarlyData, dgram — размер DATAGRAM (0 — без них; меняет контекст ранних
		   данных), retry — проверка адреса; WEB_TLS_MUT — порчи CryptoTLS (биты mutations, проверка тестов ADR 0189) *)
		VAR h: Hd; u: Up; ctx: CryptoTLS.Context; ok: BOOLEAN; port, i: INTEGER; m: LONGINT; ms: ARRAY 24 OF CHAR;
	BEGIN
		Pems;
		m := Os.hook.EnvInt("WEB_TLS_MUT");
		IF m > 0 THEN
			Strings.IntToString(m, ms); Console.WriteStr("Web_devH3Serve: WEB_TLS_MUT " + ms); Console.WriteLn;
			FOR i := 0 TO 30 DO IF ODD(m) THEN INCL(CryptoTLS.mutations, i) END; m := m DIV 2 END
		END;
		ctx := CryptoTLS.NewContext();
		ok := ctx.LoadCertificatePem(cert);
		IF ~ctx.LoadPrivateKeyPem(key) THEN ok := ctx.LoadEcPrivateKeyPem(key) END;
		ctx.SetAlpn("h3");
		ctx.SetTickets(TRUE); ctx.SetEarlyData(early);		(* тикеты с 0-RTT (ADR 0145): GET из ранних данных *)
		(* общий ключ тикетов без хранения: тикет одного запуска годен следующему (ServeNoEarly, ServeDgram; ADR 0189) *)
		ok := ctx.SetTicketKey("Web_devH3Serve test ticket key32", 32);
		srv := WebServer.NewServer(); NEW(h);
		NEW(u); srv.Handle("/up", WebServer.allMethods, FALSE, u);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetLimits(1000, 8192, 16384, 1048576);
		port := Port();
		IF QS.StartExt(srv, ctx, QS.Ip(127, 0, 0, 1), port, dgram, NIL, qs) THEN
			IF retry THEN qs.RequireRetry(TRUE) END;
			Console.WriteStr("Web_devH3Serve: ready"); Console.WriteLn
		ELSE
			Console.WriteStr("Web_devH3Serve: нет сокета"); Console.WriteLn
		END
	END Run;

	PROCEDURE Serve*;
		(** Сервер на 127.0.0.1:WEB_PORT. *)
	BEGIN
		Run(1, 0, FALSE)
	END Serve;

	PROCEDURE ServeRetry*;
		(** То же с проверкой адреса (Retry). *)
	BEGIN
		Run(1, 0, TRUE)
	END ServeRetry;

	PROCEDURE ServePref*;
		(** То же со вторым сокетом 127.0.0.1:WEB_PORT2 — предпочтительный адрес (preferred_address) — и с
			disable_active_migration (ADR 0186). *)
		VAR v: LONGINT;
	BEGIN
		Serve;
		IF qs # NIL THEN
			v := Os.hook.EnvInt("WEB_PORT2"); IF (v < 0) OR (v > 65535) THEN v := 0 END;
			IF qs.Prefer(QS.Ip(127, 0, 0, 1), SHORT(v)) THEN
				qs.DisableMigration;
				Console.WriteStr("Web_devH3Serve: pref"); Console.WriteLn
			ELSE Console.WriteStr("Web_devH3Serve: нет второго сокета"); Console.WriteLn END
		END
	END ServePref;

	PROCEDURE ServeNoEarly*;
		(** Ранние данные выключены: 0-RTT по тикету Serve отвергается, запрос идёт в 1-RTT (ADR 0189). *)
	BEGIN
		Run(0, 0, FALSE)
	END ServeNoEarly;

	PROCEDURE ServeDgram*;
		(** DATAGRAM 1200: контекст ранних данных другой, чем у Serve, — 0-RTT по его тикету отвергается (RFC 9001, 4.6.2). *)
	BEGIN
		Run(1, 1200, FALSE)
	END ServeDgram;

	PROCEDURE Stop*;
	BEGIN
		IF qs # NIL THEN qs.Stop; qs := NIL END
	END Stop;

END Web_devH3Serve.
