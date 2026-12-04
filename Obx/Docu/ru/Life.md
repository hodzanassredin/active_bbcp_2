# Обзор на примерах: ObxLife

Particle Life: тысячи частиц нескольких видов притягиваются и отталкиваются по случайной матрице, и
из этого сами складываются клетки с оболочкой, цепочки и вращающиеся кластеры. Поле поделено на
клетки сетки, каждая клетка — виртуальный актор `ActorVGrain`, её частицы лежат в состоянии актора
вне кучи, а соседи обмениваются письмами. Пример относится к разделу 18 руководства
`Actor/Docu/ru/Actors.md`. Интерфейсы `ActorV` и `ActorVGrain` одобрены владельцем 03.12.2026.

Так выглядит мир из 12 x 12 клеток и 3456 частиц пяти видов (команда `tools/plife-snap.sh`, зерно 2):
в начале частицы лежат равномерным шумом, через 150 и 700 шагов у красных частиц появились ядра
с оболочкой из жёлтых, синих и фиолетовых.

![начало: шум](../../../docs/img/plife-cells-0.png)
![150 шагов](../../../docs/img/plife-cells-150.png)
![700 шагов](../../../docs/img/plife-cells-700.png)

Зерно 3 даёт другую матрицу притяжения и другую жизнь: зелёные капли с шапками и цепочки.

![зерно 3, 600 шагов](../../../docs/img/plife-seed3-600.png)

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

Запуск в компоненте:

```
   ObxLife.Do
```

или в консоли:

```
echo 'ObxLife.Do' | tools/run64.sh
```

Окно с живой картинкой — модуль `ObxLifeView` ([исходник](../../Mod64Active/LifeView.cp)): команда
`ObxLifeView.Start` открывает мир из 12 x 12 клеток, раз в кадр окно рисует снимок положений цветами
видов, `ObxLifeView.NextSeed` берёт следующее зерно, `ObxLifeView.Stop` останавливает счёт. Без экрана
кадры пишет `tools/plife-snap.sh` (PPM и PNG).

В журнале появится:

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

## Что произошло

`Init(6, 4, 24, 7, res)` создаёт мир: сетка 6 x 6, четыре вида, по 24 частицы на клетку,
зерно 7. Матрица притяжения `a[i, j]` берётся из зерна: случайные числа из [-1, 1], несимметричные,
поэтому вид i может гнаться за видом j, а тот от него убегать. Клеток-акторов ещё нет: клетка
появляется с первым письмом, и `Born` кладёт в её состояние 24 частицы по зерну мира и номеру
клетки. `Run(0)` шлёт каждой клетке письмо `Go` с пределом 0; клетка рождается и отправляет
соседям письма шага 0. Первые строки журнала — снимок из 864 частиц по видам.

Состояние клетки — запись `Cell` без указателей, 28 736 байт: заголовок, счётчики и 1024 места под
частицы (по 24 байта плюс индекс следующего). Частицы цепочками связаны индексами внутри самой клетки:
свои (голова `oh`), ореол шага t и ореол шага t + 1 (письма соседей, которые пришли до своего шага; головы
`hh`) и свободные места (`fr`). Общего пула узла нет, указателей нет ни в состоянии, ни в письмах, поэтому
снимок состояния полон: байты снимка — те же байты записи, и клетку можно выгрузить в хранилище
(`ObxLife.Unload`, `MemStore` или `FileStore` через `SetStore`) между любыми двумя письмами и поднять
первым же письмом. Цена — место: клетка занимает 28 КБ при любой нагрузке, в неё помещается до сотни
частиц (ореол — около шести-девяти частиц на частицу клетки, пик 141–143 места при 16 частицах);
переполнение — `ASSERT` 60.

Шаг клетки идёт так. Клетка собирает свои частицы и ореол — частицы соседей, которые лежат
не дальше радиуса сил `R` от её границы, — и для каждой своей частицы суммирует силы от всех частиц
в радиусе. Скорость на шаге — `0.7` прежней плюс сумма сил, делённая на 128, и не больше `vmax` по
оси. Затем частица сдвигается; если она вышла за клетку, `sdx`, `sdy` говорят, к какому из восьми
соседей. Каждому соседу уходит одно письмо `Exch`: частицы, перешедшие к нему (метка `tag >= 256`),
и свои частицы, которые у него окажутся в ореоле. Положения в письме — в системе координат
получателя, поэтому тор (поле замкнуто) в расчёте не виден. Дальше клетка ждёт восьми писем нового
шага. Общего такта нет: сосед может уйти вперёд на один шаг, и его письма лежат в клетке, пока она
сама не дойдёт до этого шага; на большее расхождение стоит проверка `ASSERT(…, 63)`. Письмо длиннее
80 частиц идёт несколькими: 57 888 писем журнала — по одному на соседа и шаг (36 x 8 x 201), ещё 1017 —
продолжения.

