MODULE Web_devReload;
(** Горячая перезагрузка веб-приложения под живым сервером (ADR 0116). Web_devReloadApp v1 (ReloadApp.cp) грузится по
	имени, его тело ставит маршруты на WebServer.Main(); WebReload.Reload заменяет его v2 (ReloadAppB.cp, тот же
	MODULE, код в Web_dev/Code/ReloadAppB): ответ обработчика меняется, сессия WebElm по открытому WebSocket сохраняет
	модель и считает кодом v2, открытый поток SSE держит v1 до закрытия. Порчи: забытый CLOSE
	(Web_devReloadNoClose) и CLOSE, снявший не всё (Web_devReloadHalf), ловятся сторожем; WebServer.mutations краснеют.
	Клиенты — сырые потоки, ведомые тем же главным циклом, что сервер и последовательный исполнитель ActorV. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, ActorV, WebServer, WebWs, WebReload, UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;
		app = "Web_devReloadApp"; appFile = "Web_devReloadAppB";
		noClose = "Web_devReloadNoClose"; half = "Web_devReloadHalf";

	TYPE
		Cli = RECORD
			s: CommStreams.Stream;
			rx: ARRAY rxCap OF BYTE;
			n: INTEGER
		END;

	VAR
		srv: WebServer.Server;
		ws, sse, get: Cli;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF ActorV.Drain() >= 0 THEN END;
			IF Poller.Wait(1) THEN END;
			IF srv # NIL THEN srv.Expire END;
			IF ActorV.Drain() >= 0 THEN END
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Connect (VAR c: Cli): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		c.n := 0;
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, c.s, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (c.s # NIL)
	END Connect;

	PROCEDURE Close (VAR c: Cli);
	BEGIN
		IF c.s # NIL THEN c.s.Close; c.s := NIL END
	END Close;

	PROCEDURE SendB (VAR c: Cli; IN x: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO c.s.WriteBytes(x, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END SendB;

	PROCEDURE SendS (VAR c: Cli; IN s: ARRAY OF SHORTCHAR);
		VAR x: ARRAY 512 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO x[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		SendB(c, x, n)
	END SendS;

	PROCEDURE Has (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO c.n - m DO
			j := 0;
			WHILE (j < m) & (c.rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE Wait (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		(* принятое с последнего сброса (c.n := 0) содержит pat *)
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1);
			IF (c.s # NIL) & (c.n < rxCap) THEN c.s.ReadBytes(c.rx, c.n, rxCap - c.n, k); IF k > 0 THEN INC(c.n, k) END END;
			IF Has(c, pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > ms THEN RETURN FALSE END
		END
	END Wait;

	PROCEDURE Get (IN path, pat: ARRAY OF SHORTCHAR): BOOLEAN;
		(* GET path отдельным соединением; ответ содержит pat *)
		VAR ok: BOOLEAN;
	BEGIN
		IF ~Connect(get) THEN RETURN FALSE END;
		SendS(get, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + "Connection: close" + crlf + crlf);
		ok := Wait(get, pat, 2000);
		Close(get); Pump(5);
		RETURN ok
	END Get;

	PROCEDURE OpenWs (VAR c: Cli; IN path: ARRAY OF SHORTCHAR);
	BEGIN
		UnitAssert.True(Connect(c), "клиент WebSocket");
		SendS(c, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf
			+ "Connection: Upgrade" + crlf + "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf
			+ "Sec-WebSocket-Version: 13" + crlf + crlf);
		UnitAssert.True(Wait(c, "n=0 v1;", 2000), "первый вид")
	END OpenWs;

	PROCEDURE Ev (VAR c: Cli; IN s: ARRAY OF SHORTCHAR);
		(* текстовый кадр клиента с маской *)
		VAR f: ARRAY 64 OF BYTE; pos, i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		pos := 0; i := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO f[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		WebWs.Unmask(f, pos - 4, pos, n);
		SendB(c, f, pos + n)
	END Ev;

	PROCEDURE Unload (IN name: ARRAY OF CHAR);
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(name);
		IF (m # NIL) & (m.refcnt = 0) THEN Kernel.UnloadMod(m) END
	END Unload;

	PROCEDURE Setup*;
	BEGIN
		WebServer.mutations := {};
		srv := WebServer.NewServer(); WebServer.SetMain(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		ws.s := NIL; sse.s := NIL; get.s := NIL
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		Close(ws); Close(sse); Close(get); Pump(30);
		i := 0; WHILE (WebReload.Poll() > 0) & (i < 100) DO Pump(5); INC(i) END;
		WebServer.mutations := {};
		Unload(app); Unload(noClose); Unload(half);
		IF srv # NIL THEN srv.CloseAll; Pump(30); srv := NIL END
	END Teardown;

	(* --- сценарии --------------------------------------------------------------------------------------- *)

	PROCEDURE ReloadScenario;
		VAR m, old: Kernel.Module; i: INTEGER;
	BEGIN
		old := Kernel.ThisMod(app);
		UnitAssert.True(old # NIL, "v1 загружен");
		UnitAssert.True(Get("/r/hello", "v1"), "ответ v1");
		OpenWs(ws, "/r/e/ws");
		Ev(ws, "e1"); UnitAssert.True(Wait(ws, "n=1 v1;", 2000), "сессия v1: +1");
		Ev(ws, "e1"); UnitAssert.True(Wait(ws, "n=2 v1;", 2000), "сессия v1: +1 ещё");
		UnitAssert.True(Connect(sse), "клиент SSE");
		SendS(sse, "GET /r/sse HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(Wait(sse, "s1", 2000), "поток SSE v1");

		UnitAssert.True(WebReload.Reload(app, appFile, 2000), "перезагрузка");
		UnitAssert.EqualInt(WebReload.oldKept, WebReload.res, "v1 ждёт конца потока SSE");
		UnitAssert.True(WebServer.refused = "/r/sse", "сторож назвал маршрут потока");
		m := Kernel.ThisLoadedMod(app);
		UnitAssert.True((m # NIL) & (m # old), "под именем модуля — v2");

		UnitAssert.True(Get("/r/hello", "v2"), "ответ v2");
		ws.n := 0; Ev(ws, "e1");
		UnitAssert.True(Wait(ws, "n=12 v2;", 2000), "сессия: модель сохранена, Update v2 (+10)");

		UnitAssert.EqualInt(1, WebReload.Pending(), "v1 ждёт");
		Close(sse);
		i := 0; WHILE (WebReload.Poll() > 0) & (i < 200) DO Pump(5); INC(i) END;
		UnitAssert.EqualInt(0, WebReload.Pending(), "поток закрыт — v1 выгружен");
		UnitAssert.True(Get("/r/hello", "v2"), "после выгрузки v1 отвечает v2")
	END ReloadScenario;

	PROCEDURE NoCloseScenario;
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(noClose);
		UnitAssert.True(m # NIL, "модуль без CLOSE загружен");
		UnitAssert.True(Get("/nc", "nc"), "ответ");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(noClose) # NIL, "забытый CLOSE: выгрузки нет");
		UnitAssert.True(WebServer.refused = "/nc", "отказ с именем маршрута");
		IF Kernel.ThisLoadedMod(noClose) # NIL THEN
			UnitAssert.True(Get("/nc", "nc"), "маршрут отвечает живым кодом");
			UnitAssert.True(srv.Unhandle("/nc", srv.Handler("/nc")), "снятие вручную");
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(noClose) = NIL, "без маршрута — выгружен")
		ELSE
			IF srv.Unhandle("/nc", srv.Handler("/nc")) THEN END	(* порча: обработчик выгруженного кода не звать *)
		END
	END NoCloseScenario;

	(* --- тесты ------------------------------------------------------------------------------------------- *)

	PROCEDURE TestProcReload*;
	BEGIN ReloadScenario
	END TestProcReload;

	PROCEDURE TestProcForgottenClose*;
	BEGIN NoCloseScenario
	END TestProcForgottenClose;

	PROCEDURE TestProcCloseLeavesRoute*;
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(half);
		UnitAssert.True(m # NIL, "модуль загружен");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(half) # NIL, "CLOSE снял не всё: выгрузки нет");
		UnitAssert.True(WebServer.refused = "/h2", "отказ с именем оставленного маршрута");
		UnitAssert.True(srv.Handler("/h1") = NIL, "CLOSE отработал");
		UnitAssert.True(Get("/h2", "half"), "оставленный маршрут отвечает живым кодом");
		UnitAssert.True(srv.Unhandle("/h2", srv.Handler("/h2")), "снятие вручную");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(half) = NIL, "выгружен")
	END TestProcCloseLeavesRoute;

	PROCEDURE TestProcReplaceInPlace*;
		(* замена на месте и откат: Unhandle нового возвращает прежний, Unhandle прежнего его только забывает *)
		VAR a, b: WebServer.Handler; m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(half);
		a := srv.Handler("/h1"); b := srv.Handler("/h2");
		srv.Handle("/h1", {0..7}, TRUE, b);
		UnitAssert.True(srv.Handler("/h1") = b, "заменён на месте");
		UnitAssert.True(srv.Unhandle("/h1", b), "снят новый");
		UnitAssert.True(srv.Handler("/h1") = a, "вернулся прежний");
		srv.Handle("/h1", {0..7}, TRUE, b);
		UnitAssert.True(srv.Unhandle("/h1", a), "прежний забыт");
		UnitAssert.True(srv.Handler("/h1") = b, "новый на месте");
		UnitAssert.True(srv.Unhandle("/h1", b), "снят новый");
		UnitAssert.True(srv.Handler("/h1") = NIL, "маршрута нет");
		srv.Handle("/h1", {0..7}, TRUE, a);
		UnitAssert.True(srv.Unhandle("/h2", b), "снят /h2: CLOSE снимет /h1, модуль выгрузится")
	END TestProcReplaceInPlace;

	(* --- порчи ------------------------------------------------------------------------------------------- *)

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Teardown; Setup;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {m};
		sc;
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestProcMutRouteAppend*;
	BEGIN UnitAssert.True(Red(WebServer.mutRouteAppend, ReloadScenario), "замена маршрута не на месте ловится")
	END TestProcMutRouteAppend;

	PROCEDURE TestProcMutNoGuard*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoGuard, NoCloseScenario), "забытый CLOSE без сторожа ловится")
	END TestProcMutNoGuard;

END Web_devReload.
