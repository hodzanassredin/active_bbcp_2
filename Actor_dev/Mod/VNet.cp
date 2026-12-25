MODULE Actor_devVNet;
(** Тесты сети виртуальных акторов (ActorVNet, шаг 5; опытный модуль).
	Один процесс играет оба узла: провод-ловушка Cap запоминает кадры, затем
	узел «становится» получателем (Leave, Join под другим именем) и отдаёт
	кадры Deliver. Порча — переменные среды VNET_MUT (ActorVNet.mutations) и
	VGRAIN_MUT (ActorVGrain.mutations). Кластер по TCP — tools/test-vcluster.sh. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VN := ActorVNet, ActorVHash, Services, UnitAssert;

	CONST maxCap = 64;

	TYPE
		Acc = RECORD (VG.State) n, sum: INTEGER END;
		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Gappy = RECORD (ActorV.Msg) b: BYTE; x: INTEGER; s: ARRAY 8 OF CHAR END;	(* заполнитель 1..3 *)
		Q = RECORD (ActorV.Msg) END;
		(* версии одного письма: старая и новая раскладка (ADR 0193) *)
		AddOld = RECORD (ActorV.Msg) x: INTEGER END;
		AddNew = RECORD (ActorV.Msg) x, y: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Acc END;

		Cap = POINTER TO RECORD (VN.Wire)
			n: INTEGER;
			to: ARRAY maxCap OF VN.Name;
			len: ARRAY maxCap OF INTEGER;
			b: ARRAY maxCap OF POINTER TO ARRAY OF BYTE
		END;

	VAR
		accs: VG.Kind; mem: VG.MemStore; sample: Acc; none: VG.NoTemp;
		cap: Cap;
		lastGap: ARRAY 4 OF BYTE; lastS: ARRAY 8 OF CHAR; gaps: INTEGER;
		olds, news, lastX, lastY: INTEGER;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Add DO INC(s.n); INC(s.sum, m.x)
		| m: Gappy DO INC(gaps); lastS := m.s$; INC(s.sum, m.x)
		| m: AddOld DO INC(olds); lastX := m.x
		| m: AddNew DO INC(news); lastX := m.x; lastY := m.y
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

	PROCEDURE (c: Cap) Send (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF c.n = maxCap THEN RETURN FALSE END;
		i := c.n; INC(c.n);
		c.to[i] := to$; c.len[i] := len;
		IF (c.b[i] = NIL) OR (LEN(c.b[i]) < len) THEN NEW(c.b[i], len) END;
		SYSTEM.MOVE(SYSTEM.ADR(b[0]), SYSTEM.ADR(c.b[i][0]), len);
		RETURN TRUE
	END Send;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		REPEAT n := ActorV.Run(-1) UNTIL ActorV.Ready() = 0
	END Drain;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Num (IN s: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr(s); Console.WriteStr(d); Console.WriteLn
	END Num;

	PROCEDURE Be (IN me, other: ARRAY OF CHAR);
	(* этот процесс — узел me, второй член — other (жив) *)
		VAR ch: BOOLEAN;
	BEGIN
		VN.Leave; VN.Join(me, cap); ch := VN.SetAlive(other, TRUE); ch := VN.Rebalance() >= 0;
		cap.n := 0	(* кадры снимков прошлых тестов не нужны *)
	END Be;

	PROCEDURE KeyOn (IN node: ARRAY OF CHAR; from: LONGINT): LONGINT;
	(* первый ключ >= from, владелец которого node *)
		VAR o: VN.Name;
	BEGIN
		LOOP VN.OwnerOf(from, o); IF o = node THEN RETURN from END; INC(from) END
	END KeyOn;

	PROCEDURE State (IN id: VG.Id; OUT a: Acc);
		VAR g: Get; m: Add;
	BEGIN
		IF ~VG.With(id, g) THEN
			m.x := 0; UnitAssert.True(VG.Tell(id, m), "подъём"); Drain;
			UnitAssert.True(VG.With(id, g), "актор поднят"); DEC(g.a.n)
		END;
		a := g.a
	END State;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		VN.mutations := EnvMut("VNET_MUT"); VG.mutations := EnvMut("VGRAIN_MUT");
		IF accs = NIL THEN
			mem := VG.NewMemStore();
			VG.RegisterKind("vnacc", sample, none, mem, accs, res); ASSERT(res = VG.ok, 100);
			NEW(cap)
		END;
		cap.n := 0
	END Setup;

	PROCEDURE Teardown*;
		VAR o: AddOld; w: AddNew; res: INTEGER;
	BEGIN
		Drain; VN.Leave; VN.mutations := {}; VG.mutations := {};
		VN.Upgrade(o, w, NIL, res); VN.Downgrade(w, o, NIL, res)
	END Teardown;

	PROCEDURE Up (IN old: ActorV.Msg; VAR new: ActorV.Msg): BOOLEAN;
	BEGIN
		IF old(AddOld).x < 0 THEN RETURN FALSE END;
		new(AddNew).x := old(AddOld).x; new(AddNew).y := 7;
		RETURN TRUE
	END Up;

	PROCEDURE Down (IN new: ActorV.Msg; VAR old: ActorV.Msg): BOOLEAN;
	BEGIN
		old(AddOld).x := new(AddNew).x + new(AddNew).y; RETURN TRUE
	END Down;

	(* --- маршрут ---------------------------------------------------------------------- *)

	PROCEDURE TestBucketSameOnBothWidths*;
	(* значения — с amd64; test32 проверяет те же на i386 *)
	BEGIN
		UnitAssert.EqualInt(VN.Bucket(0), VN.Bucket(0), "детерминированно");
		UnitAssert.True((VN.Bucket(-1) >= 0) & (VN.Bucket(-1) < VN.buckets), "отрицательный ключ");
		UnitAssert.EqualInt(0, VN.Bucket(0), "корзина 0");
		UnitAssert.EqualInt(2137, VN.Bucket(123456789012345), "корзина большого ключа");
		UnitAssert.EqualInt(1224, VN.Bucket(-987654321), "корзина отрицательного")
	END TestBucketSameOnBothWidths;

	PROCEDURE TestWeightGolden*;
	(* вес ActorVHash не меняется: от него зависит, где лежат ключи кластера *)
	BEGIN
		UnitAssert.EqualInt(12423882438687911, ActorVHash.Weight("A", "vgrain", "0"), "вес A/vgrain/0");
		UnitAssert.EqualInt(43154935341047581, ActorVHash.Weight("node-2", "vgrain", "4095"), "вес node-2/vgrain/4095");
		UnitAssert.True(ActorVHash.Weight("A", "vgrain", "1") # ActorVHash.Weight("A", "vgrain1", ""), "границы строк в весе")
	END TestWeightGolden;

	PROCEDURE TestOwnerIsMaxWeight*;
	(* владелец корзины — наибольший вес рандеву-хеша ActorVHash *)
		VAR b: INTEGER; key: LONGINT; o: VN.Name; s: ARRAY 12 OF CHAR; wa, wb: LONGINT; want: VN.Name; bad: INTEGER;
	BEGIN
		Be("A", "B"); bad := 0;
		FOR key := 1 TO 200 DO
			b := VN.Bucket(key); Strings.IntToString(b, s);
			wa := ActorVHash.Weight("A", "vgrain", s); wb := ActorVHash.Weight("B", "vgrain", s);
			IF (wa > wb) OR (wa = wb) THEN want := "A" ELSE want := "B" END;
			VN.OwnerOf(key, o); IF o # want THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "владелец по наибольшему весу");
		UnitAssert.True((VN.Owned() > VN.buckets DIV 4) & (VN.Owned() < 3 * VN.buckets DIV 4), "корзины поделены")
	END TestOwnerIsMaxWeight;

	PROCEDURE TestDeadMemberOwnsNothing*;
		VAR ch: BOOLEAN;
	BEGIN
		Be("A", "B");
		ch := VN.SetAlive("B", FALSE); ch := VN.Rebalance() >= 0;
		UnitAssert.EqualInt(VN.buckets, VN.Owned(), "мёртвый член без корзин");
		ch := VN.SetAlive("B", TRUE); ch := VN.Rebalance() >= 0;
		UnitAssert.True(VN.Owned() < VN.buckets, "ожил — корзины вернулись")
	END TestDeadMemberOwnsNothing;

	(* --- кадр ------------------------------------------------------------------------- *)

	PROCEDURE TestLettersToOtherNodeOneFramePerPass*;
		VAR key: LONGINT; id: VG.Id; m: Add; i, f: INTEGER; a: Acc;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 1000); VG.IdOf(accs, key, id);
		m.x := 2;
		FOR i := 1 TO 100 DO UnitAssert.True(VG.Tell(id, m), "Tell чужому ключу") END;
		Drain;
		UnitAssert.True(~(VG.Active(id)), "здесь не поднят");
		f := VN.Flush();
		UnitAssert.EqualInt(1, cap.n, "один кадр за проход на 100 писем");
		UnitAssert.True(cap.to[0] = "B", "кадр — владельцу");
		Be("B", "A");
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		State(id, a);
		UnitAssert.EqualInt(100, a.n, "все письма доставлены");
		UnitAssert.EqualInt(200, a.sum, "байты писем целы")
	END TestLettersToOtherNodeOneFramePerPass;

	PROCEDURE TestHugeRecordLengthDropped*;
	(* длина записи около MAX(INTEGER): pos + recHead + ln переполнялось, проверка проходила — чтение за 2 Гб до кадра *)
		VAR b: ARRAY 64 OF BYTE; a: SYSTEM.ADDRESS; d: LONGINT;
	BEGIN
		Be("A", "B");
		a := SYSTEM.ADR(b[0]);
		SYSTEM.PUT(a, 564E4631H); SYSTEM.PUT(a + 4, 2); SYSTEM.PUT(a + 8, 0); SYSTEM.PUT(a + 12, 0);
		SYSTEM.PUT(a + 16, LONG(0)); SYSTEM.PUT(a + 24, 0); SYSTEM.PUT(a + 28, MAX(INTEGER) - 10);
		d := VN.dropped; VN.Deliver(b, 0, 48);
		UnitAssert.True(VN.dropped > d, "испорченный кадр отброшен");
		SYSTEM.PUT(a + 24, -1); SYSTEM.PUT(a + 28, 0);	(* отрицательный вид *)
		d := VN.dropped; VN.Deliver(b, 0, 48);
		UnitAssert.True(VN.dropped > d, "отрицательный вид отброшен")
	END TestHugeRecordLengthDropped;

	PROCEDURE TestGapsZeroedAndUsedLength*;
	(* заполнитель — нули; строка — только занятая часть *)
		VAR key: LONGINT; id: VG.Id; g: Gappy; f, i, pos, ln, kt: INTEGER; a: SYSTEM.ADDRESS; bad: BOOLEAN; x: BYTE;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 5000); VG.IdOf(accs, key, id);
		FOR i := 0 TO SIZE(Gappy) - 1 DO SYSTEM.PUT(SYSTEM.ADR(g) + i, SHORT(SHORT(-1))) END;	(* мусор *)
		g.b := 7; g.x := 9; g.s := "ok";
		UnitAssert.True(VG.Tell(id, g), "Tell"); f := VN.Flush();
		UnitAssert.EqualInt(1, cap.n, "кадр");
		(* последняя запись кадра — письмо *)
		a := SYSTEM.ADR(cap.b[0][0]); pos := 16; bad := FALSE;
		LOOP
			SYSTEM.GET(a + pos + 8, kt); SYSTEM.GET(a + pos + 12, ln);
			IF kt DIV 65536 # 0 THEN EXIT END;
			pos := pos + 16 + (ln + 3) DIV 4 * 4
		END;
		FOR i := 1 TO 3 DO SYSTEM.GET(a + pos + 16 + i, x); IF x # 0 THEN bad := TRUE END END;
		UnitAssert.True(~(bad), "заполнитель обнулён");
		UnitAssert.True(ln < SIZE(Gappy), "строка — занятая часть");
		Be("B", "A"); gaps := 0;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(1, gaps, "доставлено");
		UnitAssert.True(lastS = "ok", "строка цела")
	END TestGapsZeroedAndUsedLength;

	PROCEDURE TestFrameSelfContainedDictionary*;
	(* второй кадр читается без первого: словарь в каждом кадре *)
		VAR key: LONGINT; id: VG.Id; m: Add; f: INTEGER; a: Acc;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 9000); VG.IdOf(accs, key, id);
		m.x := 1; UnitAssert.True(VG.Tell(id, m), "1"); f := VN.Flush();
		m.x := 5; UnitAssert.True(VG.Tell(id, m), "2"); f := VN.Flush();
		UnitAssert.EqualInt(2, cap.n, "два кадра");
		Be("B", "A");
		VN.Deliver(cap.b[1]^, 0, cap.len[1]); Drain;
		State(id, a);
		UnitAssert.EqualInt(5, a.sum, "второй кадр сам по себе")
	END TestFrameSelfContainedDictionary;

	PROCEDURE TestLayoutMismatchRejectsType*;
	(* отпечаток типа в словаре кадра другой — письма этого типа отвергнуты *)
		VAR key: LONGINT; id: VG.Id; m: Add; f, pos, kt, ln, lay: INTEGER; a: SYSTEM.ADDRESS; s: Acc; b0: LONGINT;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 13000); VG.IdOf(accs, key, id);
		m.x := 3; UnitAssert.True(VG.Tell(id, m), "Tell"); f := VN.Flush();
		a := SYSTEM.ADR(cap.b[0][0]); pos := 16;
		LOOP	(* запись словаря типа: вид 0, opType = 2 *)
			SYSTEM.GET(a + pos + 8, kt); SYSTEM.GET(a + pos + 12, ln);
			IF kt = 2 THEN EXIT END;
			pos := pos + 16 + (ln + 3) DIV 4 * 4
		END;
		SYSTEM.GET(a + pos + 16, lay); SYSTEM.PUT(a + pos + 16, lay + 1);
		Be("B", "A"); b0 := VN.badLayout;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(1, SHORT(VN.badLayout - b0), "письмо отвергнуто");
		State(id, s); UnitAssert.EqualInt(0, s.sum, "не доставлено")
	END TestLayoutMismatchRejectsType;

	PROCEDURE TestCountMatchesRecords*;
		VAR key: LONGINT; id: VG.Id; m: Add; f, i: INTEGER; r0, d0: LONGINT;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 17000); VG.IdOf(accs, key, id); m.x := 1;
		FOR i := 1 TO 10 DO UnitAssert.True(VG.Tell(id, m), "Tell") END; f := VN.Flush();
		Be("B", "A"); r0 := VN.received; d0 := VN.dropped;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(10, SHORT(VN.received - r0), "принято 10");
		UnitAssert.EqualInt(0, SHORT(VN.dropped - d0), "ничего не потеряно")
	END TestCountMatchesRecords;

	PROCEDURE TestRequestToRemoteRefused*;
		VAR key: LONGINT; id: VG.Id; q: Q; a: Add;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 21000); VG.IdOf(accs, key, id);
		UnitAssert.True(~(VG.Ask(id, q, 10, a)), "Ask чужому ключу");
		UnitAssert.EqualInt(VG.remote, VG.lastRes, "отказ remote")
	END TestRequestToRemoteRefused;

	(* --- версии писем (ADR 0193) ------------------------------------------------------- *)

	PROCEDURE TestUpgradeOnReceive*;
	(* старый узел шлёт старый тип; новый узел с Upgrade получает новый тип *)
		VAR key: LONGINT; id: VG.Id; o: AddOld; w: AddNew; f, res: INTEGER; u0: LONGINT;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 25000); VG.IdOf(accs, key, id);
		o.x := 3; UnitAssert.True(VG.Tell(id, o), "Tell"); f := VN.Flush();
		Be("B", "A"); VN.Upgrade(o, w, Up, res); UnitAssert.EqualInt(VN.upOk, res, "Upgrade");
		olds := 0; news := 0; u0 := VN.upgraded;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(0, olds, "старый тип до обработчика не дошёл");
		UnitAssert.EqualInt(1, news, "новый тип доставлен");
		UnitAssert.EqualInt(3, lastX, "поле перенесено"); UnitAssert.EqualInt(7, lastY, "новое поле заполнено");
		UnitAssert.EqualInt(1, SHORT(VN.upgraded - u0), "счётчик перевода")
	END TestUpgradeOnReceive;

	PROCEDURE TestUpgradeRefused*;
	(* перевод отказал — письмо не доставлено, badUpgrade *)
		VAR key: LONGINT; id: VG.Id; o: AddOld; w: AddNew; f, res: INTEGER; b0: LONGINT;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 27000); VG.IdOf(accs, key, id);
		o.x := -1; UnitAssert.True(VG.Tell(id, o), "Tell"); f := VN.Flush();
		Be("B", "A"); VN.Upgrade(o, w, Up, res);
		olds := 0; news := 0; b0 := VN.badUpgrade;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(0, olds + news, "не доставлено");
		UnitAssert.EqualInt(1, SHORT(VN.badUpgrade - b0), "отказ перевода сосчитан")
	END TestUpgradeRefused;

	PROCEDURE TestUpgradeBadType*;
		VAR o: AddOld; w: AddNew; res: INTEGER;
	BEGIN
		VN.Upgrade(o, o, Up, res); UnitAssert.EqualInt(VN.upBadType, res, "тот же тип");
		VN.Downgrade(w, w, Down, res); UnitAssert.EqualInt(VN.upBadType, res, "тот же тип при отправке")
	END TestUpgradeBadType;

	PROCEDURE TestDowngradeOnSend*;
	(* новый узел с Downgrade шлёт старый тип; старый узел (без переводов) его понимает *)
		VAR key: LONGINT; id: VG.Id; o: AddOld; w: AddNew; f, res: INTEGER;
	BEGIN
		Be("A", "B"); VN.Downgrade(w, o, Down, res); UnitAssert.EqualInt(VN.upOk, res, "Downgrade");
		key := KeyOn("B", 29000); VG.IdOf(accs, key, id);
		w.x := 5; w.y := 2; UnitAssert.True(VG.Tell(id, w), "Tell"); f := VN.Flush();
		VN.Downgrade(w, o, NIL, res);
		Be("B", "A"); olds := 0; news := 0;
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		UnitAssert.EqualInt(1, olds, "старый узел получил старый тип");
		UnitAssert.EqualInt(0, news, "нового типа нет");
		UnitAssert.EqualInt(7, lastX, "перевод при отправке")
	END TestDowngradeOnSend;

	PROCEDURE TestHelloDuringRollingUpgrade*;
	(* новый узел объявляет новый тип; пока стоит Downgrade, его отпечаток равен отпечатку старого узла *)
		VAR o: AddOld; w: AddNew; res, fpOld, fpNew: INTEGER;
	BEGIN
		VN.Declare(o, res); UnitAssert.EqualInt(ActorV.ok, res, "Declare старого");
		fpOld := VN.Fingerprint();
		VN.Declare(w, res); UnitAssert.EqualInt(ActorV.ok, res, "Declare нового");
		fpNew := VN.Fingerprint();
		UnitAssert.True(fpNew # fpOld, "новый тип меняет отпечаток");
		VN.Downgrade(w, o, Down, res);
		UnitAssert.EqualInt(fpOld, VN.Fingerprint(), "с Downgrade — отпечаток старого узла");
		VN.Downgrade(w, o, NIL, res);
		UnitAssert.EqualInt(fpNew, VN.Fingerprint(), "Downgrade снят — отпечаток нового")
	END TestHelloDuringRollingUpgrade;

	PROCEDURE TestUpgradeNoAllocations*;
	(* приём со старым типом и переводом — без выделений *)
		VAR key: LONGINT; id: VG.Id; o: AddOld; w: AddNew; f, res, j, i: INTEGER; a0, a1: LONGINT; ok: BOOLEAN;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 31000); VG.IdOf(accs, key, id);
		o.x := 1; FOR i := 1 TO 1000 DO ok := VG.Tell(id, o) END; f := VN.Flush();
		Be("B", "A"); VN.Upgrade(o, w, Up, res);
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		news := 0; a0 := Kernel.AllocCount();
		FOR j := 0 TO 9 DO VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(10000, news, "все переведены");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "перевод без выделений")
	END TestUpgradeNoAllocations;

	(* --- рукопожатие ------------------------------------------------------------------ *)

	PROCEDURE TestHelloFingerprint*;
		VAR b: ARRAY 256 OF BYTE; len, w, fp: INTEGER; peer: VN.Name;
	BEGIN
		Be("A", "B");
		VN.HelloFrame(b, len);
		UnitAssert.True(VN.Accept(b, len, peer, w), "свой отпечаток принят");
		UnitAssert.True(peer = "A", "имя узла");
		UnitAssert.EqualInt(SIZE(SYSTEM.ADDRESS), w, "ширина адреса");
		SYSTEM.GET(SYSTEM.ADR(b[8]), fp); SYSTEM.PUT(SYSTEM.ADR(b[8]), fp + 1);
		UnitAssert.True(~(VN.Accept(b, len, peer, w)), "другой отпечаток отвергнут")
	END TestHelloFingerprint;

	(* --- переезд ---------------------------------------------------------------------- *)

	PROCEDURE TestRangeMoveCopiesSnapshots*;
	(* узел A один, 200 ключей; вступает B: ключи B уходят снимками и
	   поднимаются у B с тем же состоянием; у A их снимков больше нет *)
		CONST nk = 200;
		VAR i, moved, f, gone, left, pos: INTEGER; id: VG.Id; m: Add; s: Acc; key: LONGINT; o: VN.Name; ch: BOOLEAN;
	BEGIN
		VN.Leave; VN.Join("A", cap);
		FOR i := 0 TO nk - 1 DO VG.IdOf(accs, 300000 + i, id); m.x := i; UnitAssert.True(VG.Tell(id, m), "Tell") END;
		Drain;
		FOR i := 0 TO nk - 1 DO VG.IdOf(accs, 300000 + i, id); IF i MOD 2 = 0 THEN ch := VG.Passivate(id) END END;	(* половина — в хранилище *)
		ch := VN.SetAlive("B", TRUE);
		moved := VN.Rebalance();
		gone := 0; FOR i := 0 TO nk - 1 DO VN.OwnerOf(300000 + i, o); IF o = "B" THEN INC(gone) END END;
		UnitAssert.True(gone > nk DIV 5, "часть ключей ушла B");
		UnitAssert.True(moved >= gone, "переехали все ушедшие (и ключи прошлых тестов)");
		UnitAssert.True(cap.n >= 1, "кадр снимков");
		left := 0; pos := 0;
		WHILE VG.NextStored(accs, pos, key) DO IF (key >= 300000) & (key < 300000 + nk) & ~VN.Here(key) THEN INC(left) END END;
		UnitAssert.EqualInt(0, left, "у A снимков ушедших нет");
		VN.Leave; VN.Join("B", cap); ch := VN.SetAlive("A", TRUE);	(* без Rebalance: кадры ещё в cap *)
		FOR f := 0 TO cap.n - 1 DO VN.Deliver(cap.b[f]^, 0, cap.len[f]) END;
		FOR i := 0 TO nk - 1 DO
			IF VN.Here(300000 + i) THEN
				VG.IdOf(accs, 300000 + i, id); State(id, s);
				UnitAssert.EqualInt(i, s.sum, "состояние переехало")
			END
		END
	END TestRangeMoveCopiesSnapshots;

	(* --- выделения -------------------------------------------------------------------- *)

	PROCEDURE TestProcNoAllocationsOnHotPath*;
	(* 10 000 писем чужим ключам и Flush за проход, затем приём кадра: ни одного объекта кучи *)
		CONST n = 10000;
		VAR i, j, f: INTEGER; a0, a1: LONGINT; m: Add; id: VG.Id; key: LONGINT; s: ARRAY 24 OF CHAR; ok: BOOLEAN;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 700000); VG.IdOf(accs, key, id); m.x := 1;
		FOR j := 0 TO 11 DO
			IF j = 2 THEN a0 := Kernel.AllocCount() END;
			cap.n := 0;
			FOR i := 0 TO n - 1 DO ok := VG.Tell(id, m) END;
			f := VN.Flush()
		END;
		a1 := Kernel.AllocCount();
		Strings.IntToString(a1 - a0, s); Console.WriteStr("VNet send allocs="); Console.WriteStr(s); Console.WriteLn;
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "отправка без выделений");
		Be("B", "A");
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		a0 := Kernel.AllocCount();
		FOR j := 0 TO 9 DO VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "приём без выделений")
	END TestProcNoAllocationsOnHotPath;

	PROCEDURE TestProcBenchHotPath*;
	(* замер горячего пути (ADR 0204): письма чужому ключу и Flush, затем приём кадра; печать нс на письмо *)
		CONST n = 10000; passes = 300;
		VAR i, j, f: INTEGER; t0, t1: LONGINT; m: Add; id: VG.Id; key: LONGINT; ok: BOOLEAN;
	BEGIN
		Be("A", "B");
		key := KeyOn("B", 700000); VG.IdOf(accs, key, id); m.x := 1;
		t0 := Services.Ticks();
		FOR j := 1 TO passes DO
			cap.n := 0;
			FOR i := 0 TO n - 1 DO ok := VG.Tell(id, m) END;
			f := VN.Flush()
		END;
		t1 := Services.Ticks();
		Num("BENCH vnet send ns/letter=", (t1 - t0) * 1000000 DIV (LONG(n) * passes));
		Be("B", "A");
		VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		t0 := Services.Ticks();
		FOR j := 1 TO passes DO VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain END;
		t1 := Services.Ticks();
		Num("BENCH vnet recv ns/letter=", (t1 - t0) * 1000000 DIV (LONG(n) * passes));
		UnitAssert.True(VN.received >= LONG(n) * passes, "письма приняты")
	END TestProcBenchHotPath;

END Actor_devVNet.
