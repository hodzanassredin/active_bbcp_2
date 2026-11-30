MODULE Actor_devReliable;
(** Надёжная доставка ActorReliable на сети ActorNetMem под ActorSim.

	Два узла, отправитель на A, получатель и адресат на B. Сеть теряет,
	дублирует, задерживает и переставляет кадры по плану от зерна;
	адресат записывает номера писем в порядке прихода. Свойства: каждое
	письмо доходит один раз и по порядку (TestLossy — двадцать зёрен);
	доставка переживает разрыв связи (TestReconnect) и новое воплощение
	отправителя (TestSenderRestart); окно и число повторов ограничены,
	недоставленное возвращается владельцу (TestGiveUp, TestWindowFull);
	память получателя об отправителях ограничена (TestLinksBounded).
	Порчи mutNoDedup, mutNoRetry, mutNoOrder, mutNoEpoch и mutNoBase
	обязаны ломать те же проверки. *)

	IMPORT Services, Tasks, Strings, Stores, UnitAssert,
		ActorCore, ActorNet, ActorNetMem, ActorSim, ActorReliable;

	CONST
		maxGot = 4096;

	TYPE
		Num = POINTER TO RECORD (ActorNet.Msg) n: INTEGER END;

		Sink = POINTER TO RECORD (ActorCore.Actor) END;
		Owner = POINTER TO RECORD (ActorCore.Actor) END;

		Driver = POINTER TO RECORD (Tasks.Task) body: PROCEDURE END;

	VAR
		gen: INTEGER;
		net: ActorNetMem.Net;
		na, nb: ActorNet.Node;
		sink, owner: ActorCore.Ref;
		snd: ActorReliable.Sender; rcv: ActorReliable.Receiver;
		to: ActorCore.Ref;
		got: ARRAY maxGot OF INTEGER; nGot: INTEGER;	(* номера у адресата по порядку прихода *)
		back: ARRAY maxGot OF INTEGER; backWhy: ARRAY maxGot OF INTEGER; nBack: INTEGER;	(* возвращено владельцу *)
		driverDone: BOOLEAN;
		runOk: BOOLEAN; runMsg: ARRAY 256 OF CHAR;
		seedCur: LONGINT;
		dupsSeen, resentSeen, gapsSeen: LONGINT;	(* сумма по зёрнам: сбои действительно были *)

	(* --- письма и акторы ---------------------------------------------------------- *)

	PROCEDURE (m: Num) Write- (VAR wr: Stores.Writer);
	BEGIN wr.WriteInt(m.n) END Write;

	PROCEDURE (m: Num) Read- (VAR rd: Stores.Reader);
	BEGIN rd.ReadInt(m.n) END Read;

	PROCEDURE NewNum (n: INTEGER): Num;
		VAR m: Num;
	BEGIN NEW(m); m.n := n; RETURN m END NewNum;

	PROCEDURE (s: Sink) Receive (c: ActorCore.Context; m: ActorCore.Msg);
	BEGIN
		WITH m: Num DO
			IF nGot < maxGot THEN got[nGot] := m.n END;
			INC(nGot)
		ELSE
		END
	END Receive;

	PROCEDURE NewSink (): ActorCore.Actor;
		VAR s: Sink;
	BEGIN NEW(s); RETURN s END NewSink;

	PROCEDURE (o: Owner) Receive (c: ActorCore.Context; m: ActorCore.Msg);
	BEGIN
		WITH m: ActorReliable.Undelivered DO
			IF nBack < maxGot THEN
				back[nBack] := m.m(Num).n; backWhy[nBack] := m.reason
			END;
			INC(nBack)
		ELSE
		END
	END Receive;

	PROCEDURE NewOwner (): ActorCore.Actor;
		VAR o: Owner;
	BEGIN NEW(o); RETURN o END NewOwner;

	(* --- обвязка ------------------------------------------------------------------ *)

	PROCEDURE (d: Driver) Run;
	BEGIN
		d.body; driverDone := TRUE
	END Run;

	PROCEDURE Drive (body: PROCEDURE; ms: LONGINT): BOOLEAN;
		VAR d: Driver; t: LONGINT;
	BEGIN
		driverDone := FALSE; NEW(d); d.body := body; Tasks.Start(d);
		t := Services.Ticks();
		WHILE ~driverDone & (Services.Ticks() - t <= ms) DO Services.actionHook.Step END;
		RETURN driverDone
	END Drive;

	PROCEDURE Fail (IN what: ARRAY OF CHAR);
	(* первая причина и состояние связи в этот миг *)
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		IF runOk THEN
			runOk := FALSE; runMsg := what$;
			Strings.IntToString(nGot, d); runMsg := runMsg + " (получено " + d;
			Strings.IntToString(snd.acked, d); runMsg := runMsg + ", подтверждено " + d;
			Strings.IntToString(snd.pending, d); runMsg := runMsg + ", в окне " + d;
			Strings.IntToString(snd.resent, d); runMsg := runMsg + ", повторов " + d;
			Strings.IntToString(rcv.duplicates, d); runMsg := runMsg + ", дублей " + d;
			Strings.IntToString(ActorNetMem.Pending(net), d); runMsg := runMsg + ", в пути " + d + ")"
		END
	END Fail;

	PROCEDURE Pump (k: INTEGER);
		VAR i: INTEGER;
	BEGIN
		IF ActorSim.Drain(100000) THEN END;
		FOR i := 1 TO k DO	(* шаг сети — один кадр; акторы дорабатывают всё, что он вызвал *)
			IF ActorNetMem.Pump(net) THEN END;
			IF ActorSim.Drain(100000) THEN END
		END
	END Pump;

	PROCEDURE Round;
	(* один тик отправителя и немного сетевого времени *)
	BEGIN
		ActorReliable.Tick(snd); Pump(24)
	END Round;

	PROCEDURE Rounds (k: INTEGER);
		VAR i: INTEGER;
	BEGIN FOR i := 1 TO k DO Round END END Rounds;

	PROCEDURE NodeName (IN base: ARRAY OF CHAR; OUT s: ActorCore.Name);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(gen, d); s := base$ + d$
	END NodeName;

	PROCEDURE Setup (seed: LONGINT; window, retryTicks, maxRetries: INTEGER);
		VAR s: ActorCore.Name; cap: ARRAY 256 OF CHAR;
	BEGIN
		INC(gen); nGot := 0; nBack := 0; runOk := TRUE; runMsg := "";
		ActorSim.Install; net := ActorNetMem.New(seed);
		NodeName("RA", s); na := ActorNet.New(s, net, 11); ActorNetMem.Add(net, na);
		NodeName("RB", s); nb := ActorNet.New(s, net, 22); ActorNetMem.Add(net, nb);
		s := nb.name$ + "/sink"; sink := ActorCore.Spawn(NIL, ActorCore.NewProps(NewSink), s);
		s := na.name$ + "/owner"; owner := ActorCore.Spawn(NIL, ActorCore.NewProps(NewOwner), s);
		rcv := ActorReliable.NewReceiver(nb, "r", sink);
		ActorNet.Export(nb, rcv.ref, cap); to := ActorNet.Import(na, cap);
		snd := ActorReliable.NewSender(na, "s", to, owner, window, retryTicks, maxRetries, 0);
		Pump(16)
	END Setup;

	PROCEDURE Teardown;
	BEGIN
		ActorReliable.mutations := {};
		net.plan.loss := 0; net.plan.dup := 0; net.plan.delay := 0; net.plan.reorder := FALSE;
		ActorReliable.StopSender(snd); ActorReliable.StopReceiver(rcv);
		ActorCore.StopActor(sink); ActorCore.StopActor(owner);
		Pump(64);
		ActorNet.Down(na); ActorNet.Down(nb);
		IF ActorSim.Drain(100000) THEN END
	END Teardown;

	PROCEDURE Feed (VAR sent: INTEGER; total, room: INTEGER);
	(* отдать отправителю новые письма, пока в окне есть room свободных мест *)
		VAR k: INTEGER;
	BEGIN
		k := 0;
		WHILE (sent < total) & (snd.pending + k < snd.window - room) & (k < 4) DO
			ActorReliable.Send(snd, NewNum(sent), owner); INC(sent); INC(k)
		END
	END Feed;

	PROCEDURE InOrder (from, count: INTEGER): BOOLEAN;
	(* адресат получил ровно count писем: from, from + 1, ... *)
		VAR i: INTEGER;
	BEGIN
		IF nGot # count THEN RETURN FALSE END;
		FOR i := 0 TO count - 1 DO
			IF got[i] # from + i THEN RETURN FALSE END
		END;
		RETURN TRUE
	END InOrder;

	(* --- потери, дубли, задержки и перестановки ----------------------------------- *)

	PROCEDURE LossyBody;
	(* 400 писем через сеть, которая теряет пятую часть кадров, десятую
	   дублирует, задерживает до шести шагов и переставляет. *)
		CONST total = 400;
		VAR sent, rounds: INTEGER;
	BEGIN
		Setup(seedCur, 32, 3, 1000000);
		net.plan.loss := 200; net.plan.dup := 100; net.plan.delay := 6; net.plan.reorder := TRUE;
		sent := 0; rounds := 0;
		WHILE ((sent < total) OR (snd.acked < total)) & (rounds < 6000) & (nGot <= total) DO
			Feed(sent, total, 0); Round; INC(rounds)
		END;
		IF snd.acked < total THEN Fail("не все письма подтверждены") END;
		IF nGot > total THEN Fail("адресат получил письмо дважды")
		ELSIF nGot < total THEN Fail("адресат получил не все письма")
		ELSIF ~InOrder(0, total) THEN Fail("порядок писем нарушен")
		END;
		IF snd.undelivered # 0 THEN Fail("письмо возвращено владельцу без причины") END;
		IF snd.pending # 0 THEN Fail("окно отправителя не пусто") END;
		INC(dupsSeen, rcv.duplicates); INC(resentSeen, snd.resent); INC(gapsSeen, rcv.gaps);
		Teardown
	END LossyBody;

	PROCEDURE Lossy (seed: LONGINT; mut: SET): BOOLEAN;
	BEGIN
		seedCur := seed; ActorReliable.mutations := mut;
		IF ~Drive(LossyBody, 60000) THEN runOk := FALSE; runMsg := "прогон завис" END;
		ActorReliable.mutations := {};
		RETURN runOk
	END Lossy;

	PROCEDURE TestLossy*;
	(* Двадцать зёрен: каждое письмо доходит один раз и по порядку. *)
		VAR seed: LONGINT; ok: BOOLEAN; d: ARRAY 24 OF CHAR;
	BEGIN
		dupsSeen := 0; resentSeen := 0; gapsSeen := 0; seed := 1; ok := TRUE;
		WHILE ok & (seed <= 20) DO
			ok := Lossy(seed, {});
			IF ~ok THEN Strings.IntToString(seed, d); UnitAssert.True(FALSE, "зерно " + d + ": " + runMsg) END;
			INC(seed)
		END;
		(* сбои были, иначе прогон ничего не проверил *)
		UnitAssert.True(resentSeen > 0, "ни одного повтора: потерь не было");
		UnitAssert.True(dupsSeen > 0, "ни одного дубля у получателя");
		UnitAssert.True(gapsSeen > 0, "ни одного пропуска у получателя")
	END TestLossy;

	PROCEDURE TestMutNoRetry*;
	BEGIN
		UnitAssert.True(~Lossy(1, {ActorReliable.mutNoRetry}), "порча mutNoRetry не поймана")
	END TestMutNoRetry;

	PROCEDURE TestMutNoOrder*;
	BEGIN
		UnitAssert.True(~Lossy(1, {ActorReliable.mutNoOrder}), "порча mutNoOrder не поймана")
	END TestMutNoOrder;

	(* --- потерянное подтверждение ------------------------------------------------- *)

	PROCEDURE AckLostBody;
	(* Письма дошли, подтверждения пропали: отправитель повторяет, получатель
	   узнаёт дубли и адресату их не отдаёт. *)
		VAR i, steps: INTEGER;
	BEGIN
		Setup(9, 8, 2, 1000000);
		FOR i := 0 TO 4 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		steps := 0;
		WHILE (nGot < 5) & (steps < 100) DO Pump(1); INC(steps) END;
		IF ~InOrder(0, 5) THEN Fail("письма не дошли") END;
		IF ActorNetMem.Pending(net) = 0 THEN Fail("подтверждений в пути нет") END;
		ActorNetMem.Drop(net);
		IF snd.acked # 0 THEN Fail("подтверждение дошло до потери") END;
		steps := 0;
		WHILE (snd.acked < 5) & (steps < 100) DO Round; INC(steps) END;
		IF snd.acked # 5 THEN Fail("повтор не подтверждён") END;
		IF snd.resent < 5 THEN Fail("отправитель не повторял") END;
		IF rcv.duplicates < 5 THEN Fail("получатель не увидел дублей") END;
		IF nGot > 5 THEN Fail("адресат получил письмо дважды")
		ELSIF ~InOrder(0, 5) THEN Fail("письма адресата изменились")
		END;
		Teardown
	END AckLostBody;

	PROCEDURE TestAckLost*;
	(* Потеря подтверждения даёт повтор, но не второе письмо адресату. *)
	BEGIN
		UnitAssert.True(Drive(AckLostBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestAckLost;

	PROCEDURE TestMutNoDedup*;
	BEGIN
		ActorReliable.mutations := {ActorReliable.mutNoDedup};
		UnitAssert.True(Drive(AckLostBody, 60000), "прогон завис");
		ActorReliable.mutations := {};
		UnitAssert.True(~runOk, "порча mutNoDedup не поймана")
	END TestMutNoDedup;

	(* --- разрыв связи ------------------------------------------------------------- *)

	PROCEDURE ReconnectBody;
	(* Связь рвётся посреди потока: кадры пропадают, оба узла получают Lost.
	   Отправитель продолжает принимать письма в окно; после восстановления
	   всё доходит один раз и по порядку. *)
		CONST total = 200;
		VAR sent, rounds, before: INTEGER;
	BEGIN
		Setup(7, 64, 3, 1000000);
		sent := 0; rounds := 0;
		WHILE (snd.acked < 50) & (rounds < 2000) DO
			IF sent < 50 THEN Feed(sent, 50, 0) END;
			Round; INC(rounds)
		END;
		IF ~InOrder(0, 50) THEN Fail("первые письма до разрыва") END;
		net.plan.loss := 1000;
		ActorNet.Lost(na, nb.name); ActorNet.Lost(nb, na.name);
		before := nGot;
		FOR rounds := 1 TO 100 DO Feed(sent, total, 0); Round END;	(* письма копятся в окне *)
		IF nGot # before THEN Fail("письмо дошло сквозь разрыв") END;
		IF snd.pending = 0 THEN Fail("в разрыве окно отправителя пусто: письма не принимались") END;
		IF snd.resent = 0 THEN Fail("в разрыве отправитель не повторял") END;
		net.plan.loss := 0;
		rounds := 0;
		WHILE ((sent < total) OR (snd.acked < total)) & (rounds < 4000) DO
			Feed(sent, total, 0); Round; INC(rounds)
		END;
		IF ~InOrder(0, total) THEN Fail("после разрыва письма потеряны, удвоены или переставлены") END;
		IF snd.undelivered # 0 THEN Fail("письмо возвращено владельцу") END;
		Teardown
	END ReconnectBody;

	PROCEDURE TestReconnect*;
	(* Доставка переживает разрыв связи. *)
	BEGIN
		UnitAssert.True(Drive(ReconnectBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestReconnect;

	PROCEDURE TestMutReconnectNoRetry*;
	BEGIN
		ActorReliable.mutations := {ActorReliable.mutNoRetry};
		UnitAssert.True(Drive(ReconnectBody, 60000), "прогон завис");
		ActorReliable.mutations := {};
		UnitAssert.True(~runOk, "порча mutNoRetry не поймана")
	END TestMutReconnectNoRetry;

	(* --- новое воплощение отправителя --------------------------------------------- *)

	PROCEDURE RestartBody;
	(* Отправитель остановлен и создан заново с тем же именем: номера идут
	   с нуля, воплощение новое. Получатель начинает счёт заново, а не
	   принимает новые письма за дубли прежних. *)
		VAR sent, rounds: INTEGER; old: LONGINT;
	BEGIN
		Setup(3, 16, 3, 1000000);
		sent := 0; rounds := 0;
		WHILE (snd.acked < 30) & (rounds < 2000) DO Feed(sent, 30, 0); Round; INC(rounds) END;
		IF ~InOrder(0, 30) THEN Fail("письма первого воплощения") END;
		old := snd.epoch;
		ActorReliable.StopSender(snd); Pump(64);
		snd := ActorReliable.NewSender(na, "s", to, owner, 16, 3, 1000000, 0);
		IF snd.epoch <= old THEN Fail("воплощение отправителя не выросло") END;
		rounds := 0;
		WHILE (snd.acked < 30) & (rounds < 2000) DO Feed(sent, 60, 0); Round; INC(rounds) END;
		IF ~InOrder(0, 60) THEN Fail("письма нового воплощения потеряны или переставлены") END;
		Teardown
	END RestartBody;

	PROCEDURE TestSenderRestart*;
	(* Новое воплощение отправителя: письма идут дальше, прежние не повторяются. *)
	BEGIN
		UnitAssert.True(Drive(RestartBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestSenderRestart;

	PROCEDURE TestMutNoEpoch*;
	BEGIN
		ActorReliable.mutations := {ActorReliable.mutNoEpoch};
		UnitAssert.True(Drive(RestartBody, 60000), "прогон завис");
		ActorReliable.mutations := {};
		UnitAssert.True(~runOk, "порча mutNoEpoch не поймана")
	END TestMutNoEpoch;

	(* --- новый получатель --------------------------------------------------------- *)

	PROCEDURE ReceiverRestartBody;
	(* Получатель остановлен и создан заново (память о связях потеряна), пока
	   в окне отправителя лежат неподтверждённые письма. Новый получатель
	   начинает с края окна отправителя: подтверждённое раньше не приходит
	   снова, письма окна доходят по порядку. *)
		VAR i, rounds: INTEGER;
	BEGIN
		Setup(4, 16, 3, 1000000);
		FOR i := 0 TO 9 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		rounds := 0;
		WHILE (snd.acked < 10) & (rounds < 500) DO Round; INC(rounds) END;
		IF ~InOrder(0, 10) THEN Fail("письма до перезапуска") END;
		net.plan.loss := 1000;
		FOR i := 10 TO 19 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		Rounds(10);
		ActorReliable.StopReceiver(rcv); Pump(8);
		rcv := ActorReliable.NewReceiver(nb, "r", sink);
		net.plan.loss := 0;
		rounds := 0;
		WHILE (snd.acked < 20) & (rounds < 500) DO Round; INC(rounds) END;
		IF snd.acked # 20 THEN Fail("письма окна не подтверждены новым получателем") END;
		IF ~InOrder(0, 20) THEN Fail("новый получатель: письма потеряны, удвоены или переставлены") END;
		IF rcv.delivered # 10 THEN Fail("новый получатель отдал не десять писем") END;
		Teardown
	END ReceiverRestartBody;

	PROCEDURE TestReceiverRestart*;
	(* Новый получатель продолжает с края окна отправителя. *)
	BEGIN
		UnitAssert.True(Drive(ReceiverRestartBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestReceiverRestart;

	(* --- пределы: повторы и окно -------------------------------------------------- *)

	PROCEDURE GiveUpBody;
	(* Получатель недоступен дольше maxRetries повторов: письма возвращаются
	   владельцу, окно освобождается, а получатель после восстановления не
	   ждёт брошенных номеров. *)
		VAR i, rounds: INTEGER;
	BEGIN
		Setup(5, 8, 2, 3);
		FOR i := 0 TO 2 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		rounds := 0;
		WHILE (snd.acked < 3) & (rounds < 500) DO Round; INC(rounds) END;
		IF ~InOrder(0, 3) THEN Fail("письма до разрыва") END;
		net.plan.loss := 1000;
		FOR i := 3 TO 5 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		Rounds(40);	(* 3 повтора через 2 тика — и письмо брошено *)
		IF nBack # 3 THEN Fail("владелец получил не три возврата")
		ELSE
			FOR i := 0 TO 2 DO
				IF (back[i] # 3 + i) OR (backWhy[i] # ActorReliable.lost) THEN Fail("возвращено не то письмо или не та причина") END
			END
		END;
		IF snd.pending # 0 THEN Fail("брошенные письма занимают окно") END;
		IF snd.resent # 9 THEN Fail("повторов не три на письмо") END;
		net.plan.loss := 0;
		FOR i := 6 TO 8 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		rounds := 0;
		WHILE (snd.acked < 6) & (rounds < 500) DO Round; INC(rounds) END;
		IF nGot # 6 THEN Fail("после возврата письма не дошли: получатель ждёт брошенный номер")
		ELSIF (got[3] # 6) OR (got[4] # 7) OR (got[5] # 8) THEN Fail("после возврата порядок нарушен")
		END;
		IF nBack # 3 THEN Fail("лишний возврат") END;
		Teardown
	END GiveUpBody;

	PROCEDURE TestGiveUp*;
	(* Число повторов ограничено; недоставленное возвращается владельцу. *)
	BEGIN
		UnitAssert.True(Drive(GiveUpBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestGiveUp;

	PROCEDURE TestMutNoBase*;
	BEGIN
		ActorReliable.mutations := {ActorReliable.mutNoBase};
		UnitAssert.True(Drive(GiveUpBody, 60000), "прогон завис");
		ActorReliable.mutations := {};
		UnitAssert.True(~runOk, "порча mutNoBase не поймана")
	END TestMutNoBase;

	PROCEDURE WindowBody;
	(* Окно ограничено: письмо сверх окна сразу возвращается владельцу. *)
		VAR i, rounds: INTEGER;
	BEGIN
		Setup(6, 4, 3, 1000000);
		net.plan.loss := 1000;
		FOR i := 0 TO 9 DO ActorReliable.Send(snd, NewNum(i), owner) END;
		Rounds(10);
		IF snd.pending # 4 THEN Fail("в окне не четыре письма") END;
		IF nBack # 6 THEN Fail("владелец получил не шесть возвратов")
		ELSE
			FOR i := 0 TO 5 DO
				IF (back[i] # 4 + i) OR (backWhy[i] # ActorReliable.full) THEN Fail("возвращено не то письмо или не та причина") END
			END
		END;
		net.plan.loss := 0;
		rounds := 0;
		WHILE (snd.acked < 4) & (rounds < 500) DO Round; INC(rounds) END;
		IF ~InOrder(0, 4) THEN Fail("письма из окна не дошли") END;
		Teardown
	END WindowBody;

	PROCEDURE TestWindowFull*;
	BEGIN
		UnitAssert.True(Drive(WindowBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestWindowFull;

	(* --- предел памяти получателя ------------------------------------------------- *)

	PROCEDURE LinksBody;
	(* Отправителей больше, чем получатель помнит: лишним он не отвечает и
	   их писем не отдаёт; память не растёт. *)
		CONST extra = 3;
		VAR s: ARRAY ActorReliable.maxLinks + extra OF ActorReliable.Sender; i, k: INTEGER;
			name: ARRAY 16 OF CHAR;
	BEGIN
		Setup(8, 4, 3, 2);
		FOR i := 0 TO LEN(s) - 1 DO
			Strings.IntToString(i, name);
			s[i] := ActorReliable.NewSender(na, "m" + name, to, owner, 4, 3, 2, 0);
			ActorReliable.Send(s[i], NewNum(i), owner);
			Pump(24)
		END;
		FOR k := 1 TO 20 DO
			FOR i := 0 TO LEN(s) - 1 DO ActorReliable.Tick(s[i]) END;
			Pump(400)
		END;
		IF nGot # ActorReliable.maxLinks THEN Fail("доставлено не maxLinks писем") END;
		IF rcv.links # ActorReliable.maxLinks THEN Fail("связей в памяти не maxLinks") END;
		IF rcv.refused < extra THEN Fail("кадры лишних отправителей не отброшены") END;
		IF nBack # extra THEN Fail("лишние отправители не вернули письма владельцу") END;
		FOR i := 0 TO LEN(s) - 1 DO ActorReliable.StopSender(s[i]) END;
		Teardown
	END LinksBody;

	PROCEDURE TestLinksBounded*;
	BEGIN
		UnitAssert.True(Drive(LinksBody, 60000), "прогон завис");
		UnitAssert.True(runOk, runMsg)
	END TestLinksBounded;

END Actor_devReliable.
