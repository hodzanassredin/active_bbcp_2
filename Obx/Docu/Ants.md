# Overview by Example: ObxAnts

Ants in a cluster: up to a million ants walk a field for food while cluster nodes join, leave and
crash. The example shows how virtual actors move between nodes and keep their state. It belongs to
the guide [Actor/Docu/Cluster.md](../../Actor/Docu/Cluster.md).

The actor of the example is a herd: a group of ants behind one address. When there are as many
herds as ants, every ant is a separate virtual actor; the 60 ants of the `Start` command work this
way. A million ants are 100 herds of 10 000: an ant there is a record in the array of its herd, not
an actor. A million separate actors do not fit the shared journal: five nodes record about 700
steps per second, and one step of each of the million would take more than twenty minutes. The
measurements are in section 20 of [docs/measurements.md](../../docs/measurements.md).

The short run `Do` keeps three nodes in one process, with the network and the journal in memory.
The same code runs in separate processes: a node is `ObxAntsNode`, the window with the field and
the nodes is `ObxAntsView`.

```
MODULE ObxAnts;
(** Муравьи в кластере: виртуальные акторы, которые переезжают между узлами.

	Стадо — виртуальный актор вида "herd" (ActorGrain): адрес — номер
	стада, состояние — клетка поля и ноша каждого его муравья, счётчик
	шагов и число принесённого. Путь муравья начинается в клетке Start. Муравей с номером a живёт в стаде
	a MOD herds. Когда стад столько же, сколько муравьёв, каждый муравей —
	отдельный актор; когда муравьёв миллион, актор — стадо, а муравей —
	запись в его массиве: журнал не успевает писать шаг каждого из
	миллиона по отдельности.

	Шаг — письмо Go. Стадо записывает событие Stepped с номером шага, и
	по этому событию каждый его муравей переходит в следующую клетку
	(Next). Клетка — функция номера муравья, номера шага и прежней
	клетки, поэтому в журнале лежит только номер шага: состояние стада
	на другом узле получается из снимка и повтора шагов после него.
	Номер шага растёт на единицу: журнал принимает запись только с
	ожидаемым номером, поэтому две копии стада на двух узлах не запишут
	один и тот же шаг. Без еды муравей идёт к своему месту с едой, с
	едой — к гнезду в середине поля; каждый третий шаг случайный.

	Гнездо — виртуальный актор вида "nest" с одним ключом "0": общий
	счётчик еды. Ему сообщают, сколько всего принесло каждое стадо (Food),
	а не «ещё одну»: повтор письма счётчик не меняет. Пока идёт запись,
	гнездо копит новые числа в памяти и пишет их одним событием: писем
	много, а записей в журнале — не больше одной за раз.

	Пастух — актор узла, ребёнок хозяина ActorGrain. По письму Drive он
	обходит номера стад и шлёт Go тем, чьим ключом сейчас владеет его
	узел (ActorGrain.Owner); ответы At запоминает, принесённое своими
	стадами передаёт гнезду одним письмом за обход, а наблюдателю шлёт
	сводку Report: какие стада у этого узла и где
	несколько муравьёв каждого. Когда состав кластера меняется, часть
	ключей получает другого владельца — эти стада начинает водить пастух
	того узла.

	Короткий прогон Do — три узла в памяти: к двум узлам вступает третий,
	затем один узел падает. Кластер в процессах — ObxAntsNode, окно с
	полем и узлами — ObxAntsView. *)

	IMPORT Tasks, Services, Console, Strings, Stores,
		ActorCore, ActorJournal, ActorPersist, ActorNet, ActorNetMem, ActorSim, ActorGrain;

	CONST
		size* = 24;	(** сторона поля в клетках *)
		nest* = size DIV 2;	(** клетка гнезда по обеим осям *)
		maxHerds* = 1024;	(** предел числа стад *)
		maxDots* = 8192;	(** муравьёв, чьи клетки попадают в сводку узла *)
		carryBit = 32;	(* ноша в байте клетки x: клетка меньше 32 *)
		places = 8;	(** мест с едой: углы и середины сторон *)
		ownPasses* = 2;	(** обходов подряд владельцем, после которых пастух водит стадо, если не задано иначе *)
		retryDrives = 8;	(* обходов без ответа до повтора письма — сверх трёх обычных сроков ответа *)
		snapSteps = 32;	(** снимок стада каждые snapSteps шагов *)

	TYPE
		Name = ActorCore.Name;
		Msg = ActorCore.Msg;
		Cells* = POINTER TO ARRAY OF BYTE;
		Flags* = POINTER TO ARRAY OF BOOLEAN;
		Ints* = POINTER TO ARRAY OF INTEGER;

		(* --- письма между узлами --------------------------------------------- *)
		Go* = POINTER TO RECORD (ActorNet.Msg) END;	(** стаду: сделать шаг *)
		Look* = POINTER TO RECORD (ActorNet.Msg) END;	(** стаду: ответить, где оно *)
		At* = POINTER TO RECORD (ActorNet.Msg)	(** ответ стада *)
			herd*, n*, steps*, brought*, gaps*: INTEGER;
			dots*: INTEGER;	(** первых муравьёв стада, чьи клетки приложены *)
			x*, y*: Cells; carry*: Flags	(** по dots элементов; NIL при dots = 0 *)
		END;
		Food* = POINTER TO RECORD (ActorNet.Msg)	(** гнезду: стадо herd[i] принесло всего count[i]; n = 0 — только вопрос, сколько еды *)
			n*: INTEGER; herd*, count*: Ints	(** по n элементов; NIL при n = 0 *)
		END;
		Total* = POINTER TO RECORD (ActorNet.Msg) total*: INTEGER END;	(** ответ гнезда *)

		(** Сводка пастуха наблюдателю: стада узла node. *)
		Report* = POINTER TO RECORD (ActorNet.Msg)
			node*: Name;
			slot*: INTEGER;	(** номер узла в кластере *)
			alive*: INTEGER;	(** живых членов, по мнению узла *)
			total*: INTEGER;	(** еды в гнезде, по последнему ответу *)
			ants*: INTEGER;	(** муравьёв в стадах узла *)
			n*: INTEGER;	(** стад в сводке *)
			herd*, steps*, size*, dots*: ARRAY maxHerds OF INTEGER;	(** номер стада, его шаги, муравьёв в нём и сколько их клеток приложено *)
			x*, y*: ARRAY maxDots OF BYTE;	(** клетки приложенных муравьёв, стадо за стадом *)
			carry*: ARRAY maxDots OF BOOLEAN
		END;

		(* --- местное письмо пастуху ------------------------------------------- *)
		Drive* = POINTER TO RECORD (Msg)
			step*: BOOLEAN	(** TRUE — стада шагают; FALSE — стоят: пастух спрашивает только те, о которых ещё не знает *)
		END;

		(* --- события --------------------------------------------------------- *)
		Stepped* = POINTER TO RECORD (ActorPersist.Event) steps*: INTEGER END;
		Fed* = POINTER TO RECORD (ActorPersist.Event)	(** стадо herd[i] принесло всего count[i] *)
			n*: INTEGER; herd*, count*: Ints
		END;

		(** Стадо: муравьи с номерами key, key + herds, key + 2 * herds … *)
		Herd* = POINTER TO RECORD (ActorGrain.Actor)
			n-: INTEGER;	(** муравьёв в стаде; 0 — массивы ещё не заведены *)
			steps*: INTEGER;	(** сделано шагов *)
			brought*: INTEGER;	(** сколько раз муравьи стада принесли еду в гнездо *)
			gaps*: INTEGER;	(** событий с номером шага не по порядку; в рабочем пути 0 *)
			x, y: Cells; carry: Flags	(* клетка и ноша каждого муравья *)
		END;

		(** Гнездо: общий счётчик еды. *)
		Nest* = POINTER TO RECORD (ActorGrain.Actor)
			total*: INTEGER;
			got: ARRAY maxHerds OF INTEGER;	(* учтено от каждого стада *)
			want: ARRAY maxHerds OF INTEGER;	(* наибольшее из писем; больше got — ждёт записи *)
			dirty, busy: BOOLEAN	(* есть что записать; запись идёт *)
		END;

		(** Пастух узла. *)
		Shepherd* = POINTER TO RECORD (ActorCore.Actor)
			cl: ActorGrain.Cluster;
			self-: Name;	(** имя узла *)
			slot-, n-: INTEGER;	(** номер узла и число стад *)
			patience*: INTEGER;	(** обходов подряд владельцем до первого письма стаду; не меньше 1 *)
			drives-: INTEGER;	(** обходов *)
			total-: INTEGER;	(** еды в гнезде, по последнему ответу *)
			regress-: INTEGER;	(** ответов, где счётчик шагов меньше прежнего; в рабочем пути 0 *)
			size-, steps-, brought-, gaps-: ARRAY maxHerds OF INTEGER;
			known-: ARRAY maxHerds OF BOOLEAN;	(** от стада есть ответ с тех пор, как узел им владеет *)
			passes: ARRAY maxHerds OF INTEGER;	(* обходов подряд владельцем *)
			waiting: ARRAY maxHerds OF INTEGER;	(* обходов с отправки письма; 0 — ответ получен *)
			fed: INTEGER;	(* обходов с отправки письма гнезду; 0 — ответ получен *)
			lag, fedLag: INTEGER;	(* за сколько обходов недавно отвечали стада и гнездо *)
			dots: ARRAY maxHerds OF INTEGER;	(* клеток стада в x, y с места herd * per *)
			per: INTEGER;	(* мест на стадо в x, y *)
			x, y: ARRAY maxDots OF BYTE; carry: ARRAY maxDots OF BOOLEAN;
			refs: ARRAY maxHerds OF ActorCore.Ref;
			nestRef: ActorCore.Ref
		END;

		Demo = POINTER TO RECORD (Tasks.Job) END;

	VAR
		ants-, herds-: INTEGER;	(** муравьёв и стад в кластере (Configure) *)
		demoDone: BOOLEAN;
		sink: ActorCore.Ref;	(* наблюдатель; NIL — сводки не шлются *)
		pendingCl: ActorGrain.Cluster; pendingSlot: INTEGER;	(* для фабрики пастуха *)
		made: Shepherd;
		go: Go; look: Look;

	(* --- модель -------------------------------------------------------------- *)

	PROCEDURE Configure* (nAnts, nHerds: INTEGER);
	(** Число муравьёв и стад — одно на все узлы кластера.
		Пред: 0 < nHerds <= maxHerds — 20; nHerds <= nAnts — 21.
		Пост: муравей a живёт в стаде a MOD nHerds. *)
	BEGIN
		ASSERT((nHerds > 0) & (nHerds <= maxHerds), 20); ASSERT(nHerds <= nAnts, 21);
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

	PROCEDURE Key* (herd: INTEGER; OUT s: ARRAY OF CHAR);
	(** Пост: ключ стада herd — его номер текстом. *)
	BEGIN
		Strings.IntToString(herd, s)
	END Key;

	PROCEDURE Num (IN key: ARRAY OF CHAR): INTEGER;
		VAR x, res: INTEGER;
	BEGIN
		Strings.StringToInt(key, x, res);
		IF (res # 0) OR (x < 0) OR (x >= herds) THEN x := 0 END;
		RETURN x
	END Num;

	PROCEDURE PerHerd* (): INTEGER;
	(** Пост: сколько муравьёв одного стада попадает в сводку. *)
	BEGIN
		RETURN maxDots DIV herds
	END PerHerd;

	(* --- письма --------------------------------------------------------------- *)

	PROCEDURE WriteCell (VAR wr: Stores.Writer; x, y: BYTE; carry: BOOLEAN);
	(* Два байта на муравья: клетка x с битом ноши и клетка y. *)
	BEGIN
		IF carry THEN wr.WriteByte(SHORT(SHORT(x + carryBit))) ELSE wr.WriteByte(x) END;
		wr.WriteByte(y)
	END WriteCell;

	PROCEDURE ReadCell (VAR rd: Stores.Reader; OUT x, y: BYTE; OUT carry: BOOLEAN);
	BEGIN
		rd.ReadByte(x); rd.ReadByte(y);
		carry := x >= carryBit;
		IF carry THEN x := SHORT(SHORT(x - carryBit)) END;
		(* чужой кадр: клетка вне поля считается клеткой у края *)
		IF x < 0 THEN x := 0 ELSIF x >= size THEN x := size - 1 END;
		IF y < 0 THEN y := 0 ELSIF y >= size THEN y := size - 1 END
	END ReadCell;

	PROCEDURE (m: Go) Write- (VAR wr: Stores.Writer);
	END Write;

	PROCEDURE (m: Go) Read- (VAR rd: Stores.Reader);
	END Read;

	PROCEDURE (m: Look) Write- (VAR wr: Stores.Writer);
	END Write;

	PROCEDURE (m: Look) Read- (VAR rd: Stores.Reader);
	END Read;

	PROCEDURE (m: At) Write- (VAR wr: Stores.Writer);
		VAR i: INTEGER;
	BEGIN
		wr.WriteInt(m.herd); wr.WriteInt(m.n); wr.WriteInt(m.steps);
		wr.WriteInt(m.brought); wr.WriteInt(m.gaps); wr.WriteInt(m.dots);
		FOR i := 0 TO m.dots - 1 DO WriteCell(wr, m.x[i], m.y[i], m.carry[i]) END
	END Write;

	PROCEDURE (m: At) Read- (VAR rd: Stores.Reader);
		VAR i: INTEGER;
	BEGIN
		rd.ReadInt(m.herd); rd.ReadInt(m.n); rd.ReadInt(m.steps);
		rd.ReadInt(m.brought); rd.ReadInt(m.gaps); rd.ReadInt(m.dots);
		IF (m.dots < 0) OR (m.dots > maxDots) THEN m.dots := 0 END;	(* чужой кадр: клеток нет *)
		IF m.dots > 0 THEN NEW(m.x, m.dots); NEW(m.y, m.dots); NEW(m.carry, m.dots) END;
		FOR i := 0 TO m.dots - 1 DO ReadCell(rd, m.x[i], m.y[i], m.carry[i]) END
	END Read;

	PROCEDURE WritePairs (VAR wr: Stores.Writer; n: INTEGER; herd, count: Ints);
		VAR i: INTEGER;
	BEGIN
		wr.WriteInt(n);
		FOR i := 0 TO n - 1 DO wr.WriteInt(herd[i]); wr.WriteInt(count[i]) END
	END WritePairs;

	PROCEDURE ReadPairs (VAR rd: Stores.Reader; OUT n: INTEGER; OUT herd, count: Ints);
		VAR i: INTEGER;
	BEGIN
		rd.ReadInt(n);
		IF (n < 0) OR (n > maxHerds) THEN n := 0 END;	(* чужой кадр: пар нет *)
		IF n > 0 THEN
			NEW(herd, n); NEW(count, n);
			FOR i := 0 TO n - 1 DO rd.ReadInt(herd[i]); rd.ReadInt(count[i]) END
		END
	END ReadPairs;

	PROCEDURE (m: Food) Write- (VAR wr: Stores.Writer);
	BEGIN
		WritePairs(wr, m.n, m.herd, m.count)
	END Write;

	PROCEDURE (m: Food) Read- (VAR rd: Stores.Reader);
	BEGIN
		ReadPairs(rd, m.n, m.herd, m.count)
	END Read;

	PROCEDURE (m: Total) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteInt(m.total)
	END Write;

	PROCEDURE (m: Total) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadInt(m.total)
	END Read;

	PROCEDURE (m: Report) Write- (VAR wr: Stores.Writer);
		VAR i, k: INTEGER;
	BEGIN
		wr.WriteString(m.node); wr.WriteInt(m.slot); wr.WriteInt(m.alive);
		wr.WriteInt(m.total); wr.WriteInt(m.ants); wr.WriteInt(m.n);
		k := 0;
		FOR i := 0 TO m.n - 1 DO
			wr.WriteInt(m.herd[i]); wr.WriteInt(m.steps[i]); wr.WriteInt(m.size[i]); wr.WriteInt(m.dots[i]);
			INC(k, m.dots[i])
		END;
		FOR i := 0 TO k - 1 DO WriteCell(wr, m.x[i], m.y[i], m.carry[i]) END
	END Write;

	PROCEDURE (m: Report) Read- (VAR rd: Stores.Reader);
		VAR i, k: INTEGER;
	BEGIN
		rd.ReadString(m.node); rd.ReadInt(m.slot); rd.ReadInt(m.alive);
		rd.ReadInt(m.total); rd.ReadInt(m.ants); rd.ReadInt(m.n);
		IF (m.n < 0) OR (m.n > maxHerds) THEN m.n := 0 END;	(* чужой кадр: сводка пуста *)
		k := 0;
		FOR i := 0 TO m.n - 1 DO
			rd.ReadInt(m.herd[i]); rd.ReadInt(m.steps[i]); rd.ReadInt(m.size[i]); rd.ReadInt(m.dots[i]);
			IF (m.dots[i] < 0) OR (k + m.dots[i] > maxDots) THEN m.dots[i] := 0 END;
			INC(k, m.dots[i])
		END;
		FOR i := 0 TO k - 1 DO ReadCell(rd, m.x[i], m.y[i], m.carry[i]) END
	END Read;

	(* --- события -------------------------------------------------------------- *)

	PROCEDURE (e: Stepped) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0); wr.WriteInt(e.steps)
	END Externalize;

	PROCEDURE (e: Stepped) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(e.steps)
	END Internalize;

	PROCEDURE (e: Fed) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0); WritePairs(wr, e.n, e.herd, e.count)
	END Externalize;

	PROCEDURE (e: Fed) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		ReadPairs(rd, e.n, e.herd, e.count)
	END Internalize;

	(* --- стадо ---------------------------------------------------------------- *)

	PROCEDURE (a: Herd) Alloc (n: INTEGER), NEW;
		VAR i, ant, x, y: INTEGER;
	BEGIN
		a.n := n; NEW(a.x, n); NEW(a.y, n); NEW(a.carry, n);
		ant := Num(a.key);
		FOR i := 0 TO n - 1 DO
			Start(ant, x, y); a.x[i] := SHORT(SHORT(x)); a.y[i] := SHORT(SHORT(y)); a.carry[i] := FALSE;
			INC(ant, herds)
		END
	END Alloc;

	PROCEDURE (a: Herd) Init, NEW;
	(* Ключ стада известен только после создания: массивы заводятся при первом обращении. *)
	BEGIN
		IF a.n = 0 THEN a.Alloc(Size(Num(a.key))) END
	END Init;

	PROCEDURE (a: Herd) Ant* (i: INTEGER; OUT x, y: INTEGER; OUT carry: BOOLEAN), NEW;
	(** Пред: 0 <= i < Size(стадо) — 20. Пост: клетка и ноша i-го муравья стада. *)
	BEGIN
		a.Init; ASSERT((i >= 0) & (i < a.n), 20);
		x := a.x[i]; y := a.y[i]; carry := a.carry[i]
	END Ant;

	PROCEDURE (a: Herd) Apply* (e: ActorPersist.Event);
		VAR i, ant, nx, ny: INTEGER; nc, got: BOOLEAN;
	BEGIN
		WITH e: Stepped DO
			a.Init;
			IF e.steps # a.steps + 1 THEN INC(a.gaps) END;	(* шаг пропущен или записан дважды *)
			ant := Num(a.key);
			FOR i := 0 TO a.n - 1 DO
				Next(ant, e.steps, a.x[i], a.y[i], a.carry[i], nx, ny, nc, got);
				a.x[i] := SHORT(SHORT(nx)); a.y[i] := SHORT(SHORT(ny)); a.carry[i] := nc;
				IF got THEN INC(a.brought) END;
				INC(ant, herds)
			END;
			a.steps := e.steps
		ELSE
		END
	END Apply;

	PROCEDURE (a: Herd) Tell (c: ActorCore.Context), NEW;
		VAR m: At; i: INTEGER;
	BEGIN
		a.Init;
		NEW(m); m.herd := Num(a.key); m.n := a.n; m.steps := a.steps;
		m.brought := a.brought; m.gaps := a.gaps;
		m.dots := PerHerd(); IF m.dots > a.n THEN m.dots := a.n END;
		IF m.dots > 0 THEN NEW(m.x, m.dots); NEW(m.y, m.dots); NEW(m.carry, m.dots) END;
		FOR i := 0 TO m.dots - 1 DO m.x[i] := a.x[i]; m.y[i] := a.y[i]; m.carry[i] := a.carry[i] END;
		c.Respond(m)
	END Tell;

	PROCEDURE (a: Herd) Handle* (c: ActorCore.Context; m: Msg);
		VAR e: Stepped;
	BEGIN
		WITH m: Go DO
			NEW(e); e.steps := a.steps + 1; a.Persist(c, e, e.steps)
		| m: Look DO a.Tell(c)
		ELSE
		END
	END Handle;

	PROCEDURE (a: Herd) Persisted* (c: ActorCore.Context; e: ActorPersist.Event);
	BEGIN
		IF e IS Stepped THEN a.Tell(c) END
	END Persisted;

	PROCEDURE (a: Herd) Externalize- (VAR wr: Stores.Writer);
		VAR i: INTEGER;
	BEGIN
		wr.WriteVersion(0); wr.WriteInt(a.n); wr.WriteInt(a.steps); wr.WriteInt(a.brought); wr.WriteInt(a.gaps);
		FOR i := 0 TO a.n - 1 DO WriteCell(wr, a.x[i], a.y[i], a.carry[i]) END
	END Externalize;

	PROCEDURE (a: Herd) Internalize- (VAR rd: Stores.Reader);
		VAR v, i, n: INTEGER;
	BEGIN
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(n); rd.ReadInt(a.steps); rd.ReadInt(a.brought); rd.ReadInt(a.gaps);
		IF n > 0 THEN
			a.n := n; NEW(a.x, n); NEW(a.y, n); NEW(a.carry, n);
			FOR i := 0 TO n - 1 DO ReadCell(rd, a.x[i], a.y[i], a.carry[i]) END
		END
	END Internalize;

	PROCEDURE (a: Herd) Restore* (s: Stores.Store);
		VAR i: INTEGER;
	BEGIN
		WITH s: Herd DO
			a.steps := s.steps; a.brought := s.brought; a.gaps := s.gaps;
			IF s.n > 0 THEN
				a.n := s.n; NEW(a.x, s.n); NEW(a.y, s.n); NEW(a.carry, s.n);
				FOR i := 0 TO s.n - 1 DO a.x[i] := s.x[i]; a.y[i] := s.y[i]; a.carry[i] := s.carry[i] END
			END
		ELSE
		END
	END Restore;

	PROCEDURE NewHerd* (): ActorCore.Actor;
		VAR a: Herd;
	BEGIN
		NEW(a); a.n := 0; a.steps := 0; a.brought := 0; a.gaps := 0;
		a.snapEvery := snapSteps;	(* подъём на другом узле повторяет не весь путь стада *)
		RETURN a
	END NewHerd;

	(* --- гнездо --------------------------------------------------------------- *)

	PROCEDURE (n: Nest) Apply* (e: ActorPersist.Event);
		VAR i, h: INTEGER;
	BEGIN
		WITH e: Fed DO
			FOR i := 0 TO e.n - 1 DO
				h := e.herd[i];
				IF (h >= 0) & (h < maxHerds) & (e.count[i] > n.got[h]) THEN
					INC(n.total, e.count[i] - n.got[h]); n.got[h] := e.count[i];
					IF n.want[h] < n.got[h] THEN n.want[h] := n.got[h] END
				END
			END
		ELSE
		END
	END Apply;

	PROCEDURE (n: Nest) Tell (c: ActorCore.Context), NEW;
		VAR t: Total;
	BEGIN
		NEW(t); t.total := n.total; c.Respond(t)
	END Tell;

	PROCEDURE (n: Nest) Flush (c: ActorCore.Context), NEW;
	(* Одно событие на всё, что накопилось в want сверх учтённого. *)
		VAR e: Fed; h, k: INTEGER;
	BEGIN
		k := 0;
		FOR h := 0 TO maxHerds - 1 DO IF n.want[h] > n.got[h] THEN INC(k) END END;
		n.dirty := FALSE;
		IF k > 0 THEN
			NEW(e); e.n := k; NEW(e.herd, k); NEW(e.count, k); k := 0;
			FOR h := 0 TO maxHerds - 1 DO
				IF n.want[h] > n.got[h] THEN e.herd[k] := h; e.count[k] := n.want[h]; INC(k) END
			END;
			n.busy := TRUE; n.Persist(c, e, n.seq + 1)
		END
	END Flush;

	PROCEDURE (n: Nest) Handle* (c: ActorCore.Context; m: Msg);
		VAR i, h: INTEGER;
	BEGIN
		WITH m: Food DO
			FOR i := 0 TO m.n - 1 DO
				h := m.herd[i];
				IF (h >= 0) & (h < maxHerds) & (m.count[i] > n.want[h]) THEN n.want[h] := m.count[i]; n.dirty := TRUE END
			END;
			IF n.dirty & ~n.busy THEN n.Flush(c) END;
			n.Tell(c)	(* сколько учтено сейчас; пастух шлёт следующее письмо после ответа *)
		ELSE
		END
	END Handle;

	PROCEDURE (n: Nest) Persisted* (c: ActorCore.Context; e: ActorPersist.Event);
	BEGIN
		IF e IS Fed THEN
			n.busy := FALSE;
			IF n.dirty THEN n.Flush(c) END
		END
	END Persisted;

	PROCEDURE (n: Nest) Externalize- (VAR wr: Stores.Writer);
		VAR i: INTEGER;
	BEGIN
		wr.WriteVersion(0); wr.WriteInt(n.total);
		FOR i := 0 TO maxHerds - 1 DO wr.WriteInt(n.got[i]) END
	END Externalize;

	PROCEDURE (n: Nest) Internalize- (VAR rd: Stores.Reader);
		VAR v, i: INTEGER;
	BEGIN
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(n.total);
		FOR i := 0 TO maxHerds - 1 DO rd.ReadInt(n.got[i]) END
	END Internalize;

	PROCEDURE (n: Nest) Restore* (s: Stores.Store);
		VAR i: INTEGER;
	BEGIN
		WITH s: Nest DO
			n.total := s.total;
			FOR i := 0 TO maxHerds - 1 DO
				n.got[i] := s.got[i];
				IF n.want[i] < n.got[i] THEN n.want[i] := n.got[i] END
			END
		ELSE
		END
	END Restore;

	PROCEDURE NewNest* (): ActorCore.Actor;
		VAR n: Nest; i: INTEGER;
	BEGIN
		NEW(n); n.total := 0; n.dirty := FALSE; n.busy := FALSE;
		FOR i := 0 TO maxHerds - 1 DO n.got[i] := 0; n.want[i] := 0 END;
		n.snapEvery := snapSteps;
		RETURN n
	END NewNest;

	PROCEDURE Register* (cl: ActorGrain.Cluster);
	(** Пост: узел cl умеет поднимать стада и гнездо. *)
	BEGIN
		ActorGrain.Register(cl, "herd", NewHerd);
		ActorGrain.Register(cl, "nest", NewNest)
	END Register;

	(* --- пастух --------------------------------------------------------------- *)

	PROCEDURE SetSink* (r: ActorCore.Ref);
	(** Пост: пастухи шлют сводки Report адресу r; NIL — не шлют. *)
	BEGIN
		sink := r
	END SetSink;

	PROCEDURE (s: Shepherd) Owns* (herd: INTEGER): BOOLEAN, NEW;
	(** Пост: пастух водит стадо herd: узел владеет его ключом patience
		обходов подряд. Один обход не в счёт: состав, который узел видит
		первым, у соседей может быть ещё прежним, и прежний владелец ещё
		водит стадо сам. *)
	BEGIN
		RETURN (herd >= 0) & (herd < s.n) & (s.passes[herd] >= s.patience)
	END Owns;

	PROCEDURE (s: Shepherd) Feed (c: ActorCore.Context), NEW;
	(* Гнезду — принесённое всеми стадами узла: прошлое письмо могло
		пропасть, а повтор гнездо не считает. Без стад — вопрос, сколько еды. *)
		VAR f: Food; i, k: INTEGER;
	BEGIN
		k := 0;
		FOR i := 0 TO s.n - 1 DO
			IF s.Owns(i) & s.known[i] & (s.brought[i] > 0) THEN INC(k) END
		END;
		NEW(f); f.n := k;
		IF k > 0 THEN
			NEW(f.herd, k); NEW(f.count, k); k := 0;
			FOR i := 0 TO s.n - 1 DO
				IF s.Owns(i) & s.known[i] & (s.brought[i] > 0) THEN f.herd[k] := i; f.count[k] := s.brought[i]; INC(k) END
			END
		END;
		c.Tell(s.nestRef, f)
	END Feed;

	PROCEDURE (s: Shepherd) Send (c: ActorCore.Context), NEW;
		VAR r: Report; i, j, k, from: INTEGER;
	BEGIN
		NEW(r); r.node := s.self$; r.slot := s.slot; r.alive := ActorGrain.AliveCount(s.cl);
		r.total := s.total; r.n := 0; r.ants := 0; k := 0;
		FOR i := 0 TO s.n - 1 DO
			IF s.Owns(i) & s.known[i] THEN
				r.herd[r.n] := i; r.steps[r.n] := s.steps[i]; r.size[r.n] := s.size[i]; r.dots[r.n] := s.dots[i];
				from := i * s.per;
				FOR j := 0 TO s.dots[i] - 1 DO
					r.x[k] := s.x[from + j]; r.y[k] := s.y[from + j]; r.carry[k] := s.carry[from + j]; INC(k)
				END;
				INC(r.ants, s.size[i]); INC(r.n)
			END
		END;
		c.Tell(sink, r)
	END Send;

	PROCEDURE (s: Shepherd) Walk (c: ActorCore.Context; step: BOOLEAN), NEW;
		VAR i: INTEGER; owner: Name; key: ARRAY 16 OF CHAR;
	BEGIN
		INC(s.drives);
		FOR i := 0 TO s.n - 1 DO
			Key(i, key); ActorGrain.Owner(s.cl, "herd", key, owner);
			IF owner = s.self THEN
				IF s.passes[i] < s.patience THEN INC(s.passes[i]) END;
				IF s.passes[i] >= s.patience THEN
					IF s.waiting[i] > 0 THEN	(* ответ мог пропасть вместе с воплощением *)
						INC(s.waiting[i]);
						IF s.waiting[i] > retryDrives + 3 * s.lag THEN s.waiting[i] := 0 END
					END;
					IF s.waiting[i] = 0 THEN
						IF step THEN c.Tell(s.refs[i], go); s.waiting[i] := 1
						ELSIF ~s.known[i] THEN c.Tell(s.refs[i], look); s.waiting[i] := 1	(* стоящее стадо спрашивают один раз *)
						END
					END
				END
			ELSE	(* ключ у другого узла: стадо водит его пастух *)
				s.passes[i] := 0; s.waiting[i] := 0; s.known[i] := FALSE
			END
		END;
		(* гнезду — одно письмо до ответа: каждое письмо виртуальному актору
		   стоит обращения к журналу, и письма без счёта копились бы в его ящике *)
		IF s.fed > 0 THEN
			INC(s.fed); IF s.fed > retryDrives + 3 * s.fedLag THEN s.fed := 0 END
		END;
		IF s.fed = 0 THEN s.Feed(c); s.fed := 1 END;
		IF sink # NIL THEN s.Send(c) END
	END Walk;

	PROCEDURE (s: Shepherd) Receive* (c: ActorCore.Context; m: Msg);
		VAR i, j, from: INTEGER;
	BEGIN
		WITH m: Drive DO s.Walk(c, m.step)
		| m: At DO
			i := m.herd;
			IF (i >= 0) & (i < s.n) THEN
				(* срок ответа: при длинной очереди к журналу повтор раньше срока
				   только копил бы письма в ящике стада *)
				s.lag := MAX(s.waiting[i], s.lag - s.lag DIV 8);
				s.waiting[i] := 0;
				IF s.known[i] & (m.steps < s.steps[i]) THEN INC(s.regress) END;
				s.size[i] := m.n; s.steps[i] := m.steps; s.brought[i] := m.brought;
				s.gaps[i] := m.gaps; s.known[i] := TRUE;
				s.dots[i] := m.dots; IF s.dots[i] > s.per THEN s.dots[i] := s.per END;
				from := i * s.per;
				FOR j := 0 TO s.dots[i] - 1 DO
					s.x[from + j] := m.x[j]; s.y[from + j] := m.y[j]; s.carry[from + j] := m.carry[j]
				END
			END
		| m: Total DO
			s.fedLag := MAX(s.fed, s.fedLag - s.fedLag DIV 8); s.fed := 0;
			IF m.total > s.total THEN s.total := m.total END
		ELSE
		END
	END Receive;

	PROCEDURE NewShepherd (): ActorCore.Actor;
		VAR s: Shepherd; i: INTEGER; key: ARRAY 16 OF CHAR;
	BEGIN
		NEW(s); s.cl := pendingCl; s.n := herds; s.slot := pendingSlot; s.patience := ownPasses;
		s.per := PerHerd();
		ActorGrain.MemberName(s.cl, 0, s.self);
		s.drives := 0; s.total := 0; s.regress := 0; s.fed := 0; s.lag := 0; s.fedLag := 0;
		FOR i := 0 TO s.n - 1 DO
			Key(i, key); s.refs[i] := ActorGrain.Ref(s.cl, "herd", key);
			s.passes[i] := 0; s.waiting[i] := 0; s.known[i] := FALSE; s.dots[i] := 0
		END;
		s.nestRef := ActorGrain.Ref(s.cl, "nest", "0");
		made := s;
		RETURN s
	END NewShepherd;

	PROCEDURE SpawnShepherd* (cl: ActorGrain.Cluster; slot: INTEGER; OUT s: Shepherd): ActorCore.Ref;
	(** Пастух узла cl для всех стад — ребёнок хозяина узла: падение узла
		останавливает и его. slot — номер узла для сводок.
		Пред: cl # NIL — 20; Configure — 21. Пост: адрес пастуха; s — он сам,
		для чтения счётчиков. *)
		VAR host, r: ActorCore.Ref;
	BEGIN
		ASSERT(cl # NIL, 20); ASSERT(herds > 0, 21);
		pendingCl := cl; pendingSlot := slot; made := NIL;
		host := ActorGrain.HostRef(cl);
		r := ActorCore.Spawn(host(ActorCore.Context), ActorCore.NewProps(NewShepherd), "$herd");
		s := made; made := NIL; pendingCl := NIL;
		RETURN r
	END SpawnShepherd;

	PROCEDURE Walk* (r: ActorCore.Ref; step: BOOLEAN);
	(** Пост: пастуху r послан обход; step — стада шагают. *)
		VAR d: Drive;
	BEGIN
		NEW(d); d.step := step; ActorCore.Tell(r, d)
	END Walk;

	(* --- короткий прогон ------------------------------------------------------ *)

	PROCEDURE WInt (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END WInt;

	PROCEDURE Scenario;
	(* 1200 муравьёв в 12 стадах на узлах A и B, вступает узел C, затем падает узел A. *)
		CONST all = 1200; units = 12; nodes = 3; rounds = 40;
		VAR net: ActorNetMem.Net; j: ActorJournal.Journal;
			nd: ARRAY nodes OF ActorNet.Node; cl: ARRAY nodes OF ActorGrain.Cluster;
			herd: ARRAY nodes OF Shepherd; ref: ARRAY nodes OF ActorCore.Ref;
			up: ARRAY nodes OF BOOLEAN; name: ARRAY nodes OF ARRAY 2 OF CHAR;
			owner, before: ARRAY units OF INTEGER; top: ARRAY units OF INTEGER;
			cap: ARRAY ActorGrain.capLen OF CHAR;
			i, k, moved, lost, twice, back, gaps, sum: INTEGER;

		PROCEDURE Settle;
		BEGIN
			REPEAT IF ActorSim.Drain(100000) THEN END UNTIL ~ActorNetMem.Pump(net) & ActorSim.Idle()
		END Settle;

		PROCEDURE Run (n: INTEGER; step: BOOLEAN);
			VAR r, i: INTEGER;
		BEGIN
			FOR r := 1 TO n DO
				FOR i := 0 TO nodes - 1 DO
					IF up[i] THEN Walk(ref[i], step) END
				END;
				Settle
			END
		END Run;

		PROCEDURE Survey;
		(* Кто водит каждое стадо и не убавился ли счётчик шагов. *)
			VAR a, i: INTEGER;
		BEGIN
			lost := 0; twice := 0; gaps := 0; sum := 0;
			FOR a := 0 TO units - 1 DO
				owner[a] := -1;
				FOR i := 0 TO nodes - 1 DO
					IF up[i] & herd[i].Owns(a) & herd[i].known[a] THEN
						IF owner[a] >= 0 THEN INC(twice) END;
						owner[a] := i;
						IF herd[i].steps[a] < top[a] THEN INC(back) ELSE top[a] := herd[i].steps[a] END;
						INC(gaps, herd[i].gaps[a]); INC(sum, herd[i].brought[a])
					END
				END;
				IF owner[a] < 0 THEN INC(lost) END
			END
		END Survey;

		PROCEDURE Show;
			VAR i, a, n, steps, food: INTEGER;
		BEGIN
			steps := 0; food := 0;
			FOR i := 0 TO nodes - 1 DO
				IF up[i] THEN
					n := 0;
					FOR a := 0 TO units - 1 DO IF owner[a] = i THEN INC(n, herd[i].size[a]) END END;
					Console.WriteStr(name[i]); Console.WriteStr("="); WInt(n); Console.WriteStr(" ");
					IF herd[i].total > food THEN food := herd[i].total END
				END
			END;
			FOR a := 0 TO units - 1 DO INC(steps, top[a]) END;
			Console.WriteStr("steps="); WInt(steps);
			Console.WriteStr(" food="); WInt(food); Console.WriteLn
		END Show;

	BEGIN
		Configure(all, units);
		ActorSim.Install; net := ActorNetMem.New(1);
		j := ActorJournal.NewMem();
		name[0] := "A"; name[1] := "B"; name[2] := "C";
		FOR i := 0 TO nodes - 1 DO
			nd[i] := ActorNet.New(name[i], net, 11 * (i + 1)); ActorNetMem.Add(net, nd[i]);
			cl[i] := ActorGrain.New(nd[i], j); Register(cl[i]);
			ref[i] := SpawnShepherd(cl[i], i, herd[i]);
			up[i] := i < 2
		END;
		FOR i := 0 TO units - 1 DO top[i] := 0 END;
		back := 0;
		ActorGrain.HostCap(cl[0], cap); ActorGrain.Member(cl[1], cap);
		ActorGrain.HostCap(cl[1], cap); ActorGrain.Member(cl[0], cap);
		Console.WriteStr("ObxAnts: "); WInt(all); Console.WriteStr(" ants in "); WInt(units);
		Console.WriteStr(" herds, nodes A B"); Console.WriteLn;
		Run(rounds, TRUE); Survey; Show;
		before := owner;

		Console.WriteStr("node C joins"); Console.WriteLn;
		FOR i := 0 TO 1 DO
			ActorGrain.HostCap(cl[2], cap); ActorGrain.Member(cl[i], cap);
			ActorGrain.HostCap(cl[i], cap); ActorGrain.Member(cl[2], cap)
		END;
		up[2] := TRUE;
		Run(rounds, TRUE); Survey; Show;
		moved := 0;
		FOR i := 0 TO units - 1 DO IF owner[i] # before[i] THEN INC(moved) END END;
		Console.WriteStr("herds moved to C: "); WInt(moved); Console.WriteLn;
		before := owner;

		Console.WriteStr("node A crashes"); Console.WriteLn;
		ActorNetMem.Crash(net, "A"); up[0] := FALSE; Settle;
		Run(rounds, TRUE); Survey; Show;
		moved := 0;
		FOR i := 0 TO units - 1 DO IF before[i] = 0 THEN INC(moved) END END;
		Console.WriteStr("herds revived on B and C: "); WInt(moved); Console.WriteLn;

		(* стада стоят: гнездо получает всю еду, счёт сходится *)
		Run(4, FALSE); Survey;
		k := 0;
		FOR i := 1 TO 2 DO IF herd[i].total > k THEN k := herd[i].total END END;
		Console.WriteStr("lost="); WInt(lost);
		Console.WriteStr(" twice="); WInt(twice);
		Console.WriteStr(" steps back="); WInt(back);
		Console.WriteStr(" gaps="); WInt(gaps);
		Console.WriteStr(" brought="); WInt(sum);
		Console.WriteStr(" nest="); WInt(k);
		IF (lost = 0) & (twice = 0) & (back = 0) & (gaps = 0) & (sum = k) THEN Console.WriteStr(" ok")
		ELSE Console.WriteStr(" bad")
		END;
		Console.WriteLn;
		FOR i := 1 TO 2 DO ActorNet.Down(nd[i]) END;	(* имена узлов свободны для следующего прогона *)
		Settle
	END Scenario;

	PROCEDURE (d: Demo) Body- (VAR ctx: Tasks.Ctx);
	BEGIN
		Scenario; demoDone := TRUE
	END Body;

	PROCEDURE Do*;
	(** Короткий прогон: 1200 муравьёв в 12 стадах на узлах A и B, вступает
		узел C, затем падает узел A. *)
		VAR d: Demo;
	BEGIN
		demoDone := FALSE;
		NEW(d); Tasks.Start(d);	(* исполнитель ActorSim шагает только из задачи *)
		WHILE ~demoDone DO Services.actionHook.Step END
	END Do;

BEGIN
	NEW(go); NEW(look); ants := 60; herds := 60
END ObxAnts.
```

