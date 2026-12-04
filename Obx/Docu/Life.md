# Overview by Example: ObxLife

Particle Life: thousands of particles of several kinds attract and repel each other by a random
matrix, and cells with a membrane, chains and rotating clusters form by themselves. The field is
cut into grid cells, each cell is a virtual actor of `ActorVGrain`, its particles lie in the actor
state outside the heap, and neighbours exchange letters. The example belongs to section 18 of the
guide `Actor/Docu/ru/Actors.md` (Russian only for now). The interfaces of `ActorV` and `ActorVGrain`
were approved by the owner on 03.12.2026.

This is a world of 12 x 12 cells and 3456 particles of five kinds (command `tools/plife-snap.sh`,
seed 2): at the start the particles lie as uniform noise, after 150 and 700 steps the red
particles have cores with a shell of yellow, blue and violet ones.

![start: noise](../../docs/img/plife-cells-0.png)
![150 steps](../../docs/img/plife-cells-150.png)
![700 steps](../../docs/img/plife-cells-700.png)

Seed 3 gives another attraction matrix and another life: green drops with caps and chains.

![seed 3, 600 steps](../../docs/img/plife-seed3-600.png)

```
MODULE ObxLife;
(** Particle Life на виртуальных акторах: поле режется на клетки сетки,
	клетка — актор вида "life" (ActorVGrain). Всё, что нужно клетке, лежит в её
	состоянии вне кучи — записи без указателей: свои частицы, ореол чужих
	частиц и письма соседей, пришедшие до своего шага. Частицы — места
	фиксированной таблицы (до cap = 1024 на клетку), связанные индексами
	внутри самой клетки: свои, ореол шага t, ореол шага t + 1 и свободные.
	Поэтому снимок состояния полон: клетку можно выгрузить в хранилище
	(MemStore, FileStore) между любыми двумя письмами и поднять — итог бит в
	бит тот же, что без выгрузки. Шаг идёт письмами: клетка шлёт
	каждому из восьми соседей одно письмо Exch — частицы, которые у
	соседа попадают в ореол (в радиус действия сил от его границы), и
	частицы, перешедшие к нему; считает силы, двигает и ждёт восьми писем
	следующего шага. Общего такта нет: сосед уходит вперёд не больше чем
	на один шаг, письма одного шага соседа лежат в клетке до своего шага.
	Письмо длиннее 80 частиц идёт несколькими (порядок писем одной пары
	клеток сохраняется). Числа — целые с фиксированной точкой, порядок
	суммирования на результат не влияет, поэтому прогон с одним зерном
	при любом порядке доставки и любых выгрузках даёт одни и те же числа,
	и они равны прямому счёту всех пар без клеток (Obx_devLife). Выделений на
	шаге нет. Ключ клетки = (номер мира * 10^6 + номер клетки) * 256 + соль:
	соль подбирает кластер (Place), чтобы клетка жила на нужном узле
	ActorVNet; без кластера соль 0. Интерфейсы ActorV и ActorVGrain не
	согласованы и могут измениться.

	Единицы: радиус сил R = 8192, клетка L = 10000 (L больше R на
	наибольший ход частицы за шаг), поле — g x g клеток, тор. Сила
	между видами a и b на расстоянии r задаётся матрицей притяжения
	A[a, b] из [-1, 1] (случайная по зерну, несимметричная): на
	[0, 0.3 R] частицы отталкиваются, на [0.3 R, R] сила равна A[a, b],
	с пиком посередине. Скорость на шаге: 0.7 прежней плюс сумма сил / 128. *)

	IMPORT Console, Strings, ActorV, VG := ActorVGrain;

	CONST
		R* = 8192; L* = 10000;	(** радиус сил и сторона клетки *)
		maxK* = 8; maxSide* = 512;
		cap = 1024;	(* мест под частицы в состоянии клетки: свои, ореол двух шагов, свободные *)
		maxE = 80;	(* частиц в одном письме *)
		maxScr = cap;	(* своих и чужих частиц клетки на шаге *)
		bins = 128; binW = 64;	(* таблица силы: 128 отрезков по 64 *)
		beta = 2458;	(* 0.3 R: граница отталкивания *)
		vmax* = 1000;	(** наибольший ход по оси за шаг *)
		friction* = 2867;	(** 0.7 скорости остаётся за шаг, в 4096-х *)
		gain* = 128;	(** прибавка к скорости = сумма сил / gain *)
		base = 1000000;	(* ключ клетки = (номер мира * base + номер клетки) * 256 + соль *)
		maxSalt = 256;

		(** порчи — только для тестов *)
		mutDropLeaver* = 0;	(** частица, перешедшая в соседнюю клетку, не отправляется *)
		mutDropHalo* = 1;	(** ореол соседу не отправляется *)
		mutNoPoolSave* = 2;	(** выгрузка (Unload) не сохраняет частицы вне ячеек «свои»: ореол и письма вперёд теряются *)

	TYPE
		Particle = RECORD x, y, vx, vy, id, tag: INTEGER END;	(* tag: вид, плюс 256 — частица уже соседа *)

		(** Письмо соседу: частицы в системе координат получателя; more # 0 —
			за письмом идёт ещё одно того же шага (тип экспортирован для Declare кластера, поля скрыты). *)
		Exch* = RECORD (ActorV.Msg)
			t, n, more, pad: INTEGER;
			e: ARRAY maxE OF Particle
		END;

		(** Считать шаги до limit. *)
		Go* = RECORD (ActorV.Msg) limit, pad: INTEGER END;

		(* Состояние клетки: запись без указателей, байты снимка — эти самые байты. Частицы — места e[i - 1],
		   i = 1..cap, связанные индексами nx (0 — конец): свои (голова oh, их n), ореол по чётности шага
		   (голова hh, частиц hn, полных писем cnt) и свободные (голова fr; top — сколько мест уже брали). *)
		Cell = RECORD (VG.State)
			born, step, limit, ready, sent0, n, used, oh, fr, top: INTEGER;
			cnt, hh, hn: ARRAY 2 OF INTEGER;
			e: ARRAY cap OF Particle;
			nx: ARRAY cap OF INTEGER
		END;

		Look = RECORD (ActorV.Visitor) END;
		Drop = RECORD (ActorV.Visitor) END;	(* порча mutNoPoolSave *)
		Calm = RECORD (ActorV.Visitor) limit, count, bad: INTEGER END;

		(* Хранилище вида: пропускает всё в хранилище мира (SetStore); to = NIL — снимки выбрасываются (выгрузка прежнего мира). *)
		Keep = POINTER TO RECORD (VG.Store) to: VG.Store END;

	VAR
		kind-: VG.Kind;
		mutations*: SET;
		g-, species-, perCell-, seed-: INTEGER;	(** клеток по стороне, видов, частиц на клетку, зерно *)
		a-: ARRAY maxK, maxK OF INTEGER;	(** притяжение A[a, b]; 4096 = 1.0 *)
		gen: INTEGER;	(* номер мира в ключах *)
		ftab, sqt: POINTER TO ARRAY OF INTEGER;	(* сила по видам и отрезку расстояния; корень по r2 DIV 1024 *)
		salt: POINTER TO ARRAY OF INTEGER;	(* соль ключа клетки, 0..255 (Place) *)
		ppeak-: INTEGER;	(** наибольшее число частиц в одной клетке (места таблицы cap = 1024) *)
		keep: Keep; store: VG.Store;
		cellSteps-, pairs-, inRange-, sent-, refused-, handed-: LONGINT;
			(** шагов клеток; проверенных пар; пар в радиусе сил; писем; отказов Tell; частиц передано соседям *)
		sx, sy, svx, svy, sid, stg, sdx, sdy, sfx, sfy: ARRAY maxScr OF INTEGER;
		sample: Cell; noTemp: VG.NoTemp;
		saveNoPool: BOOLEAN;
		dnx, dny: ARRAY 8 OF INTEGER;
		cur: INTEGER;	(* клетка, которую смотрит Look *)
		(* итог Look: Audit и Snapshot *)
		auTotal, auH1, auH2: LONGINT; auOutside, auMin, auMax, auSnap: INTEGER; auType: ARRAY maxK OF LONGINT;
		snapN-: INTEGER;	(** частиц в снимке *)
		px-, py-, pt-, pid-, pvx-, pvy-: POINTER TO ARRAY OF INTEGER;	(** снимок: положение, вид, номер, скорость *)

	(* --- числа ---------------------------------------------------------------------- *)

	PROCEDURE Next (VAR sd: INTEGER): INTEGER;
	(* ЛКГ на 32 битах (заворот умножения одинаков на i386 и amd64); 0..32767 *)
	BEGIN
		sd := sd * 1103515245 + 12345;
		RETURN sd DIV 65536 MOD 32768
	END Next;

	PROCEDURE Isqrt (n: INTEGER): INTEGER;
		VAR r, b: INTEGER;
	BEGIN
		r := 0; b := 16384;
		WHILE b > 0 DO
			IF (r + b) * (r + b) <= n THEN INC(r, b) END;
			b := b DIV 2
		END;
		RETURN r
	END Isqrt;

	PROCEDURE Quot (x, y: INTEGER): INTEGER;
	(* Частное с округлением к нулю (DIV округляет вниз и сносит скорость в одну сторону). Пред: y > 0. *)
	BEGIN
		IF x >= 0 THEN RETURN x DIV y ELSE RETURN -((-x) DIV y) END
	END Quot;

	PROCEDURE Law* (ta, tb, r: INTEGER): INTEGER;
	(** Сила на частицу вида ta от частицы вида tb на расстоянии r, 4096 = 1.0.
		Пред: 0 <= r < R.
		Пост: из [-4096, 4096]. *)
	BEGIN
		RETURN ftab[(ta * species + tb) * bins + r DIV binW]
	END Law;

	PROCEDURE Dist* (r2: INTEGER): INTEGER;
	(** Расстояние по квадрату r2 (0 < r2 < R * R), как его считает клетка: корень
		с шагом 1024 по r2. *)
	BEGIN
		RETURN sqt[r2 DIV 1024]
	END Dist;

	PROCEDURE MakeTables;
		VAR i, j, b, r, d: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(sqt^) - 1 DO sqt[i] := Isqrt(i * 1024 + 512) END;
		FOR i := 0 TO species - 1 DO
			FOR j := 0 TO species - 1 DO
				FOR b := 0 TO bins - 1 DO
					r := b * binW + binW DIV 2;
					IF r < beta THEN
						ftab[(i * species + j) * bins + b] := r * 4096 DIV beta - 4096
					ELSE
						d := ABS(2 * r - R - beta);	(* 0 в середине отрезка [beta, R] *)
						ftab[(i * species + j) * bins + b] := a[i, j] * (R - beta - d) DIV (R - beta)
					END
				END
			END
		END
	END MakeTables;

	(* --- хранилище вида ------------------------------------------------------------- *)

	PROCEDURE (s: Keep) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
	BEGIN
		RETURN s.to.TypeNo(name)
	END TypeNo;

	PROCEDURE (s: Keep) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF s.to = NIL THEN RETURN TRUE ELSE RETURN s.to.Put(kind, key, b, len) END
	END Put;

	PROCEDURE (s: Keep) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
	BEGIN
		IF s.to = NIL THEN len := 0; RETURN FALSE ELSE RETURN s.to.Get(kind, key, b, len) END
	END Get;

	PROCEDURE (s: Keep) Delete* (kind: INTEGER; key: LONGINT);
	BEGIN
		IF s.to # NIL THEN s.to.Delete(kind, key) END
	END Delete;

	PROCEDURE (s: Keep) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	BEGIN
		IF s.to = NIL THEN key := 0; RETURN FALSE ELSE RETURN s.to.Next(kind, pos, key) END
	END Next;

	PROCEDURE (s: Keep) Sync* (): BOOLEAN;
	BEGIN
		IF s.to = NIL THEN RETURN TRUE ELSE RETURN s.to.Sync() END
	END Sync;

	PROCEDURE (s: Keep) Compact* (): BOOLEAN;
	BEGIN
		IF s.to = NIL THEN RETURN TRUE ELSE RETURN s.to.Compact() END
	END Compact;

	(* --- места частиц в клетке ------------------------------------------------------ *)

	PROCEDURE PAlloc (VAR s: Cell): INTEGER;
	(* Номер свободного места (1..cap): из списка свободных, иначе новое. *)
		VAR i: INTEGER;
	BEGIN
		i := s.fr;
		IF i # 0 THEN s.fr := s.nx[i - 1]
		ELSE ASSERT(s.top < cap, 60); INC(s.top); i := s.top	(* клетка полна: частиц больше, чем мест в состоянии *)
		END;
		INC(s.used);
		IF s.used > ppeak THEN ppeak := s.used END;
		RETURN i
	END PAlloc;

	PROCEDURE PFree (VAR s: Cell; i: INTEGER);
	BEGIN
		s.nx[i - 1] := s.fr; s.fr := i; DEC(s.used)
	END PFree;

	PROCEDURE AddOwn (VAR s: Cell; IN p: Particle);
		VAR i: INTEGER;
	BEGIN
		i := PAlloc(s); s.e[i - 1] := p; s.nx[i - 1] := s.oh; s.oh := i; INC(s.n)
	END AddOwn;

	PROCEDURE CellOf (key: LONGINT): INTEGER;
	BEGIN
		RETURN SHORT((key DIV maxSalt) MOD base)
	END CellOf;

	PROCEDURE KeyOf (c: INTEGER): LONGINT;
	BEGIN
		RETURN (LONG(gen) * base + c) * maxSalt + salt[c]
	END KeyOf;

	(* --- клетка --------------------------------------------------------------------- *)

	PROCEDURE Born (VAR s: Cell; cell: INTEGER);
	(* Частицы клетки — по зерну мира и номеру клетки. *)
		VAR i, sd: INTEGER; p: Particle;
	BEGIN
		sd := seed * 7919 + cell * 104729 + 1;
		FOR i := 1 TO 3 DO p.id := Next(sd) END;
		FOR i := 0 TO perCell - 1 DO
			p.x := Next(sd) MOD L; p.y := Next(sd) MOD L; p.vx := 0; p.vy := 0;
			p.id := cell * 4096 + i; p.tag := Next(sd) MOD species;
			AddOwn(s, p)
		END;
		s.born := 1
	END Born;

	PROCEDURE Near (x, y, ox, oy: INTEGER): BOOLEAN;
	(* Частица (x, y) в системе клетки в радиусе R от соседней клетки со смещением (ox, oy)? *)
		VAR lo, hi, ddx, ddy: INTEGER;
	BEGIN
		lo := ox * L; hi := lo + L; ddx := 0;
		IF x < lo THEN ddx := lo - x ELSIF x > hi THEN ddx := x - hi END;
		IF ddx >= R THEN RETURN FALSE END;
		lo := oy * L; hi := lo + L; ddy := 0;
		IF y < lo THEN ddy := lo - y ELSIF y > hi THEN ddy := y - hi END;
		IF ddy >= R THEN RETURN FALSE END;
		RETURN ddx * ddx + ddy * ddy < R * R
	END Near;

	PROCEDURE SendOut (IN self: VG.Id; t, n: INTEGER);
	(* Каждому соседу — частицы scratch [0, n), что у него в ореоле или перешли к нему
	   (sdx, sdy — куда частица ушла, -1, 0 или 1); письма шага t. *)
		VAR d, i, cell, cx, cy, ox, oy, k: INTEGER; m: Exch; to: VG.Id; ok: BOOLEAN;
	BEGIN
		cell := CellOf(self.key); cx := cell MOD g; cy := cell DIV g;
		FOR d := 0 TO 7 DO
			ox := dnx[d]; oy := dny[d];
			VG.IdOf(kind, KeyOf(((cy + oy + g) MOD g) * g + (cx + ox + g) MOD g), to);
			m.t := t; m.n := 0; m.more := 0;
			FOR i := 0 TO n - 1 DO
				k := -1;
				IF (sdx[i] = ox) & (sdy[i] = oy) THEN
					INC(handed);
					IF ~(mutDropLeaver IN mutations) THEN k := 256 END
				ELSIF Near(sx[i], sy[i], ox, oy) & ~(mutDropHalo IN mutations) THEN
					k := 0
				END;
				IF k >= 0 THEN
					IF m.n = maxE THEN
						m.more := 1; ok := VG.Tell(to, m); INC(sent);
						IF ~ok THEN INC(refused) END;
						m.n := 0; m.more := 0
					END;
					m.e[m.n].x := sx[i] - ox * L; m.e[m.n].y := sy[i] - oy * L;
					m.e[m.n].vx := svx[i]; m.e[m.n].vy := svy[i];
					m.e[m.n].id := sid[i]; m.e[m.n].tag := stg[i] + k;
					INC(m.n)
				END
			END;
			ok := VG.Tell(to, m); INC(sent);
			IF ~ok THEN INC(refused) END
		END
	END SendOut;

	PROCEDURE (IN m: Exch) Used* (): INTEGER;
	BEGIN
		RETURN 16 + m.n * SIZE(Particle)
	END Used;

	PROCEDURE Gather (VAR s: Cell; OUT n: INTEGER);
	(* Свои частицы клетки — в scratch. *)
		VAR i: INTEGER;
	BEGIN
		n := 0; i := s.oh;
		WHILE i # 0 DO
			ASSERT(n < maxScr, 61);
			sx[n] := s.e[i - 1].x; sy[n] := s.e[i - 1].y; svx[n] := s.e[i - 1].vx; svy[n] := s.e[i - 1].vy;
			sid[n] := s.e[i - 1].id; stg[n] := s.e[i - 1].tag; sdx[n] := 0; sdy[n] := 0;
			INC(n); i := s.nx[i - 1]
		END
	END Gather;

	PROCEDURE Forces (n, total: INTEGER);
	(* Сумма сил на каждую из первых n частиц scratch от всех [0, total) — в sfx, sfy. *)
		VAR i, j, dx, dy, r2, r, f, ax, ay, ti: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO
			ax := 0; ay := 0; ti := stg[i] MOD 256 * species;
			FOR j := 0 TO total - 1 DO
				dx := sx[j] - sx[i];
				IF (dx > -R) & (dx < R) & (j # i) THEN
					dy := sy[j] - sy[i];
					IF (dy > -R) & (dy < R) THEN
						r2 := dx * dx + dy * dy;
						IF (r2 < R * R) & (r2 > 0) THEN
							INC(inRange);
							r := sqt[r2 DIV 1024];
							f := ftab[(ti + stg[j] MOD 256) * bins + r DIV binW];
							INC(ax, Quot(f * dx, r)); INC(ay, Quot(f * dy, r))
						END
					END
				END
			END;
			INC(pairs, total);
			sfx[i] := ax; sfy[i] := ay
		END
	END Forces;

	PROCEDURE Clamp (v: INTEGER): INTEGER;
	BEGIN
		IF v > vmax THEN RETURN vmax ELSIF v < -vmax THEN RETURN -vmax ELSE RETURN v END
	END Clamp;

	PROCEDURE Complete (VAR s: Cell);
	(* Восемь писем шага s.step пришли: перешедшие к клетке частицы — её собственные. *)
		VAR i, nx, head, cnt, gi: INTEGER; p: Particle;
	BEGIN
		gi := s.step MOD 2; i := s.hh[gi]; head := 0; cnt := 0;
		WHILE i # 0 DO
			nx := s.nx[i - 1];
			IF s.e[i - 1].tag >= 256 THEN
				p := s.e[i - 1]; p.tag := p.tag MOD 256; PFree(s, i); AddOwn(s, p)
			ELSE
				s.nx[i - 1] := head; head := i; INC(cnt)
			END;
			i := nx
		END;
		s.hh[gi] := head; s.hn[gi] := cnt; s.ready := 1
	END Complete;

	PROCEDURE Step (VAR s: Cell; IN self: VG.Id);
	(* Шаг клетки: силы, ход, письма соседям. Пред: ready, step < limit. *)
		VAR n, total, i, nx, gi, dx, dy, t: INTEGER; p: Particle;
	BEGIN
		t := s.step; gi := t MOD 2;
		Gather(s, n); total := n; i := s.hh[gi];
		WHILE i # 0 DO	(* ореол — в хвост scratch, узлы пула — обратно *)
			ASSERT(total < maxScr, 62);
			sx[total] := s.e[i - 1].x; sy[total] := s.e[i - 1].y; stg[total] := s.e[i - 1].tag;
			INC(total); nx := s.nx[i - 1]; PFree(s, i); i := nx
		END;
		s.hh[gi] := 0; s.hn[gi] := 0; s.cnt[gi] := 0;
		Forces(n, total);
		FOR i := 0 TO n - 1 DO
			svx[i] := Clamp(Quot(svx[i] * friction, 4096) + Quot(sfx[i], gain));
			svy[i] := Clamp(Quot(svy[i] * friction, 4096) + Quot(sfy[i], gain));
			INC(sx[i], svx[i]); INC(sy[i], svy[i]);
			dx := 0; dy := 0;
			IF sx[i] < 0 THEN dx := -1 ELSIF sx[i] >= L THEN dx := 1 END;
			IF sy[i] < 0 THEN dy := -1 ELSIF sy[i] >= L THEN dy := 1 END;
			sdx[i] := dx; sdy[i] := dy
		END;
		SendOut(self, t + 1, n);
		i := s.oh;	(* свои — только те, что не ушли *)
		WHILE i # 0 DO nx := s.nx[i - 1]; PFree(s, i); i := nx END;
		s.oh := 0; s.n := 0;
		FOR i := 0 TO n - 1 DO
			IF (sdx[i] = 0) & (sdy[i] = 0) THEN
				p.x := sx[i]; p.y := sy[i]; p.vx := svx[i]; p.vy := svy[i]; p.id := sid[i]; p.tag := stg[i];
				AddOwn(s, p)
			ELSE	(* ушедшая частица всё ещё в радиусе сил от этой клетки: в её ореоле на следующем шаге *)
				nx := PAlloc(s); s.e[nx - 1].x := sx[i]; s.e[nx - 1].y := sy[i]; s.e[nx - 1].vx := 0; s.e[nx - 1].vy := 0;
				s.e[nx - 1].id := sid[i]; s.e[nx - 1].tag := stg[i]; s.nx[nx - 1] := s.hh[(t + 1) MOD 2]; s.hh[(t + 1) MOD 2] := nx;
				INC(s.hn[(t + 1) MOD 2])
			END
		END;
		INC(cellSteps);
		s.step := t + 1; s.ready := 0;
		IF s.cnt[(t + 1) MOD 2] = 8 THEN Complete(s) END
	END Step;

	PROCEDURE Advance (VAR s: Cell; IN self: VG.Id);
	BEGIN
		WHILE (s.ready # 0) & (s.step < s.limit) DO Step(s, self) END
	END Advance;

	PROCEDURE Start (VAR s: Cell; IN self: VG.Id);
	(* Первое письмо соседям: частицы такими, какими родились. *)
		VAR n: INTEGER;
	BEGIN
		Gather(s, n); SendOut(self, 0, n); s.sent0 := 1
	END Start;

	PROCEDURE Receive (VAR s: Cell; IN m: Exch);
		VAR i, gi, j: INTEGER;
	BEGIN
		gi := m.t MOD 2;
		ASSERT((m.t = s.step) OR (m.t = s.step + 1), 63);	(* сосед ушёл вперёд больше чем на шаг *)
		FOR i := 0 TO m.n - 1 DO
			j := PAlloc(s); s.e[j - 1] := m.e[i]; s.nx[j - 1] := s.hh[gi]; s.hh[gi] := j; INC(s.hn[gi])
		END;
		IF m.more = 0 THEN
			INC(s.cnt[gi]);
			IF (m.t = s.step) & (s.cnt[gi] = 8) THEN Complete(s) END
		END
	END Receive;

	PROCEDURE (VAR s: Cell) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		IF s.born = 0 THEN Born(s, CellOf(self.key)) END;
		WITH m: Exch DO
			Receive(s, m); Advance(s, self)
		| m: Go DO
			s.limit := m.limit;
			IF s.sent0 = 0 THEN Start(s, self) END;
			Advance(s, self)
		ELSE
		END
	END Handle;

	(* --- мир ------------------------------------------------------------------------ *)

	PROCEDURE SetStore* (st: VG.Store);
	(** Хранилище снимков клеток (MemStore, FileStore): куда уходят выгружаемые клетки (Unload) и откуда
		поднимаются. Задаётся до первого Init процесса (вид регистрируется один раз); не задано — MemStore.
		Пред: вид ещё не зарегистрирован — 20. *)
	BEGIN
		ASSERT(kind = NIL, 20);
		store := st
	END SetStore;

	PROCEDURE Init* (side, k, per, sd: INTEGER; OUT res: INTEGER);
	(** Новый мир: side x side клеток, k видов, per частиц на клетку, зерно sd. Клетки появляются с
		первым письмом. Прежний мир выгружается (снимки его клеток выбрасываются, если Unload не
		вызывали). В клетку помещается до cap = 1024 частиц: свои, ореол двух шагов и свободные
		места; ореол — около 6 частиц на частицу клетки, поэтому per до сотни.
		Пред: 3 <= side <= maxSide — 20; 1 <= k <= maxK — 21; 1 <= per < 4096 — 22.
		Пост: res = ActorVGrain.ok или отказ RegisterKind. *)
		VAR i, j, r, n: INTEGER; m: Exch; go: Go;
	BEGIN
		ASSERT((side >= 3) & (side <= maxSide), 20); ASSERT((k >= 1) & (k <= maxK), 21);
		ASSERT((per >= 1) & (per < 4096), 22);
		res := VG.ok;
		IF keep = NIL THEN NEW(keep) END;
		IF kind # NIL THEN keep.to := NIL; n := VG.Tick(kind, -1); n := ActorV.Run(-1) END;	(* снимки прежнего мира не нужны *)
		IF store = NIL THEN store := VG.NewMemStore() END;
		keep.to := store;
		INC(gen); g := side; species := k; perCell := per; seed := sd;
		r := sd * 1000003 + 17;
		FOR i := 0 TO maxK - 1 DO FOR j := 0 TO maxK - 1 DO
			a[i, j] := (Next(r) MOD 2001 - 1000) * 4096 DIV 1000
		END END;
		NEW(ftab, k * k * bins);
		IF sqt = NIL THEN NEW(sqt, 65536) END;
		MakeTables;
		NEW(salt, side * side); ppeak := 0;
		cellSteps := 0; pairs := 0; inRange := 0; sent := 0; refused := 0; handed := 0;
		NEW(px, side * side * per * 2); NEW(py, side * side * per * 2); NEW(pt, side * side * per * 2);
		NEW(pid, side * side * per * 2); NEW(pvx, side * side * per * 2); NEW(pvy, side * side * per * 2);
		snapN := 0;
		IF kind = NIL THEN
			VG.RegisterKind("life", sample, noTemp, keep, kind, res);
			IF res = VG.ok THEN
				VG.SetIdle(kind, 1);
				ActorV.RegisterMsg(m, r); ActorV.RegisterMsg(go, r)
			END
		END
	END Init;

	PROCEDURE Place* (cell, s: INTEGER);
	(** Соль ключа клетки cell (0..255): кластер подбирает её так, чтобы владелец ключа был нужным узлом.
		Вызывать до первого письма клеткам мира. Пред: 0 <= cell < g * g, 0 <= s < 256 — 24. *)
	BEGIN
		ASSERT((cell >= 0) & (cell < g * g) & (s >= 0) & (s < maxSalt), 24);
		salt[cell] := s
	END Place;

	PROCEDURE CellId* (cell, s: INTEGER; OUT id: VG.Id);
	(** Адрес клетки cell мира при соли s (ключ, который получила бы клетка после Place(cell, s)). *)
	BEGIN
		VG.IdOf(kind, (LONG(gen) * base + cell) * maxSalt + s, id)
	END CellId;

	PROCEDURE Order* (cell, limit: INTEGER): BOOLEAN;
	(** Клетке cell — считать шаги до номера limit (письмо Go; клетка поднимается и рождается, если её нет).
		Пост: TRUE — письмо ушло. *)
		VAR go: Go; id: VG.Id; ok: BOOLEAN;
	BEGIN
		go.limit := limit;
		VG.IdOf(kind, KeyOf(cell), id);
		ok := VG.Tell(id, go);
		IF ~ok THEN INC(refused) END;
		RETURN ok
	END Order;

	PROCEDURE Run* (limit: INTEGER): INTEGER;
	(** Все клетки считают шаги до номера limit; возвращает, когда писем нет.
		Пред: limit не меньше уже достигнутого. Пост: разобрано писем. *)
		VAR c, k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := 0;
		FOR c := 0 TO g * g - 1 DO ok := Order(c, limit) END;
		WHILE ActorV.Ready() > 0 DO INC(k, ActorV.Run(-1)) END;
		RETURN k
	END Run;

	PROCEDURE Launch* (limit: INTEGER);
	(** Как Run, но письма Go только кладутся в ящики: разбирает их вызывающий (ActorV.Run). Пост: ничего не разобрано. *)
		VAR c: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR c := 0 TO g * g - 1 DO ok := Order(c, limit) END
	END Launch;

	PROCEDURE (VAR v: Drop) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: Cell DO
			st.hh[0] := 0; st.hh[1] := 0; st.hn[0] := 0; st.hn[1] := 0	(* ореол и письма вперёд — как будто лежали вне снимка *)
		END
	END Do;

	PROCEDURE Unload* (): INTEGER;
	(** Выгружает в хранилище (SetStore) все клетки без писем в ящике: снимок и остановка; первое же письмо
		поднимает клетку из снимка. Можно между любыми двумя разборами писем (ActorV.Run с пределом).
		Пост: сколько клеток выгружено. *)
		VAR c: INTEGER; v: Drop; id: VG.Id;
	BEGIN
		IF mutNoPoolSave IN mutations THEN
			FOR c := 0 TO g * g - 1 DO VG.IdOf(kind, KeyOf(c), id); IF VG.With(id, v) THEN END END
		END;
		RETURN VG.Tick(kind, -1)
	END Unload;

	PROCEDURE (VAR v: Calm) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: Cell DO
			INC(v.count);
			IF (st.step # v.limit) OR (st.ready = 0) THEN INC(v.bad) END
		END
	END Do;

	PROCEDURE Quiet* (limit: INTEGER): INTEGER;
	(** Все поднятые на этом узле клетки — на шаге limit и приняли восемь писем этого шага (перешедшие
		частицы уже у своих клеток). Для кластера: узел кончил счёт, когда это так.
		Пост: сколько клеток поднято, если все такие; иначе -1. *)
		VAR c: INTEGER; v: Calm; id: VG.Id;
	BEGIN
		v.limit := limit; v.count := 0; v.bad := 0;
		FOR c := 0 TO g * g - 1 DO VG.IdOf(kind, KeyOf(c), id); IF VG.With(id, v) THEN END END;
		IF v.bad > 0 THEN RETURN -1 ELSE RETURN v.count END
	END Quiet;

	PROCEDURE (VAR v: Look) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
		VAR i, ax, ay, ty, u, w: INTEGER; p: Particle;
	BEGIN
		WITH st: Cell DO
			IF st.step < auMin THEN auMin := st.step END;
			IF st.step > auMax THEN auMax := st.step END;
			i := st.oh;
			WHILE i # 0 DO
				p := st.e[i - 1]; i := st.nx[i - 1];
				ax := cur MOD g * L + p.x; ay := cur DIV g * L + p.y; ty := p.tag MOD 256;
				IF (p.x < 0) OR (p.x >= L) OR (p.y < 0) OR (p.y >= L) THEN INC(auOutside) END;
				INC(auTotal); INC(auType[ty]);
				u := ((((p.id * (-1640531535) + ax) * 40503 + ay) * 69069 + p.vx) * 1013904223 + p.vy) * 16807 + ty;
				w := ((((p.id * 1664525 + ay) * 22695477 + ax) * 134775813 + p.vy) * 214013 + p.vx) * 48271 + ty;
				u := u * 668265263 + u DIV 65536; w := w * 374761393 + w DIV 65536;
				INC(auH1, u); INC(auH2, w);
				IF auSnap < LEN(px^) THEN px[auSnap] := ax; py[auSnap] := ay; pt[auSnap] := ty; pid[auSnap] := p.id;
					pvx[auSnap] := p.vx; pvy[auSnap] := p.vy; INC(auSnap) END
			END
		END
	END Do;

	PROCEDURE Audit* (OUT total: LONGINT; VAR byType: ARRAY OF LONGINT; OUT h1, h2: LONGINT;
			OUT outside, minStep, maxStep: INTEGER);
	(** Сверка всех поднятых клеток; заодно обновляет снимок (px, py, pt, pid, pvx, pvy, snapN).
		Пост: total — частиц; byType[v] — частиц вида v; h1, h2 — хеши (сумма по частицам:
		номер, положение, скорость, вид); outside — частиц вне своей клетки; minStep,
		maxStep — шаги самой отставшей и самой ушедшей клетки. *)
		VAR c, i: INTEGER; v: Look; id: VG.Id;
	BEGIN
		auTotal := 0; auH1 := 0; auH2 := 0; auOutside := 0; auMin := MAX(INTEGER); auMax := 0; auSnap := 0;
		FOR i := 0 TO maxK - 1 DO auType[i] := 0 END;
		FOR c := 0 TO g * g - 1 DO
			cur := c; VG.IdOf(kind, KeyOf(c), id);
			IF VG.With(id, v) THEN END
		END;
		total := auTotal; h1 := auH1; h2 := auH2; outside := auOutside; minStep := auMin; maxStep := auMax;
		FOR i := 0 TO LEN(byType) - 1 DO
			IF i < maxK THEN byType[i] := auType[i] ELSE byType[i] := 0 END
		END;
		snapN := auSnap
	END Audit;

	PROCEDURE Snapshot*;
	(** Положения, виды, номера и скорости всех частиц — в px, py, pt, pid, pvx, pvy (snapN штук). *)
		VAR total, h1, h2: LONGINT; by: ARRAY maxK OF LONGINT; o, a, b: INTEGER;
	BEGIN
		Audit(total, by, h1, h2, o, a, b)
	END Snapshot;

	PROCEDURE Side* (): INTEGER;
	(** Пост: сторона поля в единицах положения. *)
	BEGIN
		RETURN g * L
	END Side;

	(* --- пример --------------------------------------------------------------------- *)

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Counts (IN what: ARRAY OF CHAR);
		VAR total, h1, h2: LONGINT; by: ARRAY maxK OF LONGINT; o, lo, hi, v: INTEGER; lbl: ARRAY 24 OF CHAR;
	BEGIN
		lbl := "  частиц вида 0: ";
		Audit(total, by, h1, h2, o, lo, hi);
		Say(what, total);
		FOR v := 0 TO species - 1 DO lbl[14] := CHR(ORD("0") + v); Say(lbl, by[v]) END;
		Say("  вне своей клетки ", o); Say("  хеш ", h1)
	END Counts;

	PROCEDURE Do*;
		VAR res, n: INTEGER;
	BEGIN
		Init(6, 4, 24, 7, res); ASSERT(res = VG.ok, 100);
		n := Run(0); Counts("в начале частиц: ");
		n := Run(200); Counts("через 200 шагов частиц: ");
		Say("письма клеток: ", sent); Say("отказов: ", refused);
		Say("частиц перешло в соседние клетки: ", handed)
	END Do;

BEGIN
	dnx[0] := -1; dny[0] := -1; dnx[1] := 0; dny[1] := -1; dnx[2] := 1; dny[2] := -1; dnx[3] := -1; dny[3] := 0;
	dnx[4] := 1; dny[4] := 0; dnx[5] := -1; dny[5] := 1; dnx[6] := 0; dny[6] := 1; dnx[7] := 1; dny[7] := 1
END ObxLife.
```

