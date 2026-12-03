MODULE Web_devWsActor;
(** Мост WebSocket → актор: письмо на сообщение, ответ по номеру, письма Opened/Closed. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, ActorCore, ActorRun, WebServer, WebWs,
		WebWsServer, WebWsActor, UnitAssert;

	TYPE
		Upper = POINTER TO RECORD (ActorCore.Actor) END;

	VAR
		srv: WebServer.Server;
		ep: WebWsServer.Endpoint;
		bridge: WebWsActor.Bridge;
		ref: ActorCore.Ref;
		cli: CommStreams.Stream;
		rx: ARRAY 4096 OF BYTE;
		rxLen: INTEGER;
		opened, closed, letters: INTEGER;

	PROCEDURE (a: Upper) Receive (c: ActorCore.Context; m: ActorCore.Msg);
		VAR i: INTEGER; out: ARRAY 64 OF BYTE;
	BEGIN
		WITH m: WebWsActor.Opened DO INC(opened)
		| m: WebWsActor.Closed DO INC(closed)
		| m: WebWsActor.Letter DO
			INC(letters);
			FOR i := 0 TO m.len - 1 DO
				out[i] := m.data[i];
				IF (m.data[i] >= 97) & (m.data[i] <= 122) THEN out[i] := S.VAL(BYTE, m.data[i] - 32) END
			END;
			bridge.Send(m.id, out, 0, m.len, m.binary)
		ELSE
		END
	END Receive;

	PROCEDURE NewUpper (): ActorCore.Actor;
		VAR a: Upper;
	BEGIN NEW(a); RETURN a
	END NewUpper;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END; srv.Expire UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
	BEGIN
		ActorRun.Start(1);
		ref := ActorCore.Spawn(NIL, ActorCore.NewProps(NewUpper), "wsupper");
		bridge := WebWsActor.New(ref);
		srv := WebServer.NewServer();
		ep := WebWsServer.NewEndpoint(bridge);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; opened := 0; closed := 0; letters := 0; cli := NIL
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL; ep := NIL;
		ActorRun.Shutdown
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

	PROCEDURE TestUpper*;
		VAR h: ARRAY 512 OF BYTE; pl, f: ARRAY 64 OF BYTE; pos, i, n: INTEGER; s: ARRAY 400 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		s := "GET /ws HTTP/1.1" + 0DX + 0AX + "Host: t" + 0DX + 0AX + "Upgrade: websocket" + 0DX + 0AX + "Connection: Upgrade" + 0DX + 0AX
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + 0DX + 0AX + "Sec-WebSocket-Version: 13" + 0DX + 0AX + 0DX + 0AX;
		n := 0; WHILE s[n] # 0X DO h[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		Send(h, n);
		UnitAssert.True(WaitLen(129, 2000), "101"); rxLen := 0;
		UnitAssert.EqualInt(1, opened, "письмо Opened");
		FOR i := 0 TO 4 DO pl[i] := S.VAL(BYTE, 104 + i) END;	(* hijkl *)
		pos := 0; n := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, 5, TRUE, 01020304H);
		FOR i := 0 TO 4 DO f[pos + i] := pl[i] END;
		WebWs.Unmask(f, pos - 4, pos, 5);
		Send(f, pos + 5);
		UnitAssert.True(WaitLen(7, 2000), "ответ актора");
		UnitAssert.EqualInt(1, letters, "одно письмо");
		UnitAssert.EqualInt(ORD("H"), rx[2] MOD 256, "верхний регистр");
		UnitAssert.EqualInt(ORD("L"), rx[6] MOD 256, "последний")
	END TestUpper;

END Web_devWsActor.
