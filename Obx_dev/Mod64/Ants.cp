MODULE Obx_devAnts;
(** Тесты ObxAnts без процессов.

	Проверяются шаг муравья (Next): поле, соседняя клетка, еда и гнездо;
	раскладка муравьёв по стадам; событие и снимок стада, счётчик гнезда
	на повторе; и стада на трёх узлах в памяти: вступление узла уводит
	часть стад к нему, падение узла поднимает его стада у соседей,
	счётчики шагов не убывают, еда в гнезде равна принесённой, клетки
	муравьёв после переезда те же, что у стада, которое не переезжало.
	Сценарий идёт дважды: муравей на актор (60 стад по одному) и стада по
	тысяче. Кластер в процессах проверяет tools/test-ants.sh; его
	последний шаг — команда Check: принесённое каждым стадом равно пути
	тех же шагов без переездов. Bench — замер памяти и времени шага, не
	тест. *)

	IMPORT Kernel, Services, Tasks, Console, Strings, Stores, Dialog, UnitAssert, ActorCore, ActorJournal, ActorCodec,
		ActorNet, ActorNetMem, ActorSim, ActorGrain, ObxAnts, ObxAntsNode;

	CONST
		units = 60; nodes = 3;

	TYPE
		Driver = POINTER TO RECORD (Tasks.Task) END;
		Bencher = POINTER TO RECORD (Tasks.Task) END;

	VAR
		net: ActorNetMem.Net;
		herd: ARRAY nodes OF ObxAnts.Shepherd; ref: ARRAY nodes OF ActorCore.Ref;
		up: ARRAY nodes OF BOOLEAN;
		owner: ARRAY units OF INTEGER; top: ARRAY units OF INTEGER;
		driverDone: BOOLEAN; all: INTEGER;
		lost, twice, back, gaps, sum: INTEGER;
		(* итоги стада для проверок вне задачи *)
		lost1, twice1, onC, movedC, stayed, lost2, twice2, fromA, lost3, twice3, back3, gaps3, sum3, nest3: INTEGER;
		stepsBefore, stepsAfter, heads1, heads2, heads3, wrong: INTEGER;
		benchAnts, benchHerds, benchRounds, benchFood, benchBrought: INTEGER; benchBytes, benchMs: LONGINT;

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
		ObxAnts.Configure(1000003, 100);
		sum := 0; min := MAX(INTEGER); max := 0;
		FOR h := 0 TO 99 DO
			INC(sum, ObxAnts.Size(h));
			IF ObxAnts.Size(h) < min THEN min := ObxAnts.Size(h) END;
			IF ObxAnts.Size(h) > max THEN max := ObxAnts.Size(h) END
		END;
		UnitAssert.EqualInt(1000003, sum, "sizes sum to the ants");
		UnitAssert.True(max - min <= 1, "sizes differ by one at most");
		UnitAssert.EqualInt(10001, ObxAnts.Size(0), "first herds take the rest");
		UnitAssert.EqualInt(10000, ObxAnts.Size(99), "last herd");
		ObxAnts.Configure(7, 7);
		UnitAssert.EqualInt(1, ObxAnts.Size(3), "one ant per herd")
	END TestHerdSizes;

	PROCEDURE NewStep (steps: INTEGER): ObxAnts.Stepped;
		VAR e: ObxAnts.Stepped;
	BEGIN
		NEW(e); e.steps := steps; RETURN e
	END NewStep;

	PROCEDURE NewFed (herd, count: INTEGER): ObxAnts.Fed;
		VAR e: ObxAnts.Fed;
	BEGIN
		NEW(e); e.n := 1; NEW(e.herd, 1); NEW(e.count, 1); e.herd[0] := herd; e.count[0] := count; RETURN e
	END NewFed;

	PROCEDURE TestHerdEvents*;
	(** Событие с номером шага двигает каждого муравья стада по Next; шаг
		не по порядку учтён в gaps; снимок восстанавливает всё состояние. *)
		CONST herds = 3; n = 4; steps = 50;
		VAR act: ActorCore.Actor; a, b: ObxAnts.Herd; i, s, x, y, nx, ny, bx, by, brought: INTEGER;
			c, nc, bc, got, same, copy: BOOLEAN;
			px, py: ARRAY n OF INTEGER; pc: ARRAY n OF BOOLEAN;
			data: ActorJournal.Bytes; len, res: INTEGER; st: Stores.Store;
	BEGIN
		ObxAnts.Configure(10, herds);	(* стадо 0: муравьи 0, 3, 6, 9 *)
		act := ObxAnts.NewHerd(); a := act(ObxAnts.Herd);
		a.Ant(1, x, y, c);
		UnitAssert.EqualInt(n, a.n, "herd size");
		ObxAnts.Start(herds, nx, ny);
		UnitAssert.EqualInt(nx, x, "starts at the start cell x");
		UnitAssert.EqualInt(ny, y, "starts at the start cell y");
		FOR i := 0 TO n - 1 DO ObxAnts.Start(i * herds, px[i], py[i]); pc[i] := FALSE END;
		brought := 0; same := TRUE;
		FOR s := 1 TO steps DO
			a.Apply(NewStep(s));
			FOR i := 0 TO n - 1 DO
				ObxAnts.Next(i * herds, s, px[i], py[i], pc[i], nx, ny, nc, got);
				px[i] := nx; py[i] := ny; pc[i] := nc; IF got THEN INC(brought) END;
				a.Ant(i, x, y, c);
				IF (x # nx) OR (y # ny) OR (c # nc) THEN same := FALSE END
			END
		END;
		UnitAssert.True(same, "every ant follows Next");
		UnitAssert.EqualInt(steps, a.steps, "steps"); UnitAssert.EqualInt(brought, a.brought, "brought");
		UnitAssert.EqualInt(0, a.gaps, "steps in order");
		(* снимок проходит через кадр, как в журнале *)
		ActorCodec.dir.Encode(a.Snapshot(), data, len);
		ActorCodec.dir.Decode(data^, len, st, res);
		UnitAssert.EqualInt(ActorCodec.ok, res, "snapshot frame read");
		act := ObxAnts.NewHerd(); b := act(ObxAnts.Herd);
		b.Restore(st);
		UnitAssert.EqualInt(a.steps, b.steps, "restore steps");
		UnitAssert.EqualInt(a.brought, b.brought, "restore brought");
		copy := TRUE;
		FOR i := 0 TO n - 1 DO
			a.Ant(i, x, y, c); b.Ant(i, bx, by, bc);
			IF (x # bx) OR (y # by) OR (c # bc) THEN copy := FALSE END
		END;
		UnitAssert.True(copy, "restore cells and food");
		(* восстановленное стадо идёт дальше так же, как исходное *)
		a.Apply(NewStep(steps + 1)); b.Apply(NewStep(steps + 1));
		copy := TRUE;
		FOR i := 0 TO n - 1 DO
			a.Ant(i, x, y, c); b.Ant(i, bx, by, bc);
			IF (x # bx) OR (y # by) OR (c # bc) THEN copy := FALSE END
		END;
		UnitAssert.True(copy, "restored herd walks the same way");
		b.Apply(NewStep(steps + 1));	(* тот же шаг второй раз *)
		UnitAssert.EqualInt(1, b.gaps, "repeated step counted");
		b.Apply(NewStep(steps + 3));	(* шаг пропущен *)
		UnitAssert.EqualInt(2, b.gaps, "skipped step counted")
	END TestHerdEvents;

	PROCEDURE TestNestCountsOnce*;
	(** Гнездо считает еду стада один раз: повтор и меньшее число счёт
		не меняют; снимок восстанавливает счёт и учтённое. *)
		VAR x: ActorCore.Actor; n, m: ObxAnts.Nest;
	BEGIN
		x := ObxAnts.NewNest(); n := x(ObxAnts.Nest);
		n.Apply(NewFed(3, 2)); n.Apply(NewFed(5, 1));
		UnitAssert.EqualInt(3, n.total, "two herds");
		n.Apply(NewFed(3, 2));
		UnitAssert.EqualInt(3, n.total, "repeat changes nothing");
		n.Apply(NewFed(3, 1));
		UnitAssert.EqualInt(3, n.total, "smaller count changes nothing");
		n.Apply(NewFed(3, 4));
		UnitAssert.EqualInt(5, n.total, "growth adds the difference");
		n.Apply(NewFed(-1, 9)); n.Apply(NewFed(ObxAnts.maxHerds, 9));
		UnitAssert.EqualInt(5, n.total, "number out of range ignored");
		x := ObxAnts.NewNest(); m := x(ObxAnts.Nest);
		m.Restore(n.Snapshot());
		UnitAssert.EqualInt(5, m.total, "restore total");
		m.Apply(NewFed(3, 4));
		UnitAssert.EqualInt(5, m.total, "restore remembers the herd")
	END TestNestCountsOnce;

	(* --- стада на трёх узлах в памяти ----------------------------------------- *)

	PROCEDURE Settle;
	BEGIN
		REPEAT IF ActorSim.Drain(100000) THEN END UNTIL ~ActorNetMem.Pump(net) & ActorSim.Idle()
	END Settle;

	PROCEDURE Run (n: INTEGER; step: BOOLEAN);
		VAR r, i: INTEGER;
	BEGIN
		FOR r := 1 TO n DO
			FOR i := 0 TO nodes - 1 DO
				IF up[i] THEN ObxAnts.Walk(ref[i], step) END
			END;
			Settle
		END
	END Run;

	PROCEDURE Survey (OUT heads: INTEGER);
	(* heads — муравьёв в стадах, у которых есть ведущий узел. *)
		VAR a, i: INTEGER;
	BEGIN
		lost := 0; twice := 0; gaps := 0; sum := 0; heads := 0;
		FOR a := 0 TO units - 1 DO
			owner[a] := -1;
			FOR i := 0 TO nodes - 1 DO
				IF up[i] & herd[i].Owns(a) & herd[i].known[a] THEN
					IF owner[a] >= 0 THEN INC(twice) END;
					owner[a] := i; INC(heads, herd[i].size[a]);
					IF herd[i].steps[a] < top[a] THEN INC(back) ELSE top[a] := herd[i].steps[a] END;
					INC(gaps, herd[i].gaps[a]); INC(sum, herd[i].brought[a])
				END
			END;
			IF owner[a] < 0 THEN INC(lost) END
		END
	END Survey;

	PROCEDURE Steps (): INTEGER;
		VAR a, s: INTEGER;
	BEGIN
		s := 0; FOR a := 0 TO units - 1 DO INC(s, top[a]) END; RETURN s
	END Steps;

	PROCEDURE HerdBody;
		VAR j: ActorJournal.Journal; nd: ARRAY nodes OF ActorNet.Node; cl: ARRAY nodes OF ActorGrain.Cluster;
			cap: ARRAY ActorGrain.capLen OF CHAR; name: ARRAY 8 OF CHAR; before: ARRAY units OF INTEGER;
			i, a: INTEGER;
	BEGIN
		ObxAnts.Configure(all, units);
		ActorSim.Install; net := ActorNetMem.New(7);
		j := ActorJournal.NewMem();
		FOR i := 0 TO nodes - 1 DO
			name := "AntA"; name[3] := CHR(ORD("A") + i);
			nd[i] := ActorNet.New(name, net, 100 + i); ActorNetMem.Add(net, nd[i]);
			cl[i] := ActorGrain.New(nd[i], j); ObxAnts.Register(cl[i]);
			ref[i] := ObxAnts.SpawnShepherd(cl[i], i, herd[i]);
			up[i] := i < 2
		END;
		FOR a := 0 TO units - 1 DO top[a] := 0 END;
		back := 0;
		ActorGrain.HostCap(cl[0], cap); ActorGrain.Member(cl[1], cap);
		ActorGrain.HostCap(cl[1], cap); ActorGrain.Member(cl[0], cap);
		Run(30, TRUE); Survey(heads1);
		lost1 := lost; twice1 := twice; stepsBefore := Steps();
		FOR a := 0 TO units - 1 DO before[a] := owner[a] END;

		(* вступает третий узел *)
		FOR i := 0 TO 1 DO
			ActorGrain.HostCap(cl[2], cap); ActorGrain.Member(cl[i], cap);
			ActorGrain.HostCap(cl[i], cap); ActorGrain.Member(cl[2], cap)
		END;
		up[2] := TRUE;
		Run(30, TRUE); Survey(heads2);
		lost2 := lost; twice2 := twice; onC := 0; movedC := 0; stayed := 0; stepsAfter := Steps();
		FOR a := 0 TO units - 1 DO
			IF owner[a] = 2 THEN INC(onC) END;
			IF owner[a] # before[a] THEN
				IF owner[a] = 2 THEN INC(movedC) END
			ELSE INC(stayed)
			END
		END;
		FOR a := 0 TO units - 1 DO before[a] := owner[a] END;

		(* первый узел падает *)
		ActorNetMem.Crash(net, "AntA"); up[0] := FALSE; Settle;
		Run(30, TRUE);
		Run(4, FALSE); Survey(heads3);
		lost3 := lost; twice3 := twice; back3 := back; gaps3 := gaps; sum3 := sum;
		fromA := 0;
		FOR a := 0 TO units - 1 DO IF (before[a] = 0) & (owner[a] > 0) THEN INC(fromA) END END;
		nest3 := herd[1].total; IF herd[2].total > nest3 THEN nest3 := herd[2].total END;
		a := 0; FOR i := 0 TO units - 1 DO IF before[i] = 0 THEN INC(a) END END;
		IF a # fromA THEN lost3 := lost3 + 1000 END;	(* стадо упавшего узла не поднято *)
		FOR i := 0 TO nodes - 1 DO	(* имена узлов свободны для следующего прогона *)
			IF nd[i].up THEN ActorNet.Down(nd[i]) END
		END;
		Settle
	END HerdBody;

	PROCEDURE Replay (): INTEGER;
	(* Пост: сколько стад принесло не столько еды, сколько приносит стадо,
		прошедшее те же шаги на одном месте. Клетки и ноша после переездов
		те же, что без них, только если совпадает и принесённое. *)
		VAR act: ActorCore.Actor; h: ObxAnts.Herd; a, i, s, x, y, nx, ny, n, brought, bad: INTEGER;
			c, nc, got: BOOLEAN;
	BEGIN
		bad := 0;
		FOR a := 0 TO units - 1 DO
			IF owner[a] >= 0 THEN
				brought := 0; n := ObxAnts.Size(a);
				FOR i := 0 TO n - 1 DO
					ObxAnts.Start(a + i * units, x, y); c := FALSE;
					FOR s := 1 TO top[a] DO
						ObxAnts.Next(a + i * units, s, x, y, c, nx, ny, nc, got);
						x := nx; y := ny; c := nc; IF got THEN INC(brought) END
					END
				END;
				IF brought # herd[owner[a]].brought[a] THEN INC(bad) END
			ELSE INC(bad)
			END
		END;
		RETURN bad
	END Replay;

	PROCEDURE (d: Driver) Run;
	BEGIN
		HerdBody; wrong := Replay(); driverDone := TRUE
	END Run;

	PROCEDURE Scenario (nAnts: INTEGER);
		VAR d: Driver; t: LONGINT;
	BEGIN
		all := nAnts;
		driverDone := FALSE; NEW(d); Tasks.Start(d);
		t := Services.Ticks();
		WHILE ~driverDone & (Services.Ticks() - t < 120000) DO Services.actionHook.Step END;
		UnitAssert.True(driverDone, "scenario finished");
		UnitAssert.EqualInt(0, lost1, "two nodes: nobody lost");
		UnitAssert.EqualInt(0, twice1, "two nodes: nobody driven twice");
		UnitAssert.EqualInt(all, heads1, "two nodes: every ant counted");
		UnitAssert.EqualInt(0, lost2, "join: nobody lost");
		UnitAssert.EqualInt(0, twice2, "join: nobody driven twice");
		UnitAssert.EqualInt(all, heads2, "join: every ant counted");
		UnitAssert.True((onC >= units DIV 6) & (onC <= units DIV 2), "join: the new node has a fair share");
		UnitAssert.EqualInt(onC, movedC, "join: herds moved only to the new node");
		UnitAssert.EqualInt(units - onC, stayed, "join: the others stayed");
		UnitAssert.True(stepsAfter > stepsBefore + units * 20, "join: herds keep walking");
		UnitAssert.EqualInt(0, lost3, "crash: nobody lost");
		UnitAssert.EqualInt(0, twice3, "crash: nobody driven twice");
		UnitAssert.EqualInt(all, heads3, "crash: every ant counted");
		UnitAssert.True(fromA > 0, "crash: the node had herds");
		UnitAssert.EqualInt(0, back3, "step counters never go back");
		UnitAssert.EqualInt(0, gaps3, "steps recorded in order");
		UnitAssert.True(sum3 > 0, "food brought");
		UnitAssert.EqualInt(sum3, nest3, "nest equals food brought");
		UnitAssert.EqualInt(0, wrong, "state after the moves equals a walk without moves")
	END Scenario;

	PROCEDURE TestAntsMoveAndRevive*;
	(** Муравей на актор: 60 муравьёв в 60 стадах по одному. Вступивший
		третий узел получает свою долю, остальные остаются у прежних;
		упавший узел отдаёт своих соседям. Никто не потерян и не ведётся
		дважды, шаги не убывают и идут по порядку, еда в гнезде равна
		принесённой, состояние то же, что без переездов. *)
	BEGIN
		Scenario(units)
	END TestAntsMoveAndRevive;

	PROCEDURE TestHerdsMoveAndRevive*;
	(** То же для 60 000 муравьёв в 60 стадах по тысяче. *)
	BEGIN
		Scenario(60000)
	END TestHerdsMoveAndRevive;

	(* --- сверка прогона в процессах ------------------------------------------- *)

	PROCEDURE WInt (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END WInt;

	PROCEDURE ParInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; v, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, v, res);
		IF res # 0 THEN RETURN def END;
		RETURN v
	END ParInt;

	PROCEDURE Check*;
	(** Сверка для tools/test-ants.sh. Параметры командной строки: --DIR,
		--ANTS, --HERDS. Файл check.txt каталога — строки «стадо шаги
		принесено» по сводкам узлов. Каждое стадо проходит свои шаги заново
		с клеток Start, без кластера; печатается «ObxAntsCheck: herds=<стад>
		ants=<муравьёв> bad=<стад с другим числом принесённого>». Клетки и
		ноша после переездов и подъёма из журнала те же, что без них, только
		если совпадает принесённое. *)
		VAR text: POINTER TO ARRAY OF CHAR; pos, h, steps, got, n, bad, seen, heads, i, s, x, y, nx, ny, brought: INTEGER;
			c, nc, g: BOOLEAN;

		PROCEDURE Int (): INTEGER;
			VAR v: INTEGER;
		BEGIN
			WHILE (text[pos] = " ") OR (text[pos] = 0AX) OR (text[pos] = 0DX) DO INC(pos) END;
			IF text[pos] = 0X THEN RETURN -1 END;
			v := 0;
			WHILE (text[pos] >= "0") & (text[pos] <= "9") DO v := v * 10 + ORD(text[pos]) - ORD("0"); INC(pos) END;
			RETURN v
		END Int;

	BEGIN
		ObxAntsNode.SetupFromPars;
		ObxAnts.Configure(ParInt("ANTS", 60), ParInt("HERDS", 60));
		NEW(text, 65536); ObxAntsNode.GetText("check.txt", text);
		pos := 0; bad := 0; seen := 0; heads := 0;
		LOOP
			h := Int(); IF h < 0 THEN EXIT END;
			steps := Int(); got := Int();
			IF (h >= ObxAnts.herds) OR (steps < 0) OR (got < 0) THEN INC(bad); EXIT END;
			n := ObxAnts.Size(h); brought := 0;
			FOR i := 0 TO n - 1 DO
				ObxAnts.Start(h + i * ObxAnts.herds, x, y); c := FALSE;
				FOR s := 1 TO steps DO
					ObxAnts.Next(h + i * ObxAnts.herds, s, x, y, c, nx, ny, nc, g);
					x := nx; y := ny; c := nc; IF g THEN INC(brought) END
				END
			END;
			IF brought # got THEN INC(bad) END;
			INC(seen); INC(heads, n)
		END;
		Console.WriteStr("ObxAntsCheck: herds="); WInt(seen);
		Console.WriteStr(" ants="); WInt(heads);
		Console.WriteStr(" bad="); WInt(bad); Console.WriteLn
	END Check;

	(* --- замер ---------------------------------------------------------------- *)

	PROCEDURE BenchBody;
		VAR j: ActorJournal.Journal; nd: ARRAY 2 OF ActorNet.Node; cl: ARRAY 2 OF ActorGrain.Cluster;
			sh: ARRAY 2 OF ObxAnts.Shepherd; r: ARRAY 2 OF ActorCore.Ref;
			cap: ARRAY ActorGrain.capLen OF CHAR; i, k: INTEGER; before: LONGINT; t: LONGINT;
	BEGIN
		Kernel.Collect; before := Kernel.Allocated();
		ObxAnts.Configure(benchAnts, benchHerds);
		ActorSim.Install; net := ActorNetMem.New(9);
		j := ActorJournal.NewMem();
		FOR i := 0 TO 1 DO
			IF i = 0 THEN nd[i] := ActorNet.New("BenchA", net, 31) ELSE nd[i] := ActorNet.New("BenchB", net, 32) END;
			ActorNetMem.Add(net, nd[i]);
			cl[i] := ActorGrain.New(nd[i], j); ObxAnts.Register(cl[i]);
			r[i] := ObxAnts.SpawnShepherd(cl[i], i, sh[i]); sh[i].patience := 1
		END;
		ActorGrain.HostCap(cl[0], cap); ActorGrain.Member(cl[1], cap);
		ActorGrain.HostCap(cl[1], cap); ActorGrain.Member(cl[0], cap);
		FOR k := 1 TO 3 DO	(* воплощения подняты, массивы заведены *)
			FOR i := 0 TO 1 DO ObxAnts.Walk(r[i], TRUE) END; Settle
		END;
		Kernel.Collect; benchBytes := Kernel.Allocated() - before;
		t := Services.Ticks();
		FOR k := 1 TO benchRounds DO
			FOR i := 0 TO 1 DO ObxAnts.Walk(r[i], TRUE) END; Settle
		END;
		benchMs := Services.Ticks() - t;
		benchFood := MAX(sh[0].total, sh[1].total); benchBrought := 0;
		FOR i := 0 TO 1 DO
			FOR k := 0 TO benchHerds - 1 DO
				IF sh[i].Owns(k) & sh[i].known[k] THEN INC(benchBrought, sh[i].brought[k]) END
			END
		END;
		FOR i := 0 TO 1 DO ActorNet.Down(nd[i]) END;
		Settle; net := NIL
	END BenchBody;

	PROCEDURE (d: Bencher) Run;
	BEGIN
		BenchBody; driverDone := TRUE
	END Run;

	PROCEDURE BenchOne (nAnts, nHerds, rounds: INTEGER);
		VAR d: Bencher;
	BEGIN
		benchAnts := nAnts; benchHerds := nHerds; benchRounds := rounds;
		driverDone := FALSE; NEW(d); Tasks.Start(d);
		WHILE ~driverDone DO Services.actionHook.Step END;
		Console.WriteStr("ObxAnts bench: ants="); WInt(nAnts); Console.WriteStr(" herds="); WInt(nHerds);
		Console.WriteStr(" bytes="); WInt(benchBytes);
		Console.WriteStr(" per herd="); WInt(benchBytes DIV nHerds);
		Console.WriteStr(" rounds="); WInt(rounds); Console.WriteStr(" ms="); WInt(benchMs);
		Console.WriteStr(" us per round="); WInt(benchMs * 1000 DIV rounds);
		Console.WriteStr(" ns per ant step="); WInt(benchMs * 1000000 DIV (LONG(rounds) * nAnts));
		Console.WriteStr(" brought="); WInt(benchBrought); Console.WriteStr(" nest="); WInt(benchFood);
		Console.WriteLn
	END BenchOne;

	PROCEDURE Bench*;
	(** Замер для docs/measurements.md: два узла в памяти, журнал в памяти.
		Память — прирост кучи после сборки мусора на все стада, пастухов и
		журнал первых трёх шагов; время — обход всех стад с записью шага. *)
	BEGIN
		BenchOne(1000, 1000, 100);	(* муравей на актор *)
		BenchOne(100000, 100, 100);
		BenchOne(1000000, 100, 20);
		BenchOne(1000000, 1000, 20)
	END Bench;

END Obx_devAnts.