Run in a component:

```
   ObxLife.Do
```

or in the console:

```
echo 'ObxLife.Do' | tools/run64.sh
```

The window with a live picture is module `ObxLifeView` ([source](../Mod64Active/LifeView.cp)): command
`ObxLifeView.Start` opens a world of 12 x 12 cells, once per frame the window draws a snapshot of
the positions in the colours of the kinds, `ObxLifeView.NextSeed` takes the next seed,
`ObxLifeView.Stop` stops the computation. Without a screen `tools/plife-snap.sh` writes frames (PPM
and PNG).

The log shows:

```
в начале частиц: 864
  частиц вида 0: 200
  частиц вида 1: 240
  частиц вида 2: 199
  частиц вида 3: 225
  вне своей клетки 0
  хеш -29051764655
через 200 шагов частиц: 864
  частиц вида 0: 200
  частиц вида 1: 240
  частиц вида 2: 199
  частиц вида 3: 225
  вне своей клетки 0
  хеш -67499073914
письма клеток: 58905
отказов: 0
частиц перешло в соседние клетки: 9108
```

## What happened

(The log text is in Russian.) `Init(6, 4, 24, 7, res)` creates a world: a 6 x 6 grid, four
kinds, 24 particles per cell, seed 7. The attraction matrix `a[i, j]` comes from the seed: random
numbers from [-1, 1], not symmetric, so kind i may chase kind j while j runs away from it. There are
no cell actors yet: a cell appears with its first letter, and `Born` puts 24 particles into its state
by the seed of the world and the number of the cell. `Run(0)` sends every cell a `Go` letter with
limit 0; the cell is born and sends its neighbours the letters of step 0. The first lines of the log
are a snapshot of 864 particles by kind.

