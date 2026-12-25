MODULE Web_devH3;
(** HTTP/3 целиком в памяти: клиент WebH3 и сервер (WebServer.Server с обработчиком, Endpoint QUIC, приёмщик WebH3) обмениваются
	датаграммами через проход с условным временем. GET, POST с телом, большой ответ (1 МБ) без потерь и с потерями, несколько
	запросов вместе, 404, HEAD, поток по Source. Потоки (ADR 0139): ответ BeginStream виден клиенту до StreamEnd, тело запроса
	идёт в Handler.Chunk до конца потока (по Content-Length и chunked), динамическая таблица QPACK наполняется. Сертификат и
	ключ тестовые (как у Web_devH2Tls). Заключительные поля запроса доходят до обработчика (при потоковом теле — последним
	пустым Chunk), GOAWAY (Shutdown: начатый запрос доживает, новый отвергнут), приоритеты (поле priority, PRIORITY_UPDATE,
	планировщик WebQuic) — с порчами. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, Q := WebQuic, H3 := WebH3, WebServer, CryptoTLS, UnitAssert;

	CONST
		bigLen = 1000000;
		cliAddr = 7; srvAddr = 9;

	TYPE
		Hd = POINTER TO RECORD (WebServer.Handler) END;
		Gen = POINTER TO RECORD (WebServer.Source) pos: INTEGER END;
		Up = POINTER TO RECORD (WebServer.Handler) END;
		Wrap = POINTER TO RECORD (WebServer.StreamWrap) END;	(* только ради Early: TCP у сервера нет *)
		Guarded = RECORD a: ARRAY 8 OF BYTE; g: ARRAY 600 OF BYTE END;	(* g — память за концом a: ReadBytes не должен её трогать *)

	VAR
		srv: WebServer.Server;
		acc: H3.Acceptor;
		ep: Q.Endpoint; cl: Q.Conn; hs: H3.Session;
		sctx, cctx: CryptoTLS.Context;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		now: LONGINT;
		dg: ARRAY 2048 OF BYTE;
		cnt, dropMod, dropAt: INTEGER;
		held: ARRAY 2048 OF BYTE; heldN: INTEGER; hold: BOOLEAN;	(* hold: следующий датаграм клиента придержать и отдать после очередного — переставить *)
		resp: POINTER TO ARRAY OF BYTE;
		lastGuard: INTEGER;
		sc: WebServer.Conn;			(* поток ответа /sse *)
		upGot: INTEGER;				(* байт тела /up, отданных в Chunk *)
		empties, hellos: INTEGER;		(* пустых вызовов Chunk; вызовов /hello *)
		trChunk, trServe: ARRAY 32 OF SHORTCHAR;	(* поле x-sum, увиденное в пустом Chunk и в Serve *)
		probeS: CommStreams.Stream;	(* поток запроса HTTP/3 (Early) *)
		probing, probeDone, probeTrapped: BOOLEAN; probeN, probes: INTEGER;
		gb: Guarded;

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

	PROCEDURE (w: Wrap) Wrap (s: CommStreams.Stream): CommStreams.Stream;
	BEGIN RETURN s
	END Wrap;

	PROCEDURE ProbeBody (a, b, c: S.ADDRESS);
	BEGIN
		probeDone := FALSE; probeS.ReadBytes(gb.a, 0, 500, probeN); probeDone := TRUE	(* LEN(gb.a) = 8 *)
	END ProbeBody;

	PROCEDURE (w: Wrap) Early (s: CommStreams.Stream): BOOLEAN;
		(* сервер только что прочитал поток запроса s — прочитать из него в короткий массив с большим len:
		   до трапа (после правки) или до первых байт, легших за конец массива (до правки) *)
	BEGIN
		IF probing THEN
			probeS := s; INC(probes);
			Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(ProbeBody)), 0, 0, 0);
			IF ~probeDone THEN probing := FALSE; probeTrapped := TRUE
			ELSIF probeN > 0 THEN probing := FALSE
			END
		END;
		RETURN FALSE
	END Early;

	PROCEDURE (h: Up) BodyLimit (c: WebServer.Conn): INTEGER;
	BEGIN
		RETURN 100000000
	END BodyLimit;

	PROCEDURE (h: Up) Chunk (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
		VAR v: ARRAY 32 OF SHORTCHAR;
	BEGIN
		INC(upGot, end - beg);
		IF beg = end THEN
			INC(empties);
			IF c.RequestTrailer("x-sum", v) THEN trChunk := v$ END
		END
	END Chunk;

	PROCEDURE (h: Up) Serve (c: WebServer.Conn);
		VAR v: ARRAY 32 OF SHORTCHAR;
	BEGIN
		IF c.RequestTrailer("x-sum", v) THEN trServe := v$ END;
		c.ReplyStr(200, "text/plain", "ok")
	END Serve;

	PROCEDURE (h: Hd) Serve (c: WebServer.Conn);
		VAR w: WebServer.Work; g: Gen; first: ARRAY 8 OF BYTE;
	BEGIN
		w := c.w;
		first[0] := ORD("f"); first[1] := ORD("i"); first[2] := ORD("r"); first[3] := ORD("s"); first[4] := ORD("t");
		IF c.PathIs("/hello") THEN INC(hellos); c.ReplyStr(200, "text/plain", "Hello h3")
		ELSIF c.PathIs("/trl") THEN
			IF c.RequestTrailer("x-sum", trServe) THEN c.ReplyStr(200, "text/plain", trServe) ELSE c.ReplyStr(200, "text/plain", "none") END
		ELSIF c.PathIs("/echo") THEN
			IF w.bodyLen = 0 THEN c.ReplyStr(200, "text/plain", "empty")
			ELSE c.ReplyAt(200, "application/octet-stream", w.in^, w.bodyBeg, w.bodyLen) END
		ELSIF c.PathIs("/sse") THEN
			c.BeginStream(200, "text/plain", NIL); sc := c;
			c.StreamWrite(first, 0, 5)
		ELSIF c.PathIs("/hdr") THEN
			c.AddHeader("x-trace", "abcdefgh"); c.ReplyStr(200, "text/plain", "hdr")
		ELSIF c.PathIs("/big") THEN
			NEW(g); g.pos := 0; c.ReplySource(200, "application/octet-stream", bigLen, g)
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Lost (): BOOLEAN;
	BEGIN
		INC(cnt);
		RETURN (dropMod > 0) & (cnt MOD dropMod = dropAt)
	END Lost;

	PROCEDURE Exchange (): BOOLEAN;
		VAR n: INTEGER; to: LONGINT; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		n := cl.Send(dg, now);
		IF n > 0 THEN
			moved := TRUE;
			IF hold & (heldN = 0) THEN S.MOVE(S.ADR(dg[0]), S.ADR(held[0]), n); heldN := n
			ELSIF ~Lost() THEN
				ep.Datagram(dg, 0, n, cliAddr, now);
				IF heldN > 0 THEN ep.Datagram(held, 0, heldN, cliAddr, now); heldN := 0; hold := FALSE END
			END
		END;
		n := ep.Poll(dg, to, now);
		IF n > 0 THEN
			moved := TRUE;
			IF ~Lost() THEN cl.Recv(dg, 0, n, srvAddr, now) END
		END;
		RETURN moved
	END Exchange;

	PROCEDURE Run (id: LONGINT; limitMs: LONGINT): BOOLEAN;
		VAR t0, t1, t: LONGINT; guard, st, n: INTEGER;
	BEGIN
		t0 := now; guard := 0;
		WHILE (guard < 400000) & (now - t0 < limitMs) DO
			INC(guard);
			IF (id >= 0) & hs.Response(id, st, resp^, n) THEN RETURN TRUE END;
			IF Exchange() THEN INC(now)
			ELSE
				acc.Tick;
				t := cl.NextTimer();
				IF ep.Count() > 0 THEN
					t1 := ep.NextTimer();
					IF (t < 0) OR ((t1 >= 0) & (t1 < t)) THEN t := t1 END
				END;
				IF t < 0 THEN lastGuard := -guard; RETURN (id >= 0) & hs.Response(id, st, resp^, n) END;
				IF t > now THEN now := t END;
				cl.OnTimer(now); ep.OnTimer(now)
			END
		END;
		lastGuard := guard;
		RETURN (id >= 0) & hs.Response(id, st, resp^, n)
	END Run;

	PROCEDURE Setup;
		VAR h: Hd; u: Up; ok: BOOLEAN; c: Q.Config;
	BEGIN
		Pems;
		sctx := CryptoTLS.NewContext();
		ok := sctx.LoadCertificatePem(cert);
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetAlpn("h3");
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента");
		cctx.SetAlpn("h3");
		srv := WebServer.NewServer(); NEW(h);
		NEW(u); srv.Handle("/up", WebServer.allMethods, FALSE, u);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		sc := NIL; upGot := 0; empties := 0; hellos := 0; trChunk := ""; trServe := "";
		H3.mutations := {}; Q.mutations := {};
		srv.SetLimits(1000, 8192, 16384, 1048576);
		acc := H3.NewAcceptor(srv);
		Q.DefaultConfig(c);
		ep := Q.NewEndpoint(c, sctx, acc);
		cl := Q.NewClient(c, cctx, "localhost", srvAddr, 1000);
		hs := H3.NewClient(cl);
		NEW(resp, bigLen + 100);
		cnt := 0; dropMod := 0; dropAt := 0; now := 1000; hold := FALSE; heldN := 0
	END Setup;

	PROCEDURE Pat (i: INTEGER): BYTE;
	BEGIN
		RETURN S.VAL(BYTE, SHORT((i * 7 + i DIV 251) MOD 256))
	END Pat;

	PROCEDURE WaitReady (): BOOLEAN;
		(* рукопожатие QUIC закончено и сессия HTTP/3 готова *)
		VAR g: INTEGER; t, t1: LONGINT;
	BEGIN
		g := 0;
		WHILE ~hs.ready & (g < 100000) DO
			INC(g);
			IF Exchange() THEN INC(now)
			ELSE
				t := cl.NextTimer();
				IF ep.Count() > 0 THEN
					t1 := ep.NextTimer();
					IF (t < 0) OR ((t1 >= 0) & (t1 < t)) THEN t := t1 END
				END;
				IF t < 0 THEN RETURN FALSE END;
				IF t > now THEN now := t END;
				cl.OnTimer(now); ep.OnTimer(now)
			END
		END;
		RETURN hs.ready
	END WaitReady;

	PROCEDURE Get (IN path: ARRAY OF SHORTCHAR; OUT id: LONGINT): BOOLEAN;
		VAR none: ARRAY 1 OF BYTE; ok: BOOLEAN;
	BEGIN
		id := -1;
		IF ~WaitReady() THEN RETURN FALSE END;
		ok := hs.Request("GET", path, "localhost", none, 0, id);
		RETURN ok
	END Get;

	PROCEDURE TestGetHello*;
		VAR id: LONGINT; st, n: INTEGER;
	BEGIN
		Setup;
		UnitAssert.True(Get("/hello", id), "запрос открыт");
		UnitAssert.True(Run(id, 10000), "ответ получен");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(8, n, "длина тела");
		UnitAssert.EqualInt(72, resp[0], "тело: H");
		UnitAssert.EqualInt(1, acc.Count(), "сессия на сервере")
	END TestGetHello;

	PROCEDURE TestNotFound*;
		VAR id: LONGINT; st, n: INTEGER;
	BEGIN
		Setup;
		UnitAssert.True(Get("/nothing", id), "запрос открыт");
		UnitAssert.True(Run(id, 10000), "ответ получен");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(404, st, "код");
		UnitAssert.EqualInt(4, n, "длина тела")
	END TestNotFound;

	PROCEDURE PostEcho (len: INTEGER);
		VAR id: LONGINT; st, n, i: INTEGER; d: POINTER TO ARRAY OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup;
		NEW(d, len);
		FOR i := 0 TO len - 1 DO d[i] := Pat(i) END;
		UnitAssert.True(WaitReady(), "рукопожатие");
		ok := hs.Request("POST", "/echo", "localhost", d^, len, id);
		UnitAssert.True(ok, "запрос открыт");
		UnitAssert.True(Run(id, 600000), "ответ получен");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(len, n, "длина эха");
		i := 0; WHILE (i < len) & (resp[i] = Pat(i)) DO INC(i) END;
		UnitAssert.EqualInt(len, i, "содержимое эха")
	END PostEcho;

	PROCEDURE TestPipeReadRange*;
		(* Pipe.ReadBytes(x, beg, len): 0 <= beg, 0 <= len <= LEN(x) - beg, иначе трап 20, а не запись за концом массива *)
		VAR id: LONGINT; i, k: INTEGER; d: POINTER TO ARRAY OF BYTE; ok: BOOLEAN; w: Wrap;
	BEGIN
		Setup;
		NEW(w); srv.SetWrap(w);
		probeS := NIL; probing := FALSE; probeTrapped := FALSE; probes := 0;
		FOR i := 0 TO LEN(gb.g) - 1 DO gb.g[i] := 0 END;
		NEW(d, 50000);
		FOR i := 0 TO LEN(d) - 1 DO d[i] := 55H END;
		UnitAssert.True(WaitReady(), "рукопожатие");
		probing := TRUE;
		ok := hs.Request("POST", "/echo", "localhost", d^, LEN(d), id);
		UnitAssert.True(ok, "запрос открыт");
		ok := Run(-1, 5000);
		UnitAssert.True(probes > 0, "поток запроса прочитан");
		UnitAssert.True(probeTrapped, "len > LEN(x) - beg — трап, а не запись за концом массива");
		k := 0; FOR i := 0 TO LEN(gb.g) - 1 DO IF gb.g[i] # 0 THEN INC(k) END END;
		UnitAssert.EqualInt(0, k, "байт за концом массива изменено")
	END TestPipeReadRange;

	PROCEDURE TestPostEcho*;
	BEGIN
		PostEcho(50000)
	END TestPostEcho;

	PROCEDURE TestPostEmpty*;
		VAR id: LONGINT; st, n: INTEGER; d: ARRAY 1 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		ok := hs.Request("POST", "/echo", "localhost", d, 0, id);
		UnitAssert.True(Run(id, 10000), "ответ получен");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(5, n, "empty")
	END TestPostEmpty;

	PROCEDURE Big (loss, at: INTEGER);
		VAR id: LONGINT; st, n, i: INTEGER;
	BEGIN
		Setup;
		dropMod := loss; dropAt := at;
		UnitAssert.True(Get("/big", id), "запрос открыт");
		IF ~Run(id, 1200000) THEN UnitAssert.EqualInt(lastGuard, 0, "Run не закончил: guard (минус — нет таймеров)"); RETURN END;
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(bigLen, n, "длина"); IF n # bigLen THEN RETURN END;
		i := 0; WHILE (i < bigLen) & (resp[i] MOD 256 = i MOD 251) DO INC(i) END;
		IF i < bigLen THEN UnitAssert.EqualInt(i * 100000000 + (resp[i] MOD 256) * 1000000 + (resp[i + 1] MOD 256) * 1000 + resp[i + 2] MOD 256, 0, "расхождение: индекс, три байта") ELSE UnitAssert.EqualInt(bigLen, i, "содержимое") END
	END Big;


	PROCEDURE TestBig*;
	BEGIN
		Big(0, 0)
	END TestBig;

	PROCEDURE TestBigWithLoss*;
	BEGIN
		Big(11, 4)
	END TestBigWithLoss;

	PROCEDURE TestHead*;
		VAR id: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		ok := hs.Request("HEAD", "/hello", "localhost", none, 0, id);
		UnitAssert.True(ok, "запрос открыт");
		UnitAssert.True(Run(id, 10000), "ответ получен");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(0, n, "тела нет")
	END TestHead;

	PROCEDURE TestParallel*;
		VAR ids: ARRAY 6 OF LONGINT; i, st, n, k: INTEGER; none: ARRAY 1 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		FOR i := 0 TO 5 DO
			IF i MOD 2 = 0 THEN ok := hs.Request("GET", "/hello", "localhost", none, 0, ids[i])
			ELSE ok := hs.Request("GET", "/nothing", "localhost", none, 0, ids[i]) END;
			UnitAssert.True(ok, "поток открыт")
		END;
		UnitAssert.True(Run(ids[5], 10000), "последний ответ");
		FOR i := 0 TO 5 DO
			UnitAssert.True(hs.Response(ids[i], st, resp^, n), "ответ");
			IF i MOD 2 = 0 THEN k := 200 ELSE k := 404 END;
			UnitAssert.EqualInt(k, st, "код")
		END;
		UnitAssert.EqualInt(6, acc.Count() * 6, "сессия одна")
	END TestParallel;


	PROCEDURE RunPartial (id: LONGINT; want: INTEGER; limitMs: LONGINT): BOOLEAN;
		(* до want байт тела (ответ не кончен) *)
		VAR t0, t, t1: LONGINT; guard, st, n: INTEGER;
	BEGIN
		t0 := now; guard := 0;
		WHILE (guard < 400000) & (now - t0 < limitMs) DO
			INC(guard);
			IF hs.Partial(id, st, resp^, n) & (n >= want) THEN RETURN TRUE END;
			IF Exchange() THEN INC(now)
			ELSE
				acc.Tick;
				t := cl.NextTimer();
				IF ep.Count() > 0 THEN
					t1 := ep.NextTimer();
					IF (t < 0) OR ((t1 >= 0) & (t1 < t)) THEN t := t1 END
				END;
				IF t < 0 THEN RETURN FALSE END;
				IF t > now THEN now := t END;
				cl.OnTimer(now); ep.OnTimer(now)
			END
		END;
		RETURN FALSE
	END RunPartial;

	PROCEDURE TestStreamResponse*;
		(* ответ потоком: первый кусок дошёл, пока обработчик не закончил *)
		VAR id: LONGINT; st, n: INTEGER; more: ARRAY 8 OF BYTE;
	BEGIN
		Setup;
		UnitAssert.True(Get("/sse", id), "запрос открыт");
		UnitAssert.True(RunPartial(id, 5, 10000), "первый кусок до конца ответа");
		UnitAssert.True(hs.Partial(id, st, resp^, n), "заголовки");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(ORD("f"), resp[0], "f");
		UnitAssert.True(~(hs.Response(id, st, resp^, n)), "ответ ещё не кончен");
		UnitAssert.True(sc # NIL, "поток обработчика");
		more[0] := ORD("!"); more[1] := ORD("!");
		sc.StreamWrite(more, 0, 2); sc.StreamEnd;
		UnitAssert.True(Run(id, 10000), "конец ответа");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(7, n, "first!!");
		UnitAssert.EqualInt(ORD("!"), resp[6], "последний байт")
	END TestStreamResponse;

	PROCEDURE Drain;
		(* обмен без хода часов к таймерам (простой соединения не наступает) *)
		VAR g, idle: INTEGER;
	BEGIN
		g := 0; idle := 0;
		WHILE (idle < 3) & (g < 100000) DO
			INC(g);
			IF Exchange() THEN INC(now); idle := 0 ELSE acc.Tick; INC(idle) END
		END
	END Drain;

	PROCEDURE StreamUp (cl: INTEGER);
		VAR id: LONGINT; st, n, i: INTEGER; d: POINTER TO ARRAY OF BYTE;
	BEGIN
		Setup;
		NEW(d, 30000);
		FOR i := 0 TO 29999 DO d[i] := Pat(i) END;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/up", "localhost", cl, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d^, 0, 10000, FALSE), "первая часть");
		Drain;
		UnitAssert.True(~hs.Response(id, st, resp^, n), "ответа нет, пока тело не кончилось");
		UnitAssert.EqualInt(10000, upGot, "первая часть уже в обработчике");
		UnitAssert.True(hs.Send(id, d^, 10000, 20000, TRUE), "остаток");
		UnitAssert.True(Run(id, 10000), "ответ");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(30000, upGot, "всё тело");
		UnitAssert.EqualInt(0, empties, "без заключительных полей пустого Chunk нет")
	END StreamUp;

	PROCEDURE TestStreamRequest*;
	BEGIN
		StreamUp(30000)
	END TestStreamRequest;

	PROCEDURE TestStreamRequestChunked*;
	BEGIN
		StreamUp(-1)
	END TestStreamRequestChunked;

	PROCEDURE TestFramesFillBuffer*;
		(* кадры заполняют приёмный буфер запроса ровно до конца (inPos = LEN(inb)): сдвиг остатка не должен трогать inb[LEN] *)
		VAR id: LONGINT; i, k: INTEGER; d: ARRAY 1100 OF BYTE;
	BEGIN
		FOR i := 0 TO LEN(d) - 1 DO d[i] := Pat(i) END;
		FOR k := 960 TO 1023 DO
			Setup;
			UnitAssert.True(WaitReady(), "рукопожатие");
			UnitAssert.True(hs.Open("POST", "/up", "localhost", -1, id), "поток открыт");
			hold := TRUE;		(* первый пакет запроса придержан: сервер читает оба пакета разом *)
			UnitAssert.True(hs.Send(id, d, 0, k, FALSE), "часть");
			Drain;
			UnitAssert.EqualInt(k, upGot, "часть в обработчике")
		END
	END TestFramesFillBuffer;

	PROCEDURE TestStreamRequestBig*;
		(* 1 МБ потоком: чтение потока QUIC останавливается выше streamHigh и продолжается, когда обработчик разобрал принятое *)
		VAR id: LONGINT; st, n, i: INTEGER; d: POINTER TO ARRAY OF BYTE;
	BEGIN
		Setup;
		NEW(d, bigLen);
		FOR i := 0 TO bigLen - 1 DO d[i] := Pat(i) END;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/up", "localhost", bigLen, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d^, 0, bigLen, TRUE), "тело");
		UnitAssert.True(Run(id, 600000), "ответ");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(bigLen, upGot, "всё тело")
	END TestStreamRequestBig;

	PROCEDURE TestStreamRequestTooLong*;
		(* тело длиннее Content-Length: H3_MESSAGE_ERROR сразу, не дожидаясь конца потока; ответа нет (обработчику хватило бы 50 байт) *)
		VAR id: LONGINT; d: ARRAY 100 OF BYTE; st, n: INTEGER;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/up", "localhost", 50, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d, 0, 100, FALSE), "тело 100 при длине 50, поток не закончен");
		Drain;
		UnitAssert.True(~hs.Response(id, st, resp^, n), "ответа нет");
		UnitAssert.True(upGot <= 50, "лишнее не отдано обработчику")
	END TestStreamRequestTooLong;

	PROCEDURE TestQpackDynamic*;
		(* второй ответ с тем же полем берёт его из динамической таблицы *)
		VAR id: LONGINT; st, n, ins: INTEGER;
	BEGIN
		Setup;
		UnitAssert.True(Get("/hdr", id), "запрос 1");
		UnitAssert.True(Run(id, 10000), "ответ 1");
		ins := hs.PeerInserted();
		UnitAssert.True(ins > 0, "сервер вставил поля в таблицу клиента");
		UnitAssert.True(Get("/hdr", id), "запрос 2");
		UnitAssert.True(Run(id, 10000), "ответ 2");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(200, st, "код");
		UnitAssert.EqualInt(ins, hs.PeerInserted(), "повторных вставок нет");
		UnitAssert.EqualInt(3, n, "тело")
	END TestQpackDynamic;

	(* --- заключительные поля запроса (ADR 0168 для HTTP/3) --- *)

	PROCEDURE TrStream (cl: INTEGER; m: SET): BOOLEAN;
		(* POST /up потоком: 10 байт, затем поле x-sum отдельным HEADERS с концом потока; поле видно в одном пустом Chunk *)
		VAR id: LONGINT; st, n: INTEGER; d: ARRAY 10 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup; H3.mutations := m;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/up", "localhost", cl, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d, 0, 10, FALSE), "тело");
		Drain;
		UnitAssert.True(hs.Trailer(id, "x-sum", "abc"), "поле послано");
		ok := Run(id, 10000) & hs.Response(id, st, resp^, n) & (st = 200);
		UnitAssert.EqualInt(10, upGot, "тело в обработчике");
		RETURN ok & (empties = 1) & (trChunk = "abc") & (trServe = "abc")
	END TrStream;

	PROCEDURE TestTrailersStream*;
	BEGIN
		UnitAssert.True(TrStream(10, {}), "Content-Length: поле в пустом Chunk и в Serve")
	END TestTrailersStream;

	PROCEDURE TestTrailersChunked*;
	BEGIN
		UnitAssert.True(TrStream(-1, {}), "без длины: поле в пустом Chunk и в Serve")
	END TestTrailersChunked;

	PROCEDURE TestTrailersBuffered*;
		(* тело копится: поле видно в Serve *)
		VAR id: LONGINT; st, n: INTEGER; d: ARRAY 5 OF BYTE;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/trl", "localhost", 5, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d, 0, 5, FALSE), "тело");
		UnitAssert.True(hs.Trailer(id, "x-sum", "xyz"), "поле");
		UnitAssert.True(Run(id, 10000), "ответ");
		UnitAssert.True(hs.Response(id, st, resp^, n), "ответ");
		UnitAssert.EqualInt(3, n, "длина");
		UnitAssert.EqualInt(ORD("x"), resp[0], "поле в Serve")
	END TestTrailersBuffered;

	PROCEDURE TestTrailerBad*;
		(* псевдозаголовок в заключительных полях: H3_MESSAGE_ERROR, обработчик не зовётся *)
		VAR id: LONGINT; st, n: INTEGER; d: ARRAY 5 OF BYTE;
	BEGIN
		Setup;
		UnitAssert.True(WaitReady(), "рукопожатие");
		UnitAssert.True(hs.Open("POST", "/up", "localhost", 5, id), "поток открыт");
		UnitAssert.True(hs.Send(id, d, 0, 5, FALSE), "тело");
		UnitAssert.True(hs.Trailer(id, ":path", "/x"), "поле");
		Drain;
		UnitAssert.True(~hs.Response(id, st, resp^, n), "ответа нет");
		UnitAssert.True(trServe = "", "Serve не звался")
	END TestTrailerBad;

	PROCEDURE TestMutTrailers*;
	BEGIN
		UnitAssert.True(~TrStream(10, {H3.mutNoTrailers}), "порча mutNoTrailers видна")
	END TestMutTrailers;

	PROCEDURE TestMutHold*;
	BEGIN
		UnitAssert.True(~TrStream(10, {H3.mutNoHold}), "порча mutNoHold видна")
	END TestMutHold;

	(* --- GOAWAY --- *)

	PROCEDURE Goaway (m: SET): BOOLEAN;
		(* идёт /sse; второй запрос послан, но сервер его ещё не видел; Shutdown: GOAWAY 4, второй отвергнут, /sse доживает,
		   потом соединение закрывается *)
		VAR id0, id1: LONGINT; st, n, g: INTEGER; none: ARRAY 1 OF BYTE; more: ARRAY 2 OF BYTE; ok: BOOLEAN;
	BEGIN
		Setup; H3.mutations := m;
		UnitAssert.True(Get("/sse", id0), "поток /sse");
		UnitAssert.True(RunPartial(id0, 5, 10000), "первый кусок");
		UnitAssert.True(hs.Request("GET", "/hello", "localhost", none, 0, id1), "второй запрос");
		UnitAssert.EqualInt(1, acc.Count(), "сессия");
		acc.Shutdown;
		Drain;
		UnitAssert.EqualInt(4, SHORT(hs.goaway), "GOAWAY с номером второго запроса");
		UnitAssert.True(~hs.Request("GET", "/hello", "localhost", none, 0, id1), "после GOAWAY клиент не начинает запросов");
		ok := (hellos = 0) & ~hs.Response(4, st, resp^, n);
		UnitAssert.True(cl.IsOpen(), "соединение живо, пока /sse идёт");
		more[0] := ORD("!"); more[1] := ORD("!");
		sc.StreamWrite(more, 0, 2); sc.StreamEnd;
		acc.Tick;		(* конец ответа принят в поток QUIC, запросов нет: закрытие ждёт подтверждения отправленного *)
		UnitAssert.True(Run(id0, 10000), "начатый ответ дожил");
		UnitAssert.True(hs.Response(id0, st, resp^, n) & (n = 7), "first!!");
		g := 0; WHILE cl.IsOpen() & (g < 50) DO Drain; acc.Tick; INC(g) END;
		UnitAssert.True(~cl.IsOpen(), "соединение закрыто после последнего ответа");
		UnitAssert.EqualInt(H3.eNoError, SHORT(cl.CloseCode()), "H3_NO_ERROR");
		RETURN ok
	END Goaway;

	PROCEDURE TestGoaway*;
	BEGIN
		UnitAssert.True(Goaway({}), "запрос после GOAWAY не обработан")
	END TestGoaway;

	PROCEDURE TestMutReject*;
	BEGIN
		UnitAssert.True(~Goaway({H3.mutNoReject}), "порча mutNoReject видна")
	END TestMutReject;

	(* --- приоритеты (RFC 9218) --- *)

	PROCEDURE Race (IN pa, pb: ARRAY OF SHORTCHAR; IN upd: ARRAY OF SHORTCHAR; m: SET; mq: SET; waitA: BOOLEAN): INTEGER;
		(* два /big: a с полем priority pa, b с pb (пусто — без поля); upd — PRIORITY_UPDATE для b сразу после запроса. Итог —
		   сколько байт тела a пришло к концу ответа b (waitA — наоборот: b к концу a) *)
		VAR a, b, t: LONGINT; st, n: INTEGER; none: ARRAY 1 OF BYTE;
	BEGIN
		Setup; H3.mutations := m; Q.mutations := mq;
		UnitAssert.True(WaitReady(), "рукопожатие");
		IF pa # "" THEN hs.Header("priority", pa) END;
		UnitAssert.True(hs.Request("GET", "/big", "localhost", none, 0, a), "запрос a");
		IF pb # "" THEN hs.Header("priority", pb) END;
		UnitAssert.True(hs.Request("GET", "/big", "localhost", none, 0, b), "запрос b");
		IF upd # "" THEN UnitAssert.True(hs.PriorityUpdate(b, upd), "PRIORITY_UPDATE") END;
		IF waitA THEN t := a; a := b; b := t END;
		UnitAssert.True(Run(b, 1200000), "ответ b");
		UnitAssert.True(hs.Response(b, st, resp^, n) & (n = bigLen), "b целиком");
		IF ~hs.Partial(a, st, resp^, n) THEN n := 0 END;
		RETURN n
	END Race;

	PROCEDURE TestPriority*;
		(* a — u=7, b — u=0: b идёт первым, a почти стоит *)
		VAR n: INTEGER;
	BEGIN
		n := Race("u=7", "u=0", "", {}, {}, FALSE);
		UnitAssert.True(n < bigLen DIV 4, "менее срочный ждёт")
	END TestPriority;

	PROCEDURE TestPriorityUpdate*;
		(* a — по умолчанию (u=3), b — u=5, затем PRIORITY_UPDATE b: u=0 *)
		VAR n: INTEGER;
	BEGIN
		n := Race("", "u=5", "u=0", {}, {}, FALSE);
		UnitAssert.True(n < bigLen DIV 4, "обновлённый b идёт первым")
	END TestPriorityUpdate;

	PROCEDURE TestPriorityIncremental*;
		(* оба u=3, i: делят отправку по кругу — к концу a у b тоже много *)
		VAR n: INTEGER;
	BEGIN
		n := Race("u=3, i", "u=3, i", "", {}, {}, TRUE);
		UnitAssert.True(n > bigLen DIV 2, "инкрементальные по кругу: у b к концу a много")
	END TestPriorityIncremental;

	PROCEDURE TestPrioritySequential*;
		(* оба u=3 без i: по одному в порядке номеров — к концу a у b мало *)
	BEGIN
		UnitAssert.True(Race("", "", "", {}, {}, TRUE) < bigLen DIV 4, "неинкрементальные одной срочности — по очереди: у b к концу a мало")
	END TestPrioritySequential;

	PROCEDURE TestMutPriority*;
	BEGIN
		UnitAssert.True(Race("u=7", "u=0", "", {H3.mutNoPriority}, {}, FALSE) >= bigLen DIV 4, "порча mutNoPriority видна")
	END TestMutPriority;

	PROCEDURE TestMutPrioUpdate*;
	BEGIN
		UnitAssert.True(Race("", "u=5", "u=0", {H3.mutNoPrioUpdate}, {}, FALSE) >= bigLen DIV 4, "порча mutNoPrioUpdate видна")
	END TestMutPrioUpdate;

	PROCEDURE TestMutTurn*;
	BEGIN
		UnitAssert.True(Race("u=7", "u=0", "", {}, {Q.mutNoTurn}, FALSE) >= bigLen DIV 4, "порча WebQuic.mutNoTurn видна")
	END TestMutTurn;

BEGIN
END Web_devH3.
