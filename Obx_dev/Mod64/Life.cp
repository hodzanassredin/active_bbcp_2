MODULE Obx_devLife;
(** Тесты ObxLife (Particle Life на виртуальных акторах). SYSTEM — только
	чтобы прочитать переменные среды LIFE_MUT (номер порчи ObxLife.mutations
	на весь прогон) и VGRAIN_MUT (порча ActorVGrain.mutations): проверка, что
	тесты порчу ловят.

	Выгрузка: клетка — состояние без указателей, ореол и письма вперёд — в нём же,
	поэтому Life.Unload между любыми двумя разборами писем (в покое, на шаге, с
	письмами в пути) и подъём из MemStore дают тот же итог, что прогон без выгрузки:
	хеши, прямой счёт всех пар, золотой хеш. Порча LIFE_MUT=2 (выгрузка не сохраняет
	ореол и письма вперёд) эти тесты краснит.

	Инвариант: число частиц каждого вида сохраняется, ни одна не теряется и
	не двоится на границе клетки, все лежат в своей клетке, клетки на выходе
	на одном шаге. Прогон с одним зерном даёт те же хеши, в том числе при
	разбивке шагов на два Run. Эталон: прямой счёт всех пар на торе без
	клеток и писем — те же частицы после тех же шагов, число в число
	(поэтому потерянный ореол тоже виден). Шаг клеток выделений не делает. *)

	IMPORT SYSTEM, Kernel, Services, Dialog, Strings, Console, Libc := LinLibc, ActorV, VG := ActorVGrain, UnitAssert, Life := ObxLife;

	CONST maxIds = 8 * 8 * 4096;

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		rx, ry, rvx, rvy, rt: POINTER TO ARRAY OF INTEGER;	(* эталон по номеру частицы *)
		live: POINTER TO ARRAY OF BOOLEAN;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		Life.mutations := EnvMut("LIFE_MUT"); VG.mutations := EnvMut("VGRAIN_MUT")
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Life.mutations := {}; VG.mutations := {}
	END Teardown;

	PROCEDURE Make (g, k, per, seed: INTEGER);
		VAR res, n: INTEGER;
	BEGIN
		Life.Init(g, k, per, seed, res); UnitAssert.EqualInt(0, res, "мир создан");
		n := Life.Run(0)
	END Make;

	PROCEDURE Sums (OUT total, h1, h2: LONGINT; VAR by: ARRAY OF LONGINT; OUT outside, lo, hi: INTEGER);
	BEGIN
		Life.Audit(total, by, h1, h2, outside, lo, hi)
	END Sums;

	(* --- эталон --------------------------------------------------------------------- *)

	PROCEDURE Quot (x, y: INTEGER): INTEGER;
	BEGIN
		IF x >= 0 THEN RETURN x DIV y ELSE RETURN -((-x) DIV y) END
	END Quot;

	PROCEDURE Wrap (d, w: INTEGER): INTEGER;
	(* кратчайшая разность на торе шириной w *)
	BEGIN
		IF d > w DIV 2 THEN RETURN d - w ELSIF d < -(w DIV 2) THEN RETURN d + w ELSE RETURN d END
	END Wrap;

	PROCEDURE Clamp (v: INTEGER): INTEGER;
	BEGIN
		IF v > Life.vmax THEN RETURN Life.vmax ELSIF v < -Life.vmax THEN RETURN -Life.vmax ELSE RETURN v END
	END Clamp;

	PROCEDURE TakeSnapshot (n: INTEGER);
	(* снимок мира — в массивы эталона по номеру частицы; n — число частиц *)
		VAR i, id: INTEGER;
	BEGIN
		Life.Snapshot;
		UnitAssert.EqualInt(n, Life.snapN, "в снимке все частицы");
		IF rx = NIL THEN
			NEW(rx, maxIds); NEW(ry, maxIds); NEW(rvx, maxIds); NEW(rvy, maxIds); NEW(rt, maxIds); NEW(live, maxIds)
		END;
		FOR i := 0 TO maxIds - 1 DO live[i] := FALSE END;
		FOR i := 0 TO Life.snapN - 1 DO
			id := Life.pid[i];
			rx[id] := Life.px[i]; ry[id] := Life.py[i]; rvx[id] := Life.pvx[i]; rvy[id] := Life.pvy[i];
			rt[id] := Life.pt[i]; live[id] := TRUE
		END
	END TakeSnapshot;

	PROCEDURE Reference (steps: INTEGER);
	(* прямой счёт всех пар: каждая частица со всеми, на торе *)
		VAR s, i, j, w, dx, dy, r2, r, ax, ay: INTEGER; ids: POINTER TO ARRAY OF INTEGER; n: INTEGER;
			nx, ny, nvx, nvy: POINTER TO ARRAY OF INTEGER;
	BEGIN
		w := Life.Side();
		NEW(ids, Life.snapN); n := 0;
		FOR i := 0 TO maxIds - 1 DO IF live[i] THEN ids[n] := i; INC(n) END END;
		NEW(nx, maxIds); NEW(ny, maxIds); NEW(nvx, maxIds); NEW(nvy, maxIds);
		FOR s := 1 TO steps DO
			FOR i := 0 TO n - 1 DO
				ax := 0; ay := 0;
				FOR j := 0 TO n - 1 DO
					IF i # j THEN
						dx := Wrap(rx[ids[j]] - rx[ids[i]], w); dy := Wrap(ry[ids[j]] - ry[ids[i]], w);
						r2 := dx * dx + dy * dy;
						IF (dx > -Life.R) & (dx < Life.R) & (dy > -Life.R) & (dy < Life.R) & (r2 < Life.R * Life.R) & (r2 > 0) THEN
							r := Life.Dist(r2);
							r2 := Life.Law(rt[ids[i]], rt[ids[j]], r);
							INC(ax, Quot(r2 * dx, r)); INC(ay, Quot(r2 * dy, r))
						END
					END
				END;
				nvx[ids[i]] := Clamp(Quot(rvx[ids[i]] * Life.friction, 4096) + Quot(ax, Life.gain));
				nvy[ids[i]] := Clamp(Quot(rvy[ids[i]] * Life.friction, 4096) + Quot(ay, Life.gain))
			END;
			FOR i := 0 TO n - 1 DO
				rvx[ids[i]] := nvx[ids[i]]; rvy[ids[i]] := nvy[ids[i]];
				rx[ids[i]] := (rx[ids[i]] + rvx[ids[i]] + w) MOD w; ry[ids[i]] := (ry[ids[i]] + rvy[ids[i]] + w) MOD w
			END
		END
	END Reference;

	PROCEDURE RunTo (limit, every: INTEGER);
	(* Шаги до limit; every > 0 — каждые every шагов все клетки выгружаются в хранилище (в покое) *)
		VAR t, n, u: INTEGER;
	BEGIN
		IF every <= 0 THEN n := Life.Run(limit); RETURN END;
		t := 0;
		WHILE t < limit DO
			t := MIN(t + every, limit); n := Life.Run(t);
			IF t < limit THEN
				u := Life.Unload(); UnitAssert.EqualInt(Life.g * Life.g, u, "выгружены все клетки");
				UnitAssert.EqualInt(0, Life.kind.active, "в памяти клеток не осталось")
			END
		END
	END RunTo;

	PROCEDURE SameAsReference (g, k, per, seed, steps, every: INTEGER);
		VAR i, id, bad, n: INTEGER;
	BEGIN
		Make(g, k, per, seed); n := g * g * per;
		TakeSnapshot(n);
		Reference(steps);
		RunTo(steps, every);
		Life.Snapshot;
		UnitAssert.EqualInt(n, Life.snapN, "частиц столько же");
		bad := 0;
		FOR i := 0 TO Life.snapN - 1 DO
			id := Life.pid[i];
			IF ~live[id] OR (rx[id] # Life.px[i]) OR (ry[id] # Life.py[i]) OR (rvx[id] # Life.pvx[i])
					OR (rvy[id] # Life.pvy[i]) OR (rt[id] # Life.pt[i]) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "каждая частица — там же и с той же скоростью, что в прямом счёте")
	END SameAsReference;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestKindRegistered*;
	BEGIN
		Make(3, 2, 4, 1);
		UnitAssert.True(Life.kind # NIL, "вид зарегистрирован: в состоянии клетки нет указателей, раскладка одна")
	END TestKindRegistered;

	PROCEDURE TestCountsPreserved*;
	(* число частиц каждого вида сохраняется, все в своих клетках, клетки на одном шаге *)
		VAR t0, t1, h0, h1, a0, a1: LONGINT; b0, b1: ARRAY 8 OF LONGINT; o0, o1, l0, m0, l1, m1, v, n: INTEGER;
	BEGIN
		Make(6, 4, 24, 7);
		Sums(t0, h0, a0, b0, o0, l0, m0);
		UnitAssert.True(t0 = 864, "в начале 6 * 6 * 24 частиц");
		n := Life.Run(200);
		Sums(t1, h1, a1, b1, o1, l1, m1);
		UnitAssert.True(t1 = t0, "частиц столько же: ни одна не потерялась и не двоится");
		FOR v := 0 TO 3 DO UnitAssert.True(b1[v] = b0[v], "число частиц вида сохранилось") END;
		UnitAssert.EqualInt(0, o1, "все частицы — в своей клетке");
		UnitAssert.EqualInt(200, l1, "самая отставшая клетка — на последнем шаге");
		UnitAssert.EqualInt(200, m1, "самая ушедшая клетка — на последнем шаге");
		UnitAssert.True(h1 # h0, "частицы двигались");
		UnitAssert.True(Life.handed > 0, "частицы переходили в соседние клетки");
		UnitAssert.True(Life.refused = 0, "отказов Tell нет")
	END TestCountsPreserved;

	PROCEDURE TestSameSeedSameHash*;
		VAR t, h1, h2, g1, g2, a, b: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi, n: INTEGER;
	BEGIN
		Make(5, 4, 20, 11); n := Life.Run(80);
		Sums(t, h1, g1, by, o, lo, hi);
		Make(5, 4, 20, 11); n := Life.Run(80);
		Sums(t, h2, g2, by, o, lo, hi);
		UnitAssert.True(h1 = h2, "два прогона с одним зерном — один хеш");
		UnitAssert.True(g1 = g2, "и второй хеш");
		Make(5, 4, 20, 12); n := Life.Run(80);
		Sums(t, a, b, by, o, lo, hi);
		UnitAssert.True(a # h1, "другое зерно — другой хеш");
		Make(5, 4, 20, 11); n := Life.Run(30); n := Life.Run(80);
		Sums(t, a, b, by, o, lo, hi);
		UnitAssert.True((a = h1) & (b = g1), "шаги, разбитые на два Run, дают тот же итог");
	END TestSameSeedSameHash;

	PROCEDURE TestMatchesDirectSum*;
	(* то же, что счёт всех пар без клеток: ореол и переходы через границу — точно *)
	BEGIN
		SameAsReference(5, 3, 14, 3, 60, 0)
	END TestMatchesDirectSum;

	PROCEDURE TestMatchesDirectSumWithOverflow*;
	(* клетка с 60 частицами не помещается в состояние (48): остальные — в пуле узла *)
	BEGIN
		SameAsReference(4, 3, 60, 5, 40, 0);
		UnitAssert.True(Life.ppeak > 48, "в клетке больше 48 частиц (прежние места под частицы кончились бы)")
	END TestMatchesDirectSumWithOverflow;

	PROCEDURE TestGoldenHash*;
	(* хеш прогона из ObxLife.Do одинаков на i386 и amd64 (целая арифметика) *)
		VAR t, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi, n: INTEGER;
	BEGIN
		Make(6, 4, 24, 7); n := Life.Run(200);
		Sums(t, h1, h2, by, o, lo, hi);
		UnitAssert.True(h1 = -67499073914, "хеш после 200 шагов")
	END TestGoldenHash;

	PROCEDURE TestUnloadMatchesDirectSum*;
	(* каждые 7 шагов все клетки уходят в хранилище и поднимаются: те же частицы, что в прямом счёте *)
	BEGIN
		SameAsReference(5, 3, 14, 3, 60, 7)
	END TestUnloadMatchesDirectSum;

	PROCEDURE TestUnloadWithOverflowMatchesDirectSum*;
	(* то же при 60 частицах на клетку: сверх прежних 48 мест и ореол — тоже в снимке *)
	BEGIN
		SameAsReference(4, 3, 60, 5, 40, 5);
		UnitAssert.True(Life.ppeak > 48, "клетки были полнее 48 частиц");
		UnitAssert.True(Life.kind.passivations >= 16 * 7, "клетки выгружались")
	END TestUnloadWithOverflowMatchesDirectSum;

	PROCEDURE TestUnloadGoldenHash*;
	(* после выгрузок каждые 3 шага хеш тот же, что без них (золотой) *)
		VAR t, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi: INTEGER;
	BEGIN
		Make(6, 4, 24, 7); RunTo(200, 3);
		Sums(t, h1, h2, by, o, lo, hi);
		UnitAssert.True(h1 = -67499073914, "золотой хеш после 200 шагов с выгрузками");
		UnitAssert.EqualInt(0, o, "все частицы — в своих клетках");
		UnitAssert.True(Life.kind.loads >= 36 * 60, "клетки поднимались из снимков")
	END TestUnloadGoldenHash;

	PROCEDURE TestUnloadMidRun*;
	(* выгрузка посреди счёта: между порциями разбора писем выгружаются клетки с пустым ящиком — на шаге,
	   с ореолом и письмами вперёд в клетке; итог — тот же хеш *)
		VAR t1, h1, h2, g1, g2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi, n, u, total: INTEGER;
	BEGIN
		Make(5, 4, 20, 11); n := Life.Run(80);
		Sums(t1, h1, g1, by, o, lo, hi);
		Make(5, 4, 20, 11);
		Life.Launch(80); total := 0;
		WHILE ActorV.Ready() > 0 DO n := ActorV.Run(37); u := Life.Unload(); INC(total, u) END;
		UnitAssert.True(total > 25 * 20, "клетки выгружались посреди счёта");
		n := Life.Run(80);	(* поднимает выгруженные и доводит до конца *)
		Sums(t1, h2, g2, by, o, lo, hi);
		UnitAssert.True(h1 = h2, "хеш тот же, что без выгрузок");
		UnitAssert.True(g1 = g2, "и второй хеш");
		UnitAssert.EqualInt(80, lo, "все клетки на последнем шаге");
		UnitAssert.EqualInt(80, hi, "и самая ушедшая тоже")
	END TestUnloadMidRun;

	PROCEDURE TestNoAllocationsOnStep*;
		VAR n: INTEGER; a0: LONGINT;
	BEGIN
		Make(8, 5, 20, 2); n := Life.Run(20);
		a0 := Kernel.AllocCount();
		n := Life.Run(80);
		UnitAssert.EqualInt(0, SHORT(Kernel.AllocCount() - a0), "шаги клеток без выделений");
		UnitAssert.True(Life.cellSteps >= 64 * 80, "шаги сделаны")
	END TestNoAllocationsOnStep;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Put (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr(" "); Console.WriteStr(name); Console.WriteStr("="); Console.WriteStr(d)
	END Put;

	PROCEDURE Bench*;
	(** Замер на одной нити: --G клеток по стороне, --K видов, --PER частиц на клетку, --SEED зерно,
		--WARM шагов разгона, --STEPS замеряемых шагов. Одна строка LIFE ... *)
		VAR g, k, per, seed, warm, steps, res, n: INTEGER; t0, ms, a0, a1, p0, i0, s0, h0: LONGINT;
			total, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi: INTEGER;
	BEGIN
		g := GetInt("G", 16); k := GetInt("K", 6); per := GetInt("PER", 16); seed := GetInt("SEED", 2);
		warm := GetInt("WARM", 100); steps := GetInt("STEPS", 400);
		Life.Init(g, k, per, seed, res); ASSERT(res = 0, 100);
		n := Life.Run(0); n := Life.Run(warm);
		p0 := Life.pairs; i0 := Life.inRange; s0 := Life.sent; h0 := Life.cellSteps;
		a0 := Kernel.AllocCount(); t0 := Services.Ticks();
		n := Life.Run(warm + steps);
		ms := Services.Ticks() - t0; a1 := Kernel.AllocCount() - a0;
		IF ms < 1 THEN ms := 1 END;
		Sums(total, h1, h2, by, o, lo, hi);
		Console.WriteStr("LIFE");
		Put("cells", LONG(g) * g); Put("particles", total); Put("steps", steps); Put("ms", ms);
		Put("steps_per_s", steps * 1000 DIV ms);
		Put("particle_steps_per_s", total * steps * 1000 DIV ms);
		Put("pairs_checked_per_s", (Life.pairs - p0) * 1000 DIV ms);
		Put("interactions_per_s", (Life.inRange - i0) * 1000 DIV ms);
		Put("messages_per_s", (Life.sent - s0) * 1000 DIV ms);
		Put("allocs", a1); Put("pool_peak", Life.ppeak); Put("outside", o); Put("refused", Life.refused);
		Console.WriteLn
	END Bench;

END Obx_devLife.
