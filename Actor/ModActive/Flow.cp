MODULE ActorFlow;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Стадии со спросом между акторами ActorV (как Reactive Streams, GenStage,
	Akka Streams; docs/vactors-plan.md, раздел 5а, П3; ADR 0055).

	Граница между стадиями — актор. Получатель просит письмом Demand(n);
	отправитель шлёт элемент, только пока у получателя есть кредит, и после
	каждого элемента кредит получателя уменьшается на 1. Так ящик
	получателя не растёт больше выданного им кредита, а отправитель не
	ждёт (кредита нет — Emit возвращает FALSE, элемент остаётся у него).

	Записи-помощники в состоянии актора:
	- Out — выход стадии: подписчики (кто прислал Demand) и их кредиты.
	  Emit шлёт элемент всем подписчикам (broadcast); можно, только если
	  кредит есть у каждого (Credit — наименьший). Finish — письмо Complete
	  всем.
	- In — вход стадии: до maxUps источников (слияние), у каждого — сколько
	  элементов запрошено и ещё не пришло. Connect — первый Demand, Got —
	  элемент пришёл, Refill — запросить ещё, но не больше room и batch.

	Слияние без границы. Звенья без асинхронной границы живут в одном
	акторе цепочкой ActorRx (ADR 0054): письмо между ними не нужно; стадия-
	актор — только там, где нужна граница (другой актор, другая нить, другой
	узел).

	Элементы — письма пользователя; Demand и Complete — письма модуля. *)

	IMPORT ActorV;

	CONST
		maxSubs* = 8;
		maxUps* = 8;

		(** порчи — только для тестов (mutation) *)
		mutNoCredit* = 0;	(** Emit шлёт и без кредита *)
		mutBroadcastMax* = 1;	(** кредит broadcast — наибольший, а не наименьший *)
		mutNoRefill* = 2;	(** Refill не просит *)
		mutMergeFirstDone* = 3;	(** слияние кончается с первым источником *)
		mutDoubleDemand* = 4;	(** Refill не вычитает запрошенное *)
		mutNoComplete* = 5;	(** Finish не шлёт Complete *)

	TYPE
		(** Спрос: получатель from просит ещё n элементов. *)
		Demand* = RECORD (ActorV.Msg) from-: ActorV.Ref; n-, pad: INTEGER END;

		(** Конец потока от источника from. *)
		Complete* = RECORD (ActorV.Msg) from-: ActorV.Ref END;

		SubRec = RECORD r: ActorV.Ref; credit: LONGINT END;
		UpRec = RECORD r: ActorV.Ref; asked: INTEGER; done: BOOLEAN END;

		Out* = RECORD
			n-: INTEGER;	(** подписчиков *)
			sent-, refused-: LONGINT;	(** элементов отправлено (на подписчика); Emit без кредита *)
			finished-: BOOLEAN;
			subs: ARRAY maxSubs OF SubRec
		END;

		In* = RECORD
			n-, batch-: INTEGER;	(** источников; наибольший запрос за раз *)
			got-, asked-, foreign-: LONGINT;	(** элементов пришло; запрошено всего; письмо не от источника *)
			ups: ARRAY maxUps OF UpRec
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- выход --------------------------------------------------------------------------- *)

	PROCEDURE OnDemand* (VAR o: Out; IN d: Demand): BOOLEAN;
	(** Спрос пришёл: кредит отправителя растёт на d.n; новый отправитель —
		новый подписчик. FALSE — мест нет. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < o.n) & ~ActorV.Same(o.subs[i].r, d.from) DO INC(i) END;
		IF i = o.n THEN
			IF o.n = maxSubs THEN RETURN FALSE END;
			o.subs[i].r := d.from; o.subs[i].credit := 0; INC(o.n)
		END;
		o.subs[i].credit := o.subs[i].credit + d.n;
		RETURN TRUE
	END OnDemand;

	PROCEDURE Credit* (IN o: Out): LONGINT;
	(** Сколько элементов можно отправить сейчас: наименьший кредит
		подписчиков (broadcast); подписчиков нет — 0. *)
		VAR i: INTEGER; c: LONGINT;
	BEGIN
		IF o.n = 0 THEN RETURN 0 END;
		c := o.subs[0].credit;
		FOR i := 1 TO o.n - 1 DO
			IF mutBroadcastMax IN mutations THEN c := MAX(c, o.subs[i].credit) ELSE c := MIN(c, o.subs[i].credit) END
		END;
		RETURN c
	END Credit;

	PROCEDURE Emit* (VAR o: Out; IN x: ActorV.Msg): BOOLEAN;
	(** Элемент всем подписчикам. Пред: зовётся из Receive стадии (отправитель
		письма — она). Пост: FALSE — кредита нет (refused), ничего не ушло. *)
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		IF (Credit(o) <= 0) & ~(mutNoCredit IN mutations) THEN INC(o.refused); RETURN FALSE END;
		FOR i := 0 TO o.n - 1 DO
			IF o.subs[i].credit > 0 THEN DEC(o.subs[i].credit) END;
			ok := ActorV.Tell(o.subs[i].r, x)
		END;
		INC(o.sent);
		RETURN TRUE
	END Emit;

	PROCEDURE Finish* (VAR o: Out; IN self: ActorV.Ref);
	(** Конец потока: Complete всем подписчикам. *)
		VAR i: INTEGER; c: Complete; ok: BOOLEAN;
	BEGIN
		o.finished := TRUE;
		IF mutNoComplete IN mutations THEN RETURN END;
		c.from := self;
		FOR i := 0 TO o.n - 1 DO ok := ActorV.Tell(o.subs[i].r, c) END
	END Finish;

	PROCEDURE Subscriber* (IN o: Out; i: INTEGER; OUT r: ActorV.Ref; OUT credit: LONGINT);
	BEGIN
		r := o.subs[i].r; credit := o.subs[i].credit
	END Subscriber;

	(* --- вход ---------------------------------------------------------------------------- *)

	PROCEDURE Ask (VAR i: In; k: INTEGER; IN self: ActorV.Ref; n: INTEGER);
		VAR d: Demand; ok: BOOLEAN;
	BEGIN
		IF n <= 0 THEN RETURN END;
		d.from := self; d.n := n;
		IF ActorV.Tell(i.ups[k].r, d) THEN INC(i.ups[k].asked, n); INC(i.asked, n) END
	END Ask;

	PROCEDURE Connect* (VAR i: In; IN self, up: ActorV.Ref; batch: INTEGER): BOOLEAN;
	(** Источник up: первый Demand(batch). Несколько Connect — слияние.
		Пред: batch > 0 — 20. FALSE — мест нет. *)
		VAR k: INTEGER;
	BEGIN
		ASSERT(batch > 0, 20);
		IF i.n = maxUps THEN RETURN FALSE END;
		k := i.n; INC(i.n);
		i.ups[k].r := up; i.ups[k].asked := 0; i.ups[k].done := FALSE; i.batch := batch;
		Ask(i, k, self, batch);
		RETURN TRUE
	END Connect;

	PROCEDURE Find (IN i: In; IN r: ActorV.Ref): INTEGER;
		VAR k: INTEGER;
	BEGIN
		k := 0; WHILE (k < i.n) & ~ActorV.Same(i.ups[k].r, r) DO INC(k) END;
		RETURN k
	END Find;

	PROCEDURE Got* (VAR i: In; IN m: ActorV.Msg): BOOLEAN;
	(** Элемент m пришёл (зовётся в Receive): запрошенное у его отправителя
		уменьшается. FALSE — отправитель не источник этого входа (foreign). *)
		VAR k: INTEGER; r: ActorV.Ref;
	BEGIN
		ActorV.Sender(m, r); k := Find(i, r);
		IF k = i.n THEN INC(i.foreign); RETURN FALSE END;
		IF i.ups[k].asked > 0 THEN DEC(i.ups[k].asked) END;
		INC(i.got);
		RETURN TRUE
	END Got;

	PROCEDURE Refill* (VAR i: In; IN self: ActorV.Ref; room: LONGINT);
	(** Просит у каждого живого источника до batch запрошенных-и-не-пришедших,
		но всего не больше room (место у стадии). Просьба идёт, когда
		запрошенное упало до половины batch: письма спроса — пачками. *)
		VAR k, want, have: INTEGER;
	BEGIN
		IF mutNoRefill IN mutations THEN RETURN END;
		have := 0; FOR k := 0 TO i.n - 1 DO INC(have, i.ups[k].asked) END;
		FOR k := 0 TO i.n - 1 DO
			IF ~i.ups[k].done & ((i.ups[k].asked <= i.batch DIV 2) OR (mutDoubleDemand IN mutations)) THEN
				want := i.batch - i.ups[k].asked;
				IF mutDoubleDemand IN mutations THEN want := i.batch END;
				IF room - have < want THEN want := SHORT(MAX(0, room - have)) END;
				IF want > 0 THEN Ask(i, k, self, want); INC(have, want) END
			END
		END
	END Refill;

	PROCEDURE OnComplete* (VAR i: In; IN c: Complete): BOOLEAN;
	(** Источник кончился. TRUE — кончились все источники входа. *)
		VAR k: INTEGER; all: BOOLEAN;
	BEGIN
		k := Find(i, c.from);
		IF k < i.n THEN i.ups[k].done := TRUE; i.ups[k].asked := 0 END;
		IF mutMergeFirstDone IN mutations THEN RETURN TRUE END;
		all := TRUE; FOR k := 0 TO i.n - 1 DO IF ~i.ups[k].done THEN all := FALSE END END;
		RETURN all
	END OnComplete;

	PROCEDURE Pending* (IN i: In): INTEGER;
	(** Запрошено и ещё не пришло, всего. *)
		VAR k, n: INTEGER;
	BEGIN
		n := 0; FOR k := 0 TO i.n - 1 DO INC(n, i.ups[k].asked) END;
		RETURN n
	END Pending;

END ActorFlow.
