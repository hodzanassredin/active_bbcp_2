MODULE Actor_devVGrainPar;
(** Виртуальные акторы (ActorVGrain, ActorV.Replay) на рабочих нитях ActorV (ADR 0079, «зёрна на нитях»).

	Грубый замок: обработчики видов и публичные процедуры ActorVGrain идут под ActorV.Lock (общий замок редких
	операций исполнителя), поэтому состояние видов, таблицы, журнал и снимки трогает одна нить; письма между
	зёрнами по-прежнему идут без замка. Тесты (каждый — свой процесс, имена TestProc):
	- письма зёрнам с главной нити при 4 нитях доходят без потерь: суммы по ключам сходятся;
	- пассивация и подъём серией: самовыгрузка Passivate(self) из обработчиков на нитях и выгрузка с главной нити
	  при тишине; состояние переживает выгрузку, подъёмов и выгрузок больше нуля;
	- After зерну из обработчика на нитях: таймеры доходят;
	- Ask (ожидание ответа через Drain = Quiesce) работает при нитях;
	- ActorV.Replay из обработчика на нитях: письмо разбирается внутри текущего, Replaying() = TRUE; трап внутри
	  проигрыша — отказ актора без утечки блоков.
	Замеры (BENCH): письма зёрнам и серия «выгрузка — подъём» под замком при N = 0 (Run), 1, 2, 4, 8. *)

	IMPORT S := SYSTEM, Console, Strings, Services, Os, ActorV, VG := ActorVGrain, Stress := Actor_devVStressUtil, UnitAssert;

	CONST
		keys = 64;

	TYPE
		Acc = RECORD (VG.State)
			n, sum, started, passes, got, pad: INTEGER;
			total: LONGINT
		END;
		Tmp = RECORD (VG.Temp) hits: INTEGER END;

		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Pass = RECORD (ActorV.Msg) END;
		Peek = RECORD (ActorV.Msg) END;
		Arm = RECORD (ActorV.Msg) x: INTEGER END;
		Hop = RECORD (ActorV.Msg) left, pad: INTEGER END;
		HopC = RECORD (ActorV.Msg) left, want: INTEGER END;	(* жетон кольца со сверкой: want — ключ адресата, зерно сверяет со своим *)
		HopP = RECORD (ActorV.Msg) left, pad: INTEGER END;	(* жетон кольца с выгрузкой: передал дальше и выгрузился *)
		Info = RECORD (ActorV.Msg) n, sum, started, passes: INTEGER END;

		Get = RECORD (ActorV.Visitor) a: Acc END;

		Rp = RECORD (ActorV.State) n, inRep, inner, pad: INTEGER END;
		Go = RECORD (ActorV.Msg) END;
		Inc = RECORD (ActorV.Msg) END;
		GoBad = RECORD (ActorV.Msg) END;
		Bad = RECORD (ActorV.Msg) END;
		GetRp = RECORD (ActorV.Visitor) r: Rp END;

	VAR
		acc: VG.Kind; st: VG.MemStore; sample: Acc; tmp: Tmp;
		rpKind: ActorV.Kind; rpSample: Rp;
		ringBase, ringN: INTEGER;	(* кольцо зёрен: первый ключ, число зёрен *)
		misrouted: INTEGER;	(* писем, дошедших не тому зерну (TestProcLookupNoMisroute) *)
		base: INTEGER;	(* ключи теста: тесты идут в одном процессе, хранилище общее *)

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR i: Info; a: Add; ok: BOOLEAN; tid: INTEGER; h: Hop; hp: HopP; hc: HopC; nid: VG.Id; nxt: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO INC(s.started)
		| m: Hop DO
			INC(s.n);
			IF m.left > 0 THEN
				h.left := m.left - 1; h.pad := 0;
				VG.IdOf(acc, ringBase + (SHORT(self.key) - ringBase + 1) MOD ringN, nid);
				ok := VG.Tell(nid, h)
			END
		| m: HopC DO
			INC(s.n);
			IF m.want # SHORT(self.key) THEN ActorV.AtomicAdd(misrouted, 1) END;
			IF m.left > 0 THEN
				nxt := ringBase + (SHORT(self.key) - ringBase + 1) MOD ringN;
				hc.left := m.left - 1; hc.want := nxt;
				VG.IdOf(acc, nxt, nid);
				ok := VG.Tell(nid, hc)
			END
		| m: HopP DO
			INC(s.n);
			IF m.left > 0 THEN
				hp.left := m.left - 1; hp.pad := 0;
				VG.IdOf(acc, ringBase + (SHORT(self.key) - ringBase + 1) MOD ringN, nid);
				ok := VG.Tell(nid, hp)
			END;
			ok := VG.Passivate(self)
		| m: Add DO INC(s.n); INC(s.sum, m.x); INC(s.total, m.x); INC(t(Tmp).hits)
		| m: Pass DO INC(s.passes); ok := VG.Passivate(self)
		| m: Peek DO
			i.n := s.n; i.sum := s.sum; i.started := s.started; i.passes := s.passes;
			ok := ActorV.Reply(i)
		| m: Arm DO a.x := m.x; ok := VG.After(self, 3, a, tid); IF ~ok THEN INC(s.pad) END
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

	PROCEDURE (VAR s: Rp) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: Inc; b: Bad;
	BEGIN
		WITH m: Go DO ActorV.Replay(self, i); INC(s.inner)
		| m: Inc DO INC(s.n); IF ActorV.Replaying() THEN INC(s.inRep) END
		| m: GoBad DO ActorV.Replay(self, b)
		| m: Bad DO HALT(5)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR v: GetRp) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.r := s(Rp)
	END Do;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		IF acc = NIL THEN
			st := VG.NewMemStore();
			VG.RegisterKind("pacc", sample, tmp, st, acc, res); ASSERT(res = VG.ok, 100);
			VG.SetIdle(acc, 1);
			ActorV.RegisterKind(rpSample, rpKind, res); ASSERT(res = ActorV.ok, 101)
		END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END
	END Teardown;

	PROCEDURE TellK (key: INTEGER; IN m: ActorV.Msg): BOOLEAN;
		VAR id: VG.Id;
	BEGIN
		VG.IdOf(acc, base + key, id); RETURN VG.Tell(id, m)
	END TellK;

	PROCEDURE PassK (key: INTEGER): BOOLEAN;
		VAR id: VG.Id;
	BEGIN
		VG.IdOf(acc, base + key, id); RETURN VG.Passivate(id)
	END PassK;

	PROCEDURE WithK (key: INTEGER; VAR v: ActorV.Visitor): BOOLEAN;
		VAR id: VG.Id;
	BEGIN
		VG.IdOf(acc, base + key, id); RETURN VG.With(id, v)
	END WithK;

	PROCEDURE EnvMut (): SET;
	(* Порча ActorVGrain из переменной среды VGRAIN_MUT (номер; нет — без порчи), как в Actor_devVGrain. *)
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt("VGRAIN_MUT");
		IF n < 0 THEN RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Start (workers: INTEGER);
	BEGIN
		VG.mutations := EnvMut();
		IF workers > 0 THEN UnitAssert.True(ActorV.StartWorkers(workers), "нити запущены") END
	END Start;

	PROCEDURE Settle;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Drain();
		UnitAssert.True(ActorV.Quiesce(60000), "тишина")
	END Settle;

	PROCEDURE Look (key: INTEGER; OUT i: Info);
		VAR p: Peek; id: VG.Id;
	BEGIN
		i.n := -1; VG.IdOf(acc, base + key, id);
		UnitAssert.True(VG.Ask(id, p, 5000, i), "Ask ответил")
	END Look;

	(* --- тесты --------------------------------------------------------------------------- *)

	PROCEDURE TestProcTellSums*;
		VAR k, j: INTEGER; a: Add; g: Get; ok: BOOLEAN;
	BEGIN
		base := 100;
		Start(4);
		FOR j := 1 TO 200 DO
			FOR k := 1 TO keys DO a.x := j; UnitAssert.True(TellK(k, a), "письмо принято") END
		END;
		Settle;
		FOR k := 1 TO keys DO
			ok := WithK(k, g);
			UnitAssert.True(ok, "поднят");
			UnitAssert.EqualInt(200, g.a.n, "все письма дошли");
			UnitAssert.EqualInt(20100, g.a.sum, "сумма сходится");
			UnitAssert.EqualInt(1, g.a.started, "подъём один")
		END;
		ActorV.StopWorkers
	END TestProcTellSums;

	PROCEDURE TestProcPassivateChurn*;
		VAR k, r: INTEGER; a: Add; p: Pass; i: Info; act0, pas0: LONGINT; n: INTEGER;
	BEGIN
		base := 200;
		Start(4);
		act0 := acc.activations; pas0 := acc.passivations;
		FOR r := 1 TO 20 DO
			FOR k := 1 TO keys DO
				a.x := 1; UnitAssert.True(TellK(k, a), "письмо");
				IF k MOD 3 = 0 THEN UnitAssert.True(TellK(k, p), "самовыгрузка") END
			END;
			Settle;
			FOR k := 1 TO keys DO
				IF k MOD 2 = 0 THEN IF PassK(k) THEN END END
			END;
			Settle;
			n := VG.Tick(acc, -1);
			Settle
		END;
		FOR k := 1 TO keys DO
			Look(k, i);
			UnitAssert.EqualInt(20, i.n, "состояние пережило выгрузки");
			UnitAssert.EqualInt(20, i.sum, "сумма пережила выгрузки")
		END;
		UnitAssert.True(acc.activations - act0 > keys, "подъёмов больше числа ключей");
		UnitAssert.True(acc.passivations - pas0 > keys, "выгрузок больше числа ключей");
		ActorV.StopWorkers
	END TestProcPassivateChurn;

	PROCEDURE TestProcBatchPassivate*;
	(* Пачка главной нити (ActorV.BeginBatch, ADR 0094): письма с подъёмом и выгрузки с главной нити внутри одной
	   пачки без явных публикаций. Выгрузка актора, ждущего в пачке, публикует её (Claim занятого) и не виснет;
	   Settle (Drain) публикует сам; состояние переживает выгрузки. *)
		VAR k, r: INTEGER; a: Add; i: Info; pas0: LONGINT;
	BEGIN
		base := 800;
		Start(4);
		pas0 := acc.passivations;
		ActorV.BeginBatch;
		FOR r := 1 TO 10 DO
			FOR k := 1 TO keys DO a.x := 2; UnitAssert.True(TellK(k, a), "письмо") END;
			UnitAssert.True(ActorV.Batched() > 0, "акторы ждут в пачке");
			FOR k := 1 TO keys DO IF PassK(k) THEN END END;	(* без Settle: актор с письмом в пачке занят *)
			Settle
		END;
		ActorV.EndBatch;
		FOR k := 1 TO keys DO
			Look(k, i);
			UnitAssert.EqualInt(10, i.n, "письма дошли через выгрузки");
			UnitAssert.EqualInt(20, i.sum, "сумма сходится")
		END;
		UnitAssert.True(acc.passivations - pas0 > 0, "выгрузки были");
		ActorV.StopWorkers
	END TestProcBatchPassivate;

	PROCEDURE TestProcPassivateUnderTraffic*;
	(* Выгрузка с главной нити при идущих письмах (без тишины между ними): занятый актор не выгружается, письма не
		теряются — сумма разобранных равна сумме отправленных, состояние переживает выгрузки (ADR 0079: Claim, StopQuiet). *)
		VAR k, r, j, tot: INTEGER; a: Add; i: Info; ok: BOOLEAN; pas0: LONGINT;
	BEGIN
		base := 600; pas0 := acc.passivations;
		Start(4);
		FOR r := 1 TO 400 DO
			FOR k := 1 TO 24 DO a.x := 1; UnitAssert.True(TellK(k, a), "письмо") END;
			FOR j := 1 TO 6 DO ok := PassK(1 + (r * 7 + j * 5) MOD 24) END
		END;
		Settle;
		tot := 0;
		FOR k := 1 TO 24 DO Look(k, i); INC(tot, i.n); UnitAssert.EqualInt(400, i.n, "ни одно письмо не потеряно при выгрузке") END;
		UnitAssert.EqualInt(24 * 400, tot, "сумма разобранных = сумме отправленных");
		UnitAssert.True(acc.passivations - pas0 > 50, "выгрузки при письмах состоялись");
		ActorV.StopWorkers
	END TestProcPassivateUnderTraffic;

	PROCEDURE TestProcPassivateUnderRing*;
	(* То же, когда письма идут от зёрен к зёрнам (Tell без общего замка), а главная нить выгружает зёрна. *)
		VAR k, j, r, tot, rounds: INTEGER; h: Hop; i: Info; ok: BOOLEAN; id: VG.Id; pas0: LONGINT;
	BEGIN
		pas0 := acc.passivations; base := 0; ringBase := 700; ringN := 24; rounds := 3000;
		Start(4);
		FOR j := 0 TO 5 DO VG.IdOf(acc, ringBase + j * 4, id); h.left := rounds; h.pad := 0; UnitAssert.True(VG.Tell(id, h), "жетон") END;
		FOR r := 1 TO 3000 DO
			FOR k := 1 TO 3 DO ok := PassK(ringBase + (r * 5 + k * 11) MOD 24) END
		END;
		Settle;
		tot := 0;
		FOR k := 0 TO 23 DO Look(ringBase + k, i); INC(tot, i.n) END;
		UnitAssert.EqualInt(6 * (rounds + 1), tot, "жетоны прошли все шаги: письма не потеряны при выгрузке");
		UnitAssert.True(acc.passivations - pas0 > 20, "выгрузки при письмах состоялись");
		ActorV.StopWorkers
	END TestProcPassivateUnderRing;

	PROCEDURE TestProcRingChurn*;
	(* Кольцо с выгрузкой: каждый жетон будит следующее зерно (подъём из хранилища на нити) и выгружает своё (снимок и
		остановка на нити) — подъёмы и выгрузки идут на нитях разом, без общего замка. Ни один шаг не потерян. *)
		VAR k, j, tot, tokens, hops: INTEGER; h: HopP; i: Info; id: VG.Id; act0, pas0: LONGINT;
	BEGIN
		act0 := acc.activations; pas0 := acc.passivations;
		base := 0; ringBase := 40000; ringN := 64; tokens := 16; hops := 400;
		Start(4);
		FOR j := 0 TO tokens - 1 DO VG.IdOf(acc, ringBase + j * 4, id); h.left := hops; h.pad := 0; UnitAssert.True(VG.Tell(id, h), "жетон") END;
		Settle;
		tot := 0;
		FOR k := 0 TO ringN - 1 DO Look(ringBase + k, i); INC(tot, i.n) END;
		UnitAssert.EqualInt(tokens * (hops + 1), tot, "жетоны прошли все шаги: письма не потеряны при подъёме и выгрузке");
		UnitAssert.True(acc.passivations - pas0 > tokens, "выгрузки состоялись");
		UnitAssert.True(acc.activations - act0 + ringN >= acc.passivations - pas0, "каждая выгрузка, кроме последних, — подъём");
		ActorV.StopWorkers
	END TestProcRingChurn;

	PROCEDURE TestProcLookupNoMisroute*;
	(* Tell зерну без замка (поиск по версии шарда, ADR 0124) при подъёмах и выгрузках тех же ключей: письмо дошло тому
	   зерну, чей ключ в адресе, — не соседнему, чью запись сдвиг при удалении поставил на то же место. Жетоны несут ключ
	   адресата (want), зерно сверяет его со своим. Гонка редкая: красную даёт TableVersion, а этот тест стерегёт целость. *)
		VAR k, j, r, tot, rounds: INTEGER; h: HopC; i: Info; ok: BOOLEAN; id: VG.Id;
	BEGIN
		base := 0; ringBase := 30000; ringN := 200; rounds := 4000; misrouted := 0;
		Start(4);
		FOR j := 0 TO 15 DO
			VG.IdOf(acc, ringBase + j * 12, id); h.left := rounds; h.want := ringBase + j * 12;
			UnitAssert.True(VG.Tell(id, h), "жетон")
		END;
		FOR r := 1 TO 6000 DO
			FOR k := 1 TO 8 DO ok := PassK(ringBase + (r * 7 + k * 13) MOD ringN) END
		END;
		Settle;
		tot := 0;
		FOR k := 0 TO ringN - 1 DO Look(ringBase + k, i); INC(tot, i.n) END;
		UnitAssert.EqualInt(16 * (rounds + 1), tot, "жетоны прошли все шаги");
		UnitAssert.EqualInt(0, misrouted, "письма дошли тем зёрнам, чей ключ в адресе");
		ActorV.StopWorkers
	END TestProcLookupNoMisroute;

	PROCEDURE TestProcTableVersion*;
	(* Версия таблицы шарда (ADR 0124): подъём ключа и выгрузка меняют её на чётное число, письмо поднятому зерну — нет.
	   Читатель без замка опирается на это: порча VGRAIN_MUT=26 (запись не меняет версию) делает чтение рваным. *)
		VAR id: VG.Id; v0, v1, v2, v3: INTEGER; a: Add; p: Pass;
	BEGIN
		base := 0; Start(2);
		VG.IdOf(acc, 70001, id);
		v0 := VG.TableVersion(id);
		UnitAssert.True(VG.Tell(id, a), "письмо с подъёмом"); Settle;
		v1 := VG.TableVersion(id);
		UnitAssert.True(v1 > v0, "подъём записал в таблицу: версия выросла");
		UnitAssert.True(~ODD(v1), "запись окончена: версия чётная");
		UnitAssert.True(VG.Tell(id, a), "письмо поднятому"); Settle;
		v2 := VG.TableVersion(id);
		UnitAssert.EqualInt(v1, v2, "письмо поднятому таблицу не пишет");
		UnitAssert.True(VG.Tell(id, p), "самовыгрузка"); Settle;
		v3 := VG.TableVersion(id);
		UnitAssert.True(v3 > v2, "выгрузка убрала запись: версия выросла");
		UnitAssert.True(~ODD(v3), "запись окончена: версия чётная");
		ActorV.StopWorkers
	END TestProcTableVersion;

	PROCEDURE TestProcUnderRingRepeat*;
	(* Повтор TestProcPassivateUnderRing на новых ключах: гонка редкая. *)
		VAR it, k, j, r, tot, rounds, bad: INTEGER; h: Hop; i: Info; ok: BOOLEAN; id: VG.Id;
	BEGIN
		base := 0; rounds := 1500; bad := 0;
		Start(4);
		FOR it := 1 TO 150 DO
			ringBase := 100000 + it * 30; ringN := 24;
			FOR j := 0 TO 5 DO VG.IdOf(acc, ringBase + j * 4, id); h.left := rounds; h.pad := 0; UnitAssert.True(VG.Tell(id, h), "жетон") END;
			FOR r := 1 TO 1500 DO
				FOR k := 1 TO 3 DO ok := PassK(ringBase + (r * 5 + k * 11) MOD 24) END
			END;
			Settle;
			tot := 0;
			FOR k := 0 TO 23 DO Look(ringBase + k, i); INC(tot, i.n) END;
			IF tot # 6 * (rounds + 1) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "повторы: ни одного потерянного жетона")
	END TestProcUnderRingRepeat;

	PROCEDURE TestProcAfterOnWorkers*;
		VAR k, j, stable: INTEGER; m: Arm; i: Info; t0: LONGINT; ok: BOOLEAN; r: INTEGER;
	BEGIN
		base := 300;
		Start(4);
		m.x := 1;
		FOR j := 1 TO 5 DO
			FOR k := 1 TO 16 DO UnitAssert.True(TellK(k, m), "заказ таймера") END
		END;
		t0 := Services.Ticks(); stable := 0;
		REPEAT
			ok := ActorV.Quiesce(5);
			IF (ActorV.Timers() = 0) & ActorV.Quiesce(50) THEN INC(stable) ELSE stable := 0 END;
			IF stable < 3 THEN Os.hook.SleepUs(3000) END
		UNTIL (stable >= 3) OR (Services.Ticks() - t0 > 20000);
		Settle;
		FOR k := 1 TO 16 DO
			Look(k, i);
			UnitAssert.EqualInt(5, i.n, "все срабатывания дошли");
			UnitAssert.EqualInt(5, i.sum, "суммы сходятся")
		END;
		ActorV.StopWorkers
	END TestProcAfterOnWorkers;

	PROCEDURE TestProcAskOnWorkers*;
		VAR k, j: INTEGER; a: Add; i: Info;
	BEGIN
		base := 400;
		Start(2);
		FOR k := 1 TO 8 DO
			FOR j := 1 TO 10 DO a.x := j; UnitAssert.True(TellK(k, a), "письмо") END;
			Look(k, i);
			UnitAssert.EqualInt(10, i.n, "ответ после писем");
			UnitAssert.EqualInt(55, i.sum, "сумма в ответе")
		END;
		ActorV.StopWorkers
	END TestProcAskOnWorkers;

	PROCEDURE TestProcReplayInHandler*;
		VAR r: ARRAY 16 OF ActorV.Ref; none: ActorV.Ref; i: INTEGER; g: Go; v: GetRp; ok: BOOLEAN;
	BEGIN
		ActorV.Clear(none);
		FOR i := 0 TO 15 DO UnitAssert.True(ActorV.Spawn(rpKind, none, r[i]), "актор") END;
		Start(4);
		FOR i := 0 TO 15 DO
			ok := ActorV.Tell(r[i], g); ok := ActorV.Tell(r[i], g); ok := ActorV.Tell(r[i], g)
		END;
		Settle;
		FOR i := 0 TO 15 DO
			v.r.n := -1; ok := ActorV.With(r[i], v);
			UnitAssert.EqualInt(3, v.r.n, "три проигрыша");
			UnitAssert.EqualInt(3, v.r.inRep, "внутри проигрыша Replaying() = TRUE");
			UnitAssert.EqualInt(3, v.r.inner, "после проигрыша обработчик продолжился")
		END;
		FOR i := 0 TO 15 DO ok := ActorV.Stop(r[i]) END;
		Settle;
		ActorV.StopWorkers
	END TestProcReplayInHandler;

	PROCEDURE TestProcReplayTrap*;
		VAR r: ActorV.Ref; none: ActorV.Ref; i, base: INTEGER; g: GoBad; ok: BOOLEAN; ok2: Go;
	BEGIN
		Start(4);
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		base := ActorV.BlocksInUse();
		ActorV.Clear(none);
		FOR i := 1 TO 40 DO
			UnitAssert.True(ActorV.Spawn(rpKind, none, r), "актор");
			ok := ActorV.Tell(r, g); ok := ActorV.Tell(r, ok2);
			Settle;
			ok := ActorV.Stop(r);
			Settle
		END;
		UnitAssert.True(ActorV.Quiesce(5000), "тишина");
		UnitAssert.EqualInt(base, ActorV.BlocksInUse(), "блоки на месте после трапов в проигрыше");
		ActorV.StopWorkers
	END TestProcReplayTrap;

	(* --- замеры (печатают, не проверяют; docs/measurements.md) ------------------------------ *)

	PROCEDURE Say (IN what: ARRAY OF CHAR; workers: INTEGER; ops: INTEGER; ns: LONGINT);
		VAR s: ARRAY 32 OF CHAR; rate: LONGINT;
	BEGIN
		IF ns < 1 THEN ns := 1 END;
		rate := LONG(ops) * 1000000 DIV ns;
		Console.WriteStr("BENCH "); Console.WriteStr(what); Console.WriteStr(" N=");
		Strings.IntToString(workers, s); Console.WriteStr(s); Console.WriteStr(" тыс.оп/с=");
		Strings.IntToString(SHORT(rate), s); Console.WriteStr(s); Console.WriteStr(" мс=");
		Strings.IntToString(SHORT(ns DIV 1000000), s); Console.WriteStr(s); Console.WriteLn
	END Say;

	PROCEDURE BenchTell (workers, nkeys, each: INTEGER; batch: BOOLEAN);
	(* batch — письма главной нити пачкой (ActorV.BeginBatch/EndBatch, ADR 0094). *)
		VAR k, j: INTEGER; a: Add; t0: LONGINT; n: INTEGER;
	BEGIN
		base := 5000;
		IF workers > 0 THEN Start(workers) END;
		t0 := Stress.Now();
		IF batch THEN ActorV.BeginBatch END;
		FOR j := 1 TO each DO
			FOR k := 1 TO nkeys DO a.x := 1; IF TellK(k, a) THEN END END
		END;
		IF batch THEN ActorV.EndBatch END;
		n := ActorV.Drain();
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") END;
		IF batch THEN Say("зёрна-письма-пачка", workers, nkeys * each, Stress.Now() - t0)
		ELSE Say("зёрна-письма", workers, nkeys * each, Stress.Now() - t0)
		END;
		IF workers > 0 THEN ActorV.StopWorkers END
	END BenchTell;

	PROCEDURE BenchCycle (workers, nkeys, rounds: INTEGER; batch: BOOLEAN);
	(* Серия «письмо — выгрузка — подъём»: каждая операция выгрузки — снимок и остановка под замком. batch — письма и
	   выгрузки главной нити пачкой (ADR 0094): Drain публикует её сам. *)
		VAR k, r: INTEGER; a: Add; t0: LONGINT; n: INTEGER;
	BEGIN
		base := 1000 + workers * 3000;
		IF batch THEN INC(base, 200000) END;
		IF workers > 0 THEN Start(workers) END;
		t0 := Stress.Now();
		IF batch THEN ActorV.BeginBatch END;
		FOR r := 1 TO rounds DO
			FOR k := 1 TO nkeys DO a.x := 1; IF TellK(k, a) THEN END END;
			n := ActorV.Drain();
			IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") END;
			FOR k := 1 TO nkeys DO IF PassK(k) THEN END END;
			n := ActorV.Drain();
			IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") END
		END;
		IF batch THEN ActorV.EndBatch;
			Say("зёрна-выгрузка+подъём-пачка", workers, nkeys * rounds, Stress.Now() - t0)
		ELSE Say("зёрна-выгрузка+подъём", workers, nkeys * rounds, Stress.Now() - t0)
		END;
		IF workers > 0 THEN ActorV.StopWorkers END
	END BenchCycle;

	PROCEDURE BenchRing (workers, n, tokens, hops: INTEGER);
	(* Кольцо зёрен: жетон идёт от зерна к зерну письмом из обработчика (Tell без общего замка), обработчики на нитях. *)
		VAR k, j: INTEGER; h: Hop; t0: LONGINT; r: INTEGER; id: VG.Id;
	BEGIN
		ringBase := 20000 + workers * 1000; ringN := n;
		IF workers > 0 THEN Start(workers) END;
		FOR k := 0 TO n - 1 DO VG.IdOf(acc, ringBase + k, id); h.left := 0; h.pad := 0; IF VG.Tell(id, h) THEN END END;
		r := ActorV.Drain();
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(120000), "тишина") END;
		t0 := Stress.Now();
		FOR j := 0 TO tokens - 1 DO
			VG.IdOf(acc, ringBase + j * n DIV tokens, id); h.left := hops; h.pad := 0;
			UnitAssert.True(VG.Tell(id, h), "жетон")
		END;
		r := ActorV.Drain();
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(300000), "тишина") END;
		Say("зёрна-кольцо", workers, tokens * (hops + 1), Stress.Now() - t0);
		IF workers > 0 THEN ActorV.StopWorkers END
	END BenchRing;

	PROCEDURE BenchRingPass (workers, n, tokens, hops: INTEGER);
	(* Кольцо с выгрузкой: на каждый шаг — подъём следующего зерна и выгрузка своего, оба на нитях. *)
		VAR j, r: INTEGER; h: HopP; t0: LONGINT; id: VG.Id;
	BEGIN
		ringBase := 60000 + workers * 1000; ringN := n;
		IF workers > 0 THEN Start(workers) END;
		t0 := Stress.Now();
		FOR j := 0 TO tokens - 1 DO
			VG.IdOf(acc, ringBase + j * n DIV tokens, id); h.left := hops; h.pad := 0;
			UnitAssert.True(VG.Tell(id, h), "жетон")
		END;
		r := ActorV.Drain();
		IF workers > 0 THEN UnitAssert.True(ActorV.Quiesce(300000), "тишина") END;
		Say("зёрна-кольцо-выгрузка", workers, tokens * (hops + 1), Stress.Now() - t0);
		IF workers > 0 THEN ActorV.StopWorkers END
	END BenchRingPass;

	PROCEDURE TestProcBench*;
		VAR n: INTEGER;
	BEGIN
		BenchRing(0, 256, 256, 400);
		n := 1; WHILE n <= 8 DO BenchRing(n, 256, 256, 400); n := n * 2 END;
		BenchTell(0, 256, 400, FALSE);
		n := 1; WHILE n <= 8 DO BenchTell(n, 256, 400, FALSE); n := n * 2 END;
		n := 1; WHILE n <= 8 DO BenchTell(n, 256, 400, TRUE); n := n * 2 END;
		BenchRingPass(0, 256, 256, 400);
		n := 1; WHILE n <= 8 DO BenchRingPass(n, 256, 256, 400); n := n * 2 END;
		BenchCycle(0, 2000, 20, FALSE);
		n := 1; WHILE n <= 8 DO BenchCycle(n, 2000, 20, FALSE); n := n * 2 END;
		n := 1; WHILE n <= 8 DO BenchCycle(n, 2000, 20, TRUE); n := n * 2 END
	END TestProcBench;

END Actor_devVGrainPar.