Build and run:

   ObxAnts.Do

```
echo 'ObxAnts.Do' | tools/run64.sh
```

The log shows:

```
ObxAnts: 1200 ants in 12 herds, nodes A B
A=600 B=600 steps=468 food=721
node C joins
A=400 B=400 C=400 steps=944 food=2190
herds moved to C: 4
node A crashes
B=700 C=500 steps=1420 food=3673
herds revived on B and C: 4
lost=0 twice=0 steps back=0 gaps=0 brought=3716 nest=3716 ok
```

What happened:

1. A herd is a virtual actor of kind `"herd"`, its key is the herd number. The node that owns a key
   is computed from the list of live nodes (`ActorGrain.Owner`), so a letter finds the herd without
   an address table.
2. The shepherd of a node sends `Go` once per pass to the herds its node owns. The herd records a
   `Stepped` event with the step number; on the event every ant of the herd moves to a neighbour
   cell.
3. The cell of an ant is a function of its number, the step number and the previous cell (`Next`).
   The journal holds one step number for the whole herd and a snapshot of the cells every 32 steps.
4. Node C joins: a third of the keys get a different owner. The previous node stops the
   incarnations of these herds, the new one raises them from the snapshot and a replay of the
   steps. 4 herds of 12 go to C, the others stay where they are.
