MODULE ObxCityMap;
(** Карта города для режима «карта» модуля ObxCity: читает двоичный файл зданий
	(tools/city-osm-fetch.py: данные OpenStreetMap, © OpenStreetMap contributors, ODbL),
	вырезает кусок и строит из него устройство города — жителей, их дома, работы, школы и
	магазины, районы. Всё целые числа и массивы без указателей на указатели: результат
	один и тот же на i386 и amd64 и зависит только от файла и параметров.

	Устройство.
	Здание из файла — точка (x, y в метрах), вид (0 жилое, 1 работа, 2 школа или сад, 3 магазин) и
	вместимость (жителей, мест работы, учеников, покупателей). Жители — номера 0..pop-1 подряд по
	жилым зданиям в порядке ячеек гравитационной сетки; здание делится на домохозяйства из 1–5
	человек (доли 27, 30, 22, 14, 7 %, в среднем 2,44). Место модели — «единица»: не больше 24
	закреплённых за ней жителей (домохозяйство — до 5). Здание вида работа, школа, магазин
	даёт столько единиц, сколько ему положено по вместимости, нормированной так, чтобы всех
	желающих (работающих, школьников, покупателей) хватало с запасом, но не меньше одной.
	Класс жителя — по долям: работает (shareWork, тысячные), учится (shareSchool), остальные.
	Работа и школа жителя — по гравитационной модели: ячейка работы выбирается с вероятностью
	~ (единиц в ячейке) / (расстояние между центрами ячеек)^a, где a = gravA / 2 (расстояние
	в 100 м; ячейка гравитации — cellM метров); в ячейке — единица по броску, а полная единица
	отдаёт жителя следующей свободной. Магазин — по той же формуле от дома или (у половины
	работающих) от места работы. Районы статистики — ячейки gridM метров (по умолчанию 1 км).

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Libc := LinLibc;

	CONST
		kRes* = 0; kWork* = 1; kSchool* = 2; kShop* = 3;	(** виды зданий и мест; те же числа, что kHome, kWork, kSchool, kShop у ObxCity *)
		unitCap* = 24;	(** закреплённых за единицей работы, школы, магазина жителей не больше *)
		magic = 31504D43H;	(* "CMP1" *)
		maxFamily = 5;
		ok* = 0; noFile* = 1; badFile* = 2; noKind* = 3;	(** результаты Load и Build *)
		defPath* = "Obx/Rsrc/City/kaluga.cmap";	(** файл города по умолчанию (Калуга) *)
		defGrid* = 1000; defCell* = 500;	(** сторона района статистики и ячейки гравитации, метров *)
		defGravA* = 3;	(** показатель гравитации в половинках: расстояние в степени 1,5 *)
		defWorkShare* = 430; defSchoolShare* = 180;	(** работающих и учащихся, тысячные жителей *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;
		Longs = POINTER TO ARRAY OF LONGINT;

	VAR
		gSeed, gCw, gNcell, gCellM, gGravA: INTEGER;	(* параметры текущего Build *)
		(** карта после Load и Crop *)
		nb-, mapW-, mapH-, lat0-, lon0-: INTEGER;
		bx-, by-, bcap-, bkind-: Ints;
		(** устройство после Build *)
		pop-, nu-, nd-, gridW-, gridH-, nhome-, seedDist-: INTEGER;
		bdist-: Ints;	(** район здания *)
		ukind-, ubld-, udist-: Ints;	(** вид, здание и район единицы *)
		homeU-, workU-, schoolU-, shopU-, pcls-, pdist-, isCase-: Ints;	(** по жителю; -1 — нет *)
		distPop-: Ints;	(** жителей района *)
		kindBase-: ARRAY 4 OF INTEGER;	(** код первой единицы вида *)
		kindUnits-: ARRAY 4 OF INTEGER;	(** единиц вида *)
		meanDist-: ARRAY 4 OF INTEGER;	(** среднее расстояние от дома до места вида kWork, kSchool, kShop, метров (kRes — 0) *)

	(* --- числа ---------------------------------------------------------------------- *)

	PROCEDURE Xor (a, b: INTEGER): INTEGER;
	BEGIN
		RETURN ORD(BITS(a) / BITS(b))
	END Xor;

	PROCEDURE Mix (h: INTEGER): INTEGER;
	BEGIN
		h := Xor(h, h DIV 65536 MOD 65536);
		h := h * (-2048144789);
		h := Xor(h, h DIV 8192 MOD 524288);
		h := h * (-1028477387);
		RETURN Xor(h, h DIV 65536 MOD 65536)
	END Mix;

	PROCEDURE Roll (sd, a, b, salt: INTEGER): INTEGER;
	(* Тот же бросок, что ObxCity.Roll: 0 <= результат < 2^30. *)
		VAR h: INTEGER;
	BEGIN
		h := Mix(sd * 7919 + salt);
		h := Mix(h + a); h := Mix(h + b);
		RETURN h MOD 40000000H
	END Roll;

	PROCEDURE Isqrt (n: LONGINT): INTEGER;
	(* Целая часть корня, n < 2^62. *)
		VAR lo, hi, mid: LONGINT;
	BEGIN
		IF n <= 0 THEN RETURN 0 END;
		lo := 0; hi := 2147483647;
		WHILE lo < hi DO
			mid := (lo + hi + 1) DIV 2;
			IF mid * mid <= n THEN lo := mid ELSE hi := mid - 1 END
		END;
		RETURN SHORT(lo)
	END Isqrt;

	(* --- файл ----------------------------------------------------------------------- *)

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

	PROCEDURE Word (IN buf: ARRAY OF BYTE; at: INTEGER): INTEGER;
	(* 32-битное слово little-endian. *)
		VAR v: LONGINT;
	BEGIN
		v := LONG(U8(buf[at])) + LONG(U8(buf[at + 1])) * 256 + LONG(U8(buf[at + 2])) * 65536 + LONG(U8(buf[at + 3])) * 16777216;
		IF v >= 2147483648 THEN v := v - 4294967296 END;
		RETURN SHORT(v)
	END Word;

	PROCEDURE Load* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Читает файл зданий (путь от каталога процесса, затем от корня репозитория на два каталога выше).
		Пост: res = ok и карта в nb, bx, by, bcap, bkind, mapW, mapH; noFile — файла нет; badFile — не тот формат. *)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, n, o, cp: INTEGER; head: ARRAY 32 OF BYTE;
			body: POINTER TO ARRAY OF BYTE; good: BOOLEAN;
	BEGIN
		nb := 0; res := noFile;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN	(* процесс идёт из .work/BB64LIN или build/BB32LIN: корень репозитория — на два каталога выше *)
			q := "../../" + path; p := SHORT(q$);
			fd := Libc.open(p, Libc.O_RDONLY, {})
		END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, 32) & (Word(head, 0) = magic) & (Word(head, 4) = 1) THEN
			n := Word(head, 8); mapW := Word(head, 16); mapH := Word(head, 20); lat0 := Word(head, 24); lon0 := Word(head, 28);
			IF (n > 0) & (n < 4000000) & (mapW > 0) & (mapH > 0) THEN
				NEW(body, n * 8);
				good := ReadAll(fd, body^, n * 8);
				IF good THEN
					NEW(bx, n); NEW(by, n); NEW(bcap, n); NEW(bkind, n);
					FOR i := 0 TO n - 1 DO
						o := i * 8;
						bx[i] := U8(body[o]) + 256 * U8(body[o + 1]); by[i] := U8(body[o + 2]) + 256 * U8(body[o + 3]);
						bcap[i] := U8(body[o + 4]) + 256 * U8(body[o + 5]); bkind[i] := U8(body[o + 6])
					END;
					nb := n; res := ok
				END
			END
		END;
		cp := Libc.close(fd)
	END Load;

	PROCEDURE Crop* (x0, y0, x1, y1: INTEGER);
	(** Оставляет здания с x0 <= x < x1, y0 <= y < y1; начало координат — (x0, y0).
		Пред: карта загружена. *)
		VAR i, k: INTEGER;
	BEGIN
		k := 0;
		FOR i := 0 TO nb - 1 DO
			IF (bx[i] >= x0) & (bx[i] < x1) & (by[i] >= y0) & (by[i] < y1) THEN
				bx[k] := bx[i] - x0; by[k] := by[i] - y0; bcap[k] := bcap[i]; bkind[k] := bkind[i]; INC(k)
			END
		END;
		nb := k; mapW := x1 - x0; mapH := y1 - y0
	END Crop;

	(* --- гравитация и единицы -------------------------------------------------------- *)

	PROCEDURE CellOf (b: INTEGER): INTEGER;
	BEGIN
		RETURN by[b] DIV gCellM * gCw + bx[b] DIV gCellM
	END CellOf;

	PROCEDURE Order (kind: INTEGER; OUT list, start: Ints; OUT n: INTEGER);
	(* Здания вида kind по ячейкам (строки с юга, внутри строки с запада); в ячейке — как в файле. *)
		VAR i, c: INTEGER; pos: Ints;
	BEGIN
		NEW(start, gNcell + 1);
		FOR i := 0 TO nb - 1 DO
			IF bkind[i] = kind THEN INC(start[CellOf(i) + 1]) END
		END;
		FOR c := 0 TO gNcell - 1 DO INC(start[c + 1], start[c]) END;
		n := start[gNcell];
		NEW(list, MAX(n, 1)); NEW(pos, gNcell + 1);
		FOR c := 0 TO gNcell - 1 DO pos[c] := start[c] END;
		FOR i := 0 TO nb - 1 DO
			IF bkind[i] = kind THEN c := CellOf(i); list[pos[c]] := i; INC(pos[c]) END
		END
	END Order;

	PROCEDURE Scale (list: Ints; n, target: INTEGER; OUT cnt: Ints);
	(* Единиц у каждого здания списка: не меньше одной, пропорционально вместимости; всего не меньше target
		(наименьший множитель по бисекции). *)
		VAR lo, hi, mid, s: LONGINT; i: INTEGER;
	BEGIN
		NEW(cnt, MAX(n, 1));
		lo := 0; hi := 1099511627776;
		WHILE lo < hi DO
			mid := (lo + hi) DIV 2; s := 0;
			FOR i := 0 TO n - 1 DO s := s + MAX(LONG(1), LONG(bcap[list[i]]) * mid DIV 65536) END;
			IF s >= target THEN hi := mid ELSE lo := mid + 1 END
		END;
		FOR i := 0 TO n - 1 DO cnt[i] := SHORT(MAX(LONG(1), LONG(bcap[list[i]]) * hi DIV 65536)) END
	END Scale;

	PROCEDURE Family (b, k: INTEGER): INTEGER;
	(* Размер k-го домохозяйства здания b: 1..5 человек, доли 27, 30, 22, 14, 7 %. *)
		VAR r: INTEGER;
	BEGIN
		r := Roll(gSeed, b, k, 6) MOD 100;
		IF r < 27 THEN RETURN 1 ELSIF r < 57 THEN RETURN 2 ELSIF r < 79 THEN RETURN 3 ELSIF r < 93 THEN RETURN 4 ELSE RETURN maxFamily END
	END Family;

	PROCEDURE Row (base: INTEGER; ucs: Ints; VAR cum: Longs);
	(* Накопленные веса ячеек для жителя из ячейки base: единиц в ячейке / расстояние^a. *)
		VAR j, dx, dy, d, dp, n: INTEGER;
	BEGIN
		cum[0] := 0;
		FOR j := 0 TO gNcell - 1 DO
			n := ucs[j + 1] - ucs[j];
			IF n = 0 THEN cum[j + 1] := cum[j]
			ELSE
				IF j = base THEN d := 2
				ELSE
					dx := (j MOD gCw - base MOD gCw) * gCellM; dy := (j DIV gCw - base DIV gCw) * gCellM;
					d := Isqrt(LONG(dx) * dx + LONG(dy) * dy) DIV 100
				END;
				IF d < 2 THEN d := 2 END;
				CASE gGravA OF
					2: dp := d
				| 3: dp := d * Isqrt(d)
				| 4: dp := d * d
				END;
				cum[j + 1] := cum[j] + LONG(n) * 16777216 DIV dp
			END
		END
	END Row;

	PROCEDURE Free (nxt: Ints; u: INTEGER): INTEGER;
	(* Первая единица от u (по кругу), в которой есть место; цепочка сжимается. *)
		VAR r, t, guard: INTEGER;
	BEGIN
		r := u; guard := 0;
		WHILE nxt[r] # r DO r := nxt[r]; INC(guard); ASSERT(guard <= LEN(nxt^) + 1, 61) END;
		WHILE (u # r) & (nxt[u] # u) DO t := nxt[u]; nxt[u] := r; u := t END;
		RETURN r
	END Free;

	PROCEDURE Assign (kind: INTEGER; ucs: Ints; nk: INTEGER; VAR dest: Ints);
	(* Закрепляет единицу вида kind за каждым, кому она нужна: работающим — работа, школьникам — школа,
		всем — магазин. Гравитационный бросок по ячейкам, затем единица ячейки по броску. *)
		VAR who, u, j, lo, hi, mid, base, salt, home, fromWork: INTEGER; r: LONGINT; cum: Longs; nxt, fill: Ints;
			need: BOOLEAN; sum, cnt, d2: LONGINT; dx, dy: INTEGER;
	BEGIN
		NEW(cum, gNcell + 1); NEW(nxt, nk); NEW(fill, nk);
		FOR u := 0 TO nk - 1 DO nxt[u] := u END;
		salt := 20 + kind; base := -1; sum := 0; cnt := 0;
		FOR who := 0 TO pop - 1 DO
			CASE kind OF
				kWork: need := pcls[who] = 0
			| kSchool: need := pcls[who] = 1
			| kShop: need := TRUE
			END;
			IF need THEN
				home := CellOf(ubld[homeU[who]]); fromWork := home;
				IF (kind = kShop) & (pcls[who] = 0) & (Roll(gSeed, who, 0, 24) MOD 2 = 0) THEN fromWork := CellOf(ubld[workU[who]]) END;
				IF fromWork # base THEN base := fromWork; Row(base, ucs, cum) END;
				r := (LONG(Roll(gSeed, who, salt, 11)) * 40000000H + Roll(gSeed, who, salt, 12)) MOD cum[gNcell];
				lo := 0; hi := gNcell;
				WHILE hi - lo > 1 DO
					mid := (lo + hi) DIV 2;
					IF cum[mid] <= r THEN lo := mid ELSE hi := mid END
				END;
				j := lo;
				u := Free(nxt, ucs[j] + Roll(gSeed, who, salt, 13) MOD (ucs[j + 1] - ucs[j]));
				INC(fill[u]); ASSERT(fill[u] <= unitCap, 62);
				IF fill[u] >= unitCap THEN nxt[u] := (u + 1) MOD nk END;
				dest[who] := kindBase[kind] + u;
				j := ubld[homeU[who]]; u := ubld[dest[who]];
				dx := bx[j] - bx[u]; dy := by[j] - by[u];
				d2 := LONG(dx) * dx; d2 := d2 + LONG(dy) * dy;
				sum := sum + Isqrt(d2); INC(cnt)
			END
		END;
		IF cnt > 0 THEN meanDist[kind] := SHORT(sum DIV cnt) ELSE meanDist[kind] := 0 END
	END Assign;

	PROCEDURE Build* (sd, gridM, cellM, shareWork, shareSchool, gravA, cases, seedAt: INTEGER; OUT res: INTEGER);
	(** Строит устройство города по загруженной карте. sd — зерно (бросков); gridM — сторона района, метров;
		cellM — сторона ячейки гравитации, метров; shareWork и shareSchool — доли работающих и учащихся,
		тысячные (остальные — дома и в магазин); gravA — показатель a гравитации в половинках: 2, 3, 4 —
		расстояние в степени 1, 1,5, 2; cases — начальных заразных (меньше 0 — на 10 000 жителей: -25 — одна
		четырёхсотая); seedAt — где они: -1 по всему городу, -2 в самом населённом районе, иначе номер района.
		Пред: карта загружена (Load), 100 <= gridM, cellM; 2 <= gravA <= 4; cases # 0;
		shareWork + shareSchool <= 1000. Пост: res = ok или noKind (нет жилых зданий, работ, школ
		или магазинов). *)
		VAR i, k, c, b, who, nh, size, left, nw, np, u, bi, pos, r, m, step, idx, seedD: INTEGER;
			lists, starts, ucs, cnts: ARRAY 4 OF Ints; ln: ARRAY 4 OF INTEGER;
	BEGIN
		ASSERT(nb > 0, 20); ASSERT((gridM >= 100) & (cellM >= 100), 21); ASSERT((gravA >= 2) & (gravA <= 4), 22);
		ASSERT(cases # 0, 23); ASSERT(shareWork + shareSchool <= 1000, 24);
		res := ok;
		gSeed := sd; gCellM := cellM; gGravA := gravA;
		gCw := (mapW - 1) DIV cellM + 1; gNcell := gCw * ((mapH - 1) DIV cellM + 1);
		gridW := (mapW - 1) DIV gridM + 1; gridH := (mapH - 1) DIV gridM + 1; nd := gridW * gridH;
		NEW(bdist, nb);
		FOR i := 0 TO nb - 1 DO bdist[i] := by[i] DIV gridM * gridW + bx[i] DIV gridM END;
		FOR k := 0 TO 3 DO Order(k, lists[k], starts[k], ln[k]) END;
		IF (ln[0] = 0) OR (ln[1] = 0) OR (ln[2] = 0) OR (ln[3] = 0) THEN res := noKind; RETURN END;
		(* жители и домохозяйства *)
		pop := 0; nh := 0;
		FOR i := 0 TO ln[0] - 1 DO
			b := lists[0][i]; left := bcap[b]; k := 0; INC(pop, left);
			WHILE left > 0 DO size := MIN(Family(b, k), left); DEC(left, size); INC(nh); INC(k) END
		END;
		ASSERT((pop > 0) & (pop < 4000000), 25);
		IF cases < 0 THEN cases := MAX(1, SHORT(LONG(pop) * (-cases) DIV 10000)) END;
		NEW(pcls, pop); nw := 0; np := 0;
		FOR who := 0 TO pop - 1 DO
			r := Roll(sd, who, 0, 4) MOD 1000;
			IF r < shareWork THEN pcls[who] := 0; INC(nw)
			ELSIF r < shareWork + shareSchool THEN pcls[who] := 1; INC(np)
			ELSE pcls[who] := 2
			END
		END;
		(* единицы: хватает с запасом (в среднем 20 закреплённых на единицу при предельных 24) *)
		Scale(lists[1], ln[1], (nw + 19) DIV 20, cnts[1]);
		Scale(lists[2], ln[2], (np + 19) DIV 20, cnts[2]);
		Scale(lists[3], ln[3], (pop + 19) DIV 20, cnts[3]);
		kindBase[0] := 0; kindUnits[0] := nh;
		FOR k := 1 TO 3 DO
			kindUnits[k] := 0;
			FOR i := 0 TO ln[k] - 1 DO INC(kindUnits[k], cnts[k][i]) END
		END;
		FOR k := 1 TO 3 DO kindBase[k] := kindBase[k - 1] + kindUnits[k - 1] END;
		nu := kindBase[3] + kindUnits[3];
		NEW(ukind, nu); NEW(ubld, nu); NEW(udist, nu);
		NEW(homeU, pop); NEW(workU, pop); NEW(schoolU, pop); NEW(shopU, pop); NEW(pdist, pop); NEW(isCase, pop);
		FOR who := 0 TO pop - 1 DO homeU[who] := -1; workU[who] := -1; schoolU[who] := -1; shopU[who] := -1 END;
		u := 0; who := 0;
		FOR i := 0 TO ln[0] - 1 DO
			b := lists[0][i]; left := bcap[b]; k := 0;
			WHILE left > 0 DO
				size := MIN(Family(b, k), left); DEC(left, size); INC(k);
				ukind[u] := kRes; ubld[u] := b;
				WHILE size > 0 DO homeU[who] := u; INC(who); DEC(size) END;
				INC(u)
			END
		END;
		FOR k := 1 TO 3 DO
			FOR i := 0 TO ln[k] - 1 DO
				b := lists[k][i];
				FOR m := 1 TO cnts[k][i] DO ukind[u] := k; ubld[u] := b; INC(u) END
			END
		END;
		FOR u := 0 TO nu - 1 DO udist[u] := bdist[ubld[u]] END;
		FOR k := 1 TO 3 DO	(* единиц по ячейкам: начало и конец в нумерации единиц вида *)
			NEW(ucs[k], gNcell + 1); pos := 0; bi := 0;
			FOR c := 0 TO gNcell - 1 DO
				ucs[k][c] := pos;
				WHILE (bi < ln[k]) & (CellOf(lists[k][bi]) = c) DO INC(pos, cnts[k][bi]); INC(bi) END
			END;
			ucs[k][gNcell] := pos
		END;
		meanDist[kRes] := 0;
		Assign(kWork, ucs[1], kindUnits[1], workU);
		Assign(kSchool, ucs[2], kindUnits[2], schoolU);
		Assign(kShop, ucs[3], kindUnits[3], shopU);
		(* районы жителей и начальные заразные *)
		NEW(distPop, nd);
		FOR who := 0 TO pop - 1 DO
			pdist[who] := udist[homeU[who]]; INC(distPop[pdist[who]]); isCase[who] := 0
		END;
		seedD := seedAt;
		IF seedAt = -2 THEN
			seedD := 0;
			FOR i := 1 TO nd - 1 DO IF distPop[i] > distPop[seedD] THEN seedD := i END END
		END;
		seedDist := seedD;
		IF seedD < 0 THEN
			step := MAX(1, pop DIV cases);
			FOR who := 0 TO pop - 1 DO IF who MOD step = sd MOD step THEN isCase[who] := 1 END END
		ELSE
			ASSERT(seedD < nd, 26);
			step := MAX(1, distPop[seedD] DIV cases); idx := 0;
			FOR who := 0 TO pop - 1 DO
				IF pdist[who] = seedD THEN
					IF idx MOD step = sd MOD step THEN isCase[who] := 1 END;
					INC(idx)
				END
			END
		END
	END Build;

BEGIN
	nb := 0; pop := 0; nu := 0; nd := 0
END ObxCityMap.
