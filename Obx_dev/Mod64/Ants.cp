MODULE Obx_devAnts;
(** Тесты ObxAnts на ActorVGrain и кластер в процессах (ADR 0095).

	Без процессов: шаг муравья (Next) — поле, соседняя клетка, еда и
	гнездо; раскладка муравьёв по стадам; Go с чужим счётчиком не шагает
	(порча mutNoFence ловится); гнездо считает повтор Food один раз (порча
	mutNestAdds ловится); выгрузка стад и переезд снимка (TakeOut, PutIn)
	не меняют путь: принесённое равно пути без них (Replay), еда в гнезде —
	сумме принесённого (порча mutNoFood ловится).

	Cluster — кластер в процессах через Os (ProcLaunch, ProcAlive,
	ProcKill; Linux и Windows): три узла ObxAntsNode, вступают N3 и N4,
	N1 убит, N3 выходит, пауза, сверка пути (с --REMOTE после N4 вступает
	N6 на второй машине, его запускает программа --REMOTEEXEC); печатает «ObxAntsCluster: ok»
	или «ObxAntsCluster: FAIL …». Его зовёт tools/test-ants.sh. Check —
	сверка файла check.txt по Replay (для ручного разбора каталога).

	С --TLS=1 и --ROTATE=1 (ADR 0103): у N0 на место сертификата и ключа кладутся вторые (CERTDIR/N0-next.pem,
	N0-next.key), сигнал DIR/signal заставляет узлы перечитать свои файлы; открытые соединения доживают со старым
	сертификатом. Затем старый номер N0 попадает в список отозванных (CERTDIR/revoke-old-N0.txt → revoked.txt):
	живые соединения со старым сертификатом рвутся, узлы соединяются заново — с новым. Дальше сценарий идёт
	обычным порядком. С --TLS=1 и --REVOKE=1: в список отозванных попадает сертификат N2
	(CERTDIR/revoke-N2.txt → revoked.txt) — N0 и N1 рвут соединения с N2 и не принимают новых; на этом сценарий
	кончается. С --CRL=1 (ADR 0111) отзыв идёт не списком номеров, а CRL: CERTDIR/crl-<узел>.pem на место CERTDIR/crl.pem
	(с --ICA=1 — CRL промежуточного центра crl-ica-<узел>.pem; сертификаты узлов с цепочкой центра подкладывает
	tools/test-ants.sh). --TLSMUT=<число> передаётся узлам (порчи ActorVTls). *)

	IMPORT Os, Dialog, Console, Strings, UnitAssert, ActorV, VG := ActorVGrain, ObxAnts, ObxAntsNode;

	CONST
		slots = ObxAntsNode.slots;

	VAR
		store: VG.MemStore;
		(* кластер *)
		dir: ARRAY 512 OF CHAR;
		args: ARRAY 4096 OF CHAR;
		remoteExec: ARRAY 1024 OF CHAR;
		secure: BOOLEAN;	(* "" — второй машины нет *)
		pid: ARRAY slots OF INTEGER;
		text: ObxAntsNode.Text;
		cNode, cSteps, cN, cBrought, cCount: ARRAY ObxAnts.maxHerds OF INTEGER;
		before, after: ARRAY ObxAnts.maxHerds OF INTEGER;	(* шаги стад: снимок до и после *)
		bNode, aNode: ARRAY ObxAnts.maxHerds OF INTEGER;
		failed: BOOLEAN; why: ARRAY 256 OF CHAR;
		meas: ARRAY 1024 OF CHAR;

	(* --- шаг ----------------------------------------------------------------- *)

	PROCEDURE TestRandStable*;
	(** Число зависит только от муравья, шага и соли и лежит в 0 .. 65536. *)
		VAR a, s, r: INTEGER; same, range, differ: BOOLEAN;
	BEGIN
		same := TRUE; range := TRUE; differ := FALSE;
		FOR a := 0 TO 40 DO
			FOR s := 0 TO 200 DO
				r := ObxAnts.Rand(a, s, 0);
				IF r # ObxAnts.Rand(a, s, 0) THEN same := FALSE END;
				IF (r < 0) OR (r > 65536) THEN range := FALSE END;
				IF r # ObxAnts.Rand(a, s + 1, 0) THEN differ := TRUE END
			END
		END;
		UnitAssert.True(same, "same input, same number");
		UnitAssert.True(range, "number in range");
		UnitAssert.True(differ, "steps differ");
		UnitAssert.True(ObxAnts.Rand(1000000, 2000000000, 3) >= 0, "large input does not overflow")
	END TestRandStable;

	PROCEDURE TestNextStaysOnField*;
	(** Шаг ведёт в соседнюю клетку поля или оставляет на месте. *)
		VAR a, s, x, y, nx, ny: INTEGER; carry, nc, got, inside, near: BOOLEAN;
	BEGIN
		inside := TRUE; near := TRUE;
		FOR a := 0 TO 31 DO
			ObxAnts.Start(a * 31337, x, y); carry := FALSE;
			IF (x < 0) OR (x >= ObxAnts.size) OR (y < 0) OR (y >= ObxAnts.size) THEN inside := FALSE END;
			FOR s := 1 TO 1000 DO
				ObxAnts.Next(a, s, x, y, carry, nx, ny, nc, got);
				IF (nx < 0) OR (nx >= ObxAnts.size) OR (ny < 0) OR (ny >= ObxAnts.size) THEN inside := FALSE END;
				IF (ABS(nx - x) > 1) OR (ABS(ny - y) > 1) THEN near := FALSE END;
				x := nx; y := ny; carry := nc
			END
		END;
		UnitAssert.True(inside, "cell on the field");
		UnitAssert.True(near, "neighbour cell")
	END TestNextStaysOnField;

	PROCEDURE TestNextCarriesFood*;
	(** Муравей берёт еду рядом со своим местом, несёт её и отдаёт только в
		гнезде; за 1000 шагов каждый приносит еду не раз. *)
		VAR a, s, x, y, nx, ny, px, py, n: INTEGER; carry, nc, got, atNest, atPlace, drops, all: BOOLEAN;
	BEGIN
		atNest := TRUE; atPlace := TRUE; drops := TRUE; all := TRUE;
		FOR a := 0 TO 31 DO
			x := ObxAnts.nest; y := ObxAnts.nest; carry := FALSE; n := 0;
			ObxAnts.Place(a, px, py);
			FOR s := 1 TO 1000 DO
				ObxAnts.Next(a, s, x, y, carry, nx, ny, nc, got);
				IF got THEN
					INC(n);
					IF ~carry OR nc THEN drops := FALSE END;
					IF (nx # ObxAnts.nest) OR (ny # ObxAnts.nest) THEN atNest := FALSE END
				ELSIF carry & ~nc THEN drops := FALSE	(* еда пропала не в гнезде *)
				END;
				IF ~carry & nc & ((ABS(nx - px) > 1) OR (ABS(ny - py) > 1)) THEN atPlace := FALSE END;
				x := nx; y := ny; carry := nc
			END;
			IF n < 2 THEN all := FALSE END
		END;
		UnitAssert.True(atPlace, "food taken next to the place");
		UnitAssert.True(atNest, "food brought to the nest cell");
		UnitAssert.True(drops, "food leaves the ant only at the nest");
		UnitAssert.True(all, "every ant brings food more than once")
	END TestNextCarriesFood;

	(* --- стада, событие и снимок ---------------------------------------------- *)

	PROCEDURE TestHerdSizes*;
	(** Каждый муравей попадает ровно в одно стадо: размеры стад в сумме
		дают число муравьёв и отличаются не больше чем на единицу. *)
		VAR h, sum, min, max: INTEGER;
	BEGIN
		ObxAnts.Configure(1000003, 1000);
		sum := 0; min := MAX(INTEGER); max := 0;
		FOR h := 0 TO 999 DO
			INC(sum, ObxAnts.Size(h));
			IF ObxAnts.Size(h) < min THEN min := ObxAnts.Size(h) END;
			IF ObxAnts.Size(h) > max THEN max := ObxAnts.Size(h) END
		END;
		UnitAssert.EqualInt(1000003, sum, "sizes sum to the ants");
		UnitAssert.True(max - min <= 1, "sizes differ by one at most");
		UnitAssert.EqualInt(1001, ObxAnts.Size(0), "first herds take the rest");
		UnitAssert.EqualInt(1000, ObxAnts.Size(999), "last herd");
		ObxAnts.Configure(7, 7);
		UnitAssert.EqualInt(1, ObxAnts.Size(3), "one ant per herd")
	END TestHerdSizes;

	(* --- стада и гнездо на ActorVGrain ---------------------------------------- *)

	PROCEDURE Setup (nAnts, nHerds: INTEGER);
	(* виды — один раз на процесс, в памяти; стада и гнездо прежнего теста забыты (TakeOut выгружает и стирает снимок) *)
		VAR h, k, len, ver: INTEGER; id: VG.Id; ok: BOOLEAN; b: ARRAY 8192 OF BYTE;
	BEGIN
		ObxAnts.mutations := {};
		IF ObxAnts.herdKind = NIL THEN store := VG.NewMemStore(); ObxAnts.Register(store, store) END;
		k := ActorV.Run(-1);
		FOR h := 0 TO ObxAnts.maxHerds - 1 DO
			ObxAnts.HerdId(h, id); ok := VG.TakeOut(ObxAnts.herdKind, id.key, b, len, ver)
		END;
		ObxAnts.NestId(id); ok := VG.TakeOut(ObxAnts.nestKind, id.key, b, len, ver);
		k := ActorV.Run(-1);
		ObxAnts.Configure(nAnts, nHerds)
	END Setup;

	PROCEDURE Herd (h: INTEGER; OUT v: ObxAnts.HerdView): BOOLEAN;
		VAR id: VG.Id;
	BEGIN
		ObxAnts.HerdId(h, id); RETURN VG.With(id, v)
	END Herd;

	PROCEDURE GoTwice (): BOOLEAN;
	(* Go с тем же счётчиком дважды: стадо шагает один раз *)
		VAR id: VG.Id; g: ObxAnts.Go; v: ObxAnts.HerdView; k: INTEGER; ok: BOOLEAN;
	BEGIN
		ObxAnts.HerdId(0, id); g.round := 0;
		ok := VG.Tell(id, g) & VG.Tell(id, g); k := ActorV.Run(-1);
		RETURN ok & Herd(0, v) & (v.h.steps = 1) & (v.h.ignored = 1)
	END GoTwice;

	PROCEDURE TestGoFence*;
	(** Повтор письма Go лишнего шага не делает; порча mutNoFence ловится. *)
	BEGIN
		Setup(60, 6);
		UnitAssert.True(GoTwice(), "one step for two letters");
		Setup(60, 6); ObxAnts.mutations := {ObxAnts.mutNoFence};
		UnitAssert.True(~GoTwice(), "mutNoFence is caught");
		ObxAnts.mutations := {}
	END TestGoFence;

	PROCEDURE FoodTwice (): BOOLEAN;
		VAR id: VG.Id; f: ObxAnts.Food; k: INTEGER; ok: BOOLEAN;
	BEGIN
		ObxAnts.NestId(id); f.herd := 3; f.count := 5;
		ok := VG.Tell(id, f) & VG.Tell(id, f); f.count := 4; ok := ok & VG.Tell(id, f);
		f.herd := 4; f.count := 2; ok := ok & VG.Tell(id, f);
		k := ActorV.Run(-1);
		RETURN ok & (ObxAnts.Total() = 7)
	END FoodTwice;

	PROCEDURE TestNestCountsOnce*;
	(** Гнездо берёт от стада наибольшее число: повтор и старое письмо счёт не меняют;
		порча mutNestAdds ловится. *)
	BEGIN
		Setup(60, 6);
		UnitAssert.True(FoodTwice(), "nest total 7");
		Setup(60, 6); ObxAnts.mutations := {ObxAnts.mutNestAdds};
		UnitAssert.True(~FoodTwice(), "mutNestAdds is caught");
		ObxAnts.mutations := {}
	END TestNestCountsOnce;

	PROCEDURE Journey (move: BOOLEAN): BOOLEAN;
	(* 30 обходов, выгрузка всех стад (move — ещё и переезд снимка TakeOut/PutIn), 30 обходов:
	   принесённое каждым стадом равно пути без выгрузок, еда в гнезде — сумме *)
		VAR h, k, len, ver, steps, brought, bad: INTEGER; id: VG.Id; ok: BOOLEAN; b: ARRAY 8192 OF BYTE;
	BEGIN
		ObxAnts.Walk(30);
		FOR h := 0 TO ObxAnts.herds - 1 DO
			ObxAnts.HerdId(h, id); ok := VG.Passivate(id);
			IF move & VG.TakeOut(ObxAnts.herdKind, id.key, b, len, ver) THEN ok := VG.PutIn(ObxAnts.herdKind, id.key, b, len, ver) END
		END;
		k := ActorV.Run(-1);
		ObxAnts.Walk(30);
		ObxAnts.Sum(steps, brought, bad);
		RETURN (bad = 0) & (steps = 60 * ObxAnts.herds) & (brought > 0) & (ObxAnts.Total() = brought)
	END Journey;

	PROCEDURE TestPassivateKeepsPath*;
	(** Выгрузка и подъём стада не меняют его путь; еда в гнезде равна принесённому. *)
	BEGIN
		Setup(1200, 12);
		UnitAssert.True(Journey(FALSE), "passivate and raise")
	END TestPassivateKeepsPath;

	PROCEDURE TestMoveKeepsPath*;
	(** Переезд снимка стада (TakeOut, PutIn — как при Rebalance) не меняет путь; муравей на актор. *)
	BEGIN
		Setup(60, 60);
		UnitAssert.True(Journey(TRUE), "move snapshots, ant per actor");
		Setup(5000, 5);
		UnitAssert.True(Journey(TRUE), "move snapshots, 1000 ants per herd")
	END TestMoveKeepsPath;

	PROCEDURE TestNoFoodCaught*;
	(** Порча mutNoFood (стадо не пишет гнезду) ловится той же проверкой. *)
	BEGIN
		Setup(1200, 12); ObxAnts.mutations := {ObxAnts.mutNoFood};
		UnitAssert.True(~Journey(FALSE), "mutNoFood is caught");
		ObxAnts.mutations := {}
	END TestNoFoodCaught;

	(* --- кластер в процессах ------------------------------------------------- *)

	PROCEDURE WInt (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END WInt;

	PROCEDURE Say (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr("ObxAntsCluster: "); Console.WriteStr(s); Console.WriteLn
	END Say;

	PROCEDURE Fail (IN s: ARRAY OF CHAR);
	BEGIN
		IF ~failed THEN failed := TRUE; why := s$ END
	END Fail;

	PROCEDURE Sleep (ms: INTEGER);
	BEGIN
		Os.hook.SleepUs(ms * 1000)
	END Sleep;

	PROCEDURE Status (i: INTEGER; IN key: ARRAY OF CHAR): INTEGER;
		VAR name: ARRAY 12 OF CHAR;
	BEGIN
		IF i < 0 THEN	(* сумма по N0..N2 *)
			RETURN Status(0, key) + Status(1, key) + Status(2, key)
		END;
		ObxAntsNode.NodeName(i, name);
		IF ~ObxAntsNode.GetText(dir, name + ".status", text^) THEN RETURN -1 END;
		RETURN ObxAntsNode.Field(text^, key)
	END Status;

	PROCEDURE Census (live: SET): INTEGER;
	(* стада живых узлов по файлам N<i>.ants; результат — муравьёв в стадах *)
		VAR i, h, pos, heads, s, n, b: INTEGER; name: ARRAY 12 OF CHAR;

		PROCEDURE Int (): INTEGER;
			VAR v: INTEGER;
		BEGIN
			WHILE (text[pos] = " ") OR (text[pos] = 0AX) DO INC(pos) END;
			IF (text[pos] < "0") OR (text[pos] > "9") THEN RETURN -1 END;
			v := 0;
			WHILE (text[pos] >= "0") & (text[pos] <= "9") DO v := v * 10 + ORD(text[pos]) - ORD("0"); INC(pos) END;
			RETURN v
		END Int;

	BEGIN
		FOR h := 0 TO ObxAnts.herds - 1 DO cCount[h] := 0; cNode[h] := -1; cSteps[h] := -1 END;
		heads := 0;
		FOR i := 0 TO slots - 1 DO
			IF i IN live THEN
				ObxAntsNode.NodeName(i, name);
				IF ObxAntsNode.GetText(dir, name + ".ants", text^) THEN
					pos := 0;
					LOOP
						h := Int(); IF h < 0 THEN EXIT END;
						s := Int(); n := Int(); b := Int();
						IF (h < ObxAnts.herds) & (b >= 0) THEN
							INC(cCount[h]); cNode[h] := i; cSteps[h] := s; cN[h] := n; cBrought[h] := b; INC(heads, n)
						END
					END
				END
			END
		END;
		RETURN heads
	END Census;

	PROCEDURE Count (live: SET): INTEGER;
		VAR i, k: INTEGER;
	BEGIN
		k := 0; FOR i := 0 TO slots - 1 DO IF i IN live THEN INC(k) END END;
		RETURN k
	END Count;

	PROCEDURE Settled (live: SET): BOOLEAN;
	(* каждый живой видит всех живых и вступил; каждое стадо водит ровно один узел; муравьёв — сколько задано *)
		VAR i, h, k: INTEGER;
	BEGIN
		k := Count(live);
		FOR i := 0 TO slots - 1 DO
			IF i IN live THEN
				IF (Status(i, "alive") # k) OR (Status(i, "joined") # 1) THEN RETURN FALSE END
			END
		END;
		IF Census(live) # ObxAnts.ants THEN RETURN FALSE END;
		FOR h := 0 TO ObxAnts.herds - 1 DO IF cCount[h] # 1 THEN RETURN FALSE END END;
		RETURN TRUE
	END Settled;

	PROCEDURE WaitSettled (live: SET; sec: INTEGER): BOOLEAN;
		VAR n, good: INTEGER;
	BEGIN
		n := sec * 10; good := 0;
		WHILE n > 0 DO
			IF Settled(live) THEN INC(good); IF good >= 2 THEN RETURN TRUE END ELSE good := 0 END;
			Sleep(100); DEC(n)
		END;
		RETURN FALSE
	END WaitSettled;

	PROCEDURE MinSteps (): INTEGER;
		VAR h, m: INTEGER;
	BEGIN
		m := MAX(INTEGER);
		FOR h := 0 TO ObxAnts.herds - 1 DO IF cSteps[h] < m THEN m := cSteps[h] END END;
		RETURN m
	END MinSteps;

	PROCEDURE WaitSteps (live: SET; min, sec: INTEGER): BOOLEAN;
		VAR n, h: INTEGER; all: BOOLEAN;
	BEGIN
		n := sec * 5;
		WHILE n > 0 DO
			h := Census(live); all := TRUE;
			FOR h := 0 TO ObxAnts.herds - 1 DO IF cCount[h] = 0 THEN all := FALSE END END;
			IF all & (MinSteps() >= min) THEN RETURN TRUE END;
			Sleep(200); DEC(n)
		END;
		RETURN FALSE
	END WaitSteps;

	PROCEDURE Shot (VAR st, nd: ARRAY OF INTEGER);
		VAR h: INTEGER;
	BEGIN
		FOR h := 0 TO ObxAnts.herds - 1 DO st[h] := cSteps[h]; nd[h] := cNode[h] END
	END Shot;

	PROCEDURE NotBack (): BOOLEAN;
		VAR h: INTEGER;
	BEGIN
		FOR h := 0 TO ObxAnts.herds - 1 DO IF after[h] < before[h] THEN RETURN FALSE END END;
		RETURN TRUE
	END NotBack;

	PROCEDURE Migrations (live: SET): INTEGER;
		VAR i, m: INTEGER;
	BEGIN
		m := 0; FOR i := 0 TO slots - 1 DO IF i IN live THEN INC(m, Status(i, "migrations")) END END;
		RETURN m
	END Migrations;

	PROCEDURE Note (IN key: ARRAY OF CHAR; a, b: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		meas := meas + " " + key + "="; Strings.IntToString(a, d); meas := meas + d;
		IF b >= 0 THEN Strings.IntToString(b, d); meas := meas + "/" + d + "ms" END
	END Note;

	PROCEDURE AddNode (i: INTEGER; live: SET): BOOLEAN;
	(* вступление: доля нового узла — около herds/k, переезжают только к нему, прежние отдали снимки *)
		VAR k, h, share, moved, wrong, migr: INTEGER; t0: LONGINT;
	BEGIN
		IF ~WaitSteps(live, 5, 30) THEN Fail("before join: herds do not walk"); RETURN FALSE END;
		Shot(before, bNode); migr := Migrations(live);
		t0 := Os.hook.NowMs();
		IF i >= ObxAntsNode.remoteFrom THEN ObxAntsNode.LaunchWith(remoteExec, dir, i, args, pid[i])
		ELSE ObxAntsNode.Launch(dir, i, args, pid[i])
		END;
		IF pid[i] <= 0 THEN Fail("node did not start"); RETURN FALSE END;
		INCL(live, i);
		IF ~WaitSettled(live, 60) THEN Fail("join: membership did not settle"); RETURN FALSE END;
		Shot(after, aNode);
		IF ~NotBack() THEN Fail("join: steps went back"); RETURN FALSE END;
		share := 0; moved := 0; wrong := 0;
		FOR h := 0 TO ObxAnts.herds - 1 DO
			IF aNode[h] = i THEN INC(share) END;
			IF aNode[h] # bNode[h] THEN INC(moved); IF aNode[h] # i THEN INC(wrong) END END
		END;
		k := Count(live);
		IF (share < ObxAnts.herds DIV (3 * k)) OR (share > 2 * ObxAnts.herds DIV k + 1) THEN Fail("join: share out of range"); RETURN FALSE END;
		IF wrong # 0 THEN Fail("join: herds moved not to the new node"); RETURN FALSE END;
		Sleep(500);
		IF Migrations(live - {i}) - migr < share THEN Fail("join: old nodes gave fewer snapshots than moved"); RETURN FALSE END;
		Note("join", share, Os.hook.NowMs() - t0);
		RETURN TRUE
	END AddNode;

	PROCEDURE HasTrap (): BOOLEAN;
		VAR i, j: INTEGER; name: ARRAY 12 OF CHAR;
	BEGIN
		FOR i := 0 TO slots - 1 DO
			ObxAntsNode.NodeName(i, name);
			IF ObxAntsNode.GetText(dir, "log-" + name + ".txt", text^) THEN
				Strings.Find(text^, "TRAP", 0, j); IF j >= 0 THEN RETURN TRUE END
			END
		END;
		RETURN FALSE
	END HasTrap;

	PROCEDURE Channels (live: SET): BOOLEAN;
	(* TLS: у каждого живого узла есть проверенные каналы, отвергнутых и подменённых имён нет *)
		VAR i, n, k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := 100; ok := FALSE;
		WHILE ~ok & (k > 0) DO
			ok := TRUE;
			FOR i := 0 TO slots - 1 DO
				IF i IN live THEN
					IF (Status(i, "forged") # 0) OR (Status(i, "tlsfail") # 0) THEN
						Fail("TLS: a channel refused (certificate, key or name)"); RETURN FALSE
					END;
					IF Status(i, "tls") <= 0 THEN ok := FALSE END
				END
			END;
			IF ~ok THEN Sleep(100); DEC(k) END
		END;
		IF ~ok THEN Fail("TLS: channels between nodes not verified") ELSE Say("TLS channels verified") END;
		RETURN ok
	END Channels;

	PROCEDURE WaitField (i: INTEGER; IN key: ARRAY OF CHAR; atLeast, sec: INTEGER): BOOLEAN;
	(* поле key файла состояния узла i не меньше atLeast — в течение sec секунд; i < 0 — сумма по N0..N2 *)
		VAR n: INTEGER;
	BEGIN
		n := sec * 10;
		WHILE (n > 0) & (Status(i, key) < atLeast) DO Sleep(100); DEC(n) END;
		RETURN Status(i, key) >= atLeast
	END WaitField;

	PROCEDURE SumField (IN key: ARRAY OF CHAR): INTEGER;
	BEGIN
		RETURN Status(-1, key)
	END SumField;

	PROCEDURE WaitSum (IN key: ARRAY OF CHAR; atLeast, sec: INTEGER): BOOLEAN;
	BEGIN
		RETURN WaitField(-1, key, atLeast, sec)
	END WaitSum;

	PROCEDURE WaitQuiet (IN key: ARRAY OF CHAR; sec: INTEGER): BOOLEAN;
	(* сумма поля key узлов N0..N2 не растёт sec секунд подряд *)
		VAR n, last, now, still: INTEGER;
	BEGIN
		n := 600; still := 0; last := SumField(key);
		WHILE (n > 0) & (still < sec * 10) DO
			Sleep(100); DEC(n);
			now := SumField(key);
			IF now = last THEN INC(still) ELSE still := 0; last := now END
		END;
		RETURN still >= sec * 10
	END WaitQuiet;

	PROCEDURE RevokeNode (IN tag: ARRAY OF CHAR): BOOLEAN;
	(* список отозванных: CERTDIR/revoke-<tag>.txt на место CERTDIR/revoked.txt, сигнал узлам; с --CRL=1 — CRL корня
	   CERTDIR/crl-<узел>.pem (с --ICA=1 — CRL центра crl-ica-<узел>.pem) на место CERTDIR/crl.pem *)
		VAR cd, src, dst, base: ARRAY 1024 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("CERTDIR", cd, res);
		IF ObxAntsNode.ParInt("CRL", 0) # 0 THEN
			IF (LEN(tag$) > 4) & (tag[0] = "o") & (tag[1] = "l") & (tag[2] = "d") & (tag[3] = "-") THEN Strings.Extract(tag, 4, LEN(tag$) - 4, base) ELSE base := tag$ END;
			IF ObxAntsNode.ParInt("ICA", 0) # 0 THEN src := cd + "/crl-ica-" + base + ".pem" ELSE src := cd + "/crl-" + base + ".pem" END;
			dst := cd + "/crl.pem"
		ELSE src := cd + "/revoke-" + tag + ".txt"; dst := cd + "/revoked.txt"
		END;
		IF (res # 0) OR ~Os.hook.FRename(src, dst) THEN
			Fail("revocation list for " + tag + " not prepared"); RETURN FALSE
		END;
		ObxAntsNode.PutText(dir, "signal", tag);
		RETURN TRUE
	END RevokeNode;

	PROCEDURE RotateNode (live: SET; j: INTEGER): BOOLEAN;
	(* смена сертификата и ключа узла j без перезапуска, затем отзыв старого номера *)
		VAR cd: ARRAY 1024 OF CHAR; name: ARRAY 12 OF CHAR; res: INTEGER; ok: BOOLEAN;
	BEGIN
		Dialog.GetPar("CERTDIR", cd, res);
		IF res # 0 THEN Fail("rotate: no CERTDIR"); RETURN FALSE END;
		ObxAntsNode.NodeName(j, name);
		ok := Os.hook.FRename(cd + "/" + name + "-next.pem", cd + "/" + name + ".pem") & Os.hook.FRename(cd + "/" + name + "-next.key", cd + "/" + name + ".key");
		IF ~ok THEN Fail("rotate: next certificate of " + name + " not prepared"); RETURN FALSE END;
		ObxAntsNode.PutText(dir, "signal", "1");
		IF ~WaitField(j, "rotations", 1, 20) THEN Fail("rotate: " + name + " did not reload its certificate"); RETURN FALSE END;
		IF ~WaitSteps(live, MinSteps() + 3, 30) THEN Fail("rotate: open connections did not survive"); RETURN FALSE END;
		Say(name + " certificate rotated, open connections alive");
		IF ~RevokeNode("old-" + name) THEN RETURN FALSE END;
		IF ~WaitSum("revoked", 1, 20) THEN Fail("rotate: old certificate not revoked by the other nodes"); RETURN FALSE END;
		(* Отказы прекращаются, только если узел соединился заново с новым сертификатом: со старым его бы отвергали снова и снова. *)
		IF ~WaitQuiet("revoked", 3) THEN Fail("rotate: " + name + " keeps being refused (old certificate still in use)"); RETURN FALSE END;
		IF ~WaitSettled(live, 90) THEN Fail("rotate: cluster did not settle on the new certificate"); RETURN FALSE END;
		Say("old certificate revoked, cluster reconnected with the new one");
		RETURN TRUE
	END RotateNode;

	PROCEDURE RevokeOnly (live: SET; j: INTEGER): BOOLEAN;
	(* отзыв сертификата узла j: остальные рвут соединения с ним и не принимают новых *)
		VAR name: ARRAY 12 OF CHAR;
	BEGIN
		ObxAntsNode.NodeName(j, name);
		IF ~RevokeNode(name) THEN RETURN FALSE END;
		IF ~WaitSum("revoked", 1, 20) THEN Fail("revoke: certificate of " + name + " not revoked by the other nodes"); RETURN FALSE END;
		IF ~WaitField(j, "tlsfail", 1, 20) THEN Fail("revoke: " + name + " was not refused"); RETURN FALSE END;
		IF HasTrap() THEN Fail("trap in a node log"); RETURN FALSE END;
		Say("certificate of " + name + " revoked, node cut off");
		RETURN TRUE
	END RevokeOnly;

	PROCEDURE Scenario;
		VAR live: SET; i, h, lost, k, sum, total, bad, regress: INTEGER; t0: LONGINT; name: ARRAY 12 OF CHAR;
	BEGIN
		live := {0 .. 2};
		FOR i := 0 TO 2 DO ObxAntsNode.Launch(dir, i, args, pid[i]); IF pid[i] <= 0 THEN Fail("node did not start"); RETURN END END;
		IF ~WaitSettled(live, 90) THEN Fail("three nodes did not settle"); RETURN END;
		Say("three nodes settled");
		IF secure & ~Channels(live) THEN RETURN END;
		IF secure & (ObxAntsNode.ParInt("REVOKE", 0) # 0) THEN
			IF RevokeOnly(live, 2) THEN END;
			RETURN
		END;
		IF secure & (ObxAntsNode.ParInt("ROTATE", 0) # 0) THEN
			IF ~RotateNode(live, 0) THEN RETURN END
		END;
		IF ~AddNode(3, live) THEN RETURN END; INCL(live, 3); Say("N3 joined");
		IF ~AddNode(4, live) THEN RETURN END; INCL(live, 4); Say("N4 joined");
		IF remoteExec # "" THEN
			IF ~AddNode(ObxAntsNode.remoteFrom, live) THEN RETURN END;
			INCL(live, ObxAntsNode.remoteFrom); Say("N6 joined from the second machine")
		END;
		(* N1 убит *)
		k := Census(live);
		IF ~WaitSteps(live, MinSteps() + 3, 30) THEN Fail("before kill: herds do not walk"); RETURN END;
		Shot(before, bNode); lost := 0; FOR h := 0 TO ObxAnts.herds - 1 DO IF bNode[h] = 1 THEN INC(lost) END END;
		t0 := Os.hook.NowMs();
		Os.hook.ProcKill(pid[1]); pid[1] := 0; EXCL(live, 1);
		ObxAntsNode.Remove(dir, "N1.ants"); ObxAntsNode.Remove(dir, "N1.status");
		IF ~WaitSettled(live, 90) THEN Fail("after kill: membership did not settle"); RETURN END;
		Shot(after, aNode);
		IF ~NotBack() THEN Fail("kill: steps went back"); RETURN END;
		IF lost = 0 THEN Fail("N1 had no herds"); RETURN END;
		Note("kill", lost, Os.hook.NowMs() - t0); Say("N1 killed, its herds revived");
		(* N3 выходит *)
		k := Census(live);
		IF ~WaitSteps(live, MinSteps() + 3, 30) THEN Fail("before leave: herds do not walk"); RETURN END;
		Shot(before, bNode); lost := 0; FOR h := 0 TO ObxAnts.herds - 1 DO IF bNode[h] = 3 THEN INC(lost) END END;
		t0 := Os.hook.NowMs();
		ObxAntsNode.PutText(dir, "leave-N3", "1");
		k := 100; WHILE Os.hook.ProcAlive(pid[3]) & (k > 0) DO Sleep(100); DEC(k) END;
		IF Os.hook.ProcAlive(pid[3]) THEN Fail("N3 did not exit after leave"); RETURN END;
		pid[3] := 0; EXCL(live, 3);
		ObxAntsNode.Remove(dir, "N3.ants"); ObxAntsNode.Remove(dir, "N3.status");
		IF ~WaitSettled(live, 60) THEN Fail("after leave: membership did not settle"); RETURN END;
		Shot(after, aNode);
		IF ~NotBack() THEN Fail("leave: steps went back"); RETURN END;
		Note("leave", lost, Os.hook.NowMs() - t0); Say("N3 left, its herds moved");
		(* пауза: гнездо получает всю еду *)
		k := Census(live);
		IF ~WaitSteps(live, MinSteps() + 3, 30) THEN Fail("after leave: herds do not walk"); RETURN END;
		ObxAntsNode.PutText(dir, "pause", "1");
		k := 150; sum := -1; total := -2;
		WHILE (k > 0) & ~((sum = total) & (sum > 0)) DO
			Sleep(200); DEC(k);
			IF Settled(live) THEN
				sum := 0; FOR h := 0 TO ObxAnts.herds - 1 DO INC(sum, cBrought[h]) END;
				total := 0; FOR i := 0 TO slots - 1 DO IF (i IN live) & (Status(i, "total") > total) THEN total := Status(i, "total") END END
			END
		END;
		IF (sum # total) OR (sum <= 0) THEN Fail("food: herds brought differs from the nest"); RETURN END;
		regress := 0; FOR i := 0 TO slots - 1 DO IF i IN live THEN INC(regress, Status(i, "regress")) END END;
		IF regress # 0 THEN Fail("a shepherd saw steps go back"); RETURN END;
		IF HasTrap() THEN Fail("trap in a node log"); RETURN END;
		FOR i := 0 TO slots - 1 DO
			IF i IN live THEN
				IF Status(i, "forged") # 0 THEN Fail("a node named itself not as in its certificate"); RETURN END;
				IF secure & (Status(i, "tls") <= 0) THEN Fail("TLS: a node has no verified channels"); RETURN END
			END
		END;
		bad := 0; FOR h := 0 TO ObxAnts.herds - 1 DO IF ObxAnts.Replay(h, cSteps[h]) # cBrought[h] THEN INC(bad) END END;
		IF bad # 0 THEN Fail("herd state differs from the path without moves"); RETURN END;
		Note("food", sum, -1); Note("minsteps", MinSteps(), -1)
	END Scenario;

	PROCEDURE DirPar (VAR d: ARRAY OF CHAR);
		VAR v: ARRAY 512 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("DIR", v, res); IF (res = 0) & (v # "") THEN d := v$ END
	END DirPar;

	PROCEDURE Cluster*;
	(** Кластер в процессах (Os.hook.ProcLaunch). Параметры командной строки: --ANTS (60),
		--HERDS (как ANTS, не больше 100), --STEP (150), --TICK (20), --PORT (21000), --MUT (0),
		--DIR (иначе <временный каталог ОС>/ObxAntsCluster-<мс>); каталог не чистится. Узлам уходят и
		--HOST, --REMOTE, --TLS, --CERTDIR, --CNSA (ObxAntsNode); --REMOTEEXEC=<программа> — узел N6 вступает с
		машины REMOTE: программа получает аргументы blackbox-console и запускает его там (каталог DIR общий). *)
		VAR ants, herds, i: INTEGER; d: ARRAY 24 OF CHAR; lf: ARRAY 2 OF CHAR; tmp: ARRAY 512 OF CHAR; res: INTEGER;
			v: ARRAY 1024 OF CHAR;
	BEGIN
		lf[0] := 0AX; lf[1] := 0X;
		ants := ObxAntsNode.ParInt("ANTS", 60); herds := ObxAntsNode.ParInt("HERDS", MIN(ants, 100));
		ObxAnts.Configure(ants, herds);
		Os.hook.TempDir(tmp); Strings.IntToString(Os.hook.NowMs(), d);
		dir := tmp + "/ObxAntsCluster-" + d;
		DirPar(dir);
		Os.hook.MakeDir(dir);
		IF text = NIL THEN NEW(text, ObxAntsNode.maxText) END;
		Strings.IntToString(ants, d); args := "--ANTS=" + d;
		Strings.IntToString(herds, d); args := args + lf + "--HERDS=" + d;
		Strings.IntToString(ObxAntsNode.ParInt("STEP", 150), d); args := args + lf + "--STEP=" + d;
		Strings.IntToString(ObxAntsNode.ParInt("TICK", 20), d); args := args + lf + "--TICK=" + d;
		Strings.IntToString(ObxAntsNode.ParInt("PORT", 21000), d); args := args + lf + "--PORT=" + d;
		Strings.IntToString(ObxAntsNode.ParInt("MUT", 0), d); args := args + lf + "--MUT=" + d;
		args := args + lf + "--VIEW=0" + lf + "--LIFE=900";
		Dialog.GetPar("HOST", v, res); IF (res = 0) & (v # "") THEN args := args + lf + "--HOST=" + v END;
		Dialog.GetPar("REMOTE", v, res); IF (res = 0) & (v # "") THEN args := args + lf + "--REMOTE=" + v END;
		secure := ObxAntsNode.ParInt("TLS", 0) # 0;
		IF secure THEN
			Dialog.GetPar("CERTDIR", v, res); IF res # 0 THEN v := "" END;
			args := args + lf + "--TLS=1" + lf + "--CERTDIR=" + v;
			IF ObxAntsNode.ParInt("CNSA", 0) # 0 THEN args := args + lf + "--CNSA=1" END;
			Strings.IntToString(ObxAntsNode.ParInt("TLSMUT", 0), d); args := args + lf + "--TLSMUT=" + d
		END;
		Dialog.GetPar("REMOTEEXEC", remoteExec, res); IF res # 0 THEN remoteExec := "" END;
		FOR i := 0 TO slots - 1 DO pid[i] := 0 END;
		failed := FALSE; why := ""; meas := "";
		Say("dir " + dir);
		Scenario;
		ObxAntsNode.PutText(dir, "stop", "1"); Sleep(500);
		FOR i := 0 TO slots - 1 DO IF (pid[i] > 0) & Os.hook.ProcAlive(pid[i]) THEN Os.hook.ProcKill(pid[i]) END END;
		IF failed THEN Say("FAIL " + why) ELSE Say("ok" + meas) END;
		res := 0
	END Cluster;

	PROCEDURE Check*;
	(** Сверка: --DIR, --ANTS, --HERDS; файл check.txt — строки «стадо шаги принесено». Печатает
		«ObxAntsCheck: herds=<стад> ants=<муравьёв> bad=<стад с другим числом принесённого>». *)
		VAR pos, h, steps, got, bad, seen, heads: INTEGER;

		PROCEDURE Int (): INTEGER;
			VAR v: INTEGER;
		BEGIN
			WHILE (text[pos] = " ") OR (text[pos] = 0AX) OR (text[pos] = 0DX) DO INC(pos) END;
			IF (text[pos] < "0") OR (text[pos] > "9") THEN RETURN -1 END;
			v := 0;
			WHILE (text[pos] >= "0") & (text[pos] <= "9") DO v := v * 10 + ORD(text[pos]) - ORD("0"); INC(pos) END;
			RETURN v
		END Int;

	BEGIN
		DirPar(dir);
		ObxAnts.Configure(ObxAntsNode.ParInt("ANTS", 60), ObxAntsNode.ParInt("HERDS", 60));
		IF text = NIL THEN NEW(text, ObxAntsNode.maxText) END;
		IF ~ObxAntsNode.GetText(dir, "check.txt", text^) THEN text[0] := 0X END;
		pos := 0; bad := 0; seen := 0; heads := 0;
		LOOP
			h := Int(); IF h < 0 THEN EXIT END;
			steps := Int(); got := Int();
			IF (h >= ObxAnts.herds) OR (steps < 0) OR (got < 0) THEN INC(bad); EXIT END;
			IF ObxAnts.Replay(h, steps) # got THEN INC(bad) END;
			INC(seen); INC(heads, ObxAnts.Size(h))
		END;
		Console.WriteStr("ObxAntsCheck: herds="); WInt(seen);
		Console.WriteStr(" ants="); WInt(heads);
		Console.WriteStr(" bad="); WInt(bad); Console.WriteLn
	END Check;

END Obx_devAnts.
