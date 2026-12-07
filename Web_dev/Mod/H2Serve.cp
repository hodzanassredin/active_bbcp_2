MODULE Web_devH2Serve;
(** Сервер HTTPS с HTTP/2 для curl: порт WEB_PORT (по умолчанию 18443); tools/test-web-h2.sh. Только Linux. *)

	IMPORT S := SYSTEM, WebServer, WebH2, WebWs, WebWsServer, Web_devH2Tls, Libc := LinLibc, Console;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;

	VAR srv: WebServer.Server;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2") ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE Start (plain: BOOLEAN);
		VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER;
	BEGIN
		IF plain THEN srv := Web_devH2Tls.NewPlain() ELSE srv := Web_devH2Tls.NewServer() END;
		name := "WEB_PORT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		addr := "18443";
		IF p # NIL THEN
			i := 0; WHILE (i < LEN(addr) - 1) & (p[i] # 0X) DO addr[i] := p[i]; INC(i) END; addr[i] := 0X
		END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devH2Serve: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devH2Serve: нет listener"); Console.WriteLn END
	END Start;

	PROCEDURE Serve*;
	BEGIN
		Start(FALSE)
	END Serve;

	PROCEDURE ServeClear*;
		(** Сервер h2c без TLS (WEB_PORT). *)
	BEGIN
		Start(TRUE)
	END ServeClear;

	PROCEDURE ServeWs*;
		(** Сервер h2c без TLS: /hello и эхо WebSocket на /ws (RFC 8441 по h2, RFC 6455 по HTTP/1.1) для nghttp2 (WEB_PORT). *)
		VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER; h: Hello; l: Echo; ep: WebWsServer.Endpoint;
	BEGIN
		srv := WebServer.NewServer(); NEW(h); NEW(l);
		ep := WebWsServer.NewEndpoint(l);
		name := "WS_DEFLATE";		(* уровень сжатия permessage-deflate; без переменной — выключено *)
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		IF (p # NIL) & (p[0] >= "1") & (p[0] <= "9") THEN ep.SetDeflate(ORD(p[0]) - 48, 64, TRUE) END;
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.Handle("/ws", {1}, TRUE, ep);
		srv.SetLimits(1000, 8192, 16384, 1048576);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, TRUE, TRUE);
		name := "WEB_PORT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		addr := "18443";
		IF p # NIL THEN
			i := 0; WHILE (i < LEN(addr) - 1) & (p[i] # 0X) DO addr[i] := p[i]; INC(i) END; addr[i] := 0X
		END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devH2Serve: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devH2Serve: нет listener"); Console.WriteLn END
	END ServeWs;

END Web_devH2Serve.