The state of a cell is a pointer-free record `Cell` of 28 736 bytes: a header, counters and 1024 places
for particles (24 bytes plus the index of the next one). The particles are chained by indices inside the
cell itself: own ones (head `oh`), the halo of step t and the halo of step t + 1 (the neighbours' letters
that arrive before their step; heads `hh`) and free places (`fr`). There is no node pool and no pointers
in the state or in letters, so the state snapshot is complete: the snapshot bytes are the bytes of the
record, and a cell can be unloaded into a store (`ObxLife.Unload`, `MemStore` or `FileStore` via
`SetStore`) between any two letters and brought back by the next letter. The price is space: a cell takes
28 KB at any load and holds up to about a hundred particles (the halo is six to nine particles per cell
particle, a peak of 141-143 places at 16 particles); an overflow is `ASSERT` 60.

A cell step goes like this. The cell gathers its particles and the halo - particles of the neighbours
that lie within the force radius `R` of its border - and for each own particle sums the forces of all
particles within the radius. The velocity per step is `0.7` of the previous one plus the sum of
forces divided by 128, at most `vmax` per axis. Then the particle moves; if it left the cell, `sdx`
and `sdy` tell to which of the eight neighbours. Every neighbour gets one letter `Exch`: the
particles that passed to it (mark `tag >= 256`) and own particles that will lie in its halo. The
positions in a letter are in the coordinate system of the receiver, so the torus (the field is
closed) is not visible in the computation. Then the cell waits for the eight letters of the new step.
There is no common clock: a neighbour may run one step ahead, and its letters lie in the cell until
it reaches that step itself; a larger lag is guarded by `ASSERT(..., 63)`. A letter longer
than 80 particles goes in several: 57 888 letters of the log are one per neighbour and step
(36 x 8 x 201), the other 1017 are continuations.

