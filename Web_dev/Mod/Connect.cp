MODULE Web_devConnect;
(** Обычный CONNECT (ADR 0184): по умолчанию 501; WebConnect с политикой приложения — туннель TCP по HTTP/1.1 и по HTTP/2
	(h2c, поток DATA с окнами), полузакрытие в обе стороны, обратное давление, отказы 400/403, передача без выделений.
	Цель — свой слушатель TCP теста; клиенты — сырые неблокирующие потоки и Web_devH2Client, всё ведёт главный цикл. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, Os, WebHttp, WebServer, WebH2, WebConnect,
		H := Web_devH2Client, UnitAssert;

	CONST
		crlf = 0DX + 0AX;
		cap = 4 * 1024 * 1024;
		bigUp = 16 * 1024 * 1024;		(* вход клиента, который цель сперва не читает: больше буферов сокетов *)
		bigDown = 300000;				(* вывод цели в туннель h2 при закрытом окне клиента *)

	TYPE
		Allow = POINTER TO RECORD (WebConnect.Policy) deny: BOOLEAN; calls: INTEGER END;
		Fb = POINTER TO RECORD (WebServer.Handler) END;
		Scenario = PROCEDURE;

	VAR
		srv: WebServer.Server;
		pol: Allow;
		tl: CommStreams.Listener;		(* цель *)
		tport: INTEGER;
		ts: CommStreams.Stream;			(* принятое целью соединение *)
		cli: CommStreams.Stream;
		trx, crx: ARRAY cap OF BYTE;
		trxLen, crxLen: INTEGER;
		tRead: BOOLEAN;					(* цель читает *)
		tCheck: BOOLEAN;				(* цель сверяет принятое с образцом i MOD 251 и не копит *)
		tTotal, tBad: INTEGER;			(* принято целью при сверке; не совпало *)
		self: ARRAY 32 OF SHORTCHAR;	(* цель «127.0.0.1:порт» *)
		tEof: BOOLEAN;					(* цель увидела конец входа *)
		accepted: INTEGER;

	PROCEDURE (p: Allow) Allow (c: WebServer.Conn; IN host: ARRAY OF SHORTCHAR; port: INTEGER): BOOLEAN;
	BEGIN
		INC(p.calls);
		RETURN ~p.deny & (host = "127.0.0.1") & (port = tport)
	END Allow;

	PROCEDURE (h: Fb) Serve (c: WebServer.Conn);
	BEGIN
		c.ReplyStr(200, "text/plain", "fallback")
	END Serve;

	PROCEDURE PortOf (IN a: ARRAY OF CHAR): INTEGER;
		VAR i, p: INTEGER;
	BEGIN
		i := LEN(a$);
		WHILE (i > 0) & (a[i - 1] # ":") DO DEC(i) END;
		p := 0;
		WHILE a[i] # 0X DO p := p * 10 + ORD(a[i]) - 48; INC(i) END;
		RETURN p
	END PortOf;

	PROCEDURE Num (n: INTEGER; VAR s: ARRAY OF SHORTCHAR);
		VAR t: ARRAY 12 OF SHORTCHAR; i, k: INTEGER;
	BEGIN
		k := 0; REPEAT t[k] := SHORT(CHR(48 + n MOD 10)); n := n DIV 10; INC(k) UNTIL n = 0;
		i := 0; WHILE k > 0 DO DEC(k); s[i] := t[k]; INC(i) END; s[i] := 0X
	END Num;

	PROCEDURE TargetSide;
		(* цель: принять соединение, читать, пока tRead *)
		VAR n, i: INTEGER;
	BEGIN
		IF ts = NIL THEN tl.Accept(ts); IF ts # NIL THEN INC(accepted) END END;
		IF (ts # NIL) & tRead & ~tEof THEN
			REPEAT
				IF tCheck THEN
					ts.ReadBytes(trx, 0, cap, n);
					FOR i := 0 TO n - 1 DO
						IF trx[i] MOD 256 # (tTotal + i) MOD 251 THEN INC(tBad) END
					END;
					IF n > 0 THEN INC(tTotal, n) END
				ELSE
					ts.ReadBytes(trx, trxLen, cap - trxLen, n);
					IF n > 0 THEN INC(trxLen, n); IF trxLen = cap THEN trxLen := 0 END END
				END
			UNTIL n <= 0;
			IF ~ts.IsConnected() THEN tEof := TRUE END
		END
	END TargetSide;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			Services.actionHook.Step;
			IF Poller.Wait(1) THEN END;
			srv.Expire;
			TargetSide
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE NewSrv (on: BOOLEAN);
		VAR fb: Fb;
	BEGIN
		srv := WebServer.NewServer();
		NEW(fb); srv.SetFallback(fb);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, FALSE, TRUE);
		IF on THEN srv.SetConnect(WebConnect.New(pol)) END;
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель")
	END NewSrv;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		NEW(pol);
		CommTCP.NewListener("127.0.0.1:0", tl, res);
		UnitAssert.True(res = CommStreams.done, "слушатель цели");
		tport := PortOf(tl.LocalAdr());
		Num(tport, self); self := "127.0.0.1:" + self;
		tCheck := FALSE; tTotal := 0; tBad := 0;
		ts := NIL; cli := NIL; trxLen := 0; crxLen := 0; tRead := TRUE; tEof := FALSE; accepted := 0;
		NewSrv(TRUE);
		H.idle := Pump;
		WebServer.mutations := {}; WebConnect.mutations := {}
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		IF ts # NIL THEN ts.Close; ts := NIL END;
		srv.CloseAll; Pump(20); srv := NIL;
		tl.Close; tl := NIL;
		WebServer.mutations := {}; WebConnect.mutations := {}
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res: INTEGER; adr, t: ARRAY 32 OF SHORTCHAR;
	BEGIN
		Num(srv.Port(), t);
		adr := "127.0.0.1:" + t;
		CommTCP.NewStream("", LONG(adr$), cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE SendBytes (s: CommStreams.Stream; IN b: ARRAY OF BYTE; n: INTEGER);
		VAR k, w: INTEGER; t0: LONGINT;
	BEGIN
		k := 0; t0 := Kernel.Time();
		WHILE (k < n) & (Kernel.Time() - t0 < 5000) DO
			s.WriteBytes(b, k, n - k, w); INC(k, w);
			IF w = 0 THEN Pump(1) END
		END
	END SendBytes;

	PROCEDURE Send (s: CommStreams.Stream; IN x: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE x[n] # 0X DO b[n] := S.VAL(BYTE, ORD(x[n])); INC(n) END;
		SendBytes(s, b, n)
	END Send;

	PROCEDURE Has (IN b: ARRAY OF BYTE; len: INTEGER; IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO len - m DO
			j := 0; WHILE (j < m) & (b[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE RecvCli (): BOOLEAN;
		(* прочитать, что пришло клиенту; FALSE — клиент увидел конец потока *)
		VAR n: INTEGER;
	BEGIN
		cli.ReadBytes(crx, crxLen, cap - crxLen, n);
		IF n > 0 THEN INC(crxLen, n); RETURN TRUE END;
		RETURN cli.IsConnected()
	END RecvCli;

	PROCEDURE WaitCli (IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE ~Has(crx, crxLen, pat) & (Kernel.Time() - t0 < ms) DO Pump(1); IF ~RecvCli() THEN Pump(1); RETURN Has(crx, crxLen, pat) END END;
		RETURN Has(crx, crxLen, pat)
	END WaitCli;

	PROCEDURE CliEof (ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE Kernel.Time() - t0 < ms DO
			Pump(1);
			IF ~RecvCli() THEN RETURN TRUE END
		END;
		RETURN FALSE
	END CliEof;

	PROCEDURE WaitTarget (IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE ~Has(trx, trxLen, pat) & (Kernel.Time() - t0 < ms) DO Pump(1) END;
		RETURN Has(trx, trxLen, pat)
	END WaitTarget;

	PROCEDURE ConnectLine (IN target: ARRAY OF SHORTCHAR);
	BEGIN
		Send(cli, "CONNECT " + target + " HTTP/1.1" + crlf + "Host: " + target + crlf + crlf)
	END ConnectLine;

	PROCEDURE OpenH1 (): BOOLEAN;
		(* туннель HTTP/1.1 к цели принят: «200» пришёл, цель приняла соединение *)
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		ConnectLine(self);
		RETURN WaitCli("HTTP/1.1 200", 3000) & WaitCli(crlf + crlf, 1000) & (accepted = 1)
	END OpenH1;

	PROCEDURE Red (sc: Scenario; srvMut, conMut: SET);
		(* сценарий под порчей краснеет *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := srvMut; WebConnect.mutations := conMut;
		sc;
		WebServer.mutations := {}; WebConnect.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча ловится")
	END Red;

	(* --- по умолчанию выключено ------------------------------------------------------------------- *)

	PROCEDURE Off;
		(* сервер без SetConnect: CONNECT — 501, запасной обработчик его не видит, с целью не соединялись *)
	BEGIN
		srv.CloseAll; Pump(10);
		NewSrv(FALSE);
		UnitAssert.True(Connect(), "клиент");
		ConnectLine(self);
		UnitAssert.True(WaitCli("HTTP/1.1 ", 3000), "ответ");
		UnitAssert.True(Has(crx, crxLen, "HTTP/1.1 501"), "без SetConnect — 501");
		UnitAssert.True(~Has(crx, crxLen, "fallback"), "запасной обработчик CONNECT не видит");
		Pump(50);
		UnitAssert.EqualInt(0, accepted, "с целью никто не соединялся")
	END Off;

	PROCEDURE TestOffByDefault*;
	BEGIN Off
	END TestOffByDefault;

	PROCEDURE TestMutConnectOpen*;
	BEGIN Red(Off, {WebServer.mutConnectOpen}, {})
	END TestMutConnectOpen;

	PROCEDURE StartH2 (): BOOLEAN;
	BEGIN
		IF ~Connect() THEN RETURN FALSE END;
		H.Open(cli, TRUE);
		RETURN H.UntilCond(1, 3000) & H.UntilCond(2, 3000)
	END StartH2;

	PROCEDURE UntilStatus (idx, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (H.status[idx] = 0) & (H.rst[idx] < 0) & (Kernel.Time() - t0 < ms) DO H.Wait(2) END;
		RETURN H.status[idx] # 0
	END UntilStatus;

	PROCEDURE OffH2;
		(* h2: обычный CONNECT (только :method и :authority) без SetConnect — 501; с :scheme и :path — ошибка потока *)
	BEGIN
		srv.CloseAll; Pump(10);
		NewSrv(FALSE);
		UnitAssert.True(StartH2(), "h2c");
		H.Custom(1, ":method=CONNECT|:authority=" + self, FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(501, H.status[0], "501");
		H.Custom(3, ":method=CONNECT|:scheme=https|:path=/|:authority=" + self, FALSE);
		UnitAssert.True(H.UntilRst(3, 3000), "сброс");
		UnitAssert.EqualInt(WebH2.eProto, H.rst[1], "CONNECT с :path без :protocol — PROTOCOL_ERROR");
		Pump(30);
		UnitAssert.EqualInt(0, accepted, "с целью никто не соединялся")
	END OffH2;

	PROCEDURE TestH2OffByDefault*;
	BEGIN OffH2
	END TestH2OffByDefault;

	PROCEDURE TestMutH2ConnectOpen*;
	BEGIN Red(OffH2, {WebServer.mutConnectOpen}, {})
	END TestMutH2ConnectOpen;

	(* --- HTTP/1.1 ------------------------------------------------------------------------------------ *)

	PROCEDURE TestH1Tunnel*;
		(* ответ 200 без длины тела; байты в обе стороны; байты сразу за запросом — тоже туннель *)
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		Send(cli, "CONNECT " + self + " HTTP/1.1" + crlf + "Host: x" + crlf + crlf + "early");
		UnitAssert.True(WaitCli("HTTP/1.1 200", 3000), "200");
		UnitAssert.True(~Has(crx, crxLen, "Content-Length") & ~Has(crx, crxLen, "Transfer-Encoding"), "2xx на CONNECT без длины");
		UnitAssert.EqualInt(1, pol.calls, "политика спрошена");
		UnitAssert.True(WaitTarget("early", 2000), "байты за запросом — цели");
		Send(cli, "ping");
		UnitAssert.True(WaitTarget("earlyping", 2000), "клиент → цель");
		Send(ts, "pong");
		UnitAssert.True(WaitCli("pong", 2000), "цель → клиент")
	END TestH1Tunnel;

	PROCEDURE Half;
		(* FIN клиента — FIN цели, обратная сторона идёт; конец цели — конец у клиента *)
	BEGIN
		UnitAssert.True(OpenH1(), "туннель");
		Send(cli, "last");
		UnitAssert.True(WaitTarget("last", 2000), "данные до конца");
		Os.hook.ShutdownWr(cli.Handle());
		Pump(100);
		UnitAssert.True(tEof, "цель увидела конец входа клиента (FIN)");
		Send(ts, "after");
		UnitAssert.True(WaitCli("after", 2000), "обратная сторона идёт после полузакрытия");
		ts.Close; ts := NIL;
		UnitAssert.True(CliEof(2000), "конец цели — конец туннеля у клиента")
	END Half;

	PROCEDURE TestH1HalfClose*;
	BEGIN Half
	END TestH1HalfClose;

	PROCEDURE TestMutNoHalfClose*;
	BEGIN Red(Half, {WebServer.mutNoHalfClose}, {})
	END TestMutNoHalfClose;

	PROCEDURE Refused;
		(* политика отказала — 403, с целью не соединялись; цель не «хост:порт» — 400 *)
	BEGIN
		pol.deny := TRUE;
		UnitAssert.True(Connect(), "клиент");
		ConnectLine(self);
		UnitAssert.True(WaitCli("HTTP/1.1 ", 3000), "ответ");
		UnitAssert.True(Has(crx, crxLen, "HTTP/1.1 403"), "403");
		Pump(50);
		UnitAssert.EqualInt(0, accepted, "с целью не соединялись");
		cli.Close; cli := NIL; crxLen := 0;
		UnitAssert.True(Connect(), "клиент 2");
		ConnectLine("127.0.0.1");
		UnitAssert.True(WaitCli("HTTP/1.1 400", 3000), "без порта — 400");
		cli.Close; cli := NIL; crxLen := 0;
		UnitAssert.True(Connect(), "клиент 3");
		ConnectLine("a@b:80");
		UnitAssert.True(WaitCli("HTTP/1.1 400", 3000), "«@» в цели — 400");
		pol.deny := FALSE
	END Refused;

	PROCEDURE TestRefused*;
	BEGIN Refused
	END TestRefused;

	PROCEDURE TestMutNoPolicy*;
	BEGIN Red(Refused, {}, {WebConnect.mutNoPolicy})
	END TestMutNoPolicy;

	PROCEDURE Backpressure;
		(* цель сперва не читает (буферы сокетов полны — сервер придерживает вход клиента), потом читает: всё дошло по
		   порядку, ничего не потеряно *)
		VAR b: ARRAY 65536 OF BYTE; i, k, n, w: INTEGER; t0: LONGINT;
	BEGIN
		UnitAssert.True(OpenH1(), "туннель");
		tCheck := TRUE; tTotal := 0; tBad := 0;
		tRead := FALSE; k := 0; t0 := Kernel.Time();
		WHILE (k < bigUp) & (Kernel.Time() - t0 < 30000) DO
			n := bigUp - k; IF n > LEN(b) THEN n := LEN(b) END;
			FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, (k + i) MOD 251) END;
			cli.WriteBytes(b, 0, n, w); INC(k, w);
			IF w = 0 THEN
				Pump(1);
				IF ~tRead & (Kernel.Time() - t0 > 1500) THEN tRead := TRUE END	(* сокеты заполнились: цель начинает читать *)
			END
		END;
		UnitAssert.True(tRead, "сокеты заполнились: клиент упёрся, пока цель не читала");
		tRead := TRUE;
		t0 := Kernel.Time();
		WHILE (tTotal < bigUp) & (Kernel.Time() - t0 < 10000) DO Pump(2) END;
		UnitAssert.EqualInt(bigUp, k, "клиент отправил всё");
		UnitAssert.EqualInt(bigUp, tTotal, "цель приняла всё");
		UnitAssert.EqualInt(0, tBad, "по порядку")
	END Backpressure;

	PROCEDURE TestH1Backpressure*;
	BEGIN Backpressure
	END TestH1Backpressure;

	PROCEDURE TestMutNoHold*;
	BEGIN Red(Backpressure, {}, {WebConnect.mutNoHold})
	END TestMutNoHold;

	PROCEDURE TestH1NoAlloc*;
		(* туннель гонит по 2 МБ в каждую сторону без выделений памяти *)
		VAR b: ARRAY 16384 OF BYTE; i, k, w, n: INTEGER; a0, a1: LONGINT; t0: LONGINT;
	BEGIN
		UnitAssert.True(OpenH1(), "туннель");
		FOR i := 0 TO LEN(b) - 1 DO b[i] := S.VAL(BYTE, 97 + i MOD 26) END;
		Send(cli, "warm"); Send(ts, "warm"); Pump(50);
		UnitAssert.True(WaitCli("warm", 1000), "разогрев");
		trxLen := 0; crxLen := 0;
		a0 := Kernel.AllocCount();
		k := 0; t0 := Kernel.Time();
		WHILE (k < 2 * 1024 * 1024) & (Kernel.Time() - t0 < 10000) DO
			cli.WriteBytes(b, 0, LEN(b), w);
			ts.WriteBytes(b, 0, LEN(b), n);
			INC(k, w);
			Pump(0);
			IF RecvCli() THEN END;
			IF crxLen > cap - 65536 THEN crxLen := 0 END
		END;
		Pump(100); IF RecvCli() THEN END;
		a1 := Kernel.AllocCount();
		UnitAssert.True(k >= 2 * 1024 * 1024, "передано");
		UnitAssert.True(trxLen >= 2 * 1024 * 1024, "цель приняла");
		UnitAssert.True(crxLen > 0, "клиент принял");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "выделений нет")
	END TestH1NoAlloc;

	(* --- HTTP/2 ------------------------------------------------------------------------------------------ *)

	PROCEDURE Str (IN x: ARRAY OF SHORTCHAR; VAR b: ARRAY OF BYTE): INTEGER;
		VAR n: INTEGER;
	BEGIN
		n := 0; WHILE x[n] # 0X DO b[n] := S.VAL(BYTE, ORD(x[n])); INC(n) END;
		RETURN n
	END Str;

	PROCEDURE OpenH2 (): BOOLEAN;
	BEGIN
		IF ~StartH2() THEN RETURN FALSE END;
		H.Custom(1, ":method=CONNECT|:authority=" + self, FALSE);
		RETURN UntilStatus(0, 3000) & (H.status[0] = 200)
	END OpenH2;

	PROCEDURE H2Half;
		(* поток DATA в обе стороны; END_STREAM клиента — FIN цели, обратная сторона идёт; конец цели — END_STREAM без RST *)
		VAR b: ARRAY 16 OF BYTE; s: ARRAY 64 OF CHAR;
	BEGIN
		UnitAssert.True(OpenH2(), "туннель h2: 200");
		UnitAssert.True(~H.ended[0] & ~H.headersEndStream[0], "поток не кончен");
		UnitAssert.EqualInt(1, accepted, "цель приняла соединение");
		UnitAssert.True(H.SendBody(1, b, Str("ping", b), FALSE), "DATA");
		UnitAssert.True(WaitTarget("ping", 2000), "клиент → цель");
		Send(ts, "pong");
		UnitAssert.True(H.UntilData(1, 4, 2000), "цель → клиент");
		H.Body(1, s); UnitAssert.EqualStr("pong", s, "тело");
		UnitAssert.True(H.SendBody(1, b, 0, TRUE), "END_STREAM");
		Pump(100);
		UnitAssert.True(tEof, "END_STREAM — FIN цели");
		Send(ts, "tail");
		UnitAssert.True(H.UntilData(1, 8, 2000), "обратная сторона идёт после END_STREAM клиента");
		H.Body(1, s); UnitAssert.EqualStr("pongtail", s, "после полузакрытия");
		ts.Close; ts := NIL;
		H.Wait(200);
		UnitAssert.True(H.ended[0], "конец цели — END_STREAM клиенту");
		UnitAssert.True(H.rst[0] < 0, "без RST_STREAM")
	END H2Half;

	PROCEDURE TestH2Tunnel*;
	BEGIN H2Half
	END TestH2Tunnel;

	PROCEDURE TestMutH2NoHalfClose*;
	BEGIN Red(H2Half, {WebServer.mutNoHalfClose}, {})
	END TestMutH2NoHalfClose;

	PROCEDURE TestMutNoEndStream*;
	BEGIN Red(H2Half, {WebServer.mutNoEndStream}, {})
	END TestMutNoEndStream;

	PROCEDURE TestH2Refused*;
	BEGIN
		pol.deny := TRUE;
		UnitAssert.True(StartH2(), "h2c");
		H.Custom(1, ":method=CONNECT|:authority=" + self, FALSE);
		UnitAssert.True(UntilStatus(0, 3000), "ответ");
		UnitAssert.EqualInt(403, H.status[0], "403");
		H.Custom(3, ":method=CONNECT|:authority=nohost", FALSE);
		UnitAssert.True(UntilStatus(1, 3000), "ответ 2");
		UnitAssert.EqualInt(400, H.status[1], "без порта — 400");
		Pump(30);
		UnitAssert.EqualInt(0, accepted, "с целью не соединялись")
	END TestH2Refused;

	PROCEDURE TestH2Window*;
		(* окно клиента 0: цель шлёт, а DATA не идут; окно открылось — всё пришло по порядку *)
		VAR b: ARRAY 65536 OF BYTE; i, k, w, n, bad: INTEGER; t0: LONGINT;
	BEGIN
		UnitAssert.True(StartH2(), "h2c");
		H.auto := FALSE;
		H.SetWindow(0); H.Wait(30);
		H.Custom(1, ":method=CONNECT|:authority=" + self, FALSE);
		UnitAssert.True(UntilStatus(0, 3000) & (H.status[0] = 200), "200");
		k := 0; t0 := Kernel.Time();
		WHILE (k < bigDown) & (Kernel.Time() - t0 < 3000) DO
			n := bigDown - k; IF n > LEN(b) THEN n := LEN(b) END;
			FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, (k + i) MOD 251) END;
			ts.WriteBytes(b, 0, n, w); INC(k, w);
			H.Wait(5)
		END;
		H.Wait(100);
		UnitAssert.EqualInt(0, H.bodyLen[0], "окно 0 — DATA нет");
		H.auto := TRUE;
		H.SetWindow(65535); H.WindowUpdate(0, 1000000);
		t0 := Kernel.Time();
		WHILE (k < bigDown) & (Kernel.Time() - t0 < 8000) DO
			n := bigDown - k; IF n > LEN(b) THEN n := LEN(b) END;
			FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, (k + i) MOD 251) END;
			ts.WriteBytes(b, 0, n, w); INC(k, w);
			H.Wait(2)
		END;
		UnitAssert.True(H.UntilData(1, bigDown, 8000), "всё пришло");
		bad := 0;
		FOR i := 0 TO bigDown - 1 DO IF H.bodies[i] MOD 256 # i MOD 251 THEN INC(bad) END END;
		UnitAssert.EqualInt(0, bad, "по порядку")
	END TestH2Window;

END Web_devConnect.