5. Node A crashes. Its 4 herds rise on B and C with the same step counter: `steps back=0`.
6. The journal accepts a step only with the expected number, so two copies of a herd cannot record
   one step twice: `gaps=0`.
7. The nest is a virtual actor `"nest"`. A shepherd tells it how much each herd has brought in
   total, and a repeated letter does not change the count: `brought` equals `nest`.

## The cluster in a window

The window commands start the nodes as separate `blackbox-console` processes and show the field. A
dot on the field is an ant, the colour of the dot is the node that drives its herd. A box on the
right is a node, an icon in the box is a herd. The run directory is `/tmp/ObxAnts/run-<time>`; the
node logs `log-N<number>.txt` are there too.

How many ants:

- !ObxAntsView.Start — 60 ants, each a separate actor;
- !ObxAntsView.Start1k — 1000 ants in 100 herds;
- !ObxAntsView.Start100k — 100 000 ants in 100 herds;
- !ObxAntsView.Start1m — 1 000 000 ants in 100 herds.

Each of these commands raises three nodes. After that:

- !ObxAntsView.AddNode — add a node;
- !ObxAntsView.RemoveNode — remove the last node: it leaves the membership and exits;
- !ObxAntsView.KillNode — kill the last node (`kill -9`);
- !ObxAntsView.Stop — stop the cluster.

