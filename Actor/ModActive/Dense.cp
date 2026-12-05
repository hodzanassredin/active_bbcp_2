MODULE ActorDense;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Плотные акторы: миллионы однотипных мелких акторов, которых сборщик
	мусора не видит. Вид (Kind) — один объект кучи на все акторы одного
	типа состояния; ячейки акторов и очередь писем вида лежат вне кучи, в
	памяти, взятой у системы (mmap). Адрес актора (Ref) — три числа,
	письмо (Msg) — запись из чисел, состояние (State) — запись пользователя
	без указателей. Весь небезопасный код подсистемы — в этом модуле:
	модуль пользователя SYSTEM не импортирует.

	Вид принадлежит обычному актору или задаче: исполнитель у вида один,
	это тот, кто зовёт Run. Нить ОС одна, вытеснения нет, поэтому мониторов
	в модуле нет. Надзора за отдельным плотным актором нет: трап в Receive
	считается (failed), письмо теряется, Run идёт дальше.

	Память вида:
	- ячейка = заголовок (поколение gen и связь next списка свободных, 8
	  байт) + состояние; шаг ячейки stride = 8 + размер состояния, округлённый
	  до 4;
	- ячейки 0 .. hi-1 были заняты хотя бы раз, ячейки hi .. cap-1 нулевые;
	- очередь писем — кольцо записей (адресат, письмо) по 40 байт.
	Рост — удвоение: новый участок, копия, возврат старого участка системе.
	Номер ячейки при этом не меняется, поэтому Ref остаётся в силе. Пока
	состояние отдано наружу (идёт Receive или посетитель, lent > 0), участок
	ячеек не переезжает: VAR-параметр смотрит прямо в него.

	Ячейка, отданная наружу, не занимается повторно. Поле next занятой
	ячейки — счётчик её выдач (Receive, With, текущая ячейка ForEach). Stop
	ячейки со счётчиком 0 сразу кладёт её в список свободных; иначе ячейка
	ждёт: её кладёт в список возврат последнего обработчика или посетителя
	(Release; при трапе — Run и Lend). Так запись в s после Stop(self) и
	Spawn не попадает в состояние нового жильца. Выделений нет.

	Разрешённые вложения: из Receive и Do — Post, Spawn, Stop, Alive, RefAt,
	Pending, Trim, With, ForEach (любой глубины, в том числе того же
	актора), Run другого вида; запрещены (трап 22) Run, Close, Load, Save,
	Reserve вида, чьё состояние отдано наружу.

	Инвариант вида (открытого, base # 0):
	- 0 <= live <= hi <= cap; cap и qcap — степени двойки или 0 (qcap);
	- ячейка i < hi занята <=> её gen нечётно; Ref ячейки хранит её gen;
	- у занятой ячейки next — число её выдач наружу (0, если не отдана);
	  освобождённая ячейка с next > 0 (ждущая) в список свободных не входит;
	  Stop и Spawn прибавляют к gen единицу, поэтому адрес остановленного
	  актора не совпадает ни с ячейкой, ни с её следующим жильцом;
	- свободные ячейки i < hi связаны списком free -> next -> ... -> -1,
	  их ровно hi - live - ждущие; при lent = 0 ждущих нет;
	- 0 <= qcount <= qcap; письма лежат в кольце с qhead, qcount подряд;
	- lent > 0 => участок ячеек не переезжает и не возвращается системе;
	- kinds[id] = этот вид; номера видов не используются повторно.

	Сборщик: поля вида, смотрящие вне кучи, — числа-адреса (S.ADDRESS) и
	немеченые указатели; компилятор не вносит их в таблицу указателей типа
	(DevCPE.FindPtrs: условие ~typ.untagged), и Kernel.Mark их не обходит.
	Пауза сборки от числа плотных акторов не зависит
	(Actor_devDense.TestProcCollectorDoesNotSeeActors).

	Память вне кучи — ActorVOs; на i386 участок не больше 2 ГБ. *)

	IMPORT S := SYSTEM, Kernel, Os := ActorVOs;

	CONST
		(** результат Register, Save, Load **)
		ok* = 0;
		hasPointers* = 1;	(** в состоянии есть указатель: вид не создан *)
		tooSmall* = 2;	(** буфер Save меньше снимка; len — сколько нужно *)
		tooBig* = 3;	(** снимок больше наибольшего массива (2 ГБ) *)
		badFormat* = 4;	(** буфер Load — не снимок или обрезан *)
		badType* = 5;	(** снимок сделан с другого типа состояния *)
		noMemory* = 6;	(** система не дала памяти *)

		spawnRoom* = 16;	(** столько Spawn своего вида из одного Receive проходят наверняка *)

		headSize = 8;	(* заголовок ячейки: gen, next *)
		minCells = 1024;
		minQueue = 1024;
		maxCells = 40000000H;	(* 2^30 ячеек: i * 2 помещается в INTEGER *)
		maxQueue = 20000000H;	(* 2^29 писем: head + count помещается в INTEGER *)
		moveStep = 40000000H;	(* S.MOVE получает длину в INTEGER: большой участок копируется кусками *)
		page = 4096;
		cancelTrap = 127;
		magic = 534E4441H;	(* "ADNS" *)
		version = 1;
		snapHead = 32;	(* заголовок снимка: 8 чисел *)
		hashMod = 67108859;	(* простое меньше 2^26: h * 31 + ORD(знак) помещается в INTEGER *)

	TYPE
		(** Адрес плотного актора: номер ячейки, поколение ячейки, номер вида.
			Действует только внутри процесса, создавшего актор. Запись из
			нулей не адресует никого. *)
		Ref* = RECORD
			i-, gen-, kind-: INTEGER
		END;

		(** Письмо: копируется целиком, объектом кучи не бывает. Смысл полей
			задаёт пользователь; from заполняет отправитель, если ждёт ответа. *)
		Msg* = RECORD
			what*: INTEGER;
			a*, b*, c*: INTEGER;
			from*: Ref
		END;

		(** Состояние актора. Расширение — запись без указателей; новое
			состояние заполнено нулями. *)
		State* = ABSTRACT RECORD END;

		(** Посетитель: получает состояние актора на время вызова Do. *)
		Visitor* = ABSTRACT RECORD END;

		(** Вид плотных акторов: пул ячеек и очередь писем. *)
		Kind* = POINTER TO LIMITED RECORD
			id-: INTEGER;	(** номер вида, с 1; он же Ref.kind *)
			live-: INTEGER;	(** акторов живо *)
			hi-: INTEGER;	(** номера ячеек меньше hi *)
			cap-: INTEGER;	(** ячеек в участке *)
			delivered-: LONGINT;	(** писем отдано в Receive *)
			dead-: LONGINT;	(** писем по устаревшему адресу *)
			failed-: LONGINT;	(** Receive кончился трапом *)
			refused-: LONGINT;	(** отказов Spawn и Post: нет памяти или рост запрещён *)
			grows-: INTEGER;	(** переездов участка ячеек *)
			typ: Kernel.Type;	(* описатель типа состояния *)
			size, stride: INTEGER;	(* байт состояния и шаг ячейки *)
			hash: INTEGER;	(* сумма описания типа: имя модуля, имя типа, размер *)
			base: S.ADDRESS;	(* участок ячеек; 0 — вид закрыт *)
			free: INTEGER;	(* первая свободная ячейка; -1 — нет *)
			q: S.ADDRESS;	(* участок очереди; 0 — очереди ещё нет *)
			qcap, qhead, qcount: INTEGER;
			lent: INTEGER;	(* состояний отдано наружу *)
			cur: INTEGER;	(* ячейка, отданная в Receive; -1 — нет *)
			running: BOOLEAN;	(* идёт Run *)
			runMax, runN: INTEGER; runDone: BOOLEAN	(* вызов под Kernel.Try *)
		END;

		Head = POINTER [untagged] TO RECORD [untagged] gen, next: INTEGER END;

		Entry = RECORD to: Ref; m: Msg END;
		EntryPtr = POINTER [untagged] TO Entry;

		(* Вызов посетителя под Kernel.Try: запись на стеке вызывающего. *)
		Call = RECORD
			k: Kind;
			vadr, vtyp: S.ADDRESS;	(* посетитель: адрес и описатель типа *)
			ref: Ref;	(* With: чьё состояние *)
			cell: INTEGER;	(* отданная ячейка; -1 — нет *)
			done: BOOLEAN
		END;
		CallPtr = POINTER [untagged] TO Call;

		Kinds = POINTER TO ARRAY OF Kind;

	VAR
		strays-: LONGINT;	(** писем на адрес без вида: вид закрыт или адрес — не адрес *)
		kinds: Kinds; nKinds: INTEGER;	(* kinds[1 .. nKinds-1]; закрытый вид — NIL *)
		maxBytes: S.ADDRESS;	(* наибольший участок *)

	PROCEDURE (VAR s: State) Receive* (IN self: Ref; IN m: Msg), NEW, ABSTRACT;
	(** Обработчик письма. self — адрес этого актора. Из Receive можно звать
		Post, Spawn, Stop, With для других акторов; Run, Close, Load, Save, Reserve
		своего вида — нельзя (22). После Stop(self) s остаётся ячейкой
		остановленного актора до возврата из Receive: её не займёт Spawn. *)

	PROCEDURE (VAR v: Visitor) Do* (IN self: Ref; VAR s: State), NEW, ABSTRACT;
	(** Работа с состоянием актора self; s действует до возврата из Do. *)

	(* --- память вне кучи --------------------------------------------------- *)

	PROCEDURE Map (bytes: S.ADDRESS): S.ADDRESS;
	(* Пред: bytes > 0. Пост: адрес участка из нулей или 0 — памяти нет. *)
		VAR a: S.ADDRESS;
	BEGIN
		RETURN Os.hook.Map(bytes)
	END Map;

	PROCEDURE Unmap (a, bytes: S.ADDRESS);
		VAR res: INTEGER;
	BEGIN
		Os.hook.Unmap(a, bytes)
	END Unmap;

	PROCEDURE Bytes (n, unit: INTEGER): S.ADDRESS;
	(* Пост: размер участка на n записей по unit байт, целое число страниц. *)
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * unit;
		RETURN (b + (page - 1)) DIV page * page
	END Bytes;

	PROCEDURE Fits (n, unit: INTEGER): BOOLEAN;
	(* Пост: участок на n записей по unit байт не больше наибольшего. *)
	BEGIN
		RETURN n <= (maxBytes - page) DIV unit
	END Fits;

	PROCEDURE Copy (src, dst, n: S.ADDRESS);
	BEGIN
		WHILE n > moveStep DO
			S.MOVE(src, dst, moveStep); INC(src, moveStep); INC(dst, moveStep); DEC(n, moveStep)
		END;
		IF n > 0 THEN S.MOVE(src, dst, S.VAL(INTEGER, n)) END
	END Copy;

	PROCEDURE Zero (a: S.ADDRESS; bytes: INTEGER);
	(* Пред: bytes MOD 4 = 0. *)
	BEGIN
		WHILE bytes > 0 DO S.PUT(a, 0); INC(a, 4); DEC(bytes, 4) END
	END Zero;

	(* --- виды --------------------------------------------------------------- *)

	PROCEDURE Find (id: INTEGER): Kind;
	BEGIN
		IF (id > 0) & (id < nKinds) THEN RETURN kinds[id] END;
		RETURN NIL
	END Find;

	PROCEDURE TypeHash (t: Kernel.Type): INTEGER;
	(* Пост: сумма описания типа: имя модуля, имя типа, размер. *)
		VAR name: Kernel.Name; h, i: INTEGER;
	BEGIN
		h := 7;
		Kernel.GetModName(t.mod, name); i := 0;
		WHILE name[i] # 0X DO h := (h * 31 + ORD(name[i]) MOD 256) MOD hashMod; INC(i) END;
		h := (h * 31 + ORD(".")) MOD hashMod;
		Kernel.GetTypeName(t, name); i := 0;
		WHILE name[i] # 0X DO h := (h * 31 + ORD(name[i]) MOD 256) MOD hashMod; INC(i) END;
		h := (h * 31 + t.size MOD 65536) MOD hashMod;
		RETURN h
	END TypeHash;

	PROCEDURE Register* (IN sample: State; OUT k: Kind; OUT res: INTEGER);
	(** Новый вид акторов с состоянием того же типа, что sample; значение
		sample не используется. Описатель типа перечисляет смещения
		указателей записи, включая поля базовых типов, вложенные записи и
		массивы; тип с указателем отвергается.
		Пост: res = ok и k — пустой вид, или k = NIL и res = hasPointers
		либо noMemory. *)
		VAR t: Kernel.Type; nk: Kinds; i: INTEGER; b: S.ADDRESS;
	BEGIN
		k := NIL;
		t := Kernel.TypeOf(sample);
		IF (t.ptroffs[0] >= 0) OR (t.ptroffs[1] >= 0) THEN res := hasPointers; RETURN END;
		IF ~Fits(minCells, headSize + (t.size + 3) DIV 4 * 4) THEN res := noMemory; RETURN END;
		b := Map(Bytes(minCells, headSize + (t.size + 3) DIV 4 * 4));
		IF b = 0 THEN res := noMemory; RETURN END;
		IF nKinds = LEN(kinds) THEN
			NEW(nk, 2 * nKinds);
			FOR i := 0 TO nKinds - 1 DO nk[i] := kinds[i] END;
			kinds := nk
		END;
		NEW(k); k.id := nKinds; kinds[nKinds] := k; INC(nKinds);
		k.typ := t; k.size := t.size; k.stride := headSize + (t.size + 3) DIV 4 * 4;
		k.hash := TypeHash(t);
		k.base := b; k.cap := minCells; k.hi := 0; k.live := 0; k.free := -1;
		k.q := 0; k.qcap := 0; k.qhead := 0; k.qcount := 0; k.cur := -1;
		res := ok
	END Register;

	PROCEDURE Grow (k: Kind; cells: INTEGER): BOOLEAN;
	(* Пред: k.lent = 0, cells > k.cap. Пост: TRUE — участок ячеек вмещает
	   cells ячеек, состояния и поколения ячеек 0 .. hi-1 те же; FALSE —
	   памяти нет, вид не изменён. *)
		VAR b: S.ADDRESS;
	BEGIN
		ASSERT(k.lent = 0, 101);
		IF (cells <= k.cap) OR (cells > maxCells) OR ~Fits(cells, k.stride) THEN RETURN FALSE END;	(* cells <= cap: 2 * cap вышло за INTEGER *)
		b := Map(Bytes(cells, k.stride));
		IF b = 0 THEN RETURN FALSE END;
		Copy(k.base, b, Bytes(k.hi, k.stride));
		Unmap(k.base, Bytes(k.cap, k.stride));
		k.base := b; k.cap := cells; INC(k.grows);
		RETURN TRUE
	END Grow;

	PROCEDURE Reserve* (k: Kind; cells: INTEGER): BOOLEAN;
	(** Заранее растит участок до cells ячеек, чтобы Spawn не останавливался
		на удвоение.
		Пред: k # NIL — 20; вид открыт — 21; состояния вида не отданы
		наружу — 22.
		Пост: TRUE — k.cap >= cells; FALSE — памяти нет, вид не изменён. *)
		VAR c: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21); ASSERT(k.lent = 0, 22);
		IF cells <= k.cap THEN RETURN TRUE END;
		IF cells > maxCells THEN RETURN FALSE END;
		c := k.cap;
		WHILE c < cells DO c := c * 2 END;
		RETURN Grow(k, c)
	END Reserve;

	PROCEDURE Close* (k: Kind);
	(** Возвращает память вида системе. Адреса акторов вида больше не
		действуют: письмо по такому адресу считается в strays.
		Пред: k # NIL — 20; состояния вида не отданы наружу — 22.
		Пост: вид закрыт; повторный Close ничего не делает. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.lent = 0, 22);
		IF k.base # 0 THEN
			Unmap(k.base, Bytes(k.cap, k.stride)); k.base := 0;
			IF k.q # 0 THEN Unmap(k.q, Bytes(k.qcap, SIZE(Entry))); k.q := 0 END;
			k.cap := 0; k.hi := 0; k.live := 0; k.free := -1; k.qcap := 0; k.qhead := 0; k.qcount := 0;
			kinds[k.id] := NIL
		END
	END Close;

	(* --- акторы ------------------------------------------------------------- *)

	PROCEDURE Clear* (OUT r: Ref);
	(** Пост: r не адресует никого. *)
	BEGIN
		r.i := 0; r.gen := 0; r.kind := 0
	END Clear;

	PROCEDURE Live (IN r: Ref; OUT k: Kind; OUT a: S.ADDRESS): BOOLEAN;
	(* Пост: TRUE — r адресует живой актор вида k, a — адрес его ячейки. *)
		VAR h: Head;
	BEGIN
		k := Find(r.kind);
		IF (k = NIL) OR (r.i < 0) OR (r.i >= k.hi) THEN RETURN FALSE END;
		a := r.i; a := k.base + a * k.stride;
		h := S.VAL(Head, a);
		RETURN (h.gen = r.gen) & ODD(r.gen)
	END Live;

	PROCEDURE Alive* (IN r: Ref): BOOLEAN;
	(** Пост: r адресует живой актор. *)
		VAR k: Kind; a: S.ADDRESS;
	BEGIN
		RETURN Live(r, k, a)
	END Alive;

	PROCEDURE Spawn* (k: Kind; OUT ref: Ref): BOOLEAN;
	(** Новый актор вида k с состоянием из нулей.
		Пред: k # NIL — 20; вид открыт — 21.
		Пост: TRUE — ref адресует новый актор; FALSE — актор не создан, ref
		не адресует никого, k.refused выросло: памяти нет или свободных
		ячеек нет, а участок не может переехать, потому что состояние вида
		отдано наружу (внутри Receive наверняка проходят spawnRoom вызовов
		на письмо). *)
		VAR i: INTEGER; a: S.ADDRESS; h: Head;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21);
		IF k.free >= 0 THEN
			i := k.free; a := i; a := k.base + a * k.stride;
			h := S.VAL(Head, a); k.free := h.next; h.next := 0;
			Zero(a + headSize, k.stride - headSize)
		ELSE
			IF (k.hi = k.cap) & ((k.lent > 0) OR ~Grow(k, k.cap * 2)) THEN
				INC(k.refused); ref.i := 0; ref.gen := 0; ref.kind := 0;
				RETURN FALSE
			END;
			i := k.hi; INC(k.hi); a := i; a := k.base + a * k.stride;
			h := S.VAL(Head, a)
		END;
		INC(h.gen); INC(k.live);
		ref.i := i; ref.gen := h.gen; ref.kind := k.id;
		RETURN TRUE
	END Spawn;

	PROCEDURE Stop* (IN ref: Ref): BOOLEAN;
	(** Останавливает актор: ячейка свободна, письма ему в очереди станут
		мёртвыми при разборе.
		Пост: TRUE — актор был жив и остановлен; FALSE — адрес устарел. *)
		VAR k: Kind; a: S.ADDRESS; h: Head;
	BEGIN
		IF ~Live(ref, k, a) THEN RETURN FALSE END;
		h := S.VAL(Head, a);
		INC(h.gen); DEC(k.live);
		IF h.next = 0 THEN h.next := k.free; k.free := ref.i END;	(* иначе ячейку освободит Release *)
		RETURN TRUE
	END Stop;

	PROCEDURE Hold (k: Kind; i: INTEGER);
	(* Пред: ячейка i занята. Пост: её счётчик выдач больше на 1. *)
		VAR a: S.ADDRESS; h: Head;
	BEGIN
		a := i; a := k.base + a * k.stride; h := S.VAL(Head, a); INC(h.next)
	END Hold;

	PROCEDURE Release (k: Kind; i: INTEGER);
	(* Пред: Hold(k, i) был. Пост: счётчик меньше на 1; ячейка остановлена и
	   больше не отдана — она в списке свободных. *)
		VAR a: S.ADDRESS; h: Head;
	BEGIN
		a := i; a := k.base + a * k.stride; h := S.VAL(Head, a); DEC(h.next);
		IF (h.next = 0) & ~ODD(h.gen) THEN h.next := k.free; k.free := i END
	END Release;

	PROCEDURE RefAt* (k: Kind; i: INTEGER; OUT ref: Ref): BOOLEAN;
	(** Адрес актора по номеру ячейки.
		Пред: k # NIL — 20; вид открыт — 21.
		Пост: TRUE — ячейка i занята, ref — адрес её актора; FALSE — ячейка
		свободна или i вне 0 .. k.hi-1, ref не адресует никого. *)
		VAR a: S.ADDRESS; h: Head;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21);
		ref.i := 0; ref.gen := 0; ref.kind := 0;
		IF (i < 0) OR (i >= k.hi) THEN RETURN FALSE END;
		a := i; a := k.base + a * k.stride;
		h := S.VAL(Head, a);
		IF ~ODD(h.gen) THEN RETURN FALSE END;
		ref.i := i; ref.gen := h.gen; ref.kind := k.id;
		RETURN TRUE
	END RefAt;

	(* --- письма ------------------------------------------------------------- *)

	PROCEDURE GrowQueue (k: Kind): BOOLEAN;
	(* Пост: TRUE — в очереди есть место ещё на одно письмо, порядок писем
	   тот же; FALSE — памяти нет, очередь не изменена. *)
		VAR b, first, len: S.ADDRESS; n, cells: INTEGER;
	BEGIN
		IF k.qcap = 0 THEN cells := minQueue ELSE cells := k.qcap * 2 END;
		IF (cells > maxQueue) OR ~Fits(cells, SIZE(Entry)) THEN RETURN FALSE END;
		b := Map(Bytes(cells, SIZE(Entry)));
		IF b = 0 THEN RETURN FALSE END;
		IF k.qcount > 0 THEN
			n := MIN(k.qcount, k.qcap - k.qhead);	(* письма от qhead до конца кольца *)
			first := k.qhead; first := k.q + first * SIZE(Entry);
			len := n; len := len * SIZE(Entry);
			Copy(first, b, len);
			IF n < k.qcount THEN	(* остаток — с начала кольца *)
				first := b + len;
				len := k.qcount - n; len := len * SIZE(Entry);
				Copy(k.q, first, len)
			END
		END;
		IF k.q # 0 THEN Unmap(k.q, Bytes(k.qcap, SIZE(Entry))) END;
		k.q := b; k.qcap := cells; k.qhead := 0;
		RETURN TRUE
	END GrowQueue;

	PROCEDURE Post* (IN to: Ref; IN m: Msg): BOOLEAN;
	(** Кладёт копию письма в очередь вида адресата. Письма одному адресату
		доставляются в порядке Post. Жив ли адресат, проверяет разбор очереди
		(Run): письмо остановленному актору считается там в k.dead.
		Пост: TRUE — письмо в очереди; FALSE — письмо не принято: адрес
		без вида (strays), номер ячейки вне пула (k.dead) или нет памяти
		на очередь (k.refused). *)
		VAR k: Kind; p: EntryPtr; a: S.ADDRESS; t: INTEGER;
	BEGIN
		k := Find(to.kind);
		IF k = NIL THEN INC(strays); RETURN FALSE END;
		IF (to.i < 0) OR (to.i >= k.hi) THEN INC(k.dead); RETURN FALSE END;
		IF (k.qcount = k.qcap) & ~GrowQueue(k) THEN INC(k.refused); RETURN FALSE END;
		t := k.qhead + k.qcount;
		IF t >= k.qcap THEN DEC(t, k.qcap) END;
		a := t; a := k.q + a * SIZE(Entry);
		p := S.VAL(EntryPtr, a); p.to := to; p.m := m;
		INC(k.qcount);
		RETURN TRUE
	END Post;

	PROCEDURE Pending* (k: Kind): INTEGER;
	(** Пред: k # NIL — 20. Пост: писем в очереди вида. *)
	BEGIN
		ASSERT(k # NIL, 20);
		RETURN k.qcount
	END Pending;

	PROCEDURE Trim* (k: Kind);
	(** Возвращает системе память пустой очереди: очередь растёт до
		наибольшего числа ждущих писем и сама не сжимается.
		Пред: k # NIL — 20.
		Пост: очередь была пуста — её участок возвращён; иначе ничего. *)
	BEGIN
		ASSERT(k # NIL, 20);
		IF (k.qcount = 0) & (k.q # 0) THEN
			Unmap(k.q, Bytes(k.qcap, SIZE(Entry))); k.q := 0; k.qcap := 0; k.qhead := 0
		END
	END Trim;

	PROCEDURE Deliver (VAR s: State; IN self: Ref; IN m: Msg);
	BEGIN
		s.Receive(self, m)
	END Deliver;

	PROCEDURE RunBody (a, b, c: S.ADDRESS);
	(* Разбор очереди под Kernel.Try. Письмо снимается с очереди до вызова
	   Receive: трап в Receive письмо не возвращает, и повторный вход
	   продолжает со следующего. *)
		VAR k: Kind; e: Entry; p: EntryPtr; adr: S.ADDRESS; h: Head;
	BEGIN
		k := S.VAL(Kind, a);
		WHILE (k.qcount > 0) & ((k.runMax < 0) OR (k.runN < k.runMax)) DO
			(* место под spawnRoom новых акторов, пока участок может переехать *)
			IF (k.free < 0) & (k.cap - k.hi < spawnRoom) & Grow(k, k.cap * 2) THEN END;
			adr := k.qhead; adr := k.q + adr * SIZE(Entry);
			p := S.VAL(EntryPtr, adr); e := p^;	(* копия: Post из Receive может перенести очередь *)
			INC(k.qhead); IF k.qhead = k.qcap THEN k.qhead := 0 END;
			DEC(k.qcount); INC(k.runN);
			adr := e.to.i; adr := k.base + adr * k.stride;
			h := S.VAL(Head, adr);
			IF (e.to.i < k.hi) & (h.gen = e.to.gen) & ODD(e.to.gen) THEN
				INC(k.lent); k.cur := e.to.i; Hold(k, k.cur);
				Deliver(S.THISRECORD(adr + headSize, S.VAL(S.ADDRESS, k.typ)), e.to, e.m);
				Release(k, k.cur); k.cur := -1; DEC(k.lent);
				INC(k.delivered)
			ELSE INC(k.dead)
			END
		END;
		k.runDone := TRUE
	END RunBody;

	PROCEDURE Run* (k: Kind; max: INTEGER): INTEGER;
	(** Разбирает очередь вида: снимает письма по порядку и отдаёт каждое в
		Receive адресата. Письма, положенные во время разбора, разбираются
		тем же вызовом, пока не исчерпан max. Письмо по устаревшему адресу
		не доставляется и считается в k.dead. Трап в Receive: письмо
		потеряно, k.failed растёт, состояние актора остаётся каким было в
		момент трапа, разбор идёт дальше; трап 127 (задача отменена)
		прерывает разбор и выходит к вызвавшему.
		Пред: k # NIL — 20; вид открыт — 21; Run этого вида не идёт и его
		состояния не отданы наружу — 22.
		Пост: результат — сколько писем снято с очереди; max < 0 — очередь
		пуста, иначе снято не больше max. *)
		VAR n: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21); ASSERT(~k.running & (k.lent = 0), 22);
		k.running := TRUE; k.runMax := max; k.runN := 0;
		REPEAT
			k.runDone := FALSE;
			Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(RunBody)), S.VAL(S.ADDRESS, k), 0, 0);
			IF ~k.runDone THEN
				k.lent := 0;
				IF k.cur >= 0 THEN Release(k, k.cur); k.cur := -1 END;
				IF Kernel.err = cancelTrap THEN k.running := FALSE; HALT(cancelTrap) END;
				INC(k.failed)
			END
		UNTIL k.runDone;
		k.running := FALSE;
		n := k.runN;
		RETURN n
	END Run;

	(* --- посетители --------------------------------------------------------- *)

	PROCEDURE Visit (VAR v: Visitor; IN self: Ref; VAR s: State);
	BEGIN
		v.Do(self, s)
	END Visit;

	PROCEDURE WithBody (a, b, c: S.ADDRESS);
		VAR p: CallPtr; adr: S.ADDRESS;
	BEGIN
		p := S.VAL(CallPtr, a);
		adr := p.ref.i; adr := p.k.base + adr * p.k.stride + headSize;
		p.cell := p.ref.i; Hold(p.k, p.cell);
		Visit(S.THISRECORD(p.vadr, p.vtyp), p.ref, S.THISRECORD(adr, S.VAL(S.ADDRESS, p.k.typ)));
		Release(p.k, p.cell); p.cell := -1;
		p.done := TRUE
	END WithBody;

	PROCEDURE EachBody (a, b, c: S.ADDRESS);
		VAR p: CallPtr; k: Kind; i: INTEGER; adr: S.ADDRESS; h: Head; r: Ref;
	BEGIN
		p := S.VAL(CallPtr, a); k := p.k;
		i := 0;
		WHILE i < k.hi DO	(* hi перечитывается: посетитель может создать актор *)
			adr := i; adr := k.base + adr * k.stride;
			h := S.VAL(Head, adr);
			IF ODD(h.gen) THEN
				r.i := i; r.gen := h.gen; r.kind := k.id;
				p.cell := i; Hold(k, i);
				Visit(S.THISRECORD(p.vadr, p.vtyp), r, S.THISRECORD(adr + headSize, S.VAL(S.ADDRESS, k.typ)));
				Release(k, i); p.cell := -1
			END;
			INC(i)
		END;
		p.done := TRUE
	END EachBody;

	PROCEDURE Lend (VAR c: Call; body: S.ADDRESS);
	(* Вызов посетителя: на время вызова участок ячеек не переезжает. Трап
	   посетителя возвращает счётчик отданных состояний и выходит к
	   вызвавшему трапом 100 (отмена задачи — трапом 127). *)
		VAR lent: INTEGER;
	BEGIN
		lent := c.k.lent; INC(c.k.lent); c.done := FALSE; c.cell := -1;
		Kernel.Try(S.VAL(Kernel.TryHandler, body), S.ADR(c), 0, 0);
		IF c.cell >= 0 THEN Release(c.k, c.cell) END;	(* трап посетителя *)
		c.k.lent := lent;
		IF ~c.done THEN
			IF Kernel.err = cancelTrap THEN HALT(cancelTrap) END;
			HALT(100)
		END
	END Lend;

	PROCEDURE With* (IN ref: Ref; VAR v: Visitor): BOOLEAN;
	(** «Взять и отдать»: v.Do получает состояние актора ref без копии.
		Трап в Do выходит к вызвавшему трапом 100 (отчёт о самом трапе ядро
		печатает раньше).
		Пост: TRUE — v.Do вызван один раз; FALSE — адрес устарел, Do не
		вызван. *)
		VAR c: Call; a: S.ADDRESS;
	BEGIN
		IF ~Live(ref, c.k, a) THEN RETURN FALSE END;
		c.vadr := S.ADR(v); c.vtyp := S.TYP(v); c.ref := ref;
		Lend(c, S.ADR(WithBody));
		RETURN TRUE
	END With;

	PROCEDURE ForEach* (k: Kind; VAR v: Visitor);
	(** Зовёт v.Do для каждого живого актора вида по возрастанию номера
		ячейки; актор, созданный посетителем, тоже будет посещён, если его
		номер больше текущего.
		Пред: k # NIL — 20; вид открыт — 21. *)
		VAR c: Call;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21);
		c.k := k; c.vadr := S.ADR(v); c.vtyp := S.TYP(v);
		Lend(c, S.ADR(EachBody))
	END ForEach;

	(* --- снимок ------------------------------------------------------------- *)

	PROCEDURE SnapshotLen* (k: Kind): LONGINT;
	(** Пред: k # NIL — 20; вид открыт — 21. Пост: байт в снимке вида. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21);
		RETURN snapHead + LONG(k.hi) * k.stride
	END SnapshotLen;

	PROCEDURE Save* (k: Kind; VAR buf: ARRAY OF BYTE; OUT len, res: INTEGER);
	(** Снимок вида куском памяти: заголовок (сумма описания типа, размер
		состояния, число ячеек, список свободных) и ячейки 0 .. hi-1 с
		поколениями. Очередь писем в снимок не входит.
		Пред: k # NIL — 20; вид открыт — 21; состояния вида не отданы
		наружу — 22.
		Пост: res = ok — снимок в buf[0 .. len-1]; res = tooSmall — буфер
		мал, len — нужная длина; res = tooBig — снимок не помещается ни в
		какой массив, len = 0. *)
		VAR a: S.ADDRESS; n: LONGINT;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21); ASSERT(k.lent = 0, 22);
		n := SnapshotLen(k);
		IF n > MAX(INTEGER) THEN len := 0; res := tooBig; RETURN END;
		len := SHORT(n);
		IF len > LEN(buf) THEN res := tooSmall; RETURN END;
		a := S.ADR(buf[0]);
		S.PUT(a, magic); S.PUT(a + 4, version); S.PUT(a + 8, k.hash); S.PUT(a + 12, k.size);
		S.PUT(a + 16, k.stride); S.PUT(a + 20, k.hi); S.PUT(a + 24, k.live); S.PUT(a + 28, k.free);
		Copy(k.base, a + snapHead, len - snapHead);
		res := ok
	END Save;

	PROCEDURE Load* (k: Kind; IN buf: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER);
	(** Заменяет акторы вида снимком. Адреса, выданные до Save, действуют
		снова, если вид того же номера (тот же процесс); в другом процессе
		Ref строится заново через RefAt.
		Пред: k # NIL — 20; вид открыт — 21; состояния вида не отданы
		наружу — 22; очередь вида пуста — 23.
		Пост: res = ok — акторы вида те же, что в снимке; иначе вид не
		изменён: badFormat — буфер не снимок или обрезан; badType — снимок
		сделан с типа с другим именем или размером; noMemory. *)
		VAR a, b: S.ADDRESS; x, hash, size, stride, hi, live, free, cells: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(k.base # 0, 21); ASSERT(k.lent = 0, 22); ASSERT(k.qcount = 0, 23);
		IF (len < snapHead) OR (len > LEN(buf)) THEN res := badFormat; RETURN END;
		a := S.ADR(buf[0]);
		S.GET(a, x); IF x # magic THEN res := badFormat; RETURN END;
		S.GET(a + 4, x); IF x # version THEN res := badFormat; RETURN END;
		S.GET(a + 8, hash); S.GET(a + 12, size); S.GET(a + 16, stride);
		S.GET(a + 20, hi); S.GET(a + 24, live); S.GET(a + 28, free);
		IF (hash # k.hash) OR (size # k.size) OR (stride # k.stride) THEN res := badType; RETURN END;
		IF (hi < 0) OR (hi > maxCells) OR (live < 0) OR (live > hi) OR (free < -1) OR (free >= hi)
			OR (LONG(hi) * stride # len - snapHead) THEN res := badFormat; RETURN
		END;
		cells := minCells;
		WHILE cells < hi DO cells := cells * 2 END;
		IF ~Fits(cells, k.stride) THEN res := noMemory; RETURN END;
		b := Map(Bytes(cells, k.stride));	(* новый участок: ячейки от hi нулевые *)
		IF b = 0 THEN res := noMemory; RETURN END;
		Copy(a + snapHead, b, len - snapHead);
		FOR x := 0 TO hi - 1 DO	(* занятая ячейка не отдана: счётчик выдач 0 *)
			a := x; a := b + a * stride; S.GET(a, cells);
			IF ODD(cells) THEN S.PUT(a + 4, 0) END
		END;
		Unmap(k.base, Bytes(k.cap, k.stride));
		k.base := b; k.cap := cells; k.hi := hi; k.live := live; k.free := free;
		res := ok
	END Load;

	PROCEDURE ModuleInUse (mod: Kernel.Module; desc: BOOLEAN): BOOLEAN;
	(* Сторож выгрузки Kernel (ADR 0112): открытый вид с типом состояния из mod держит и код mod (Spawn и Run зовут его
	   Receive), и описатели — выгрузка отвергается до Close вида (desc = FALSE), надгробие держится (desc = TRUE). *)
		VAR i: INTEGER; k: Kind;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF (k # NIL) & (k.typ.mod = mod) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END ModuleInUse;

BEGIN
	NEW(kinds, 16); nKinds := 1;
	maxBytes := MAX(INTEGER);
	IF SIZE(S.ADDRESS) = 8 THEN maxBytes := maxBytes * 65536 END;
	Kernel.AddUnloadGuard(ModuleInUse)
CLOSE
	Kernel.RemoveUnloadGuard(ModuleInUse)
END ActorDense.
