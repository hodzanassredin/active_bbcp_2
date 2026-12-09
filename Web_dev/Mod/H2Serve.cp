MODULE Web_devH2Serve;
(** Сервер HTTPS с HTTP/2 для curl: порт WEB_PORT (по умолчанию 18443); tools/test-web-h2.sh. Только Linux. *)

	IMPORT S := SYSTEM, Strings, WebHttp, WebMultipart, WebServer, WebUpload, WebH2, WebWs, WebWsServer, WebConnect, Web_devH2Tls,
		Libc := LinLibc, Console;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Echo = POINTER TO RECORD (WebWsServer.Listener) END;
		(* потоковое тело (ADR 0133): байты и контрольная сумма принятого, один запрос за раз *)
		Raw = POINTER TO RECORD (WebServer.Handler) END;
		Sum = POINTER TO RECORD (WebUpload.Receiver) END;
		Local = POINTER TO RECORD (WebConnect.Policy) END;	(* прокси CONNECT только к 127.0.0.1 (ADR 0184) *)

	VAR
		srv: WebServer.Server;
		bytes: LONGINT;
		sum: LONGINT;
		parts: INTEGER;
		inFile: BOOLEAN;
		tail: ARRAY 32 OF SHORTCHAR;	(* X-Sum из заключительных полей, увиденное в Chunk *)

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN
		IF c.PathIs("/hello") THEN c.ReplyStr(200, "text/plain", "Hello h2") ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE Add (VAR r: ARRAY OF SHORTCHAR; n: LONGINT);
		(* дописать число *)
		VAR d: ARRAY 24 OF CHAR; i, k: INTEGER;
	BEGIN
		Strings.IntToString(SHORT(n), d);
		k := LEN(r$);
		FOR i := 0 TO LEN(d$) - 1 DO r[k + i] := SHORT(d[i]) END;
		r[k + LEN(d$)] := 0X
	END Add;

	PROCEDURE Reply (c: WebServer.Conn);
		(* «bytes=N sum=S»: S — сумма байт по модулю 1000000007 *)
		VAR r: ARRAY 128 OF SHORTCHAR;
	BEGIN
		r := "bytes="; Add(r, bytes MOD 2000000000);
		r := r + " sum="; Add(r, sum MOD 1000000007);
		IF tail # "" THEN r := r + " tail=" + tail END;
		c.ReplyStr(200, "text/plain", r)
	END Reply;

	PROCEDURE (h: Raw) BodyLimit (c: WebServer.Conn): INTEGER;
	BEGIN
		bytes := 0; sum := 0; parts := 0; tail := "";
		RETURN 1000000000
	END BodyLimit;

	PROCEDURE (h: Raw) Chunk (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
		VAR i: INTEGER;
	BEGIN
		INC(bytes, end - beg);
		FOR i := beg TO end - 1 DO INC(sum, x[i] MOD 256) END;
		IF (beg = end) & c.RequestTrailer("x-sum", tail) THEN END	(* заключительные поля — пустым вызовом (ADR 0168) *)
	END Chunk;

	PROCEDURE (h: Raw) Serve (c: WebServer.Conn);
	BEGIN
		IF c.Streamed() THEN Reply(c) ELSE c.ReplyStr(200, "text/plain", "whole body") END
	END Serve;

	PROCEDURE (r: Sum) Begin (IN p: WebMultipart.Parser): BOOLEAN;
	BEGIN
		inFile := p.isFile;
		IF p.isFile THEN bytes := 0; sum := 0 END;
		INC(parts);
		RETURN TRUE
	END Begin;

	PROCEDURE (r: Sum) Data (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF inFile THEN
			INC(bytes, end - beg);
			FOR i := beg TO end - 1 DO INC(sum, x[i] MOD 256) END
		END;
		RETURN TRUE
	END Data;

	PROCEDURE (r: Sum) End (): BOOLEAN;
	BEGIN
		RETURN TRUE
	END End;

	PROCEDURE (r: Sum) Done (c: WebServer.Conn);
	BEGIN
		Reply(c)
	END Done;

	PROCEDURE (l: Echo) Message (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
	BEGIN ws.SendBytes(data, beg, len, binary)
	END Message;

	PROCEDURE (l: Local) Allow (c: WebServer.Conn; IN host: ARRAY OF SHORTCHAR; port: INTEGER): BOOLEAN;
	BEGIN
		RETURN host = "127.0.0.1"
	END Allow;

	PROCEDURE Start (plain: BOOLEAN);
		VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER; l: Local;
	BEGIN
		IF plain THEN srv := Web_devH2Tls.NewPlain() ELSE srv := Web_devH2Tls.NewServer() END;
		name := "WEB_CONNECT";		(* задано — обычный CONNECT к 127.0.0.1 (прокси для curl -p -x) *)
		IF Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name))) # NIL THEN NEW(l); srv.SetConnect(WebConnect.New(l)) END;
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

	PROCEDURE ServeUp*;
			(** Сервер h2c без TLS: потоковая загрузка (предел тела сервера 64 КиБ): /up — multipart через WebUpload, /raw — тело как
				есть (POST и PUT); ответ «bytes=N sum=S» — для curl и h2load (tools/test-web-h2.sh, ADR 0133). WEB_PORT. *)
			VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER; h: Hello; r: Raw; v: Sum;
		BEGIN
			srv := WebServer.NewServer(); NEW(h); NEW(r); NEW(v);
			srv.Handle("/", WebServer.allMethods, FALSE, h);
			srv.Handle("/raw", {WebHttp.mPost, WebHttp.mPut}, TRUE, r);
			srv.Handle("/up", {WebHttp.mPost}, TRUE, WebUpload.NewHandler(v, 1000000000, 1000000000, 4096, 8));
			srv.SetLimits(1000, 8192, 16384, 65536);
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
		END ServeUp;
	
END Web_devH2Serve.
