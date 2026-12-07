MODULE Web_devWsEcho;
(** Эхо-сервер WebSocket для внешних проверок (Autobahn|Testsuite, websocat, замер простаивающих
	соединений). С WEB_TLS_CERT и WEB_TLS_KEY — wss:// (WebTls). Порт — WEB_PORT (по умолчанию 19001), предел сообщения — WS_MAX (по умолчанию 64 МиБ).
	Сжатие permessage-deflate (ADR 0131): WS_DEFLATE — уровень 1..9 (0 — выключено), WS_DEFLATE_MIN — наименьшая длина сжимаемого
	сообщения (по умолчанию 64), WS_TAKEOVER=0 — без переноса окна сервера, WS_DEFLATE_BITS — окно сервера (8..15).
	Запуск: tools/web-bench/ws-autobahn.sh, tools/test-web-ws-deflate.sh. *)

	IMPORT S := SYSTEM, WebServer, WebWsServer, WebTls, CryptoTLS, Libc := LinLibc, Console, Strings;

	TYPE
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		opened, closed, msgs: INTEGER;

	PROCEDURE (l: Echo) Open (ws: WebWsServer.Ws);
	BEGIN INC(opened)
	END Open;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN INC(msgs); ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Echo) Closed (ws: WebWsServer.Ws);
	BEGIN INC(closed)
	END Closed;

	PROCEDURE Env (IN name: ARRAY OF SHORTCHAR; def: INTEGER): INTEGER;
		VAR p: Libc.PtrSTR; n: ARRAY 16 OF SHORTCHAR; v: ARRAY 16 OF CHAR; i, r, res: INTEGER;
	BEGIN
		n := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(n)));
		IF p = NIL THEN RETURN def END;
		i := 0; WHILE (i < 15) & (p[i] # 0X) DO v[i] := p[i]; INC(i) END;
		v[i] := 0X;
		Strings.StringToInt(v, r, res);
		IF res # 0 THEN RETURN def END;
		RETURN r
	END Env;

	PROCEDURE EnvS (IN n: ARRAY OF SHORTCHAR; OUT v: ARRAY OF CHAR);
		VAR nm: ARRAY 32 OF SHORTCHAR; e: Libc.PtrSTR; i: INTEGER;
	BEGIN
		nm := n$; v[0] := 0X;
		e := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(nm)));
		IF e # NIL THEN
			i := 0; WHILE (i < LEN(v) - 1) & (e[i] # 0X) DO v[i] := e[i]; INC(i) END; v[i] := 0X
		END
	END EnvS;

	PROCEDURE Serve*;
		VAR addr: ARRAY 16 OF CHAR; e: Echo; cert, key: ARRAY 256 OF CHAR; ctx: CryptoTLS.Context; ok: BOOLEAN;
	BEGIN
		EnvS("WEB_TLS_CERT", cert); EnvS("WEB_TLS_KEY", key);
		srv := WebServer.NewServer();
		NEW(e); ep := WebWsServer.NewEndpoint(e);
		ep.maxMsg := Env("WS_MAX", 67108864);
		ep.pingMs := Env("WS_PING", 30000);
		ep.SetDeflate(Env("WS_DEFLATE", 0), Env("WS_DEFLATE_MIN", 64), Env("WS_TAKEOVER", 1) # 0);
		ep.SetDeflateWindow(Env("WS_DEFLATE_BITS", 15));
		srv.Handle("/", WebServer.allMethods, FALSE, ep);
		srv.SetLimits(1100000, 8192, 16384, 1048576);
		IF cert[0] # 0X THEN
			ctx := CryptoTLS.NewContext();
			ok := ctx.LoadCertificateFile(cert);
			IF ~ctx.LoadPrivateKeyFile(key) THEN ok := ctx.LoadEcPrivateKeyFile(key) END;
			srv.SetWrap(WebTls.NewWrapper(ctx))
		END;
		srv.SetTimeouts(Env("WS_IDLE", 60000), Env("WS_IO", 120000));	(* медленный читатель Autobahn на 16 МиБ *)
		Strings.IntToString(Env("WEB_PORT", 19001), addr);
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devWsEcho: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devWsEcho: нет listener"); Console.WriteLn END
	END Serve;

	PROCEDURE Stats*;
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(opened, s); Console.WriteStr("opened="); Console.WriteStr(s);
		Strings.IntToString(closed, s); Console.WriteStr(" closed="); Console.WriteStr(s);
		Strings.IntToString(msgs, s); Console.WriteStr(" messages="); Console.WriteStr(s);
		Console.WriteLn
	END Stats;

END Web_devWsEcho.
