MODULE Web_devWsActor;
(** Мост WebSocket → актор нового ядра (WebWsActor на ActorV): письмо на сообщение, ответ по номеру, письма
	Opened/Closed; адресат — актор ActorV или актор-задача ActorVTask; непринятое письмо в счёте lost. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, ActorV, VT := ActorVTask, WebServer, WebWs,
		WebWsServer, WebWsActor, UnitAssert;

	TYPE
		Upper = RECORD (ActorV.State) END;
		(* актор-задача: ждёт Opened, затем отвечает на письмо верхним регистром и ждёт Closed *)
		TaskUpper = POINTER TO RECORD (VT.Task) done: BOOLEAN END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		bridge: WebWsActor.Bridge;
		ref, none: ActorV.Ref;
		uppers: ActorV.Kind; sample: Upper;
		cli: CommStreams.Stream;
		rx: ARRAY 4096 OF BYTE;
		rxLen: INTEGER;
		opened, closed, letters: INTEGER;

	PROCEDURE Answer (IN m: WebWsActor.Letter);
		VAR i: INTEGER; out: ARRAY 64 OF BYTE;
	BEGIN
		INC(letters);
		FOR i := 0 TO m.len - 1 DO
			out[i] := m.data[i];
			IF (m.data[i] >= 97) & (m.data[i] <= 122) THEN out[i] := S.VAL(BYTE, m.data[i] - 32) END
		END;
		bridge.Send(m.id, out, 0, m.len, m.binary)
	END Answer;

	PROCEDURE (VAR a: Upper) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: WebWsActor.Opened DO INC(opened)
		| m: WebWsActor.Closed DO INC(closed)
		| m: WebWsActor.Letter DO Answer(m)
		ELSE
		END
	END Receive;

	PROCEDURE (t: TaskUpper) Main-;
		VAR o: WebWsActor.Opened; l: WebWsActor.Letter; c: WebWsActor.Closed;
	BEGIN
		LOOP
			IF t.Wait(3000) # VT.ok THEN EXIT END;
			IF t.Get(o) THEN INC(opened)
			ELSIF t.Get(l) THEN Answer(l)
			ELSIF t.Get(c) THEN INC(closed); EXIT
			END
		END;
		t.done := TRUE
	END Main;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			Services.actionHook.Step; IF ActorV.Drain() >= 0 THEN END;
			IF Poller.Wait(1) THEN END; IF srv # NIL THEN srv.Expire END
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Serve (IN to: ActorV.Ref);
	BEGIN
		bridge := WebWsActor.New(to);
		srv := WebServer.NewServer();
		ep := WebWsServer.NewEndpoint(bridge);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель")
	END Serve;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		ActorV.Clear(none); ActorV.Clear(ref);
		ActorV.RegisterKind(sample, uppers, res); ASSERT(res = ActorV.ok, 100);
		rxLen := 0; opened := 0; closed := 0; letters := 0; cli := NIL; srv := NIL
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		IF srv # NIL THEN srv.CloseAll; Pump(20); srv := NIL; ep := NIL END;
		IF ActorV.Alive(ref) & ActorV.Stop(ref) THEN END;
		Pump(5)
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE Send (IN b: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO cli.WriteBytes(b, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END Send;

	PROCEDURE WaitLen (n: INTEGER; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		WHILE (rxLen < n) & (Kernel.Time() - t0 < ms) DO
			Pump(2); cli.ReadBytes(rx, rxLen, LEN(rx) - rxLen, k); IF k > 0 THEN INC(rxLen, k) END
		END;
		RETURN rxLen >= n
	END WaitLen;

	PROCEDURE Handshake;
		VAR h: ARRAY 512 OF BYTE; n: INTEGER; s: ARRAY 400 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		s := "GET /ws HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + "Upgrade: websocket" + 0DX + 0AX + "Connection: Upgrade" + 0DX + 0AX
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + 0DX + 0AX + "Sec-WebSocket-Version: 13" + 0DX + 0AX + 0DX + 0AX;
		n := 0; WHILE s[n] # 0X DO h[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		Send(h, n);
		UnitAssert.True(WaitLen(129, 2000), "101"); rxLen := 0
	END Handshake;

	PROCEDURE SendText (from: INTEGER);
	(* кадр текста из пяти букв from, from+1, ... с маской клиента *)
		VAR f: ARRAY 64 OF BYTE; pos, i, n: INTEGER;
	BEGIN
		pos := 0; n := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, 5, TRUE, 01020304H);
		FOR i := 0 TO 4 DO f[pos + i] := S.VAL(BYTE, from + i) END;
		WebWs.Unmask(f, pos - 4, pos, 5);
		Send(f, pos + 5)
	END SendText;

	PROCEDURE CloseClient;
	(* кадр закрытия с кодом 1000 *)
		VAR f: ARRAY 16 OF BYTE; pos, n: INTEGER;
	BEGIN
		pos := 0; n := WebWs.PutHeader(f, pos, TRUE, WebWs.opClose, 2, TRUE, 01020304H);
		f[pos] := 3; f[pos + 1] := S.VAL(BYTE, 0E8H);
		WebWs.Unmask(f, pos - 4, pos, 2);
		Send(f, pos + 2); Pump(50)
	END CloseClient;

	PROCEDURE WaitFor (VAR x: INTEGER; want, ms: INTEGER);
	(* актор-задача просыпается на шаге планировщика Tasks: на Windows позже, чем исполнитель ActorV *)
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (x < want) & (Kernel.Time() - t0 < ms) DO Pump(2) END
	END WaitFor;

	PROCEDURE CheckUpper;
	BEGIN
		Handshake; WaitFor(opened, 1, 2000);
		UnitAssert.EqualInt(1, opened, "письмо Opened");
		SendText(104);	(* hijkl *)
		UnitAssert.True(WaitLen(7, 2000), "ответ актора");
		UnitAssert.EqualInt(1, letters, "одно письмо");
		UnitAssert.EqualInt(ORD("H"), rx[2] MOD 256, "верхний регистр");
		UnitAssert.EqualInt(ORD("L"), rx[6] MOD 256, "последний");
		CloseClient; WaitFor(closed, 1, 2000);
		UnitAssert.EqualInt(1, closed, "письмо Closed");
		UnitAssert.EqualInt(0, bridge.lost, "все письма приняты")
	END CheckUpper;

	PROCEDURE TestLettersPortable*;
	(* письма моста — переносимые записи ActorV: одна раскладка i386 и amd64, влезают в блок *)
		VAR l: WebWsActor.Letter; o: WebWsActor.Opened; c: WebWsActor.Closed; res: INTEGER;
	BEGIN
		ActorV.RegisterMsg(l, res); UnitAssert.EqualInt(ActorV.ok, res, ActorV.hint);
		ActorV.RegisterMsg(o, res); UnitAssert.EqualInt(ActorV.ok, res, "Opened");
		ActorV.RegisterMsg(c, res); UnitAssert.EqualInt(ActorV.ok, res, "Closed")
	END TestLettersPortable;

	PROCEDURE TestUpper*;
	(* адресат — актор ActorV *)
	BEGIN
		UnitAssert.True(ActorV.Spawn(uppers, none, ref), "актор");
		Serve(ref);
		CheckUpper
	END TestUpper;

	PROCEDURE TestTaskUpper*;
	(* адресат — актор-задача: письмо идёт по использованной длине и проходит в её ящик (slotMax) *)
		VAR t: TaskUpper;
	BEGIN
		NEW(t); UnitAssert.True(VT.Start(t, none, 8), "задача");
		t.Self(ref); Serve(ref);
		CheckUpper;
		Pump(20);
		UnitAssert.True(t.done, "задача кончилась по Closed");
		UnitAssert.EqualInt(0, t.Dropped(), "ящик задачи ничего не отбросил")
	END TestTaskUpper;

	PROCEDURE TestLostCounted*;
	(* адресат не жив: письма в счёте lost, сервер жив *)
	BEGIN
		UnitAssert.True(ActorV.Spawn(uppers, none, ref), "актор");
		Serve(ref);
		UnitAssert.True(ActorV.Stop(ref), "остановка"); Pump(5);
		Handshake;
		SendText(104); Pump(50);
		UnitAssert.EqualInt(2, bridge.lost, "Opened и письмо не приняты");
		UnitAssert.EqualInt(0, letters, "писем не было")
	END TestLostCounted;

END Web_devWsActor.
