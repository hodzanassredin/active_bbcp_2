MODULE Web_devWsEcho;
(** Эхо-сервер WebSocket для внешних проверок (Autobahn|Testsuite, websocat, замер простаивающих
	соединений). Порт — WEB_PORT (по умолчанию 19001), предел сообщения — WS_MAX (по умолчанию 64 МиБ).
	Запуск: tools/web-bench/ws-autobahn.sh. *)

	IMPORT S := SYSTEM, WebServer, WebWsServer, Libc := LinLibc, Console, Strings;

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

	PROCEDURE Serve*;
		VAR addr: ARRAY 16 OF CHAR; e: Echo;
	BEGIN
		srv := WebServer.NewServer();
		NEW(e); ep := WebWsServer.NewEndpoint(e);
		ep.maxMsg := Env("WS_MAX", 67108864);
		ep.pingMs := Env("WS_PING", 30000);
		srv.Handle("/", WebServer.allMethods, FALSE, ep);
		srv.SetLimits(1100000, 8192, 16384, 1048576);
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
