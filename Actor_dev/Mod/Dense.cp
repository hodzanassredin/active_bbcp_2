MODULE Actor_devDense;
(** Тесты плотных акторов (ActorDense). Модуль — пример модуля
	пользователя: SYSTEM он не импортирует, состояние — запись без
	указателей, доступ к состоянию — только через Receive и посетителя. *)

	IMPORT Kernel, Console, Strings, ActorDense, UnitAssert;

	CONST
		add = 1;	(* food := food + a *)
		seq = 2;	(* a должно быть x + 1: x := a, иначе y := y + 1 *)
		ping = 3;	(* ответ pong отправителю с a = food *)
		pong = 4;	(* food := food + a *)
		loop = 5;	(* food := food + 1; при a > 0 то же письмо себе с a - 1 *)
		breed = 6;	(* создать a акторов своего вида; x := сколько создано *)
		die = 7;	(* остановить себя *)
		boom = 8;	(* трап *)
		relay = 9;	(* письмо add с a = b актору from *)
		reborn = 10;	(* food + 100, Stop(self), Spawn в born, food + 100 *)
		killFrom = 11;	(* Stop(from), Spawn в born *)
		stopPost = 12;	(* Stop(self), письмо add себе, чтение s в x *)
		trim = 13;	(* Trim своего вида *)
		forbid = 14;	(* a: 1 Close, 2 Load, 3 Save, 4 Reserve своего вида — трап 22 *)

	TYPE
		Ant = RECORD (ActorDense.State) x, y, food: INTEGER END;

		Counter = RECORD (ActorDense.State) n: LONGINT; last: INTEGER END;

		Fat = RECORD (ActorDense.State) a: ARRAY 100 OF INTEGER END;	(* другой размер, тот же приём *)

		(* состояния, которые библиотека обязана отвергнуть *)
		WithPtr = EXTENSIBLE RECORD (ActorDense.State) x: INTEGER; p: POINTER TO ARRAY OF INTEGER END;
		Nested = RECORD (ActorDense.State) a: ARRAY 3 OF RECORD n: INTEGER; q: ANYPTR END END;
		Derived = RECORD (WithPtr) y: INTEGER END;

		Set = RECORD (ActorDense.Visitor) x, y, food: INTEGER END;
		Get = RECORD (ActorDense.Visitor) x, y, food, calls: INTEGER; self: ActorDense.Ref END;
		Sum = RECORD (ActorDense.Visitor) n, lastI: INTEGER; food, x, y: LONGINT; ordered: BOOLEAN END;
		Mark = RECORD (ActorDense.Visitor) END;	(* food := номер ячейки * 3 + 1 *)
		Check = RECORD (ActorDense.Visitor) bad, n: INTEGER END;	(* food = номер ячейки * 3 + 1 *)
		Bad = RECORD (ActorDense.Visitor) END;	(* трап в Do *)
		Greedy = RECORD (ActorDense.Visitor) made, refusedAt: INTEGER END;	(* Spawn из Do до отказа *)
		Total = RECORD (ActorDense.Visitor) n: LONGINT END;	(* сумма Counter.n *)
		Reborn = RECORD (ActorDense.Visitor) done: BOOLEAN END;	(* как письмо reborn, один раз *)

		Obj = POINTER TO RECORD x, y, food: INTEGER END;

	VAR
		ants, counters: ActorDense.Kind;
		sampleAnt: Ant; sampleCounter: Counter; sampleFat: Fat;
		withPtr: WithPtr; nested: Nested; derived: Derived;
		bad: Bad;
		born: ActorDense.Ref;	(* последний актор, созданный reborn / killFrom *)
		snapBuf: ARRAY 64 OF BYTE;

	(* --- обработчики и посетители -------------------------------------------- *)

	PROCEDURE (VAR s: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR r: ActorDense.Msg; child: ActorDense.Ref; i: INTEGER;
	BEGIN
		CASE m.what OF
		| add, pong: INC(s.food, m.a)
		| seq: IF m.a = s.x + 1 THEN s.x := m.a ELSE INC(s.y) END
		| ping:
			r.what := pong; r.a := s.food; r.b := 0; r.c := 0; r.from := self;
			IF ActorDense.Post(m.from, r) THEN END
		| loop:
			INC(s.food);
			IF m.a > 0 THEN r := m; DEC(r.a); IF ActorDense.Post(self, r) THEN END END
		| breed:
			FOR i := 1 TO m.a DO
				IF ActorDense.Spawn(ants, child) THEN INC(s.x) END
			END
		| die: IF ActorDense.Stop(self) THEN END
		| boom: INC(s.food); HALT(77)
		| relay:
			r.what := add; r.a := m.b; r.b := 0; r.c := 0; r.from := self;
			IF ActorDense.Post(m.from, r) THEN END
		| reborn:
			INC(s.food, 100);
			IF ActorDense.Stop(self) & ActorDense.Spawn(ants, born) THEN END;
			INC(s.food, 100)
		| killFrom: IF ActorDense.Stop(m.from) & ActorDense.Spawn(ants, born) THEN END
		| stopPost:
			IF ActorDense.Stop(self) THEN END;
			r.what := add; r.a := 1; r.b := 0; r.c := 0; r.from := self;
			IF ActorDense.Post(self, r) THEN END;
			s.x := s.food + 1
		| trim: ActorDense.Trim(ants)
		| forbid:
			CASE m.a OF
			| 1: ActorDense.Close(ants)
			| 2: ActorDense.Load(ants, snapBuf, 0, i)
			| 3: ActorDense.Save(ants, snapBuf, i, i)
			| 4: IF ActorDense.Reserve(ants, 5000) THEN END
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Counter) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
	BEGIN
		INC(s.n, m.a); s.last := m.what
	END Receive;

	PROCEDURE (VAR s: Fat) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
	BEGIN
		s.a[m.a] := m.b
	END Receive;

	PROCEDURE (VAR s: WithPtr) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
	END Receive;

	PROCEDURE (VAR s: Nested) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
	END Receive;

	PROCEDURE (VAR v: Set) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		WITH s: Ant DO s.x := v.x; s.y := v.y; s.food := v.food ELSE END
	END Do;

	PROCEDURE (VAR v: Get) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.calls); v.self := self;
		WITH s: Ant DO v.x := s.x; v.y := s.y; v.food := s.food ELSE v.x := -1 END
	END Do;

	PROCEDURE (VAR v: Sum) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		IF self.i <= v.lastI THEN v.ordered := FALSE END;
		v.lastI := self.i; INC(v.n);
		WITH s: Ant DO INC(v.food, s.food); INC(v.x, s.x); INC(v.y, s.y) ELSE END
	END Do;

	PROCEDURE (VAR v: Mark) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		WITH s: Ant DO s.food := self.i * 3 + 1; s.x := 0; s.y := 0 ELSE END
	END Do;

	PROCEDURE (VAR v: Check) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.n);
		WITH s: Ant DO IF s.food # self.i * 3 + 1 THEN INC(v.bad) END ELSE INC(v.bad) END
	END Do;

	PROCEDURE (VAR v: Bad) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		HALT(78)
	END Do;

	PROCEDURE (VAR v: Greedy) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
		VAR r: ActorDense.Ref;
	BEGIN
		WHILE (v.made < 100000) & ActorDense.Spawn(ants, r) DO INC(v.made) END;
		v.refusedAt := ants.hi
	END Do;

	PROCEDURE (VAR v: Reborn) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		IF v.done THEN RETURN END;
		v.done := TRUE;
		WITH s: Ant DO
			INC(s.food, 100);
			IF ActorDense.Stop(self) & ActorDense.Spawn(ants, born) THEN END;
			INC(s.food, 100)
		ELSE END
	END Do;

	PROCEDURE (VAR v: Total) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		WITH s: Counter DO INC(v.n, s.n) ELSE END
	END Do;

	(* --- подготовка ---------------------------------------------------------- *)

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		ActorDense.Register(sampleAnt, ants, res); ASSERT(res = ActorDense.ok, 100);
		ActorDense.Register(sampleCounter, counters, res); ASSERT(res = ActorDense.ok, 101)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF ants # NIL THEN ActorDense.Close(ants); ants := NIL END;
		IF counters # NIL THEN ActorDense.Close(counters); counters := NIL END
	END Teardown;

	PROCEDURE Letter (what, a: INTEGER; OUT m: ActorDense.Msg);
	BEGIN
		m.what := what; m.a := a; m.b := 0; m.c := 0; ActorDense.Clear(m.from)
	END Letter;

	PROCEDURE Send (IN to: ActorDense.Ref; what, a: INTEGER);
		VAR m: ActorDense.Msg;
	BEGIN
		Letter(what, a, m);
		UnitAssert.True(ActorDense.Post(to, m), "письмо принято в очередь")
	END Send;

	PROCEDURE Food (IN r: ActorDense.Ref): INTEGER;
		VAR g: Get;
	BEGIN
		g.calls := 0; g.food := -1;
		IF ActorDense.With(r, g) THEN END;
		RETURN g.food
	END Food;

	PROCEDURE Fill (k: ActorDense.Kind; n: INTEGER);
	(* Пост: в виде k живо n акторов. *)
		VAR r: ActorDense.Ref;
	BEGIN
		WHILE k.live < n DO ASSERT(ActorDense.Spawn(k, r), 102) END
	END Fill;

	(* --- создание, остановка, поколения ---------------------------------------- *)

	PROCEDURE TestSpawnGivesZeroStateAndLiveRef*;
		VAR a, b: ActorDense.Ref; g: Get;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "первый актор создан");
		UnitAssert.True(ActorDense.Spawn(ants, b), "второй актор создан");
		UnitAssert.True(ActorDense.Alive(a) & ActorDense.Alive(b), "оба адреса живы");
		UnitAssert.True(a.i # b.i, "ячейки разные");
		UnitAssert.EqualInt(ants.id, a.kind, "адрес несёт номер вида");
		UnitAssert.EqualInt(2, ants.live, "живых два");
		g.calls := 0; g.x := 5; g.y := 5; g.food := 5;
		UnitAssert.True(ActorDense.With(a, g), "состояние доступно");
		UnitAssert.EqualInt(0, g.x + g.y + g.food, "новое состояние из нулей");
		UnitAssert.EqualInt(a.i, g.self.i, "посетитель получает адрес актора")
	END TestSpawnGivesZeroStateAndLiveRef;

	PROCEDURE TestStoppedRefIsStaleAfterCellReuse*;
		VAR a, b, c: ActorDense.Ref; s: Set; g: Get;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		s.x := 11; s.y := 12; s.food := 13;
		UnitAssert.True(ActorDense.With(a, s), "состояние записано");
		UnitAssert.True(ActorDense.Stop(a), "остановлен");
		UnitAssert.True(~ActorDense.Alive(a), "адрес остановленного не жив");
		UnitAssert.True(~ActorDense.Stop(a), "повторная остановка — FALSE");
		UnitAssert.EqualInt(0, ants.live, "живых нет");
		UnitAssert.True(ActorDense.Spawn(ants, b), "создан второй");
		UnitAssert.EqualInt(a.i, b.i, "ячейка занята повторно");
		UnitAssert.True(a.gen # b.gen, "поколение другое");
		UnitAssert.True(~ActorDense.Alive(a), "старый адрес не ожил вместе с ячейкой");
		g.calls := 0;
		UnitAssert.True(~ActorDense.With(a, g), "With по старому адресу — FALSE");
		UnitAssert.EqualInt(0, g.calls, "посетитель по старому адресу не вызван");
		UnitAssert.True(~ActorDense.Stop(a), "Stop по старому адресу не трогает нового жильца");
		UnitAssert.True(ActorDense.Alive(b), "новый жилец жив");
		UnitAssert.EqualInt(0, Food(b), "состояние нового жильца из нулей, а не от прежнего");
		ActorDense.Clear(c);
		UnitAssert.True(~ActorDense.Alive(c), "пустой адрес не адресует никого");
		UnitAssert.True(~ActorDense.With(c, g), "With по пустому адресу — FALSE")
	END TestStoppedRefIsStaleAfterCellReuse;

	PROCEDURE TestStaleLetterIsNotDeliveredAndCounted*;
		VAR a, b: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		Send(a, add, 5);
		UnitAssert.True(ActorDense.Stop(a), "остановлен с письмом в очереди");
		UnitAssert.True(ActorDense.Spawn(ants, b), "ячейку занял другой");
		UnitAssert.EqualInt(a.i, b.i, "та же ячейка");
		Send(a, add, 7);	(* письмо по устаревшему адресу в очередь попадает: жив ли адресат, решает разбор *)
		Send(b, add, 100);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(3, n, "с очереди снято три письма");
		UnitAssert.EqualInt(100, Food(b), "новому жильцу дошло только его письмо");
		UnitAssert.EqualInt(2, ants.dead, "два мёртвых письма посчитаны");
		UnitAssert.EqualInt(1, ants.delivered, "доставлено одно")
	END TestStaleLetterIsNotDeliveredAndCounted;

	PROCEDURE TestLetterToUnknownKindOrCellIsRefused*;
		VAR a, z: ActorDense.Ref; m: ActorDense.Msg; s0: LONGINT; other: ActorDense.Kind; res: INTEGER;
	BEGIN
		Letter(add, 1, m);
		ActorDense.Clear(z); s0 := ActorDense.strays;
		UnitAssert.True(~ActorDense.Post(z, m), "пустой адрес: письмо не принято");
		UnitAssert.EqualInt(s0 + 1, ActorDense.strays, "письмо без вида посчитано");
		ActorDense.Register(sampleAnt, other, res);
		UnitAssert.True(ActorDense.Spawn(other, a), "актор другого вида");
		ActorDense.Close(other);
		UnitAssert.True(~ActorDense.Alive(a), "адрес закрытого вида не жив");
		UnitAssert.True(~ActorDense.Post(a, m), "письмо в закрытый вид не принято");
		UnitAssert.EqualInt(s0 + 2, ActorDense.strays, "и посчитано");
		ActorDense.Close(other);
		UnitAssert.Checked
	END TestLetterToUnknownKindOrCellIsRefused;

	(* --- порядок писем --------------------------------------------------------- *)

	PROCEDURE TestOrderOfLettersToOneActorIsKept*;
		VAR a, b: ActorDense.Ref; i, n: INTEGER; g: Get;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		FOR i := 1 TO 5000 DO	(* очередь растёт с 1024 до 16384 записей *)
			Send(a, seq, i); Send(b, add, 1)
		END;
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(10000, n, "все письма разобраны");
		g.calls := 0;
		UnitAssert.True(ActorDense.With(a, g), "состояние");
		UnitAssert.EqualInt(5000, g.x, "все письма пришли по возрастанию номера");
		UnitAssert.EqualInt(0, g.y, "нарушений порядка нет");
		UnitAssert.EqualInt(5000, Food(b), "письма второму между ними не потеряны")
	END TestOrderOfLettersToOneActorIsKept;

	PROCEDURE TestQueueKeepsOrderWhenRingWrapsAndGrows*;
		VAR a: ActorDense.Ref; i, next, n: INTEGER; g: Get;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		next := 1;
		FOR i := 1 TO 900 DO Send(a, seq, next); INC(next) END;
		n := ActorDense.Run(ants, 700);	(* голова кольца ушла на 700 *)
		UnitAssert.EqualInt(700, n, "Run снял ровно max писем");
		UnitAssert.EqualInt(200, ActorDense.Pending(ants), "остаток в очереди");
		FOR i := 1 TO 800 DO Send(a, seq, next); INC(next) END;	(* хвост обернулся через конец кольца *)
		FOR i := 1 TO 3000 DO Send(a, seq, next); INC(next) END;	(* кольцо с оборотом выросло *)
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(4000, n, "остальные разобраны");
		g.calls := 0;
		UnitAssert.True(ActorDense.With(a, g), "состояние");
		UnitAssert.EqualInt(4700, g.x, "порядок сохранён через оборот и рост кольца");
		UnitAssert.EqualInt(0, g.y, "нарушений порядка нет")
	END TestQueueKeepsOrderWhenRingWrapsAndGrows;

	PROCEDURE TestTrimReturnsEmptyQueueAndPostWorksAgain*;
		VAR a: ActorDense.Ref; i, n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		FOR i := 1 TO 3000 DO Send(a, add, 1) END;
		ActorDense.Trim(ants);
		UnitAssert.EqualInt(3000, ActorDense.Pending(ants), "непустая очередь не тронута");
		n := ActorDense.Run(ants, -1);
		ActorDense.Trim(ants);
		UnitAssert.EqualInt(0, ActorDense.Pending(ants), "очередь пуста");
		FOR i := 1 TO 3000 DO Send(a, add, 1) END;
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(3000, n, "после возврата памяти очередь заводится снова");
		UnitAssert.EqualInt(6000, Food(a), "все письма доставлены")
	END TestTrimReturnsEmptyQueueAndPostWorksAgain;

	(* --- два вида ------------------------------------------------------------- *)

	PROCEDURE TestReceiveDispatchesByKind*;
		VAR a, c: ActorDense.Ref; t: Total; g: Get; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "муравей");
		UnitAssert.True(ActorDense.Spawn(counters, c), "счётчик");
		UnitAssert.True(a.kind # c.kind, "номера видов разные");
		Send(a, add, 4); Send(c, add, 4); Send(c, seq, 6);
		n := ActorDense.Run(ants, -1) + ActorDense.Run(counters, -1);
		UnitAssert.EqualInt(3, n, "разобрано три письма");
		UnitAssert.EqualInt(4, Food(a), "муравей обработал своим Receive");
		t.n := 0; ActorDense.ForEach(counters, t);
		UnitAssert.EqualInt(10, t.n, "счётчик сложил оба письма своим Receive");
		g.calls := 0; g.x := 0;
		UnitAssert.True(ActorDense.With(c, g), "посетитель на счётчике");
		UnitAssert.EqualInt(-1, g.x, "WITH различает тип состояния: счётчик — не муравей")
	END TestReceiveDispatchesByKind;

	PROCEDURE TestStateOfAnotherSizeKeepsNeighbours*;
		VAR fat: ActorDense.Kind; r: ARRAY 3 OF ActorDense.Ref; m: ActorDense.Msg; res, i, n: INTEGER;
	BEGIN
		ActorDense.Register(sampleFat, fat, res);
		UnitAssert.EqualInt(ActorDense.ok, res, "вид с состоянием в 400 байт");
		FOR i := 0 TO 2 DO UnitAssert.True(ActorDense.Spawn(fat, r[i]), "создан") END;
		Letter(0, 99, m); m.b := 7;
		UnitAssert.True(ActorDense.Post(r[1], m), "письмо среднему: последний элемент массива");
		Letter(0, 0, m); m.b := 8;
		UnitAssert.True(ActorDense.Post(r[1], m), "письмо среднему: первый элемент массива");
		n := ActorDense.Run(fat, -1);
		UnitAssert.EqualInt(2, n, "разобрано");
		UnitAssert.True(ActorDense.Alive(r[0]) & ActorDense.Alive(r[2]), "соседние ячейки целы: поколения не затёрты");
		ActorDense.Close(fat)
	END TestStateOfAnotherSizeKeepsNeighbours;

	(* --- проверка типа состояния ---------------------------------------------- *)

	PROCEDURE TestStateWithPointerIsRejected*;
		VAR k: ActorDense.Kind; res: INTEGER;
	BEGIN
		ActorDense.Register(withPtr, k, res);
		UnitAssert.EqualInt(ActorDense.hasPointers, res, "поле-указатель");
		UnitAssert.True(k = NIL, "вид не создан");
		ActorDense.Register(nested, k, res);
		UnitAssert.EqualInt(ActorDense.hasPointers, res, "указатель во вложенной записи массива");
		UnitAssert.True(k = NIL, "вид не создан");
		ActorDense.Register(derived, k, res);
		UnitAssert.EqualInt(ActorDense.hasPointers, res, "указатель в базовом типе");
		UnitAssert.True(k = NIL, "вид не создан");
		ActorDense.Register(sampleAnt, k, res);
		UnitAssert.EqualInt(ActorDense.ok, res, "запись из чисел принята");
		UnitAssert.True(k # NIL, "вид создан");
		ActorDense.Close(k)
	END TestStateWithPointerIsRejected;

	(* --- рост пула ------------------------------------------------------------ *)

	PROCEDURE TestGrowthKeepsStatesAndRefs*;
		CONST n = 20000;
		VAR refs: POINTER TO ARRAY OF ActorDense.Ref; i, bad: INTEGER; m: Mark; c: Check; s: Set; g: Get;
	BEGIN
		NEW(refs, n);
		FOR i := 0 TO 999 DO UnitAssert.True(ActorDense.Spawn(ants, refs[i]), "создан до роста") END;
		ActorDense.ForEach(ants, m);
		UnitAssert.EqualInt(0, ants.grows, "тысяча акторов помещается без роста");
		FOR i := 1000 TO n - 1 DO	(* пул растёт на ходу: 1024 -> 32768 ячеек *)
			IF ~ActorDense.Spawn(ants, refs[i]) THEN UnitAssert.Fail("Spawn отказал при росте") END;
			s.x := 0; s.y := 0; s.food := refs[i].i * 3 + 1;
			IF ~ActorDense.With(refs[i], s) THEN UnitAssert.Fail("новый актор недоступен") END
		END;
		UnitAssert.True(ants.grows >= 5, "участок переезжал несколько раз");
		UnitAssert.True(ants.cap >= n, "ёмкость выросла");
		bad := 0;
		FOR i := 0 TO n - 1 DO
			g.calls := 0;
			IF ~ActorDense.Alive(refs[i]) OR ~ActorDense.With(refs[i], g) OR (g.food # refs[i].i * 3 + 1) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "адреса, выданные до роста, действуют и видят свои состояния");
		c.bad := 0; c.n := 0; ActorDense.ForEach(ants, c);
		UnitAssert.EqualInt(n, c.n, "все акторы на месте");
		UnitAssert.EqualInt(0, c.bad, "состояния после переездов те же")
	END TestGrowthKeepsStatesAndRefs;

	PROCEDURE TestReserveGrowsOnceAndKeepsStates*;
		VAR a: ActorDense.Ref; s: Set;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		s.x := 1; s.y := 2; s.food := 3;
		UnitAssert.True(ActorDense.With(a, s), "записано");
		UnitAssert.True(ActorDense.Reserve(ants, 100000), "место заказано");
		UnitAssert.True(ants.cap >= 100000, "ёмкость не меньше заказанной");
		UnitAssert.EqualInt(1, ants.grows, "один переезд");
		UnitAssert.EqualInt(3, Food(a), "состояние пережило переезд");
		Fill(ants, 100000);
		UnitAssert.EqualInt(1, ants.grows, "сто тысяч Spawn без нового переезда")
	END TestReserveGrowsOnceAndKeepsStates;

	(* --- посетители ------------------------------------------------------------ *)

	PROCEDURE TestWithLendsStateWithoutCopy*;
		VAR a, b: ActorDense.Ref; s: Set; g: Get;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		s.x := 1; s.y := 2; s.food := 3;
		UnitAssert.True(ActorDense.With(a, s), "запись через посетителя");
		g.calls := 0;
		UnitAssert.True(ActorDense.With(a, g), "чтение через посетителя");
		UnitAssert.EqualInt(1, g.calls, "Do вызван один раз");
		UnitAssert.EqualInt(123, g.x * 100 + g.y * 10 + g.food, "запись попала в само состояние");
		UnitAssert.EqualInt(0, Food(b), "сосед не тронут")
	END TestWithLendsStateWithoutCopy;

	PROCEDURE TestForEachVisitsLiveActorsInCellOrder*;
		VAR r: ARRAY 10 OF ActorDense.Ref; i: INTEGER; s: Sum; set: Set;
	BEGIN
		FOR i := 0 TO 9 DO
			UnitAssert.True(ActorDense.Spawn(ants, r[i]), "создан");
			set.x := 0; set.y := 0; set.food := i + 1;
			UnitAssert.True(ActorDense.With(r[i], set), "записано")
		END;
		UnitAssert.True(ActorDense.Stop(r[3]) & ActorDense.Stop(r[7]), "двое остановлены");
		s.n := 0; s.lastI := -1; s.food := 0; s.x := 0; s.y := 0; s.ordered := TRUE;
		ActorDense.ForEach(ants, s);
		UnitAssert.EqualInt(8, s.n, "посещены только живые");
		UnitAssert.EqualInt(55 - 4 - 8, s.food, "состояния остановленных в сумму не попали");
		UnitAssert.True(s.ordered, "по возрастанию номера ячейки")
	END TestForEachVisitsLiveActorsInCellOrder;

	PROCEDURE TestRefAtGivesCurrentRefOfCell*;
		VAR a, b, r: ActorDense.Ref;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		UnitAssert.True(ActorDense.RefAt(ants, b.i, r), "ячейка занята");
		UnitAssert.True((r.i = b.i) & (r.gen = b.gen) & (r.kind = b.kind), "адрес тот же, что выдал Spawn");
		UnitAssert.True(ActorDense.Stop(b), "остановлен");
		UnitAssert.True(~ActorDense.RefAt(ants, b.i, r), "свободная ячейка адреса не даёт");
		UnitAssert.True(~ActorDense.Alive(r), "и возвращает пустой адрес");
		UnitAssert.True(~ActorDense.RefAt(ants, 5, r) & ~ActorDense.RefAt(ants, -1, r), "номер вне пула")
	END TestRefAtGivesCurrentRefOfCell;

	PROCEDURE VisitorTraps;
	BEGIN
		ActorDense.ForEach(ants, bad)
	END VisitorTraps;

	PROCEDURE TestTrapInVisitorLeavesKindUsable*;
		VAR a: ActorDense.Ref;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		UnitAssert.Traps(VisitorTraps, "трап посетителя выходит к вызвавшему");
		UnitAssert.True(ActorDense.Reserve(ants, 5000), "после трапа посетителя участок снова может переезжать");
		Send(a, add, 2);
		UnitAssert.EqualInt(1, ActorDense.Run(ants, -1), "и письма разбираются");
		UnitAssert.EqualInt(2, Food(a), "письмо дошло")
	END TestTrapInVisitorLeavesKindUsable;

	PROCEDURE TestSpawnFromVisitorIsRefusedWhenPoolWouldMove*;
		VAR a: ActorDense.Ref; g: Greedy; r0: LONGINT;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		g.made := 0; r0 := ants.refused;
		UnitAssert.True(ActorDense.With(a, g), "посетитель создаёт акторов до отказа");
		UnitAssert.EqualInt(ants.cap - 1, g.made, "создано ровно до конца участка");
		UnitAssert.EqualInt(0, ants.grows, "участок не переезжал, пока состояние отдано");
		UnitAssert.EqualInt(r0 + 1, ants.refused, "отказ посчитан");
		UnitAssert.True(ActorDense.Spawn(ants, a), "после возврата состояния Spawn снова растит участок");
		UnitAssert.EqualInt(1, ants.grows, "участок переехал")
	END TestSpawnFromVisitorIsRefusedWhenPoolWouldMove;

	(* --- письма из Receive ----------------------------------------------------- *)

	PROCEDURE TestReceivePostsToItselfDuringRun*;
		VAR a: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		Send(a, loop, 9);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(10, n, "письма самому себе разобраны тем же Run");
		UnitAssert.EqualInt(10, Food(a), "каждое обработано один раз");
		Send(a, loop, 9);
		n := ActorDense.Run(ants, 4);
		UnitAssert.EqualInt(4, n, "max ограничивает и письма, положенные во время разбора");
		UnitAssert.EqualInt(1, ActorDense.Pending(ants), "очередное письмо ждёт следующего Run")
	END TestReceivePostsToItselfDuringRun;

	PROCEDURE TestReceivePostsToAnotherActorDuringRun*;
		VAR a, b: ActorDense.Ref; m: ActorDense.Msg; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		Send(b, add, 40);
		Letter(ping, 0, m); m.from := a;
		UnitAssert.True(ActorDense.Post(b, m), "вопрос от a к b");
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(3, n, "письмо, вопрос и ответ");
		UnitAssert.EqualInt(40, Food(a), "ответ b дошёл до a в том же Run")
	END TestReceivePostsToAnotherActorDuringRun;

	PROCEDURE TestLetterBetweenKinds*;
		VAR a, c: ActorDense.Ref; m: ActorDense.Msg; t: Total; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(counters, c), "созданы");
		Letter(relay, 0, m); m.b := 9; m.from := c;
		UnitAssert.True(ActorDense.Post(a, m), "муравью: перешли счётчику");
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(1, ActorDense.Pending(counters), "письмо легло в очередь другого вида");
		n := ActorDense.Run(counters, -1);
		t.n := 0; ActorDense.ForEach(counters, t);
		UnitAssert.EqualInt(9, t.n, "счётчик получил письмо муравья")
	END TestLetterBetweenKinds;

	PROCEDURE TestSpawnFromReceiveHasRoom*;
		VAR a: ActorDense.Ref; g: Get; n: INTEGER;
	BEGIN
		Fill(ants, 1023);	(* в участке осталась одна ячейка *)
		UnitAssert.True(ActorDense.Spawn(ants, a), "участок полон");
		UnitAssert.EqualInt(ants.cap, ants.hi, "свободных ячеек нет");
		Send(a, breed, ActorDense.spawnRoom);
		n := ActorDense.Run(ants, -1);
		g.calls := 0;
		UnitAssert.True(ActorDense.With(a, g), "состояние");
		UnitAssert.EqualInt(ActorDense.spawnRoom, g.x, "Receive создал spawnRoom акторов при полном участке");
		UnitAssert.EqualInt(1024 + ActorDense.spawnRoom, ants.live, "все они живы");
		UnitAssert.EqualInt(0, ants.failed, "трапов нет")
	END TestSpawnFromReceiveHasRoom;

	PROCEDURE TestStopSelfInReceive*;
		VAR a, b: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		Send(a, die, 0); Send(a, add, 1); Send(b, add, 1);
		n := ActorDense.Run(ants, -1);
		UnitAssert.True(~ActorDense.Alive(a), "актор остановил себя");
		UnitAssert.EqualInt(1, ants.live, "живой один");
		UnitAssert.EqualInt(1, ants.dead, "письмо после остановки — мёртвое");
		UnitAssert.EqualInt(1, Food(b), "сосед получил своё")
	END TestStopSelfInReceive;

	PROCEDURE TestTrapInReceiveIsCountedAndRunGoesOn*;
		VAR a, b: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		Send(a, add, 1); Send(a, boom, 0); Send(a, add, 1); Send(b, add, 5);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(4, n, "все письма сняты с очереди");
		UnitAssert.EqualInt(1, ants.failed, "трап посчитан");
		UnitAssert.EqualInt(3, Food(a), "состояние — как в момент трапа, следующее письмо обработано");
		UnitAssert.EqualInt(5, Food(b), "письмо соседу после трапа доставлено");
		UnitAssert.True(ActorDense.Reserve(ants, 5000), "после трапа участок снова может переезжать");
		Send(a, add, 1);
		UnitAssert.EqualInt(1, ActorDense.Run(ants, -1), "следующий Run работает")
	END TestTrapInReceiveIsCountedAndRunGoesOn;

	(* --- ячейка, отданная наружу, не занимается повторно ---------------------- *)

	PROCEDURE TestStopSelfThenSpawnInReceiveKeepsNewStateZero*;
		VAR a: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		Send(a, reborn, 0);
		n := ActorDense.Run(ants, -1);
		UnitAssert.True(~ActorDense.Alive(a), "A мёртв");
		UnitAssert.True(ActorDense.Alive(born), "B жив");
		UnitAssert.True(born.i # a.i, "B не занял ячейку, состояние которой отдано в Receive");
		UnitAssert.EqualInt(0, Food(born), "запись A после Stop не попала в B");
		UnitAssert.EqualInt(1, ants.live, "живой один");
		UnitAssert.True(ActorDense.Spawn(ants, a) & (a.i = 0), "после Receive ячейка A свободна");
		UnitAssert.EqualInt(0, Food(a), "и выдана из нулей")
	END TestStopSelfThenSpawnInReceiveKeepsNewStateZero;

	PROCEDURE TestStopSelfThenSpawnInWithKeepsNewStateZero*;
		VAR a: ActorDense.Ref; v: Reborn;
	BEGIN
		v.done := FALSE;
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		UnitAssert.True(ActorDense.With(a, v), "посетитель вызван");
		UnitAssert.True(~ActorDense.Alive(a) & ActorDense.Alive(born), "A мёртв, B жив");
		UnitAssert.True(born.i # a.i, "B не занял отданную ячейку");
		UnitAssert.EqualInt(0, Food(born), "запись посетителя после Stop не попала в B");
		UnitAssert.True(ActorDense.Spawn(ants, a) & (a.i = 0), "после With ячейка свободна")
	END TestStopSelfThenSpawnInWithKeepsNewStateZero;

	PROCEDURE TestStopSelfThenSpawnInForEachKeepsNewStateZero*;
		VAR a: ActorDense.Ref; v: Reborn;
	BEGIN
		v.done := FALSE;
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		ActorDense.ForEach(ants, v);
		UnitAssert.True(~ActorDense.Alive(a) & ActorDense.Alive(born), "A мёртв, B жив");
		UnitAssert.True(born.i # a.i, "B не занял отданную ячейку");
		UnitAssert.EqualInt(0, Food(born), "запись посетителя после Stop не попала в B");
		UnitAssert.EqualInt(1, ants.live, "живой один B")
	END TestStopSelfThenSpawnInForEachKeepsNewStateZero;

	PROCEDURE TestStopOfNotLentNeighbourFreesCellAtOnce*;
		VAR a, b: ActorDense.Ref; m: ActorDense.Msg; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(ants, b), "созданы");
		Send(b, add, 7);
		n := ActorDense.Run(ants, -1);
		Letter(killFrom, 0, m); m.from := b;
		UnitAssert.True(ActorDense.Post(a, m), "a остановит b");
		n := ActorDense.Run(ants, -1);
		UnitAssert.True(~ActorDense.Alive(b) & ActorDense.Alive(born), "b мёртв, новый жив");
		UnitAssert.EqualInt(b.i, born.i, "ячейка соседа, не отданная наружу, занята сразу");
		UnitAssert.EqualInt(0, Food(born), "состояние нового из нулей")
	END TestStopOfNotLentNeighbourFreesCellAtOnce;

	PROCEDURE TestStopSelfThenPostToSelfIsDead*;
		VAR a: ActorDense.Ref; n: INTEGER; d: LONGINT;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		d := ants.dead;
		Send(a, stopPost, 0);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(2, n, "письмо себе после Stop принято в очередь");
		UnitAssert.EqualInt(d + 1, ants.dead, "и при разборе мёртвое");
		UnitAssert.EqualInt(0, ants.failed, "чтение и запись s после Stop(self) не трапят");
		UnitAssert.True(ActorDense.Spawn(ants, a) & (a.i = 0), "ячейка свободна после Receive");
		UnitAssert.EqualInt(0, Food(a), "новый жилец из нулей")
	END TestStopSelfThenPostToSelfIsDead;

	PROCEDURE TestTrimOnLastLetterInReceive*;
		VAR a: ActorDense.Ref; n: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		Send(a, trim, 0);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(1, n, "письмо разобрано");
		UnitAssert.EqualInt(0, ants.failed, "Trim из Receive на последнем письме не трапит");
		Send(a, add, 3);
		UnitAssert.EqualInt(1, ActorDense.Run(ants, -1), "очередь заводится снова");
		UnitAssert.EqualInt(3, Food(a), "письмо дошло")
	END TestTrimOnLastLetterInReceive;

	PROCEDURE TestKindChangesFromReceiveAreRefused*;
		VAR a: ActorDense.Ref; n, op: INTEGER;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a), "создан");
		FOR op := 1 TO 4 DO Send(a, forbid, op) END;
		Send(a, add, 5);
		n := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(5, n, "все письма сняты");
		UnitAssert.EqualInt(4, ants.failed, "Close, Load, Save, Reserve из Receive — трап 22");
		UnitAssert.EqualInt(5, Food(a), "вид цел, следующее письмо дошло");
		UnitAssert.True(ActorDense.Reserve(ants, 5000), "после трапов участок снова может переезжать")
	END TestKindChangesFromReceiveAreRefused;

	(* --- снимок ------------------------------------------------------------------ *)

	PROCEDURE TestSaveLoadRoundTrip*;
		VAR buf: POINTER TO ARRAY OF BYTE; r: ARRAY 2000 OF ActorDense.Ref; i, len, res, bad: INTEGER;
			m: Mark; c: Check; z: Set; fresh: ActorDense.Ref;
	BEGIN
		FOR i := 0 TO 1999 DO UnitAssert.True(ActorDense.Spawn(ants, r[i]), "создан") END;
		ActorDense.ForEach(ants, m);
		UnitAssert.True(ActorDense.Stop(r[100]) & ActorDense.Stop(r[1500]), "две ячейки свободны");
		NEW(buf, 8);
		ActorDense.Save(ants, buf, len, res);
		UnitAssert.EqualInt(ActorDense.tooSmall, res, "малый буфер отвергнут");
		UnitAssert.EqualInt(ActorDense.SnapshotLen(ants), len, "и названа нужная длина");
		NEW(buf, len);
		ActorDense.Save(ants, buf, len, res);
		UnitAssert.EqualInt(ActorDense.ok, res, "снимок сделан");
		(* портим вид после снимка: состояния, остановки, новые акторы *)
		z.x := -1; z.y := -1; z.food := -1;
		FOR i := 0 TO 99 DO UnitAssert.True(ActorDense.With(r[i], z), "затёрто") END;
		UnitAssert.True(ActorDense.Stop(r[5]), "остановлен после снимка");
		Fill(ants, 6000);
		ActorDense.Load(ants, buf, len, res);
		UnitAssert.EqualInt(ActorDense.ok, res, "снимок загружен");
		UnitAssert.EqualInt(1998, ants.live, "живых столько же, сколько в снимке");
		UnitAssert.EqualInt(2000, ants.hi, "ячеек столько же");
		c.bad := 0; c.n := 0; ActorDense.ForEach(ants, c);
		UnitAssert.EqualInt(1998, c.n, "посещены все акторы снимка");
		UnitAssert.EqualInt(0, c.bad, "состояния те же, что в момент снимка");
		bad := 0;
		FOR i := 0 TO 1999 DO
			IF (i # 100) & (i # 1500) & ~ActorDense.Alive(r[i]) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "адреса, выданные до снимка, действуют");
		UnitAssert.True(~ActorDense.Alive(r[100]) & ~ActorDense.Alive(r[1500]), "остановленные до снимка — нет");
		UnitAssert.True(ActorDense.Spawn(ants, fresh), "после загрузки создаётся актор");
		UnitAssert.True((fresh.i = 100) OR (fresh.i = 1500), "в свободной ячейке из снимка");
		UnitAssert.EqualInt(0, Food(fresh), "с нулевым состоянием")
	END TestSaveLoadRoundTrip;

	PROCEDURE TestLoadRejectsSnapshotOfAnotherType*;
		VAR buf: POINTER TO ARRAY OF BYTE; a, c: ActorDense.Ref; len, res: INTEGER; s: Set;
	BEGIN
		UnitAssert.True(ActorDense.Spawn(ants, a) & ActorDense.Spawn(counters, c), "созданы");
		s.x := 1; s.y := 2; s.food := 3;
		UnitAssert.True(ActorDense.With(a, s), "записано");
		NEW(buf, SHORT(ActorDense.SnapshotLen(ants)));
		ActorDense.Save(ants, buf, len, res);
		UnitAssert.EqualInt(ActorDense.ok, res, "снимок муравьёв");
		ActorDense.Load(counters, buf, len, res);
		UnitAssert.EqualInt(ActorDense.badType, res, "вид счётчиков снимок муравьёв не принимает");
		UnitAssert.EqualInt(1, counters.live, "вид не изменён");
		UnitAssert.True(ActorDense.Alive(c), "его актор жив");
		ActorDense.Load(ants, buf, len - 1, res);
		UnitAssert.EqualInt(ActorDense.badFormat, res, "обрезанный снимок отвергнут");
		buf[0] := 0;
		ActorDense.Load(ants, buf, len, res);
		UnitAssert.EqualInt(ActorDense.badFormat, res, "буфер без метки снимка отвергнут");
		UnitAssert.EqualInt(3, Food(a), "вид после отказов не изменён")
	END TestLoadRejectsSnapshotOfAnotherType;

	(* --- миллион ----------------------------------------------------------------- *)

	PROCEDURE TestMillionActorsEachGetsLetter*;
		CONST n = 1000000;
		VAR i, k: INTEGER; r: ActorDense.Ref; m: ActorDense.Msg; s: Sum; want: LONGINT;
	BEGIN
		Fill(ants, n);
		UnitAssert.EqualInt(n, ants.live, "миллион создан");
		want := 0;
		FOR i := 0 TO n - 1 DO
			IF ~ActorDense.RefAt(ants, i, r) THEN UnitAssert.Fail("ячейка пуста") END;
			Letter(add, i MOD 7 + 1, m); INC(want, i MOD 7 + 1);
			IF ~ActorDense.Post(r, m) THEN UnitAssert.Fail("письмо не принято") END
		END;
		k := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(n, k, "миллион писем разобран");
		UnitAssert.EqualInt(n, ants.delivered, "и доставлен");
		UnitAssert.EqualInt(0, ants.dead + ants.failed + ants.refused, "потерь и отказов нет");
		s.n := 0; s.lastI := -1; s.food := 0; s.x := 0; s.y := 0; s.ordered := TRUE;
		ActorDense.ForEach(ants, s);
		UnitAssert.EqualInt(n, s.n, "посещён каждый");
		UnitAssert.EqualInt(want, s.food, "сумма состояний равна сумме писем")
	END TestMillionActorsEachGetsLetter;

	(* --- сборщик мусора ------------------------------------------------------------ *)

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE Collects (rounds: INTEGER): LONGINT;
	(* Пост: время rounds полных сборок, мс. *)
		VAR t: LONGINT; i: INTEGER;
	BEGIN
		t := Kernel.Time();
		FOR i := 1 TO rounds DO Kernel.Collect END;
		RETURN Kernel.Time() - t
	END Collects;

	PROCEDURE TestProcCollectorDoesNotSeeActors*;
	(* Пауза сборки при 10 тысячах и при миллионе плотных акторов (с письмом
	   каждому в очереди) одна и та же. Число сборок подобрано так, чтобы
	   замер занял не меньше 100 мс: часы i386 миллисекундные. Контроль:
	   миллион объектов кучи того же размера сборку заметно удлиняет (время
	   контроля приведено к тому же числу сборок) — значит, порог способен
	   увидеть разницу. *)
		CONST small = 10000; big = 1000000;
		VAR rounds, ctl, i, k: INTEGER; tSmall, tBig, tHeap, t: LONGINT; r: ActorDense.Ref; m: ActorDense.Msg;
			m0: Mark; c: Check; heap: POINTER TO ARRAY OF Obj;
	BEGIN
		Fill(ants, small);
		Kernel.Collect;
		rounds := 0; t := Kernel.Time();
		REPEAT Kernel.Collect; INC(rounds) UNTIL (rounds >= 2000) OR (rounds >= 5) & (Kernel.Time() - t >= 100);
		tSmall := Collects(rounds);
		Fill(ants, big);
		ActorDense.ForEach(ants, m0);
		FOR i := 0 TO big - 1 DO
			IF ~ActorDense.RefAt(ants, i, r) THEN UnitAssert.Fail("ячейка пуста") END;
			Letter(add, 2, m);
			IF ~ActorDense.Post(r, m) THEN UnitAssert.Fail("письмо не принято") END
		END;
		Kernel.Collect;
		tBig := Collects(rounds);
		c.bad := 0; c.n := 0; ActorDense.ForEach(ants, c);
		UnitAssert.EqualInt(big, c.n, "после сборок все акторы на месте");
		UnitAssert.EqualInt(0, c.bad, "сборки не испортили состояния");
		k := ActorDense.Run(ants, -1);
		UnitAssert.EqualInt(big, k, "сборки не испортили очередь писем");
		UnitAssert.EqualInt(big, ants.delivered, "все письма доставлены");
		UnitAssert.True(tBig <= 2 * tSmall + 50, "пауза сборки не растёт с числом плотных акторов");
		NEW(heap, big);
		FOR i := 0 TO big - 1 DO NEW(heap[i]) END;
		ctl := MIN(rounds, 5);	(* сборка с миллионом объектов кучи долгая: хватает пяти *)
		tHeap := Collects(ctl);
		Line("DENSE gc rounds=", rounds); Line(" smallMs=", tSmall); Line(" bigMs=", tBig);
		Line(" heapRounds=", ctl); Line(" heapMs=", tHeap); Console.WriteLn;
		UnitAssert.True(tHeap * rounds > (2 * tSmall + 50) * ctl, "контроль: миллион объектов кучи сборку удлиняет");
		UnitAssert.True(heap[big - 1] # NIL, "объекты контроля живы до конца замера")
	END TestProcCollectorDoesNotSeeActors;

END Actor_devDense.
