MODULE Actor_devVSimNet;
(** Тесты провода ActorVSimNet: кадры ActorVNet идут по модельной сети ActorVSim (ADR 0130). Актор шлёт обычным путём
	(ActorVGrain.Tell чужому ключу, ActorVNet.Flush); кадр приходит получателю узла в модельное время, с задержкой,
	потерей, дублем, перестановкой, разрывом по зерну. Один процесс играет оба узла (как Actor_devVNet): получатель узла
	запоминает кадр, затем тест «становится» узлом-получателем и отдаёт кадр ActorVNet.Deliver. Порча ActorVSim.mutations —
	из среды SIM_MUT (0 — нет разрыва, 1 — доставка по постановке, 2 — потери нет). *)

	IMPORT SYSTEM, Os, ActorV, VG := ActorVGrain, VN := ActorVNet, Sim := ActorVSim, SN := ActorVSimNet, UnitAssert;

	CONST maxCap = 64;

	TYPE
		Acc = RECORD (VG.State) n, sum: INTEGER END;
		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Acc END;

	VAR
		accs: VG.Kind; mem: VG.MemStore; sample: Acc; none: VG.NoTemp;
		n: INTEGER;	(* принятых кадров *)
		len: ARRAY maxCap OF INTEGER;
		at: ARRAY maxCap OF LONGINT;	(* модельное время приёма *)
		buf: ARRAY maxCap OF POINTER TO ARRAY OF BYTE;
		wire: SN.Wire;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Add DO INC(s.n); INC(s.sum, m.x)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

	PROCEDURE Capture (IN b: ARRAY OF BYTE; l: INTEGER);
	BEGIN
		IF n < maxCap THEN
			len[n] := l; at[n] := Sim.Now();
			IF (buf[n] = NIL) OR (LEN(buf[n]) < l) THEN NEW(buf[n], l) END;
			IF l > 0 THEN SYSTEM.MOVE(SYSTEM.ADR(b[0]), SYSTEM.ADR(buf[n][0]), l) END;
			INC(n)
		END
	END Capture;

	PROCEDURE Drain;
		VAR k: INTEGER;
	BEGIN
		REPEAT k := ActorV.Run(-1) UNTIL ActorV.Ready() = 0
	END Drain;

	PROCEDURE Be (IN me, other: ARRAY OF CHAR);
	(* этот процесс — узел me, второй член — other (жив) *)
		VAR ch: BOOLEAN;
	BEGIN
		VN.Leave; VN.Join(me, wire); ch := VN.SetAlive(other, TRUE); ch := VN.Rebalance() >= 0
	END Be;

	PROCEDURE KeyOn (IN node: ARRAY OF CHAR; from: LONGINT): LONGINT;
		VAR o: VN.Name;
	BEGIN
		LOOP VN.OwnerOf(from, o); IF o = node THEN RETURN from END; INC(from) END
	END KeyOn;

	PROCEDURE State (IN id: VG.Id; OUT a: Acc);
		VAR g: Get; m: Add;
	BEGIN
		IF ~VG.With(id, g) THEN
			m.x := 0; UnitAssert.True(VG.Tell(id, m), "подъём"); Drain;
			UnitAssert.True(VG.With(id, g), "актор поднят"); DEC(g.a.n)
		END;
		a := g.a
	END State;

	PROCEDURE Setup*;
		VAR res: INTEGER; mut: LONGINT;
	BEGIN
		mut := Os.hook.EnvInt("SIM_MUT");
		IF mut >= 0 THEN Sim.mutations := {SHORT(mut)} ELSE Sim.mutations := {} END;
		IF accs = NIL THEN
			mem := VG.NewMemStore();
			VG.RegisterKind("vsnacc", sample, none, mem, accs, res); ASSERT(res = VG.ok, 100)
		END;
		wire := SN.New(0);
		Sim.Begin(1); SN.Clear; SN.Name(0, "A"); SN.Name(1, "B");
		Sim.Bind(1, Capture); n := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Drain; VN.Leave; Sim.Uninstall; Sim.mutations := {}
	END Teardown;

	PROCEDURE Letters (IN node: ARRAY OF CHAR; from: LONGINT; count, x: INTEGER): LONGINT;
	(* count писем ключу узла node; кадр уходит проводом (Flush). Пост: ключ. *)
		VAR key: LONGINT; id: VG.Id; m: Add; i, f: INTEGER;
	BEGIN
		key := KeyOn(node, from); VG.IdOf(accs, key, id);
		m.x := x;
		FOR i := 1 TO count DO UnitAssert.True(VG.Tell(id, m), "Tell чужому ключу") END;
		Drain; f := VN.Flush();
		RETURN key
	END Letters;

	PROCEDURE TestFrameArrivesInModelTime*;
		VAR key: LONGINT; id: VG.Id; a: Acc;
	BEGIN
		Sim.SetNet(5, 5, 0, 0);
		Be("A", "B");
		key := Letters("B", 1000, 100, 2); VG.IdOf(accs, key, id);
		UnitAssert.EqualInt(0, n, "кадр в пути");
		UnitAssert.EqualInt(1, Sim.Pending(), "в сети один кадр на сто писем");
		Sim.Advance(4);
		UnitAssert.EqualInt(0, n, "за 4 условных мс не дошёл");
		Sim.Advance(1);
		UnitAssert.EqualInt(1, n, "на 5-й мс дошёл");
		UnitAssert.True(at[0] = 5, "получатель позван в момент срока");
		Be("B", "A");
		VN.Deliver(buf[0]^, 0, len[0]); Drain;
		State(id, a);
		UnitAssert.EqualInt(100, a.n, "письма дошли через модельную сеть");
		UnitAssert.EqualInt(200, a.sum, "байты целы")
	END TestFrameArrivesInModelTime;

	PROCEDURE TestCutAndHealByWire*;
		VAR k: LONGINT;
	BEGIN
		Be("A", "B");
		Sim.Cut(0, 1, TRUE);
		k := Letters("B", 2000, 3, 1); Sim.Advance(10);
		UnitAssert.EqualInt(0, n, "кадр через разрыв не дошёл");
		UnitAssert.True(Sim.cutOff = 1, "разрыв посчитан");
		Sim.Cut(0, 1, FALSE);
		k := Letters("B", 2000, 3, 1); Sim.Advance(10);
		UnitAssert.EqualInt(1, n, "после снятия разрыва дошёл")
	END TestCutAndHealByWire;

	PROCEDURE TestLossAndDupAreSeeded*;
		VAR k: LONGINT; i, lost1, lost2, lost3: INTEGER;
	BEGIN
		Be("A", "B");
		Sim.SetNet(0, 0, 100, 0);
		k := Letters("B", 3000, 1, 1); Sim.Advance(1);
		UnitAssert.EqualInt(0, n, "потеря 100%: кадра нет");
		Sim.SetNet(0, 0, 0, 100); n := 0;
		k := Letters("B", 3000, 1, 1); Sim.Advance(1);
		UnitAssert.EqualInt(2, n, "дубль 100%: кадр дважды");
		(* потеря 50% по зерну: то же зерно — те же потери *)
		Sim.Begin(5); Sim.Bind(1, Capture); Sim.SetNet(0, 0, 50, 0); n := 0;
		FOR i := 1 TO 20 DO k := Letters("B", 3000, 1, 1) END; Sim.Advance(1); lost1 := n;
		Sim.Begin(5); Sim.Bind(1, Capture); Sim.SetNet(0, 0, 50, 0); n := 0;
		FOR i := 1 TO 20 DO k := Letters("B", 3000, 1, 1) END; Sim.Advance(1); lost2 := n;
		Sim.Begin(6); Sim.Bind(1, Capture); Sim.SetNet(0, 0, 50, 0); n := 0;
		FOR i := 1 TO 20 DO k := Letters("B", 3000, 1, 1) END; Sim.Advance(1); lost3 := n;
		UnitAssert.EqualInt(lost1, lost2, "то же зерно — столько же дошло");
		UnitAssert.True((lost1 > 0) & (lost1 < 20), "половина потеряна");
		UnitAssert.True(lost1 # lost3, "другое зерно — другие потери")
	END TestLossAndDupAreSeeded;

	PROCEDURE TestJitterReordersFrames*;
	(* первый кадр — одно письмо, второй — два (длиннее); пришёл длинный первым — кадры переставлены *)
		VAR k: LONGINT; s: LONGINT; found: BOOLEAN;
	BEGIN
		Be("A", "B"); found := FALSE;
		FOR s := 1 TO 30 DO
			Sim.Begin(s); Sim.Bind(1, Capture); Sim.SetNet(1, 50, 0, 0); n := 0;
			k := Letters("B", 4000, 1, 1); k := Letters("B", 4000, 2, 2);
			Sim.Advance(60);
			IF (n = 2) & (len[0] > len[1]) THEN found := TRUE END
		END;
		UnitAssert.True(found, "разброс задержек приводит кадры не в порядке отправки");
		UnitAssert.True(Sim.Now() >= 60, "время ведёт водитель")
	END TestJitterReordersFrames;

	PROCEDURE TestEqualDelaysKeepFrameOrder*;
		VAR k: LONGINT; s: LONGINT; ok: BOOLEAN;
	BEGIN
		Be("A", "B"); ok := TRUE;
		FOR s := 1 TO 10 DO
			Sim.Begin(s); Sim.Bind(1, Capture); Sim.SetNet(7, 7, 0, 0); n := 0;
			k := Letters("B", 4000, 1, 1); k := Letters("B", 4000, 2, 2);
			Sim.Advance(7);
			IF (n # 2) OR (len[0] > len[1]) THEN ok := FALSE END
		END;
		UnitAssert.True(ok, "равные задержки — порядок отправки")
	END TestEqualDelaysKeepFrameOrder;

	PROCEDURE TestUnknownNodeAndUnboundAreCounted*;
		VAR k: LONGINT; ch: BOOLEAN; before: LONGINT;
	BEGIN
		Be("A", "C");
		before := VN.dropped;
		k := Letters("C", 5000, 1, 1);
		UnitAssert.True(VN.dropped > before, "узел без имени в сети: провод отказал, ActorVNet посчитал потерю");
		UnitAssert.True(SN.refused = 1, "отказ посчитан проводом");
		SN.Name(2, "C"); Sim.Advance(1);
		k := Letters("C", 5000, 1, 1); Sim.Advance(1);
		UnitAssert.EqualInt(1, Sim.unbound, "узел без получателя: кадр доставлен в пустоту и посчитан")
	END TestUnknownNodeAndUnboundAreCounted;

	PROCEDURE TestOversizeFrameRefused*;
		VAR b: ARRAY Sim.frameBytes + 1 OF BYTE;
	BEGIN
		UnitAssert.True(~Sim.SendFrame(0, 1, b, Sim.frameBytes + 1), "кадр больше предела отвергнут");
		UnitAssert.True(Sim.SendFrame(0, 1, b, Sim.frameBytes), "кадр в предел принят")
	END TestOversizeFrameRefused;

END Actor_devVSimNet.
