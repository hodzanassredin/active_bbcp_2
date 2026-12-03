MODULE ObxTrafficMap;
(** Граф дорог для демо «Машины-акторы на дорогах» (ADR 0071): читает двоичный файл
	Obx/Rsrc/Traffic/<имя>.tmap (tools/traffic-osm-fetch.py: данные OpenStreetMap, © OpenStreetMap
	contributors, ODbL; формат — в заголовке скрипта) и ищет кратчайший по времени маршрут (алгоритм A со звёздочкой).

	Граф направленный: перекрёсток — номер 0..nn-1 с координатой в метрах и признаком светофора,
	ребро — участок между двумя перекрёстками с длиной в дециметрах, пределом скорости (км/ч),
	числом полос, классом дороги (0 motorway .. 6 residential) и точками изгиба для рисования.
	Рёбра идут по перекрёстку отправления: исходящие рёбра перекрёстка n — first[n] .. first[n+1]-1.
	Всё — массивы целых без указателей на указатели: результат один и тот же на i386 и amd64.

	Время проезда. Для маршрутизатора у ребра есть стоимость cost[e] (сотые доли секунды): сначала время
	по пределу скорости, потом её обновляет тот, кто измеряет (ObxTraffic: скользящее среднее фактического
	времени проезда). Route берёт cost, поэтому маршрут учитывает загрузку дорог. Правило запрета разворота:
	A* не поворачивает на обратное ребро, если у перекрёстка есть другой выезд.

	Таблица загрузки (как у Яндекс.Пробок): для каждого ребра и каждого окна суток по 15 минут (96 окон) — скользящее среднее
	времени проезда (сотые секунды, 1/8 нового образца), собранное Observe при каждом выезде с ребра; 0 — данных нет. Forecast(e, w)
	отдаёт время окна w (нет данных — текущее cost[e]). При useProfile = TRUE Route считает ребро по окну, в которое машина на
	него въедет (время суток старта SetTime плюс уже накопленное время пути), то есть берёт прогноз, а не «сейчас»; выключено — как
	раньше. Таблицу можно сохранить в файл (SaveProfile) и поднять в следующем запуске (LoadProfile): время проезда в файле — десятые
	секунды, два байта на ячейку, 96 x ne x 2 байт (около 1,9 МБ на Калугу).

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Math, Libc := LinLibc;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;	(** результаты Load *)
		defPath* = "Obx/Rsrc/Traffic/kaluga.tmap";	(** файл города по умолчанию (Калуга) *)
		magic = 31504D54H;	(* "TMP1" *)
		headLen = 32; nodeRec = 6; edgeRec = 14;
		windows* = 96; windowSec* = 900;	(** окон в сутках и секунд в окне *)
		profMagic = 31504C50H;	(* байты P L P 1 *)
		ngCell = 200;	(* сетка Nearest, м *)
		vmaxCs = 3;	(* эвристика A*: сотых секунды на метр при 110 км/ч = 3,27 — берём 3, чтобы не завысить *)

	TYPE
		RouteCtx* = POINTER TO RouteRec;
		RouteRec = RECORD g, stamp, prevE, heapF, heapN: Ints; heapSize, gen: INTEGER END;	(** рабочие массивы A*: у каждой нити свои **)
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		nn-, ne-, nb-, mapW-, mapH-, nsig-: INTEGER;
		nx-, ny-, sig-: Ints;	(** перекрёсток: метры, светофор 0/1 *)
		first-: Ints;	(** nn + 1 чисел: начало исходящих рёбер перекрёстка *)
		efrom-, eto-, elen-, espeed-, elanes-, ecls-, ebn-, ebf-: Ints;	(** ребро: откуда, куда, дм, км/ч, полос, класс, изгибов, первый изгиб *)
		bx-, by-: Ints;	(** точки изгиба, метры *)
		prof-: Ints;	(** таблица загрузки: prof[w * ne + e], сотые секунды, 0 — нет данных *)
		profCells-: INTEGER;	(** ячеек таблицы с данными *)
		useProfile*: BOOLEAN;	(** Route берёт прогноз по окну суток вместо текущих стоимостей *)
		curTod: INTEGER;	(* время суток старта маршрута, секунды *)
		cost-: Ints;	(** стоимость ребра для A*, сотые секунды (изменяется Route-ом снаружи: SetCost) *)
		(* рабочие массивы A* *)
		rc0: RouteCtx;	(* рабочие массивы Route по умолчанию (одна нить) *)
		ngw, ngh: INTEGER; ngStart, ngList: Ints; ngBuilt: BOOLEAN;	(* сетка перекрёстков 200 м для Nearest *)

	PROCEDURE ReadAll (fd: INTEGER; VAR buf: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
		VAR got, k: INTEGER;
	BEGIN
		got := 0;
		WHILE got < n DO
			k := S.VAL(INTEGER, Libc.read(fd, S.ADR(buf[got]), n - got));
			IF k <= 0 THEN RETURN FALSE END;
			INC(got, k)
		END;
		RETURN TRUE
	END ReadAll;

	PROCEDURE U8 (b: BYTE): INTEGER;
		VAR v: INTEGER;
	BEGIN
		v := b; IF v < 0 THEN INC(v, 256) END;
		RETURN v
	END U8;

	PROCEDURE U16 (IN b: ARRAY OF BYTE; at: INTEGER): INTEGER;
	BEGIN
		RETURN U8(b[at]) + 256 * U8(b[at + 1])
	END U16;

	PROCEDURE Word (IN b: ARRAY OF BYTE; at: INTEGER): INTEGER;
		VAR v: LONGINT;
	BEGIN
		v := LONG(U8(b[at])) + LONG(U8(b[at + 1])) * 256 + LONG(U8(b[at + 2])) * 65536 + LONG(U8(b[at + 3])) * 16777216;
		IF v >= 2147483648 THEN v := v - 4294967296 END;
		RETURN SHORT(v)
	END Word;

	PROCEDURE ^ NewCtx* (): RouteCtx;

	PROCEDURE Load* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Читает файл графа (путь от каталога процесса, затем от корня репозитория на два каталога выше).
		Пост: res = ok и граф в nn, ne, nx, ny, sig, first, e*, bx, by, cost; noFile — файла нет; badFile — не тот формат. *)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, o, cp, n, m, k: INTEGER; head: ARRAY 32 OF BYTE;
			body: POINTER TO ARRAY OF BYTE; good: BOOLEAN;
	BEGIN
		nn := 0; res := noFile; ngBuilt := FALSE;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, headLen) & (Word(head, 0) = magic) & (Word(head, 4) = 1) THEN
			n := Word(head, 8); m := Word(head, 12); k := Word(head, 16);
			mapW := Word(head, 20); mapH := Word(head, 24); nsig := Word(head, 28);
			IF (n > 1) & (n < 65535) & (m > 0) & (m < 4000000) & (k >= 0) & (k < 8000000) THEN
				NEW(body, n * nodeRec + m * edgeRec + k * 4);
				good := ReadAll(fd, body^, LEN(body^));
				IF good THEN
					nn := n; ne := m; nb := k;
					NEW(nx, n); NEW(ny, n); NEW(sig, n); NEW(first, n + 1);
					NEW(efrom, m); NEW(eto, m); NEW(elen, m); NEW(espeed, m); NEW(elanes, m); NEW(ecls, m); NEW(ebn, m); NEW(ebf, m);
					NEW(cost, m); NEW(bx, k + 1); NEW(by, k + 1);
					FOR i := 0 TO n - 1 DO
						o := i * nodeRec; nx[i] := U16(body^, o); ny[i] := U16(body^, o + 2); sig[i] := U8(body[o + 4])
					END;
					FOR i := 0 TO m - 1 DO
						o := n * nodeRec + i * edgeRec;
						efrom[i] := U16(body^, o); eto[i] := U16(body^, o + 2); elen[i] := U16(body^, o + 4);
						espeed[i] := U8(body[o + 6]); elanes[i] := U8(body[o + 7]); ecls[i] := U8(body[o + 8]); ebn[i] := U8(body[o + 9]);
						ebf[i] := Word(body^, o + 10);
						cost[i] := elen[i] * 36 DIV espeed[i] + 1
					END;
					FOR i := 0 TO k - 1 DO
						o := n * nodeRec + m * edgeRec + i * 4; bx[i] := U16(body^, o); by[i] := U16(body^, o + 2)
					END;
					FOR i := 0 TO n DO first[i] := m END;
					FOR i := m - 1 TO 0 BY -1 DO first[efrom[i]] := i END;
					FOR i := n - 1 TO 0 BY -1 DO IF first[i] > first[i + 1] THEN first[i] := first[i + 1] END END;
					NEW(prof, windows * m); profCells := 0;
					rc0 := NewCtx();
					res := ok
				END
			END
		END;
		cp := Libc.close(fd)
	END Load;

	PROCEDURE SetCost* (e, c: INTEGER);
	(** Новая стоимость ребра e (сотые секунды, не меньше 1). *)
	BEGIN
		IF c < 1 THEN c := 1 END;
		cost[e] := c
	END SetCost;

	PROCEDURE WindowOf* (tod: INTEGER): INTEGER;
	(** Окно суток (0..95) по времени суток в секундах (любое неотрицательное, сутки замыкаются). *)
	BEGIN
		RETURN (tod DIV windowSec) MOD windows
	END WindowOf;

	PROCEDURE SetTime* (tod: INTEGER);
	(** Время суток (секунды), от которого Route считает прогноз при useProfile. *)
	BEGIN
		curTod := tod
	END SetTime;

	PROCEDURE ResetProfile*;
	(** Очистить таблицу загрузки. *)
		VAR i: INTEGER;
	BEGIN
		IF prof # NIL THEN FOR i := 0 TO LEN(prof^) - 1 DO prof[i] := 0 END END;
		profCells := 0
	END ResetProfile;

	PROCEDURE Observe* (e, w, c: INTEGER);
	(** Образец времени проезда ребра e в окне w (сотые секунды): скользящее среднее ячейки. *)
		VAR i: INTEGER;
	BEGIN
		IF c < 1 THEN c := 1 END;
		i := w * ne + e;
		IF prof[i] = 0 THEN prof[i] := c; INC(profCells) ELSE prof[i] := (prof[i] * 7 + c) DIV 8 END
	END Observe;

	PROCEDURE Forecast* (e, w: INTEGER): INTEGER;
	(** Время проезда ребра e в окне w (сотые секунды); нет данных — текущая стоимость ребра. *)
	BEGIN
		IF prof[w * ne + e] > 0 THEN RETURN prof[w * ne + e] ELSE RETURN cost[e] END
	END Forecast;

	PROCEDURE PutByte (VAR buf: ARRAY OF BYTE; at, v: INTEGER);
	BEGIN
		v := v MOD 256; IF v > 127 THEN DEC(v, 256) END;
		buf[at] := SHORT(SHORT(v))
	END PutByte;

	PROCEDURE SaveProfile* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Таблица загрузки в файл: заголовок 16 байт (метка, число рёбер, окон, ячеек с данными), затем 2 байта на ячейку (десятые секунды,
		0 — нет данных; время больше 6553 с записывается как 65535). res = ok или noFile (не открылся или не записался). *)
		VAR p: ARRAY 512 OF SHORTCHAR; fd, i, n, v, cp, k: INTEGER; buf: POINTER TO ARRAY OF BYTE;
	BEGIN
		p := SHORT(path$); res := noFile;
		fd := Libc.open(p, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {2, 5, 6, 8});
		IF fd < 0 THEN RETURN END;
		n := LEN(prof^); NEW(buf, 16 + 2 * n);
		PutByte(buf^, 0, 50H); PutByte(buf^, 1, 4CH); PutByte(buf^, 2, 50H); PutByte(buf^, 3, 31H);
		FOR i := 0 TO 2 DO
			IF i = 0 THEN v := ne ELSIF i = 1 THEN v := windows ELSE v := profCells END;
			FOR k := 0 TO 3 DO PutByte(buf^, 4 + 4 * i + k, v DIV ASH(1, 8 * k)) END
		END;
		FOR i := 0 TO n - 1 DO
			v := (prof[i] + 5) DIV 10; IF (prof[i] > 0) & (v < 1) THEN v := 1 END; IF v > 65535 THEN v := 65535 END;
			PutByte(buf^, 16 + 2 * i, v); PutByte(buf^, 17 + 2 * i, v DIV 256)
		END;
		k := S.VAL(INTEGER, Libc.write(fd, S.ADR(buf[0]), 16 + 2 * n));
		cp := Libc.close(fd);
		IF k = 16 + 2 * n THEN res := ok END
	END SaveProfile;

	PROCEDURE LoadProfile* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Поднять таблицу загрузки из файла SaveProfile; badFile — рёбер или окон не столько, сколько в графе. *)
		VAR p: ARRAY 512 OF SHORTCHAR; fd, i, n, v, cp: INTEGER; head: ARRAY 16 OF BYTE; buf: POINTER TO ARRAY OF BYTE;
	BEGIN
		p := SHORT(path$); res := noFile;
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, 16) & (Word(head, 0) = profMagic) & (Word(head, 4) = ne) & (Word(head, 8) = windows) THEN
			n := windows * ne; NEW(buf, 2 * n);
			IF ReadAll(fd, buf^, 2 * n) THEN
				profCells := 0;
				FOR i := 0 TO n - 1 DO
					v := U16(buf^, 2 * i); prof[i] := v * 10; IF v > 0 THEN INC(profCells) END
				END;
				res := ok
			END
		END;
		cp := Libc.close(fd)
	END LoadProfile;

	(* --- ближайший перекрёсток ----------------------------------------------------------- *)

	PROCEDURE NgCell (x, y: INTEGER): INTEGER;
		VAR cx, cy: INTEGER;
	BEGIN
		cx := x DIV ngCell; cy := y DIV ngCell;
		IF cx < 0 THEN cx := 0 ELSIF cx >= ngw THEN cx := ngw - 1 END;
		IF cy < 0 THEN cy := 0 ELSIF cy >= ngh THEN cy := ngh - 1 END;
		RETURN cy * ngw + cx
	END NgCell;

	PROCEDURE BuildNg;
		VAR i, c: INTEGER; fill: Ints;
	BEGIN
		ngw := mapW DIV ngCell + 1; ngh := mapH DIV ngCell + 1;
		NEW(ngStart, ngw * ngh + 1); NEW(ngList, nn); NEW(fill, ngw * ngh);
		FOR i := 0 TO ngw * ngh DO ngStart[i] := 0 END;
		FOR i := 0 TO nn - 1 DO INC(ngStart[NgCell(nx[i], ny[i]) + 1]) END;
		FOR i := 1 TO ngw * ngh DO INC(ngStart[i], ngStart[i - 1]) END;
		FOR i := 0 TO ngw * ngh - 1 DO fill[i] := ngStart[i] END;
		FOR i := 0 TO nn - 1 DO c := NgCell(nx[i], ny[i]); ngList[fill[c]] := i; INC(fill[c]) END;
		ngBuilt := TRUE
	END BuildNg;

	PROCEDURE Nearest* (x, y: INTEGER): INTEGER;
	(** Ближайший к точке (x, y), м, перекрёсток графа; на равных расстояниях — с меньшим номером. Сетка 200 м строится при первом вызове
		после Load; кольца ячеек, пока найденный не ближе края следующего кольца. -1 — графа нет. **)
		VAR cx, cy, r, i, j, c, k, best: INTEGER; d, bd, lim: LONGINT; dx, dy: INTEGER;
	BEGIN
		IF nn = 0 THEN RETURN -1 END;
		IF ~ngBuilt THEN BuildNg END;
		cx := x DIV ngCell; cy := y DIV ngCell;
		IF cx < 0 THEN cx := 0 ELSIF cx >= ngw THEN cx := ngw - 1 END;
		IF cy < 0 THEN cy := 0 ELSIF cy >= ngh THEN cy := ngh - 1 END;
		best := -1; bd := 0; r := 0;
		WHILE r <= ngw + ngh DO
			FOR j := cy - r TO cy + r DO
				FOR i := cx - r TO cx + r DO
					IF (j >= 0) & (j < ngh) & (i >= 0) & (i < ngw) & ((ABS(j - cy) = r) OR (ABS(i - cx) = r)) THEN
						c := j * ngw + i;
						FOR k := ngStart[c] TO ngStart[c + 1] - 1 DO
							dx := nx[ngList[k]] - x; dy := ny[ngList[k]] - y;
							d := LONG(dx) * dx + LONG(dy) * dy;
							IF (best < 0) OR (d < bd) OR ((d = bd) & (ngList[k] < best)) THEN best := ngList[k]; bd := d END
						END
					END
				END
			END;
			IF best >= 0 THEN
				lim := LONG(r) * ngCell;
				IF bd <= lim * lim THEN RETURN best END
			END;
			INC(r)
		END;
		RETURN best
	END Nearest;

	(* --- A* -------------------------------------------------------------------------- *)

	PROCEDURE Push (c: RouteCtx; f, node: INTEGER);
		VAR i, j: INTEGER;
	BEGIN
		i := c.heapSize; INC(c.heapSize);
		LOOP
			IF i = 0 THEN EXIT END;
			j := (i - 1) DIV 2;
			IF c.heapF[j] <= f THEN EXIT END;
			c.heapF[i] := c.heapF[j]; c.heapN[i] := c.heapN[j]; i := j
		END;
		c.heapF[i] := f; c.heapN[i] := node
	END Push;

	PROCEDURE Pop (c: RouteCtx; OUT f, node: INTEGER);
		VAR i, j, lf, ln: INTEGER;
	BEGIN
		f := c.heapF[0]; node := c.heapN[0];
		DEC(c.heapSize); lf := c.heapF[c.heapSize]; ln := c.heapN[c.heapSize]; i := 0;
		LOOP
			j := 2 * i + 1;
			IF j >= c.heapSize THEN EXIT END;
			IF (j + 1 < c.heapSize) & (c.heapF[j + 1] < c.heapF[j]) THEN INC(j) END;
			IF c.heapF[j] >= lf THEN EXIT END;
			c.heapF[i] := c.heapF[j]; c.heapN[i] := c.heapN[j]; i := j
		END;
		IF c.heapSize > 0 THEN c.heapF[i] := lf; c.heapN[i] := ln END
	END Pop;

	PROCEDURE Heur (a, b: INTEGER): INTEGER;
		VAR dx, dy: LONGINT;
	BEGIN
		dx := nx[a] - nx[b]; dy := ny[a] - ny[b];
		RETURN SHORT(ENTIER(Math.Sqrt(dx * dx + dy * dy))) * vmaxCs
	END Heur;

	PROCEDURE RouteIn* (x: RouteCtx; src, dst: INTEGER; VAR path: ARRAY OF INTEGER; max: INTEGER): INTEGER;
		(** Кратчайший по cost маршрут из перекрёстка src в dst: номера рёбер по порядку в path.
			Результат: число рёбер, 0 — пути нет или src = dst. Если путь длиннее max, возвращаются первые max рёбер
			(маршрут кончается раньше цели). Не вложенный вызов с одним x; нити с разными x не мешают друг другу (cost, prof, curTod читаются). *)
		VAR u, f, e, v, c, n, k, cnt, outdeg, back: INTEGER; tmp: ARRAY 2048 OF INTEGER;
	BEGIN
		IF (src = dst) OR (src < 0) OR (dst < 0) OR (src >= nn) OR (dst >= nn) THEN RETURN 0 END;
		INC(x.gen); x.heapSize := 0;
		x.g[src] := 0; x.stamp[src] := x.gen; x.prevE[src] := -1; Push(x, Heur(src, dst), src);
		WHILE x.heapSize > 0 DO
			Pop(x, f, u);
			IF u = dst THEN
				cnt := 0; v := u;
				WHILE (x.prevE[v] >= 0) & (cnt < LEN(tmp)) DO tmp[cnt] := x.prevE[v]; INC(cnt); v := efrom[x.prevE[v]] END;
				n := cnt; IF n > max THEN n := max END;
				FOR k := 0 TO n - 1 DO path[k] := tmp[cnt - 1 - k] END;
				RETURN n
			END;
			IF f - Heur(u, dst) <= x.g[u] THEN	(* устаревшая запись кучи пропускается: x.g[u] не больше записанного *)
				outdeg := first[u + 1] - first[u];
				IF x.prevE[u] >= 0 THEN back := efrom[x.prevE[u]] ELSE back := -1 END;
				FOR e := first[u] TO first[u + 1] - 1 DO
					v := eto[e];
					IF (v # back) OR (outdeg = 1) THEN
						IF useProfile THEN c := x.g[u] + Forecast(e, WindowOf(curTod + x.g[u] DIV 100)) ELSE c := x.g[u] + cost[e] END;
						IF (x.stamp[v] # x.gen) OR (c < x.g[v]) THEN
							x.stamp[v] := x.gen; x.g[v] := c; x.prevE[v] := e; Push(x, c + Heur(v, dst), v)
						END
					END
				END
			END
		END;
		RETURN 0
	END RouteIn;

	PROCEDURE Route* (src, dst: INTEGER; VAR path: ARRAY OF INTEGER; max: INTEGER): INTEGER;
	(** RouteIn с рабочими массивами по умолчанию (одна нить). *)
	BEGIN
		RETURN RouteIn(rc0, src, dst, path, max)
	END Route;

	PROCEDURE NewCtx* (): RouteCtx;
	(** Рабочие массивы A* для ещё одной нити; после Load. *)
		VAR x: RouteCtx;
	BEGIN
		NEW(x); NEW(x.g, nn); NEW(x.stamp, nn); NEW(x.prevE, nn); NEW(x.heapF, ne + nn + 2); NEW(x.heapN, ne + nn + 2); x.gen := 0;
		RETURN x
	END NewCtx;


END ObxTrafficMap.
