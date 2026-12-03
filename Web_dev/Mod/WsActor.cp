MODULE Web_devWsActor;
(** Мост WebSocket → актор нового ядра (WebWsActor на ActorV): письмо на сообщение, ответ по номеру, письма
	Opened/Closed; адресат — актор ActorV или актор-задача ActorVTask; непринятое письмо в счёте lost. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, ActorV, VT := ActorVTask, WebServer, WebWs,
		WebWsServer, WebWsActor, UnitAssert;

	TYPE
		Upper = RECORD (ActorV.State) END;
		(* актор-задача: ждёт Opened, затем отвечает на письмо верхним регистром и ждёт Closed *)
		TaskUpper = POINTER TO RECORD (VT.Task) done: BOOLEAN END;

		(* актор-задача со сборкой кусков: длинное сообщение эхом целиком, прерванные считает *)
		TaskBig = POINTER TO RECORD (VT.Task)
			done: BOOLEAN;
			buf: ARRAY 4096 OF BYTE;
			asm: WebWsActor.Asm;
			whole, bad: INTEGER
		END;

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

	PROCEDURE (t: TaskBig) Main-;
		VAR o: WebWsActor.Opened; l: WebWsActor.Letter; ck: WebWsActor.Chunk; c: WebWsActor.Closed; r: INTEGER;
	BEGIN
		WebWsActor.Clear(t.asm);
		LOOP
			IF t.Wait(3000) # VT.ok THEN EXIT END;
			IF t.Get(o) THEN INC(opened)
			ELSIF t.Get(l) THEN Answer(l)
			ELSIF t.Get(ck) THEN
				r := WebWsActor.Assemble(t.asm, ck, t.buf);
				IF r = WebWsActor.done THEN
					INC(t.whole); bridge.Send(ck.id, t.buf, 0, t.asm.len, t.asm.binary)
				ELSIF (r = WebWsActor.badOrder) OR (r = WebWsActor.tooBig) THEN INC(t.bad)
				END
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

	PROCEDURE ServeTask (IN to: ActorV.Ref; maxLen: INTEGER);
	BEGIN
		bridge := WebWsActor.NewTask(to, maxLen);
		srv := WebServer.NewServer();
		ep := WebWsServer.NewEndpoint(bridge);
		srv.Handle("/ws", {1}, TRUE, ep);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель")
	END ServeTask;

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

	PROCEDURE SendLong (n: INTEGER);
	(* кадр текста из n байт: байт i = 65 + i MOD 26 *)
		VAR f: ARRAY 4200 OF BYTE; pos, i, k: INTEGER;
	BEGIN
		pos := 0; k := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO f[pos + i] := S.VAL(BYTE, 65 + i MOD 26) END;
		WebWs.Unmask(f, pos - 4, pos, n);
		Send(f, pos + n)
	END SendLong;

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

	PROCEDURE StartBig (mailCap, maxLen: INTEGER; OUT t: TaskBig);
	BEGIN
		NEW(t); UnitAssert.True(VT.Start(t, none, mailCap), "задача");
		t.Self(ref); ServeTask(ref, maxLen)
	END StartBig;

	PROCEDURE TestChunkSizeMatchesSlot*;
	BEGIN
		UnitAssert.EqualInt(VT.slotMax - 16, WebWsActor.chunkData, "кусок ровно в ящик");
		UnitAssert.EqualInt(VT.slotMax, 16 + WebWsActor.chunkData, "Chunk")
	END TestChunkSizeMatchesSlot;

	PROCEDURE TestChunksPortable*;
		VAR c: WebWsActor.Chunk; res: INTEGER;
	BEGIN
		ActorV.RegisterMsg(c, res); UnitAssert.EqualInt(ActorV.ok, res, ActorV.hint)
	END TestChunksPortable;

	PROCEDURE TestTaskLong*;
	(* 1000 байт в задачу — пять кусков, собраны в буфере задачи и возвращены целиком *)
		VAR t: TaskBig; i: INTEGER; ok: BOOLEAN;
	BEGIN
		StartBig(64, 3000, t);
		Handshake; WaitFor(opened, 1, 2000);
		SendLong(1000);
		UnitAssert.True(WaitLen(1004, 2000), "ответ");
		UnitAssert.EqualInt(1, t.whole, "одно целое сообщение");
		UnitAssert.EqualInt(1000, t.asm.len, "длина");
		ok := TRUE;
		FOR i := 0 TO 999 DO IF rx[4 + i] MOD 256 # 65 + i MOD 26 THEN ok := FALSE END END;
		UnitAssert.True(ok, "содержимое без искажений");
		UnitAssert.EqualInt(0, t.bad, "порядок цел");
		UnitAssert.EqualInt(0, bridge.lost, "ничего не потеряно");
		UnitAssert.EqualInt(0, t.Dropped(), "ящик не отбросил");
		CloseClient; WaitFor(closed, 1, 2000);
		Pump(20); UnitAssert.True(t.done, "задача кончилась")
	END TestTaskLong;

	PROCEDURE TestTaskTooLong*;
	(* длиннее maxLen — закрытие 1009, ничего в ящик *)
		VAR t: TaskBig;
	BEGIN
		StartBig(64, 500, t);
		Handshake; WaitFor(opened, 1, 2000);
		SendLong(1000); Pump(50);
		UnitAssert.EqualInt(0, t.whole, "не принято");
		UnitAssert.EqualInt(0, bridge.lost, "не потеря, а отказ")
	END TestTaskTooLong;

	PROCEDURE TestTaskRingOverflow*;
	(* кольцо задачи на 2 письма: куски сверх него отброшены и посчитаны в Dropped задачи, обрывок не собран,
		следующее короткое письмо проходит *)
		VAR t: TaskBig;
	BEGIN
		StartBig(2, 3000, t);
		Handshake; WaitFor(opened, 1, 2000);
		SendLong(1000); Pump(50);
		UnitAssert.EqualInt(0, bridge.lost, "ящик ActorV принял все куски");
		UnitAssert.True(t.Dropped() >= 1, "кольцо задачи отбросило куски");
		UnitAssert.EqualInt(0, t.whole, "обрывок не собран");
		SendText(104);
		UnitAssert.True(WaitLen(7, 2000), "короткое проходит");
		UnitAssert.EqualInt(1, letters, "письмо")
	END TestTaskRingOverflow;

	PROCEDURE TestTaskLostCounted*;
	(* адресат-задача не жив: длинное сообщение в lost один раз, а не по куску *)
		VAR t: TaskBig;
	BEGIN
		StartBig(64, 3000, t);
		UnitAssert.True(VT.Stop(ref), "остановка"); Pump(5);
		Handshake;
		SendLong(1000); Pump(50);
		UnitAssert.EqualInt(2, bridge.lost, "Opened и длинное сообщение: по одному")
	END TestTaskLostCounted;

	PROCEDURE Piece (VAR c: WebWsActor.Chunk; seq, len: INTEGER; last: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		c.id := 1; c.seq := seq; c.len := len; c.last := last; c.binary := FALSE;
		FOR i := 0 TO len - 1 DO c.data[i] := S.VAL(BYTE, 65 + (seq * 10 + i) MOD 26) END
	END Piece;

	PROCEDURE TestAssembleDamaged*;
	(* порча потока кусков: потерян кусок, неверный порядок, дубликат, не влезает; после порчи работа с seq 0 *)
		VAR a: WebWsActor.Asm; c: WebWsActor.Chunk; buf: ARRAY 64 OF BYTE; small: ARRAY 15 OF BYTE;
	BEGIN
		WebWsActor.Clear(a);
		(* целое *)
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "0");
		Piece(c, 1, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "1");
		Piece(c, 2, 5, TRUE); UnitAssert.EqualInt(WebWsActor.done, WebWsActor.Assemble(a, c, buf), "2 последний");
		UnitAssert.EqualInt(25, a.len, "длина"); UnitAssert.EqualInt(0, a.broken, "цело");
		(* потерян кусок 1 *)
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "потеря: 0");
		Piece(c, 2, 5, TRUE); UnitAssert.EqualInt(WebWsActor.badOrder, WebWsActor.Assemble(a, c, buf), "потеря: 2");
		UnitAssert.EqualInt(1, a.broken, "прервано");
		(* хвост после порчи игнорируется, пока нет seq 0 *)
		Piece(c, 3, 5, TRUE); UnitAssert.EqualInt(WebWsActor.badOrder, WebWsActor.Assemble(a, c, buf), "хвост");
		UnitAssert.EqualInt(1, a.broken, "не считается дважды");
		(* неверный порядок: 1 раньше 0 *)
		Piece(c, 1, 10, FALSE); UnitAssert.EqualInt(WebWsActor.badOrder, WebWsActor.Assemble(a, c, buf), "1 раньше 0");
		(* дубликат куска 1: сборка брошена *)
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "дубль: 0");
		Piece(c, 1, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "дубль: 1");
		UnitAssert.EqualInt(WebWsActor.badOrder, WebWsActor.Assemble(a, c, buf), "дубль: 1 снова");
		UnitAssert.EqualInt(2, a.broken, "дубль прервал сборку");
		(* потерян последний кусок: следующее сообщение начинается с 0 и прерывает начатое *)
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "новое: 0");
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, buf), "новое: 0 после обрыва");
		UnitAssert.EqualInt(3, a.broken, "обрыв без последнего куска");
		Piece(c, 1, 10, TRUE); UnitAssert.EqualInt(WebWsActor.done, WebWsActor.Assemble(a, c, buf), "после порчи собирается");
		UnitAssert.EqualInt(20, a.len, "длина после порчи");
		(* не влезает в буфер *)
		Piece(c, 0, 10, FALSE); UnitAssert.EqualInt(WebWsActor.more, WebWsActor.Assemble(a, c, small), "малый: 0");
		Piece(c, 1, 10, TRUE); UnitAssert.EqualInt(WebWsActor.tooBig, WebWsActor.Assemble(a, c, small), "малый: не влезло")
	END TestAssembleDamaged;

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
