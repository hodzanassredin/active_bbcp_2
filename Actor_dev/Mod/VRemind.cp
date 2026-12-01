MODULE Actor_devVRemind;
(** Тесты напоминаний виртуальных акторов (ActorVRemind, шаг 6; опытный
	модуль) и таймера ActorVGrain.After. Часы — свои (TClock): время
	двигает тест. Порча — переменные среды VREMIND_MUT
	(ActorVRemind.mutations), VGRAIN_MUT (ActorVGrain.mutations) и VNET_MUT
	(ActorVNet.mutations). Кластер — один процесс играет оба узла (как
	Actor_devVNet): провод-ловушка запоминает кадры, узел «становится»
	другим и отдаёт их Deliver. Убийство процесса — tools/vremind-crash.sh. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Services, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VR := ActorVRemind, VN := ActorVNet, UnitAssert;

	CONST maxCap = 64; maxKey = 4096; t0 = 1000000000000;

	TYPE
		Acc = RECORD (VG.State) lastDue: LONGINT; got, lastNo, pings, pad: INTEGER END;
		Re = RECORD (ActorV.Msg) no, ms: INTEGER END;	(* зарегистрировать из обработчика *)
		Cx = RECORD (ActorV.Msg) no: INTEGER END;	(* снять из обработчика *)
		Ping = RECORD (ActorV.Msg) x: INTEGER END;

		TClock = POINTER TO RECORD (VR.Clock) t: LONGINT END;

		Cap = POINTER TO RECORD (VN.Wire)
			n: INTEGER;
			to: ARRAY maxCap OF VN.Name;
			len: ARRAY maxCap OF INTEGER;
			b: ARRAY maxCap OF POINTER TO ARRAY OF BYTE
		END;

	VAR
		kind: VG.Kind; ast, rst: VG.MemStore; sample: Acc; none: VG.NoTemp;
		clk: TClock; cap: Cap;
		hits: ARRAY maxKey OF INTEGER;
		order: ARRAY 64 OF LONGINT; nOrder: INTEGER;
		pings: INTEGER;
		nextKey: LONGINT;

	PROCEDURE (c: TClock) Now (): LONGINT;
	BEGIN
		RETURN c.t
	END Now;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR ok: BOOLEAN;
	BEGIN
		WITH m: VR.Reminder DO
			INC(s.got); s.lastNo := m.no; s.lastDue := m.due;
			IF (self.key >= 0) & (self.key < maxKey) THEN INC(hits[self.key]) END;
			IF nOrder < LEN(order) THEN order[nOrder] := self.key; INC(nOrder) END
		| m: Re DO ok := VR.Register(self, m.no, m.ms, 0)
		| m: Cx DO ok := VR.Cancel(self, m.no)
		| m: Ping DO INC(s.pings); INC(pings)
		ELSE
		END
	END Handle;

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

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		REPEAT n := ActorV.Run(-1) UNTIL ActorV.Ready() = 0
	END Drain;

	PROCEDURE Pump;
		VAR n: INTEGER;
	BEGIN
		n := VR.Fire(-1); Drain
	END Pump;

	PROCEDURE Advance (ms: INTEGER);
	BEGIN
		INC(clk.t, ms); Pump
	END Advance;

	PROCEDURE NewId (OUT id: VG.Id);
	BEGIN
		VG.IdOf(kind, nextKey, id); INC(nextKey); hits[id.key] := 0
	END NewId;

	PROCEDURE Restart;
	(* процесс напоминаний упал и поднялся с тем же хранилищем *)
	BEGIN
		VR.Abandon; VR.Open(rst, clk)
	END Restart;

	PROCEDURE Setup*;
		VAR res, i: INTEGER;
	BEGIN
		VR.mutations := EnvMut("VREMIND_MUT"); VG.mutations := EnvMut("VGRAIN_MUT"); VN.mutations := EnvMut("VNET_MUT");
		IF kind = NIL THEN
			ast := VG.NewMemStore();
			VG.RegisterKind("rmacc", sample, none, ast, kind, res); ASSERT(res = VG.ok, 100);
			NEW(clk); NEW(cap); nextKey := 1
		END;
		IF nextKey > maxKey - 300 THEN nextKey := 1 END;
		FOR i := 0 TO maxKey - 1 DO hits[i] := 0 END;
		nOrder := 0; pings := 0; cap.n := 0;
		VN.Leave;
		clk.t := t0;
		rst := VG.NewMemStore(); VR.SetWheel(1000, 2); VR.Open(rst, clk)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		VR.Abandon; VN.Leave;
		VR.mutations := {}; VG.mutations := {}; VN.mutations := {}
	END Teardown;

	(* --- срабатывание --------------------------------------------------------------- *)

	PROCEDURE TestNearReminderFiresOnceAtDue*;
		VAR id: VG.Id; due, per: LONGINT;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 1, 500, 0), "регистрация");
		Pump; UnitAssert.EqualInt(0, hits[id.key], "рано");
		Advance(400); UnitAssert.EqualInt(0, hits[id.key], "ещё рано");
		Advance(200); UnitAssert.EqualInt(1, hits[id.key], "в срок — письмо");
		Advance(1000); Advance(1000);
		UnitAssert.EqualInt(1, hits[id.key], "разовое — один раз");
		UnitAssert.True(~VR.Get(id, 1, due, per), "разовое снято после письма")
	END TestNearReminderFiresOnceAtDue;

	PROCEDURE TestFarReminderFiresFromWheel*;
	(* срок далеко за окном памяти: вход ждёт в корзине хранилища *)
		VAR id: VG.Id; i: INTEGER;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 2, 60000, 0), "регистрация");
		Pump; UnitAssert.EqualInt(0, VR.Near(), "дальнее не в памяти");
		FOR i := 1 TO 5 DO Advance(10000) END;
		UnitAssert.EqualInt(0, hits[id.key], "рано");
		Advance(10000);
		UnitAssert.EqualInt(1, hits[id.key], "сработало из корзины")
	END TestFarReminderFiresFromWheel;

	PROCEDURE TestCancelledDoesNotFire*;
		VAR id: VG.Id;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 3, 500, 0), "ближнее");
		UnitAssert.True(VR.Register(id, 4, 5000, 0), "дальнее");
		UnitAssert.EqualInt(2, VR.Count(id), "два");
		UnitAssert.True(VR.Cancel(id, 3), "снято ближнее"); UnitAssert.True(VR.Cancel(id, 4), "снято дальнее");
		UnitAssert.True(~VR.Cancel(id, 4), "второй раз нечего");
		Advance(1000); Advance(5000); Advance(1000);
		UnitAssert.EqualInt(0, hits[id.key], "снятые молчат")
	END TestCancelledDoesNotFire;

	PROCEDURE TestReRegisterMovesDue*;
		VAR id: VG.Id; due, per: LONGINT;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 5, 1500, 0), "первый срок");
		UnitAssert.True(VR.Register(id, 5, 8000, 0), "перенос");
		UnitAssert.EqualInt(1, VR.Count(id), "тот же номер — одно напоминание");
		UnitAssert.True(VR.Get(id, 5, due, per), "есть"); UnitAssert.True(due = t0 + 8000, "срок — новый");
		Advance(3000); UnitAssert.EqualInt(0, hits[id.key], "старый срок не срабатывает");
		Advance(6000); UnitAssert.EqualInt(1, hits[id.key], "новый срок")
	END TestReRegisterMovesDue;

	PROCEDURE TestPeriodicFiresEachPeriod*;
		VAR id: VG.Id; i: INTEGER; due, per: LONGINT;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 6, 1000, 1000), "периодическое");
		FOR i := 1 TO 4 DO Advance(1000) END;
		UnitAssert.EqualInt(4, hits[id.key], "каждую секунду");
		UnitAssert.True(VR.Get(id, 6, due, per), "живо"); UnitAssert.True(per = 1000, "период")
	END TestPeriodicFiresEachPeriod;

	PROCEDURE TestPeriodicDoesNotCatchUp*;
	(* простой 10 периодов: одно письмо, следующий срок — после «сейчас» *)
		VAR id: VG.Id; due, per: LONGINT;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 7, 1000, 1000), "периодическое");
		Advance(10500); Pump; Pump;
		UnitAssert.EqualInt(1, hits[id.key], "одно письмо за простой");
		UnitAssert.True(VR.Get(id, 7, due, per), "живо");
		UnitAssert.True(due = t0 + 11000, "следующий срок — первый после сейчас")
	END TestPeriodicDoesNotCatchUp;

	PROCEDURE TestOrderByDue*;
		VAR ids: ARRAY 10 OF VG.Id; i: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO 9 DO NewId(ids[i]) END;
		FOR i := 0 TO 9 DO UnitAssert.True(VR.Register(ids[i], 1, 950 - i * 100, 0), "регистрация") END;
		Pump; Advance(1000);
		UnitAssert.EqualInt(10, nOrder, "все сработали");
		ok := TRUE;
		FOR i := 0 TO 9 DO IF order[i] # ids[9 - i].key THEN ok := FALSE END END;
		UnitAssert.True(ok, "по порядку сроков")
	END TestOrderByDue;

	PROCEDURE TestOverdueFiresAfterRestart*;
	(* процесс лежал дольше срока: подъём читает корзины с курсора *)
		VAR id: VG.Id;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 8, 30000, 0), "регистрация"); Pump;
		VR.Abandon; INC(clk.t, 40000); VR.Open(rst, clk);
		Pump; UnitAssert.EqualInt(1, hits[id.key], "пропущенное за простой сработало");
		Pump; Restart; Pump; Pump;
		UnitAssert.EqualInt(1, hits[id.key], "и больше не повторяется")
	END TestOverdueFiresAfterRestart;

	PROCEDURE TestFarSurvivesRestart*;
		VAR id: VG.Id; i: INTEGER;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 9, 20000, 5000), "регистрация"); Pump;
		Restart;
		FOR i := 1 TO 4 DO Advance(5000) END;
		UnitAssert.EqualInt(1, hits[id.key], "после подъёма — в срок");
		Restart; Advance(5000);
		UnitAssert.EqualInt(2, hits[id.key], "период тоже пережил подъём")
	END TestFarSurvivesRestart;

	PROCEDURE TestCrashBeforeCommitFiresAgain*;
	(* «хотя бы раз»: письмо ушло, а правка правды — после разбора; падение
	   между ними — письмо повторится; после правки — нет *)
		VAR id: VG.Id; due, per: LONGINT;
	BEGIN
		NewId(id);
		UnitAssert.True(VR.Register(id, 10, 100, 0), "регистрация");
		Advance(200); UnitAssert.EqualInt(1, hits[id.key], "сработало");
		Restart; Pump;
		UnitAssert.EqualInt(2, hits[id.key], "правка не успела — повтор после подъёма");
		Pump; Restart; Pump; Advance(5000);
		UnitAssert.EqualInt(2, hits[id.key], "после правки не повторяется");
		UnitAssert.True(~VR.Get(id, 10, due, per), "снято")
	END TestCrashBeforeCommitFiresAgain;

	PROCEDURE TestRegisterAndCancelFromHandler*;
		VAR id, id2: VG.Id; re: Re; cx: Cx; due, per: LONGINT;
	BEGIN
		NewId(id); NewId(id2);
		re.no := 11; re.ms := 300;
		UnitAssert.True(VG.Tell(id, re), "письмо"); UnitAssert.True(VG.Tell(id2, re), "письмо 2");
		Drain;
		UnitAssert.True(VR.Get(id, 11, due, per), "зарегистрировано обработчиком");
		cx.no := 11; UnitAssert.True(VG.Tell(id2, cx), "снять"); Drain;
		UnitAssert.EqualInt(0, VR.Count(id2), "снято обработчиком");
		Advance(400);
		UnitAssert.EqualInt(1, hits[id.key], "сработало"); UnitAssert.EqualInt(0, hits[id2.key], "снятое молчит")
	END TestRegisterAndCancelFromHandler;

	PROCEDURE TestReminderWakesPassivatedActor*;
		VAR id: VG.Id; ping: Ping;
	BEGIN
		NewId(id);
		ping.x := 1; UnitAssert.True(VG.Tell(id, ping), "поднять"); Drain;
		UnitAssert.True(VR.Register(id, 12, 500, 0), "регистрация");
		UnitAssert.True(VG.Passivate(id), "выгружен"); UnitAssert.True(~VG.Active(id), "не поднят");
		Advance(600);
		UnitAssert.True(VG.Active(id), "напоминание подняло актора");
		UnitAssert.EqualInt(1, hits[id.key], "письмо дошло")
	END TestReminderWakesPassivatedActor;

	PROCEDURE TestAfterSurvivesPassivation*;
	(* таймер ActorVGrain.After выгруженному актору: письмо поднимает его *)
		VAR id: VG.Id; ping: Ping; tid: INTEGER; t: LONGINT;
	BEGIN
		NewId(id);
		ping.x := 1; UnitAssert.True(VG.Tell(id, ping), "поднять"); Drain; pings := 0;
		UnitAssert.True(VG.After(id, 30, ping, tid), "таймер"); UnitAssert.True(tid > 0, "номер");
		UnitAssert.True(VG.Passivate(id), "выгружен");
		t := Services.Ticks() + 2000;
		REPEAT Drain UNTIL (pings > 0) OR (Services.Ticks() > t);
		UnitAssert.EqualInt(1, pings, "письмо таймера дошло после выгрузки");
		UnitAssert.True(VG.Active(id), "актор поднят письмом");
		UnitAssert.True(VG.After(id, 30, ping, tid), "второй таймер");
		UnitAssert.True(ActorV.Cancel(tid), "снят");
		t := Services.Ticks() + 100; REPEAT Drain UNTIL Services.Ticks() > t;
		UnitAssert.EqualInt(1, pings, "снятый таймер молчит")
	END TestAfterSurvivesPassivation;

	PROCEDURE TestNoAllocationsOnHotPath*;
		CONST n = 2000;
		VAR ids: ARRAY n OF VG.Id; i, j: INTEGER; a0, a1: LONGINT; ok: BOOLEAN; s: ARRAY 24 OF CHAR;
	BEGIN
		FOR i := 0 TO n - 1 DO VG.IdOf(kind, 100000 + i, ids[i]) END;
		FOR j := 0 TO 3 DO
			IF j = 2 THEN a0 := Kernel.AllocCount() END;
			FOR i := 0 TO n - 1 DO ok := VR.Register(ids[i], 1, 100 + i MOD 500, 0) END;
			FOR i := 0 TO n - 1 BY 7 DO ok := VR.Cancel(ids[i], 1) END;
			Advance(700); Pump
		END;
		a1 := Kernel.AllocCount();
		Strings.IntToString(a1 - a0, s); Console.WriteStr("VRemind allocs="); Console.WriteStr(s); Console.WriteLn;
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "регистрация, снятие и письма без выделений")
	END TestNoAllocationsOnHotPath;

	PROCEDURE TestLimitPerActor*;
	(* 64 принимаются, 65-е — отказ full; отмена освобождает место; соседний ключ цел *)
		VAR id, nb: VG.Id; i: INTEGER; due, per: LONGINT;
	BEGIN
		NewId(id); NewId(nb);
		UnitAssert.True(VR.Register(nb, 7, 777, 0), "сосед");
		FOR i := 1 TO VR.maxPerActor DO UnitAssert.True(VR.Register(id, i, 1000 + i, 0), "в пределе") END;
		UnitAssert.EqualInt(VR.maxPerActor, VR.Count(id), "64");
		UnitAssert.True(~VR.Register(id, VR.maxPerActor + 1, 5000, 0), "65-е — отказ");
		UnitAssert.EqualInt(VR.full, VR.lastRes, "full");
		UnitAssert.EqualInt(VR.maxPerActor, VR.Count(id), "по-прежнему 64");
		UnitAssert.True(VR.Register(id, 3, 2000, 0), "тот же номер — замена в пределе");
		UnitAssert.True(VR.Cancel(id, 5), "отмена");
		UnitAssert.True(VR.Register(id, VR.maxPerActor + 1, 5000, 0), "место освободилось");
		UnitAssert.EqualInt(VR.maxPerActor, VR.Count(id), "снова 64");
		UnitAssert.EqualInt(1, VR.Count(nb), "сосед — одно");
		UnitAssert.True(VR.Get(nb, 7, due, per) & (due = t0 + 777) & (per = 0), "сосед не испорчен");
		FOR i := 1 TO VR.maxPerActor DO
			IF i # 5 THEN UnitAssert.True(VR.Get(id, i, due, per), "есть") END
		END
	END TestLimitPerActor;

	(* --- кластер ---------------------------------------------------------------------- *)

	PROCEDURE KeyOn (IN node: ARRAY OF CHAR; from: LONGINT): LONGINT;
		VAR o: VN.Name;
	BEGIN
		LOOP VN.OwnerOf(from, o); IF o = node THEN RETURN from END; INC(from) END
	END KeyOn;

	PROCEDURE TestNotFiredForForeignKey*;
	(* состав сменился, переезда ещё не было: чужой ключ здесь не срабатывает и
	   не пересылается письмом *)
		VAR id: VG.Id; key: LONGINT; ch: BOOLEAN; away: LONGINT;
	BEGIN
		VN.Join("A", cap); ch := VN.SetAlive("B", TRUE);
		key := KeyOn("B", 2000); VG.IdOf(kind, key, id); hits[key] := 0;
		UnitAssert.True(~VR.Register(id, 1, 500, 0), "чужой ключ — отказ");
		UnitAssert.EqualInt(VR.remote, VR.lastRes, "remote");
		ch := VN.SetAlive("B", FALSE);
		UnitAssert.True(VR.Register(id, 1, 500, 0), "пока один — здесь");
		ch := VN.SetAlive("B", TRUE); cap.n := 0; away := VR.away;
		Advance(600);
		UnitAssert.EqualInt(0, hits[key], "чужой ключ не сработал здесь");
		UnitAssert.EqualInt(0, cap.n + VN.Flush(), "и не ушёл письмом");
		UnitAssert.True(VR.away > away, "счётчик away");
		UnitAssert.EqualInt(1, VR.Count(id), "запись ждёт переезда")
	END TestNotFiredForForeignKey;

	PROCEDURE TestRebalanceMovesReminders*;
	(* узел A один, напоминания 200 ключей; вступает B — напоминания ключей
	   его корзин уезжают кадром и срабатывают там, остальные — на A *)
		CONST nk = 200;
		VAR i, j, onA, onB: INTEGER; key, out0, in0: LONGINT; id: VG.Id; ch: BOOLEAN; o: VN.Name;
			isB: ARRAY nk OF BOOLEAN;
	BEGIN
		VN.Join("A", cap);
		FOR i := 0 TO nk - 1 DO
			key := 3000 + i; VG.IdOf(kind, key, id); hits[key] := 0;
			UnitAssert.True(VR.Register(id, 1, 5000 + i, 0), "регистрация")
		END;
		Pump;
		ch := VN.SetAlive("B", TRUE); cap.n := 0; out0 := VN.remindOut; in0 := VN.remindIn;
		ch := VN.Rebalance() >= 0;
		onA := 0; onB := 0;
		FOR i := 0 TO nk - 1 DO
			key := 3000 + i; VG.IdOf(kind, key, id); VN.OwnerOf(key, o); isB[i] := o = "B";
			IF isB[i] THEN INC(onB); UnitAssert.EqualInt(0, VR.Count(id), "ушедший ключ без напоминаний")
			ELSE INC(onA); UnitAssert.EqualInt(1, VR.Count(id), "свой ключ — на месте")
			END
		END;
		UnitAssert.True((onA > 20) & (onB > 20), "ключи разошлись");
		UnitAssert.True(VN.remindOut - out0 = onB, "ушло записей = ключей B");
		Advance(6000);
		FOR i := 0 TO nk - 1 DO
			IF isB[i] THEN UnitAssert.EqualInt(0, hits[3000 + i], "ушедший не сработал на A")
			ELSE UnitAssert.EqualInt(1, hits[3000 + i], "свой сработал на A")
			END
		END;
		(* узел B: своё хранилище, кадры A *)
		VR.Abandon; rst := VG.NewMemStore(); VR.Open(rst, clk);
		VN.Leave; VN.Join("B", cap); ch := VN.SetAlive("A", TRUE);
		FOR j := 0 TO cap.n - 1 DO IF cap.to[j] = "B" THEN VN.Deliver(cap.b[j]^, 0, cap.len[j]) END END;
		UnitAssert.True(VN.remindIn - in0 = onB, "принято записей");
		Pump;
		FOR i := 0 TO nk - 1 DO
			IF isB[i] THEN UnitAssert.EqualInt(1, hits[3000 + i], "переехавший сработал на B (срок прошёл в пути)") END
		END;
		Num("VRemind moved=", onB)
	END TestRebalanceMovesReminders;

END Actor_devVRemind.
