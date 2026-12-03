MODULE ActorVRemind;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Напоминания виртуальных акторов ActorVGrain (docs/vactors-plan.md, шаг 6;
	ADR 0050). Напоминание — (адрес актора Id, номер no, срок, период):
	лежит в хранилище (Open), переживает выгрузку актора и перезапуск
	процесса; в срок приходит актору письмом Reminder (ActorVGrain.Tell:
	выгруженный актор поднимается). Период 0 — один раз; больше 0 —
	снова через период (пропущенные за простой сроки не догоняются: одно
	письмо, следующий срок — первый после «сейчас»).

	Хранение (всё — записи Store, ключи — 64 бита):
	- правда: запись вида «remind:<имя вида>» с ключом актора — список его
	  напоминаний по 24 байта (номер, 0, срок, период), не больше
	  maxPerActor;
	- указатель по сроку — корзины времени «remind.wheel»: корзина b =
	  срок DIV bucketMs; её записи — куски по 16 входов (срок, ключ, номер
	  вида, номер) и заголовок (число входов). Вход только подсказка:
	  перед письмом срок сверяется с правдой (отмена и перенос не ищут
	  вход — он просто устаревает);
	- «remind.meta»: курсор (все корзины до него сработали и удалены) и
	  ширина корзины.
	Порядок записи: сначала вход корзины, потом правда — после падения
	правда без входа не остаётся.

	В памяти — только ближние: куча сроков вне кучи сборщика с входами
	корзин до текущей + ahead; дальние корзины читаются, когда подходит их
	время (Fire). Миллионы напоминаний — в хранилище; в памяти — входы
	ближайших ahead корзин и указатель хранилища.

	Срабатывание — Fire из главного цикла (после ActorV.Run, не из
	обработчика): письма срокам до «сейчас». Правда меняется (сдвиг
	периодического, удаление разового) на следующем Fire или Flush —
	после того как письмо разобрано: падение между письмом и правкой даёт
	повтор письма после подъёма («хотя бы раз»).

	Кластер (ActorVNet): напоминание живёт у владельца корзины ключа
	актора. Fire не шлёт письма чужим ключам; Rebalance уносит записи
	правды ушедших ключей (TakeOut / PutIn) вместе со снимками. Сроки —
	часы стены (CLOCK_REALTIME, мс): часы узлов должны идти вместе (NTP).

	Без выделений на горячем пути (Register, Cancel, Fire): буферы —
	переменные модуля, куча сроков — mmap. Только Linux. *)

	IMPORT S := SYSTEM, Kernel, Libc := LinLibc, ActorV, VG := ActorVGrain;

	CONST
		(** lastRes *)
		ok* = 0;
		notOpen* = 1;	(** хранилище не задано (Open) *)
		remote* = 2;	(** ключ живёт на другом узле *)
		full* = 3;	(** у актора уже maxPerActor напоминаний или корзина полна *)
		storeFailed* = 4;	(** хранилище не приняло запись *)
		noMemory* = 5;
		undelivered* = 6;	(** письмо не принято (ActorVGrain.lastRes): напоминание осталось *)

		maxPerActor* = 64;

		(** порчи — только для тестов *)
		mutNoWheel* = 0;	(** Register не пишет вход корзины *)
		mutNoVerify* = 1;	(** срок входа не сверяется с правдой *)
		mutNoRearm* = 2;	(** периодическое не ставится на следующий срок *)
		mutNoNearPush* = 3;	(** ближнее напоминание не кладётся в кучу сроков *)
		mutCommitNow* = 4;	(** правда меняется сразу при письме, до разбора *)
		mutNoLocal* = 5;	(** Fire шлёт письма и чужим ключам *)
		mutKeepMoved* = 6;	(** TakeOut не удаляет правду ушедшего ключа *)
		mutNoReload* = 7;	(** Open не читает курсор: пропущенные за простой корзины теряются *)
		mutKeepDone* = 8;	(** разовое не удаляется после срабатывания *)
		mutMaxHeap* = 9;	(** куча сроков упорядочена наоборот *)
		mutAnyDue* = 10;	(** сверка с правдой — только номер, без срока *)
		mutCatchUp* = 11;	(** следующий срок периодического — срок + период (догоняет пропущенные) *)

		eb = 24;	(* вход: кучи, корзины и правды *)
		chunkN = 16;	(* входов в куске корзины *)
		hdrJ = 0FFFFFH;	(* номер записи заголовка корзины *)
		jBits = 100000H;	(* ключ записи корзины: b * jBits + j *)
		page = 4096;

	TYPE
		(** Письмо напоминания: номер, срок (мс часов стены), период (0 — разовое). *)
		Reminder* = RECORD (ActorV.Msg)
			no-, pad-: INTEGER;
			due-, period-: LONGINT
		END;

		(** Часы: мс; по умолчанию — CLOCK_REALTIME. *)
		Clock* = POINTER TO ABSTRACT RECORD END;
		SysClock = POINTER TO RECORD (Clock) END;

		HRec = RECORD due, key: LONGINT; rem, no: INTEGER END;	(* вход кучи и корзины *)
		HE = POINTER [untagged] TO HRec;

		Bytes = POINTER TO ARRAY OF BYTE;
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		lastRes-: INTEGER;
		mutations*: SET;

		store-: VG.Store;	(** NIL — модуль не открыт *)
		clock-: Clock;
		bucketMs-: INTEGER;	(** ширина корзины, мс (хранится в meta) *)
		ahead-: INTEGER;	(** корзин впереди «сейчас» в памяти *)
		cursor-: LONGINT;	(** корзины меньше — сработали и удалены *)
		loadedTo-: LONGINT;	(** корзины до неё включительно — в куче *)

		(** счётчики *)
		registered-, cancelled-, fired-, rearmed-, done-, stale-, away-, failed-, muted-: LONGINT;
		loaded-: LONGINT;	(** входов прочитано из корзин *)
		movedOut-, movedIn-: LONGINT;	(** записей правды отдано и принято при переезде *)
		lateSum-, lateMax-: LONGINT;	(** опоздание письма от срока, мс: сумма и наибольшее *)

		heap: S.ADDRESS; hCap, hN: INTEGER;
		pend: S.ADDRESS; pCap, pN: INTEGER;	(* отданные письма до правки правды *)
		pendCursor, pendNow: LONGINT;	(* курсор и «сейчас» прошлого Fire: следующий срок — от времени письма *)
		dirty: BOOLEAN;
		wheelNo, metaNo: INTEGER;
		remOf: Ints;	(* номер вида ActorVGrain -> номер «remind:<вид>» в словаре хранилища *)
		tb, cb, hb, mb: Bytes;
		lk: ActorV.RLock;	(* замок модуля: напоминания; порядок: lk -> замки ActorVGrain (ядро этого модуля не берёт) *)
		sysClock: SysClock;

	(* --- часы ----------------------------------------------------------------------- *)

	PROCEDURE (c: Clock) Now* (): LONGINT, NEW, ABSTRACT;
	(** Пост: мс; не убывает. *)

	PROCEDURE (c: SysClock) Now (): LONGINT;
		VAR ts: Libc.timespec_t; res: INTEGER; sec: LONGINT;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_REALTIME, ts);
		sec := ts.tv_sec;
		RETURN sec * 1000 + ts.tv_nsec DIV 1000000
	END Now;

	PROCEDURE Now* (): LONGINT;
	(** Пост: время часов модуля, мс. *)
	BEGIN
		RETURN clock.Now()
	END Now;

	(* --- память вне кучи --------------------------------------------------------------- *)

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

	PROCEDURE Pages (n: INTEGER): S.ADDRESS;
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * eb;
		RETURN (b + (page - 1)) DIV page * page
	END Pages;

	PROCEDURE Grow (VAR a: S.ADDRESS; VAR cap: INTEGER): BOOLEAN;
		VAR b: S.ADDRESS; n: INTEGER;
	BEGIN
		IF cap = 0 THEN n := 1024 ELSE n := 2 * cap END;
		b := Map(Pages(n)); IF b = 0 THEN RETURN FALSE END;
		IF a # 0 THEN S.MOVE(a, b, Pages(cap)); Unmap(a, Pages(cap)) END;
		a := b; cap := n;
		RETURN TRUE
	END Grow;

	PROCEDURE At (a: S.ADDRESS; i: INTEGER): HE;
		VAR o: S.ADDRESS;
	BEGIN
		o := i; RETURN S.VAL(HE, a + o * eb)
	END At;

	(* --- куча сроков ----------------------------------------------------------------- *)

	PROCEDURE Less (p, q: INTEGER): BOOLEAN;
	BEGIN
		IF mutMaxHeap IN mutations THEN RETURN At(heap, p).due > At(heap, q).due END;
		RETURN At(heap, p).due < At(heap, q).due
	END Less;

	PROCEDURE Swap (p, q: INTEGER);
		VAR x: HRec;
	BEGIN
		x := At(heap, p)^; At(heap, p)^ := At(heap, q)^; At(heap, q)^ := x
	END Swap;

	PROCEDURE Push (due, key: LONGINT; rem, no: INTEGER);
		VAR p: INTEGER; e: HE;
	BEGIN
		IF (hN = hCap) & ~Grow(heap, hCap) THEN INC(failed); RETURN END;	(* без памяти: сработает после подъёма *)
		e := At(heap, hN); e.due := due; e.key := key; e.rem := rem; e.no := no;
		p := hN; INC(hN);
		WHILE (p > 0) & Less(p, (p - 1) DIV 2) DO Swap(p, (p - 1) DIV 2); p := (p - 1) DIV 2 END
	END Push;

	PROCEDURE Pop (OUT x: HRec);
		VAR p, l, m: INTEGER;
	BEGIN
		x := At(heap, 0)^; DEC(hN);
		IF hN > 0 THEN
			At(heap, 0)^ := At(heap, hN)^; p := 0;
			LOOP
				l := 2 * p + 1; m := p;
				IF (l < hN) & Less(l, m) THEN m := l END;
				IF (l + 1 < hN) & Less(l + 1, m) THEN m := l + 1 END;
				IF m = p THEN EXIT END;
				Swap(p, m); p := m
			END
		END
	END Pop;

	(* --- номера видов -------------------------------------------------------------- *)

	(* --- хранилище: вызовы под замком хранилища ActorVGrain (оно общее с видами зёрен) --------- *)

	PROCEDURE SGet (s: VG.Store; kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
		VAR res0: BOOLEAN;
	BEGIN
		VG.StoreLock; res0 := s.Get(kind, key, b, len); VG.StoreUnlock;
		RETURN res0
	END SGet;

	PROCEDURE SPut (s: VG.Store; kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR res0: BOOLEAN;
	BEGIN
		VG.StoreLock; res0 := s.Put(kind, key, b, len); VG.StoreUnlock;
		RETURN res0
	END SPut;

	PROCEDURE SDelete (s: VG.Store; kind: INTEGER; key: LONGINT);
	BEGIN
		VG.StoreLock; s.Delete(kind, key); VG.StoreUnlock
	END SDelete;

	PROCEDURE STypeNo (s: VG.Store; IN name: ARRAY OF CHAR): INTEGER;
		VAR res0: INTEGER;
	BEGIN
		VG.StoreLock; res0 := s.TypeNo(name); VG.StoreUnlock;
		RETURN res0
	END STypeNo;

	PROCEDURE SSync (s: VG.Store): BOOLEAN;
		VAR res0: BOOLEAN;
	BEGIN
		VG.StoreLock; res0 := s.Sync(); VG.StoreUnlock;
		RETURN res0
	END SSync;

	PROCEDURE SNext (s: VG.Store; kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
		VAR res0: BOOLEAN;
	BEGIN
		VG.StoreLock; res0 := s.Next(kind, pos, key); VG.StoreUnlock;
		RETURN res0
	END SNext;

	PROCEDURE RemNo (k: VG.Kind): INTEGER;
		VAR n: Ints; i: INTEGER; name: ARRAY 256 OF CHAR;
	BEGIN
		IF k.id >= LEN(remOf) THEN
			NEW(n, 2 * k.id + 2); FOR i := 0 TO LEN(remOf) - 1 DO n[i] := remOf[i] END; remOf := n
		END;
		IF remOf[k.id] = 0 THEN VG.KindName(k, name); remOf[k.id] := STypeNo(store, "remind:" + name) END;
		RETURN remOf[k.id]
	END RemNo;

	PROCEDURE KindByRem (rem: INTEGER): VG.Kind;
		VAR i: INTEGER; k: VG.Kind;
	BEGIN
		FOR i := 1 TO VG.KindCount() DO
			k := VG.KindAt(i);
			IF RemNo(k) = rem THEN RETURN k END
		END;
		RETURN NIL
	END KindByRem;

	(* --- корзины ------------------------------------------------------------------- *)

	PROCEDURE Bucket (due: LONGINT): LONGINT;
	BEGIN
		RETURN due DIV bucketMs
	END Bucket;

	PROCEDURE Floor (): LONGINT;
	(* наименьшая корзина, куда ещё можно писать: младшие удаляются *)
	BEGIN
		IF pendCursor > cursor THEN RETURN pendCursor END;
		RETURN cursor
	END Floor;

	PROCEDURE BucketOf (due: LONGINT): LONGINT;
		VAR b, f: LONGINT;
	BEGIN
		b := Bucket(due); f := Floor();
		IF b < f THEN b := f END;
		RETURN b
	END BucketOf;

	PROCEDURE HeadCount (b: LONGINT): INTEGER;
		VAR len, cnt: INTEGER;
	BEGIN
		cnt := 0;
		IF SGet(store, wheelNo, b * jBits + hdrJ, hb^, len) & (len >= 4) THEN S.GET(S.ADR(hb[0]), cnt) END;
		RETURN cnt
	END HeadCount;

	PROCEDURE WheelAdd (rem, no: INTEGER; key, due: LONGINT): BOOLEAN;
	(* вход в корзину срока: кусок, затем заголовок *)
		VAR b: LONGINT; cnt, j, len, at: INTEGER; e: HE;
	BEGIN
		b := BucketOf(due); cnt := HeadCount(b);
		j := cnt DIV chunkN; at := cnt MOD chunkN * eb;
		IF j >= hdrJ THEN lastRes := full; RETURN FALSE END;
		IF (at > 0) & ~SGet(store, wheelNo, b * jBits + j, cb^, len) THEN at := 0 END;
		e := S.VAL(HE, S.ADR(cb[at])); e.due := due; e.key := key; e.rem := rem; e.no := no;
		IF ~SPut(store, wheelNo, b * jBits + j, cb^, at + eb) THEN lastRes := storeFailed; RETURN FALSE END;
		S.PUT(S.ADR(hb[0]), cnt + 1);
		IF ~SPut(store, wheelNo, b * jBits + hdrJ, hb^, 4) THEN lastRes := storeFailed; RETURN FALSE END;
		RETURN TRUE
	END WheelAdd;

	PROCEDURE Load (b: LONGINT);
		VAR cnt, j, len, i: INTEGER; e: HE;
	BEGIN
		cnt := HeadCount(b);
		FOR j := 0 TO (cnt - 1) DIV chunkN DO
			IF SGet(store, wheelNo, b * jBits + j, cb^, len) THEN
				FOR i := 0 TO len DIV eb - 1 DO
					e := S.VAL(HE, S.ADR(cb[i * eb])); Push(e.due, e.key, e.rem, e.no); INC(loaded)
				END
			END
		END
	END Load;

	PROCEDURE Drop (b: LONGINT);
		VAR cnt, j: INTEGER;
	BEGIN
		cnt := HeadCount(b);
		IF cnt > 0 THEN
			FOR j := 0 TO (cnt - 1) DIV chunkN DO SDelete(store, wheelNo, b * jBits + j) END;
			SDelete(store, wheelNo, b * jBits + hdrJ)
		END
	END Drop;

	PROCEDURE SaveMeta (): BOOLEAN;
	BEGIN
		S.PUT(S.ADR(mb[0]), cursor); S.PUT(S.ADR(mb[8]), bucketMs); S.PUT(S.ADR(mb[12]), 0);
		RETURN SPut(store, metaNo, 1, mb^, 16)
	END SaveMeta;

	(* --- правда -------------------------------------------------------------------- *)

	PROCEDURE ReadTruth (rem: INTEGER; key: LONGINT; OUT n: INTEGER): BOOLEAN;
		VAR len: INTEGER;
	BEGIN
		n := 0;
		IF ~SGet(store, rem, key, tb^, len) THEN RETURN FALSE END;
		n := MIN(len, LEN(tb)) DIV eb;
		RETURN TRUE
	END ReadTruth;

	PROCEDURE NoAt (i: INTEGER): INTEGER;
		VAR x: INTEGER;
	BEGIN
		S.GET(S.ADR(tb[i * eb]), x); RETURN x
	END NoAt;

	PROCEDURE DueAt (i: INTEGER): LONGINT;
		VAR x: LONGINT;
	BEGIN
		S.GET(S.ADR(tb[i * eb + 8]), x); RETURN x
	END DueAt;

	PROCEDURE PeriodAt (i: INTEGER): LONGINT;
		VAR x: LONGINT;
	BEGIN
		S.GET(S.ADR(tb[i * eb + 16]), x); RETURN x
	END PeriodAt;

	PROCEDURE SetAt (i, no: INTEGER; due, period: LONGINT);
	BEGIN
		S.PUT(S.ADR(tb[i * eb]), no); S.PUT(S.ADR(tb[i * eb + 4]), 0);
		S.PUT(S.ADR(tb[i * eb + 8]), due); S.PUT(S.ADR(tb[i * eb + 16]), period)
	END SetAt;

	PROCEDURE FindNo (n, no: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (NoAt(i) # no) DO INC(i) END;
		IF i = n THEN RETURN -1 END;
		RETURN i
	END FindNo;

	PROCEDURE RemoveAt (i: INTEGER; VAR n: INTEGER);
	BEGIN
		DEC(n);
		IF i < n THEN S.MOVE(S.ADR(tb[n * eb]), S.ADR(tb[i * eb]), eb) END
	END RemoveAt;

	PROCEDURE WriteTruth (rem: INTEGER; key: LONGINT; n: INTEGER): BOOLEAN;
	BEGIN
		dirty := TRUE;
		IF n = 0 THEN SDelete(store, rem, key); RETURN TRUE END;
		IF ~SPut(store, rem, key, tb^, n * eb) THEN lastRes := storeFailed; RETURN FALSE END;
		RETURN TRUE
	END WriteTruth;

	PROCEDURE Arm (rem, no: INTEGER; key, due: LONGINT): BOOLEAN;
	(* вход корзины и, если корзина уже в памяти, — в кучу *)
	BEGIN
		IF ~(mutNoWheel IN mutations) & ~WheelAdd(rem, no, key, due) THEN RETURN FALSE END;
		IF (BucketOf(due) <= loadedTo) & ~(mutNoNearPush IN mutations) THEN Push(due, key, rem, no) END;
		RETURN TRUE
	END Arm;

	(* --- открытие --------------------------------------------------------------------- *)

	PROCEDURE SetWheelX (ms, aheadBuckets: INTEGER);
	(** Ширина корзины ms (для нового хранилища: открытое берёт свою из
		meta) и сколько корзин впереди держать в памяти.
		Пред: ms >= 1 — 20; aheadBuckets >= 1 — 21. *)
	BEGIN
		ASSERT(ms >= 1, 20); ASSERT(aheadBuckets >= 1, 21);
		bucketMs := ms; ahead := aheadBuckets
	END SetWheelX;

	PROCEDURE SetWheel* (ms, aheadBuckets: INTEGER);
	(** Как SetWheelX, под замком lk (режим нитей, ADR 0079). *)
	BEGIN
		lk.Lock; SetWheelX(ms, aheadBuckets); lk.Unlock
	END SetWheel;

	PROCEDURE OpenX (st: VG.Store; c: Clock);
	(** Хранилище напоминаний узла (может быть тем же, что у видов) и часы
		(NIL — CLOCK_REALTIME). Курсор и ширина корзины — из хранилища:
		корзины с курсора до «сейчас» прочтутся первым Fire, пропущенные за
		простой сроки сработают. Пред: st # NIL — 20; не из обработчика — 21. *)
		VAR len, w: INTEGER;
	BEGIN
		ASSERT(st # NIL, 20); ASSERT(~ActorV.Running(), 21);
		store := st;
		IF c = NIL THEN clock := sysClock ELSE clock := c END;
		FOR len := 0 TO LEN(remOf) - 1 DO remOf[len] := 0 END;
		wheelNo := STypeNo(st, "remind.wheel"); metaNo := STypeNo(st, "remind.meta");
		hN := 0; pN := 0; dirty := FALSE;
		IF SGet(st, metaNo, 1, mb^, len) & (len >= 16) & ~(mutNoReload IN mutations) THEN
			S.GET(S.ADR(mb[0]), cursor); S.GET(S.ADR(mb[8]), w); IF w > 0 THEN bucketMs := w END
		ELSE
			cursor := Bucket(Now());
			IF SaveMeta() THEN END
		END;
		loadedTo := cursor - 1; pendCursor := cursor;
		lastRes := ok
	END OpenX;

	PROCEDURE Open* (st: VG.Store; c: Clock);
	(** Как OpenX, под замком lk (режим нитей, ADR 0079). *)
	BEGIN
		lk.Lock; OpenX(st, c); lk.Unlock
	END Open;

	(* --- регистрация ------------------------------------------------------------------ *)

	PROCEDURE Check (IN id: VG.Id): VG.Kind;
		VAR k: VG.Kind;
	BEGIN
		k := VG.KindAt(id.kind); ASSERT(k # NIL, 20);
		RETURN k
	END Check;

	PROCEDURE RegisterX (IN id: VG.Id; no: INTEGER; delayMs, periodMs: LONGINT): BOOLEAN;
	(** Напоминание no актору id: через delayMs мс, затем каждые periodMs
		(0 — один раз). Тот же no — заменяет прежнее. Из обработчика и
		снаружи; на проигрыше журнала (ActorVGrain.Replaying) молчит (TRUE):
		запись уже в хранилище.
		Пред: id — адрес зарегистрированного вида — 20; delayMs >= 0 — 21;
		periodMs >= 0 — 22.
		Пост: TRUE — записано; FALSE — lastRes: notOpen, remote, full,
		storeFailed. *)
		VAR k: VG.Kind; rem, n, i: INTEGER; due: LONGINT;
	BEGIN
		k := Check(id); ASSERT(delayMs >= 0, 21); ASSERT(periodMs >= 0, 22);
		IF store = NIL THEN lastRes := notOpen; RETURN FALSE END;
		IF VG.Replaying() THEN INC(muted); RETURN TRUE END;
		IF ~VG.Local(id) THEN lastRes := remote; RETURN FALSE END;
		rem := RemNo(k); due := Now() + delayMs;
		IF ~ReadTruth(rem, id.key, n) THEN n := 0 END;
		i := FindNo(n, no);
		IF i < 0 THEN
			IF n = maxPerActor THEN lastRes := full; RETURN FALSE END;
			i := n; INC(n)
		END;
		SetAt(i, no, due, periodMs);
		IF ~Arm(rem, no, id.key, due) THEN RETURN FALSE END;	(* сначала вход корзины *)
		IF ~WriteTruth(rem, id.key, n) THEN RETURN FALSE END;
		INC(registered);
		RETURN TRUE
	END RegisterX;

	PROCEDURE Register* (IN id: VG.Id; no: INTEGER; delayMs, periodMs: LONGINT): BOOLEAN;
	(** Как RegisterX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := RegisterX(id, no, delayMs, periodMs); lk.Unlock;
		RETURN res0
	END Register;

	PROCEDURE CancelX (IN id: VG.Id; no: INTEGER): BOOLEAN;
	(** Снять напоминание no актора id (вход корзины устаревает сам).
		Пред: id — адрес зарегистрированного вида — 20.
		Пост: TRUE — было и снято; FALSE — не было или lastRes. *)
		VAR k: VG.Kind; rem, n, i: INTEGER;
	BEGIN
		k := Check(id);
		IF store = NIL THEN lastRes := notOpen; RETURN FALSE END;
		IF VG.Replaying() THEN INC(muted); RETURN TRUE END;
		rem := RemNo(k);
		IF ~ReadTruth(rem, id.key, n) THEN RETURN FALSE END;
		i := FindNo(n, no); IF i < 0 THEN RETURN FALSE END;
		RemoveAt(i, n);
		IF ~WriteTruth(rem, id.key, n) THEN RETURN FALSE END;
		INC(cancelled);
		RETURN TRUE
	END CancelX;

	PROCEDURE Cancel* (IN id: VG.Id; no: INTEGER): BOOLEAN;
	(** Как CancelX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := CancelX(id, no); lk.Unlock;
		RETURN res0
	END Cancel;

	PROCEDURE GetX (IN id: VG.Id; no: INTEGER; OUT due, period: LONGINT): BOOLEAN;
	(** Пост: TRUE — напоминание есть: ближайший срок (мс часов) и период. *)
		VAR k: VG.Kind; n, i: INTEGER;
	BEGIN
		k := Check(id); due := 0; period := 0;
		IF (store = NIL) OR ~ReadTruth(RemNo(k), id.key, n) THEN RETURN FALSE END;
		i := FindNo(n, no); IF i < 0 THEN RETURN FALSE END;
		due := DueAt(i); period := PeriodAt(i);
		RETURN TRUE
	END GetX;

	PROCEDURE Get* (IN id: VG.Id; no: INTEGER; OUT due, period: LONGINT): BOOLEAN;
	(** Как GetX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := GetX(id, no, due, period); lk.Unlock;
		RETURN res0
	END Get;

	PROCEDURE CountX (IN id: VG.Id): INTEGER;
	(** Пост: напоминаний у актора id. *)
		VAR k: VG.Kind; n: INTEGER;
	BEGIN
		k := Check(id);
		IF (store = NIL) OR ~ReadTruth(RemNo(k), id.key, n) THEN RETURN 0 END;
		RETURN n
	END CountX;

	PROCEDURE Count* (IN id: VG.Id): INTEGER;
	(** Как CountX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		lk.Lock; res0 := CountX(id); lk.Unlock;
		RETURN res0
	END Count;

	(* --- срабатывание --------------------------------------------------------------- *)

	PROCEDURE Apply (IN e: HRec; now: LONGINT);
	(* письмо e разобрано: периодическое — на следующий срок, разовое — прочь;
	   правда изменилась после письма (перенос в обработчике) — не трогать *)
		VAR n, i: INTEGER; p, nd: LONGINT; okw: BOOLEAN;
	BEGIN
		IF ~ReadTruth(e.rem, e.key, n) THEN RETURN END;
		i := FindNo(n, e.no);
		IF (i < 0) OR (DueAt(i) # e.due) THEN RETURN END;
		p := PeriodAt(i);
		IF p > 0 THEN
			IF mutNoRearm IN mutations THEN RETURN END;
			IF mutCatchUp IN mutations THEN nd := e.due + p
			ELSIF now < e.due THEN nd := e.due + p
			ELSE nd := e.due + p * ((now - e.due) DIV p + 1)
			END;
			SetAt(i, e.no, nd, p);
			IF Arm(e.rem, e.no, e.key, nd) & WriteTruth(e.rem, e.key, n) THEN INC(rearmed) END
		ELSIF ~(mutKeepDone IN mutations) THEN
			RemoveAt(i, n); okw := WriteTruth(e.rem, e.key, n); INC(done)
		END
	END Apply;

	PROCEDURE CommitX;
	(** Правка правды по письмам прошлого Fire (их уже разобрали) и сдвиг
		курсора: сработавшие корзины удаляются. Fire и Flush зовут сами.
		Пред: не из обработчика — 20. *)
		VAR j: INTEGER; b: LONGINT; x: HRec; okw: BOOLEAN;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		IF store = NIL THEN RETURN END;
		IF pN > 0 THEN
			FOR j := 0 TO pN - 1 DO x := At(pend, j)^; Apply(x, pendNow) END;
			pN := 0
		END;
		IF pendCursor > cursor THEN
			b := cursor; WHILE b < pendCursor DO Drop(b); INC(b) END;
			cursor := pendCursor; okw := SaveMeta(); dirty := TRUE
		END
	END CommitX;

	PROCEDURE Commit* ;
	(** Как CommitX, под замком lk (режим нитей, ADR 0079). *)
	BEGIN
		lk.Lock; CommitX(); lk.Unlock
	END Commit;

	PROCEDURE Prepare (IN e: HRec; OUT id: VG.Id; OUT msg: Reminder): BOOLEAN;
	(* Под lk: вход кучи сверен с правдой, письмо собрано. FALSE — отдавать нечего (счётчики учтены). *)
		VAR k: VG.Kind; n, i: INTEGER;
	BEGIN
		k := KindByRem(e.rem);
		IF k = NIL THEN INC(stale); RETURN FALSE END;
		VG.IdOf(k, e.key, id);
		IF ~VG.Local(id) & ~(mutNoLocal IN mutations) THEN INC(away); RETURN FALSE END;
		IF ~ReadTruth(e.rem, e.key, n) & ~(mutNoVerify IN mutations) THEN INC(stale); RETURN FALSE END;
		i := FindNo(n, e.no);
		IF ~(mutNoVerify IN mutations) & ((i < 0) OR (DueAt(i) # e.due) & ~(mutAnyDue IN mutations)) THEN
			INC(stale); RETURN FALSE
		END;
		msg.no := e.no; msg.pad := 0; msg.due := e.due;
		IF i >= 0 THEN msg.period := PeriodAt(i) ELSE msg.period := 0 END;
		RETURN TRUE
	END Prepare;

	PROCEDURE Done (IN e: HRec; now: LONGINT; sent: BOOLEAN): BOOLEAN;
	(* Под lk: письмо ушло (sent) или нет — учёт и правка правды после разбора. *)
		VAR late: LONGINT; p: HE;
	BEGIN
		IF ~sent THEN INC(failed); lastRes := undelivered; RETURN FALSE END;
		late := now - e.due; IF late < 0 THEN late := 0 END;
		INC(lateSum, late); IF late > lateMax THEN lateMax := late END;
		INC(fired);
		IF mutCommitNow IN mutations THEN Apply(e, now)
		ELSE
			IF (pN = pCap) & ~Grow(pend, pCap) THEN RETURN TRUE END;	(* без памяти: правка — после подъёма *)
			p := At(pend, pN); p^ := e; INC(pN)
		END;
		RETURN TRUE
	END Done;

	PROCEDURE FireX (max: INTEGER): INTEGER;
	(** Главный цикл, после ActorV.Run (и ActorVGrain.Flush): Commit, чтение
		подошедших корзин, письма Reminder срокам не позже «сейчас» (не
		больше max; max < 0 — все). Входы выбираются и сверяются под замком lk, письмо уходит вне его: Tell берёт замки
		ActorVGrain, а обработчик зерна под ними зовёт Register (ADR 0079). Пред: не из обработчика — 20.
		Пост: писем отдано. *)
		VAR now, target: LONGINT; n: INTEGER; x: HRec; id: VG.Id; msg: Reminder; sent: BOOLEAN;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		lk.Lock;
		IF store = NIL THEN lk.Unlock; RETURN 0 END;
		Commit;
		now := Now(); target := Bucket(now) + ahead; pendNow := now;
		WHILE loadedTo < target DO INC(loadedTo); Load(loadedTo) END;
		n := 0;
		WHILE (hN > 0) & (At(heap, 0).due <= now) & (max # 0) DO
			Pop(x);
			IF Prepare(x, id, msg) THEN
				lk.Unlock;
				sent := VG.Tell(id, msg);
				lk.Lock;
				IF Done(x, now, sent) THEN INC(n); IF max > 0 THEN DEC(max) END END
			END
		END;
		IF ((hN = 0) OR (At(heap, 0).due > now)) & (Bucket(now) > pendCursor) THEN pendCursor := Bucket(now) END;
		lk.Unlock;
		RETURN n
	END FireX;

	PROCEDURE Fire* (max: INTEGER): INTEGER;
	(** FireX: замок lk берёт сама (письма уходят вне его, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		res0 := FireX(max);
		RETURN res0
	END Fire;

	PROCEDURE NextDueX (): LONGINT;
	(** Пост: ближайший срок в памяти (мс часов) или -1; дальние корзины
		не читаются — ждать не дольше bucketMs. *)
	BEGIN
		IF hN = 0 THEN RETURN -1 END;
		RETURN At(heap, 0).due
	END NextDueX;

	PROCEDURE NextDue* (): LONGINT;
	(** Как NextDueX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: LONGINT;
	BEGIN
		lk.Lock; res0 := NextDueX(); lk.Unlock;
		RETURN res0
	END NextDue;

	PROCEDURE NearX (): INTEGER;
	(** Пост: входов в куче сроков (ближние, с устаревшими). *)
	BEGIN
		RETURN hN
	END NearX;

	PROCEDURE Near* (): INTEGER;
	(** Как NearX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		lk.Lock; res0 := NearX(); lk.Unlock;
		RETURN res0
	END Near;

	PROCEDURE FlushX (): BOOLEAN;
	(** Commit и Sync хранилища (если писали). Пред: не из обработчика — 20.
		Пост: TRUE — напоминания на носителе. *)
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		IF store = NIL THEN RETURN TRUE END;
		Commit;
		IF dirty THEN dirty := FALSE; RETURN SSync(store) END;
		RETURN TRUE
	END FlushX;

	PROCEDURE Flush* (): BOOLEAN;
	(** Как FlushX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := FlushX(); lk.Unlock;
		RETURN res0
	END Flush;

	PROCEDURE CloseX;
	(** Flush и отцепить хранилище; куча сроков забывается. *)
		VAR okf: BOOLEAN;
	BEGIN
		IF store # NIL THEN okf := Flush() END;
		store := NIL; hN := 0; pN := 0
	END CloseX;

	PROCEDURE Close* ;
	(** Как CloseX, под замком lk (режим нитей, ADR 0079). *)
	BEGIN
		lk.Lock; CloseX(); lk.Unlock
	END Close;

	PROCEDURE AbandonX;
	(** Как падение процесса: несделанные правки (Commit) и куча забываются,
		хранилище отцепляется без Sync. Для проверки подъёма. *)
	BEGIN
		store := NIL; hN := 0; pN := 0
	END AbandonX;

	PROCEDURE Abandon* ;
	(** Как AbandonX, под замком lk (режим нитей, ADR 0079). *)
	BEGIN
		lk.Lock; AbandonX(); lk.Unlock
	END Abandon;

	(* --- переезд (ActorVNet) ------------------------------------------------------------ *)

	PROCEDURE NextKeyX (k: VG.Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Обход ключей вида k с напоминаниями (Store.Next; хранилище без
		обхода — FALSE). Начать с pos = 0. Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		key := 0;
		IF store = NIL THEN RETURN FALSE END;
		RETURN SNext(store, RemNo(k), pos, key)
	END NextKeyX;

	PROCEDURE NextKey* (k: VG.Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Как NextKeyX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := NextKeyX(k, pos, key); lk.Unlock;
		RETURN res0
	END NextKey;

	PROCEDURE TakeOutX (k: VG.Kind; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
	(** Переезд: напоминания ключа уходят с узла — их байты (по 24 на
		напоминание: номер, 0, срок, период) в b, запись удаляется; входы
		куч и корзин устаревают. Пред: k # NIL — 20; не из обработчика — 21.
		Пост: TRUE — len байт; FALSE — напоминаний нет или b мало. *)
		VAR n, rem: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(~ActorV.Running(), 21);
		len := 0;
		IF store = NIL THEN RETURN FALSE END;
		rem := RemNo(k);
		IF ~ReadTruth(rem, key, n) OR (n = 0) OR (n * eb > LEN(b)) THEN RETURN FALSE END;
		len := n * eb; S.MOVE(S.ADR(tb[0]), S.ADR(b[0]), len);
		IF ~(mutKeepMoved IN mutations) THEN SDelete(store, rem, key); dirty := TRUE END;
		INC(movedOut);
		RETURN TRUE
	END TakeOutX;

	PROCEDURE TakeOut* (k: VG.Kind; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
	(** Как TakeOutX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := TakeOutX(k, key, b, len); lk.Unlock;
		RETURN res0
	END TakeOut;

	PROCEDURE PutInX (k: VG.Kind; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(** Переезд: напоминания ключа пришли с другого узла (байты TakeOut) —
		вместо здешних; каждое — во вход корзины (и в кучу, если близко).
		Просроченные сработают на ближайшем Fire.
		Пред: k # NIL — 20; 0 <= len <= LEN(b) — 21.
		Пост: TRUE — записано; FALSE — lastRes (notOpen, storeFailed). *)
		VAR n, i, rem: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21);
		IF store = NIL THEN lastRes := notOpen; RETURN FALSE END;
		n := MIN(len DIV eb, maxPerActor); rem := RemNo(k);
		IF n > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(tb[0]), n * eb) END;
		FOR i := 0 TO n - 1 DO IF ~Arm(rem, NoAt(i), key, DueAt(i)) THEN RETURN FALSE END END;
		IF ~WriteTruth(rem, key, n) THEN RETURN FALSE END;
		INC(movedIn);
		RETURN TRUE
	END PutInX;

	PROCEDURE PutIn* (k: VG.Kind; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(** Как PutInX, под замком lk (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		lk.Lock; res0 := PutInX(k, key, b, len); lk.Unlock;
		RETURN res0
	END PutIn;

	PROCEDURE DropLk;
	BEGIN
		lk.Drop
	END DropLk;

	PROCEDURE Init;
	BEGIN
		ActorV.OnTrap(DropLk);
		NEW(sysClock); clock := sysClock;
		bucketMs := 1000; ahead := 2;
		NEW(tb, maxPerActor * eb); NEW(cb, chunkN * eb); NEW(hb, 16); NEW(mb, 16); NEW(remOf, 16)
	END Init;

BEGIN
	Init
END ActorVRemind.
