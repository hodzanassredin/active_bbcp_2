MODULE Obx_devCitySnap;
(** Кадры «Города и эпидемии» без экрана (tools/city-snap.sh): мир ObxCity идёт
	до указанных суток, на каждых — кадр в файл PPM: карта районов (цвет по доле
	заболевших, точки — жители там, где они в этот час) и кривая S, E, I, R внизу.
	Рисунок тот же, что у окна ObxCityView. Параметры командной строки:
	--OUT каталог, --NAME начало имени файлов, --SIDE районов по стороне,
	--PD жителей в районе, --SEED зерно, --CASES заразных в начале, --TOTAL суток ряда,
	--DAYS сутки кадров через запятую, --HOUR час кадра в сутках (по умолчанию 13:
	жители на работе и в школе), --SIZE ширина кадра в точках.

	Режим «карта»: --MAP файл карты OpenStreetMap (город по ObxCity.OpenMap; --SIDE и --PD не нужны;
	--CASES заразных в начале, по умолчанию 1/400 жителей; --AT район вспышки: -2 самый населённый,
	-1 по всему городу). Кадр — как у окна ObxCityView в режиме «карта»: районы 1 км по доле болеющих
	сейчас, точки зданий, атрибуция «© OpenStreetMap contributors, ODbL» (подпись «osm»). *)

	IMPORT S := SYSTEM, Dialog, Strings, Services, Console, Libc := LinLibc, ObxCity, Map := ObxCityMap;

	CONST maxW = 1200; maxH = 2300; heatSynth = 300; heatMap = 100; maxMapDots = 12000;

	VAR
		buf: ARRAY maxW * maxH * 3 OF BYTE;
		cw, ch: INTEGER;	(* размер кадра *)
		heatMax: INTEGER;	(* карта краснеет до доли болеющих сейчас heatMax тысячных *)
		mapPh: INTEGER;	(* высота карты в кадре, точек: cw у синтетического города, по отношению сторон у карты *)
		colors: ARRAY 4 OF ARRAY 3 OF INTEGER;
		fs, rowH, bandH, capH, cy0, cy1: INTEGER;	(* размеры частей кадра, Geometry *)
		lab: ARRAY 4096 OF CHAR;	(* подписи кадра для python, Lab *)

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res); IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		GetPar(key, s); IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN
		IF v > 127 THEN v := v - 256 END;
		RETURN SHORT(SHORT(v))
	END Byte;

	PROCEDURE Px (x, y, r, g, b: INTEGER);
		VAR o: INTEGER;
	BEGIN
		IF (x >= 0) & (x < cw) & (y >= 0) & (y < ch) THEN
			o := (y * cw + x) * 3; buf[o] := Byte(r); buf[o + 1] := Byte(g); buf[o + 2] := Byte(b)
		END
	END Px;

	PROCEDURE Rect (l, t, r, b, cr, cg, cb: INTEGER);
		VAR x, y: INTEGER;
	BEGIN
		FOR y := t TO b - 1 DO FOR x := l TO r - 1 DO Px(x, y, cr, cg, cb) END END
	END Rect;

	PROCEDURE Line (x0, y0, x1, y1, w, cr, cg, cb: INTEGER);
	(* ломаная толщины w: шаги по большей оси *)
		VAR n, i, x, y, dx, dy: INTEGER;
	BEGIN
		dx := x1 - x0; dy := y1 - y0; n := MAX(ABS(dx), ABS(dy)); IF n = 0 THEN n := 1 END;
		FOR i := 0 TO n DO
			x := x0 + dx * i DIV n; y := y0 + dy * i DIV n;
			Rect(x - w DIV 2, y - w DIV 2, x - w DIV 2 + w, y - w DIV 2 + w, cr, cg, cb)
		END
	END Line;

	PROCEDURE Heat (share: INTEGER; VAR r, g, b: INTEGER);
	(* как ObxCityView.Heat: доля болеющих сейчас (E + I) в тысячных, насыщение при heatMax; на карте — шкала
		точек зданий синий, жёлтый, красный *)
		VAR t, f, k: INTEGER;
	BEGIN
		t := share; IF t > heatMax THEN t := heatMax END;
		IF ObxCity.mapMode THEN
			f := t * 100 DIV heatMax;
			IF f < 50 THEN r := 50 + 190 * f DIV 50; g := 90 + 110 * f DIV 50; b := 170 - 110 * f DIV 50
			ELSE k := f - 50; r := 240 - 5 * k DIV 50; g := 200 - 155 * k DIV 50; b := 60 - 15 * k DIV 50
			END
		ELSE r := 24 + t * 196 DIV heatMax; g := 30 + t * 8 DIV heatMax; b := 48 - t * 20 DIV heatMax
		END
	END Heat;

	PROCEDURE Geometry;
	(* размеры частей кадра от ширины cw: шрифт подписей, полоса сверху (три строки), карта,
		строка подписи карты, график; ch — высота кадра *)
	BEGIN
		fs := cw DIV 42; rowH := fs * 3 DIV 2;
		bandH := 3 * rowH + cw DIV 100; capH := rowH + cw DIV 100;
		cy0 := bandH + mapPh + capH + cw DIV 25; cy1 := cy0 + cw * 45 DIV 100;
		ch := cy1 + cw DIV 14; IF ch > maxH THEN ch := maxH END
	END Geometry;

	PROCEDURE Lab (IN kind: ARRAY OF CHAR; x, y, a, b, c, d: INTEGER);
	(* строка подписи для tools/city-snap.sh: вид, левый верхний угол, размер шрифта и числа;
		текст ставит python: в модуле нет кириллического шрифта *)
		VAR n: ARRAY 16 OF CHAR;
	BEGIN
		lab := lab + kind; Strings.IntToString(x, n); lab := lab + " " + n; Strings.IntToString(y, n); lab := lab + " " + n;
		Strings.IntToString(fs, n); lab := lab + " " + n;
		Strings.IntToString(a, n); lab := lab + " " + n; Strings.IntToString(b, n); lab := lab + " " + n;
		Strings.IntToString(c, n); lab := lab + " " + n; Strings.IntToString(d, n); lab := lab + " " + n;
		lab := lab + 0AX
	END Lab;

	PROCEDURE DrawMap;
	(* Карта: районы по доле болеющих, точки зданий (жилые — цветом района, светлее), атрибуция. *)
		VAR d, gx, gy, x, y, x1, y1, share, s, e, inf, rr, i, step, dot, k, cr, cg, cb: INTEGER; w, h, cellM: LONGINT;
			dr, dg, db: ARRAY 4096 OF INTEGER;
	BEGIN
		w := Map.mapW; h := Map.mapH; cellM := Map.defGrid;
		FOR d := 0 TO ObxCity.nd - 1 DO
			IF Map.distPop[d] > 0 THEN
				ObxCity.DistCounts(d, s, e, inf, rr);
				share := (e + inf) * 1000 DIV Map.distPop[d];
				Heat(share, cr, cg, cb);
				IF d < LEN(dr) THEN dr[d] := cr; dg[d] := cg; db[d] := cb END;
				cr := 12 + (cr - 12) * 30 DIV 100; cg := 14 + (cg - 14) * 30 DIV 100; cb := 22 + (cb - 22) * 30 DIV 100;
				gx := d MOD Map.gridW; gy := d DIV Map.gridW;
				x := SHORT(LONG(gx) * cellM * cw DIV w); x1 := SHORT(LONG(gx + 1) * cellM * cw DIV w);
				y := bandH + SHORT((h - LONG(gy + 1) * cellM) * mapPh DIV h); y1 := bandH + SHORT((h - LONG(gy) * cellM) * mapPh DIV h);
				IF y < bandH THEN y := bandH END;
				Rect(x + 1, y + 1, x1, y1, cr, cg, cb)
			ELSIF d < LEN(dr) THEN dr[d] := 40; dg[d] := 44; db[d] := 58
			END
		END;
		step := Map.nb DIV maxMapDots; IF step < 1 THEN step := 1 END;
		dot := MAX(2, cw DIV 400);
		i := 0;
		WHILE i < Map.nb DO
			k := Map.bkind[i];
			IF (k = Map.kSchool) OR (i MOD step = 0) THEN
				IF k = Map.kRes THEN
					d := Map.bdist[i];
					cr := dr[d]; cg := dg[d]; cb := db[d]
				ELSIF k = Map.kSchool THEN cr := 120; cg := 220; cb := 255
				ELSIF k = Map.kShop THEN cr := 150; cg := 140; cb := 90
				ELSE cr := 110; cg := 118; cb := 135
				END;
				x := SHORT(LONG(Map.bx[i]) * cw DIV w); y := bandH + SHORT((h - Map.by[i]) * mapPh DIV h);
				Rect(x, y, x + dot, y + dot, cr, cg, cb)
			END;
			INC(i)
		END;
		Rect(0, bandH + mapPh - fs * 3 DIV 2 - cw DIV 100, fs * 21, bandH + mapPh + fs DIV 3, 12, 14, 22);
		Lab("osm", cw DIV 100, bandH + mapPh - fs - cw DIV 100, 0, 0, 0, 0)
	END DrawMap;

	PROCEDURE Draw (hour, total, infected: INTEGER);
		VAR mapSide, cell, gap, dot, d, i, k, x, y, s, e, inf, rr, share, step, cx0, cx1, n, px, py, day, tick,
			cr, cg, cb, sq, bx, bw, dayStep: INTEGER;
	BEGIN
		lab := "";
		Rect(0, 0, cw, ch, 12, 14, 22);
		mapSide := cw;
		cell := mapSide DIV ObxCity.side; gap := MAX(1, cw DIV 400); dot := MAX(2, cw DIV 200);
		IF ObxCity.mapMode THEN DrawMap ELSE
		FOR d := 0 TO ObxCity.nd - 1 DO
			ObxCity.DistCounts(d, s, e, inf, rr);
			share := (e + inf) * 1000 DIV ObxCity.pd;
			Heat(share, cr, cg, cb);
			x := d MOD ObxCity.side * cell; y := bandH + d DIV ObxCity.side * cell;
			Rect(x + gap, y + gap, x + cell - gap, y + cell - gap, cr, cg, cb)
		END;
		step := ObxCity.pop DIV 6000; IF step < 1 THEN step := 1 END;
		i := 0;
		WHILE i < ObxCity.pop DO
			d := ObxCity.shownDist[i];
			x := d MOD ObxCity.side * cell + 2 * gap + (i * 7919 MOD 1013) * (cell - 4 * gap - dot) DIV 1013;
			y := bandH + d DIV ObxCity.side * cell + 2 * gap + (i * 6007 MOD 1009) * (cell - 4 * gap - dot) DIV 1009;
			k := ObxCity.shownState[i];
			Rect(x, y, x + dot, y + dot, colors[k, 0], colors[k, 1], colors[k, 2]);
			INC(i, step)
		END
		END;
		(* верхняя полоса: строка 0 — сутки, час, числа; строки 1 и 2 — легенда цветов точек и кривых *)
		Lab("title", cw DIV 40, cw DIV 200, hour DIV 24, hour MOD 24, total, infected);
		sq := fs;
		FOR k := 0 TO 3 DO
			x := cw DIV 40 + (k MOD 2) * (cw DIV 2); y := (1 + k DIV 2) * rowH + cw DIV 200;
			Rect(x, y + (rowH - sq) DIV 2, x + sq, y + (rowH - sq) DIV 2 + sq, colors[k, 0], colors[k, 1], colors[k, 2]);
			Lab("leg", x + sq + sq DIV 2, y + (rowH - fs) DIV 2, k, 0, 0, 0)
		END;
		(* подпись цвета карты: градиент от 0 до heatMax *)
		y := bandH + mapPh + cw DIV 200;
		IF ObxCity.mapMode THEN Lab("cap", cw DIV 40, y, 1, 0, 0, 0) ELSE Lab("cap", cw DIV 40, y, 0, 0, 0, 0) END;
		bx := cw * 11 DIV 20; bw := cw DIV 5;
		FOR x := 0 TO bw - 1 DO
			Heat(x * heatMax DIV bw, cr, cg, cb);
			Rect(bx + x, y + 2, bx + x + 1, y + fs + 2, cr, cg, cb)
		END;
		Lab("cap0", bx - fs DIV 2, y, 0, 0, 0, 0);
		Lab("cap1", bx + bw + fs DIV 2, y, heatMax DIV 10, 0, 0, 0);
		(* кривая *)
		cx0 := cw DIV 12; cx1 := cw - cw DIV 40;
		Rect(cx0, cy0, cx1, cy1, 20, 24, 36);
		Lab("ytitle", cw DIV 200, cy0 - rowH - cw DIV 200, 0, 0, 0, 0);
		Lab("xtitle", cw DIV 200, cy1 + cw DIV 100, 0, 0, 0, 0);
		n := ObxCity.days * 24 - 1;
		dayStep := 10; IF ObxCity.days > 120 THEN dayStep := 20 END; IF ObxCity.days > 240 THEN dayStep := 50 END;
		day := 10;
		WHILE day < ObxCity.days DO
			x := cx0 + day * 24 * (cx1 - cx0) DIV n;
			Line(x, cy0, x, cy1, 1, 50, 56, 72);
			Lab("num", x - fs, cy1 + cw DIV 100, day, 0, 0, 0);
			INC(day, dayStep)
		END;
		FOR tick := 0 TO 2 DO
			y := cy1 - tick * (cy1 - cy0) DIV 2;
			Line(cx0, y, cx1, y, 1, 50, 56, 72);
			Lab("pct", cw DIV 200, y - fs DIV 2, tick * 50, 0, 0, 0)
		END;
		FOR k := 0 TO 3 DO
			px := -1; py := 0;
			FOR i := 0 TO ObxCity.now BY 3 DO
				x := cx0 + i * (cx1 - cx0) DIV n;
				CASE k OF
					0: s := ObxCity.serS[i]
				| 1: s := ObxCity.serE[i]
				| 2: s := ObxCity.serI[i]
				| 3: s := ObxCity.serR[i]
				END;
				y := cy1 - SHORT(LONG(s) * (cy1 - cy0) DIV ObxCity.pop);
				IF px >= 0 THEN Line(px, py, x, y, MAX(2, cw DIV 300) * (1 + k DIV 2), colors[k, 0], colors[k, 1], colors[k, 2]) END;
				px := x; py := y
			END
		END
	END Draw;

	PROCEDURE Put (fd: INTEGER; IN s: ARRAY OF SHORTCHAR; n: INTEGER);
		VAR k: S.ADDRESS;
	BEGIN
		k := Libc.write(fd, S.ADR(s[0]), n)
	END Put;

	PROCEDURE WriteFile (IN path: ARRAY OF CHAR);
		VAR p: ARRAY 512 OF SHORTCHAR; head: ARRAY 64 OF SHORTCHAR; dw, dh: ARRAY 12 OF CHAR; fd, r: INTEGER; t: ARRAY 512 OF CHAR; lbl: ARRAY 4096 OF SHORTCHAR; k: S.ADDRESS;
	BEGIN
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN Console.WriteStr("не открылся файл"); Console.WriteLn; RETURN END;
		Strings.IntToString(cw, dw); Strings.IntToString(ch, dh); t := "P6 " + dw + " " + dh + " 255" + 0AX; head := SHORT(t$);
		Put(fd, head, LEN(head$));
		k := Libc.write(fd, S.ADR(buf[0]), cw * ch * 3);
		r := Libc.close(fd);
		(* подписи кадра рядом: <имя>.lab *)
		t := path$; t[LEN(t$) - 3] := "l"; t[LEN(t$) - 2] := "a"; t[LEN(t$) - 1] := "b";
		p := SHORT(t$);
		fd := Libc.open(p, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN RETURN END;
		lbl := SHORT(lab$);
		k := Libc.write(fd, S.ADR(lbl[0]), LEN(lbl$));
		r := Libc.close(fd)
	END WriteFile;

	PROCEDURE Run*;
		VAR dir, name, list, path, ds: ARRAY 256 OF CHAR; mp: ARRAY 512 OF CHAR; side, pd, sd, cases, total, hourOfDay, i, n, res, a, t0: INTEGER;
			s, e, inf, r: INTEGER; t1: LONGINT;
	BEGIN
		GetPar("OUT", dir); IF dir = "" THEN dir := "." END;
		GetPar("NAME", name); IF name = "" THEN name := "city" END;
		GetPar("DAYS", list); IF list = "" THEN list := "0,30,45,60" END;
		side := GetInt("SIDE", 8); pd := GetInt("PD", 312); sd := GetInt("SEED", 2);
		total := GetInt("TOTAL", 120); hourOfDay := GetInt("HOUR", 13);
		cases := GetInt("CASES", side * side * pd DIV 400);
		cw := GetInt("SIZE", 800); IF cw > maxW THEN cw := maxW END;
		GetPar("MAP", mp);
		IF mp # "" THEN
			ObxCity.OpenMap(mp, sd, GetInt("CASES", -25), GetInt("AT", -2), 2, total, res); ASSERT(res = 0, 100);
			heatMax := heatMap; mapPh := SHORT(LONG(cw) * Map.mapH DIV Map.mapW)
		ELSE
			heatMax := heatSynth; mapPh := cw;
			ObxCity.Init(side, pd, sd, cases, 2, total, res); ASSERT(res = 0, 100)
		END;
		Geometry;
		n := ObxCity.Run(0);
		i := 0; t1 := Services.Ticks();
		WHILE list[i] # 0X DO
			a := 0;
			WHILE (list[i] >= "0") & (list[i] <= "9") DO a := a * 10 + ORD(list[i]) - ORD("0"); INC(i) END;
			IF list[i] = "," THEN INC(i) END;
			t0 := a * 24 + hourOfDay;
			IF (t0 >= ObxCity.now) & (t0 < total * 24) THEN
				n := ObxCity.Run(t0);
				ObxCity.Counts(s, e, inf, r);
				Draw(t0, ObxCity.pop, e + inf);
				Strings.IntToString(a, ds); path := dir + "/" + name + "-" + ds + ".ppm";
				WriteFile(path);
				Console.WriteStr(path); Console.WriteStr("  S "); Strings.IntToString(s, ds); Console.WriteStr(ds);
				Console.WriteStr(" E "); Strings.IntToString(e, ds); Console.WriteStr(ds);
				Console.WriteStr(" I "); Strings.IntToString(inf, ds); Console.WriteStr(ds);
				Console.WriteStr(" R "); Strings.IntToString(r, ds); Console.WriteStr(ds);
				Console.WriteStr("  ms "); Strings.IntToString(Services.Ticks() - t1, ds); Console.WriteStr(ds); Console.WriteLn
			END
		END
	END Run;

BEGIN
	heatMax := heatSynth; mapPh := 0;
	colors[0, 0] := 70; colors[0, 1] := 210; colors[0, 2] := 110;
	colors[1, 0] := 255; colors[1, 1] := 200; colors[1, 2] := 60;
	colors[2, 0] := 255; colors[2, 1] := 70; colors[2, 2] := 70;
	colors[3, 0] := 90; colors[3, 1] := 150; colors[3, 2] := 255
END Obx_devCitySnap.
