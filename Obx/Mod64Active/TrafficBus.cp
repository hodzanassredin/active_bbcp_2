MODULE ObxTrafficBus;
(** Автобусные маршруты Калуги для демо «Машины-акторы на дорогах» (ADR 0078): читает Obx/Rsrc/Traffic/<имя>.bus
	(tools/traffic-bus-fetch.py: маршруты route=bus и их остановки из OpenStreetMap, © OpenStreetMap contributors, ODbL; формат —
	в заголовке скрипта), привязывает каждую остановку к ближайшему перекрёстку дорожного графа ObxTrafficMap (дальше 150 м — остановка
	отбрасывается) и считает по маршруту: накопленную длину, интервал, размер парка. Сами автобусы — акторы ObxTraffic.

	Маршрут — одно направление: остановки по порядку, номер места остановки в маршруте (si) от 0. Место остановки (слот) —
	пара (маршрут, si); у слота есть перекрёсток графа sNode и накопленная вдоль маршрута длина sCum (м): прямая между остановками,
	умноженная на 1,3 (извилистость улиц, принято). Подряд идущие остановки на одном перекрёстке сливаются; маршрут короче двух остановок
	отбрасывается.

	Оценка поездки для выбора вида (Ride): пешком до остановки отправления и от остановки назначения (прямая x 1,3 при 1,34 м/с —
	Weidmann, «Transporttechnik der Fussgaenger», 1993), ожидание — половина интервала, езда — длина / 5 м/с (средняя
	эксплуатационная скорость городского автобуса 18 км/ч, принято) плюс 20 с на каждую остановку. Парк маршрута — оборот (езда,
	обратный проезд до первой остановки, 120 с на конечной), делённый на интервал, плюс один автобус, не больше 16.

	Всё целое: результат один и тот же на i386 и amd64. Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Math, Libc := LinLibc, Map := ObxTrafficMap;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;	(** результаты Load *)
		defPath* = "Obx/Rsrc/Traffic/kaluga.bus";
		magic = 31535542H;	(* "BUS1" *)
		headLen = 32; lineRec = 20; snapM = 150; cellM = 300;
		busMs = 5; dwellS = 20; layoverS = 120; deadheadMs = 7; maxFleet = 16;	(* м/с; с; с; м/с *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;
		Chars = POINTER TO ARRAY OF CHAR;

	VAR
		nl-, ns-, nu-: INTEGER;	(** маршрутов; мест остановок; различных перекрёстков с остановками **)
		lFirst-, lCount-, lInterval-, lColor-, lFleet-, lRun-: Ints;	(** маршрут: первое место, число мест, интервал (мин), цвет r + 256 g + 65536 b, парк, время обхода (с) **)
		lRef-: Chars;	(** номер маршрута: 8 знаков на маршрут, добит нулями **)
		sNode-, sX-, sY-, sCum-, sLine-: Ints;	(** место: перекрёсток графа, координаты остановки (м), длина от первой остановки (м), маршрут **)
		uNode-: Ints;	(** различные перекрёстки с остановками (для рисования) **)
		gw, gh: INTEGER; gStart, gList: Ints;	(* сетка мест остановок 300 м *)
		stampA, aDist, aSlot: Ints; gen: INTEGER;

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

	PROCEDURE Dist (ax, ay, bx, by: INTEGER): INTEGER;
	(* Расстояние по прямой, целые метры (с округлением вниз). *)
		VAR dx, dy, r: LONGINT; d: INTEGER;
	BEGIN
		dx := ax - bx; dy := ay - by; r := dx * dx + dy * dy;
		d := SHORT(ENTIER(Math.Sqrt(r)));
		WHILE LONG(d) * d > r DO DEC(d) END;
		WHILE LONG(d + 1) * (d + 1) <= r DO INC(d) END;
		RETURN d
	END Dist;

	PROCEDURE Cell (x, y: INTEGER): INTEGER;
		VAR cx, cy: INTEGER;
	BEGIN
		cx := x DIV cellM; cy := y DIV cellM;
		IF cx < 0 THEN cx := 0 ELSIF cx >= gw THEN cx := gw - 1 END;
		IF cy < 0 THEN cy := 0 ELSIF cy >= gh THEN cy := gh - 1 END;
		RETURN cy * gw + cx
	END Cell;

	PROCEDURE Load* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Читает файл маршрутов (путь от каталога процесса, затем от корня репозитория на два каталога выше). Пред: граф ObxTrafficMap загружен.
		Пост: res = ok и маршруты в nl, l*, s*; noFile — файла нет; badFile — не тот формат или графа нет. **)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, k, o, cp, fl, cnt, ivl, col, nlRaw, nsRaw, x, y, nd, last, c, j, rt, ssum: INTEGER;
			head: ARRAY 32 OF BYTE; body: POINTER TO ARRAY OF BYTE; good: BOOLEAN; tmpN: Ints; seen: POINTER TO ARRAY OF BOOLEAN; fill: Ints;
	BEGIN
		nl := 0; ns := 0; nu := 0; res := noFile;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF (Map.nn > 1) & ReadAll(fd, head, headLen) & (Word(head, 0) = magic) & (Word(head, 4) = 1) THEN
			nlRaw := Word(head, 8); nsRaw := Word(head, 12);
			IF (nlRaw > 0) & (nlRaw < 10000) & (nsRaw > 0) & (nsRaw < 400000) THEN
				NEW(body, nlRaw * lineRec + nsRaw * 4);
				good := ReadAll(fd, body^, LEN(body^));
				IF good THEN
					NEW(lFirst, nlRaw); NEW(lCount, nlRaw); NEW(lInterval, nlRaw); NEW(lColor, nlRaw); NEW(lFleet, nlRaw); NEW(lRun, nlRaw);
					NEW(lRef, nlRaw * 8);
					NEW(sNode, nsRaw); NEW(sX, nsRaw); NEW(sY, nsRaw); NEW(sCum, nsRaw); NEW(sLine, nsRaw);
					FOR i := 0 TO nlRaw - 1 DO
						o := i * lineRec;
						fl := Word(body^, o); cnt := U16(body^, o + 4); ivl := U8(body[o + 6]);
						col := U8(body[o + 8]) + 256 * U8(body[o + 9]) + 65536 * U8(body[o + 10]);
						nd := 0; last := -1;
						IF (fl >= 0) & (fl + cnt <= nsRaw) THEN
							FOR k := 0 TO cnt - 1 DO
								o := nlRaw * lineRec + (fl + k) * 4;
								x := U16(body^, o); y := U16(body^, o + 2);
								c := Map.Nearest(x, y);
								IF (c >= 0) & (Dist(x, y, Map.nx[c], Map.ny[c]) <= snapM) & (c # last) THEN
									sNode[ns + nd] := c; sX[ns + nd] := x; sY[ns + nd] := y; last := c; INC(nd)
								END
							END
						END;
						IF nd >= 2 THEN
							lFirst[nl] := ns; lCount[nl] := nd; lInterval[nl] := ivl; IF lInterval[nl] < 1 THEN lInterval[nl] := 15 END;
							lColor[nl] := col;
							FOR j := 0 TO 7 DO lRef[nl * 8 + j] := CHR(U8(body[i * lineRec + 12 + j])) END;
							sCum[ns] := 0; sLine[ns] := nl;
							FOR k := 1 TO nd - 1 DO
								sCum[ns + k] := sCum[ns + k - 1] + Dist(Map.nx[sNode[ns + k - 1]], Map.ny[sNode[ns + k - 1]], Map.nx[sNode[ns + k]], Map.ny[sNode[ns + k]]) * 13 DIV 10;
								sLine[ns + k] := nl
							END;
							rt := sCum[ns + nd - 1] DIV busMs + nd * dwellS;
							lRun[nl] := rt;
							rt := rt + Dist(Map.nx[sNode[ns + nd - 1]], Map.ny[sNode[ns + nd - 1]], Map.nx[sNode[ns]], Map.ny[sNode[ns]]) * 13 DIV 10 DIV deadheadMs + layoverS;
							lFleet[nl] := rt DIV (lInterval[nl] * 60) + 1; IF lFleet[nl] > maxFleet THEN lFleet[nl] := maxFleet END;
							INC(ns, nd); INC(nl)
						END
					END;
					(* различные перекрёстки с остановками *)
					NEW(seen, Map.nn); NEW(tmpN, ns + 1); nu := 0;
					FOR i := 0 TO ns - 1 DO
						IF ~seen[sNode[i]] THEN seen[sNode[i]] := TRUE; tmpN[nu] := sNode[i]; INC(nu) END
					END;
					NEW(uNode, nu + 1); FOR i := 0 TO nu - 1 DO uNode[i] := tmpN[i] END;
					(* сетка мест *)
					gw := Map.mapW DIV cellM + 1; gh := Map.mapH DIV cellM + 1;
					NEW(gStart, gw * gh + 1); NEW(gList, ns + 1); NEW(fill, gw * gh);
					FOR i := 0 TO gw * gh DO gStart[i] := 0 END;
					FOR i := 0 TO ns - 1 DO INC(gStart[Cell(Map.nx[sNode[i]], Map.ny[sNode[i]]) + 1]) END;
					FOR i := 1 TO gw * gh DO INC(gStart[i], gStart[i - 1]) END;
					FOR i := 0 TO gw * gh - 1 DO fill[i] := gStart[i] END;
					FOR i := 0 TO ns - 1 DO c := Cell(Map.nx[sNode[i]], Map.ny[sNode[i]]); gList[fill[c]] := i; INC(fill[c]) END;
					NEW(stampA, nl + 1); NEW(aDist, nl + 1); NEW(aSlot, nl + 1); gen := 0;
					IF nl > 0 THEN res := ok END
				END
			END
		END;
		cp := Libc.close(fd)
	END Load;

	PROCEDURE Ride* (ax, ay, bx, by, radius: INTEGER; OUT line, si, sj, secs: INTEGER): BOOLEAN;
	(** Лучшая поездка автобусом из точки A в точку B, м: маршрут, места остановок отправления si и назначения sj (si < sj; от 0 в маршруте),
		время пешком + ожидание + езда + пешком, секунды. Остановки отправления и назначения — не дальше radius м по прямой; из остановок
		маршрута у A берётся ближайшая. FALSE — подходящего маршрута нет. Порядок перебора задан (ячейки по строкам, места по номеру):
		результат не зависит от адресов. **)
		VAR cx, cy, i, j, c, k, d, t, ln, g, r1: INTEGER; found: BOOLEAN;
	BEGIN
		INC(gen); found := FALSE; line := -1; si := 0; sj := 0; secs := 0;
		cx := ax DIV cellM; cy := ay DIV cellM; r1 := radius DIV cellM + 1;
		FOR j := cy - r1 TO cy + r1 DO
			FOR i := cx - r1 TO cx + r1 DO
				IF (j >= 0) & (j < gh) & (i >= 0) & (i < gw) THEN
					c := j * gw + i;
					FOR k := gStart[c] TO gStart[c + 1] - 1 DO
						g := gList[k]; d := Dist(ax, ay, Map.nx[sNode[g]], Map.ny[sNode[g]]);
						IF d <= radius THEN
							ln := sLine[g];
							IF (stampA[ln] # gen) OR (d < aDist[ln]) OR ((d = aDist[ln]) & (g < aSlot[ln])) THEN
								stampA[ln] := gen; aDist[ln] := d; aSlot[ln] := g
							END
						END
					END
				END
			END
		END;
		cx := bx DIV cellM; cy := by DIV cellM;
		FOR j := cy - r1 TO cy + r1 DO
			FOR i := cx - r1 TO cx + r1 DO
				IF (j >= 0) & (j < gh) & (i >= 0) & (i < gw) THEN
					c := j * gw + i;
					FOR k := gStart[c] TO gStart[c + 1] - 1 DO
						g := gList[k]; ln := sLine[g];
						IF (stampA[ln] = gen) & (aSlot[ln] < g) THEN
							d := Dist(bx, by, Map.nx[sNode[g]], Map.ny[sNode[g]]);
							IF d <= radius THEN
								t := (aDist[ln] + d) * 97 DIV 100 + lInterval[ln] * 30 + (sCum[g] - sCum[aSlot[ln]]) DIV busMs + (g - aSlot[ln]) * dwellS;
								IF ~found OR (t < secs) OR ((t = secs) & (ln < line)) THEN
									found := TRUE; secs := t; line := ln; si := aSlot[ln] - lFirst[ln]; sj := g - lFirst[ln]
								END
							END
						END
					END
				END
			END
		END;
		RETURN found
	END Ride;

END ObxTrafficBus.