The lines "частиц вида" at the end equal the start: the number of particles of each kind is kept and
none got lost on a cell border (`handed` - 9108 hand-overs to neighbours). "вне своей клетки 0"
means that after every step each particle lies in the cell it belongs to. The hash is a sum over the
particles of a mix of number, position, velocity and kind; it changed because the particles moved, and
it does not depend on the delivery order of letters: the numbers are integers, sums over neighbours
commute, and the division `Quot` rounds toward zero on both sides.

What happens if the rule is broken. A cell that does not send a departed particle (corruption
`mutDropLeaver`, `LIFE_MUT=0 tools/test.sh Obx_devLife`) loses it: the number of particles of a kind
falls, `TestCountsPreserved` turns red. A subtle error is caught not by counting particles but by
comparison with a direct sum over all pairs without cells and letters (`TestMatchesDirectSum`): a
departed particle stays within the force radius of its former cell, and it must be in the halo of
that cell on the next step. Without this no particle got lost, but already on the second step the positions
differed from the direct sum. So `Step` puts a departed particle into the halo of
its own cell.

Unloading and loading. The test `Obx_devLife.TestUnloadMatchesDirectSum` unloads all cells every 7 steps
(`Unload`: a snapshot into `MemStore` and a stop), the next `Run` brings them back from the snapshots, and
the particles stay where they are and keep the velocities of the direct sum over all pairs;
`TestUnloadGoldenHash` gives the same golden hash after 200 steps with unloads every 3 steps;
`TestUnloadMidRun` unloads cells between portions of letter processing (in the middle of a step, with the
halo and letters from ahead inside the cell); `Obx_devLifeFile` does the same in a `FileStore`. The
corruption `mutNoPoolSave` (`LIFE_MUT=2`: unloading loses everything except the own particles, as if the
pool lay outside the snapshot) turns four of them red.

