MODULE ActorVWindow;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Потоковые вычисления как Flink / Kafka Streams на виртуальных акторах
	(docs/vactors-plan.md, раздел 5а, П5; ADR 0057).

	Состояние по ключу — виртуальный актор ActorVGrain на ключ (разбиение
	по ключу — адрес актора; в кластере — корзины ActorVNet). Окна — запись
	Windows в его состоянии, без указателей: кольцо долей (pane) длиной
	slide мс; окно [e - size, e) — size DIV slide долей подряд, концы окон
	кратны slide. size = slide — окна встык (tumbling), size > slide —
	скользящие (sliding). В доле — число, сумма, наименьшее и наибольшее.

	Время — время события t (мс), его даёт письмо. Окно уходит, когда «сейчас»
	часов узла (ActorVRemind.Now) дошло до его конца: Arm ставит
	напоминание ActorVRemind на ближайший конец, по письму Reminder
	обработчик зовёт Fire и шлёт Result (окно с данными; пустые окна не
	уходят) и снова Arm. Событие, все окна которого уже ушли, — опоздавшее
	(late), в окна не идёт.

	Контрольная точка — ActorVGrain.Checkpoint: снимки состояний (Windows
	внутри) и номер записи журнала; после падения Recover поднимает снимок
	и проигрывает письма после него, напоминания лежат в хранилище
	ActorVRemind и переживают падение. Результат окна доходит хотя бы раз:
	окно, ушедшее после последнего снимка, после подъёма уйдёт снова;
	приёмник отсекает повтор по (ключ, конец окна). *)

	IMPORT ActorV, VG := ActorVGrain, VR := ActorVRemind;

	CONST
		maxPanes* = 32;	(** долей в кольце: окно и запас на ранние события *)

		(** порчи — только для тестов (mutation) *)
		mutLateAccepted* = 0;	(** опоздавшее событие идёт в долю *)
		mutSlideAsTumbling* = 1;	(** окно — одна доля, а не size DIV slide *)
		mutNoOverflow* = 2;	(** доля дальше кольца затирает ждущую *)
		mutFireEarly* = 3;	(** Fire не сверяет конец окна с «сейчас» *)
		mutNoRearm* = 4;	(** Arm не ставит напоминание, если оно уже ставилось *)
		mutEmptyWindows* = 5;	(** пустые окна тоже уходят *)

	TYPE
		Pane = RECORD start, count, sum, min, max: LONGINT END;

		(** Окна ключа: в состоянии виртуального актора. *)
		Windows* = RECORD
			size-, slide-: INTEGER;	(** мс *)
			next-: LONGINT;	(** конец следующего окна к выдаче; 0 — событий ещё не было *)
			done-: LONGINT;	(** конец последнего ушедшего окна; 0 — ни одно не ушло *)
			armed-: LONGINT;	(** конец окна, на который стоит напоминание; 0 — нет *)
			events-, late-, overflow-: LONGINT;	(** событий в окнах; опоздавших; не вошло в кольцо *)
			p: ARRAY maxPanes OF Pane
		END;

		(** Окно: письмо приёмнику. *)
		Result* = RECORD (ActorV.Msg)
			key-, start-, end-: LONGINT;
			count-, sum-, min-, max-: LONGINT
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	PROCEDURE Init* (VAR w: Windows; size, slide: INTEGER);
	(** Пред: slide > 0 — 20; size > 0 и size MOD slide = 0 — 21;
		size DIV slide < maxPanes — 22. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(slide > 0, 20); ASSERT((size > 0) & (size MOD slide = 0), 21); ASSERT(size DIV slide < maxPanes, 22);
		w.size := size; w.slide := slide; w.next := 0; w.done := 0; w.armed := 0;
		w.events := 0; w.late := 0; w.overflow := 0;
		FOR i := 0 TO maxPanes - 1 DO w.p[i].start := -1 END
	END Init;

	PROCEDURE Floor (t: LONGINT; d: INTEGER): LONGINT;
	(* наибольшее кратное d, не больше t *)
		VAR q: LONGINT;
	BEGIN
		q := t DIV d * d;	(* DIV в КП округляет к минус бесконечности *)
		RETURN q
	END Floor;

	PROCEDURE Width (IN w: Windows): INTEGER;
	BEGIN
		IF mutSlideAsTumbling IN mutations THEN RETURN 1 END;
		RETURN w.size DIV w.slide
	END Width;

	PROCEDURE ^ Pending* (IN w: Windows): BOOLEAN;

	PROCEDURE Add* (VAR w: Windows; t, v: LONGINT): BOOLEAN;
	(** Событие времени t со значением v. FALSE — опоздало (все его окна
		ушли) или доля дальше кольца от первой неушедшей (overflow). *)
		VAR ps: LONGINT; i: INTEGER; first: LONGINT;
	BEGIN
		ps := Floor(t, w.slide);
		IF (w.done # 0) & (ps + w.size <= w.done) & ~(mutLateAccepted IN mutations) THEN INC(w.late); RETURN FALSE END;
		IF (w.next = 0) OR ~Pending(w) THEN	(* ждущих долей нет: первое окно с событием кончается его долей *)
			w.next := ps + w.slide; IF w.next <= w.done THEN w.next := w.done + w.slide END
		END;
		first := w.next - w.size;	(* начало самой старой нужной доли *)
		IF (ps >= first + maxPanes * w.slide) & ~(mutNoOverflow IN mutations) THEN INC(w.overflow); RETURN FALSE END;
		i := SHORT(ps DIV w.slide MOD maxPanes);
		IF w.p[i].start # ps THEN
			w.p[i].start := ps; w.p[i].count := 0; w.p[i].sum := 0; w.p[i].min := v; w.p[i].max := v
		END;
		INC(w.p[i].count); INC(w.p[i].sum, v);
		IF v < w.p[i].min THEN w.p[i].min := v END;
		IF v > w.p[i].max THEN w.p[i].max := v END;
		IF (ps + w.slide < w.next) & (ps + w.slide > w.done) THEN w.next := ps + w.slide END;	(* более раннее окно ещё не ушло *)
		INC(w.events);
		RETURN TRUE
	END Add;

	PROCEDURE Pending* (IN w: Windows): BOOLEAN;
	(** Есть доли, окна которых ещё не ушли. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxPanes - 1 DO
			IF (w.p[i].start >= 0) & (w.p[i].start + w.size >= w.next) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Pending;

	PROCEDURE Fire* (VAR w: Windows; key, now: LONGINT; VAR r: Result): BOOLEAN;
	(** Следующее окно с концом <= now (и с данными) в r; FALSE — такого нет.
		Звать в цикле, пока TRUE. *)
		VAR e, s: LONGINT; i, k: INTEGER; any: BOOLEAN;
	BEGIN
		LOOP
			IF (w.next = 0) OR ~Pending(w) THEN RETURN FALSE END;
			e := w.next;
			IF (e > now) & ~(mutFireEarly IN mutations) THEN RETURN FALSE END;
			r.key := key; r.end := e; r.start := e - w.slide * Width(w);
			r.count := 0; r.sum := 0; r.min := 0; r.max := 0; any := FALSE;
			FOR k := 1 TO Width(w) DO
				s := e - k * w.slide; i := SHORT(s DIV w.slide MOD maxPanes);
				IF (w.p[i].start = s) & (w.p[i].count > 0) THEN
					IF ~any OR (w.p[i].min < r.min) THEN r.min := w.p[i].min END;
					IF ~any OR (w.p[i].max > r.max) THEN r.max := w.p[i].max END;
					INC(r.count, w.p[i].count); INC(r.sum, w.p[i].sum); any := TRUE
				END
			END;
			w.next := e + w.slide; w.done := e;	(* доли старше нового первого окна Pending не считает; слот перезапишет Add *)
			IF any OR (mutEmptyWindows IN mutations) THEN RETURN TRUE END
		END
	END Fire;

	PROCEDURE NextEnd* (IN w: Windows): LONGINT;
	(** Конец ближайшего окна к выдаче; 0 — ждать нечего. *)
	BEGIN
		IF (w.next = 0) OR ~Pending(w) THEN RETURN 0 END;
		RETURN w.next
	END NextEnd;

	PROCEDURE Arm* (VAR w: Windows; IN self: VG.Id; no: INTEGER): BOOLEAN;
	(** Напоминание no (ActorVRemind) актору self на конец ближайшего окна,
		если ещё не стоит на него. Звать после Add и после Fire. FALSE —
		Register отказал. *)
		VAR e, d: LONGINT;
	BEGIN
		e := NextEnd(w);
		IF (e = 0) OR (e = w.armed) THEN RETURN TRUE END;
		IF (mutNoRearm IN mutations) & (w.armed # 0) THEN RETURN TRUE END;
		d := e - VR.Now(); IF d < 0 THEN d := 0 END;
		IF ~VR.Register(self, no, d, 0) THEN RETURN FALSE END;
		w.armed := e;
		RETURN TRUE
	END Arm;

	PROCEDURE Due* (VAR w: Windows; IN self: VG.Id; IN sink: VG.Id; no: INTEGER): INTEGER;
	(** Обработка напоминания no: все окна с концом <= «сейчас» — письмами
		Result приёмнику sink, затем Arm. Результат — окон отправлено. *)
		VAR r: Result; n: INTEGER; okt: BOOLEAN;
	BEGIN
		n := 0; IF ~(mutNoRearm IN mutations) THEN w.armed := 0 END;
		WHILE Fire(w, self.key, VR.Now(), r) DO okt := VG.Tell(sink, r); INC(n) END;
		okt := Arm(w, self, no);
		RETURN n
	END Due;

END ActorVWindow.
