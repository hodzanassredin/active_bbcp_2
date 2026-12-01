MODULE ActorVGrain;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Виртуальные акторы поверх ядра ActorV (docs/vactors-plan.md, шаг 3;
	ADR 0046). Адрес — значение Id: вид и ключ (целое 64 бита; строка
	превращается в ключ процедурой KeyOf). Актора нет, пока ему не
	написали: первое письмо поднимает его (ячейка ActorV, состояние из
	снимка хранилища), простаивающий выгружается (Tick: снимок и
	остановка), следующее письмо поднимает снова.

	Состояние — две записи без указателей вне кучи:
	- сохраняемая — расширение State; это состояние ячейки ActorV, снимок —
	  копия её байтов с заголовком версии; указатель или раскладка,
	  разная на i386 и amd64, — отказ при регистрации вида;
	- временная — расширение Temp; в снимок не идёт, после каждого подъёма
	  и перезапуска заполнена нулями (наблюдатели, кеш).
	Вид без хранилища (store = NIL) — «без журнала»: выгрузка просто
	забывает актора, подъём начинается с нулей.

	Снимок (как Stores): заголовок 16 байт — номер имени типа состояния по
	словарю хранилища, байт версии, длина, ноль; затем байты записи.
	Подъём: имя типа и версия совпали, длина равна размеру — копия байтов;
	версия другая и для неё есть перевод (AddConverter) — запись старого
	типа на байтах снимка и Converter.Convert; иначе актор «чужой»: письмо
	отвергается (alien), байты в хранилище не трогаются.

	Исполнение — ActorV.Run. Трап в обработчике решает стратегия корня
	ActorV (SetRootStrategy); перезапуск снова поднимает состояние из
	снимка (изменения после подъёма теряются). Запрос без ожидания —
	Request, ответ — ActorV.Reply. Ask (с ожиданием) — только вне Run;
	из любого обработчика — трап askInHandler.

	Небезопасный код (SYSTEM) — в этом модуле и в ActorV; модуль
	пользователя SYSTEM не импортирует. Только Linux (LinLibc.mmap). *)

	IMPORT S := SYSTEM, Kernel, Libc := LinLibc, ActorV;

	CONST
		(** результаты: res у RegisterKind/AddConverter, lastRes после отказа *)
		ok* = 0;
		hasPointers* = 1;	(** в записи указатель *)
		notPortable* = 2;	(** раскладка i386 и amd64 расходится (подсказка — ActorV.hint) *)
		noMemory* = 4;	(** система не дала памяти *)
		alien* = 7;	(** снимок ключа не читается: чужой тип или версия без перевода *)
		storeFailed* = 8;	(** хранилище не приняло снимок: актор не выгружен *)
		askTimeout* = 9;	(** Ask: ответа нет в срок *)
		wrongAnswer* = 10;	(** Ask: ответ другого типа *)
		refused* = 11;	(** ActorV отказал (причина — ActorV.lastRes) *)
		badVersion* = 12;	(** AddConverter: версия равна текущей или вне 0..255 *)

		askInHandler* = 24;	(** трап: Ask из обработчика письма *)

		(** порчи — только для тестов (mutation) *)
		mutNoTempZero* = 0;	(** временная часть не обнуляется при подъёме *)
		mutNoSave* = 1;	(** выгрузка не пишет снимок *)
		mutNoVersionCheck* = 2;	(** версия снимка не сверяется *)
		mutNoPtrCheck* = 3;	(** указатель в состоянии не отвергается *)
		mutKeepStale* = 4;	(** запись таблицы не убирается при выгрузке *)
		mutNoShift* = 5;	(** удаление из таблицы без сдвига (дыра рвёт цепочку) *)
		mutIgnoreMailbox* = 6;	(** выгружается и актор с письмами в ящике *)
		mutNoAskTrap* = 7;	(** Ask из обработчика не трап *)
		mutSaveTemp* = 8;	(** в снимок идёт временная часть вместо сохраняемой *)
		mutNoTypeCheck* = 9;	(** имя типа в заголовке снимка не сверяется *)

		snapHead = 16;
		chunkCells = 4096;
		sideBytes = 24;
		page = 4096;
		arenaBytes = 100000H;

		fUp = 0;	(* ячейка получила Started: следующий Started — перезапуск *)

	TYPE
		(** Адрес виртуального актора: вид и ключ. 16 байт, одинаково на i386
			и amd64 — можно класть в письма и состояния. *)
		Id* = RECORD
			kind-, pad-: INTEGER;
			key-: LONGINT
		END;

		(** Сохраняемая часть состояния: запись без указателей. *)
		State* = ABSTRACT RECORD (ActorV.State) END;

		(** Временная часть состояния: не в снимок, после подъёма нули. *)
		Temp* = ABSTRACT RECORD END;
		NoTemp* = RECORD (Temp) END;	(** вид без временной части *)

		(** Перевод снимка старой версии в текущую. *)
		Converter* = POINTER TO ABSTRACT RECORD END;

		(** Хранилище снимков. Записи — по паре (номер вида, ключ); номера
			имён — словарь хранилища: то же имя — тот же номер. *)
		Store* = POINTER TO ABSTRACT RECORD END;

		MemStore* = POINTER TO LIMITED RECORD (Store)
			count-: INTEGER;	(** записей *)
			bytes-, garbage-: LONGINT;	(** байт в записях; байт, брошенных при росте записи *)
			tab: S.ADDRESS; cap: INTEGER;
			arena: S.ADDRESS; used: INTEGER;
			names: POINTER TO ARRAY OF POINTER TO ARRAY OF CHAR; nNames: INTEGER
		END;

		Conv = POINTER TO RECORD
			version: INTEGER;
			typ: Kernel.Type;
			c: Converter;
			next: Conv
		END;

		Addrs = POINTER TO ARRAY OF S.ADDRESS;

		Kind* = POINTER TO LIMITED RECORD
			id-: INTEGER;	(** номер вида, с 1; он же Id.kind *)
			version-: INTEGER;	(** версия снимка, 0..255 *)
			idle-: INTEGER;	(** тиков без писем до выгрузки; 0 — не выгружать *)
			clock-: INTEGER;	(** проходов Tick *)
			active-: INTEGER;	(** поднятых сейчас *)
			activations-, passivations-, loads-, saves-, converted-, aliens-: LONGINT;
			store-: Store;	(** NIL — вид без журнала *)
			name: POINTER TO ARRAY OF CHAR;
			vk: ActorV.Kind;
			typ, ttyp: Kernel.Type;
			size, tsize, stride: INTEGER;
			kindNo, typeNo: INTEGER;	(* номера в словаре хранилища *)
			convs: Conv;
			side: Addrs; nside: INTEGER;
			tab: S.ADDRESS; cap: INTEGER;
			cursor: INTEGER
		END;

		SideRec = RECORD key: LONGINT; gen, last, flags, pad: INTEGER END;
		Side = POINTER [untagged] TO SideRec;
		TabRec = RECORD key: LONGINT; i, gen: INTEGER END;
		TE = POINTER [untagged] TO TabRec;
		StRec = RECORD key: LONGINT; type, len, cap, pad: INTEGER; adr: S.ADDRESS END;
		SE = POINTER [untagged] TO StRec;

		(* Ask: местный актор-посредник *)
		AskBox = RECORD (ActorV.State)
			phase, id, len, timedOut, ms, pad: INTEGER;
			to: ActorV.Ref;
			typ: S.ADDRESS;
			buf: ARRAY ActorV.maxMsg OF BYTE
		END;

		Loader = RECORD (ActorV.Visitor) k: Kind; res: INTEGER END;
		Saver = RECORD (ActorV.Visitor) k: Kind END;
		AskSet = RECORD (ActorV.Visitor) to: ActorV.Ref; ms: INTEGER END;
		AskGet = RECORD (ActorV.Visitor) phase, timedOut, len: INTEGER; typ, dst: S.ADDRESS END;

	VAR
		lastRes-: INTEGER;	(** причина последнего отказа *)
		mutations*: SET;	(** порчи для тестов *)

		kinds: POINTER TO ARRAY OF Kind; nKinds: INTEGER;
		byV: POINTER TO ARRAY OF Kind;	(* номер вида ActorV -> вид *)
		buf: POINTER TO ARRAY OF BYTE;	(* снимок: заголовок и байты *)
		scr: S.ADDRESS; scrBytes: INTEGER;	(* выровненная копия старого снимка для перевода *)
		curK: Kind; curI: INTEGER;	(* чей обработчик идёт *)

		askKind: ActorV.Kind; asker: ActorV.Ref; askSample: AskBox;

	(* --- методы, которые пишет пользователь ------------------------------------------- *)

	PROCEDURE (VAR s: State) Handle* (IN self: Id; VAR t: Temp; VAR m: ActorV.Msg), NEW, ABSTRACT;
	(** Обработчик письма. self — адрес актора, t — временная часть, m —
		письмо (лежит в блоке ActorV до возврата). Первое письмо после
		подъёма — ActorV.Started (состояние уже из снимка), последнее —
		ActorV.Stopping (изменения в нём в снимок не попадают). *)

	PROCEDURE (c: Converter) Convert* (IN old: State; VAR s: State): BOOLEAN, NEW, ABSTRACT;
	(** old — снимок старой версии в виде её типа; s — новое состояние
		(нули). FALSE — перевод невозможен: актор «чужой». *)

	PROCEDURE (s: Store) TypeNo* (IN name: ARRAY OF CHAR): INTEGER, NEW, ABSTRACT;
	(** Пост: номер имени в словаре хранилища, с 1; то же имя — тот же номер. *)

	PROCEDURE (s: Store) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — первые len байт b записаны под (kind, key) вместо прежних. *)

	PROCEDURE (s: Store) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — запись есть, len — её длина, в b — первые MIN(len, LEN(b)) байт. *)

	PROCEDURE (s: Store) Delete* (kind: INTEGER; key: LONGINT), NEW, ABSTRACT;

	(* --- память вне кучи ------------------------------------------------------------ *)

	PROCEDURE Map (bytes: S.ADDRESS): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		IF a = Libc.MAP_FAILED THEN a := 0 END;
		RETURN a
	END Map;

	PROCEDURE Unmap (a, bytes: S.ADDRESS);
		VAR res: INTEGER;
	BEGIN
		IF a # 0 THEN res := Libc.munmap(a, bytes); ASSERT(res = 0, 102) END
	END Unmap;

	PROCEDURE Pages (n, unit: INTEGER): S.ADDRESS;
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * unit;
		RETURN (b + (page - 1)) DIV page * page
	END Pages;

	PROCEDURE Zero (a: S.ADDRESS; n: INTEGER);
		VAR z: BYTE;
	BEGIN
		z := 0;
		WHILE (n > 0) & (a MOD 4 # 0) DO S.PUT(a, z); INC(a); DEC(n) END;
		WHILE n >= 4 DO S.PUT(a, 0); INC(a, 4); DEC(n, 4) END;
		WHILE n > 0 DO S.PUT(a, z); INC(a); DEC(n) END
	END Zero;

	(* LONGINT по 16 бит. На i386 умножение LONGINT идёт через FPU и при
	   переполнении даёт трап 143, поэтому хеши считаются без переполнения
	   LONGINT: частями по 16 бит (INTEGER-умножение переносится по модулю). *)

	PROCEDURE Split (x: LONGINT; VAR l: ARRAY OF INTEGER);
		VAR j: INTEGER;
	BEGIN
		FOR j := 0 TO 2 DO l[j] := SHORT(x MOD 10000H); x := x DIV 10000H END;
		l[3] := SHORT(x MOD 10000H)
	END Split;

	PROCEDURE Join (IN l: ARRAY OF INTEGER): LONGINT;
		VAR top: INTEGER;
	BEGIN
		top := l[3]; IF top >= 8000H THEN DEC(top, 10000H) END;
		RETURN ((LONG(top) * 10000H + l[2]) * 10000H + l[1]) * 10000H + l[0]
	END Join;

	PROCEDURE Slot (key: LONGINT; kind, cap: INTEGER): INTEGER;
	(* Пост: 0 <= результат < cap (cap — степень двойки). *)
		VAR l: ARRAY 4 OF INTEGER; x: INTEGER;
	BEGIN
		Split(key, l);
		x := ((l[3] * 31 + l[2]) * 65599 + l[1]) * 65599 + l[0] + kind;
		x := x * (-1640531535);	(* 9E3779B1H *)
		x := ORD(BITS(x) / BITS(ASH(x, -15)));
		x := x * (-2048144789);	(* 85EBCA6BH *)
		x := ORD(BITS(x) / BITS(ASH(x, -13)));
		RETURN x MOD cap
	END Slot;

	(* --- ключ из строки ---------------------------------------------------------------- *)

	PROCEDURE Mix (h: LONGINT; b: INTEGER): LONGINT;
	(* (h XOR b) * (2^40 + 1B3H) по модулю 2^64 — шаг FNV-1a 64. *)
		VAR l, r: ARRAY 4 OF INTEGER; c: LONGINT; j: INTEGER;
	BEGIN
		Split(h, l);
		l[0] := ORD(BITS(l[0]) / BITS(b));
		c := 0;
		FOR j := 0 TO 3 DO
			c := c + LONG(l[j]) * 1B3H;
			IF j >= 2 THEN c := c + LONG(l[j - 2]) * 100H END;	(* 2^40 = 100H в части 2 *)
			r[j] := SHORT(c MOD 10000H); c := c DIV 10000H
		END;
		RETURN Join(r)
	END Mix;

	PROCEDURE KeyOf* (IN s: ARRAY OF CHAR): LONGINT;
	(** Ключ из строки: FNV-1a 64 по знакам (по два байта на знак) до 0X.
		Разные строки могут дать один ключ (вероятность ~ n²/2^65 при n
		строках): строки, которым это недопустимо, держат справочник. *)
		VAR h: LONGINT; i: INTEGER;
	BEGIN
		h := -3750763034362895579; i := 0;
		WHILE (i < LEN(s)) & (s[i] # 0X) DO
			h := Mix(Mix(h, ORD(s[i]) MOD 256), ORD(s[i]) DIV 256); INC(i)
		END;
		RETURN h
	END KeyOf;

	(* --- хранилище в памяти ------------------------------------------------------------ *)

	PROCEDURE StAt (st: MemStore; p: INTEGER): SE;
	BEGIN
		RETURN S.VAL(SE, st.tab + p * SIZE(StRec))
	END StAt;

	PROCEDURE StFind (st: MemStore; kind: INTEGER; key: LONGINT; OUT p: INTEGER): BOOLEAN;
		VAR e: SE;
	BEGIN
		p := Slot(key, kind * 7919, st.cap);
		LOOP
			e := StAt(st, p);
			IF e.type = 0 THEN RETURN FALSE END;
			IF (e.type = kind) & (e.key = key) THEN RETURN TRUE END;
			p := (p + 1) MOD st.cap
		END
	END StFind;

	PROCEDURE StGrow (st: MemStore): BOOLEAN;
		VAR old: S.ADDRESS; ocap, i, p: INTEGER; e, f: SE; t: S.ADDRESS;
	BEGIN
		ocap := st.cap; old := st.tab;
		IF ocap = 0 THEN st.cap := 1024 ELSE st.cap := 2 * ocap END;
		t := Map(Pages(st.cap, SIZE(StRec)));
		IF t = 0 THEN st.cap := ocap; RETURN FALSE END;
		st.tab := t;
		FOR i := 0 TO ocap - 1 DO
			e := S.VAL(SE, old + i * SIZE(StRec));
			IF e.type # 0 THEN
				IF StFind(st, e.type, e.key, p) THEN END;
				f := StAt(st, p); f^ := e^
			END
		END;
		IF old # 0 THEN Unmap(old, Pages(ocap, SIZE(StRec))) END;
		RETURN TRUE
	END StGrow;

	PROCEDURE StSpace (st: MemStore; n: INTEGER): S.ADDRESS;
	(* Пост: место под n байт (n кратно 8) или 0. *)
		VAR a: S.ADDRESS;
	BEGIN
		IF n > arenaBytes DIV 4 THEN RETURN Map(Pages(n, 1)) END;
		IF (st.arena = 0) OR (st.used + n > arenaBytes) THEN
			a := Map(arenaBytes); IF a = 0 THEN RETURN 0 END;
			st.arena := a; st.used := 0
		END;
		a := st.arena + st.used; INC(st.used, n);
		RETURN a
	END StSpace;

	PROCEDURE (st: MemStore) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER; nn: POINTER TO ARRAY OF POINTER TO ARRAY OF CHAR;
	BEGIN
		FOR i := 0 TO st.nNames - 1 DO IF st.names[i]^ = name$ THEN RETURN i + 1 END END;
		IF st.nNames = LEN(st.names) THEN
			NEW(nn, 2 * st.nNames); FOR i := 0 TO st.nNames - 1 DO nn[i] := st.names[i] END; st.names := nn
		END;
		NEW(st.names[st.nNames], LEN(name$) + 1); st.names[st.nNames]^ := name$; INC(st.nNames);
		RETURN st.nNames
	END TypeNo;

	PROCEDURE (st: MemStore) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR p, cap: INTEGER; e: SE; a: S.ADDRESS;
	BEGIN
		ASSERT(kind > 0, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21);
		IF (2 * (st.count + 1) > st.cap) & ~StGrow(st) THEN RETURN FALSE END;
		IF StFind(st, kind, key, p) THEN
			e := StAt(st, p);
			IF len <= e.cap THEN
				IF len > 0 THEN S.MOVE(S.ADR(b[0]), e.adr, len) END;
				INC(st.bytes, len - e.len); e.len := len; RETURN TRUE
			END;
			INC(st.garbage, e.cap)
		END;
		cap := (len + 7) DIV 8 * 8; IF cap = 0 THEN cap := 8 END;
		a := StSpace(st, cap); IF a = 0 THEN RETURN FALSE END;
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), a, len) END;
		e := StAt(st, p);
		IF e.type = 0 THEN INC(st.count); e.len := 0 END;
		INC(st.bytes, len - e.len);
		e.type := kind; e.key := key; e.len := len; e.cap := cap; e.adr := a;
		RETURN TRUE
	END Put;

	PROCEDURE (st: MemStore) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
		VAR p, n: INTEGER; e: SE;
	BEGIN
		len := 0;
		IF (st.cap = 0) OR ~StFind(st, kind, key, p) THEN RETURN FALSE END;
		e := StAt(st, p); len := e.len;
		n := MIN(len, LEN(b));
		IF n > 0 THEN S.MOVE(e.adr, S.ADR(b[0]), n) END;
		RETURN TRUE
	END Get;

	PROCEDURE (st: MemStore) Delete* (kind: INTEGER; key: LONGINT);
		VAR i, j, h: INTEGER; e, f: SE;
	BEGIN
		IF (st.cap = 0) OR ~StFind(st, kind, key, i) THEN RETURN END;
		e := StAt(st, i); DEC(st.bytes, e.len); INC(st.garbage, e.cap); DEC(st.count);
		j := i;
		LOOP	(* сдвиг назад: цепочка без дыр *)
			j := (j + 1) MOD st.cap; f := StAt(st, j);
			IF f.type = 0 THEN EXIT END;
			h := Slot(f.key, f.type * 7919, st.cap);
			IF (i <= j) & ((h <= i) OR (h > j)) OR (i > j) & (h <= i) & (h > j) THEN
				StAt(st, i)^ := f^; i := j
			END
		END;
		StAt(st, i).type := 0
	END Delete;

	PROCEDURE NewMemStore* (): MemStore;
	(** Хранилище снимков в памяти процесса (вне кучи): живёт, пока жив
		процесс. Запись растёт — новое место, старое брошено (garbage). *)
		VAR st: MemStore;
	BEGIN
		NEW(st); NEW(st.names, 8);
		RETURN st
	END NewMemStore;

	(* --- таблица «ключ -> ячейка» вида --------------------------------------------- *)

	PROCEDURE TAt (k: Kind; p: INTEGER): TE;
	BEGIN
		RETURN S.VAL(TE, k.tab + p * SIZE(TabRec))
	END TAt;

	PROCEDURE ^ RefOf (k: Kind; i, gen: INTEGER; OUT r: ActorV.Ref);

	PROCEDURE EntryRef (k: Kind; p: INTEGER; OUT r: ActorV.Ref);
	(* Поля записи — через локальные: компилятор amd64 кладёт INTEGER-поле
	   параметром командой push m64 и читает 4 байта за полем; у последней
	   записи таблицы это байты за концом отображения (трап 203, найдено
	   стресс-тестом 01.12.2026). *)
		VAR e: TE; i, gen: INTEGER;
	BEGIN
		e := TAt(k, p); i := e.i; gen := e.gen;
		RefOf(k, i, gen, r)
	END EntryRef;

	PROCEDURE TFind (k: Kind; key: LONGINT; OUT p: INTEGER): BOOLEAN;
		VAR e: TE;
	BEGIN
		p := Slot(key, 0, k.cap);
		LOOP
			e := TAt(k, p);
			IF e.gen = 0 THEN RETURN FALSE END;
			IF e.key = key THEN RETURN TRUE END;
			p := (p + 1) MOD k.cap
		END
	END TFind;

	PROCEDURE TGrow (k: Kind): BOOLEAN;
		VAR old, t: S.ADDRESS; ocap, i, p: INTEGER; e: TE;
	BEGIN
		ocap := k.cap; old := k.tab;
		IF ocap = 0 THEN k.cap := 1024 ELSE k.cap := 2 * ocap END;
		t := Map(Pages(k.cap, SIZE(TabRec)));
		IF t = 0 THEN k.cap := ocap; RETURN FALSE END;
		k.tab := t;
		FOR i := 0 TO ocap - 1 DO
			e := S.VAL(TE, old + i * SIZE(TabRec));
			IF e.gen # 0 THEN
				IF TFind(k, e.key, p) THEN END;
				TAt(k, p)^ := e^
			END
		END;
		IF old # 0 THEN Unmap(old, Pages(ocap, SIZE(TabRec))) END;
		RETURN TRUE
	END TGrow;

	PROCEDURE TRemove (k: Kind; i: INTEGER);
		VAR j, h: INTEGER; f: TE;
	BEGIN
		DEC(k.active);
		IF mutNoShift IN mutations THEN TAt(k, i).gen := 0; RETURN END;
		j := i;
		LOOP
			j := (j + 1) MOD k.cap; f := TAt(k, j);
			IF f.gen = 0 THEN EXIT END;
			h := Slot(f.key, 0, k.cap);
			IF (i <= j) & ((h <= i) OR (h > j)) OR (i > j) & (h <= i) & (h > j) THEN
				TAt(k, i)^ := f^; i := j
			END
		END;
		TAt(k, i).gen := 0
	END TRemove;

	(* --- ячейки: ключ, поколение, временная часть ------------------------------------- *)

	PROCEDURE SideOf (k: Kind; i: INTEGER): Side;
	BEGIN
		RETURN S.VAL(Side, k.side[i DIV chunkCells] + (i MOD chunkCells) * k.stride)
	END SideOf;

	PROCEDURE EnsureSide (k: Kind; i: INTEGER): BOOLEAN;
		VAR a: S.ADDRESS; na: Addrs; j: INTEGER;
	BEGIN
		WHILE i DIV chunkCells >= k.nside DO
			a := Map(Pages(chunkCells, k.stride)); IF a = 0 THEN RETURN FALSE END;
			IF k.nside = LEN(k.side) THEN
				NEW(na, 2 * k.nside); FOR j := 0 TO k.nside - 1 DO na[j] := k.side[j] END; k.side := na
			END;
			k.side[k.nside] := a; INC(k.nside)
		END;
		RETURN TRUE
	END EnsureSide;

	PROCEDURE RefOf (k: Kind; i, gen: INTEGER; OUT r: ActorV.Ref);
		VAR h: ActorV.Ref;
	BEGIN
		ActorV.Clear(h); r := h;
		S.PUT(S.ADR(r) + 4, k.vk.id); S.PUT(S.ADR(r) + 8, i); S.PUT(S.ADR(r) + 12, gen)	(* Ref: node, kind, i, gen *)
	END RefOf;

	(* --- снимок ---------------------------------------------------------------------- *)

	PROCEDURE HeadPut (typeNo, version, len: INTEGER);
	BEGIN
		S.PUT(S.ADR(buf[0]), typeNo); S.PUT(S.ADR(buf[0]) + 4, version);
		S.PUT(S.ADR(buf[0]) + 8, len); S.PUT(S.ADR(buf[0]) + 12, 0)
	END HeadPut;

	PROCEDURE (VAR v: Saver) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
		VAR k: Kind;
	BEGIN
		k := v.k;
		HeadPut(k.typeNo, k.version, k.size);
		IF mutSaveTemp IN mutations THEN
			S.MOVE(S.VAL(S.ADDRESS, SideOf(k, self.i)) + sideBytes, S.ADR(buf[snapHead]), MIN(k.size, k.tsize))
		ELSIF k.size > 0 THEN S.MOVE(S.ADR(s), S.ADR(buf[snapHead]), k.size)
		END
	END Do;

	PROCEDURE Save (k: Kind; key: LONGINT; IN r: ActorV.Ref): BOOLEAN;
		VAR sv: Saver;
	BEGIN
		IF (k.store = NIL) OR (mutNoSave IN mutations) THEN RETURN TRUE END;
		sv.k := k;
		IF ~ActorV.With(r, sv) THEN RETURN FALSE END;
		IF ~k.store.Put(k.kindNo, key, buf^, snapHead + k.size) THEN lastRes := storeFailed; RETURN FALSE END;
		INC(k.saves);
		RETURN TRUE
	END Save;

	PROCEDURE ConvertOld (c: Converter; IN old: State; VAR s: State): BOOLEAN;
	BEGIN
		RETURN c.Convert(old, s)
	END ConvertOld;

	PROCEDURE FillFrom (k: Kind; len: INTEGER; VAR s: State): INTEGER;
	(* buf — снимок длины len. Пост: ok — s поднято (копия или перевод), alien — нет. *)
		VAR typeNo, version, size: INTEGER; c: Conv;
	BEGIN
		IF len < snapHead THEN RETURN alien END;
		S.GET(S.ADR(buf[0]), typeNo); S.GET(S.ADR(buf[0]) + 4, version); S.GET(S.ADR(buf[0]) + 8, size);
		IF (typeNo # k.typeNo) & ~(mutNoTypeCheck IN mutations) OR (size # len - snapHead) THEN RETURN alien END;
		IF (version = k.version) & (size = k.size) OR (mutNoVersionCheck IN mutations) & (size = k.size) THEN
			IF size > 0 THEN S.MOVE(S.ADR(buf[snapHead]), S.ADR(s), size) END;
			RETURN ok
		END;
		c := k.convs; WHILE (c # NIL) & (c.version # version) DO c := c.next END;
		IF (c = NIL) OR (c.typ.size # size) OR (size > scrBytes) THEN RETURN alien END;
		IF size > 0 THEN S.MOVE(S.ADR(buf[snapHead]), scr, size) END;
		Zero(S.ADR(s), k.size);
		IF ConvertOld(c.c, S.THISRECORD(scr, S.VAL(S.ADDRESS, c.typ)), s) THEN INC(k.converted); RETURN ok END;
		Zero(S.ADR(s), k.size);
		RETURN alien
	END FillFrom;

	PROCEDURE Read (k: Kind; key: LONGINT; OUT got: BOOLEAN; OUT len: INTEGER);
	BEGIN
		got := FALSE; len := 0;
		IF k.store # NIL THEN
			got := k.store.Get(k.kindNo, key, buf^, len);
			IF got & (len > LEN(buf)) THEN len := LEN(buf) + 1 END	(* длиннее любого нашего — чужой *)
		END
	END Read;

	PROCEDURE (VAR v: Loader) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
		VAR len: INTEGER; got: BOOLEAN; k: Kind;
	BEGIN
		k := v.k; v.res := ok;
		Read(k, SideOf(k, self.i).key, got, len);
		IF got THEN v.res := FillFrom(k, len, s(State)); IF v.res = ok THEN INC(k.loads) END END
	END Do;

	(* --- обработчик ячейки ---------------------------------------------------------- *)

	PROCEDURE Deliver (VAR s: State; IN self: Id; VAR t: Temp; VAR m: ActorV.Msg);
	BEGIN
		s.Handle(self, t, m)
	END Deliver;

	PROCEDURE Forget (k: Kind; IN self: ActorV.Ref; sd: Side);
	(* Ячейка уходит (Stopping): запись таблицы, если она ещё на эту ячейку. *)
		VAR p: INTEGER; e: TE;
	BEGIN
		IF sd.gen = self.gen THEN
			IF TFind(k, sd.key, p) THEN
				e := TAt(k, p);
				IF (e.i = self.i) & (e.gen = self.gen) THEN TRemove(k, p) END
			END;
			sd.gen := 0
		END
	END Forget;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; VAR m: ActorV.Msg);
	(** Служебный: обработчик ActorV для ячеек виртуальных акторов. *)
		VAR k: Kind; sd: Side; id: Id; ta: S.ADDRESS; len: INTEGER; got: BOOLEAN; pk: Kind; pi: INTEGER;
	BEGIN
		k := byV[self.kind]; sd := SideOf(k, self.i); ta := S.VAL(S.ADDRESS, sd) + sideBytes;
		IF m IS ActorV.Started THEN
			IF fUp IN BITS(sd.flags) THEN	(* перезапуск: ActorV обнулил состояние *)
				Zero(ta, k.tsize);
				Read(k, sd.key, got, len);
				IF got & (FillFrom(k, len, s) # ok) THEN INC(k.aliens); IF ActorV.Stop(self) THEN END END
			ELSE sd.flags := ORD(BITS(sd.flags) + {fUp})
			END
		END;
		sd.last := k.clock;
		id.kind := k.id; id.pad := 0; id.key := sd.key;
		pk := curK; pi := curI; curK := k; curI := self.i;
		Deliver(s, id, S.THISRECORD(ta, S.VAL(S.ADDRESS, k.ttyp)), m);
		curK := pk; curI := pi;
		IF m IS ActorV.Stopping THEN Forget(k, self, sd) END
	END Receive;

	(* --- виды ------------------------------------------------------------------------- *)

	PROCEDURE RegisterKind* (IN name: ARRAY OF CHAR; IN sample: State; IN temp: Temp; store: Store; OUT k: Kind; OUT res: INTEGER);
	(** Новый вид виртуальных акторов. name — имя вида в хранилище (ключи
		разных видов не пересекаются); sample — тип сохраняемой части, temp —
		временной (NoTemp — нет); store — хранилище снимков, NIL — вид без
		журнала. Версия снимка — 0, выгрузки нет (SetIdle).
		Пред: name # "" — 20.
		Пост: res = ok и k — вид; иначе k = NIL, res = hasPointers или
		notPortable (сохраняемая часть), hasPointers (временная). *)
		VAR t, tt: Kernel.Type; nk: POINTER TO ARRAY OF Kind; i, need: INTEGER; tn: Kernel.Name; mn: Kernel.Name;
			full: ARRAY 512 OF CHAR; j: INTEGER; nb: POINTER TO ARRAY OF BYTE;
	BEGIN
		ASSERT(name # "", 20);
		k := NIL;
		t := Kernel.TypeOf(sample); tt := Kernel.TypeOf(temp);
		ActorV.CheckRecord(sample, res);
		IF (res = hasPointers) & (mutNoPtrCheck IN mutations) THEN res := ok END;
		IF res # ok THEN RETURN END;
		IF (tt.ptroffs[0] >= 0) OR (tt.ptroffs[1] >= 0) THEN res := hasPointers; RETURN END;
		NEW(k); NEW(k.name, LEN(name$) + 1); k.name^ := name$;
		ActorV.RegisterKind(sample, k.vk, res);
		IF res # ActorV.ok THEN k := NIL; res := refused; RETURN END;
		k.typ := t; k.ttyp := tt; k.size := t.size; k.tsize := tt.size;
		k.stride := sideBytes + (tt.size + 7) DIV 8 * 8;
		k.store := store;
		IF store # NIL THEN
			Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
			j := 0; i := 0; WHILE mn[i] # 0X DO full[j] := mn[i]; INC(i); INC(j) END;
			full[j] := "."; INC(j); i := 0; WHILE tn[i] # 0X DO full[j] := tn[i]; INC(i); INC(j) END; full[j] := 0X;
			k.typeNo := store.TypeNo(full); k.kindNo := store.TypeNo(name)
		END;
		NEW(k.side, 16);
		need := snapHead + MAX(k.size, k.tsize);
		IF (buf = NIL) OR (LEN(buf) < need) THEN NEW(nb, need); buf := nb END;
		IF nKinds = LEN(kinds) THEN
			NEW(nk, 2 * nKinds); FOR i := 0 TO nKinds - 1 DO nk[i] := kinds[i] END; kinds := nk
		END;
		k.id := nKinds; kinds[nKinds] := k; INC(nKinds);
		WHILE k.vk.id >= LEN(byV) DO
			NEW(nk, 2 * LEN(byV)); FOR i := 0 TO LEN(byV) - 1 DO nk[i] := byV[i] END; byV := nk
		END;
		byV[k.vk.id] := k;
		res := ok
	END RegisterKind;

	PROCEDURE SetIdle* (k: Kind; ticks: INTEGER);
	(** Актор без писем ticks проходов Tick выгружается; 0 — никогда.
		Пред: k # NIL — 20; ticks >= 0 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(ticks >= 0, 21);
		k.idle := ticks
	END SetIdle;

	PROCEDURE SetVersion* (k: Kind; version: INTEGER);
	(** Версия снимков, которые пишет вид. Пред: k # NIL — 20; 0 <= version <= 255 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((version >= 0) & (version <= 255), 21);
		k.version := version
	END SetVersion;

	PROCEDURE AddConverter* (k: Kind; version: INTEGER; IN old: State; c: Converter; OUT res: INTEGER);
	(** Перевод снимков версии version (тип old) в текущую.
		Пред: k # NIL — 20; c # NIL — 21.
		Пост: res = ok, badVersion, hasPointers или notPortable (тип old). *)
		VAR cv: Conv; nb: POINTER TO ARRAY OF BYTE; ns: S.ADDRESS; t: Kernel.Type;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(c # NIL, 21);
		IF (version < 0) OR (version > 255) OR (version = k.version) THEN res := badVersion; RETURN END;
		ActorV.CheckRecord(old, res); IF res # ok THEN RETURN END;
		t := Kernel.TypeOf(old);
		NEW(cv); cv.version := version; cv.typ := t; cv.c := c; cv.next := k.convs; k.convs := cv;
		IF t.size > scrBytes THEN
			ns := Map(Pages(t.size, 1)); IF ns = 0 THEN res := noMemory; RETURN END;
			IF scr # 0 THEN Unmap(scr, Pages(scrBytes, 1)) END;
			scr := ns; scrBytes := SHORT(Pages(t.size, 1))
		END;
		IF LEN(buf) < snapHead + t.size THEN NEW(nb, snapHead + t.size); buf := nb END;
		res := ok
	END AddConverter;

	PROCEDURE Failures* (k: Kind): LONGINT;
	(** Пост: трапов в обработчиках вида. *)
	BEGIN
		RETURN k.vk.failed
	END Failures;

	PROCEDURE Delivered* (k: Kind): LONGINT;
	(** Пост: писем разобрано акторами вида (с Started и Stopping). *)
	BEGIN
		RETURN k.vk.delivered
	END Delivered;

	(* --- адрес, подъём, письма ------------------------------------------------------ *)

	PROCEDURE IdOf* (k: Kind; key: LONGINT; OUT id: Id);
	(** Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		id.kind := k.id; id.pad := 0; id.key := key
	END IdOf;

	PROCEDURE KindOf (IN id: Id): Kind;
	BEGIN
		IF (id.kind > 0) & (id.kind < nKinds) THEN RETURN kinds[id.kind] END;
		RETURN NIL
	END KindOf;

	PROCEDURE Activate (k: Kind; key: LONGINT; OUT r: ActorV.Ref): BOOLEAN;
		VAR none: ActorV.Ref; sd: Side; p, len: INTEGER; e: TE; ld: Loader; got: BOOLEAN;
	BEGIN
		Read(k, key, got, len);	(* снимок читается до ячейки; чужой ячейку отдаёт сразу *)
		IF (2 * (k.active + 1) > k.cap) & ~TGrow(k) THEN lastRes := noMemory; RETURN FALSE END;
		ActorV.Clear(none);
		IF ~ActorV.Spawn(k.vk, none, r) THEN lastRes := refused; RETURN FALSE END;
		IF ~EnsureSide(k, r.i) THEN IF ActorV.Stop(r) THEN END; lastRes := noMemory; RETURN FALSE END;
		sd := SideOf(k, r.i);
		sd.key := key; sd.gen := r.gen; sd.last := k.clock; sd.flags := 0;
		IF ~(mutNoTempZero IN mutations) THEN Zero(S.VAL(S.ADDRESS, sd) + sideBytes, k.tsize) END;
		IF got THEN
			ld.k := k;
			IF ~ActorV.With(r, ld) OR (ld.res # ok) THEN
				sd.gen := 0; IF ActorV.Stop(r) THEN END;
				INC(k.aliens); lastRes := alien; RETURN FALSE
			END
		END;
		IF TFind(k, key, p) THEN END;
		e := TAt(k, p); e.key := key; e.i := r.i; e.gen := r.gen;
		INC(k.active); INC(k.activations);
		RETURN TRUE
	END Activate;

	PROCEDURE Locate (k: Kind; key: LONGINT; OUT r: ActorV.Ref): BOOLEAN;
		VAR p: INTEGER; e: TE;
	BEGIN
		IF (k.cap > 0) & TFind(k, key, p) THEN
			e := TAt(k, p); EntryRef(k, p, r);
			IF ActorV.Alive(r) THEN RETURN TRUE END;
			TRemove(k, p)	(* актор остановлен (Stop, надзор): поднимется новый *)
		END;
		RETURN Activate(k, key, r)
	END Locate;

	PROCEDURE Tell* (IN to: Id; IN m: ActorV.Msg): BOOLEAN;
	(** Письмо виртуальному актору; не поднят — поднимается (ячейка и
		снимок), письмо приходит после Started.
		Пред: to — адрес зарегистрированного вида — 20.
		Пост: TRUE — письмо в ящике; FALSE — отказ (lastRes): alien,
		noMemory, refused (причина — ActorV.lastRes). *)
		VAR k: Kind; r: ActorV.Ref;
	BEGIN
		k := KindOf(to); ASSERT(k # NIL, 20);
		IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
		IF ~ActorV.Tell(r, m) THEN lastRes := refused; RETURN FALSE END;
		RETURN TRUE
	END Tell;

	PROCEDURE Request* (IN to: Id; IN m: ActorV.Msg; timeoutMs: INTEGER; OUT rid: INTEGER): BOOLEAN;
	(** Запрос без ожидания из обработчика (ActorV.Request) виртуальному
		актору: ответ (ActorV.Reply) придёт письмом с RequestId = rid, нет
		ответа за timeoutMs — ActorV.Timeout(rid).
		Пред: to — адрес зарегистрированного вида — 20; вызов из
		обработчика — ActorV 20.
		Пост: как Tell; FALSE — rid = 0. *)
		VAR k: Kind; r: ActorV.Ref;
	BEGIN
		rid := 0; k := KindOf(to); ASSERT(k # NIL, 20);
		IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
		IF ~ActorV.Request(r, m, timeoutMs, rid) THEN lastRes := refused; RETURN FALSE END;
		RETURN TRUE
	END Request;

	PROCEDURE Active* (IN id: Id): BOOLEAN;
	(** Пост: актор поднят (ячейка жива). *)
		VAR k: Kind; p: INTEGER; e: TE; r: ActorV.Ref;
	BEGIN
		k := KindOf(id);
		IF (k = NIL) OR (k.cap = 0) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		e := TAt(k, p); EntryRef(k, p, r);
		RETURN ActorV.Alive(r)
	END Active;

	PROCEDURE With* (IN id: Id; VAR v: ActorV.Visitor): BOOLEAN;
	(** v.Do получает состояние поднятого актора id без подъёма.
		Пост: TRUE — Do вызван. *)
		VAR k: Kind; p: INTEGER; e: TE; r: ActorV.Ref;
	BEGIN
		k := KindOf(id);
		IF (k = NIL) OR (k.cap = 0) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		e := TAt(k, p); EntryRef(k, p, r);
		RETURN ActorV.Alive(r) & ActorV.With(r, v)
	END With;

	(* --- выгрузка ---------------------------------------------------------------------- *)

	PROCEDURE PassivateAt (k: Kind; p: INTEGER): BOOLEAN;
		VAR e: TE; r: ActorV.Ref; sd: Side; key: LONGINT;
	BEGIN
		e := TAt(k, p); EntryRef(k, p, r); key := e.key;
		IF ~ActorV.Alive(r) THEN TRemove(k, p); RETURN FALSE END;
		IF ~Save(k, key, r) THEN RETURN FALSE END;
		sd := SideOf(k, r.i);
		IF ~(mutKeepStale IN mutations) THEN TRemove(k, p) END;
		sd.gen := 0;
		IF ActorV.Stop(r) THEN END;
		INC(k.passivations);
		RETURN TRUE
	END PassivateAt;

	PROCEDURE Passivate* (IN id: Id): BOOLEAN;
	(** Выгрузка сейчас: снимок (вид с хранилищем) и остановка ячейки;
		письма, пришедшие после, поднимут актора снова. Из обработчика
		самого актора — его изменения после вызова теряются.
		Пост: TRUE — выгружен; FALSE — не поднят или хранилище отказало
		(lastRes = storeFailed). *)
		VAR k: Kind; p: INTEGER;
	BEGIN
		k := KindOf(id);
		IF (k = NIL) OR (k.cap = 0) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		RETURN PassivateAt(k, p)
	END Passivate;

	PROCEDURE Tick* (k: Kind; max: INTEGER): INTEGER;
	(** Проход выгрузки: просматривает до max ячеек вида (max < 0 — до
		конца прохода) и выгружает акторов без писем в ящике, не получавших
		писем idle проходов. Проход начинается с ячейки 0 и прибавляет к
		clock единицу. Пред: k # NIL — 20.
		Пост: сколько выгружено. *)
		VAR i, n, hi, p: INTEGER; sd: Side; r: ActorV.Ref; e: TE;
	BEGIN
		ASSERT(k # NIL, 20);
		n := 0;
		IF k.cursor = 0 THEN INC(k.clock) END;
		hi := k.vk.hi; IF hi > k.nside * chunkCells THEN hi := k.nside * chunkCells END;
		i := k.cursor;
		WHILE (i < hi) & (max # 0) DO
			sd := SideOf(k, i);
			IF (sd.gen # 0) & (k.idle > 0) & (k.clock - sd.last >= k.idle) & ((curK # k) OR (curI # i)) THEN
				RefOf(k, i, sd.gen, r);
				IF ActorV.Alive(r) & ((ActorV.Mailbox(r) = 0) OR (mutIgnoreMailbox IN mutations))
					& TFind(k, sd.key, p) THEN
					e := TAt(k, p);
					IF (e.i = i) & PassivateAt(k, p) THEN INC(n) END
				END
			END;
			INC(i); IF max > 0 THEN DEC(max) END
		END;
		IF i >= hi THEN k.cursor := 0 ELSE k.cursor := i END;
		RETURN n
	END Tick;

	PROCEDURE SaveAll* (k: Kind): INTEGER;
	(** Снимки всех поднятых акторов вида (перед остановкой процесса).
		Пред: k # NIL — 20. Пост: сколько записано. *)
		VAR p, n: INTEGER; e: TE; r: ActorV.Ref;
	BEGIN
		ASSERT(k # NIL, 20);
		n := 0;
		FOR p := 0 TO k.cap - 1 DO
			e := TAt(k, p);
			IF e.gen # 0 THEN EntryRef(k, p, r); IF ActorV.Alive(r) & Save(k, e.key, r) THEN INC(n) END END
		END;
		RETURN n
	END SaveAll;

	(* --- Ask: ожидание ответа вне Run ------------------------------------------------- *)

	PROCEDURE (VAR s: AskBox) Receive (IN self: ActorV.Ref; VAR m: ActorV.Msg);
		VAR t: Kernel.Type; id: INTEGER;
	BEGIN
		IF m IS ActorV.Started THEN RETURN END;
		IF s.phase = 1 THEN
			IF ActorV.Request(s.to, m, s.ms, id) THEN s.id := id; s.phase := 2 ELSE s.phase := 3 END
		ELSIF s.phase = 2 THEN
			WITH m: ActorV.Timeout DO
				IF m.id = s.id THEN s.timedOut := 1; s.phase := 3 END
			ELSE
				IF ActorV.RequestId(m) = s.id THEN
					t := Kernel.TypeOf(m); s.typ := S.VAL(S.ADDRESS, t); s.len := t.size;
					S.MOVE(S.ADR(m), S.ADR(s.buf), t.size); s.phase := 3
				END
			END
		END
	END Receive;

	PROCEDURE (VAR v: AskSet) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: AskBox DO s.phase := 1; s.to := v.to; s.ms := v.ms; s.id := 0; s.timedOut := 0; s.typ := 0; s.len := 0 END
	END Do;

	PROCEDURE (VAR v: AskGet) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: AskBox DO
			v.phase := s.phase; v.timedOut := s.timedOut; v.typ := s.typ; v.len := s.len;
			IF (v.dst # 0) & (s.phase = 3) & (s.len > 0) THEN S.MOVE(S.ADR(s.buf), v.dst, s.len) END
		END
	END Do;

	PROCEDURE Ask* (IN to: Id; IN q: ActorV.Msg; timeoutMs: INTEGER; VAR answer: ActorV.Msg): BOOLEAN;
	(** Вопрос с ожиданием — только вне Run (из программы, команды, теста):
		q уходит запросом, Ask разбирает письма (ActorV.Run), пока не придёт
		ответ или тайм-аут. Ответ копируется в answer, если тип тот же.
		Пред: вызов не из обработчика — трап askInHandler; to — адрес
		зарегистрированного вида — 20.
		Пост: TRUE — answer — ответ; FALSE — lastRes: askTimeout,
		wrongAnswer, alien, noMemory, refused. *)
		VAR k: Kind; r, none: ActorV.Ref; set: AskSet; get: AskGet; n: INTEGER; ok: BOOLEAN;
	BEGIN
		IF ActorV.Running() & ~(mutNoAskTrap IN mutations) THEN HALT(askInHandler) END;
		IF ActorV.Running() THEN lastRes := refused; RETURN FALSE END;
		k := KindOf(to); ASSERT(k # NIL, 20);
		IF ~ActorV.Alive(asker) THEN
			ActorV.Clear(none);
			IF ~ActorV.Spawn(askKind, none, asker) THEN lastRes := refused; RETURN FALSE END
		END;
		IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
		set.to := r; set.ms := timeoutMs;
		ok := ActorV.With(asker, set);
		IF ~ActorV.Tell(asker, q) THEN lastRes := refused; RETURN FALSE END;
		get.dst := 0;
		REPEAT n := ActorV.Run(-1); get.phase := 0; ok := ActorV.With(asker, get) UNTIL ~ok OR (get.phase = 3);
		IF ~ok THEN lastRes := refused; RETURN FALSE END;
		IF get.timedOut # 0 THEN lastRes := askTimeout; RETURN FALSE END;
		IF get.typ = 0 THEN lastRes := refused; RETURN FALSE END;
		IF get.typ # S.VAL(S.ADDRESS, Kernel.TypeOf(answer)) THEN lastRes := wrongAnswer; RETURN FALSE END;
		get.dst := S.ADR(answer); ok := ActorV.With(asker, get);
		RETURN TRUE
	END Ask;

	PROCEDURE Init;
		VAR res: INTEGER;
	BEGIN
		NEW(kinds, 8); nKinds := 1; NEW(byV, 16);
		ActorV.RegisterKind(askSample, askKind, res); ASSERT(res = ActorV.ok, 100)
	END Init;

BEGIN
	Init
END ActorVGrain.
