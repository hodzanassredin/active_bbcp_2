MODULE Obx_devLifeSnap;
(** Кадры Particle Life без экрана (tools/plife-snap.sh): мир ObxLife идёт
	до указанных шагов, на каждом — снимок положений в файл PPM. Параметры
	командной строки: --OUT каталог, --G клеток по стороне, --K видов,
	--PER частиц на клетку, --SEED зерно, --STEPS шаги кадров через запятую,
	--SIZE сторона кадра в точках, --NAME начало имени файлов. *)

	IMPORT S := SYSTEM, Dialog, Strings, Services, Console, Libc := LinLibc, ObxLife;

	CONST maxSize = 1600;

	VAR
		colors: ARRAY 8 OF ARRAY 3 OF INTEGER;
		buf: ARRAY maxSize * maxSize * 3 OF BYTE;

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

	PROCEDURE Put (fd: INTEGER; IN s: ARRAY OF SHORTCHAR; n: INTEGER);
		VAR k: S.ADDRESS;
	BEGIN
		k := Libc.write(fd, S.ADR(s[0]), n)
	END Put;

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN
		IF v > 127 THEN v := v - 256 END;
		RETURN SHORT(SHORT(v))
	END Byte;

	PROCEDURE Draw (size, rad: INTEGER);
		VAR i, j, x, y, dx, dy, c, o, w: INTEGER;
	BEGIN
		FOR i := 0 TO size * size * 3 - 1 DO buf[i] := 0 END;
		w := ObxLife.Side();
		FOR i := 0 TO ObxLife.snapN - 1 DO
			x := SHORT(LONG(ObxLife.px[i]) * size DIV w); y := SHORT(LONG(ObxLife.py[i]) * size DIV w);
			c := ObxLife.pt[i];
			FOR dy := -rad TO rad DO FOR dx := -rad TO rad DO
				IF dx * dx + dy * dy <= rad * rad THEN
					j := (y + dy + size) MOD size; o := (j * size + (x + dx + size) MOD size) * 3;
					buf[o] := Byte(colors[c, 0]);
					buf[o + 1] := Byte(colors[c, 1]);
					buf[o + 2] := Byte(colors[c, 2])
				END
			END END
		END
	END Draw;

	PROCEDURE WriteFile (IN path: ARRAY OF CHAR; size: INTEGER);
		VAR p: ARRAY 512 OF SHORTCHAR; head: ARRAY 64 OF SHORTCHAR; d: ARRAY 12 OF CHAR; fd, r: INTEGER; t: ARRAY 64 OF CHAR; k: S.ADDRESS;
	BEGIN
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN Console.WriteStr("не открылся файл"); Console.WriteLn; RETURN END;
		Strings.IntToString(size, d); t := "P6 " + d + " " + d + " 255" + 0AX; head := SHORT(t$);
		Put(fd, head, LEN(head$));
		k := Libc.write(fd, S.ADR(buf[0]), size * size * 3);
		r := Libc.close(fd)
	END WriteFile;

	PROCEDURE Run*;
		VAR dir, name, steps, path, ds: ARRAY 256 OF CHAR; side, k, per, sd, size, i, j, t, res, n, a, b: INTEGER;
			t0: LONGINT; total, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi: INTEGER;
	BEGIN
		GetPar("OUT", dir); IF dir = "" THEN dir := "." END;
		GetPar("NAME", name); IF name = "" THEN name := "plife" END;
		GetPar("STEPS", steps); IF steps = "" THEN steps := "0,300,1000" END;
		side := GetInt("G", 16); k := GetInt("K", 6); per := GetInt("PER", 16); sd := GetInt("SEED", 1);
		size := GetInt("SIZE", 800); IF size > maxSize THEN size := maxSize END;
		ObxLife.Init(side, k, per, sd, side * side * 40 + 100000, res); ASSERT(res = 0, 100);
		n := ObxLife.Run(0);
		i := 0; t := 0; t0 := Services.Ticks();
		WHILE steps[i] # 0X DO
			j := 0; n := 0;
			WHILE (steps[i] >= "0") & (steps[i] <= "9") DO n := n * 10 + ORD(steps[i]) - ORD("0"); INC(i) END;
			IF steps[i] = "," THEN INC(i) END;
			IF n >= t THEN
				a := ObxLife.Run(n); t := n;
				ObxLife.Audit(total, by, h1, h2, o, lo, hi); ObxLife.Snapshot;
				Draw(size, MAX(1, size DIV 270));
				Strings.IntToString(n, ds); path := dir + "/" + name + "-" + ds + ".ppm";
				WriteFile(path, size);
				Console.WriteStr(path); Console.WriteStr("  частиц "); Strings.IntToString(total, ds); Console.WriteStr(ds);
				Console.WriteStr("  ms "); Strings.IntToString(Services.Ticks() - t0, ds); Console.WriteStr(ds); Console.WriteLn
			END
		END
	END Run;

BEGIN
	colors[0, 0] := 255; colors[0, 1] := 70; colors[0, 2] := 70;
	colors[1, 0] := 70; colors[1, 1] := 140; colors[1, 2] := 255;
	colors[2, 0] := 60; colors[2, 1] := 220; colors[2, 2] := 110;
	colors[3, 0] := 255; colors[3, 1] := 190; colors[3, 2] := 60;
	colors[4, 0] := 190; colors[4, 1] := 100; colors[4, 2] := 255;
	colors[5, 0] := 40; colors[5, 1] := 220; colors[5, 2] := 230;
	colors[6, 0] := 235; colors[6, 1] := 130; colors[6, 2] := 40;
	colors[7, 0] := 240; colors[7, 1] := 90; colors[7, 2] := 190
END Obx_devLifeSnap.
