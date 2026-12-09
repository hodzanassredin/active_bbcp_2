MODULE Web_devReload;
(** Горячая перезагрузка веб-приложения под живым сервером (ADR 0116). Web_devReloadApp v1 (ReloadApp.cp) грузится по
	имени, его тело ставит маршруты на WebServer.Main(); WebReload.Reload заменяет его v2 (ReloadAppB.cp, тот же
	MODULE, код в Web_dev/Code/ReloadAppB): ответ обработчика меняется, сессия WebElm по открытому WebSocket сохраняет
	модель и считает кодом v2, открытый поток SSE держит v1 до закрытия. Порчи: забытый CLOSE
	(Web_devReloadNoClose) и CLOSE, снявший не всё (Web_devReloadHalf), ловятся сторожем; WebServer.mutations краснеют.
	ADR 0117: откат неудачной замены сессий под живым сервером (Web_devReloadRb: модель держит процедуру прежнего
	кода — swapDesc; маршрут и сессия остаются на v1, временного имени нет); три приложения WebElm в одном модуле
	(Web_devReloadMulti) — сессии двух видов переносятся одним SwapKinds; свой Listener на Endpoint фреймворка
	(Web_devReloadWsl) держит модуль, пока маршрут в таблице или открыт WebSocket.
	ADR 0154: звено и условие приложения внутри развилки WebChain (Web_devReloadChain) держат модуль, пока маршрут в
	таблице (WebChain.Handler.Delegates); источник тела приложения за обёрткой фреймворка (Relay над
	Web_devReloadSrc) — пока тело идёт (Source.Delegates).
	ADR 0201: замена библиотеки, которую импортирует модуль приложения (refcnt > 0): WebReload.ReloadSet меняет
	Web_devReloadLib и его импортёра Web_devReloadUse вместе; одна библиотека или неверный порядок — отказ.
	Клиенты — сырые потоки, ведомые тем же главным циклом, что сервер и последовательный исполнитель ActorV. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, ActorV, WebHttp, WebServer, WebWs, WebElm, WebReload,
		Box := Web_devReloadBox, UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;
		app = "Web_devReloadApp"; appFile = "Web_devReloadAppB";
		noClose = "Web_devReloadNoClose"; half = "Web_devReloadHalf";
		rb = "Web_devReloadRb"; rbFile = "Web_devReloadRbB";
		multi = "Web_devReloadMulti"; multiFile = "Web_devReloadMultiB"; wsl = "Web_devReloadWsl";
		chainApp = "Web_devReloadChain"; srcApp = "Web_devReloadSrc";
		lib = "Web_devReloadLib"; libFile = "Web_devReloadLibB"; use = "Web_devReloadUse";

	TYPE
		Cli = RECORD
			s: CommStreams.Stream;
			rx: ARRAY rxCap OF BYTE;
			n: INTEGER
		END;

		(* обёртка фреймворка над источником приложения (как сжатие тела): отвечает за него Delegates *)
		Relay = POINTER TO RECORD (WebServer.Source) in: WebServer.Source END;
		RelayH = POINTER TO RECORD (WebServer.Handler) END;

	VAR
		srv: WebServer.Server;
		ws, ws2, sse, get: Cli;
		cut: BOOLEAN;	(* модуль источника выгружен (порча): обёртка его больше не зовёт *)

	PROCEDURE (r: Relay) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
	BEGIN
		IF cut OR (r.in = NIL) THEN n := 0; eof := TRUE ELSE r.in.Fill(x, beg, max, n, eof) END
	END Fill;

	PROCEDURE (r: Relay) Release;
	BEGIN
		IF ~cut & (r.in # NIL) THEN r.in.Release END;
		r.in := NIL
	END Release;

	PROCEDURE (r: Relay) Delegates (mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN ~cut & (r.in # NIL) & (Kernel.TypeOf(r.in^).mod = mod)
	END Delegates;

	PROCEDURE (h: RelayH) Serve (c: WebServer.Conn);
		VAR r: Relay;
	BEGIN
		NEW(r); r.in := Box.src;
		c.ReplySource(200, "application/octet-stream", 64 * 1024 * 1024, r)
	END Serve;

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

	PROCEDURE OpenWsP (VAR c: Cli; IN path, first: ARRAY OF SHORTCHAR);
	BEGIN
		UnitAssert.True(Connect(c), "клиент WebSocket");
		SendS(c, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf
			+ "Connection: Upgrade" + crlf + "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf
			+ "Sec-WebSocket-Version: 13" + crlf + crlf);
		UnitAssert.True(Wait(c, first, 2000), "первый вид")
	END OpenWsP;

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

	PROCEDURE UnloadTemps (IN name: ARRAY OF CHAR);
		(* версии под временным именем name~…, оставленные порчей отката (TestProc одного модуля — один процесс) *)
		VAR m: Kernel.Module; n: Kernel.Name; i: INTEGER;
	BEGIN
		m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt = 0 THEN
				Kernel.GetModName(m, n);
				i := 0; WHILE (name[i] # 0X) & (n[i] = name[i]) DO INC(i) END;
				IF (name[i] = 0X) & (n[i] = "~") THEN Kernel.UnloadMod(m) END
			END;
			m := m.next
		END
	END UnloadTemps;

	PROCEDURE Setup*;
	BEGIN
		WebServer.mutations := {}; ActorV.mutations2 := {}; WebElm.mutations := {}; WebReload.mutations := {};
		srv := WebServer.NewServer(); WebServer.SetMain(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		ws.s := NIL; ws2.s := NIL; sse.s := NIL; get.s := NIL
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		Close(ws); Close(ws2); Close(sse); Close(get); Pump(30);
		i := 0; WHILE (WebReload.Poll() > 0) & (i < 100) DO Pump(5); INC(i) END;
		WebServer.mutations := {}; ActorV.mutations2 := {}; WebElm.mutations := {}; WebReload.mutations := {};
		Unload(use); UnloadTemps(use); UnloadTemps(lib); Unload(lib);
		UnloadTemps(rb); Unload(app); Unload(noClose); Unload(half); Unload(rb); Unload(multi); Unload(wsl);
		Unload(chainApp); Unload(srcApp);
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

	PROCEDURE NoTemp (IN name: ARRAY OF CHAR): BOOLEAN;
		(* среди загруженных нет временного имени name~… *)
		VAR m: Kernel.Module; n: Kernel.Name; i: INTEGER;
	BEGIN
		m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt >= 0 THEN
				Kernel.GetModName(m, n);
				i := 0; WHILE (name[i] # 0X) & (n[i] = name[i]) DO INC(i) END;
				IF (name[i] = 0X) & (n[i] = "~") THEN RETURN FALSE END
			END;
			m := m.next
		END;
		RETURN TRUE
	END NoTemp;

	PROCEDURE RollbackScenario;
		(* ADR 0117: замена сессий отказывает — новая версия выгружена, маршрут и сессия на v1 *)
		VAR old: Kernel.Module; done: BOOLEAN;
	BEGIN
		old := Kernel.ThisMod(rb);
		UnitAssert.True(old # NIL, "v1 загружен");
		UnitAssert.True(Get("/rb/hello", "rb1"), "ответ v1");
		OpenWsP(ws, "/rb/e/ws", "n=0 rb1;");
		Ev(ws, "e1"); UnitAssert.True(Wait(ws, "n=1 rb1;", 2000), "сессия v1: +1");
		done := WebReload.Reload(rb, rbFile, 2000);
		UnitAssert.True(~done, "перезагрузка отвергнута");
		UnitAssert.EqualInt(WebReload.swapFailed, WebReload.res, "причина — замена сессий");
		UnitAssert.EqualInt(ActorV.swapDesc, WebReload.swapRes, "Swap: процедура прежнего кода в модели");
		UnitAssert.True(Kernel.ThisLoadedMod(rb) = old, "под именем модуля — v1");
		UnitAssert.True(NoTemp(rb), "новая версия выгружена");
		UnitAssert.True(Get("/rb/hello", "rb1"), "маршрут вернулся к v1");
		ws.n := 0; Ev(ws, "e1");
		UnitAssert.True(Wait(ws, "n=2 rb1;", 2000), "сессия жива и считает кодом v1");
		UnitAssert.EqualInt(0, WebElm.PendingSwaps(), "ожиданий замены нет")
	END RollbackScenario;

	PROCEDURE MultiScenario;
		(* ADR 0117: три приложения в модуле, сессии двух видов — одна замена *)
		VAR old, m: Kernel.Module;
	BEGIN
		old := Kernel.ThisMod(multi);
		UnitAssert.True(old # NIL, "v1 загружен");
		OpenWsP(ws, "/m/a/ws", "a n=0 m1;");
		Ev(ws, "e1"); UnitAssert.True(Wait(ws, "a n=1 m1;", 2000), "сессия A v1");
		OpenWsP(ws2, "/m/c/ws", "c n=0 m1;");
		Ev(ws2, "e1"); UnitAssert.True(Wait(ws2, "c n=2 m1;", 2000), "сессия C v1");
		UnitAssert.True(WebReload.Reload(multi, multiFile, 2000), "перезагрузка");
		UnitAssert.EqualInt(WebReload.done, WebReload.res, "v1 выгружен");
		m := Kernel.ThisLoadedMod(multi);
		UnitAssert.True((m # NIL) & (m # old), "под именем модуля — v2");
		ws.n := 0; Ev(ws, "e1");
		UnitAssert.True(Wait(ws, "a n=11 m2;", 2000), "сессия A: модель сохранена, код v2");
		ws2.n := 0; Ev(ws2, "e1");
		UnitAssert.True(Wait(ws2, "c n=22 m2;", 2000), "сессия C: модель сохранена, код v2");
		UnitAssert.True(Get("/m/b/", "mb"), "приложение B на своём маршруте")
	END MultiScenario;

	PROCEDURE WslScenario;
		(* ADR 0117: свой Listener на Endpoint фреймворка держит модуль *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(wsl);
		UnitAssert.True(m # NIL, "модуль загружен");
		OpenWsP(ws, "/w", "hi wsl");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(wsl) # NIL, "маршрут со своим Listener: выгрузки нет");
		UnitAssert.True(WebServer.refused = "/w", "отказ с именем маршрута");
		IF srv.Unhandle("/w", srv.Handler("/w")) THEN END;
		IF Kernel.ThisLoadedMod(wsl) # NIL THEN
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(wsl) # NIL, "открытый WebSocket со своим Listener: выгрузки нет");
			Close(ws); Pump(30);
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(wsl) = NIL, "без маршрута и соединения — выгружен")
		END
	END WslScenario;

	PROCEDURE ChainScenario;
		(* ADR 0154: звено и условие приложения внутри развилки WebChain держат модуль, пока маршрут в таблице *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(chainApp);
		UnitAssert.True(m # NIL, "модуль загружен");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(chainApp) # NIL, "таблица со звеньями приложения: выгрузки нет");
		UnitAssert.True(WebServer.refused = "/c", "отказ с именем маршрута");
		IF srv.Unhandle("/c", srv.Handler("/c")) THEN END;
		IF Kernel.ThisLoadedMod(chainApp) # NIL THEN
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(chainApp) = NIL, "без маршрута — выгружен")
		END
	END ChainScenario;

	PROCEDURE SrcScenario;
		(* ADR 0154: источник тела приложения за обёрткой фреймворка держит модуль, пока тело идёт *)
		VAR m: Kernel.Module; h: RelayH;
	BEGIN
		cut := FALSE; Box.src := NIL;
		m := Kernel.ThisMod(srcApp);
		UnitAssert.True((m # NIL) & (Box.src # NIL), "модуль загружен, источник отдан");
		NEW(h); srv.Handle("/s", {WebHttp.mGet}, TRUE, h);
		UnitAssert.True(Connect(sse), "клиент");
		SendS(sse, "GET /s HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		Pump(100);	(* клиент не читает: тело стоит в сокете *)
		Box.src := NIL;
		Kernel.UnloadMod(m);
		IF Kernel.ThisLoadedMod(srcApp) = NIL THEN
			cut := TRUE;
			UnitAssert.True(FALSE, "тело из источника приложения идёт: выгрузки нет")
		ELSE
			UnitAssert.True(WebServer.refused = "/s", "отказ с именем маршрута");
			Close(sse); Pump(50);
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(srcApp) = NIL, "тело оборвано — выгружен")
		END;
		Close(sse); Pump(20);
		IF srv.Unhandle("/s", h) THEN END
	END SrcScenario;

	(* --- тесты ------------------------------------------------------------------------------------------- *)

	PROCEDURE TestProcRollback*;
	BEGIN RollbackScenario
	END TestProcRollback;

	PROCEDURE TestProcMultiApps*;
	BEGIN MultiScenario
	END TestProcMultiApps;

	PROCEDURE TestProcOwnListener*;
	BEGIN WslScenario
	END TestProcOwnListener;

	PROCEDURE TestProcChainSteps*;
	BEGIN ChainScenario
	END TestProcChainSteps;

	PROCEDURE TestProcSourceRelay*;
	BEGIN SrcScenario
	END TestProcSourceRelay;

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

	PROCEDURE Temps (IN name: ARRAY OF CHAR): INTEGER;
		(* загруженных версий под временным именем name~… *)
		VAR m: Kernel.Module; n: Kernel.Name; i, k: INTEGER;
	BEGIN
		k := 0; m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt >= 0 THEN
				Kernel.GetModName(m, n);
				i := 0; WHILE (name[i] # 0X) & (n[i] = name[i]) DO INC(i) END;
				IF (name[i] = 0X) & (n[i] = "~") THEN INC(k) END
			END;
			m := m.next
		END;
		RETURN k
	END Temps;

	PROCEDURE SetScenario;
		(* ADR 0201: библиотека с refcnt > 0 меняется вместе с импортёром *)
		VAR old, oldUse, m: Kernel.Module; names, files: ARRAY 2 OF Kernel.Name;
	BEGIN
		oldUse := Kernel.ThisMod(use);
		UnitAssert.True(oldUse # NIL, "импортёр загружен");
		old := Kernel.ThisLoadedMod(lib);
		UnitAssert.True((old # NIL) & (old.refcnt > 0), "библиотеку импортируют");
		UnitAssert.True(Get("/u", "lib1"), "ответ v1");

		UnitAssert.True(~WebReload.Reload(lib, libFile, 2000), "одна библиотека — отказ");
		UnitAssert.EqualInt(WebReload.importedBy, WebReload.res, "причина — импортёр");
		UnitAssert.True(WebReload.refusedBy = use, "назван импортёр");
		UnitAssert.True(WebReload.refusedFor = lib, "назван модуль");
		UnitAssert.True(Kernel.ThisLoadedMod(lib) = old, "библиотека прежняя");
		UnitAssert.EqualInt(0, Temps(lib), "новой версии нет");

		names[0] := use; files[0] := use; names[1] := lib; files[1] := libFile;
		UnitAssert.True(~WebReload.ReloadSet(names, files, 2, 2000), "импортёр раньше библиотеки — отказ");
		UnitAssert.EqualInt(WebReload.importedBy, WebReload.res, "причина порядка — импортёр");
		UnitAssert.EqualInt(0, Temps(lib) + Temps(use), "ничего не загружено");

		names[0] := lib; files[0] := libFile; names[1] := use; files[1] := use;
		UnitAssert.True(WebReload.ReloadSet(names, files, 2, 2000), "библиотека и импортёр вместе");
		UnitAssert.EqualInt(WebReload.done, WebReload.res, "прежние версии выгружены");
		m := Kernel.ThisLoadedMod(lib);
		UnitAssert.True((m # NIL) & (m # old), "под именем библиотеки — v2");
		m := Kernel.ThisLoadedMod(use);
		UnitAssert.True((m # NIL) & (m # oldUse), "импортёр — новая версия");
		UnitAssert.True(Get("/u", "lib2"), "маршрут отвечает кодом v2");
		UnitAssert.EqualInt(0, Temps(lib) + Temps(use), "временных версий нет");
		UnitAssert.EqualInt(0, WebReload.Pending(), "никто не ждёт выгрузки")
	END SetScenario;

	PROCEDURE TestProcImportedLib*;
	BEGIN SetScenario
	END TestProcImportedLib;

	PROCEDURE RedR (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* порча WebReload.mutations *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Teardown; Setup;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebReload.mutations := {m};
		sc;
		WebReload.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END RedR;

	PROCEDURE TestProcMutNoImporters*;
	BEGIN UnitAssert.True(RedR(WebReload.mutNoImporters, SetScenario), "замена без проверки импортёров ловится")
	END TestProcMutNoImporters;

	PROCEDURE TestProcMutUnloadForward*;
	BEGIN UnitAssert.True(RedR(WebReload.mutUnloadForward, SetScenario), "выгрузка прежних в прямом порядке ловится")
	END TestProcMutUnloadForward;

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

	PROCEDURE RedA (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* порча ActorV.mutations2 *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Teardown; Setup;
		UnitAssert.Save(st); UnitAssert.Reset;
		ActorV.mutations2 := {m};
		sc;
		ActorV.mutations2 := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END RedA;

	PROCEDURE TestProcMutNoRollback*;
	BEGIN UnitAssert.True(RedA(ActorV.mut2SwapSameNoRollback, RollbackScenario), "откат без выгрузки новой версии ловится")
	END TestProcMutNoRollback;

	PROCEDURE TestProcMutKindsFirst*;
	BEGIN UnitAssert.True(RedA(ActorV.mut2SwapKindsFirst, MultiScenario), "замена одного вида из модуля ловится")
	END TestProcMutKindsFirst;

	PROCEDURE TestProcMutNoDelegate*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoDelegate, WslScenario), "Listener без Delegates ловится")
	END TestProcMutNoDelegate;

	PROCEDURE TestProcMutNoDelegateChain*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoDelegate, ChainScenario), "звенья WebChain без Delegates ловятся")
	END TestProcMutNoDelegateChain;

	PROCEDURE TestProcMutNoDelegateSource*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoDelegate, SrcScenario), "источник за обёрткой без Delegates ловится")
	END TestProcMutNoDelegateSource;

	PROCEDURE TestProcMutRouteAppend*;
	BEGIN UnitAssert.True(Red(WebServer.mutRouteAppend, ReloadScenario), "замена маршрута не на месте ловится")
	END TestProcMutRouteAppend;

	PROCEDURE TestProcMutNoGuard*;
	BEGIN UnitAssert.True(Red(WebServer.mutNoGuard, NoCloseScenario), "забытый CLOSE без сторожа ловится")
	END TestProcMutNoGuard;

END Web_devReload.
