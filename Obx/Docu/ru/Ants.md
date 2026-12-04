# Обзор на примерах: ObxAnts

Муравьи в кластере: до миллиона муравьёв ходят по полю за едой, а узлы кластера вступают, выходят и
падают. Пример показывает, как виртуальные акторы `ActorVGrain` переезжают между узлами `ActorVNet`
и не теряют состояние (решение — ADR 0095; ядро — [Actors.md](../../../Actor/Docu/ru/Actors.md), §18).

Актор примера — стадо: группа муравьёв с общим адресом и состоянием-записью без указателей. Когда стад
столько же, сколько муравьёв, каждый муравей — отдельный виртуальный актор; так работают 60
муравьёв команды `Start`. Миллион муравьёв — тысяча стад по тысяче: муравей там — два байта в
записи стада.

Короткий прогон `Do` идёт в одном процессе: стада шагают, выгружаются в хранилище и поднимаются
следующим письмом. Кластер — в отдельных процессах: узел — `ObxAntsNode`, окно с полем и узлами —
`ObxAntsView`.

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

Сборка и запуск:

   ObxAnts.Do

```
echo 'ObxAnts.Do' | tools/run64.sh --kernel active
```

В журнале появится:

```
ObxAnts: 1200 ants in 12 herds
steps=480 brought=805
herds passivated: 12
steps=960 brought=2264 nest=2264 bad=0 ok
```

Что произошло:

1. Стадо — виртуальный актор вида `"herd"`, ключ — номер стада плюс один. Актора нет, пока ему не
   написали: первое письмо поднимает его из снимка или заводит муравьёв с клеток `Start`.
2. Обход (`Walk`) шлёт каждому стаду `Go` с его счётчиком шагов. Стадо шагает, только если счётчик
   совпал: повтор письма лишнего шага не делает.
3. Клетка муравья — функция его номера, номера шага и прежней клетки (`Next`), поэтому `Replay`
   проходит те же шаги без акторов и сверяет принесённое: `bad=0`.
4. Все стада выгружены (`ActorVGrain.Passivate`) и подняты снова следующим письмом — с теми же
   клетками и счётчиками.
5. Гнездо — виртуальный актор `"nest"`. Стадо сообщает ему, сколько принесло всего, и гнездо берёт
   наибольшее число: повтор письма счёт не меняет, `brought` равно `nest`.

## Кластер в процессах

Узел `ObxAntsNode` — процесс `blackbox-console` с узлом `ActorVNet` по TCP (порт `PORT + номер`).
Снимки стад — в файле `N<номер>.snap` каталога прогона, снимок после каждого письма, до отправки
писем на провод. Состав — по файлам каталога: узел раз в 100 мс пишет время в `N<номер>.beat`; узел,
чьё время старше 1,5 с, считается погибшим. Его снимки поднимает младший живой узел: открывает его
файл вторым слоем хранилища и раздаёт ключи новым владельцам (`ActorVNet.Rebalance`). Пастух узла
шлёт `Go` только стадам, которыми узел владеет не меньше секунды: снимок от прежнего владельца
успевает прийти раньше первого письма. Часы узлов должны идти вместе.

Процессы запускает и гасит `Os` (`ProcLaunch`, `ProcAlive`, `ProcKill`) — одинаково на Linux и
Windows.

## Кластер в окне

Команды окна запускают узлы и показывают поле. Точка на поле — муравей, цвет точки — узел, который
ведёт его стадо. Ящик справа — узел, значок в ящике — стадо. Каталог прогона —
`<временный каталог>/ObxAnts/run-<время>`, там же журналы узлов `log-N<номер>.txt`.

Сколько муравьёв:

- !ObxAntsView.Start — 60 муравьёв, каждый — отдельный актор;
- !ObxAntsView.Start1k — 1000 муравьёв в 100 стадах;
- !ObxAntsView.Start100k — 100 000 муравьёв в 100 стадах;
- !ObxAntsView.Start1m — 1 000 000 муравьёв в 1000 стадах.

Каждая из этих команд поднимает три узла. Дальше:

- !ObxAntsView.AddNode — добавить узел;
- !ObxAntsView.RemoveNode — убрать последний узел: он сохраняет стада и завершается;
- !ObxAntsView.KillNode — убить последний узел;
- !ObxAntsView.Stop — остановить кластер.

Когда узел вступает, часть стад за полсекунды перелетает в его ящик, а их муравьи на поле на это
время обведены чёрным и меняют цвет. Ящик убитого узла сереет, его стада расходятся по живым узлам
с прежними счётчиками шагов. Окно читает файлы узлов `N<номер>.status` и `N<номер>.dots`; поле
показывает клетки не больше 8192 муравьёв на кластер, при большем числе — выборку.

## Проверки

`Obx_devAnts` (в `tools/tests.txt`) проверяет шаг муравья, стада, повтор `Go`, счёт гнезда,
выгрузку и переезд снимка; порчи `mutNoFence`, `mutNestAdds`, `mutNoFood` ловятся.
`tools/test-ants.sh` зовёт `Obx_devAnts.Cluster`: три узла, вступление четвёртого и пятого,
убийство узла, выход узла, пауза. Каждое стадо ведёт ровно один узел, муравьёв столько, сколько
задано, к новому узлу уходит его доля и только к нему, счётчики шагов не убывают, еда в гнезде
равна принесённой, состояние каждого стада равно пути без переездов. По умолчанию муравьёв 100 000;
`--million` — миллион, `--ants 60 --herds 60` — муравей на актор; `--mut adopt|food|nestadds` —
порчи, тест ждёт провала. `tools/test-ants-gui.sh` проверяет команды окна без экрана.
