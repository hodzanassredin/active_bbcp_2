MODULE Obx_devCluster;
(** Тесты счёта и координатора ObxCluster.

	Без сети: границы Fits; окно номеров счёта — место номера (Place),
	снимок и восстановление окна, границы и остатка, повтор уже
	применённой операции, поток в двадцать окон с повторами.

	С сетью в памяти (ObxCluster.Run): поток в 2000 переводов — 6000
	номеров операций при окне 128 — с потерей первого ответа каждого
	списания, пассивацией счетов и падением узла. Каждый шаг исполнен
	один раз, остатки сходятся с итогами переводов, повтор первого шага
	каждого перевода после конца работы денег не двигает. Порча
	mutNoWindow обязана ломать и поток счёта, и прогон. Кластер в
	процессах проверяет сценарий obxcluster. *)

	IMPORT UnitAssert, ActorCore, ObxCluster;

	CONST long = 2000;	(* переводов в длинном прогоне: 6000 номеров операций, 47 окон *)

	PROCEDURE NewMoved (op: LONGINT; sum: INTEGER; ok: BOOLEAN): ObxCluster.Moved;
		VAR e: ObxCluster.Moved;
	BEGIN
		NEW(e); e.op := op; e.sum := sum; e.ok := ok; e.low := 0; RETURN e
	END NewMoved;

	PROCEDURE MovedAt (op, low: LONGINT; sum: INTEGER; ok: BOOLEAN): ObxCluster.Moved;
		VAR e: ObxCluster.Moved;
	BEGIN
		e := NewMoved(op, sum, ok); e.low := low; RETURN e
	END MovedAt;

	PROCEDURE TestFits*;
	(** Границы допуска входят: списание до нуля и зачисление ровно до
		предела проходят, на единицу дальше — нет; возврат проходит всегда. *)
	BEGIN
		UnitAssert.True(ObxCluster.Fits(1000, 0, -1000), "debit to zero fits");
		UnitAssert.True(~ObxCluster.Fits(1000, 0, -1001), "debit below zero");
		UnitAssert.True(ObxCluster.Fits(0, 0, 0), "zero debit fits");
		UnitAssert.True(ObxCluster.Fits(1000, 1, 300), "credit to limit fits");
		UnitAssert.True(~ObxCluster.Fits(1000, 1, 301), "credit above limit");
		UnitAssert.True(ObxCluster.Fits(0, 2, 500), "refund fits below zero");
		UnitAssert.True(ObxCluster.Fits(1300, 2, 500), "refund fits above limit")
	END TestFits;

	PROCEDURE TestAccountRestore*;
	(** Снимок восстанавливает остаток, границу, номера и итоги операций;
		повтор восстановленного номера узнаётся и события не требует. *)
		VAR x: ActorCore.Actor; a, b: ObxCluster.Account; i: INTEGER;
	BEGIN
		x := ObxCluster.NewAccount(); a := x(ObxCluster.Account);
		a.Apply(MovedAt(30, 30, -100, TRUE));
		a.Apply(MovedAt(31, 30, 50, FALSE));
		a.Apply(MovedAt(32, 30, 30, TRUE));
		UnitAssert.EqualInt(ObxCluster.initial - 70, a.balance, "apply balance");
		UnitAssert.EqualInt(3, a.n, "apply count");
		UnitAssert.True(a.low = 30, "apply low");
		x := ObxCluster.NewAccount(); b := x(ObxCluster.Account);
		b.Restore(a.Snapshot());
		UnitAssert.EqualInt(a.balance, b.balance, "restore balance");
		UnitAssert.EqualInt(a.n, b.n, "restore count");
		UnitAssert.True(b.low = 30, "restore low");
		FOR i := 0 TO LEN(a.ops) - 1 DO
			UnitAssert.True(a.ops[i] = b.ops[i], "restore op number");
			UnitAssert.True(a.oks[i] = b.oks[i], "restore op result")
		END;
		UnitAssert.EqualInt(ObxCluster.seen, b.Place(30, 0), "restored number is known");
		UnitAssert.EqualInt(ObxCluster.seen, b.Place(31, 0), "restored rejected number is known");
		UnitAssert.EqualInt(ObxCluster.stale, b.Place(29, 0), "number below the restored bound");
		UnitAssert.EqualInt(ObxCluster.fresh, b.Place(33, 0), "new number in the window");
		b.Apply(NewMoved(30, -100, TRUE));	(* событие с уже записанным номером — порча *)
		UnitAssert.EqualInt(1, b.dups, "repeat counted")
	END TestAccountRestore;

	PROCEDURE TestAccountWindow*;
	(** Окно: записанный номер — seen, ниже границы и не записанный —
		stale, выше окна — early, остальные — fresh. Граница не убывает; место номера, ушедшего
		под границу, занимает новый номер. *)
		VAR x: ActorCore.Actor; a: ObxCluster.Account; i, cap: INTEGER;
	BEGIN
		x := ObxCluster.NewAccount(); a := x(ObxCluster.Account);
		cap := ObxCluster.maxOps;
		UnitAssert.EqualInt(ObxCluster.fresh, a.Place(0, 0), "empty account: fresh");
		UnitAssert.EqualInt(ObxCluster.stale, a.Place(5, 10), "unknown number below the bound of the letter");
		UnitAssert.EqualInt(ObxCluster.fresh, a.Place(cap - 1, 0), "last number of the window");
		UnitAssert.EqualInt(ObxCluster.early, a.Place(cap, 0), "first number above the window");
		FOR i := 0 TO cap - 1 DO a.Apply(NewMoved(i, 1, FALSE)) END;
		UnitAssert.EqualInt(cap, a.n, "window filled");
		UnitAssert.EqualInt(0, a.dups, "window filled without repeats");
		FOR i := 0 TO cap - 1 DO UnitAssert.EqualInt(ObxCluster.seen, a.Place(i, 0), "stored number") END;
		(* граница из письма сдвигает окно, состояние счёта не трогая *)
		UnitAssert.EqualInt(ObxCluster.seen, a.Place(9, 10), "below the bound but still remembered");
		UnitAssert.EqualInt(ObxCluster.seen, a.Place(10, 10), "the bound itself is in the window");
		UnitAssert.EqualInt(ObxCluster.fresh, a.Place(cap + 9, 10), "the window moved up");
		UnitAssert.EqualInt(ObxCluster.early, a.Place(cap + 10, 10), "above the moved window");
		UnitAssert.True(a.low = 0, "Place keeps the bound");
		a.Apply(MovedAt(cap + 9, 10, -5, TRUE));	(* занимает место номера 9 *)
		UnitAssert.True(a.low = 10, "event raises the bound");
		UnitAssert.EqualInt(0, a.dups, "moved window: no repeat");
		UnitAssert.EqualInt(ObxCluster.stale, a.Place(9, 0), "old number of the slot is stale");
		UnitAssert.EqualInt(ObxCluster.seen, a.Place(cap + 9, 0), "new number of the slot");
		UnitAssert.EqualInt(ObxCluster.stale, a.Place(9, 5), "a smaller bound does not lower the window");
		a.Apply(MovedAt(cap + 9, 10, -5, TRUE));	(* событие с записанным номером *)
		UnitAssert.EqualInt(1, a.dups, "repeat event counted");
		a.Apply(MovedAt(3, 10, -5, TRUE));	(* событие ниже границы *)
		UnitAssert.EqualInt(2, a.dups, "event below the bound counted");
		a.Apply(MovedAt(3 * cap, 10, -5, TRUE));	(* событие выше окна *)
		UnitAssert.EqualInt(3, a.dups, "event above the window counted")
	END TestAccountWindow;

	PROCEDURE Stream (mut: SET; OUT balance, expect, applied, repeats, stale: INTEGER);
	(* Поток в двадцать окон по одному счёту, как его ведёт клиент: номер
	   op приходит с границей op - op MOD 3 - 3 * back, каждый номер
	   повторяется сразу, а потом ещё раз — когда граница ушла на два окна. *)
		CONST total = 20 * ObxCluster.maxOps; back = 5;
		VAR x: ActorCore.Actor; a: ObxCluster.Account; op, low, old: LONGINT; sum: INTEGER;
	BEGIN
		ObxCluster.mutations := mut;
		x := ObxCluster.NewAccount(); a := x(ObxCluster.Account);
		expect := ObxCluster.initial; applied := 0; repeats := 0; stale := 0;
		FOR op := 0 TO total - 1 DO
			low := op - op MOD 3 - 3 * back; IF low < 0 THEN low := 0 END;
			sum := SHORT(op MOD 7) - 3;
			IF a.Place(op, low) = ObxCluster.fresh THEN
				a.Apply(MovedAt(op, low, sum, TRUE)); INC(expect, sum); INC(applied)
			END;
			IF a.Place(op, low) = ObxCluster.seen THEN INC(repeats)	(* немедленный повтор узнан *)
			ELSE a.Apply(MovedAt(op, low, sum, TRUE))
			END;
			old := op - 2 * ObxCluster.maxOps;
			IF old >= 0 THEN	(* запоздавший повтор давно решённой операции, граница в письме — ноль *)
				IF a.Place(old, 0) = ObxCluster.stale THEN INC(stale)
				ELSE a.Apply(MovedAt(old, 0, SHORT(old MOD 7) - 3, TRUE))
				END
			END
		END;
		balance := a.balance + 1000000 * a.dups;	(* порча видна и в остатке, и в счётчике *)
		ObxCluster.mutations := {}
	END Stream;

	PROCEDURE TestAccountStream*;
	(** 2560 операций при окне 128: каждая исполнена один раз, немедленный
		повтор узнан, повтор двумя окнами позже отклонён как stale. *)
		CONST total = 20 * ObxCluster.maxOps;
		VAR balance, expect, applied, repeats, stale: INTEGER;
	BEGIN
		Stream({}, balance, expect, applied, repeats, stale);
		UnitAssert.EqualInt(total, applied, "every operation applied");
		UnitAssert.EqualInt(total, repeats, "every immediate repeat recognised");
		UnitAssert.EqualInt(total - 2 * ObxCluster.maxOps, stale, "every late repeat is stale");
		UnitAssert.EqualInt(expect, balance, "money moved once per operation")
	END TestAccountStream;

	PROCEDURE TestMutStreamNoWindow*;
	(** Порча: счёт не смотрит на границу — запоздавший повтор исполняется второй раз. *)
		VAR balance, expect, applied, repeats, stale: INTEGER;
	BEGIN
		Stream({ObxCluster.mutNoWindow}, balance, expect, applied, repeats, stale);
		UnitAssert.True(balance # expect, "порча mutNoWindow не поймана")
	END TestMutStreamNoWindow;

	PROCEDURE LongRun (mut: SET): ObxCluster.Report;
	(* 2000 переводов по сети в памяти: первый ответ каждого списания
	   теряется, счета пассивируются, узел падает после 500 переводов. *)
	BEGIN
		ObxCluster.mutations := mut;
		ObxCluster.SetRetry(0); ObxCluster.SetDropStep(0);
		ObxCluster.Run(long, 2, FALSE);
		ObxCluster.SetDropStep(-1); ObxCluster.mutations := {};
		RETURN ObxCluster.lastReport
	END LongRun;

	PROCEDURE TestLongStream*;
	(** Поток в 6000 номеров операций при окне 128, с повторами: деньги
		каждого шага двигаются один раз. *)
		VAR r: ObxCluster.Report;
	BEGIN
		r := LongRun({});
		UnitAssert.True(r # NIL, "the run got stuck: no report");
		IF r = NIL THEN RETURN END;
		UnitAssert.EqualInt(long, r.total, "transfers");
		UnitAssert.EqualInt(long, r.done + r.failed + r.refunded, "every transfer finished");
		UnitAssert.True(r.done >= long DIV 10, "too few completed transfers to check money");
		(* счета засыпали и поднимались из снимка: подъёмов больше, чем координаторов и счетов *)
		UnitAssert.True(ObxCluster.lastActivations > long + 10 * ObxCluster.accounts, "accounts were not passivated");
		UnitAssert.EqualInt(ObxCluster.accounts * ObxCluster.initial, r.sum, "money conserved");
		UnitAssert.True(r.conserved, "balances match the outcomes of the transfers");
		UnitAssert.EqualInt(r.expect, r.applied, "every step applied once");
		UnitAssert.EqualInt(0, r.dups, "no event outside the window");
		UnitAssert.True(r.losses >= long, "the first answer of every debit was lost");
		UnitAssert.True(r.retries >= long, "every debit was repeated");
		UnitAssert.EqualInt(0, r.verifyBad, "a repeat gave another outcome");
		UnitAssert.EqualInt(long, r.verified + r.stale, "every transfer verified by a repeat");
		UnitAssert.True(r.stale >= long - ObxCluster.accounts * ObxCluster.maxOps, "old transfers must be forgotten");
		UnitAssert.True(r.verified >= 1, "recent transfers must answer from the window");
		UnitAssert.True(r.good, "report is good")
	END TestLongStream;

	PROCEDURE TestMutLongNoWindow*;
	(** Порча: без границы повтор старого шага исполняется второй раз —
		остатки не сходятся. *)
		VAR r: ObxCluster.Report;
	BEGIN
		r := LongRun({ObxCluster.mutNoWindow});
		UnitAssert.True(r # NIL, "the run got stuck: no report");
		IF r = NIL THEN RETURN END;
		UnitAssert.True(~r.good, "порча mutNoWindow не поймана");
		UnitAssert.True(~r.conserved OR (r.applied # r.expect), "повтор старого шага не двинул деньги")
	END TestMutLongNoWindow;

	PROCEDURE TestCoordRestore*;
	(** Снимок координатора сохраняет шаг: номер, счета, сумму и состояние. *)
		VAR x: ActorCore.Actor; k, q: ObxCluster.Coord; e: ObxCluster.Step;
	BEGIN
		x := ObxCluster.NewCoord(); k := x(ObxCluster.Coord);
		NEW(e); e.id := 7; e.from := 1; e.to := 2; e.sum := 100;
		e.state := ObxCluster.withdrawn;
		k.Apply(e);
		UnitAssert.True(k.started, "coord started");
		UnitAssert.EqualInt(ObxCluster.withdrawn, k.state, "coord state");
		x := ObxCluster.NewCoord(); q := x(ObxCluster.Coord);
		q.Restore(k.Snapshot());
		UnitAssert.True(q.started, "restore started");
		UnitAssert.EqualInt(7, q.id, "restore id");
		UnitAssert.EqualInt(1, q.from, "restore from");
		UnitAssert.EqualInt(2, q.to, "restore to");
		UnitAssert.EqualInt(100, q.sum, "restore sum");
		UnitAssert.EqualInt(ObxCluster.withdrawn, q.state, "restore state")
	END TestCoordRestore;

END Obx_devCluster.
