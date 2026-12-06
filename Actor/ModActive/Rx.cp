MODULE ActorRx;
(** Интерфейс одобрен владельцем 03.12.2026.

	Push-цепочки (как Rx) внутри одного актора ActorV без писем между
	звеньями (docs/vactors-plan.md, раздел 5а, П2; ADR 0054).

	Элемент — письмо (расширение ActorV.Msg, запись без указателей): его
	можно передать дальше письмом (ObserveOn). Цепочка Chain — запись
	фиксированного размера в состоянии актора: до maxOps звеньев и до
	maxSubs подписчиков. Звено хранит адрес записи пользователя
	(условие, преобразователь, накопитель, буфер) и её описатель, как
	ActorSeq (ADR 0053); вызов — SYSTEM.THISRECORD. Типы сверяются по
	описателям при сборке: Init задаёт тип входа, Map и Scan — образец
	входа и буфер выхода; Push сверяет тип письма.

	Время. Звенья Debounce, Buffer, Window, Delay ставят таймер ActorV.After
	себе (адрес актора — Init) письмом Tick; Receive актора передаёт Tick
	в OnTick. Throttle — по часам Kernel.Time, без таймера. Таймер живёт,
	пока актор в памяти.

	Конец. Done (или Take после n-го элемента) сбрасывает накопленное
	(Buffer, Debounce, Window, Delay — сразу), зовёт OnDone подписчиков и
	закрывает цепочку; Error — OnError и закрывает. Push закрытой — FALSE.

	Подписчики: запись Observer (Subscribe), другая цепочка того же актора
	(Pipe — слияние нескольких цепочек в одну) или другой актор письмом
	(ObserveOn — граница: элемент уходит письмом, конец — письмами Done и
	Error). Отписка — номером.

	Цепочка хранит адреса записей своего актора: состояние актора ActorV
	переезжает только при горячей замене (ActorV.Swap), и та пересвязывает
	адреса и описатели (ADR 0113), поэтому адреса действуют, пока актор жив; у
	виртуального актора цепочка — во временной части (Temp) и строится
	заново после Started. *)

	IMPORT S := SYSTEM, Kernel, ActorV;

	CONST
		(** res *)
		ok* = 0;
		hasPointers* = 1;	(** в типе элемента указатель *)
		badType* = 2;	(** тип не совпал с типом цепочки *)
		tooMany* = 3;	(** звеньев больше maxOps, подписчиков больше maxSubs *)
		tooBig* = 4;	(** элемент больше места в Batch *)

		maxOps* = 16;
		maxSubs* = 8;
		batchBytes* = 3968;	(** байт данных в Batch *)
		seenCap* = 256;	(** ключей в Seen *)

		(** порчи — только для тестов (mutation) *)
		mutNoUnsub* = 0;	(** Unsubscribe не снимает подписчика *)
		mutTakeNoDone* = 1;	(** Take не завершает цепочку *)
		mutDebounceKeep* = 2;	(** Debounce не снимает прежний таймер *)
		mutNoFlushOnDone* = 3;	(** Done не сбрасывает Buffer *)
		mutDistinctOff* = 4;	(** Distinct пропускает повторы *)
		mutThrottleOff* = 5;	(** Throttle пропускает всё *)
		mutNoTypeCheck* = 6;	(** Push, Map, Pipe не сверяют тип *)
		mutDelayLifo* = 7;	(** Delay отдаёт новейший, а не старейший *)
		mutWindowNoReset* = 8;	(** Window не сбрасывает накопитель *)

		opMap = 1; opFilter = 2; opScan = 3; opTake = 4; opDistinct = 5;
		opThrottle = 6; opDebounce = 7; opBuffer = 8; opWindow = 9; opDelay = 10;

		sObs = 1; sPipe = 2; sRelay = 3;

	TYPE
		(** Подписчик. *)
		Observer* = ABSTRACT RECORD END;

		Pred* = ABSTRACT RECORD END;
		Mapper* = ABSTRACT RECORD END;

		(** Накопитель Scan и Window: Add — элемент, Get — текущий итог, Reset —
			начало окна. *)
		Acc* = ABSTRACT RECORD END;

		(** Пачка элементов одного размера (выход Buffer; кольцо Delay). *)
		Batch* = RECORD (ActorV.Msg)
			n-, size-, head, pad: INTEGER;
			data: ARRAY batchBytes OF BYTE
		END;

		(** Множество виденных элементов Distinct (хеш 64 бита по байтам). *)
		Seen* = RECORD
			n-, over-: INTEGER;	(** ключей; элементов сверх места (пропущены без проверки) *)
			h: ARRAY seenCap OF LONGINT
		END;

		(** Письмо таймера звена; Receive передаёт его в OnTick. *)
		Tick* = RECORD (ActorV.Msg) chain-, op-, gen-, pad: INTEGER END;

		(** Конец и ошибка цепочки для подписчика ObserveOn. *)
		Done* = RECORD (ActorV.Msg) chain-: INTEGER END;
		Error* = RECORD (ActorV.Msg) chain-, code-: INTEGER END;

		Op = RECORD
			kind, n, cnt, ms, tid, gen: INTEGER;
			armed: BOOLEAN;
			last: LONGINT;
			fn: S.ADDRESS; fnTag: Kernel.Type;
			out: S.ADDRESS; outTag: Kernel.Type
		END;

		Sub = RECORD
			no, kind: INTEGER;
			adr: S.ADDRESS; tag: Kernel.Type;
			to: ActorV.Ref
		END;

		Chain* = RECORD
			id-, res-: INTEGER;	(** номер цепочки в акторе (Tick.chain); ok или причина отказа сборки *)
			closed-: BOOLEAN;
			pushed-, emitted-, dropped-: LONGINT;	(** вошло; отдано подписчикам; отвергнуто (тип, закрыта) *)
			self: ActorV.Ref;
			typ0, typ: Kernel.Type;
			nOps, nextNo: INTEGER;
			finishing: BOOLEAN;
			ops: ARRAY maxOps OF Op;
			subs: ARRAY maxSubs OF Sub
		END;

		OpP = POINTER [untagged] TO Op;
		BatchP = POINTER [untagged] TO Batch;
		SeenP = POINTER [untagged] TO Seen;
		ChainP = POINTER [untagged] TO Chain;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		batchTag: Kernel.Type;
		timerFails-: LONGINT;	(** After отказал (таймер не поставлен) *)

	(* --- методы, которые пишет пользователь ------------------------------------------- *)

	PROCEDURE (VAR o: Observer) OnNext* (IN x: ActorV.Msg), NEW, ABSTRACT;
	PROCEDURE (VAR o: Observer) OnDone*, NEW, EMPTY;
	PROCEDURE (VAR o: Observer) OnError* (code: INTEGER), NEW, EMPTY;

	PROCEDURE (VAR p: Pred) Test* (IN x: ActorV.Msg): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (VAR f: Mapper) Map* (IN x: ActorV.Msg; VAR y: ActorV.Msg), NEW, ABSTRACT;

	PROCEDURE (VAR a: Acc) Add* (IN x: ActorV.Msg), NEW, ABSTRACT;
	PROCEDURE (VAR a: Acc) Get* (VAR y: ActorV.Msg), NEW, ABSTRACT;
	PROCEDURE (VAR a: Acc) Reset*, NEW, EMPTY;

	PROCEDURE (IN b: Batch) Used* (): INTEGER;
	BEGIN
		RETURN 16 + b.n * b.size
	END Used;

	(* --- вызовы по адресу ---------------------------------------------------------------- *)

	PROCEDURE CallNext (VAR o: Observer; IN x: ActorV.Msg);
	BEGIN o.OnNext(x) END CallNext;

	PROCEDURE CallDone (VAR o: Observer);
	BEGIN o.OnDone END CallDone;

	PROCEDURE CallError (VAR o: Observer; code: INTEGER);
	BEGIN o.OnError(code) END CallError;

	PROCEDURE CallTest (VAR p: Pred; IN x: ActorV.Msg): BOOLEAN;
	BEGIN RETURN p.Test(x) END CallTest;

	PROCEDURE CallMap (VAR f: Mapper; IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN f.Map(x, y) END CallMap;

	PROCEDURE CallAdd (VAR a: Acc; IN x: ActorV.Msg);
	BEGIN a.Add(x) END CallAdd;

	PROCEDURE CallGet (VAR a: Acc; VAR y: ActorV.Msg);
	BEGIN a.Get(y) END CallGet;

	PROCEDURE CallReset (VAR a: Acc);
	BEGIN a.Reset END CallReset;

	PROCEDURE Plain (t: Kernel.Type): BOOLEAN;
	BEGIN
		RETURN t.ptroffs[0] < 0
	END Plain;

	(* --- Batch ---------------------------------------------------------------------------- *)

	PROCEDURE Get* (IN b: Batch; i: INTEGER; VAR x: ActorV.Msg): BOOLEAN;
	(** i-й элемент пачки (с 0) в x. FALSE — нет такого или размер x другой. *)
		VAR t: Kernel.Type; p: INTEGER;
	BEGIN
		t := Kernel.TypeOf(x);
		IF (i < 0) OR (i >= b.n) OR (t.size # b.size) THEN RETURN FALSE END;
		p := (b.head + i) MOD (batchBytes DIV b.size);
		S.MOVE(S.ADR(b.data[0]) + p * b.size, S.ADR(x), b.size);
		RETURN TRUE
	END Get;

	PROCEDURE Put (VAR b: Batch; a: S.ADDRESS; size: INTEGER): BOOLEAN;
		VAR cap, p: INTEGER;
	BEGIN
		IF b.n = 0 THEN b.size := size; b.head := 0 END;
		cap := batchBytes DIV size;
		IF (size # b.size) OR (b.n >= cap) THEN RETURN FALSE END;
		p := (b.head + b.n) MOD cap;
		S.MOVE(a, S.ADR(b.data[0]) + p * size, size); INC(b.n);
		RETURN TRUE
	END Put;

	(* --- сборка -------------------------------------------------------------------------- *)

	PROCEDURE Init* (VAR c: Chain; IN self: ActorV.Ref; id: INTEGER; IN sample: ActorV.Msg);
	(** Пустая цепочка номер id актора self (свой адрес — для таймеров), тип
		входа — тип sample. Прежние звенья и подписчики забываются, таймеры —
		нет (их Tick с прежним поколением отбросит OnTick). *)
		VAR t: Kernel.Type; i: INTEGER;
	BEGIN
		c.id := id; c.res := ok; c.closed := FALSE; c.finishing := FALSE;
		c.pushed := 0; c.emitted := 0; c.dropped := 0; c.self := self;
		FOR i := 0 TO c.nOps - 1 DO c.ops[i].kind := 0 END;
		FOR i := 0 TO maxSubs - 1 DO c.subs[i].no := 0 END;
		c.nOps := 0; c.nextNo := 1;
		t := Kernel.TypeOf(sample);
		IF ~Plain(t) THEN c.res := hasPointers END;
		c.typ0 := t; c.typ := t
	END Init;

	PROCEDURE AddOp (VAR c: Chain; kind: INTEGER; fn: S.ADDRESS; fnTag: Kernel.Type; n, ms: INTEGER);
		VAR g: INTEGER;
	BEGIN
		IF c.res # ok THEN RETURN END;
		IF c.nOps = maxOps THEN c.res := tooMany; RETURN END;
		g := c.ops[c.nOps].gen;
		c.ops[c.nOps].kind := kind; c.ops[c.nOps].fn := fn; c.ops[c.nOps].fnTag := fnTag;
		c.ops[c.nOps].n := n; c.ops[c.nOps].cnt := 0; c.ops[c.nOps].ms := ms;
		c.ops[c.nOps].tid := 0; c.ops[c.nOps].gen := g + 1; c.ops[c.nOps].armed := FALSE; c.ops[c.nOps].last := 0;
		c.ops[c.nOps].out := 0; c.ops[c.nOps].outTag := NIL;
		INC(c.nOps)
	END AddOp;

	PROCEDURE SetOut (VAR c: Chain; VAR to: ActorV.Msg);
		VAR t: Kernel.Type;
	BEGIN
		IF c.res # ok THEN RETURN END;
		t := Kernel.TypeOf(to);
		IF ~Plain(t) THEN c.res := hasPointers; RETURN END;
		c.ops[c.nOps - 1].out := S.ADR(to); c.ops[c.nOps - 1].outTag := t; c.typ := t
	END SetOut;

	PROCEDURE CheckIn (VAR c: Chain; IN from: ActorV.Msg);
	BEGIN
		IF (c.res = ok) & (Kernel.TypeOf(from) # c.typ) & ~(mutNoTypeCheck IN mutations) THEN c.res := badType END
	END CheckIn;

	PROCEDURE Map* (VAR c: Chain; VAR f: Mapper; IN from: ActorV.Msg; VAR to: ActorV.Msg);
	(** from — образец входа (тип цепочки), to — буфер выхода. *)
	BEGIN
		CheckIn(c, from); AddOp(c, opMap, S.ADR(f), Kernel.TypeOf(f), 0, 0); SetOut(c, to)
	END Map;

	PROCEDURE Filter* (VAR c: Chain; VAR p: Pred);
	BEGIN
		AddOp(c, opFilter, S.ADR(p), Kernel.TypeOf(p), 0, 0)
	END Filter;

	PROCEDURE Scan* (VAR c: Chain; VAR a: Acc; IN from: ActorV.Msg; VAR to: ActorV.Msg);
	(** На каждый элемент: a.Add, затем a.Get(to) — дальше идёт to. *)
	BEGIN
		CheckIn(c, from); AddOp(c, opScan, S.ADR(a), Kernel.TypeOf(a), 0, 0); SetOut(c, to)
	END Scan;

	PROCEDURE Take* (VAR c: Chain; n: INTEGER);
	(** Первые n элементов, затем Done. *)
	BEGIN
		AddOp(c, opTake, 0, NIL, n, 0)
	END Take;

	PROCEDURE Distinct* (VAR c: Chain; VAR seen: Seen);
	(** Элемент, байты которого уже были, отбрасывается (хеш 64 бита). *)
		VAR i: INTEGER;
	BEGIN
		seen.n := 0; seen.over := 0; FOR i := 0 TO seenCap - 1 DO seen.h[i] := 0 END;
		AddOp(c, opDistinct, S.ADR(seen), NIL, 0, 0)
	END Distinct;

	PROCEDURE Throttle* (VAR c: Chain; ms: INTEGER);
	(** Первый элемент проходит, следующие ms мс — отбрасываются. *)
	BEGIN
		AddOp(c, opThrottle, 0, NIL, 0, ms)
	END Throttle;

	PROCEDURE Debounce* (VAR c: Chain; ms: INTEGER; VAR hold: ActorV.Msg);
	(** Элемент проходит, если за ним ms мс не было другого; hold — буфер
		типа цепочки. *)
	BEGIN
		CheckIn(c, hold); AddOp(c, opDebounce, 0, NIL, 0, ms);
		IF c.res = ok THEN c.ops[c.nOps - 1].out := S.ADR(hold); c.ops[c.nOps - 1].outTag := c.typ END
	END Debounce;

	PROCEDURE Buffer* (VAR c: Chain; ms, n: INTEGER; VAR b: Batch);
	(** Элементы копятся в b; пачка уходит при n элементах или через ms мс
		после первого (ms = 0 — только по числу). Дальше тип цепочки — Batch. *)
	BEGIN
		IF (c.res = ok) & (c.typ.size > batchBytes) THEN c.res := tooBig END;
		b.n := 0; AddOp(c, opBuffer, 0, NIL, n, ms);
		IF c.res = ok THEN c.ops[c.nOps - 1].out := S.ADR(b); c.ops[c.nOps - 1].outTag := batchTag; c.typ := batchTag END
	END Buffer;

	PROCEDURE Window* (VAR c: Chain; ms: INTEGER; VAR a: Acc; IN from: ActorV.Msg; VAR to: ActorV.Msg);
	(** Окно ms мс от первого элемента: элементы — в a.Add, по сроку a.Get(to)
		уходит дальше и a.Reset. *)
	BEGIN
		CheckIn(c, from); AddOp(c, opWindow, S.ADR(a), Kernel.TypeOf(a), 0, ms); SetOut(c, to)
	END Window;

	PROCEDURE Delay* (VAR c: Chain; ms: INTEGER; VAR ring: Batch);
	(** Каждый элемент уходит дальше через ms мс, порядок сохраняется; ring
		держит ждущие (переполнение — элемент отбрасывается, dropped). *)
	BEGIN
		IF (c.res = ok) & (c.typ.size > batchBytes) THEN c.res := tooBig END;
		ring.n := 0; ring.head := 0; AddOp(c, opDelay, 0, NIL, 0, ms);
		IF c.res = ok THEN c.ops[c.nOps - 1].out := S.ADR(ring); c.ops[c.nOps - 1].outTag := c.typ END
	END Delay;

	(* --- подписчики ------------------------------------------------------------------------ *)

	PROCEDURE AddSub (VAR c: Chain; kind: INTEGER; adr: S.ADDRESS; tag: Kernel.Type; IN to: ActorV.Ref): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < maxSubs) & (c.subs[i].no # 0) DO INC(i) END;
		IF i = maxSubs THEN RETURN 0 END;
		c.subs[i].no := c.nextNo; INC(c.nextNo);
		c.subs[i].kind := kind; c.subs[i].adr := adr; c.subs[i].tag := tag; c.subs[i].to := to;
		RETURN c.subs[i].no
	END AddSub;

	PROCEDURE Subscribe* (VAR c: Chain; VAR o: Observer): INTEGER;
	(** Номер подписки (> 0) или 0 — мест нет. *)
		VAR none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none);
		RETURN AddSub(c, sObs, S.ADR(o), Kernel.TypeOf(o), none)
	END Subscribe;

	PROCEDURE Pipe* (VAR c: Chain; VAR to: Chain): INTEGER;
	(** Выход c — вход to (в том же акторе); несколько Pipe в одну to —
		слияние. 0 — мест нет или тип выхода c не тип входа to. *)
		VAR none: ActorV.Ref;
	BEGIN
		IF (c.typ # to.typ0) & ~(mutNoTypeCheck IN mutations) THEN RETURN 0 END;
		ActorV.Clear(none);
		RETURN AddSub(c, sPipe, S.ADR(to), NIL, none)
	END Pipe;

	PROCEDURE ObserveOn* (VAR c: Chain; IN to: ActorV.Ref): INTEGER;
	(** Граница: каждый элемент уходит актору to письмом (ActorV.Tell), конец —
		письмом Done, ошибка — Error. *)
	BEGIN
		RETURN AddSub(c, sRelay, 0, NIL, to)
	END ObserveOn;

	PROCEDURE Unsubscribe* (VAR c: Chain; no: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF no <= 0 THEN RETURN FALSE END;
		FOR i := 0 TO maxSubs - 1 DO
			IF c.subs[i].no = no THEN
				IF ~(mutNoUnsub IN mutations) THEN c.subs[i].no := 0 END;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END Unsubscribe;

	PROCEDURE Subscribers* (IN c: Chain): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO maxSubs - 1 DO IF c.subs[i].no # 0 THEN INC(n) END END;
		RETURN n
	END Subscribers;

	(* --- проход ------------------------------------------------------------------------------ *)

	PROCEDURE ^ PushAt (VAR c: Chain; a: S.ADDRESS; t: Kernel.Type): BOOLEAN;
	PROCEDURE ^ BatchFlush (VAR c: Chain; i: INTEGER);
	PROCEDURE ^ Finish (VAR c: Chain; err: BOOLEAN; code: INTEGER);

	PROCEDURE Deliver (VAR c: Chain; a: S.ADDRESS; t: Kernel.Type);
		VAR i: INTEGER; okp: BOOLEAN; pc: ChainP;
	BEGIN
		INC(c.emitted);
		FOR i := 0 TO maxSubs - 1 DO
			IF c.subs[i].no # 0 THEN
				CASE c.subs[i].kind OF
				| sObs: CallNext(S.THISRECORD(c.subs[i].adr, S.VAL(S.ADDRESS, c.subs[i].tag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)))
				| sPipe: pc := S.VAL(ChainP, c.subs[i].adr); okp := PushAt(pc^, a, t)
				| sRelay: okp := ActorV.Tell(c.subs[i].to, S.THISRECORD(a, S.VAL(S.ADDRESS, t)))
				END
			END
		END
	END Deliver;

	PROCEDURE Hash (a: S.ADDRESS; n: INTEGER; OUT slot: INTEGER): LONGINT;
	(* два 32-битных хеша байтов: ключ 64 бита и место в таблице; арифметика
	   INTEGER одинакова на i386 и amd64 *)
		VAR h1, h2, i: INTEGER; b: BYTE; h: LONGINT;
	BEGIN
		h1 := -2128831035; h2 := 5381;
		FOR i := 0 TO n - 1 DO S.GET(a + i, b); h1 := (h1 + b MOD 256) * 16777619; h2 := h2 * 33 + b MOD 256 END;
		slot := h1 MOD seenCap;
		h := 65536; h := h * h;	(* 2^32: константой i386-компилятор не берёт *)
		h := LONG(h1) * h + LONG(h2) MOD h;
		IF h = 0 THEN h := 1 END;
		RETURN h
	END Hash;

	PROCEDURE Seen0 (VAR s: Seen; h: LONGINT; p: INTEGER): BOOLEAN;
	(* TRUE — уже был; иначе запоминает *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO seenCap - 1 DO
			IF s.h[p] = h THEN RETURN TRUE END;
			IF s.h[p] = 0 THEN
				IF 2 * s.n >= seenCap THEN INC(s.over); RETURN FALSE END;
				s.h[p] := h; INC(s.n); RETURN FALSE
			END;
			p := (p + 1) MOD seenCap
		END;
		INC(s.over); RETURN FALSE
	END Seen0;

	PROCEDURE Arm (VAR c: Chain; i: INTEGER);
		VAR t: Tick; id: INTEGER;
	BEGIN
		t.chain := c.id; t.op := i; t.gen := c.ops[i].gen;
		IF ActorV.After(c.self, c.ops[i].ms, t, id) THEN c.ops[i].tid := id; c.ops[i].armed := TRUE
		ELSE INC(timerFails)
		END
	END Arm;

	PROCEDURE Disarm (VAR c: Chain; i: INTEGER);
		VAR okc: BOOLEAN;
	BEGIN
		IF c.ops[i].armed THEN
			IF ~(mutDebounceKeep IN mutations) OR (c.ops[i].kind # opDebounce) THEN
				okc := ActorV.Cancel(c.ops[i].tid); INC(c.ops[i].gen)
			END;
			c.ops[i].armed := FALSE
		END
	END Disarm;

	PROCEDURE Emit (VAR c: Chain; from: INTEGER; a: S.ADDRESS; t: Kernel.Type);
	(* элемент a типа t входит в звено from *)
		VAR i: INTEGER; op: OpP; now: LONGINT; take: BOOLEAN;
			b: BatchP; sn: SeenP; h: LONGINT; slot: INTEGER;
	BEGIN
		take := FALSE; i := from;
		WHILE i < c.nOps DO
			op := S.VAL(OpP, S.ADR(c.ops[i]));
			CASE op.kind OF
			| opMap:
				CallMap(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)),
					S.THISRECORD(op.out, S.VAL(S.ADDRESS, op.outTag)));
				a := op.out; t := op.outTag
			| opFilter:
				IF ~CallTest(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t))) THEN RETURN END
			| opScan:
				CallAdd(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)));
				CallGet(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(op.out, S.VAL(S.ADDRESS, op.outTag)));
				a := op.out; t := op.outTag
			| opTake:
				IF op.cnt >= op.n THEN RETURN END;
				INC(op.cnt); take := (op.cnt = op.n) & ~(mutTakeNoDone IN mutations)
			| opDistinct:
				sn := S.VAL(SeenP, op.fn); h := Hash(a, t.size, slot);
				IF Seen0(sn^, h, slot) & ~(mutDistinctOff IN mutations) THEN RETURN END
			| opThrottle:
				now := Kernel.Time();
				IF op.armed & (now - op.last < op.ms) & ~(mutThrottleOff IN mutations) THEN INC(c.dropped); RETURN END;
				op.last := now; op.armed := TRUE
			| opDebounce:
				Disarm(c, i); S.MOVE(a, op.out, t.size); op.cnt := 1; Arm(c, i);
				RETURN
			| opBuffer:
				b := S.VAL(BatchP, op.out);
				IF ~Put(b^, a, t.size) THEN INC(c.dropped); RETURN END;
				IF (op.n > 0) & (b.n >= op.n) THEN BatchFlush(c, i)
				ELSIF (op.ms > 0) & ~op.armed THEN Arm(c, i)
				END;
				RETURN
			| opWindow:
				CallAdd(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)));
				IF ~op.armed THEN Arm(c, i) END;
				RETURN
			| opDelay:
				b := S.VAL(BatchP, op.out);
				IF ~Put(b^, a, t.size) THEN INC(c.dropped); RETURN END;
				Arm(c, i); op.armed := FALSE;	(* у каждого элемента свой таймер *)
				RETURN
			END;
			INC(i)
		END;
		Deliver(c, a, t);
		IF take THEN Finish(c, FALSE, 0) END
	END Emit;

	PROCEDURE ^ FlushOp (VAR c: Chain; i: INTEGER);

	PROCEDURE BatchFlush (VAR c: Chain; i: INTEGER);
		VAR b: BatchP;
	BEGIN
		b := S.VAL(BatchP, c.ops[i].out);
		Disarm(c, i);
		IF b.n > 0 THEN Emit(c, i + 1, c.ops[i].out, batchTag); b.n := 0 END
	END BatchFlush;

	PROCEDURE FlushOp (VAR c: Chain; i: INTEGER);
	(* звено i отдаёт накопленное (по сроку или в конце) *)
		VAR op: OpP; b: BatchP; cap: INTEGER; tmp: S.ADDRESS;
	BEGIN
		op := S.VAL(OpP, S.ADR(c.ops[i]));
		CASE op.kind OF
		| opDebounce:
			Disarm(c, i);
			IF op.cnt > 0 THEN op.cnt := 0; Emit(c, i + 1, op.out, op.outTag) END
		| opBuffer: BatchFlush(c, i)
		| opWindow:
			Disarm(c, i);
			CallGet(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag)), S.THISRECORD(op.out, S.VAL(S.ADDRESS, op.outTag)));
			IF ~(mutWindowNoReset IN mutations) THEN CallReset(S.THISRECORD(op.fn, S.VAL(S.ADDRESS, op.fnTag))) END;
			Emit(c, i + 1, op.out, op.outTag)
		| opDelay:
			b := S.VAL(BatchP, op.out);
			IF b.n > 0 THEN
				cap := batchBytes DIV b.size;
				IF mutDelayLifo IN mutations THEN tmp := S.ADR(b.data[0]) + (b.head + b.n - 1) MOD cap * b.size
				ELSE tmp := S.ADR(b.data[0]) + b.head * b.size; b.head := (b.head + 1) MOD cap
				END;
				DEC(b.n);
				Emit(c, i + 1, tmp, op.outTag)	(* место освободится не раньше следующего Put: элемент читается сейчас *)
			END
		ELSE
		END
	END FlushOp;

	PROCEDURE PushAt (VAR c: Chain; a: S.ADDRESS; t: Kernel.Type): BOOLEAN;
	BEGIN
		IF c.closed OR (c.res # ok) OR (t # c.typ0) & ~(mutNoTypeCheck IN mutations) THEN INC(c.dropped); RETURN FALSE END;
		INC(c.pushed);
		Emit(c, 0, a, t);
		RETURN TRUE
	END PushAt;

	PROCEDURE Push* (VAR c: Chain; IN x: ActorV.Msg): BOOLEAN;
	(** Элемент в цепочку. FALSE — цепочка закрыта, не собрана или тип x не
		тип входа (dropped). *)
	BEGIN
		RETURN PushAt(c, S.ADR(x), Kernel.TypeOf(x))
	END Push;

	PROCEDURE OnTick* (VAR c: Chain; IN t: Tick): BOOLEAN;
	(** Письмо таймера: TRUE — оно этой цепочки (устаревшее молча отброшено). *)
		VAR op: OpP;
	BEGIN
		IF t.chain # c.id THEN RETURN FALSE END;
		IF c.closed OR (t.op < 0) OR (t.op >= c.nOps) THEN RETURN TRUE END;
		op := S.VAL(OpP, S.ADR(c.ops[t.op]));
		IF op.kind = opDelay THEN FlushOp(c, t.op)
		ELSIF t.gen = op.gen THEN op.armed := FALSE; FlushOp(c, t.op)
		END;
		RETURN TRUE
	END OnTick;

	PROCEDURE Finish (VAR c: Chain; err: BOOLEAN; code: INTEGER);
		VAR i: INTEGER; d: Done; e: Error; okt: BOOLEAN; b: BatchP;
	BEGIN
		IF c.closed OR c.finishing THEN RETURN END;
		c.finishing := TRUE;
		IF ~err THEN
			FOR i := 0 TO c.nOps - 1 DO
				IF c.ops[i].kind = opDelay THEN
					b := S.VAL(BatchP, c.ops[i].out);
					WHILE b.n > 0 DO FlushOp(c, i) END
				ELSIF (c.ops[i].kind # opBuffer) OR ~(mutNoFlushOnDone IN mutations) THEN
					IF (c.ops[i].kind # opWindow) OR c.ops[i].armed THEN FlushOp(c, i) END
				END
			END
		END;
		FOR i := 0 TO c.nOps - 1 DO Disarm(c, i) END;
		c.closed := TRUE;
		FOR i := 0 TO maxSubs - 1 DO
			IF c.subs[i].no # 0 THEN
				CASE c.subs[i].kind OF
				| sObs:
					IF err THEN CallError(S.THISRECORD(c.subs[i].adr, S.VAL(S.ADDRESS, c.subs[i].tag)), code)
					ELSE CallDone(S.THISRECORD(c.subs[i].adr, S.VAL(S.ADDRESS, c.subs[i].tag)))
					END
				| sPipe:	(* слияние: конец одного входа не закрывает общую цепочку *)
				| sRelay:
					IF err THEN e.chain := c.id; e.code := code; okt := ActorV.Tell(c.subs[i].to, e)
					ELSE d.chain := c.id; okt := ActorV.Tell(c.subs[i].to, d)
					END
				END
			END
		END;
		c.finishing := FALSE
	END Finish;

	PROCEDURE Complete* (VAR c: Chain);
	(** Конец потока: накопленное уходит, подписчикам OnDone (Done), цепочка закрыта. *)
	BEGIN
		Finish(c, FALSE, 0)
	END Complete;

	PROCEDURE Fail* (VAR c: Chain; code: INTEGER);
	(** Ошибка потока: накопленное теряется, подписчикам OnError (Error), цепочка закрыта. *)
	BEGIN
		Finish(c, TRUE, code)
	END Fail;

	PROCEDURE InitMod;
		VAR b: Batch; res: INTEGER; t: Tick; d: Done; e: Error;
	BEGIN
		batchTag := Kernel.TypeOf(b);
		ActorV.RegisterMsg(b, res); ActorV.RegisterMsg(t, res); ActorV.RegisterMsg(d, res); ActorV.RegisterMsg(e, res)
	END InitMod;

BEGIN
	InitMod
END ActorRx.