Cluster. `Obx_devLifeNet` (`tools/test-life-net.sh`) puts the cells onto `ActorVNet` nodes in strips of
columns: cell (cx, cy) lives on node `cx * N DIV G`, its key gets a salt (`Place`, found through
`VN.OwnerOf`), and the owner of the key is the node of the strip. The halo between strips travels in
`Exch` letters over the network; the result on 3 nodes equals the result of one process, of a repeat and
the golden hash; a lost letter between nodes (`ActorVNet.mutations = {8}`) is red. The description, the
numbers and the open points are in ADR 0064 and section 39 of
[docs/measurements.md](../../docs/measurements.md).

Cost and limits. One process, one thread, a loaded machine (load average 8-15): a step of a world of
4096 particles (16 x 16 cells) takes about six milliseconds, that is 0.6-0.7 million
particle-steps and 21-25 million interactions (pairs within the force radius) per second, 0.35 million
letters per second; there are no allocations on a step. A cell needs about nine places per particle (a peak of 141-143 at 16 particles per cell; the former node pool held about five halo particles per particle but lay outside the snapshot). Measurements and the command are in section 35 of
[docs/measurements.md](../../docs/measurements.md). A cell must be larger than the force radius by the
largest move of a particle per step (`L > R + 1.42 * vmax`): otherwise the halo of a neighbour is
too small. Recovery of the cluster after the loss of a node is not done by the example (ADR 0064).

In this example we saw how a field of particles is divided into virtual actors with a state of fixed
size, how neighbours exchange the halo and the passed particles by letters without a common clock,
and how to check such a computation: by the conservation of the particle count, by equality with a
direct sum over all pairs and by an equal hash on a repeat with the same seed, after unloads of cells and on several nodes.
