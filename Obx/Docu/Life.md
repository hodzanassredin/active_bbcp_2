# Overview by Example: ObxLife

Particle Life: thousands of particles of several kinds attract and repel each other by a random
matrix, and cells with a membrane, chains and rotating clusters form by themselves. The field is
cut into grid cells, each cell is a virtual actor of `ActorVGrain`, its particles lie in the actor
state outside the heap, and neighbours exchange letters. The example belongs to section 18 of the
guide `Actor/Docu/ru/Actors.md` (Russian only for now). The interfaces of `ActorV` and `ActorVGrain`
are not agreed and may change.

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
	клетка — актор вида "life" (ActorVGrain). Частицы клетки лежат в её
	состоянии вне кучи, фиксированного размера; не поместившиеся — в общем
	пуле узла (индексы, не указатели). Шаг идёт письмами: клетка шлёт
	каждому из восьми соседей одно письмо Exch — частицы, которые у
	соседа попадают в ореол (в радиус действия сил от его границы), и
	частицы, перешедшие к нему; считает силы, двигает и ждёт восьми писем
	следующего шага. Общего такта нет: сосед уходит вперёд не больше чем
	на один шаг, письма одного шага соседа лежат в пуле до своего шага.
	Письмо длиннее 80 частиц идёт несколькими (порядок писем одной пары
	клеток сохраняется). Числа — целые с фиксированной точкой, порядок
	суммирования на результат не влияет, поэтому прогон с одним зерном
	при любом порядке доставки даёт одни и те же числа, и они равны
	прямому счёту всех пар без клеток (Obx_devLife). Выделений на шаге
	нет. Клетки не выгружаются: пул узла — вне снимка состояния.
	Интерфейсы ActorV и ActorVGrain не согласованы и могут измениться.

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
		cap = 48;	(* частиц в состоянии клетки; остальные — в пуле *)
		maxE = 80;	(* частиц в одном письме *)
		maxScr = 4096;	(* своих и чужих частиц клетки на шаге *)
		bins = 128; binW = 64;	(* таблица силы: 128 отрезков по 64 *)
		beta = 2458;	(* 0.3 R: граница отталкивания *)
		vmax* = 1000;	(** наибольший ход по оси за шаг *)
		friction* = 2867;	(** 0.7 скорости остаётся за шаг, в 4096-х *)
		gain* = 128;	(** прибавка к скорости = сумма сил / gain *)
		base = 1000000;	(* ключ клетки = номер мира * base + номер клетки *)

		(** порчи — только для тестов *)
		mutDropLeaver* = 0;	(** частица, перешедшая в соседнюю клетку, не отправляется *)
		mutDropHalo* = 1;	(** ореол соседу не отправляется *)

	TYPE
		Particle = RECORD x, y, vx, vy, id, tag: INTEGER END;	(* tag: вид, плюс 256 — частица уже соседа *)

		(* Письмо соседу: частицы в системе координат получателя; more # 0 —
		   за письмом идёт ещё одно того же шага. *)
		Exch = RECORD (ActorV.Msg)
			t, n, more, pad: INTEGER;
			e: ARRAY maxE OF Particle
		END;

		(* Считать шаги до limit. *)
		Go = RECORD (ActorV.Msg) limit, pad: INTEGER END;

		Cell = RECORD (VG.State)
			born, step, limit, ready, sent0, n, on, oh, pad, pad2: INTEGER;	(* свои: n в ячейке, on в пуле, голова oh *)
			cnt, hh, hn: ARRAY 2 OF INTEGER;	(* по чётности шага: полных писем, голова цепочки в пуле, частиц в ней *)
			slot: ARRAY cap OF Particle
		END;

		Look = RECORD (ActorV.Visitor) END;

	VAR
		kind-: VG.Kind;
		mutations*: SET;
		g-, species-, perCell-, seed-: INTEGER;	(** клеток по стороне, видов, частиц на клетку, зерно *)
		a-: ARRAY maxK, maxK OF INTEGER;	(** притяжение A[a, b]; 4096 = 1.0 *)
		gen: INTEGER;	(* номер мира в ключах *)
		ftab, sqt: POINTER TO ARRAY OF INTEGER;	(* сила по видам и отрезку расстояния; корень по r2 DIV 1024 *)
		pool: POINTER TO ARRAY OF Particle;
		pnext: POINTER TO ARRAY OF INTEGER;
		pfree: INTEGER;
		pused-, ppeak-: INTEGER;	(** занято в пуле; наибольшее занятое *)
		cellSteps-, pairs-, inRange-, sent-, refused-, handed-: LONGINT;
			(** шагов клеток; проверенных пар; пар в радиусе сил; писем; отказов Tell; частиц передано соседям *)
		sx, sy, svx, svy, sid, stg, sdx, sdy, sfx, sfy: ARRAY maxScr OF INTEGER;
		sample: Cell; noTemp: VG.NoTemp;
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

	(* --- пул узла ------------------------------------------------------------------- *)

	PROCEDURE PAlloc (): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := pfree; ASSERT(i # 0, 60);	(* пул кончился: частиц больше, чем рассчитано в Init *)
		pfree := pnext[i]; INC(pused);
		IF pused > ppeak THEN ppeak := pused END;
		RETURN i
	END PAlloc;

	PROCEDURE PFree (i: INTEGER);
	BEGIN
		pnext[i] := pfree; pfree := i; DEC(pused)
	END PFree;

	PROCEDURE AddOwn (VAR s: Cell; IN p: Particle);
		VAR i: INTEGER;
	BEGIN
		IF s.n < cap THEN s.slot[s.n] := p; INC(s.n)
		ELSE i := PAlloc(); pool[i] := p; pnext[i] := s.oh; s.oh := i; INC(s.on)
		END
	END AddOwn;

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
		cell := SHORT(self.key MOD base); cx := cell MOD g; cy := cell DIV g;
		FOR d := 0 TO 7 DO
			ox := dnx[d]; oy := dny[d];
			VG.IdOf(kind, LONG(gen) * base + ((cy + oy + g) MOD g) * g + (cx + ox + g) MOD g, to);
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
		FOR i := 0 TO s.n - 1 DO
			sx[i] := s.slot[i].x; sy[i] := s.slot[i].y; svx[i] := s.slot[i].vx; svy[i] := s.slot[i].vy;
			sid[i] := s.slot[i].id; stg[i] := s.slot[i].tag; sdx[i] := 0; sdy[i] := 0
		END;
		n := s.n; i := s.oh;
		WHILE i # 0 DO
			ASSERT(n < maxScr, 61);
			sx[n] := pool[i].x; sy[n] := pool[i].y; svx[n] := pool[i].vx; svy[n] := pool[i].vy;
			sid[n] := pool[i].id; stg[n] := pool[i].tag; sdx[n] := 0; sdy[n] := 0;
			INC(n); i := pnext[i]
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
			nx := pnext[i];
			IF pool[i].tag >= 256 THEN
				p := pool[i]; p.tag := p.tag MOD 256; PFree(i); AddOwn(s, p)
			ELSE
				pnext[i] := head; head := i; INC(cnt)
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
			sx[total] := pool[i].x; sy[total] := pool[i].y; stg[total] := pool[i].tag;
			INC(total); nx := pnext[i]; PFree(i); i := nx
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
		WHILE i # 0 DO nx := pnext[i]; PFree(i); i := nx END;
		s.oh := 0; s.on := 0; s.n := 0;
		FOR i := 0 TO n - 1 DO
			IF (sdx[i] = 0) & (sdy[i] = 0) THEN
				p.x := sx[i]; p.y := sy[i]; p.vx := svx[i]; p.vy := svy[i]; p.id := sid[i]; p.tag := stg[i];
				AddOwn(s, p)
			ELSE	(* ушедшая частица всё ещё в радиусе сил от этой клетки: в её ореоле на следующем шаге *)
				nx := PAlloc(); pool[nx].x := sx[i]; pool[nx].y := sy[i]; pool[nx].vx := 0; pool[nx].vy := 0;
				pool[nx].id := sid[i]; pool[nx].tag := stg[i]; pnext[nx] := s.hh[(t + 1) MOD 2]; s.hh[(t + 1) MOD 2] := nx;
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
			j := PAlloc(); pool[j] := m.e[i]; pnext[j] := s.hh[gi]; s.hh[gi] := j; INC(s.hn[gi])
		END;
		IF m.more = 0 THEN
			INC(s.cnt[gi]);
			IF (m.t = s.step) & (s.cnt[gi] = 8) THEN Complete(s) END
		END
	END Receive;

	PROCEDURE (VAR s: Cell) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		IF s.born = 0 THEN Born(s, SHORT(self.key MOD base)) END;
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

	PROCEDURE Init* (side, k, per, sd, poolSize: INTEGER; OUT res: INTEGER);
	(** Новый мир: side x side клеток, k видов, per частиц на клетку, зерно sd,
		пул узла на poolSize частиц (в нём — частицы сверх 48 на клетку и
		письма, ещё не принятые шагом). Клетки появляются с первым письмом.
		Прежний мир выгружается.
		Пред: 3 <= side <= maxSide — 20; 1 <= k <= maxK — 21; 1 <= per < 4096 — 22; poolSize >= 2 — 23.
		Пост: res = ActorVGrain.ok или отказ RegisterKind. *)
		VAR i, j, r, n: INTEGER; m: Exch; go: Go;
	BEGIN
		ASSERT((side >= 3) & (side <= maxSide), 20); ASSERT((k >= 1) & (k <= maxK), 21);
		ASSERT((per >= 1) & (per < 4096), 22); ASSERT(poolSize >= 2, 23);
		res := VG.ok;
		IF kind # NIL THEN n := VG.Tick(kind, -1); n := ActorV.Run(-1) END;
		INC(gen); g := side; species := k; perCell := per; seed := sd;
		r := sd * 1000003 + 17;
		FOR i := 0 TO maxK - 1 DO FOR j := 0 TO maxK - 1 DO
			a[i, j] := (Next(r) MOD 2001 - 1000) * 4096 DIV 1000
		END END;
		NEW(ftab, k * k * bins);
		IF sqt = NIL THEN NEW(sqt, 65536) END;
		MakeTables;
		NEW(pool, poolSize); NEW(pnext, poolSize);
		FOR i := 1 TO poolSize - 2 DO pnext[i] := i + 1 END;
		pnext[poolSize - 1] := 0; pfree := 1; pused := 0; ppeak := 0;
		cellSteps := 0; pairs := 0; inRange := 0; sent := 0; refused := 0; handed := 0;
		NEW(px, side * side * per * 2); NEW(py, side * side * per * 2); NEW(pt, side * side * per * 2);
		NEW(pid, side * side * per * 2); NEW(pvx, side * side * per * 2); NEW(pvy, side * side * per * 2);
		snapN := 0;
		IF kind = NIL THEN
			VG.RegisterKind("life", sample, noTemp, NIL, kind, res);
			IF res = VG.ok THEN
				VG.SetIdle(kind, 1);
				ActorV.RegisterMsg(m, r); ActorV.RegisterMsg(go, r)
			END
		END
	END Init;

	PROCEDURE Run* (limit: INTEGER): INTEGER;
	(** Все клетки считают шаги до номера limit; возвращает, когда писем нет.
		Пред: limit не меньше уже достигнутого. Пост: разобрано писем. *)
		VAR c, k: INTEGER; go: Go; id: VG.Id;
	BEGIN
		go.limit := limit; k := 0;
		FOR c := 0 TO g * g - 1 DO
			VG.IdOf(kind, LONG(gen) * base + c, id);
			IF ~VG.Tell(id, go) THEN INC(refused) END
		END;
		WHILE ActorV.Ready() > 0 DO INC(k, ActorV.Run(-1)) END;
		RETURN k
	END Run;

	PROCEDURE (VAR v: Look) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
		VAR c: Cell; i, j, ax, ay, ty, u, w: INTEGER; p: Particle;
	BEGIN
		c := st(Cell);
		IF c.step < auMin THEN auMin := c.step END;
		IF c.step > auMax THEN auMax := c.step END;
		FOR i := 0 TO c.n + c.on - 1 DO
			IF i < c.n THEN p := c.slot[i]
			ELSE
				IF i = c.n THEN j := c.oh ELSE j := pnext[j] END;
				p := pool[j]
			END;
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
			cur := c; VG.IdOf(kind, LONG(gen) * base + c, id);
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
		Init(6, 4, 24, 7, 20000, res); ASSERT(res = VG.ok, 100);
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

The window with a live picture is module `ObxLifeView` ([source](../Mod64/LifeView.cp)): command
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

(The log text is in Russian.) `Init(6, 4, 24, 7, 20000, res)` creates a world: a 6 x 6 grid, four
kinds, 24 particles per cell, seed 7. The attraction matrix `a[i, j]` comes from the seed: random
numbers from [-1, 1], not symmetric, so kind i may chase kind j while j runs away from it. There are
no cell actors yet: a cell appears with its first letter, and `Born` puts 24 particles into its state
by the seed of the world and the number of the cell. `Run(0)` sends every cell a `Go` letter with
limit 0; the cell is born and sends its neighbours the letters of step 0. The first lines of the log
are a snapshot of 864 particles by kind.

The state of a cell is a pointer-free record `Cell` of 1216 bytes: a header, counters and 48 places
for particles of 24 bytes each. If a cell holds more than 48 particles, the rest lie in the node pool:
the array `pool`, where the particles are chained by the indices `pnext` and the head of the chain is
the state field `oh`. There are no pointers in the state or in letters; the pool is not part of the
state snapshot, so cells are not unloaded (`SetIdle` is set only for `VG.Tick` when a new world is
created). The pool also holds the neighbours' letters that arrive before their step.

A cell step goes like this. The cell gathers its particles and the halo - particles of the neighbours
that lie within the force radius `R` of its border - and for each own particle sums the forces of all
particles within the radius. The velocity per step is `0.7` of the previous one plus the sum of
forces divided by 128, at most `vmax` per axis. Then the particle moves; if it left the cell, `sdx`
and `sdy` tell to which of the eight neighbours. Every neighbour gets one letter `Exch`: the
particles that passed to it (mark `tag >= 256`) and own particles that will lie in its halo. The
positions in a letter are in the coordinate system of the receiver, so the torus (the field is
closed) is not visible in the computation. Then the cell waits for the eight letters of the new step.
There is no common clock: a neighbour may run one step ahead, and its letters lie in the pool until
the cell reaches that step itself; a larger lag is guarded by `ASSERT(..., 63)`. A letter longer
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

Cost and limits. One process, one thread, a loaded machine (load average 8-15): a step of a world of
4096 particles (16 x 16 cells) takes about six milliseconds, that is 0.6-0.7 million
particle-steps and 21-25 million interactions (pairs within the force radius) per second, 0.35 million
letters per second; there are no allocations on a step. The pool needs about five halo particles per
cell particle (a peak of 22 024 at 4096 particles). Measurements and the command are in section 35 of
[docs/measurements.md](../../docs/measurements.md). A cell must be larger than the force radius by the
largest move of a particle per step (`L > R + 1.42 * vmax`): otherwise the halo of a neighbour is
too small. A cluster of several `ActorVNet` nodes is not checked by the example.

In this example we saw how a field of particles is divided into virtual actors with a state of fixed
size, how neighbours exchange the halo and the passed particles by letters without a common clock,
and how to check such a computation: by the conservation of the particle count, by equality with a
direct sum over all pairs and by an equal hash on a repeat with the same seed.
