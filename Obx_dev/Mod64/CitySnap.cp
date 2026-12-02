MODULE Obx_devCitySnap;
(** Кадры «Города и эпидемии» без экрана (tools/city-snap.sh): мир ObxCity идёт
	до указанных суток, на каждых — кадр в файл PPM: карта районов (цвет по доле
	заболевших, точки — жители там, где они в этот час) и кривая S, E, I, R внизу.
	Рисунок тот же, что у окна ObxCityView. Параметры командной строки:
	--OUT каталог, --NAME начало имени файлов, --SIDE районов по стороне,
	--PD жителей в районе, --SEED зерно, --CASES заразных в начале, --TOTAL суток ряда,
	--DAYS сутки кадров через запятую, --HOUR час кадра в сутках (по умолчанию 13:
	жители на работе и в школе), --SIZE ширина кадра в точках. *)

	IMPORT S := SYSTEM, Dialog, Strings, Services, Console, Libc := LinLibc, ObxCity;

	CONST maxW = 1200; maxH = 1900;

	VAR
		buf: ARRAY maxW * maxH * 3 OF BYTE;
		cw, ch: INTEGER;	(* размер кадра *)
		colors: ARRAY 4 OF ARRAY 3 OF INTEGER;
		digits: ARRAY 10 OF ARRAY 5 OF INTEGER;	(* цифры 3 x 5: строки по три бита *)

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

	PROCEDURE Number (n, x, y, sc, cr, cg, cb: INTEGER);
	(* число цифрами 3 x 5, масштаб sc *)
		VAR s: ARRAY 12 OF CHAR; i, r, c, dgt: INTEGER;
	BEGIN
		Strings.IntToString(n, s); i := 0;
		WHILE s[i] # 0X DO
			dgt := ORD(s[i]) - ORD("0");
			IF (dgt >= 0) & (dgt <= 9) THEN
				FOR r := 0 TO 4 DO FOR c := 0 TO 2 DO
					IF ODD(digits[dgt, r] DIV ASH(1, 2 - c)) THEN
						Rect(x + c * sc, y + r * sc, x + (c + 1) * sc, y + (r + 1) * sc, cr, cg, cb)
					END
				END END
			END;
			INC(x, 4 * sc); INC(i)
		END
	END Number;

	PROCEDURE Heat (share: INTEGER; VAR r, g, b: INTEGER);
		VAR t: INTEGER;
	BEGIN
		t := share; IF t > 800 THEN t := 800 END;
		r := 24 + t * 170 DIV 800; g := 30 + t * 8 DIV 800; b := 48 - t * 20 DIV 800
	END Heat;

	PROCEDURE Draw (hour, total: INTEGER);
		VAR bandH, chartH, mapSide, cell, gap, dot, d, i, k, x, y, s, e, inf, rr, share, step, cx0, cx1, cy0, cy1, n, px, py, day, tick, cr, cg, cb: INTEGER;
	BEGIN
		Rect(0, 0, cw, ch, 12, 14, 22);
		bandH := cw DIV 20; chartH := cw * 45 DIV 100; mapSide := cw;
		cell := mapSide DIV ObxCity.side; gap := MAX(1, cw DIV 400); dot := MAX(2, cw DIV 200);
		FOR d := 0 TO ObxCity.nd - 1 DO
			ObxCity.DistCounts(d, s, e, inf, rr);
			share := (e + inf + rr) * 1000 DIV ObxCity.pd;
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
		END;
		(* верхняя полоса: сутки, час, легенда *)
		Number(hour DIV 24, cw DIV 40, bandH DIV 5, MAX(2, bandH DIV 12), 255, 255, 255);
		Number(hour MOD 24, cw DIV 40 + 5 * MAX(2, bandH DIV 12) * 4, bandH DIV 5, MAX(2, bandH DIV 12), 160, 170, 190);
		FOR k := 0 TO 3 DO
			Rect(cw - (4 - k) * bandH * 3 DIV 2, bandH DIV 4, cw - (4 - k) * bandH * 3 DIV 2 + bandH DIV 2, bandH DIV 4 + bandH DIV 2, colors[k, 0], colors[k, 1], colors[k, 2])
		END;
		(* кривая *)
		cx0 := cw DIV 12; cx1 := cw - cw DIV 40; cy0 := bandH + mapSide + cw DIV 25; cy1 := ch - cw DIV 14;
		Rect(cx0, cy0, cx1, cy1, 20, 24, 36);
		n := ObxCity.days * 24 - 1;
		FOR day := 10 TO ObxCity.days - 1 BY 10 DO
			x := cx0 + day * 24 * (cx1 - cx0) DIV n;
			Line(x, cy0, x, cy1, 1, 50, 56, 72);
			Number(day, x - cw DIV 60, cy1 + cw DIV 100, MAX(1, cw DIV 400), 160, 170, 190)
		END;
		FOR tick := 0 TO 2 DO
			y := cy1 - tick * (cy1 - cy0) DIV 2;
			Line(cx0, y, cx1, y, 1, 50, 56, 72);
			Number(tick * 50, cw DIV 200, y - cw DIV 100, MAX(1, cw DIV 400), 160, 170, 190)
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
		END;
		total := total
	END Draw;

	PROCEDURE Put (fd: INTEGER; IN s: ARRAY OF SHORTCHAR; n: INTEGER);
		VAR k: S.ADDRESS;
	BEGIN
		k := Libc.write(fd, S.ADR(s[0]), n)
	END Put;

	PROCEDURE WriteFile (IN path: ARRAY OF CHAR);
		VAR p: ARRAY 512 OF SHORTCHAR; head: ARRAY 64 OF SHORTCHAR; dw, dh: ARRAY 12 OF CHAR; fd, r: INTEGER; t: ARRAY 64 OF CHAR; k: S.ADDRESS;
	BEGIN
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN Console.WriteStr("не открылся файл"); Console.WriteLn; RETURN END;
		Strings.IntToString(cw, dw); Strings.IntToString(ch, dh); t := "P6 " + dw + " " + dh + " 255" + 0AX; head := SHORT(t$);
		Put(fd, head, LEN(head$));
		k := Libc.write(fd, S.ADR(buf[0]), cw * ch * 3);
		r := Libc.close(fd)
	END WriteFile;

	PROCEDURE Run*;
		VAR dir, name, list, path, ds: ARRAY 256 OF CHAR; side, pd, sd, cases, total, hourOfDay, i, n, res, a, t0: INTEGER;
			s, e, inf, r: INTEGER; t1: LONGINT;
	BEGIN
		GetPar("OUT", dir); IF dir = "" THEN dir := "." END;
		GetPar("NAME", name); IF name = "" THEN name := "city" END;
		GetPar("DAYS", list); IF list = "" THEN list := "0,30,45,60" END;
		side := GetInt("SIDE", 8); pd := GetInt("PD", 312); sd := GetInt("SEED", 2);
		total := GetInt("TOTAL", 120); hourOfDay := GetInt("HOUR", 13);
		cases := GetInt("CASES", side * side * pd DIV 400);
		cw := GetInt("SIZE", 800); IF cw > maxW THEN cw := maxW END;
		ch := cw + cw DIV 20 + cw * 45 DIV 100 + cw DIV 25 + cw DIV 14; IF ch > maxH THEN ch := maxH END;
		ObxCity.Init(side, pd, sd, cases, 2, total, res); ASSERT(res = 0, 100);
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
				Draw(t0, ObxCity.pop);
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
	colors[0, 0] := 70; colors[0, 1] := 210; colors[0, 2] := 110;
	colors[1, 0] := 255; colors[1, 1] := 200; colors[1, 2] := 60;
	colors[2, 0] := 255; colors[2, 1] := 70; colors[2, 2] := 70;
	colors[3, 0] := 90; colors[3, 1] := 150; colors[3, 2] := 255;
	(* цифры 0..9, 3 x 5 *)
	digits[0, 0] := 7; digits[0, 1] := 5; digits[0, 2] := 5; digits[0, 3] := 5; digits[0, 4] := 7;
	digits[1, 0] := 2; digits[1, 1] := 6; digits[1, 2] := 2; digits[1, 3] := 2; digits[1, 4] := 7;
	digits[2, 0] := 7; digits[2, 1] := 1; digits[2, 2] := 7; digits[2, 3] := 4; digits[2, 4] := 7;
	digits[3, 0] := 7; digits[3, 1] := 1; digits[3, 2] := 7; digits[3, 3] := 1; digits[3, 4] := 7;
	digits[4, 0] := 5; digits[4, 1] := 5; digits[4, 2] := 7; digits[4, 3] := 1; digits[4, 4] := 1;
	digits[5, 0] := 7; digits[5, 1] := 4; digits[5, 2] := 7; digits[5, 3] := 1; digits[5, 4] := 7;
	digits[6, 0] := 7; digits[6, 1] := 4; digits[6, 2] := 7; digits[6, 3] := 5; digits[6, 4] := 7;
	digits[7, 0] := 7; digits[7, 1] := 1; digits[7, 2] := 1; digits[7, 3] := 1; digits[7, 4] := 1;
	digits[8, 0] := 7; digits[8, 1] := 5; digits[8, 2] := 7; digits[8, 3] := 5; digits[8, 4] := 7;
	digits[9, 0] := 7; digits[9, 1] := 5; digits[9, 2] := 7; digits[9, 3] := 1; digits[9, 4] := 7
END Obx_devCitySnap.
