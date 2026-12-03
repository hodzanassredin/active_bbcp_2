MODULE Web_devBenchChain;
(** Замер WebChain против голого WebServer: те же ответы (JSON, Reply, один Body), но
	/json и /users/{id:i} идут через таблицу маршрутов и цепочку (WebChain), а /bare/json и
	/bare/users/N — обычными WebServer.Handle и ручным разбором id. Порт — WEB_PORT (18080).
	Запуск: tools/web-bench/chain.sh. *)

	IMPORT S := SYSTEM, WebHttp, WebServer, WebReply, WebChain, Libc := LinLibc, Console;

	TYPE
		JsonH = POINTER TO RECORD (WebChain.Step) END;
		UserH = POINTER TO RECORD (WebChain.Step) END;
		BareJson = POINTER TO RECORD (WebServer.Handler) END;
		BareUser = POINTER TO RECORD (WebServer.Handler) END;
		Plain = POINTER TO RECORD (WebServer.Handler) END;

	VAR
		srv: WebServer.Server;
		body: WebReply.Body;
		plain: ARRAY 16 OF BYTE;

	PROCEDURE (s: JsonH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json;
	BEGIN
		c.rep.StartJson(200, j);
		j.BeginObj; j.Key("message"); j.Str("Hello, World!"); j.EndObj;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: UserH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json; v: LONGINT;
	BEGIN
		IF ~c.Int(0, v) THEN RETURN WebChain.skip END;
		c.rep.StartJson(200, j);
		j.BeginObj; j.Key("id"); j.Int(v); j.EndObj;
		RETURN WebChain.done
	END Run;

	PROCEDURE (h: BareJson) Serve (c: WebServer.Conn);
		VAR r: WebReply.Reply; j: WebReply.Json;
	BEGIN
		r.Init(body);
		r.StartJson(200, j);
		j.BeginObj; j.Key("message"); j.Str("Hello, World!"); j.EndObj;
		r.Send(c)
	END Serve;

	PROCEDURE (h: BareUser) Serve (c: WebServer.Conn);
		VAR r: WebReply.Reply; j: WebReply.Json; w: WebServer.Work; i, e: INTEGER; v: LONGINT; ok: BOOLEAN;
	BEGIN
		w := c.w; i := w.req.uriBeg + 12; e := w.req.uriBeg + w.req.pathLen;	(* после "/bare/users/" *)
		v := 0; ok := i < e;
		WHILE i < e DO
			IF (w.in[i] < 48) OR (w.in[i] > 57) THEN ok := FALSE END;
			v := v * 10 + (w.in[i] - 48); INC(i)
		END;
		r.Init(body);
		IF ~ok THEN r.NotFound
		ELSE
			r.StartJson(200, j);
			j.BeginObj; j.Key("id"); j.Int(v); j.EndObj
		END;
		r.Send(c)
	END Serve;

	PROCEDURE (h: Plain) Serve (c: WebServer.Conn);
	BEGIN
		c.Reply(200, "text/plain", plain, 13)
	END Serve;

	PROCEDURE Serve*;
		VAR t: WebChain.Table; none: WebChain.Chain; r, res, i: INTEGER; port: Libc.PtrSTR; addr: ARRAY 32 OF CHAR;
			name: ARRAY 16 OF SHORTCHAR; jh: JsonH; uh: UserH; bj: BareJson; bu: BareUser; pl: Plain; msg: ARRAY 16 OF SHORTCHAR;
	BEGIN
		msg := "Hello, World!";
		FOR i := 0 TO 12 DO plain[i] := S.VAL(BYTE, ORD(msg[i])) END;
		body := WebReply.NewBody(256);
		srv := WebServer.NewServer();
		t := WebChain.NewTable(); none.Init;
		NEW(jh); NEW(uh); NEW(bj); NEW(bu); NEW(pl);
		t.Add(WebChain.root, {WebHttp.mGet}, "/json", "", none, jh, r, res); ASSERT(res = WebChain.ok, 100);
		t.Add(WebChain.root, {WebHttp.mGet}, "/users/{id:i}", "", none, uh, r, res); ASSERT(res = WebChain.ok, 101);
		WebChain.Mount(srv, "/", t);
		srv.Handle("/bare/json", WebServer.allMethods, TRUE, bj);
		srv.Handle("/bare/users/", WebServer.allMethods, FALSE, bu);
		srv.Handle("/plaintext", WebServer.allMethods, TRUE, pl);
		srv.SetLimits(100000, 8192, 16384, 1048576);
		name := "WEB_PORT";
		port := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		addr := "18080";
		IF port # NIL THEN
			i := 0;
			WHILE (i < LEN(addr) - 1) & (port[i] # 0X) DO addr[i] := port[i]; INC(i) END;
			addr[i] := 0X
		END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devBenchChain: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devBenchChain: нет listener"); Console.WriteLn END
	END Serve;

END Web_devBenchChain.
