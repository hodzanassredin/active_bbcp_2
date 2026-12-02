MODULE ObxTrafficBld;
(** Здания Калуги для 3D-вида «Машины-акторы на дорогах» (ADR 0071): читает Obx/Rsrc/Traffic/kaluga.bld
	(tools/traffic-osm-fetch.py --buildings; данные OpenStreetMap, © OpenStreetMap contributors, ODbL; формат — в заголовке скрипта).
	Здание — контур (вершины в метрах от юго-западного угла карты, против часовой стрелки), вид (0 жилое, 1 работа, 2 школа или
	сад, 3 магазин — те же числа, что у карты жителей ObxCityMap), высота в половинах метра, центр и номер пути OSM. Центры
	(x, y) и порядок по ячейкам 500 м те же, что у карты жителей, чтобы житель потом жил в этом доме (сопоставление по (x, y)
	или по номеру пути OSM). Массивы без указателей на указатели.

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Libc := LinLibc;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;
		defPath* = "Obx/Rsrc/Traffic/kaluga.bld";
		magic = 31444C42H;	(* "BLD1" *)
		headLen = 32; recLen = 11;

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		nb-, nv-, mapW-, mapH-: INTEGER;
		bid-, bx-, by-, bkind-, bh-, bn-, bv-: Ints;	(** здание: номер пути OSM, центр x и y (м), вид, высота (0,5 м), число вершин, первая вершина *)
		vx-, vy-: Ints;	(** вершины контуров, м *)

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

	PROCEDURE Load* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Читает файл зданий (путь от каталога процесса, затем от корня репозитория на два каталога выше).
		Пост: res = ok и здания в nb, nv, b*, vx, vy; noFile — файла нет; badFile — не тот формат. *)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, o, cp, n, m, k, f: INTEGER; head: ARRAY 32 OF BYTE;
			body: POINTER TO ARRAY OF BYTE;
	BEGIN
		nb := 0; res := noFile;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, headLen) & (Word(head, 0) = magic) & (Word(head, 4) = 1) THEN
			n := Word(head, 8); m := Word(head, 12);
			IF (n > 0) & (n < 1000000) & (m >= 3 * n) & (m < 20000000) THEN
				NEW(body, n * recLen + m * 4);
				IF ReadAll(fd, body^, LEN(body^)) THEN
					mapW := Word(head, 16); mapH := Word(head, 20);
					NEW(bid, n); NEW(bx, n); NEW(by, n); NEW(bkind, n); NEW(bh, n); NEW(bn, n); NEW(bv, n); NEW(vx, m); NEW(vy, m);
					o := 0; f := 0; res := ok;
					FOR i := 0 TO n - 1 DO
						IF o + recLen > LEN(body^) THEN res := badFile; RETURN END;
						bid[i] := Word(body^, o); bx[i] := U16(body^, o + 4); by[i] := U16(body^, o + 6);
						bkind[i] := U8(body[o + 8]); bh[i] := U8(body[o + 9]); bn[i] := U8(body[o + 10]); bv[i] := f;
						INC(o, recLen);
						IF (bn[i] < 3) OR (f + bn[i] > m) OR (o + bn[i] * 4 > LEN(body^)) THEN res := badFile; nb := 0; RETURN END;
						FOR k := 0 TO bn[i] - 1 DO vx[f + k] := U16(body^, o); vy[f + k] := U16(body^, o + 2); INC(o, 4) END;
						INC(f, bn[i])
					END;
					nb := n; nv := f
				END
			END
		END;
		cp := Libc.close(fd)
	END Load;

END ObxTrafficBld.
