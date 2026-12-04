# Overview by Example: ObxAnts

Ants in a cluster: up to a million ants walk the field for food while cluster nodes join, leave and
crash. The example shows how `ActorVGrain` virtual actors move between `ActorVNet` nodes without
losing state (decision: ADR 0095; the kernel: [Actors.md](../../Actor/Docu/Actors.md)).

The actor is a herd: a group of ants with one address and a pointer-free state record. With as many
herds as ants every ant is its own virtual actor (60 ants of `Start`). A million ants are a thousand
herds of a thousand: an ant is two bytes in the herd record.

`Do` runs in one process: herds step, are passivated to the store and raised by the next letter. The
cluster runs in separate processes: a node is `ObxAntsNode`, the window is `ObxAntsView`.

```
MODULE ObxAnts;
(** Муравьи в кластере: виртуальные акторы ActorVGrain, которые переезжают между узлами (ADR 0095).

	Стадо — виртуальный актор вида "herd" (ключ — номер стада + 1): запись
	Herd без указателей — счётчик шагов, число принесённого и клетка с
	ношей каждого из его муравьёв (не больше maxPer). Муравей с номером a
	живёт в стаде a MOD herds. Когда стад столько же, сколько муравьёв,
	каждый муравей — отдельный актор; миллион муравьёв — тысяча стад по
	тысяче.

	Шаг — письмо Go с номером шага, который ждёт пастух (round). Стадо
	шагает, только если round равен его счётчику: письмо, отправленное
	дважды (пастух повторяет его, пока не увидит новый счётчик) или
	пришедшее от прежнего владельца, лишнего шага не делает. Каждый
	муравей переходит в следующую клетку (Next). Клетка — функция номера
	муравья, номера шага и прежней клетки: стадо, прошедшее те же шаги без
	переездов и падений, приходит в те же клетки (Replay,
	Obx_devAnts.Check). Без еды муравей идёт к своему месту с едой, с
	едой — к гнезду в середине поля; каждый третий шаг случайный.

	Гнездо — виртуальный актор вида "nest" с ключом 1: общий счётчик
	еды. Стадо после шага сообщает ему, сколько принесло всего (Food), а не
	«ещё одну»: повтор письма счётчик не меняет, и гнездо, поднятое заново,
	догоняет счёт со следующими письмами. Письмо Look просит стадо
	повторить Food без шага.

	Пастух — не актор, а обход узла (ObxAntsNode): тем стадам, ключами
	которых владеет узел, он шлёт Go с последним увиденным счётчиком.
	Короткий прогон Do — один процесс: стада шагают, выгружаются в
	хранилище и поднимаются с теми же клетками. Кластер в процессах —
	ObxAntsNode, окно — ObxAntsView.

	Горячий путь (Handle) выделений не делает: состояние — ячейка
	ActorVGrain вне кучи, письма — записи на стеке. *)

	IMPORT Console, Strings, ActorV, VG := ActorVGrain;

	CONST
		size* = 24;	(** сторона поля в клетках *)
		nest* = size DIV 2;	(** клетка гнезда по обеим осям *)
		maxHerds* = 1024;	(** предел числа стад *)
		maxPer* = 1024;	(** предел муравьёв в стаде *)
		maxDots* = 8192;	(** муравьёв, чьи клетки показывает окно *)
		carryBit = 32;	(* ноша в байте клетки x: клетка меньше 32 *)
		places = 8;	(* мест с едой: углы и середины сторон *)

		(** порчи — только для тестов (mutations) *)
		mutNoFence* = 0;	(** Go шагает при любом round: повтор письма — лишний шаг *)
		mutNoFood* = 1;	(** стадо не сообщает гнезду, сколько принесло *)
		mutNestAdds* = 2;	(** гнездо прибавляет число из письма, а не берёт наибольшее *)

	TYPE
		(** Стадо: муравьи с номерами h, h + herds, h + 2 * herds … *)
		Herd* = RECORD (VG.State)
			steps-, brought-: INTEGER;	(** сделано шагов; сколько раз муравьи стада принесли еду *)
			n-, ignored-: INTEGER;	(** муравьёв в стаде (0 — не заведены); писем Go с чужим round *)
			x-, y-: ARRAY maxPer OF BYTE	(** клетка; бит carryBit в x — ноша *)
		END;

		(** Гнездо: общий счётчик еды. *)
		Nest* = RECORD (VG.State)
			total-, pad: INTEGER;
			got-: ARRAY maxHerds OF INTEGER	(** учтено от каждого стада *)
		END;

		Go* = RECORD (ActorV.Msg) round*: INTEGER END;	(** стаду: шаг, если счётчик равен round *)
		Look* = RECORD (ActorV.Msg) END;	(** стаду: повторить Food *)
		Food* = RECORD (ActorV.Msg) herd*, count*: INTEGER END;	(** гнезду: стадо herd принесло всего count *)

		(** Копия состояния стада: VG.With(id, v). *)
		HerdView* = RECORD (ActorV.Visitor) h*: Herd END;
		NestView* = RECORD (ActorV.Visitor) total*: INTEGER END;

	VAR
		ants-, herds-: INTEGER;	(** муравьёв и стад в кластере (Configure) *)
		herdKind-, nestKind-: VG.Kind;	(** NIL до Register *)
		mutations*: SET;

	(* --- модель -------------------------------------------------------------- *)

	PROCEDURE Configure* (nAnts, nHerds: INTEGER);
	(** Число муравьёв и стад — одно на все узлы кластера.
		Пред: 0 < nHerds <= maxHerds — 20; nHerds <= nAnts — 21; в стаде не больше maxPer — 22.
		Пост: муравей a живёт в стаде a MOD nHerds. *)
	BEGIN
		ASSERT((nHerds > 0) & (nHerds <= maxHerds), 20); ASSERT(nHerds <= nAnts, 21);
		ASSERT((nAnts + nHerds - 1) DIV nHerds <= maxPer, 22);
		ants := nAnts; herds := nHerds
	END Configure;

	PROCEDURE Size* (herd: INTEGER): INTEGER;
	(** Пост: сколько муравьёв в стаде herd. *)
	BEGIN
		RETURN (ants - herd + herds - 1) DIV herds
	END Size;

	PROCEDURE Rand* (ant, step, salt: INTEGER): INTEGER;
	(** Пост: число 0 .. 65536, одно и то же для тех же ant, step и salt. *)
		VAR h: INTEGER;
	BEGIN
		h := ((ant MOD 1009) * 7919 + (ant DIV 1009 MOD 1013) * 104729
			+ (step MOD 100003) * 31 + (salt MOD 16) * 101 + 17) MOD 65521;
		(* произведение половин числа: числа с соседними salt не идут парой *)
		h := ((h MOD 257) * (h DIV 257 + 3 + salt MOD 16) + h) MOD 65537;
		h := (h * 75 + 74) MOD 65537;
		RETURN h
	END Rand;

	PROCEDURE Place* (ant: INTEGER; OUT x, y: INTEGER);
	(** Пост: клетка с едой муравья ant: один из углов или середина стороны. *)
		VAR k: INTEGER;
	BEGIN
		k := Rand(ant, 0, 7) MOD places;
		CASE k OF
		| 0: x := 1; y := 1
		| 1: x := size - 2; y := 1
		| 2: x := 1; y := size - 2
		| 3: x := size - 2; y := size - 2
		| 4: x := nest; y := 1
		| 5: x := nest; y := size - 2
		| 6: x := 1; y := nest
		| 7: x := size - 2; y := nest
		END
	END Place;

	PROCEDURE Start* (ant: INTEGER; OUT x, y: INTEGER);
	(** Пост: клетка, с которой муравей ant начинает путь. *)
	BEGIN
		x := Rand(ant, 0, 3) MOD size; y := Rand(ant, 0, 4) MOD size
	END Start;

	PROCEDURE Sign (d: INTEGER): INTEGER;
	BEGIN
		IF d > 0 THEN RETURN 1 ELSIF d < 0 THEN RETURN -1 ELSE RETURN 0 END
	END Sign;

	PROCEDURE Clamp (v: INTEGER): INTEGER;
	BEGIN
		IF v < 0 THEN RETURN 0 ELSIF v > size - 1 THEN RETURN size - 1 ELSE RETURN v END
	END Clamp;

	PROCEDURE Next* (ant, step, x, y: INTEGER; carry: BOOLEAN;
		OUT nx, ny: INTEGER; OUT ncarry, brought: BOOLEAN);
	(** Шаг step муравья ant из клетки (x, y).
		Пост: (nx, ny) — соседняя клетка поля или та же; без еды муравей
		идёт к Place(ant) и берёт еду рядом с ней, с едой — к гнезду;
		каждый третий шаг в среднем случайный. brought — этим шагом еда
		донесена до гнезда, тогда ncarry = FALSE. *)
		VAR tx, ty, dx, dy: INTEGER;
	BEGIN
		IF carry THEN tx := nest; ty := nest ELSE Place(ant, tx, ty) END;
		IF Rand(ant, step, 0) MOD 3 = 0 THEN
			dx := Rand(ant, step, 1) MOD 3 - 1; dy := Rand(ant, step, 2) MOD 3 - 1
		ELSE
			dx := Sign(tx - x); dy := Sign(ty - y)
		END;
		nx := Clamp(x + dx); ny := Clamp(y + dy);
		ncarry := carry; brought := FALSE;
		IF carry THEN
			IF (nx = nest) & (ny = nest) THEN ncarry := FALSE; brought := TRUE END
		ELSIF (ABS(nx - tx) <= 1) & (ABS(ny - ty) <= 1) THEN ncarry := TRUE
		END
	END Next;

	PROCEDURE Replay* (herd, steps: INTEGER): INTEGER;
	(** Пост: сколько принесёт стадо herd за шаги 1 .. steps с клеток Start, без кластера. *)
		VAR i, s, a, x, y, nx, ny, brought: INTEGER; c, nc, g: BOOLEAN;
	BEGIN
		brought := 0;
		FOR i := 0 TO Size(herd) - 1 DO
			a := herd + i * herds; Start(a, x, y); c := FALSE;
			FOR s := 1 TO steps DO
				Next(a, s, x, y, c, nx, ny, nc, g);
				x := nx; y := ny; c := nc; IF g THEN INC(brought) END
			END
		END;
		RETURN brought
	END Replay;

	PROCEDURE PerHerd* (): INTEGER;
	(** Пост: сколько муравьёв одного стада показывает окно. *)
		VAR k: INTEGER;
	BEGIN
		k := maxDots DIV herds; IF k > maxPer THEN k := maxPer END;
		RETURN k
	END PerHerd;

	(* --- стадо ---------------------------------------------------------------- *)

	PROCEDURE (IN h: Herd) Ant* (i: INTEGER; OUT x, y: INTEGER; OUT carry: BOOLEAN), NEW;
	(** Пред: 0 <= i < h.n. Пост: клетка и ноша i-го муравья стада. *)
		VAR b: INTEGER;
	BEGIN
		b := h.x[i] MOD 256; carry := b >= carryBit; x := b MOD carryBit; y := h.y[i] MOD 256
	END Ant;

	PROCEDURE (VAR h: Herd) Born (herd: INTEGER), NEW;
		VAR i, x, y: INTEGER;
	BEGIN
		h.n := Size(herd);
		FOR i := 0 TO h.n - 1 DO
			Start(herd + i * herds, x, y); h.x[i] := SHORT(SHORT(x)); h.y[i] := SHORT(SHORT(y))
		END
	END Born;

	PROCEDURE (VAR h: Herd) Tell (herd: INTEGER), NEW;
		VAR f: Food; id: VG.Id;
	BEGIN
		IF mutNoFood IN mutations THEN RETURN END;
		f.herd := herd; f.count := h.brought;
		VG.IdOf(nestKind, 1, id); IF VG.Tell(id, f) THEN END
	END Tell;

	PROCEDURE (VAR h: Herd) Step (herd: INTEGER), NEW;
		VAR i, a, x, y, nx, ny: INTEGER; c, nc, g: BOOLEAN;
	BEGIN
		INC(h.steps);
		FOR i := 0 TO h.n - 1 DO
			a := herd + i * herds; h.Ant(i, x, y, c);
			Next(a, h.steps, x, y, c, nx, ny, nc, g);
			IF nc THEN nx := nx + carryBit END;
			h.x[i] := SHORT(SHORT(nx)); h.y[i] := SHORT(SHORT(ny));
			IF g THEN INC(h.brought) END
		END
	END Step;

	PROCEDURE (VAR h: Herd) Handle* (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR herd: INTEGER;
	BEGIN
		herd := SHORT(self.key - 1);
		IF h.n = 0 THEN h.Born(herd) END;
		WITH m: Go DO
			IF (m.round = h.steps) OR (mutNoFence IN mutations) THEN h.Step(herd); h.Tell(herd)
			ELSE INC(h.ignored)
			END
		| m: Look DO h.Tell(herd)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR n: Nest) Handle* (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Food DO
			IF (m.herd >= 0) & (m.herd < maxHerds) THEN
				IF mutNestAdds IN mutations THEN INC(n.total, m.count); n.got[m.herd] := m.count
				ELSIF m.count > n.got[m.herd] THEN INC(n.total, m.count - n.got[m.herd]); n.got[m.herd] := m.count
				END
			END
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: HerdView) Do* (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.h := s(Herd)
	END Do;

	PROCEDURE (VAR v: NestView) Do* (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.total := s(Nest).total
	END Do;

	(* --- виды и адреса -------------------------------------------------------- *)

	PROCEDURE Register* (herdStore, nestStore: VG.Store);
	(** Виды "herd" и "nest" (на всех узлах в одном порядке). Хранилище NIL — вид без снимков.
		Пред: виды ещё не заведены — 20. *)
		VAR h: Herd; n: Nest; none: VG.NoTemp; res: INTEGER;
	BEGIN
		ASSERT(herdKind = NIL, 20);
		VG.RegisterKind("herd", h, none, herdStore, herdKind, res); ASSERT(res = 0, 100);
		VG.RegisterKind("nest", n, none, nestStore, nestKind, res); ASSERT(res = 0, 101)
	END Register;

	PROCEDURE HerdId* (herd: INTEGER; OUT id: VG.Id);
	BEGIN
		VG.IdOf(herdKind, herd + 1, id)
	END HerdId;

	PROCEDURE NestId* (OUT id: VG.Id);
	BEGIN
		VG.IdOf(nestKind, 1, id)
	END NestId;

	PROCEDURE Total* (): INTEGER;
	(** Пост: еды в гнезде, если гнездо поднято в этом процессе; иначе -1. *)
		VAR id: VG.Id; v: NestView;
	BEGIN
		NestId(id);
		IF VG.Active(id) & VG.With(id, v) THEN RETURN v.total END;
		RETURN -1
	END Total;

	(* --- короткий прогон ------------------------------------------------------ *)

	PROCEDURE WInt (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END WInt;

	PROCEDURE Walk* (rounds: INTEGER);
	(** rounds обходов всех стад в одном процессе: каждому — Go с его счётчиком, затем ActorV.Run.
		Пред: не из обработчика. *)
		VAR r, a, k: INTEGER; id: VG.Id; g: Go; l: Look; v: HerdView;
	BEGIN
		FOR r := 1 TO rounds DO
			FOR a := 0 TO herds - 1 DO	(* выгруженные — поднять: счётчик шагов из снимка *)
				HerdId(a, id); IF ~VG.Active(id) & VG.Tell(id, l) THEN END
			END;
			k := ActorV.Run(-1);
			FOR a := 0 TO herds - 1 DO
				HerdId(a, id);
				IF VG.With(id, v) THEN g.round := v.h.steps; IF VG.Tell(id, g) THEN END END
			END;
			k := ActorV.Run(-1)
		END
	END Walk;

	PROCEDURE Sum* (OUT steps, brought, bad: INTEGER);
	(** Шаги и принесённое всех стад процесса; bad — стад, которых нет или чьё принесённое
		не равно пути без кластера (Replay). Пред: стада подняты (поднимает With). *)
		VAR a: INTEGER; id: VG.Id; v: HerdView;
	BEGIN
		steps := 0; brought := 0; bad := 0;
		FOR a := 0 TO herds - 1 DO
			HerdId(a, id);
			IF VG.With(id, v) THEN
				INC(steps, v.h.steps); INC(brought, v.h.brought);
				IF Replay(a, v.h.steps) # v.h.brought THEN INC(bad) END
			ELSE INC(bad)
			END
		END
	END Sum;

	PROCEDURE Do*;
	(** Короткий прогон в одном процессе: 1200 муравьёв в 12 стадах шагают,
		выгружаются в хранилище, поднимаются следующим письмом и шагают
		дальше; принесённое каждым стадом равно пути без выгрузок, еда в
		гнезде — сумме принесённого. *)
		CONST all = 1200; units = 12; rounds = 40;
		VAR steps, brought, bad, k, n, a, food: INTEGER; st: VG.MemStore; id: VG.Id;
	BEGIN
		Configure(all, units);
		IF herdKind = NIL THEN st := VG.NewMemStore(); Register(st, st) END;
		Console.WriteStr("ObxAnts: "); WInt(all); Console.WriteStr(" ants in "); WInt(units); Console.WriteStr(" herds");
		Console.WriteLn;
		Walk(rounds); Sum(steps, brought, bad);
		Console.WriteStr("steps="); WInt(steps); Console.WriteStr(" brought="); WInt(brought); Console.WriteLn;
		k := 0;
		FOR a := 0 TO herds - 1 DO HerdId(a, id); IF VG.Passivate(id) THEN INC(k) END END;
		n := ActorV.Run(-1);
		Console.WriteStr("herds passivated: "); WInt(k); Console.WriteLn;
		Walk(rounds);
		Sum(steps, brought, bad);
		food := Total();
		Console.WriteStr("steps="); WInt(steps); Console.WriteStr(" brought="); WInt(brought);
		Console.WriteStr(" nest="); WInt(food); Console.WriteStr(" bad="); WInt(bad);
		IF (bad = 0) & (food = brought) THEN Console.WriteStr(" ok") ELSE Console.WriteStr(" bad") END;
		Console.WriteLn
	END Do;

BEGIN
	ants := 60; herds := 60
END ObxAnts.
```

