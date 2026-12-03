MODULE ObxTrafficPed;
(** Пешеходы на графе улиц и троп (ADR 0078). Пешеходный граф: перекрёстки дорожного графа ObxTrafficMap (номера 0 .. nn-1), улицы между ними
	идут в обе стороны (тротуар есть вдоль каждой улицы; длина — длина дороги), тропы и ступени из Obx/Rsrc/Traffic/<имя>.ped
	(tools/traffic-bus-fetch.py --footways: footway, path, pedestrian, steps из OpenStreetMap, © OpenStreetMap contributors, ODbL;
	формат — в заголовке скрипта; номера nn .. nn+nf-1) и связи троп с ближайшим перекрёстком (до 40 м). Файла нет — граф из одних улиц.

	Пешеход — не актор, а запись в массивах (участок пути, смещение, скорость): в городе их тысячи одновременно, и каждому нужна лишь
	линейная модель. Путь — A* по длине (ступени дороже в 1,7 раза) при запуске, не больше maxHops рёбер; дольше — отказ (Start даёт FALSE).
	Скорость — 1,34 м/с (Weidmann, «Transporttechnik der Fussgaenger», 1993) с личным коэффициентом 0,85 .. 1,15; на ступенях 0,6 от неё
	(принято). Светофор: пешеход идёт вдоль дороги и переходит перекрёсток с попутными машинами — приходя на перекрёсток со светофором по
	улице, он ждёт, пока зелёный у группы подходов, вдоль которой он идёт (ObxTraffic.PedWait); тропа и связь с дорогой светофоров не знают.
	Шаг — тот же такт мира (250 мс), его зовёт ObxTraffic через pulse. Всё целое: результат один и тот же на i386 и amd64.

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Math, Libc := LinLibc, Map := ObxTrafficMap, T := ObxTraffic;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;	(** результаты Open: noFile — граф из одних улиц **)
		defPath* = "Obx/Rsrc/Traffic/kaluga.ped";
		magic = 31444550H;	(* "PED1" *)
		maxHops* = 120; walkMms = 1340; stepsK = 600; dtMs = 250;
		kRoad = 0; kTrail = 1; kSteps = 2; kLink = 3;
		dnCap = 65536;
		far = 1000000000;

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		nRoad-, nFoot-, nTot-: INTEGER;	(** перекрёстков дорог, узлов троп, всего узлов **)
		trails-: BOOLEAN;	(** тропы загружены **)
		nx-, ny-: Ints;	(** узел: метры **)
		adjFirst, adjTo, adjHop: Ints;	(* рёбра: начало списка узла; куда; длина в дм x 8 + вид *)
		g, stamp, prevN, prevA, heapF, heapN: Ints; heapSize, gen: INTEGER;
		wWho, wTag, wLen-, wI, wOff, wV, wWake, wPath, wHop, freeSlots: Ints; cap, hi, nFree: INTEGER;
		dnWho, dnTag: Ints; dnHead, dnCount: INTEGER;
		active-, started-, arrived-, unreachable-, lightWaits-: INTEGER;	(** идут сейчас; начато; пришло; не нашлось пути; ожиданий на светофоре **)
		hiMark-: INTEGER;	(** число занятых слотов массивов (для обхода при рисовании: слоты 0 .. hiMark-1, занят — Walking) **)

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

	(* --- граф ------------------------------------------------------------------------------ *)

	PROCEDURE HasReverse (e: INTEGER): BOOLEAN;
		VAR k: INTEGER;
	BEGIN
		FOR k := Map.first[Map.eto[e]] TO Map.first[Map.eto[e] + 1] - 1 DO
			IF Map.eto[k] = Map.efrom[e] THEN RETURN TRUE END
		END;
		RETURN FALSE
	END HasReverse;

	PROCEDURE Link (pass, u, v, len, kind: INTEGER; VAR fill: Ints);
	(* Ненаправленное ребро: проход 0 считает степени (adjFirst[u + 1]), проход 1 заполняет. *)
	BEGIN
		IF pass = 0 THEN INC(adjFirst[u + 1]); INC(adjFirst[v + 1])
		ELSE
			adjTo[fill[u]] := v; adjHop[fill[u]] := len * 8 + kind; INC(fill[u]);
			adjTo[fill[v]] := u; adjHop[fill[v]] := len * 8 + kind; INC(fill[v])
		END
	END Link;

	PROCEDURE ^ Grow;

	PROCEDURE Open* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Строит пешеходный граф: улицы дорожного графа (должен быть загружен) и, если файл есть, тропы. Путь файла — от каталога процесса,
		затем от корня репозитория. Пост: res = ok или noFile (граф из одних улиц; badFile — файл не тот, граф из одних улиц). Пешеходов нет. **)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, o, cp, pass, e, nf, ne, a, b, ln, kd, nnFile: INTEGER;
			head: ARRAY 32 OF BYTE; body: POINTER TO ARRAY OF BYTE; fill: Ints; good: BOOLEAN;
	BEGIN
		ASSERT(Map.nn > 1, 20);
		res := noFile; nf := 0; ne := 0; body := NIL; trails := FALSE;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd >= 0 THEN
			res := badFile;
			IF ReadAll(fd, head, 32) & (Word(head, 0) = magic) & (Word(head, 4) = 1) THEN
				nf := Word(head, 8); ne := Word(head, 12); nnFile := Word(head, 24);
				IF (nf >= 0) & (nf < 1000000) & (ne >= 0) & (ne < 4000000) & (nnFile = Map.nn) THEN
					NEW(body, nf * 4 + ne * 12);
					IF ReadAll(fd, body^, LEN(body^)) THEN res := ok ELSE body := NIL; nf := 0; ne := 0 END
				ELSE nf := 0; ne := 0
				END
			END;
			cp := Libc.close(fd)
		END;
		nRoad := Map.nn; nFoot := nf; nTot := nRoad + nf; trails := res = ok;
		NEW(nx, nTot); NEW(ny, nTot);
		FOR i := 0 TO nRoad - 1 DO nx[i] := Map.nx[i]; ny[i] := Map.ny[i] END;
		FOR i := 0 TO nf - 1 DO nx[nRoad + i] := U16(body^, i * 4); ny[nRoad + i] := U16(body^, i * 4 + 2) END;
		NEW(adjFirst, nTot + 2); NEW(fill, nTot + 1);
		FOR i := 0 TO nTot + 1 DO adjFirst[i] := 0 END;
		FOR pass := 0 TO 1 DO
			IF pass = 1 THEN
				FOR i := 1 TO nTot DO INC(adjFirst[i], adjFirst[i - 1]) END;
				NEW(adjTo, adjFirst[nTot] + 1); NEW(adjHop, adjFirst[nTot] + 1);
				FOR i := 0 TO nTot - 1 DO fill[i] := adjFirst[i] END
			END;
			FOR e := 0 TO Map.ne - 1 DO
				IF ~HasReverse(e) OR (Map.efrom[e] < Map.eto[e]) THEN Link(pass, Map.efrom[e], Map.eto[e], Map.elen[e], kRoad, fill) END
			END;
			FOR i := 0 TO ne - 1 DO
				o := nf * 4 + i * 12; a := Word(body^, o); b := Word(body^, o + 4); ln := U16(body^, o + 8); kd := U8(body[o + 10]);
				IF a < 0 THEN a := SHORT(LONG(a) + 2147483648) ELSE a := nRoad + a END;
				IF b < 0 THEN b := SHORT(LONG(b) + 2147483648) ELSE b := nRoad + b END;
				IF (a < nTot) & (b < nTot) & (a # b) THEN Link(pass, a, b, ln, kd + 1, fill) END
			END
		END;
		NEW(g, nTot); NEW(stamp, nTot); NEW(prevN, nTot); NEW(prevA, nTot); NEW(heapF, adjFirst[nTot] + nTot + 2); NEW(heapN, adjFirst[nTot] + nTot + 2); gen := 0;
		IF dnWho = NIL THEN NEW(dnWho, dnCap); NEW(dnTag, dnCap) END;
		cap := 0; hi := 0; hiMark := 0; nFree := 0; dnHead := 0; dnCount := 0; active := 0; started := 0; arrived := 0; unreachable := 0; lightWaits := 0;
		wLen := NIL; Grow
	END Open;

	(* --- A* ---------------------------------------------------------------------------------- *)

	PROCEDURE Push (f, node: INTEGER);
		VAR i, j: INTEGER;
	BEGIN
		i := heapSize; INC(heapSize);
		LOOP
			IF i = 0 THEN EXIT END;
			j := (i - 1) DIV 2;
			IF heapF[j] <= f THEN EXIT END;
			heapF[i] := heapF[j]; heapN[i] := heapN[j]; i := j
		END;
		heapF[i] := f; heapN[i] := node
	END Push;

	PROCEDURE Pop (OUT f, node: INTEGER);
		VAR i, j, lf, ln: INTEGER;
	BEGIN
		f := heapF[0]; node := heapN[0];
		DEC(heapSize); lf := heapF[heapSize]; ln := heapN[heapSize]; i := 0;
		LOOP
			j := 2 * i + 1;
			IF j >= heapSize THEN EXIT END;
			IF (j + 1 < heapSize) & (heapF[j + 1] < heapF[j]) THEN INC(j) END;
			IF heapF[j] >= lf THEN EXIT END;
			heapF[i] := heapF[j]; heapN[i] := heapN[j]; i := j
		END;
		IF heapSize > 0 THEN heapF[i] := lf; heapN[i] := ln END
	END Pop;

	PROCEDURE Heur (a, b: INTEGER): INTEGER;
	(* Прямая в дециметрах: не больше длины любого пути (улицы и тропы не короче прямой). *)
		VAR dx, dy: LONGINT;
	BEGIN
		dx := nx[a] - nx[b]; dy := ny[a] - ny[b];
		RETURN SHORT(ENTIER(Math.Sqrt(dx * dx + dy * dy) * 10))
	END Heur;

	PROCEDURE Plan (src, dst, slot: INTEGER): BOOLEAN;
	(* Путь src -> dst в слот: узлы wPath, длины и виды рёбер wHop. FALSE — пути нет или он длиннее maxHops. *)
		VAR u, f, k, v, c, ln, kd, cnt, i: INTEGER; tmpN, tmpA: ARRAY maxHops + 1 OF INTEGER; tooLong: BOOLEAN;
	BEGIN
		INC(gen); heapSize := 0;
		g[src] := 0; stamp[src] := gen; prevN[src] := -1; Push(Heur(src, dst), src);
		WHILE heapSize > 0 DO
			Pop(f, u);
			IF u = dst THEN
				cnt := 0; v := u; tooLong := FALSE;
				WHILE (prevN[v] >= 0) & ~tooLong DO
					IF cnt >= maxHops THEN tooLong := TRUE ELSE tmpN[cnt] := v; tmpA[cnt] := prevA[v]; INC(cnt); v := prevN[v] END
				END;
				IF tooLong THEN RETURN FALSE END;
				wPath[slot * (maxHops + 1)] := src;
				FOR i := 0 TO cnt - 1 DO
					wPath[slot * (maxHops + 1) + 1 + i] := tmpN[cnt - 1 - i];
					wHop[slot * maxHops + i] := adjHop[tmpA[cnt - 1 - i]]
				END;
				wLen[slot] := cnt;
				RETURN TRUE
			END;
			IF f - Heur(u, dst) <= g[u] THEN
				FOR k := adjFirst[u] TO adjFirst[u + 1] - 1 DO
					v := adjTo[k]; ln := adjHop[k] DIV 8; kd := adjHop[k] MOD 8;
					IF kd = kSteps THEN c := g[u] + ln * 17 DIV 10 ELSE c := g[u] + ln END;
					IF (stamp[v] # gen) OR (c < g[v]) THEN
						stamp[v] := gen; g[v] := c; prevN[v] := u; prevA[v] := k; Push(c + Heur(v, dst), v)
					END
				END
			END
		END;
		RETURN FALSE
	END Plan;

	(* --- пешеходы ---------------------------------------------------------------------------- *)

	PROCEDURE Grow;
		VAR n, i: INTEGER; a, b, c, d, e, f, h, j, k, l: Ints;
	BEGIN
		n := cap * 2; IF n < 256 THEN n := 256 END;
		NEW(a, n); NEW(b, n); NEW(c, n); NEW(d, n); NEW(e, n); NEW(f, n); NEW(h, n);
		NEW(j, n * (maxHops + 1)); NEW(k, n * maxHops); NEW(l, n);
		FOR i := 0 TO cap - 1 DO
			a[i] := wWho[i]; b[i] := wTag[i]; c[i] := wLen[i]; d[i] := wI[i]; e[i] := wOff[i]; f[i] := wV[i]; h[i] := wWake[i]
		END;
		FOR i := 0 TO cap * (maxHops + 1) - 1 DO j[i] := wPath[i] END;
		FOR i := 0 TO cap * maxHops - 1 DO k[i] := wHop[i] END;
		FOR i := cap TO n - 1 DO c[i] := 0 END;
		wWho := a; wTag := b; wLen := c; wI := d; wOff := e; wV := f; wWake := h; wPath := j; wHop := k; freeSlots := l;
		cap := n; nFree := 0
		(* свободные слоты: перебор от hi, затем те, что освобождены (стек) — см. Take *)
	END Grow;

	PROCEDURE Take (): INTEGER;
	(* Свободный слот: освобождённые по стеку, затем новые подряд; массивы растут вдвое. *)
		VAR s: INTEGER;
	BEGIN
		IF nFree > 0 THEN DEC(nFree); RETURN freeSlots[nFree] END;
		IF hi = cap THEN Grow END;
		s := hi; INC(hi); hiMark := hi;
		RETURN s
	END Take;

	PROCEDURE Done (who, tag: INTEGER);
	BEGIN
		ASSERT(dnCount < dnCap, 106);
		dnWho[(dnHead + dnCount) MOD dnCap] := who; dnTag[(dnHead + dnCount) MOD dnCap] := tag; INC(dnCount); INC(arrived)
	END Done;

	PROCEDURE Start* (who, tag, from, to, n: INTEGER): BOOLEAN;
	(** Житель who (метка tag) идёт из перекрёстка from в to (узлы дорожного графа или троп), начиная с такта n. FALSE — пути нет (или он слишком
		длинен): пешеход не создан. Равные from и to — пришёл сразу (через NextArrived). **)
		VAR s: INTEGER;
	BEGIN
		ASSERT((from >= 0) & (from < nTot) & (to >= 0) & (to < nTot), 20);
		INC(started);
		IF from = to THEN Done(who, tag); RETURN TRUE END;
		s := Take();
		IF ~Plan(from, to, s) THEN
			wLen[s] := 0; freeSlots[nFree] := s; INC(nFree); INC(unreachable); DEC(started); RETURN FALSE
		END;
		wWho[s] := who; wTag[s] := tag; wI[s] := 0; wOff[s] := 0; wWake[s] := n;
		wV[s] := walkMms * (850 + (who * 7919 + 13) MOD 301) DIV 1000;
		INC(active);
		RETURN TRUE
	END Start;

	PROCEDURE Release (s: INTEGER);
	BEGIN
		wLen[s] := 0; freeSlots[nFree] := s; INC(nFree); DEC(active)
	END Release;

	PROCEDURE Step* (n: INTEGER);
	(** Шаг пешеходов в такт n: каждый проходит скорость x 250 мс вдоль пути; на перекрёстке со светофором, придя по улице, ждёт зелёного. **)
		VAR s, budget, hop, len, kind, node, prev, grp, w, dx, dy: INTEGER;
	BEGIN
		FOR s := 0 TO hi - 1 DO
			IF (wLen[s] > 0) & (wWake[s] <= n) THEN
				budget := wV[s] * dtMs DIV 1000;
				LOOP
					hop := wHop[s * maxHops + wI[s]]; len := (hop DIV 8) * 100; kind := hop MOD 8;
					IF kind = kSteps THEN budget := budget * stepsK DIV 1000 END;
					IF wOff[s] + budget < len THEN INC(wOff[s], budget); EXIT END;
					budget := budget - (len - wOff[s]);
					IF kind = kSteps THEN budget := budget * 1000 DIV stepsK END;
					prev := wPath[s * (maxHops + 1) + wI[s]]; node := wPath[s * (maxHops + 1) + wI[s] + 1];
					INC(wI[s]); wOff[s] := 0;
					IF wI[s] >= wLen[s] THEN Done(wWho[s], wTag[s]); Release(s); EXIT END;
					IF (kind = kRoad) & (node < nRoad) THEN
						dx := nx[node] - nx[prev]; dy := ny[node] - ny[prev];
						IF ABS(dx) >= ABS(dy) THEN grp := 0 ELSE grp := 1 END;
						w := T.PedWait(node, grp, n);
						IF w > 0 THEN wWake[s] := n + w; INC(lightWaits); EXIT END
					END
				END
			END
		END
	END Step;

	PROCEDURE NextArrived* (OUT who, tag: INTEGER): BOOLEAN;
	(** Следующий дошедший пешеход (по порядку прихода): житель и метка. FALSE — никого. **)
	BEGIN
		IF dnCount = 0 THEN RETURN FALSE END;
		who := dnWho[dnHead]; tag := dnTag[dnHead]; dnHead := (dnHead + 1) MOD dnCap; DEC(dnCount);
		RETURN TRUE
	END NextArrived;

	PROCEDURE Walking* (s: INTEGER): BOOLEAN;
	(** Слот s занят пешеходом (для обхода 0 .. hiMark-1). **)
	BEGIN
		RETURN (s >= 0) & (s < hi) & (wLen[s] > 0)
	END Walking;

	PROCEDURE Pos* (s: INTEGER; OUT x, y, dx, dy: REAL);
	(** Место пешехода в слоте s, м, и направление; по улице — со сдвигом вправо на 5 м от оси (тротуар). Пред: Walking(s). **)
		VAR a, b, hop, len: INTEGER; t, ex, ey, l: REAL;
	BEGIN
		a := wPath[s * (maxHops + 1) + wI[s]]; b := wPath[s * (maxHops + 1) + wI[s] + 1];
		hop := wHop[s * maxHops + wI[s]]; len := (hop DIV 8) * 100;
		IF len > 0 THEN t := wOff[s] / (len * 1.0) ELSE t := 0 END;
		IF t > 1 THEN t := 1 END;
		ex := nx[b] - nx[a]; ey := ny[b] - ny[a]; l := Math.Sqrt(ex * ex + ey * ey);
		IF l > 0 THEN dx := ex / l; dy := ey / l ELSE dx := 1; dy := 0 END;
		x := nx[a] + ex * t; y := ny[a] + ey * t;
		IF hop MOD 8 = kRoad THEN x := x + dy * 5.0; y := y - dx * 5.0 END
	END Pos;

	PROCEDURE Hash* (): LONGINT;
	(** Хеш пешеходов: кто, на каком участке пути, смещение. **)
		VAR h: LONGINT; s: INTEGER;
	BEGIN
		h := 2166136261;
		FOR s := 0 TO hi - 1 DO
			IF wLen[s] > 0 THEN
				h := (h * 16777619 + wWho[s]) MOD 4294967296; h := (h * 16777619 + wI[s]) MOD 4294967296;
				h := (h * 16777619 + wOff[s]) MOD 4294967296; h := (h * 16777619 + wWake[s]) MOD 4294967296
			END
		END;
		RETURN (h * 16777619 + arrived) MOD 4294967296
	END Hash;

BEGIN
	active := 0; hiMark := 0; nTot := 0; trails := FALSE; started := 0; arrived := 0; unreachable := 0; lightWaits := 0; cap := 0; hi := 0
END ObxTrafficPed.
