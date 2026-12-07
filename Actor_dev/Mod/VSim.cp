MODULE Actor_devVSim;
(** Тесты шагового исполнителя ActorVSim (ADR 0105): шаг — одно письмо, пустая очередь, след прогона и зерно:
	один путь — один след, другое зерно или другой порядок — другой след; генератор одинаков на i386 и amd64.
	Модельное время и сеть (ADR 0125): задержка, потеря, дубль, перестановка, разрыв и разделение; воспроизведение
	прогона и провала по зерну. Порча ActorVSim.mutations — из среды SIM_MUT (0 — нет разрыва, 1 — доставка по
	постановке, 2 — потери нет, 3 — часы таймеров ActorV не ведутся). Таймеры ActorV (After, Request, перезапуск после
	задержки) под Begin идут по модельному времени (ADR 0130). *)

	IMPORT Os, ActorV, Sim := ActorVSim, UnitAssert;

	CONST ring = 4;

	TYPE
		Tok = RECORD (ActorV.Msg) hops: INTEGER END;
		(* письмо по модельной сети: номер, остаток прыжков, откуда пришло *)
		Pkt = RECORD (ActorV.Msg) seq, hops, at: INTEGER END;
		(* Ask — запросить refs[to] с тайм-аутом ms; Beat — письмо-такт: считает и заводит следующее через ms *)
		Ask = RECORD (ActorV.Msg) to, ms: INTEGER END;
		Beat = RECORD (ActorV.Msg) ms: INTEGER END;
		Node = RECORD (ActorV.State) n, last, inv, timeouts, beats, lastId: INTEGER END;	(* inv — письма, пришедшие позже большего номера *)
		Get = RECORD (ActorV.Visitor) n, inv, timeouts, beats, lastId: INTEGER END;

	VAR
		node: ActorV.Kind; sample: Node;
		refs: ARRAY ring OF ActorV.Ref;

	PROCEDURE (VAR s: Node) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Tok; p: Pkt; ok: BOOLEAN; none: ActorV.Ref; nxt, id: INTEGER; b: Beat;
	BEGIN
		WITH m: Tok DO
			INC(s.n);
			IF m.hops > 0 THEN t.hops := m.hops - 1; ok := ActorV.Tell(refs[Sim.Rand(ring)], t) END
		| m: Ask DO
			t.hops := 0; ok := ActorV.Request(refs[m.to], t, m.ms, id)
		| m: ActorV.Timeout DO INC(s.timeouts)
		| m: Beat DO
			INC(s.beats); b.ms := m.ms; ok := ActorV.After(self, m.ms, b, id); s.lastId := id
		| m: Pkt DO
			INC(s.n);
			IF m.seq < s.last THEN INC(s.inv) END;
			s.last := m.seq;
			IF m.hops > 0 THEN
				ActorV.Clear(none); nxt := Sim.Rand(ring);
				p.seq := m.seq; p.hops := m.hops - 1; p.at := nxt;
				ok := Sim.Send(m.at, nxt, refs[nxt], p, none)
			END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.n := s(Node).n; v.inv := s(Node).inv; v.timeouts := s(Node).timeouts; v.beats := s(Node).beats; v.lastId := s(Node).lastId
	END Do;

	PROCEDURE Inv (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.inv
	END Inv;

	PROCEDURE Timeouts (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.timeouts
	END Timeouts;

	PROCEDURE Beats (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.beats
	END Beats;

	PROCEDURE BeatId (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.lastId
	END BeatId;

	PROCEDURE N (IN r: ActorV.Ref): INTEGER;
		VAR g: Get; ok: BOOLEAN;
	BEGIN
		ok := ActorV.With(r, g); RETURN g.n
	END N;

	PROCEDURE Total (): INTEGER;
		VAR i, t: INTEGER;
	BEGIN
		t := 0; FOR i := 0 TO ring - 1 DO INC(t, N(refs[i])) END; RETURN t
	END Total;

	PROCEDURE Setup*;
		VAR res, i: INTEGER; none: ActorV.Ref; ok: BOOLEAN; n: INTEGER; mut: LONGINT;
	BEGIN
		mut := Os.hook.EnvInt("SIM_MUT");
		IF mut >= 0 THEN Sim.mutations := {SHORT(mut)} ELSE Sim.mutations := {} END;
		n := ActorV.Run(-1);
		IF node = NIL THEN ActorV.RegisterKind(sample, node, res); ASSERT(res = ActorV.ok, 100) END;
		ActorV.Clear(none);
		FOR i := 0 TO ring - 1 DO ok := ActorV.Spawn(node, none, refs[i]) END;
		n := ActorV.Run(-1)
	END Setup;

	PROCEDURE Teardown*;
		VAR i, n: INTEGER; ok: BOOLEAN;
	BEGIN
		Sim.Uninstall; Sim.mutations := {};
		ActorV.SetRootBackoff(0, 0, 1, 0);
		FOR i := 0 TO ring - 1 DO ok := ActorV.Stop(refs[i]) END;
		n := ActorV.Run(-1)
	END Teardown;

	PROCEDURE Run (seed: LONGINT; hops: INTEGER; OUT steps, trace: LONGINT);
	(* Пост: жетон hops прыжков по кольцу, выбор следующего — по зерну; все шаги выполнены. *)
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Seed(seed); Sim.Install;
		t.hops := hops; ok := ActorV.Tell(refs[0], t);
		i := 0; WHILE Sim.Step() & (i < 100000) DO INC(i) END;
		steps := Sim.steps; trace := Sim.trace;
		Sim.Uninstall
	END Run;

	PROCEDURE TestStepIsOneLetter*;
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Install;
		t.hops := 0;
		FOR i := 1 TO 3 DO ok := ActorV.Tell(refs[0], t) END;
		UnitAssert.True(~Sim.Idle(), "письма ждут");
		UnitAssert.EqualInt(0, N(refs[0]), "пока не шагали — ничего");
		UnitAssert.True(Sim.Step(), "шаг 1");
		UnitAssert.EqualInt(1, N(refs[0]), "одно письмо за шаг");
		UnitAssert.True(Sim.Step(), "шаг 2");
		UnitAssert.EqualInt(2, N(refs[0]), "два письма");
		UnitAssert.True(Sim.Drain(10), "Drain добрал остаток");
		UnitAssert.EqualInt(3, N(refs[0]), "три письма");
		UnitAssert.True(Sim.Idle() & ~Sim.Step(), "очередь пуста: шага нет")
	END TestStepIsOneLetter;

	PROCEDURE TestDrainLimit*;
		VAR t: Tok; ok: BOOLEAN; i: INTEGER;
	BEGIN
		Sim.Install; t.hops := 0;
		FOR i := 1 TO 5 DO ok := ActorV.Tell(refs[1], t) END;
		UnitAssert.True(~Sim.Drain(2), "после двух шагов работа осталась");
		UnitAssert.EqualInt(2, N(refs[1]), "ровно два письма");
		UnitAssert.True(Sim.Drain(100), "остаток")
	END TestDrainLimit;

	PROCEDURE TestSameSeedSameTrace*;
		VAR s1, s2, t1, t2, s3, t3: LONGINT;
	BEGIN
		Run(7, 200, s1, t1);
		UnitAssert.EqualInt(201, SHORT(Total()), "все прыжки выполнены");
		Run(7, 200, s2, t2);
		UnitAssert.True(t1 # 0, "след не пуст");
		UnitAssert.True(t1 = t2, "то же зерно — тот же след");
		UnitAssert.True(s1 = s2, "то же число шагов");
		Run(8, 200, s3, t3);
		UnitAssert.True(t1 # t3, "другое зерно — другой путь")
	END TestSameSeedSameTrace;

	PROCEDURE TestTraceSeesOrder*;
		VAR t: Tok; ok: BOOLEAN; a, b: LONGINT;
	BEGIN
		t.hops := 0;
		Sim.Install;
		ok := ActorV.Tell(refs[0], t); ok := ActorV.Tell(refs[1], t);
		UnitAssert.True(Sim.Drain(10), "прогон 1"); a := Sim.trace; Sim.Uninstall;
		Sim.Install;
		ok := ActorV.Tell(refs[1], t); ok := ActorV.Tell(refs[0], t);
		UnitAssert.True(Sim.Drain(10), "прогон 2"); b := Sim.trace;
		UnitAssert.True(a # b, "порядок разбора виден в следе")
	END TestTraceSeesOrder;

	PROCEDURE TestRandSequence*;
	(* Значения посчитаны независимо: 31-битный LCG, зерно 1. *)
	BEGIN
		Sim.Seed(1);
		UnitAssert.EqualInt(38, Sim.Rand(100), "1");
		UnitAssert.EqualInt(58, Sim.Rand(100), "2");
		UnitAssert.EqualInt(13, Sim.Rand(100), "3");
		UnitAssert.EqualInt(15, Sim.Rand(100), "4");
		UnitAssert.EqualInt(51, Sim.Rand(100), "5");
		UnitAssert.EqualInt(27, Sim.Rand(100), "6")
	END TestRandSequence;

	PROCEDURE TestUninstallStopsCounting*;
		VAR t: Tok; ok: BOOLEAN; n, s0: LONGINT; r: INTEGER;
	BEGIN
		Sim.Install; t.hops := 0;
		ok := ActorV.Tell(refs[2], t); UnitAssert.True(Sim.Drain(10), "шаги");
		s0 := Sim.steps; UnitAssert.True(s0 > 0, "шаги считались");
		Sim.Uninstall;
		ok := ActorV.Tell(refs[2], t); r := ActorV.Run(-1);
		UnitAssert.True(s0 = Sim.steps, "после Uninstall письма не считаются");
		UnitAssert.True(~Sim.Installed(), "снят")
	END TestUninstallStopsCounting;

	(* --- модельное время и сеть (ADR 0125) ------------------------------------------------------- *)

	PROCEDURE Send (src, dst, seq, hops: INTEGER): BOOLEAN;
		VAR p: Pkt; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none); p.seq := seq; p.hops := hops; p.at := dst;
		RETURN Sim.Send(src, dst, refs[dst], p, none)
	END Send;

	PROCEDURE TestNetDelayIsModelTime*;
		VAR n0: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(5, 5, 0, 0); n0 := N(refs[1]);
		UnitAssert.True(Send(0, 1, 0, 0), "письмо принято");
		UnitAssert.True(Sim.Drain(10), "акторам разбирать нечего");
		UnitAssert.EqualInt(n0, N(refs[1]), "письмо в пути: модельное время не ушло");
		UnitAssert.EqualInt(1, Sim.Pending(), "в пуле одно письмо");
		Sim.Advance(4);
		UnitAssert.True(Sim.Drain(10), "ещё рано");
		UnitAssert.EqualInt(n0, N(refs[1]), "за 4 условных мс письмо не дошло");
		Sim.Advance(1);
		UnitAssert.True(Sim.Drain(10), "после срока");
		UnitAssert.EqualInt(n0 + 1, N(refs[1]), "на 5-й мс письмо дошло");
		UnitAssert.True(Sim.Now() = 5, "модельное время 5");
		UnitAssert.EqualInt(0, Sim.Pending(), "пул пуст")
	END TestNetDelayIsModelTime;

	PROCEDURE TestSettleJumpsTime*;
		VAR n0: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(10, 10, 0, 0); n0 := N(refs[2]);
		UnitAssert.True(Send(0, 2, 0, 0), "письмо");
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n0 + 1, N(refs[2]), "письмо дошло без Advance");
		UnitAssert.True(Sim.Now() = 10, "время скакнуло к сроку письма")
	END TestSettleJumpsTime;

	PROCEDURE TestRunToStopsAtTime*;
		VAR n0: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(10, 10, 0, 0); n0 := N(refs[1]);
		UnitAssert.True(Send(0, 1, 0, 0), "письмо");
		UnitAssert.True(Sim.RunTo(5, 10), "до 5");
		UnitAssert.True(Sim.Now() = 5, "время 5");
		UnitAssert.EqualInt(n0, N(refs[1]), "письмо ещё в пути");
		UnitAssert.EqualInt(1, Sim.Pending(), "в пуле");
		UnitAssert.True(Sim.RunTo(10, 10), "до 10");
		UnitAssert.EqualInt(n0 + 1, N(refs[1]), "дошло к сроку")
	END TestRunToStopsAtTime;

	PROCEDURE TestTimerSurvivesLossyNet*;
		VAR n0: INTEGER; p: Pkt; none: ActorV.Ref;
	BEGIN
		Sim.Begin(1); Sim.SetNet(0, 0, 100, 0); n0 := N(refs[3]);
		ActorV.Clear(none); p.seq := 0; p.hops := 0; p.at := 3;
		UnitAssert.True(Sim.After(30, refs[3], p, none), "таймер");
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n0 + 1, N(refs[3]), "таймер сеть не теряет");
		UnitAssert.True(Sim.Now() = 30, "в срок: 30 условных мс")
	END TestTimerSurvivesLossyNet;

	PROCEDURE TestLossAll*;
		VAR i, n0: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(0, 0, 100, 0); n0 := N(refs[1]);
		FOR i := 1 TO 20 DO UnitAssert.True(Send(0, 1, i, 0), "принято") END;
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n0, N(refs[1]), "ничего не дошло");
		UnitAssert.True((Sim.sent = 20) & (Sim.dropped = 20) & (Sim.delivered = 0), "счётчики: отправлено 20, потеряно 20")
	END TestLossAll;

	PROCEDURE LossRun (seed: LONGINT): INTEGER;
		VAR i: INTEGER;
	BEGIN
		Sim.Begin(seed); Sim.SetNet(0, 0, 50, 0);
		FOR i := 1 TO 40 DO IF Send(0, 1, i, 0) THEN END END;
		IF Sim.Settle(1000) THEN END;
		RETURN SHORT(Sim.dropped)
	END LossRun;

	PROCEDURE TestLossFollowsSeed*;
		VAR a, b, c: INTEGER;
	BEGIN
		a := LossRun(3); b := LossRun(3); c := LossRun(4);
		UnitAssert.EqualInt(a, b, "то же зерно — те же потери");
		UnitAssert.True((a > 8) & (a < 32), "около половины из 40");
		UnitAssert.True(Sim.delivered + Sim.dropped = 40, "каждое письмо доставлено или потеряно");
		UnitAssert.True(a # c, "другое зерно — другие потери")
	END TestLossFollowsSeed;

	PROCEDURE TestDuplicates*;
		VAR i, n0: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(1, 1, 0, 100); n0 := N(refs[1]);
		FOR i := 1 TO 5 DO IF Send(0, 1, i, 0) THEN END END;
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n0 + 10, N(refs[1]), "каждое письмо дважды");
		UnitAssert.True(Sim.duplicated = 5, "дублей 5")
	END TestDuplicates;

	PROCEDURE TestJitterReorders*;
	(* Разброс задержек переставляет письма: номер поздно пришедшего письма меньше уже полученного. *)
		VAR i0, i1: INTEGER; i: INTEGER;
	BEGIN
		i0 := Inv(refs[2]);
		Sim.Begin(5); Sim.SetNet(1, 30, 0, 0);
		FOR i := 1 TO 12 DO IF Send(0, 2, i, 0) THEN END END;
		UnitAssert.True(Sim.Settle(1000), "покой");
		i1 := Inv(refs[2]);
		UnitAssert.True(i1 > i0, "порядок прихода отличается от порядка отправки")
	END TestJitterReorders;

	PROCEDURE TestFixedDelayKeepsOrder*;
		VAR i0, i: INTEGER;
	BEGIN
		i0 := Inv(refs[3]);
		Sim.Begin(5); Sim.SetNet(7, 7, 0, 0);
		FOR i := 1 TO 12 DO IF Send(0, 3, i, 0) THEN END END;
		UnitAssert.True(Sim.Settle(1000), "покой");
		UnitAssert.EqualInt(i0, Inv(refs[3]), "равные задержки — порядок отправки (по постановке)")
	END TestFixedDelayKeepsOrder;

	PROCEDURE TestPartitionAndHeal*;
		VAR n1, n2: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(1, 1, 0, 0); n1 := N(refs[1]); n2 := N(refs[2]);
		Sim.Split({0, 1});
		UnitAssert.True(Send(0, 1, 1, 0), "внутри группы");
		UnitAssert.True(Send(0, 2, 2, 0), "через границу");
		UnitAssert.True(Send(2, 0, 3, 0), "через границу назад");
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n1 + 1, N(refs[1]), "внутри группы дошло");
		UnitAssert.EqualInt(n2, N(refs[2]), "через границу — нет");
		UnitAssert.True(Sim.cutOff = 2, "два письма потеряны разделением");
		Sim.Heal;
		UnitAssert.True(Send(0, 2, 4, 0), "после снятия");
		UnitAssert.True(Sim.Settle(100), "покой 2");
		UnitAssert.EqualInt(n2 + 1, N(refs[2]), "после Heal дошло")
	END TestPartitionAndHeal;

	PROCEDURE TestOneWayCut*;
		VAR n0, n1: INTEGER;
	BEGIN
		Sim.Begin(1); Sim.SetNet(1, 1, 0, 0); n0 := N(refs[0]); n1 := N(refs[1]);
		Sim.Cut(0, 1, TRUE);
		UnitAssert.True(Send(0, 1, 1, 0), "0 -> 1");
		UnitAssert.True(Send(1, 0, 2, 0), "1 -> 0");
		UnitAssert.True(Sim.Settle(100), "покой");
		UnitAssert.EqualInt(n1, N(refs[1]), "0 -> 1 разорвано");
		UnitAssert.EqualInt(n0 + 1, N(refs[0]), "1 -> 0 идёт")
	END TestOneWayCut;

	PROCEDURE TestSendRefusals*;
		VAR i: INTEGER; p: Pkt; none: ActorV.Ref;
	BEGIN
		Sim.Begin(1); Sim.SetNet(100, 100, 0, 0);
		ActorV.Clear(none); p.seq := 0; p.hops := 0; p.at := 1;
		UnitAssert.True(~Sim.Send(0, Sim.maxNodes, refs[1], p, none), "узел вне сети");
		UnitAssert.True(~Sim.Send(-1, 1, refs[1], p, none), "узел вне сети (минус)");
		FOR i := 1 TO Sim.maxPending DO UnitAssert.True(Sim.After(1000, refs[1], p, none), "таймер") END;
		UnitAssert.True(~Sim.After(1000, refs[1], p, none), "пул полон");
		UnitAssert.True(~Send(0, 1, 0, 0), "пул полон: письмо не принято");
		UnitAssert.EqualInt(Sim.maxPending, Sim.Pending(), "в пуле ровно предел");
		Sim.Begin(1);
		UnitAssert.EqualInt(0, Sim.Pending(), "Begin очищает пул")
	END TestSendRefusals;

	PROCEDURE NetRun (seed: LONGINT; OUT fp: LONGINT): BOOLEAN;
	(* Жетон из 15 прыжков по сети с потерями 5%: выполнено, если дошли все 16 приёмов. *)
		VAR before: INTEGER;
	BEGIN
		Sim.Begin(seed); Sim.SetNet(1, 9, 5, 0); before := Total();
		IF Send(0, 0, 0, 15) THEN END;
		IF Sim.Settle(1000) THEN END;
		fp := Sim.Fingerprint();
		RETURN Total() - before = 16
	END NetRun;

	PROCEDURE Scenario (seed: LONGINT): BOOLEAN;
		VAR fp: LONGINT;
	BEGIN
		RETURN NetRun(seed, fp)
	END Scenario;

	PROCEDURE TestSameSeedSameNetRun*;
		VAR a, b, c: LONGINT; ra, rb: BOOLEAN; ta, tb: ARRAY 200 OF CHAR; r: BOOLEAN;
	BEGIN
		ra := NetRun(11, a); Sim.Report(ta);
		rb := NetRun(11, b); Sim.Report(tb);
		UnitAssert.True(a # 0, "отпечаток не пуст");
		UnitAssert.True(a = b, "то же зерно — тот же отпечаток");
		UnitAssert.True(ra = rb, "тот же исход");
		UnitAssert.True(ta = tb, "тот же отчёт");
		r := NetRun(12, c);
		UnitAssert.True(a # c, "другое зерно — другой отпечаток")
	END TestSameSeedSameNetRun;

	PROCEDURE TestFailureReproducesBySeed*;
	(* Hunt находит зерно, на котором жетон потерян; Begin с тем же зерном повторяет провал шаг в шаг. *)
		VAR failed, fp1, fp2: LONGINT; t1, t2: ARRAY 200 OF CHAR; found, r: BOOLEAN;
	BEGIN
		found := Sim.Hunt(1, 200, Scenario, failed);
		UnitAssert.True(found, "на 200 зёрнах с потерями 5% жетон где-то потерян");
		r := NetRun(failed, fp1); Sim.Report(t1);
		UnitAssert.True(~r, "на найденном зерне провал");
		r := NetRun(failed, fp2); Sim.Report(t2);
		UnitAssert.True(~r & (fp1 = fp2) & (t1 = t2), "провал повторён с тем же отпечатком и отчётом");
		UnitAssert.True(t1[0] = "з", "отчёт начинается с зерна");
		UnitAssert.True(~Sim.Hunt(failed + 1, 0, Scenario, failed), "пустой диапазон — не найдено")
	END TestFailureReproducesBySeed;

	(* --- таймеры ActorV по модельным часам (ADR 0130) --------------------------------------------- *)

	PROCEDURE TestAfterRunsOnModelClock*;
		VAR n0: INTEGER; t: Tok; id: INTEGER;
	BEGIN
		Sim.Begin(1); n0 := N(refs[0]); t.hops := 0;
		UnitAssert.True(ActorV.SimClockOn(), "Begin включает модельные часы");
		UnitAssert.True(ActorV.After(refs[0], 100, t, id), "ActorV.After");
		UnitAssert.True(Sim.RunTo(99, 10), "до 99");
		UnitAssert.EqualInt(n0, N(refs[0]), "за 99 условных мс таймер не сработал");
		UnitAssert.True(Sim.RunTo(100, 10), "до 100");
		UnitAssert.EqualInt(n0 + 1, N(refs[0]), "на 100-й условной мс сработал");
		UnitAssert.True(Sim.Now() = 100, "модельное время 100")
	END TestAfterRunsOnModelClock;

	PROCEDURE TestLongTimerNeedsNoRealTime*;
		VAR n0: INTEGER; t: Tok; id: INTEGER;
	BEGIN
		Sim.Begin(1); n0 := N(refs[0]); t.hops := 0;
		UnitAssert.True(ActorV.After(refs[0], 3600000, t, id), "таймер на час");
		UnitAssert.True(Sim.Settle(10), "Settle скачет к сроку таймера");
		UnitAssert.EqualInt(n0 + 1, N(refs[0]), "час прошёл без ожидания");
		UnitAssert.True(Sim.Now() = 3600000, "время скакнуло к сроку")
	END TestLongTimerNeedsNoRealTime;

	PROCEDURE TestRealClockAfterUninstall*;
		VAR t: Tok; id: INTEGER;
	BEGIN
		Sim.Begin(1); t.hops := 0;
		UnitAssert.True(ActorV.After(refs[0], 3600000, t, id), "таймер");
		Sim.Uninstall;
		UnitAssert.True(~ActorV.SimClockOn(), "Uninstall возвращает реальные часы");
		UnitAssert.True(ActorV.Cancel(id), "таймер снят")
	END TestRealClockAfterUninstall;

	PROCEDURE TestRequestTimeoutOnModelClock*;
		VAR a: Ask; ok: BOOLEAN; n0: INTEGER;
	BEGIN
		Sim.Begin(1); n0 := Timeouts(refs[0]);
		a.to := 1; a.ms := 250; ok := ActorV.Tell(refs[0], a);
		UnitAssert.True(Sim.RunTo(249, 10), "до 249");
		UnitAssert.EqualInt(n0, Timeouts(refs[0]), "ответ ещё можно ждать");
		UnitAssert.True(Sim.RunTo(250, 10), "до 250");
		UnitAssert.EqualInt(n0 + 1, Timeouts(refs[0]), "на 250-й условной мс — Timeout")
	END TestRequestTimeoutOnModelClock;

	PROCEDURE TestRestartBackoffOnModelClock*;
		VAR t: Tok; ok: BOOLEAN; n0: INTEGER;
	BEGIN
		ActorV.SetRootBackoff(500, 500, 1, 0);
		Sim.Begin(1);
		UnitAssert.True(ActorV.Failed(refs[0]), "отказ актора");
		t.hops := 0; ok := ActorV.Tell(refs[0], t);
		UnitAssert.True(Sim.RunTo(499, 10), "до 499");
		UnitAssert.EqualInt(0, N(refs[0]), "пока задержка перед перезапуском идёт, письма не разбираются");
		UnitAssert.True(Sim.RunTo(500, 10), "до 500");
		UnitAssert.EqualInt(1, N(refs[0]), "после перезапуска на 500-й мс письмо разобрано");
		UnitAssert.True(Sim.Now() = 500, "модельное время 500")
	END TestRestartBackoffOnModelClock;

	PROCEDURE TestPeriodicTimerBoundsSettle*;
		VAR b: Beat; ok: BOOLEAN;
	BEGIN
		Sim.Begin(1);
		b.ms := 10; ok := ActorV.Tell(refs[0], b);
		UnitAssert.True(Sim.RunTo(1000, 10), "до 1000");
		UnitAssert.EqualInt(101, Beats(refs[0]), "такт каждые 10 условных мс: письмо в 0 и ещё 100");
		UnitAssert.True(~Sim.Settle(10), "периодический таймер не даёт покоя: Settle останавливается по пределу");
		UnitAssert.True(ActorV.Cancel(BeatId(refs[0])), "очередной такт снят")
	END TestPeriodicTimerBoundsSettle;

	PROCEDURE TimerRun (seed: LONGINT; OUT fp: LONGINT; OUT total: INTEGER);
		VAR p: Pkt; a: Ask; none: ActorV.Ref; ok: BOOLEAN; i, id, base: INTEGER; t: Tok;
	BEGIN
		base := Total() * 100 + Timeouts(refs[1]);	(* акторы переживают прогоны: считаем приращение *)
		Sim.Begin(seed); Sim.SetNet(1, 20, 20, 10); ActorV.Clear(none);
		FOR i := 0 TO 7 DO p.seq := i; p.hops := 6; p.at := i MOD ring; ok := Sim.Send(i MOD ring, (i + 1) MOD ring, refs[(i + 1) MOD ring], p, none) END;
		a.to := 2; a.ms := 37; ok := ActorV.Tell(refs[1], a);
		t.hops := 0; ok := ActorV.After(refs[3], 55, t, id);
		ok := Sim.Settle(100);
		fp := Sim.Fingerprint(); total := Total() * 100 + Timeouts(refs[1]) - base
	END TimerRun;

	PROCEDURE TestTimersAndNetAreDeterministicBySeed*;
		VAR f1, f2, f3: LONGINT; t1, t2, t3: INTEGER;
	BEGIN
		TimerRun(7, f1, t1); TimerRun(7, f2, t2); TimerRun(8, f3, t3);
		UnitAssert.True(f1 # 0, "отпечаток не пуст");
		UnitAssert.True((f1 = f2) & (t1 = t2), "то же зерно — тот же прогон с таймерами");
		UnitAssert.True(f1 # f3, "другое зерно — другой прогон")
	END TestTimersAndNetAreDeterministicBySeed;

END Actor_devVSim.