Строки «частиц вида» в конце совпадают с началом: число частиц каждого вида сохранилось, и ни одна не
потерялась на границе клетки (`handed` — 9108 передач соседям). «Вне своей клетки 0» — после каждого
шага каждая частица лежит в клетке, которой принадлежит. Хеш — сумма по частицам смеси из номера,
положения, скорости и вида; он изменился, потому что частицы двигались, и он не зависит от порядка
доставки писем: числа целые, суммы по соседям коммутативны, деление `Quot` округляет к нулю в обе
стороны.

Что будет, если нарушить правило. Клетка, которая не отправила ушедшую частицу (порча
`mutDropLeaver`, `LIFE_MUT=0 tools/test.sh Obx_devLife`), теряет её: число частиц вида уменьшается,
`TestCountsPreserved` краснеет. Тонкая ошибка поймана не счётом частиц, а сверкой с прямым счётом
всех пар без клеток и писем (`TestMatchesDirectSum`): ушедшая частица остаётся в радиусе сил от
своей прежней клетки, и в ореоле этой клетки на следующем шаге она должна быть. Без этого частицы
не терялись, но уже на втором шаге положения расходились с прямым счётом. Поэтому
в `Step` ушедшая частица кладётся в ореол собственной клетки.

Выгрузка и подъём. Тест `Obx_devLife.TestUnloadMatchesDirectSum` каждые 7 шагов выгружает все клетки
(`Unload`: снимок в `MemStore` и остановка), следующий `Run` поднимает их из снимков, и частицы остаются там
же и с теми же скоростями, что в прямом счёте всех пар; `TestUnloadGoldenHash` — тот же золотой хеш после
200 шагов и выгрузок каждые 3 шага; `TestUnloadMidRun` выгружает клетки между порциями разбора писем
(на шаге, с ореолом и письмами вперёд в клетке); `Obx_devLifeFile` — то же в `FileStore`. Порча
`mutNoPoolSave` (`LIFE_MUT=2`: выгрузка теряет всё, кроме собственных частиц, как если бы пул лежал вне
снимка) краснит четыре из них.

Кластер. `Obx_devLifeNet` (`tools/test-life-net.sh`) ставит клетки на узлы `ActorVNet` полосами столбцов:
клетка (cx, cy) живёт на узле `cx * N DIV G`, её ключ получает соль (`Place`, подбор через `VN.OwnerOf`), и
владелец ключа — узел полосы. Ореол между полосами идёт письмами `Exch` по сети; итог на 3 узлах равен итогу
одного процесса, повтору и золотому хешу; потеря письма между узлами (`ActorVNet.mutations = {8}`) —
красный. Описание, цифры и открытое — ADR 0064, раздел 39 [docs/measurements.md](../../../docs/measurements.md).

Цена и границы. Один процесс, одна нить, нагруженная машина (load average 8–15): шаг мира из 4096
частиц (16 x 16 клеток) занимает около шести миллисекунд, это 0,6–0,7 млн частиц-шагов и 21–25 млн
взаимодействий (пар в радиусе сил) в секунду, 0,35 млн писем в секунду; выделений на шаге нет.
В клетке нужно около девяти мест на частицу (пик 141–143 при 16 частицах на клетку; прежний пул узла держал около пяти частиц ореола на частицу, но был вне снимка). Замеры и
команда — в разделе 35 [docs/measurements.md](../../../docs/measurements.md). Клетка должна быть
больше радиуса сил на наибольший ход частицы за шаг (`L > R + 1.42 * vmax`): иначе ореола соседа
мало. Восстановление кластера после потери узла пример не делает (ADR 0064).

В этом примере мы увидели, как поле частиц делится на виртуальных акторов с состоянием фиксированного
размера, как соседи обмениваются ореолом и перешедшими частицами письмами без общего такта и как
проверить такой счёт: сохранением числа частиц, равенством прямому счёту всех пар и одинаковым
хешем при повторе с тем же зерном, после выгрузок клеток и на нескольких узлах.