When a node joins, some herds fly into its box within half a second, and for that time their ants
on the field have a black outline and change colour. The box of a killed node turns grey after 2.5
seconds, and its herds spread over the live nodes with the same step counters. Two of the first
three nodes always stay: they hold the majority of the journal.

A node report carries the cells of at most 8192 ants per cluster. With more ants the field shows a
sample — the first ants of every herd — and the status line says how many ants stand behind one
dot: 123 for a million. The counters of nodes, steps and food count all ants.

## A node on another machine

Node numbers 0–5 live on the machine of the window, numbers 6 and 7 on the second machine.
Addresses and capabilities are computed from the node names, so the second machine needs only the
start parameters. On the first machine the window starts with the addresses of both machines:

```
./blackbox --HOST=<first address> --REMOTE=<second address>
```

On the second machine the node starts from the installation directory:

```
echo 'ObxAntsNode.Run' | ./blackbox-console --DIR=/tmp/ObxAnts/remote --IDX=6 --ANTS=<ants> --HERDS=<herds> --HOST=<first address> --REMOTE=<second address>
```

The numbers `--ANTS` and `--HERDS` are those of the cluster: 60 and 60, 1000 and 100, 100000 and
100, or 1000000 and 100. The `--DIR` directory is created beforehand. The node appears in the
window as the seventh box and gets its share of the herds; a file `stop` in its directory ends it.

The TLS 1.3 channel is switched on by `--TLS=1 --CERTDIR=<directory>` for the window and for every
node. `tools/cluster-certs.sh` issues the node certificates; the directory with them is copied to
the second machine.

## Checks

`tools/test-ants.sh` starts the nodes as processes without a window: three nodes, a fourth and a
fifth joining, `kill -9`, a node leaving. The scenario requires that exactly one node drives every
herd, that the ants number what was set, that the new node gets its share and only it gets herds,
that step counters never go back, and that the food in the nest equals the food brought. The last
check walks the steps of every herd again, without a cluster, and compares the food brought: the
state after the moves and the crash is the same as without them. The default is 100 000 ants, the
`--million` flag sets a million, `--ants 60 --herds 60` an ant per actor. `tools/test-ants-gui.sh`
checks the same window commands without a screen.

In this example we saw how virtual actors share work between the nodes of a cluster, move when the
membership changes and rise from the shared journal after a node crash.
