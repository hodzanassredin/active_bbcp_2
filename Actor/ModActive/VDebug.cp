MODULE ActorVDebug;
(** Интерфейс одобрен владельцем 03.12.2026.

	Отладчик акторов ActorV и ActorVGrain: точки съёма данных, без окон (окна и команды —
	ActorVDebugView; решение — ADR 0083). Модуль не правит ядро акторов: он ставит крючок
	ActorV.SetDebugHook и читает ячейки через ActorV.Peek.

	Что умеет:
	- Трасса: кольцо последних событий (письмо отправлено, письмо разбирается, мёртвое письмо,
	  трап в Receive). Включается Enable, выключается Disable. Кольцо лежит вне кучи (mmap),
	  запись события — 64 байта без выделений и без замков (номер места берёт Xadd, поле seq
	  пишется последним: читатель не принимает недописанную запись). Выключена — крючка нет,
	  на горячем пути ядра одна проверка указателя.
	- Список живых акторов: Scan (первые по длине ящика), Describe (вид и ключ), нить исполнителя.
	- Последние письма актора (Letters), мёртвая почта (DeadList), граф «кто кому пишет» (Graph).
	- Зависшие (Sample, Stuck): ящик не пуст, а голова ящика не сдвинулась между двумя срезами.
	- Трапы под надзором (GetTrap): номер, актор, кадры стека «Модуль.Процедура» с позицией в
	  исходнике — снимаются в крючке первым делом, пока стек трапа цел.

	Ограничения: стек трапа рабочей нити снимается из места трапа этой нити (ActorV.SetPlaceHook), копия — 2 КБ
	от fp; длина ящика в режиме нитей не считает
	письма, ещё не принятые нитью (флаг iPending). Читатели не берут замков: срез согласован
	только при тишине. *)

	IMPORT S := SYSTEM, Kernel, Services, Strings, Utf, Libc := LinLibc, ActorV, ActorVOs, VG := ActorVGrain;

	CONST
		(** причины зависания (StuckRow.why) *)
		whyBackoff* = 1;	(** ждёт перезапуска (задержка надзора) *)
		whyWaitKids* = 2;	(** остановлен, ждёт Stopping детей *)
		whyStopping* = 3;	(** останавливается *)
		whyRunning* = 4;	(** Receive идёт на нити и не кончается *)
		whyQueued* = 5;	(** в очереди готовых, исполнитель до него не дошёл *)
		whyLost* = 6;	(** не в очереди и не в разборе, а письма есть *)

		maxFrames* = 16;	(** кадров стека в записи о трапе *)
		maxTraps = 16;
		stackCopy = 2048;	(* байт стека трапа, которые копируют SaveMain и SaveWorker *)
		entryBytes = 64;
		defCap* = 65536;	(** места в кольце по умолчанию *)
		maxCap* = 4194304;
		maxSamples = 512;
		ms30 = 40000000H;

		(** порчи — только для тестов (VDBG_MUT) *)
		mutRingFirstSlot* = 0;	(** все события пишутся в одно место кольца *)
		mutNoRecv* = 1;	(** разбор письма не записывается *)
		mutNoDead* = 2;	(** мёртвое письмо не записывается *)
		mutOldestFirst* = 3;	(** Get отдаёт события от старых к новым *)
		mutStuckIgnoreHead* = 4;	(** зависшим считается любой актор с письмами *)
		mutGraphNoMerge* = 5;	(** граф не складывает повторные письма одной пары *)
		mutNoFrames* = 6;	(** кадры стека трапа не снимаются *)
		mutLettersAnyGen* = 7;	(** письма актора ищутся без поколения *)
		mutDisableKeepsHook* = 8;	(** Disable не снимает крючок *)
		mutGraphIgnoreKind* = 9;	(** граф по видам не сворачивает ячейки в вид *)
		mutScanAscending* = 10;	(** Scan отдаёт акторов с самым коротким ящиком первыми *)
		mutWorkerUsesMainPlace* = 11;	(** трап рабочей нити разбирается по месту трапа главной нити (Kernel.pc/fp) *)

	TYPE
		(** Событие трассы. *)
		Event* = RECORD
			seq-, t-, ev-, mtype-, thr-, x-: INTEGER;	(** номер; мс по модулю 2^30; ActorV.ev*; тип письма (ActorV.TypeName); нить (-1 — вне исполнителя); причина или номер трапа *)
			to-, from-: ActorV.Ref
		END;

		Frame* = RECORD
			mod-, proc-: ARRAY 48 OF CHAR;
			off-, src-: INTEGER	(** смещение в коде модуля; позиция в исходнике, -1 — нет *)
		END;

		(** Трап в Receive под надзором. *)
		Trap* = RECORD
			seq-, t-, err-, mtype-, thr-, n-: INTEGER;
			ref-: ActorV.Ref;
			frame-: ARRAY maxFrames OF Frame
		END;

		(** Строка списка акторов. *)
		Row* = RECORD
			info-: ActorV.Info;
			isGrain-: BOOLEAN;	(** виртуальный актор: id заполнен *)
			id-: VG.Id
		END;

		Edge* = RECORD
			from-, to-: ActorV.Ref;	(** по видам: i и gen нули *)
			n-, mtype-: INTEGER	(** писем; тип последнего *)
		END;

		StuckRow* = RECORD
			info-: ActorV.Info;
			was-: INTEGER;	(** писем в ящике в прошлом срезе *)
			why-: INTEGER
		END;

		SRec = RECORD
			ref: ActorV.Ref;
			mailbox, head, t: INTEGER;
			flags: SET
		END;

	TYPE
		Place = RECORD
			buf: ARRAY stackCopy OF BYTE;
			fp, pc: S.ADDRESS; len: INTEGER
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		on-: BOOLEAN;	(** крючок стоит *)

		ring: S.ADDRESS; cap, head, startHead: INTEGER;
		traps: ARRAY maxTraps OF Trap; trapHead: INTEGER;
		mainPl: Place;	(* копия стека последнего трапа главной нити *)
		wpl: ARRAY ActorVOs.maxSlots OF Place;	(* копии стека трапов рабочих нитей, по номеру нити *)
		wvalid: ARRAY ActorVOs.maxSlots OF BOOLEAN;	(* копия нити снята и ещё не разобрана *)
		samp: ARRAY maxSamples OF SRec; nsamp, sampT: INTEGER; sampled: BOOLEAN;

	PROCEDURE [code] Xadd (adr: S.ADDRESS; x: INTEGER): INTEGER
	(* [adr] := [adr] + x; результат — прежнее значение (как в ActorV: те же байты на i386 и amd64). *)
		059H,	(* pop ecx *)
		0F0H, 00FH, 0C1H, 008H,	(* lock xadd [eax], ecx *)
		089H, 0C8H;	(* mov eax, ecx *)

	PROCEDURE Wrap (x: LONGINT): INTEGER;
	(* x по модулю 2^32 как INTEGER. *)
	BEGIN
		WHILE x < -2147483648 DO x := x + 4294967296 END;
		WHILE x > 2147483647 DO x := x - 4294967296 END;
		RETURN SHORT(x)
	END Wrap;

	(* --- снятие стека трапа --------------------------------------------------------------------- *)

	PROCEDURE CopyName (IN s: ARRAY OF CHAR; VAR d: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (s[i] # 0X) & (i < LEN(d) - 1) DO d[i] := s[i]; INC(i) END;
		d[i] := 0X
	END CopyName;

	PROCEDURE SaveMain (VAR pl: Place);
	(* Копия стека трапа главной нити от Kernel.fp вверх до вершины стека: зовётся первым делом, пока вызовы крючка
	   не затёрли мёртвые кадры (кадры крючка лежат под кадром Run). Разбор — по копии, Capture. *)
		VAR la: LONGINT; n: INTEGER;
	BEGIN
		n := stackCopy; pl.fp := Kernel.fp; pl.pc := Kernel.pc;
		la := Kernel.stack; la := la - pl.fp;
		IF (la > 0) & (la < n) THEN n := SHORT(la) END;
		IF n < 0 THEN n := 0 END;
		pl.len := n;
		IF n > 0 THEN S.MOVE(pl.fp, S.ADR(pl.buf), n) END
	END SaveMain;

	PROCEDURE SaveWorker (VAR pl: Place; pc, fp: S.ADDRESS);
	(* Копия стека рабочей нити от её fp: вершины стека нити ядро не знает, поэтому длину задаёт сама цепочка кадров
	   (fp растёт, шаг не больше 4 КБ, не больше maxFrames звеньев); читается только то, что цепочка уже прошла. *)
		VAR a, nx: S.ADDRESS; n, k: INTEGER; la: LONGINT;
	BEGIN
		pl.fp := fp; pl.pc := pc; pl.len := 0;
		a := fp; k := 0;
		LOOP
			IF (k >= maxFrames) OR (a MOD 4 # 0) OR (a = 0) THEN EXIT END;
			S.GET(a, nx);
			la := nx; la := la - a;	(* i386: адреса выше 2^31 отрицательны — считаем в LONGINT *)
			IF (la <= 0) OR (la > 4096) THEN EXIT END;
			a := nx; INC(k);
			la := a; la := la - fp;
			IF la + 2 * SIZE(S.ADDRESS) > stackCopy THEN EXIT END
		END;
		la := a; la := la - fp + 2 * SIZE(S.ADDRESS);
		IF la > stackCopy THEN la := stackCopy END;
		n := SHORT(la);
		pl.len := n;
		S.MOVE(fp, S.ADR(pl.buf), n)
	END SaveWorker;

	PROCEDURE OnPlace (slot: INTEGER; pc, sp, fp: S.ADDRESS);
	(* Крючок ActorV.SetPlaceHook: на рабочей нити в обработчике трапа, до отката. Без выделений. *)
	BEGIN
		IF (slot >= 0) & (slot < ActorVOs.maxSlots) THEN
			SaveWorker(wpl[slot], pc, fp); wvalid[slot] := TRUE
		END
	END OnPlace;

	PROCEDURE Word (VAR pl: Place; adr: S.ADDRESS; OUT v: S.ADDRESS): BOOLEAN;
	(* Слово стека по адресу adr из копии. *)
		VAR la: LONGINT; off: INTEGER;
	BEGIN
		v := 0; la := adr; la := la - pl.fp;	(* i386: адреса выше 2^31 отрицательны — считаем в LONGINT *)
		IF (la < 0) OR (la + SIZE(S.ADDRESS) > pl.len) THEN RETURN FALSE END;
		off := SHORT(la);
		S.GET(S.ADR(pl.buf) + off, v);
		RETURN TRUE
	END Word;

	PROCEDURE Capture (VAR t: Trap; VAR pl: Place);
	(* Кадры стека по цепочке fp, как DevDebug.ShowStack, но по копии стека (SaveMain, SaveWorker): pc и fp трапа лежат в Place.
	   Кадр — модуль, процедура, смещение в коде и позиция в исходнике. *)
		VAR a, b, prev: S.ADDRESS; mod: Kernel.Module; end, res, n, guard: INTEGER; r: S.ADDRESS;
			nn: Kernel.Utf8Name; name: Kernel.Name; mn: Kernel.Name; sp: INTEGER; la: LONGINT; first: BOOLEAN;
	BEGIN
		t.n := 0;
		IF mutNoFrames IN mutations THEN RETURN END;
		a := pl.pc; b := pl.fp; prev := 0; n := 0; guard := 0; first := TRUE;
		LOOP
			IF (n >= maxFrames) OR (guard >= 64) THEN EXIT END;
			INC(guard);
			mod := Kernel.modList;
			WHILE (mod # NIL) & ((a < mod.code) OR (a >= mod.code + mod.csize)) DO mod := mod.next END;
			IF mod = NIL THEN EXIT END;
			IF mod.refcnt < 0 THEN EXIT END;
			DEC(a, mod.code);
			r := mod.refs;
			REPEAT Kernel.GetRefProc(r, end, nn) UNTIL (end = 0) OR (a < end);
			IF a < end THEN
				Utf.Utf8ToString(nn, name, res);
				Kernel.GetModName(mod, mn);
				CopyName(mn, t.frame[n].mod); CopyName(name, t.frame[n].proc);
				la := a; t.frame[n].off := SHORT(la);
				sp := Kernel.SourcePos(mod, SHORT(la));
				t.frame[n].src := sp;
				INC(n)
			ELSE EXIT
			END;
			IF (first OR (b > prev)) & Word(pl, b + SIZE(S.ADDRESS), a) THEN
				first := FALSE; prev := b;
				IF ~Word(pl, b, b) THEN EXIT END;
				DEC(a)
			ELSE EXIT
			END
		END;
		t.n := n
	END Capture;

	PROCEDURE ^ Get* (back: INTEGER; VAR e: Event): BOOLEAN;

	PROCEDURE LastRecvType (IN ref: ActorV.Ref): INTEGER;
	(* Тип письма, которое актор разбирал последним (по трассе); 0 — не найдено. *)
		VAR b: INTEGER; e: Event;
	BEGIN
		b := 0;
		WHILE (b < 256) & Get(b, e) DO
			INC(b);
			IF (e.ev = ActorV.evRecv) & (e.to.kind = ref.kind) & (e.to.i = ref.i) & (e.to.gen = ref.gen) THEN RETURN e.mtype END
		END;
		RETURN 0
	END LastRecvType;

	(* --- трасса ------------------------------------------------------------------------------------ *)

	PROCEDURE OnEvent (ev: INTEGER; IN to, from: ActorV.Ref; mtype, x: INTEGER);
		VAR i, ti, wi: INTEGER; p: S.ADDRESS;
	BEGIN
		IF ring = 0 THEN RETURN END;
		IF ev = ActorV.evTrap THEN
			ti := Xadd(S.ADR(trapHead), 1) MOD maxTraps;
			wi := ActorV.WorkerIndex();
			IF (wi >= 0) & (wi < ActorVOs.maxSlots) & wvalid[wi] & ~(mutWorkerUsesMainPlace IN mutations) THEN
				Capture(traps[ti], wpl[wi])	(* копия снята в OnPlace из места трапа этой нити *)
			ELSE
				SaveMain(mainPl); Capture(traps[ti], mainPl)
			END;
			IF (wi >= 0) & (wi < ActorVOs.maxSlots) THEN wvalid[wi] := FALSE END;
			traps[ti].seq := trapHead; traps[ti].t := SHORT(Services.Ticks() MOD ms30);
			traps[ti].err := x; traps[ti].ref := to; traps[ti].thr := ActorV.WorkerIndex();
			traps[ti].mtype := LastRecvType(to)
		ELSIF (ev = ActorV.evRecv) & (mutNoRecv IN mutations) THEN RETURN
		ELSIF (ev = ActorV.evDead) & (mutNoDead IN mutations) THEN RETURN
		END;
		i := Xadd(S.ADR(head), 1);
		IF mutRingFirstSlot IN mutations THEN p := ring ELSE p := ring + (i MOD cap) * entryBytes END;
		S.PUT(p + 4, SHORT(Services.Ticks() MOD ms30));
		S.PUT(p + 8, ev); S.PUT(p + 12, mtype);
		S.PUT(p + 16, to.kind); S.PUT(p + 20, to.i); S.PUT(p + 24, to.gen);
		S.PUT(p + 28, from.kind); S.PUT(p + 32, from.i); S.PUT(p + 36, from.gen);
		S.PUT(p + 40, x); S.PUT(p + 44, ActorV.WorkerIndex());
		S.PUT(p, i)	(* последним: читатель сверяет seq с ожидаемым номером *)
	END OnEvent;

	PROCEDURE Enable* (capacity: INTEGER): BOOLEAN;
	(** Включает трассу: кольцо на capacity событий (округляется вверх до степени двойки, от 64 до maxCap; 0 — defCap)
		и крючок в ActorV. Включена — сбрасывает кольцо. Зовётся при тишине (режим нитей: после Quiesce).
		Пост: FALSE — нет памяти. *)
		VAR n: INTEGER; a: S.ADDRESS;
	BEGIN
		IF capacity <= 0 THEN capacity := defCap END;
		IF capacity > maxCap THEN capacity := maxCap END;
		n := 64; WHILE n < capacity DO n := n * 2 END;
		IF (ring # 0) & (n # cap) THEN
			ActorV.SetDebugHook(NIL); ActorV.SetPlaceHook(NIL); on := FALSE;
			IF Libc.munmap(ring, cap * entryBytes) = 0 THEN END; ring := 0
		END;
		IF ring = 0 THEN
			a := Libc.mmap(0, n * entryBytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
			IF a = Libc.MAP_FAILED THEN RETURN FALSE END;
			ring := a; cap := n
		END;
		startHead := head; trapHead := 0;
		ActorV.SetDebugHook(OnEvent); ActorV.SetPlaceHook(OnPlace); on := TRUE;
		RETURN TRUE
	END Enable;

	PROCEDURE Disable*;
	(** Снимает крючок; записанное остаётся для чтения (Get, Letters, Graph). Кольцо отдаёт системе Free. *)
	BEGIN
		IF ~(mutDisableKeepsHook IN mutations) THEN ActorV.SetDebugHook(NIL); ActorV.SetPlaceHook(NIL) END;
		on := FALSE
	END Disable;

	PROCEDURE Free*;
	(** Снимает крючок и отдаёт кольцо системе. Пред: при тишине (нити исполнителя не в крючке). *)
	BEGIN
		ActorV.SetDebugHook(NIL); ActorV.SetPlaceHook(NIL); on := FALSE;
		IF ring # 0 THEN
			IF Libc.munmap(ring, cap * entryBytes) = 0 THEN END
		END;
		ring := 0; cap := 0
	END Free;

	PROCEDURE Recorded* (): LONGINT;
	(** Пост: событий записано с Enable (мест в кольце — Capacity). *)
		VAR d: LONGINT;
	BEGIN
		IF ring = 0 THEN RETURN 0 END;
		d := LONG(head) - LONG(startHead);
		IF d < 0 THEN d := d + 4294967296 END;
		RETURN d
	END Recorded;

	PROCEDURE Capacity* (): INTEGER;
	(** Пост: мест в кольце; 0 — трасса не заводилась. *)
	BEGIN
		RETURN cap
	END Capacity;

	PROCEDURE Get* (back: INTEGER; VAR e: Event): BOOLEAN;
	(** Событие back от конца: 0 — самое новое. Пост: FALSE — нет такого (кольцо короче или запись недописана). *)
		VAR s, k1, i1, g1: INTEGER; p: S.ADDRESS; avail: LONGINT; sq: INTEGER;
	BEGIN
		avail := Recorded();
		IF avail > cap THEN avail := cap END;
		IF (ring = 0) OR (back < 0) OR (back >= avail) THEN RETURN FALSE END;
		IF mutOldestFirst IN mutations THEN back := SHORT(avail) - 1 - back END;
		s := Wrap(LONG(head) - 1 - back);
		p := ring + (s MOD cap) * entryBytes;
		S.GET(p, sq);
		IF sq # s THEN RETURN FALSE END;
		e.seq := s;
		S.GET(p + 4, e.t); S.GET(p + 8, e.ev); S.GET(p + 12, e.mtype);
		S.GET(p + 16, k1); S.GET(p + 20, i1); S.GET(p + 24, g1); ActorV.MakeRef(k1, i1, g1, e.to);
		S.GET(p + 28, k1); S.GET(p + 32, i1); S.GET(p + 36, g1); ActorV.MakeRef(k1, i1, g1, e.from);
		S.GET(p + 40, e.x); S.GET(p + 44, e.thr);
		RETURN TRUE
	END Get;

	PROCEDURE SameActor (IN a, b: ActorV.Ref): BOOLEAN;
	BEGIN
		RETURN (a.kind = b.kind) & (a.i = b.i) & ((a.gen = b.gen) OR (mutLettersAnyGen IN mutations))
	END SameActor;

	PROCEDURE Letters* (IN r: ActorV.Ref; max: INTEGER; VAR ev: ARRAY OF Event; OUT n: INTEGER);
	(** Последние события актора r, от новых к старым: полученные письма (evRecv, to = r), посланные им (evSend,
		from = r), письма ему в ящик (evSend, to = r), мёртвые письма ему, его трапы. Не больше max и LEN(ev). *)
		VAR b: INTEGER; e: Event; hit: BOOLEAN;
	BEGIN
		n := 0;
		IF max > LEN(ev) THEN max := LEN(ev) END;
		b := 0;
		WHILE (n < max) & Get(b, e) DO
			INC(b);
			hit := FALSE;
			CASE e.ev OF
			| ActorV.evRecv, ActorV.evTrap, ActorV.evDead: hit := SameActor(e.to, r)
			| ActorV.evSend: hit := SameActor(e.to, r) OR SameActor(e.from, r)
			ELSE
			END;
			IF hit THEN ev[n] := e; INC(n) END
		END
	END Letters;

	PROCEDURE DeadList* (max: INTEGER; VAR ev: ARRAY OF Event; OUT n: INTEGER);
	(** Последние мёртвые письма из трассы, от новых к старым (x — причина ActorV.deadActor, mailboxFull, lateReply,
		remoteLost). Счётчики за всё время — ActorV.dead, full, late, deadLetters. *)
		VAR b: INTEGER; e: Event;
	BEGIN
		n := 0;
		IF max > LEN(ev) THEN max := LEN(ev) END;
		b := 0;
		WHILE (n < max) & Get(b, e) DO
			INC(b);
			IF e.ev = ActorV.evDead THEN ev[n] := e; INC(n) END
		END
	END DeadList;

	(* --- трапы ------------------------------------------------------------------------------------- *)

	PROCEDURE TrapCount* (): INTEGER;
	(** Пост: трапов в Receive записано с Enable (в списке — последние 16). *)
	BEGIN
		RETURN trapHead
	END TrapCount;

	PROCEDURE GetTrap* (back: INTEGER; VAR t: Trap): BOOLEAN;
	(** Трап back от конца (0 — последний). *)
		VAR i: INTEGER;
	BEGIN
		IF (back < 0) OR (back >= maxTraps) OR (back >= trapHead) THEN RETURN FALSE END;
		i := (trapHead - 1 - back) MOD maxTraps;
		t := traps[i];
		RETURN TRUE
	END GetTrap;

	(* --- имена и список акторов --------------------------------------------------------------- *)

	PROCEDURE Describe* (IN r: ActorV.Ref; OUT s: ARRAY OF CHAR);
	(** Имя актора для человека: «Модуль.Вид[ключ]» у виртуального, «Модуль.Тип#ячейка» у местного, «внешний» —
		отправитель вне акторов. Без выделений. *)
		VAR k: ActorV.Kind; id: VG.Id; gk: VG.Kind; num: ARRAY 24 OF CHAR; i, j: INTEGER; nm: ARRAY 96 OF CHAR;
	BEGIN
		s[0] := 0X;
		IF r.kind = 0 THEN s := "внешний"; RETURN END;
		k := ActorV.KindAt(r.kind);
		IF k = NIL THEN s := "?"; RETURN END;
		IF VG.IdOfRef(r, id) THEN
			gk := VG.KindAt(id.kind);
			VG.KindName(gk, nm);
			Strings.IntToString(id.key, num);
			CopyName(nm, s); i := 0; WHILE s[i] # 0X DO INC(i) END;
			IF i < LEN(s) - 1 THEN s[i] := "["; INC(i) END;
			j := 0; WHILE (num[j] # 0X) & (i < LEN(s) - 2) DO s[i] := num[j]; INC(i); INC(j) END;
			s[i] := "]"; s[i + 1] := 0X
		ELSE
			ActorV.KindName(k, nm);
			Strings.IntToString(r.i, num);
			CopyName(nm, s); i := 0; WHILE s[i] # 0X DO INC(i) END;
			IF i < LEN(s) - 1 THEN s[i] := "#"; INC(i) END;
			j := 0; WHILE (num[j] # 0X) & (i < LEN(s) - 1) DO s[i] := num[j]; INC(i); INC(j) END;
			s[i] := 0X
		END
	END Describe;

	PROCEDURE Scan* (minMail: INTEGER; VAR rows: ARRAY OF Row; OUT n: INTEGER; OUT live: LONGINT);
	(** Живые акторы с ящиком не короче minMail: не больше LEN(rows) с самыми длинными ящиками, от длинных к коротким.
		live — всего живых (всех видов, независимо от minMail). Обход читает ячейки без замков. *)
		VAR kid, i, j, m: INTEGER; k: ActorV.Kind; inf: ActorV.Info; take: BOOLEAN;
	BEGIN
		n := 0; live := 0; m := LEN(rows);
		FOR kid := 1 TO ActorV.KindCount() DO
			k := ActorV.KindAt(kid);
			FOR i := 0 TO k.hi - 1 DO
				IF ActorV.Peek(k, i, inf) THEN
					INC(live);
					IF inf.mailbox >= minMail THEN
						IF n < m THEN take := TRUE; j := n; INC(n)
						ELSIF (inf.mailbox > rows[m - 1].info.mailbox) # (mutScanAscending IN mutations) THEN take := TRUE; j := m - 1
						ELSE take := FALSE
						END;
						IF take THEN
							WHILE (j > 0) & ((inf.mailbox > rows[j - 1].info.mailbox) # (mutScanAscending IN mutations)) DO
								rows[j] := rows[j - 1]; DEC(j)
							END;
							rows[j].info := inf
						END
					END
				END
			END
		END;
		FOR i := 0 TO n - 1 DO
			rows[i].isGrain := VG.IdOfRef(rows[i].info.ref, rows[i].id)
		END
	END Scan;

	(* --- зависшие ---------------------------------------------------------------------------------- *)

	PROCEDURE Sample* (): INTEGER;
	(** Срез для поиска зависших: актор с непустым ящиком (или с непринятыми письмами) запоминается вместе с головой
		ящика. Пост: акторов в срезе (не больше 512). *)
		VAR kid, i: INTEGER; k: ActorV.Kind; inf: ActorV.Info;
	BEGIN
		nsamp := 0; sampT := SHORT(Services.Ticks() MOD ms30); sampled := TRUE;
		FOR kid := 1 TO ActorV.KindCount() DO
			k := ActorV.KindAt(kid);
			FOR i := 0 TO k.hi - 1 DO
				IF ActorV.Peek(k, i, inf) & ((inf.mailbox > 0) OR (ActorV.iPending IN inf.flags)) & (nsamp < maxSamples) THEN
					samp[nsamp].ref := inf.ref; samp[nsamp].mailbox := inf.mailbox;
					samp[nsamp].head := inf.head; samp[nsamp].flags := inf.flags; samp[nsamp].t := sampT;
					INC(nsamp)
				END
			END
		END;
		RETURN nsamp
	END Sample;

	PROCEDURE Why (IN inf: ActorV.Info): INTEGER;
	BEGIN
		IF ActorV.iBackoff IN inf.flags THEN RETURN whyBackoff END;
		IF ActorV.iWaitKids IN inf.flags THEN RETURN whyWaitKids END;
		IF ActorV.iStopping IN inf.flags THEN RETURN whyStopping END;
		IF ActorV.iRunning IN inf.flags THEN RETURN whyRunning END;
		IF (ActorV.iReady IN inf.flags) OR (ActorV.iSched IN inf.flags) THEN RETURN whyQueued END;
		RETURN whyLost
	END Why;

	PROCEDURE Stuck* (minAgeMs: INTEGER; VAR rows: ARRAY OF StuckRow; OUT n: INTEGER): BOOLEAN;
	(** Сверяет текущее состояние со срезом Sample. Зависший: ящик не пуст и не короче, чем в срезе, а голова ящика та
		же (актор не брал писем) — прошло не меньше minAgeMs мс. Срез не обновляется (Sample — отдельно).
		Пост: FALSE — среза нет или он моложе minAgeMs; n — зависших (не больше LEN(rows)). *)
		VAR kid, i, j, age: INTEGER; k: ActorV.Kind; inf: ActorV.Info; found, same: BOOLEAN;
	BEGIN
		n := 0;
		IF ~sampled THEN RETURN FALSE END;
		age := (SHORT(Services.Ticks() MOD ms30) - sampT) MOD ms30;
		IF age < minAgeMs THEN RETURN FALSE END;
		FOR j := 0 TO nsamp - 1 DO
			k := ActorV.KindAt(samp[j].ref.kind);
			i := samp[j].ref.i;
			IF (k # NIL) & ActorV.Peek(k, i, inf) & (inf.ref.gen = samp[j].ref.gen) THEN
				same := (inf.head = samp[j].head) OR (mutStuckIgnoreHead IN mutations);
				found := same & ((inf.mailbox > 0) OR (ActorV.iPending IN inf.flags)) & (inf.mailbox >= samp[j].mailbox);
				IF found & (n < LEN(rows)) THEN
					rows[n].info := inf; rows[n].was := samp[j].mailbox; rows[n].why := Why(inf);
					INC(n)
				END
			END
		END;
		RETURN TRUE
	END Stuck;

	(* --- граф «кто кому пишет» --------------------------------------------------------------- *)

	PROCEDURE EdgeHash (IN a, b: ActorV.Ref; len: INTEGER): INTEGER;
		VAR h: LONGINT;
	BEGIN
		h := LONG(a.kind) * 73856093 + LONG(a.i) * 19349663 + LONG(a.gen) * 83492791
			+ LONG(b.kind) * 2654435761 + LONG(b.i) * 40503 + LONG(b.gen) * 7919;
		RETURN SHORT(h MOD len)
	END EdgeHash;

	PROCEDURE Graph* (window: INTEGER; byKind: BOOLEAN; VAR e: ARRAY OF Edge; OUT n, scanned, lost: INTEGER);
	(** Граф по трассе: письма (evSend) за последние window событий, сложенные по парам «отправитель - адресат»
		(byKind — по видам вместо ячеек). e — рабочая таблица вызывающего: чем она больше, тем меньше пар теряется;
		результат — первые n записей, от самых частых. scanned — событий просмотрено, lost — пар без места в таблице.
		Письмо извне акторов — отправитель «kind = 0». *)
		VAR b, h, p, len, i, j, fk, tk: INTEGER; ev: Event; f, t: ActorV.Ref; avail: LONGINT; tmp: Edge;
	BEGIN
		len := LEN(e); n := 0; scanned := 0; lost := 0;
		FOR i := 0 TO len - 1 DO e[i].n := 0 END;
		avail := Recorded(); IF avail > cap THEN avail := cap END;
		IF window > avail THEN window := SHORT(avail) END;
		b := 0;
		WHILE (b < window) & Get(b, ev) DO
			INC(b); INC(scanned);
			IF ev.ev = ActorV.evSend THEN
				f := ev.from; t := ev.to;
				IF byKind & ~(mutGraphIgnoreKind IN mutations) THEN fk := f.kind; tk := t.kind; ActorV.MakeRef(fk, 0, 0, f); ActorV.MakeRef(tk, 0, 0, t) END;
				h := EdgeHash(f, t, len); p := 0;
				WHILE (p < len) & (e[(h + p) MOD len].n > 0) & ~(ActorV.Same(e[(h + p) MOD len].from, f) & ActorV.Same(e[(h + p) MOD len].to, t) & ~(mutGraphNoMerge IN mutations)) DO INC(p) END;
				IF p = len THEN INC(lost)
				ELSE
					j := (h + p) MOD len;
					IF e[j].n = 0 THEN e[j].from := f; e[j].to := t; e[j].mtype := ev.mtype END;
					INC(e[j].n)
				END
			END
		END;
		(* занятые места — в начало, потом по убыванию n *)
		FOR i := 0 TO len - 1 DO
			IF e[i].n > 0 THEN tmp := e[i]; e[i].n := 0; e[n] := tmp; INC(n) END
		END;
		FOR i := 1 TO n - 1 DO
			tmp := e[i]; j := i - 1;
			WHILE (j >= 0) & (e[j].n < tmp.n) DO e[j + 1] := e[j]; DEC(j) END;
			e[j + 1] := tmp
		END
	END Graph;

	PROCEDURE Reset*;
	(** Забывает трассу, трапы и срез зависших (крючок остаётся). *)
	BEGIN
		startHead := head; trapHead := 0; nsamp := 0; sampled := FALSE
	END Reset;

BEGIN
	ring := 0; cap := 0; head := 0; startHead := 0; trapHead := 0; on := FALSE; sampled := FALSE; nsamp := 0
CLOSE
	Free
END ActorVDebug.