Build and run:

   ObxAnts.Do

```
echo 'ObxAnts.Do' | tools/run64.sh --kernel active
```

The log shows:

```
ObxAnts: 1200 ants in 12 herds
steps=480 brought=805
herds passivated: 12
steps=960 brought=2264 nest=2264 bad=0 ok
```

What happened:

1. A herd is a virtual actor of kind `"herd"`, key = herd number + 1. It exists once written to: the
   first letter raises it from a snapshot or starts its ants at `Start`.
2. `Walk` sends each herd `Go` with its step counter. A herd steps only when the counter matches: a
   repeated letter makes no extra step.
3. An ant's cell is a function of its number, the step number and the previous cell (`Next`), so
   `Replay` walks the same steps without actors and compares the food: `bad=0`.
4. All herds are passivated and raised again by the next letter with the same cells and counters.
5. The nest is a virtual actor `"nest"`. A herd tells it the total it brought and the nest keeps the
   largest number: a repeated letter does not change the sum, `brought` equals `nest`.

## The cluster in processes

`ObxAntsNode` is a `blackbox-console` process with an `ActorVNet` node over TCP (port `PORT + number`).
Herd snapshots are in `N<number>.snap` of the run directory, one per letter, before letters go to the
wire. Membership is by files: a node writes the time to `N<number>.beat` every 100 ms; a node whose
time is older than 1.5 s is dead. The youngest live node adopts its snapshots: it opens the dead
node's file as a second store layer and hands the keys to their new owners (`ActorVNet.Rebalance`).
A shepherd sends `Go` only to herds its node has owned for at least a second, so the snapshot from
the previous owner arrives before the first letter. Node clocks must agree.

