MODULE ActorSeq;
(** Интерфейс одобрен владельцем 03.12.2026.

	Ленивые последовательности (pull, как F# seq / IEnumerable) без
	выделений (docs/vactors-plan.md, раздел 5а, П1; ADR 0053). Без акторов.

	Элемент — запись пользователя без указателей (расширение Item).
	Источник — запись с методом Next(VAR x): BOOLEAN. Цепочка Seq — запись
	фиксированного размера (на стеке, в глобальной переменной или в
	состоянии актора): массив звеньев Filter/Map/Take/Skip и до maxSources
	источников подряд (Concat). Звено хранит адреса записей пользователя
	(условие, преобразователь, буфер выхода) и их описатели: обобщённых
	типов и замыканий нет, состояние звена — поля записи пользователя.
	Записи, переданные в From/Concat/Filter/Map, должны жить, пока цепочка
	читается (сборщик BlackBox объекты не двигает).

	Типы сверяются по описателям при сборке: Map получает образец входа, он
	должен совпасть с текущим типом цепочки; Next — запись текущего типа;
	тип с указателем — отказ (hasPointers). Ошибка сборки ставит res, и
	Next возвращает FALSE.

	Seq — сама источник: цепочку можно вложить в другую (Concat, From).

	Источники модуля: Range (числа), Array (массив записей), Keys (ключи
	вида ActorVGrain.NextStored или хранилища Store.Next), Journal (письма
	журнала пачек ActorVGrain после записи с номером after).

	Небезопасный код (SYSTEM) — в этом модуле; модуль пользователя SYSTEM
	не импортирует. *)

	IMPORT S := SYSTEM, Kernel, ActorV, VG := ActorVGrain;

	CONST
		(** res *)
		ok* = 0;
		hasPointers* = 1;	(** в типе элемента указатель *)
		badType* = 2;	(** тип элемента не совпал с типом цепочки *)
		tooMany* = 3;	(** звеньев больше maxStages или источников больше maxSources *)
		badOrder* = 4;	(** Concat после звеньев, звено до From *)

		maxStages* = 16;
		maxSources* = 8;

		(** порчи — только для тестов (mutation) *)
		mutTakeLate* = 0;	(** Take проверяет предел после чтения источника: лишний элемент *)
		mutNoTypeCheck* = 1;	(** Map и Next не сверяют тип *)
		mutNoPtrCheck* = 2;	(** указатель в элементе не отвергается *)
		mutSkipShort* = 3;	(** Skip пропускает на один меньше *)
		mutConcatStop* = 4;	(** Concat: после первого источника конец *)
		mutJournalAll* = 5;	(** Journal не сверяет номер записи с after *)
		mutKeysRepeat* = 6;	(** Keys: позиция не сдвигается после ключа — повтор *)

		opFilter = 1; opMap = 2; opTake = 3; opSkip = 4;

		bHead = 8; recHead = 16; batchMagic = 56474231H;
		opKind = 1; opType = 2;
		maxDict = 256;

	TYPE
		(** Элемент: запись без указателей. *)
		Item* = ABSTRACT RECORD END;

		(** Число — элемент Range и Keys. *)
		Int* = RECORD (Item) v*: LONGINT END;

		(** Источник. *)
		Source* = ABSTRACT RECORD END;

		(** Условие Filter. *)
		Pred* = ABSTRACT RECORD END;

		(** Преобразователь Map: вход одного типа, выход другого. *)
		Mapper* = ABSTRACT RECORD END;

		(** Свёртка Fold: накопитель — поля записи пользователя. *)
		Folder* = ABSTRACT RECORD END;

		Stage = RECORD
			op, pad: INTEGER;
			fn: S.ADDRESS; fnTag: Kernel.Type;
			out: S.ADDRESS; outTag: Kernel.Type;
			n, cnt: LONGINT
		END;

		Src = RECORD adr: S.ADDRESS; tag: Kernel.Type END;

		(** Цепочка. Запись из нулей — пустая цепочка (Next = FALSE). *)
		Seq* = RECORD (Source)
			res-: INTEGER;	(** ok или причина отказа сборки *)
			pulled-, passed-: LONGINT;	(** прочитано из источников; выдано из Next *)
			nSrc, cur, nSt, size: INTEGER;
			done: BOOLEAN;
			typ, bufTag: Kernel.Type;	(* текущий тип; тип буфера источников *)
			buf: S.ADDRESS;
			src: ARRAY maxSources OF Src;
			st: ARRAY maxStages OF Stage
		END;

		(** Числа lo, lo + step, ... пока не дальше hi (step > 0: <= hi; step < 0: >= hi). *)
		Range* = RECORD (Source)
			lo-, hi-, step-, next: LONGINT; started: BOOLEAN
		END;

		(** Массив записей: n элементов подряд, первый — first. *)
		Array* = RECORD (Source)
			adr: S.ADDRESS; typ: Kernel.Type; n-, i-, size: INTEGER
		END;

		(** Ключи вида ActorVGrain: со снимком в хранилище (NextStored) или
			поднятые (NextActive); или ключи хранилища (Store.Next). *)
		Keys* = RECORD (Source)
			k: VG.Kind; st: VG.Store; kno, pos: INTEGER; active: BOOLEAN
		END;

		(** Письмо журнала пачек: номер записи, ключ, вид (Kind.id; 0 — вид
			не зарегистрирован), порядковый номер письма в записи, имя типа
			«Модуль.Тип», занятая длина и байты. *)
		Letter* = RECORD (Item)
			seq-, key-: LONGINT;
			kind-, no-, len-, pad: INTEGER;
			type-: ARRAY 64 OF CHAR;
			data-: ARRAY ActorV.maxMsg OF BYTE
		END;

		Reader = POINTER TO RECORD (VG.LogReader)
			want, got: LONGINT; have: BOOLEAN;
			b: POINTER TO ARRAY OF BYTE; len: INTEGER
		END;

		(** Письма журнала после записи after. Буфер записи — объект кучи,
			берётся при первом чтении и растёт до наибольшей записи. *)
		Journal* = RECORD (Source)
			log: VG.Log; rd: Reader;
			pend, pendRead: BOOLEAN;	(* FromPending: одна запись — несброшенная пачка *)
			seq-: LONGINT;	(** номер текущей записи *)
			pos, no: INTEGER;
			kinds: ARRAY maxDict OF INTEGER;
			types: ARRAY maxDict OF ARRAY 64 OF CHAR
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- методы, которые пишет пользователь ------------------------------------------- *)

	PROCEDURE (VAR s: Source) Next* (VAR x: Item): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — x — следующий элемент; FALSE — элементов больше нет. *)

	PROCEDURE (VAR p: Pred) Test* (IN x: Item): BOOLEAN, NEW, ABSTRACT;
	(** TRUE — элемент проходит. *)

	PROCEDURE (VAR f: Mapper) Map* (IN x: Item; VAR y: Item), NEW, ABSTRACT;
	(** y — запись выхода (буфер звена), её прежнее содержимое не очищается. *)

	PROCEDURE (VAR f: Folder) Add* (IN x: Item), NEW, ABSTRACT;

	(* --- вызовы по адресу ---------------------------------------------------------------- *)

	PROCEDURE CallNext (VAR s: Source; VAR x: Item): BOOLEAN;
	BEGIN
		RETURN s.Next(x)
	END CallNext;

	PROCEDURE CallTest (VAR p: Pred; IN x: Item): BOOLEAN;
	BEGIN
		RETURN p.Test(x)
	END CallTest;

	PROCEDURE CallMap (VAR f: Mapper; IN x: Item; VAR y: Item);
	BEGIN
		f.Map(x, y)
	END CallMap;

	PROCEDURE Plain (t: Kernel.Type): BOOLEAN;
	BEGIN
		RETURN (t.ptroffs[0] < 0) OR (mutNoPtrCheck IN mutations)
	END Plain;

	(* --- сборка -------------------------------------------------------------------------- *)

	PROCEDURE From* (VAR s: Seq; VAR src: Source; VAR buf: Item);
	(** Новая цепочка: источник src пишет элементы в buf (тип buf — тип
		цепочки). Прежние звенья забываются. *)
		VAR t: Kernel.Type;
	BEGIN
		s.res := ok; s.pulled := 0; s.passed := 0; s.nSrc := 0; s.cur := 0; s.nSt := 0; s.done := FALSE;
		t := Kernel.TypeOf(buf);
		IF ~Plain(t) THEN s.res := hasPointers; RETURN END;
		s.typ := t; s.bufTag := t; s.size := t.size; s.buf := S.ADR(buf);
		s.src[0].adr := S.ADR(src); s.src[0].tag := Kernel.TypeOf(src); s.nSrc := 1
	END From;

	PROCEDURE Concat* (VAR s: Seq; VAR src: Source);
	(** Ещё источник того же типа: читается, когда кончились прежние. До звеньев. *)
	BEGIN
		IF s.res # ok THEN RETURN END;
		IF (s.nSrc = 0) OR (s.nSt > 0) THEN s.res := badOrder; RETURN END;
		IF s.nSrc = maxSources THEN s.res := tooMany; RETURN END;
		s.src[s.nSrc].adr := S.ADR(src); s.src[s.nSrc].tag := Kernel.TypeOf(src); INC(s.nSrc)
	END Concat;

	PROCEDURE Add (VAR s: Seq; op: INTEGER; fn: S.ADDRESS; fnTag: Kernel.Type; n: LONGINT);
	BEGIN
		IF s.res # ok THEN RETURN END;
		IF s.nSrc = 0 THEN s.res := badOrder; RETURN END;
		IF s.nSt = maxStages THEN s.res := tooMany; RETURN END;
		s.st[s.nSt].op := op; s.st[s.nSt].fn := fn; s.st[s.nSt].fnTag := fnTag;
		s.st[s.nSt].out := 0; s.st[s.nSt].outTag := NIL;
		s.st[s.nSt].n := n; s.st[s.nSt].cnt := 0;
		INC(s.nSt)
	END Add;

	PROCEDURE Filter* (VAR s: Seq; VAR p: Pred);
	BEGIN
		Add(s, opFilter, S.ADR(p), Kernel.TypeOf(p), 0)
	END Filter;

	PROCEDURE Map* (VAR s: Seq; VAR f: Mapper; IN from: Item; VAR to: Item);
	(** Пред: тип from — текущий тип цепочки (иначе res = badType). Тип
		цепочки после звена — тип to; to — буфер звена. *)
		VAR t: Kernel.Type;
	BEGIN
		IF s.res # ok THEN RETURN END;
		IF (Kernel.TypeOf(from) # s.typ) & ~(mutNoTypeCheck IN mutations) THEN s.res := badType; RETURN END;
		t := Kernel.TypeOf(to);
		IF ~Plain(t) THEN s.res := hasPointers; RETURN END;
		Add(s, opMap, S.ADR(f), Kernel.TypeOf(f), 0);
		IF s.res = ok THEN
			s.st[s.nSt - 1].out := S.ADR(to); s.st[s.nSt - 1].outTag := t;
			s.typ := t; s.size := t.size
		END
	END Map;

	PROCEDURE Take* (VAR s: Seq; n: LONGINT);
	(** Не больше n элементов; источник после n-го не читается. *)
	BEGIN
		Add(s, opTake, 0, NIL, n)
	END Take;

	PROCEDURE Skip* (VAR s: Seq; n: LONGINT);
	BEGIN
		Add(s, opSkip, 0, NIL, n)
	END Skip;

	(* --- чтение -------------------------------------------------------------------------- *)

	PROCEDURE Spent (VAR s: Seq): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.nSt - 1 DO
			IF (s.st[i].op = opTake) & (s.st[i].cnt >= s.st[i].n) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Spent;

	PROCEDURE (VAR s: Seq) Next* (VAR x: Item): BOOLEAN;
	(** Следующий элемент цепочки. Пред: тип x — тип цепочки (иначе res =
		badType и FALSE). Без выделений. *)
		VAR a: S.ADDRESS; t: Kernel.Type; i: INTEGER; pass, got: BOOLEAN; skip: LONGINT;
	BEGIN
		IF (s.res # ok) OR s.done OR (s.nSrc = 0) THEN RETURN FALSE END;
		IF (Kernel.TypeOf(x) # s.typ) & ~(mutNoTypeCheck IN mutations) THEN s.res := badType; RETURN FALSE END;
		LOOP
			IF ~(mutTakeLate IN mutations) & Spent(s) THEN s.done := TRUE; RETURN FALSE END;
			got := FALSE;
			WHILE ~got & (s.cur < s.nSrc) DO
				got := CallNext(S.THISRECORD(s.src[s.cur].adr, S.VAL(S.ADDRESS, s.src[s.cur].tag)),
					S.THISRECORD(s.buf, S.VAL(S.ADDRESS, s.bufTag)));
				IF ~got THEN
					INC(s.cur);
					IF mutConcatStop IN mutations THEN s.cur := s.nSrc END
				END
			END;
			IF ~got THEN s.done := TRUE; RETURN FALSE END;
			INC(s.pulled);
			a := s.buf; t := s.bufTag; pass := TRUE; i := 0;
			WHILE pass & (i < s.nSt) DO
				CASE s.st[i].op OF
				| opFilter:
					pass := CallTest(S.THISRECORD(s.st[i].fn, S.VAL(S.ADDRESS, s.st[i].fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)))
				| opMap:
					CallMap(S.THISRECORD(s.st[i].fn, S.VAL(S.ADDRESS, s.st[i].fnTag)), S.THISRECORD(a, S.VAL(S.ADDRESS, t)),
						S.THISRECORD(s.st[i].out, S.VAL(S.ADDRESS, s.st[i].outTag)));
					a := s.st[i].out; t := s.st[i].outTag
				| opTake:
					IF s.st[i].cnt >= s.st[i].n THEN s.done := TRUE; RETURN FALSE END;
					INC(s.st[i].cnt)
				| opSkip:
					skip := s.st[i].n; IF mutSkipShort IN mutations THEN DEC(skip) END;
					IF s.st[i].cnt < skip THEN INC(s.st[i].cnt); pass := FALSE END
				END;
				INC(i)
			END;
			IF pass THEN
				S.MOVE(a, S.ADR(x), s.size); INC(s.passed);
				RETURN TRUE
			END
		END
	END Next;

	PROCEDURE Fold* (VAR s: Seq; VAR f: Folder; VAR x: Item): LONGINT;
	(** Читает цепочку до конца в x, каждый элемент — f.Add. Результат —
		число элементов. Пред: тип x — тип цепочки. *)
		VAR n: LONGINT;
	BEGIN
		n := 0;
		WHILE s.Next(x) DO f.Add(x); INC(n) END;
		RETURN n
	END Fold;

	PROCEDURE Count* (VAR s: Seq; VAR x: Item): LONGINT;
	(** Читает цепочку до конца в x; результат — число элементов. *)
		VAR n: LONGINT;
	BEGIN
		n := 0;
		WHILE s.Next(x) DO INC(n) END;
		RETURN n
	END Count;

	(* --- Range --------------------------------------------------------------------------- *)

	PROCEDURE SetRange* (VAR r: Range; lo, hi, step: LONGINT);
	(** Пред: step # 0 — 20. *)
	BEGIN
		ASSERT(step # 0, 20);
		r.lo := lo; r.hi := hi; r.step := step; r.next := lo; r.started := TRUE
	END SetRange;

	PROCEDURE (VAR r: Range) Next* (VAR x: Item): BOOLEAN;
	BEGIN
		IF ~r.started THEN RETURN FALSE END;
		IF (r.step > 0) & (r.next > r.hi) OR (r.step < 0) & (r.next < r.hi) THEN RETURN FALSE END;
		WITH x: Int DO
			x.v := r.next;
			(* следующий за hi не считается: у края LONGINT сложение переполнилось бы (на i386 — трап) *)
			IF (r.step > 0) & (r.next > r.hi - r.step) OR (r.step < 0) & (r.next < r.hi - r.step) THEN r.started := FALSE
			ELSE r.next := r.next + r.step
			END;
			RETURN TRUE
		ELSE RETURN FALSE
		END
	END Next;

	(* --- Array --------------------------------------------------------------------------- *)

	PROCEDURE Over* (VAR a: Array; IN first: Item; n: INTEGER);
	(** Источник — n записей подряд, начиная с first (first — элемент
		массива ARRAY OF T, n <= LEN(массива) — обязанность вызывающего). *)
	BEGIN
		ASSERT(n >= 0, 20);
		a.adr := S.ADR(first); a.typ := Kernel.TypeOf(first); a.size := a.typ.size; a.n := n; a.i := 0
	END Over;

	PROCEDURE (VAR a: Array) Next* (VAR x: Item): BOOLEAN;
	BEGIN
		IF (a.i >= a.n) OR (Kernel.TypeOf(x) # a.typ) THEN RETURN FALSE END;
		S.MOVE(a.adr + a.i * a.size, S.ADR(x), a.size); INC(a.i);
		RETURN TRUE
	END Next;

	(* --- Keys ---------------------------------------------------------------------------- *)

	PROCEDURE OverKind* (VAR s: Keys; k: VG.Kind);
	(** Ключи вида k со снимком в хранилище (ActorVGrain.NextStored). *)
	BEGIN
		ASSERT(k # NIL, 20);
		s.k := k; s.st := NIL; s.kno := 0; s.pos := 0; s.active := FALSE
	END OverKind;

	PROCEDURE OverActive* (VAR s: Keys; k: VG.Kind);
	(** Поднятые ключи вида k (ActorVGrain.NextActive): пока идёт обход,
		подъём и выгрузка ключей этого вида его ломают. *)
	BEGIN
		ASSERT(k # NIL, 20);
		s.k := k; s.st := NIL; s.kno := 0; s.pos := 0; s.active := TRUE
	END OverActive;

	PROCEDURE OverStore* (VAR s: Keys; st: VG.Store; kind: INTEGER);
	(** Ключи записей хранилища st с номером вида kind (Store.Next). *)
	BEGIN
		ASSERT(st # NIL, 20);
		s.k := NIL; s.st := st; s.kno := kind; s.pos := 0; s.active := FALSE
	END OverStore;

	PROCEDURE (VAR s: Keys) Next* (VAR x: Item): BOOLEAN;
		VAR key: LONGINT; p: INTEGER; got: BOOLEAN;
	BEGIN
		p := s.pos;
		IF (s.k # NIL) & s.active THEN got := VG.NextActive(s.k, s.pos, key)
		ELSIF s.k # NIL THEN got := VG.NextStored(s.k, s.pos, key)
		ELSIF s.st # NIL THEN got := s.st.Next(s.kno, s.pos, key)
		ELSE got := FALSE
		END;
		IF got & (mutKeysRepeat IN mutations) THEN s.pos := p END;
		IF ~got THEN RETURN FALSE END;
		WITH x: Int DO x.v := key; RETURN TRUE
		ELSE RETURN FALSE
		END
	END Next;

	(* --- Journal ------------------------------------------------------------------------- *)

	PROCEDURE (r: Reader) Batch (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF seq <= r.want THEN RETURN TRUE END;
		IF (r.b = NIL) OR (LEN(r.b^) < len) THEN NEW(r.b, MAX(len, 4096)) END;
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(r.b[0]), len) END;
		r.len := len; r.got := seq; r.have := TRUE;
		RETURN FALSE
	END Batch;

	PROCEDURE FromLog* (VAR j: Journal; log: VG.Log; after: LONGINT);
	(** Письма журнала log из записей с номером больше after, по порядку.
		Каждая следующая запись — один проход log.Read с начала (цена — на
		запись, не на письмо). *)
	BEGIN
		ASSERT(log # NIL, 20);
		j.log := log; j.pend := FALSE; IF j.rd = NIL THEN NEW(j.rd) END;
		j.rd.want := after; j.rd.got := after; j.rd.have := FALSE; j.rd.len := 0;
		IF mutJournalAll IN mutations THEN j.rd.want := 0; j.rd.got := 0 END;
		j.seq := after; j.pos := 0; j.no := 0
	END FromLog;

	PROCEDURE FromPending* (VAR j: Journal);
	(** Письма несброшенной пачки ActorVGrain (ReadPending): одна запись с
		номером lastSeq + 1. Вместе с FromLog (Concat) — журнал до «сейчас». *)
	BEGIN
		j.log := NIL; j.pend := TRUE; j.pendRead := FALSE; IF j.rd = NIL THEN NEW(j.rd) END;
		j.rd.want := MIN(LONGINT); j.rd.got := MIN(LONGINT); j.rd.have := FALSE; j.rd.len := 0;
		j.seq := 0; j.pos := 0; j.no := 0
	END FromPending;

	PROCEDURE GetName (a: S.ADDRESS; n: INTEGER; OUT s: ARRAY OF CHAR);
		VAR i: INTEGER; c: CHAR;
	BEGIN
		i := 0;
		WHILE (i < n DIV 2) & (i < LEN(s) - 1) DO S.GET(a + 2 * i, c); s[i] := c; INC(i) END;
		s[i] := 0X
	END GetName;

	PROCEDURE KindId (IN name: ARRAY OF CHAR): INTEGER;
		VAR k: VG.Kind;
	BEGIN
		k := VG.ThisKind(name);
		IF k = NIL THEN RETURN 0 ELSE RETURN k.id END
	END KindId;

	PROCEDURE Load (VAR j: Journal): BOOLEAN;
		VAR i, magic: INTEGER;
	BEGIN
		j.rd.have := FALSE; j.rd.want := j.rd.got;
		IF j.pend THEN
			IF j.pendRead THEN RETURN FALSE END;
			j.pendRead := TRUE;
			IF ~VG.ReadPending(j.rd) OR ~j.rd.have THEN RETURN FALSE END
		ELSIF ~j.log.Read(j.rd) OR ~j.rd.have THEN RETURN FALSE
		END;
		j.seq := j.rd.got; j.pos := bHead; j.no := 0;
		FOR i := 0 TO maxDict - 1 DO j.kinds[i] := 0; j.types[i] := "" END;
		IF j.rd.len < bHead THEN j.pos := j.rd.len; RETURN TRUE END;
		S.GET(S.ADR(j.rd.b[0]), magic); IF magic # batchMagic THEN j.pos := j.rd.len END;
		RETURN TRUE
	END Load;

	PROCEDURE (VAR j: Journal) Next* (VAR x: Item): BOOLEAN;
		VAR a: S.ADDRESS; key: LONGINT; kt, n, ki, ti: INTEGER; name: ARRAY 64 OF CHAR;
	BEGIN
		IF (j.log = NIL) & ~j.pend OR (j.rd = NIL) THEN RETURN FALSE END;
		WITH x: Letter DO
			LOOP
				IF ~j.rd.have OR (j.pos + recHead > j.rd.len) THEN
					IF ~Load(j) THEN RETURN FALSE END
				ELSE
					a := S.ADR(j.rd.b[0]) + j.pos;
					S.GET(a, key); S.GET(a + 8, kt); S.GET(a + 12, n);
					IF (n < 0) OR (n > j.rd.len - j.pos - recHead) OR (kt < 0) THEN j.pos := j.rd.len	(* испорчена; без j.pos + recHead + n: переполнение *)
					ELSE
						INC(j.pos, recHead + (n + 3) DIV 4 * 4);
						ki := kt DIV 65536; ti := kt MOD 65536;
						IF ki = 0 THEN
							GetName(a + recHead, n, name);
							IF (key > 0) & (key < maxDict) THEN
								IF kt = opKind THEN j.kinds[key] := KindId(name)
								ELSIF kt = opType THEN j.types[key] := name$
								END
							END
						ELSIF n <= LEN(x.data) THEN
							x.seq := j.seq; x.key := key; x.no := j.no; INC(j.no); x.len := n;
							IF ki < maxDict THEN x.kind := j.kinds[ki] ELSE x.kind := 0 END;
							IF ti < maxDict THEN x.type := j.types[ti]$ ELSE x.type := "" END;
							IF n > 0 THEN S.MOVE(a + recHead, S.ADR(x.data[0]), n) END;
							RETURN TRUE
						END
					END
				END
			END
		ELSE RETURN FALSE
		END
	END Next;

	PROCEDURE TypeNameOf (t: Kernel.Type; OUT name: ARRAY OF CHAR);
		VAR mn, tn: Kernel.Name; i, j: INTEGER;
	BEGIN
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		j := 0; i := 0;
		WHILE (mn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := mn[i]; INC(i); INC(j) END;
		IF j < LEN(name) - 1 THEN name[j] := "."; INC(j) END;
		i := 0; WHILE (tn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := tn[i]; INC(i); INC(j) END;
		name[j] := 0X
	END TypeNameOf;

	PROCEDURE Body* (IN l: Letter; VAR m: ActorV.Msg): BOOLEAN;
	(** Байты письма l в запись m, если тип m — тип письма; остаток m — нули. *)
		VAR t: Kernel.Type; name: ARRAY 64 OF CHAR; i: INTEGER; a: S.ADDRESS; z: BYTE;
	BEGIN
		z := 0; t := Kernel.TypeOf(m); TypeNameOf(t, name);
		IF (name # l.type) OR (l.len > t.size) THEN RETURN FALSE END;
		a := S.ADR(m);
		FOR i := 0 TO t.size - 1 DO S.PUT(a + i, z) END;
		IF l.len > 0 THEN S.MOVE(S.ADR(l.data[0]), a, l.len) END;
		RETURN TRUE
	END Body;

END ActorSeq.