Processes are started and killed through `Os` (`ProcLaunch`, `ProcAlive`, `ProcKill`), the same on
Linux and Windows.

## The cluster in a window

The window commands start the nodes and show the field. A dot is an ant, its colour is the node
driving its herd. A box on the right is a node, an icon in the box is a herd. The run directory is
`<temp directory>/ObxAnts/run-<time>` with node logs `log-N<number>.txt`.

- !ObxAntsView.Start — 60 ants, each a separate actor;
- !ObxAntsView.Start1k — 1000 ants in 100 herds;
- !ObxAntsView.Start100k — 100 000 ants in 100 herds;
- !ObxAntsView.Start1m — 1 000 000 ants in 1000 herds.

Each starts three nodes. Then:

- !ObxAntsView.AddNode — add a node;
- !ObxAntsView.RemoveNode — remove the last node: it saves its herds and exits;
- !ObxAntsView.KillNode — kill the last node;
- !ObxAntsView.Stop — stop the cluster.

## Checks

`Obx_devAnts` (in `tools/tests.txt`) checks the ant step, herds, repeated `Go`, the nest count,
passivation and snapshot moves; the mutations `mutNoFence`, `mutNestAdds`, `mutNoFood` are caught.
`tools/test-ants.sh` calls `Obx_devAnts.Cluster`: three nodes, a fourth and a fifth join, a node is
killed, a node leaves, pause. Every herd is driven by exactly one node, the ant count holds, the new
node gets its share and only it, step counters never go back, the nest holds the food brought, and
each herd's state equals the path without moves. `--million` runs a million ants,
`--mut adopt|food|nestadds` runs a mutation and expects a failure. `tools/test-ants-gui.sh` checks
the window commands without a screen.
