MODULE ObxTrafficLc;
(** Покров земли Калуги для 3D-вида «Машины-акторы на дорогах» (ADR 0071): читает Obx/Rsrc/Traffic/kaluga.lc
	(tools/traffic-lc-fetch.py; данные OpenStreetMap, © OpenStreetMap contributors, ODbL; формат LC1 и классы — в заголовке скрипта).
	Растр шагом texel метров от юго-западного угла карты, байт-класс на тексель, строка 0 — юг; в файле серии (класс, длина) по
	строкам, Load разворачивает их в плоский массив cls[j * cols + i].

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Libc := LinLibc;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;
		defPath* = "Obx/Rsrc/Traffic/kaluga.lc";
		magic = 2031434CH;	(* "LC1 " *)
		headLen = 20;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

	VAR
		cols-, rows-, texel-: INTEGER;
		cls-: Bytes;	(** класс текселя (i, j): cls[j * cols + i], 0..7 *)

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

	PROCEDURE Word (IN b: ARRAY OF BYTE; at: INTEGER): INTEGER;
		VAR v: LONGINT;
	BEGIN
		v := LONG(U8(b[at])) + LONG(U8(b[at + 1])) * 256 + LONG(U8(b[at + 2])) * 65536 + LONG(U8(b[at + 3])) * 16777216;
		IF v >= 2147483648 THEN v := v - 4294967296 END;
		RETURN SHORT(v)
	END Word;

	PROCEDURE Load* (IN path: ARRAY OF CHAR; OUT res: INTEGER);
	(** Читает файл покрова (путь от каталога процесса, затем от корня репозитория на два каталога выше).
		Пост: res = ok и cols, rows, texel, cls; noFile — файла нет; badFile — не тот формат или серии не сходятся с размером. *)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, size, cp, o, j, i, run, c, k: INTEGER; head: ARRAY 20 OF BYTE;
			body: Bytes;
	BEGIN
		cols := 0; rows := 0; res := noFile;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, headLen) & (Word(head, 0) = magic) THEN
			cols := Word(head, 4); rows := Word(head, 8); texel := Word(head, 12); size := Word(head, 16);
			IF (cols > 0) & (cols < 8192) & (rows > 0) & (rows < 8192) & (texel > 0) THEN
				IF (size > 0) & (size < 64000000) THEN
					NEW(body, size);
					IF ReadAll(fd, body^, size) THEN
						NEW(cls, cols * rows); o := 0; res := ok; j := 0;
						WHILE (j < rows) & (res = ok) DO
							i := 0;
							WHILE (i < cols) & (res = ok) DO
								IF o + 3 > size THEN res := badFile
								ELSE
									c := U8(body[o]); run := U8(body[o + 1]) + 256 * U8(body[o + 2]); INC(o, 3);
									IF (run = 0) OR (i + run > cols) THEN res := badFile
									ELSE
										FOR k := 0 TO run - 1 DO cls[j * cols + i + k] := SHORT(SHORT(c)) END;
										INC(i, run)
									END
								END
							END;
							INC(j)
						END
					END
				END
			END
		END;
		IF res # ok THEN cols := 0; rows := 0 END;
		cp := Libc.close(fd)
	END Load;

	PROCEDURE Class* (i, j: INTEGER): INTEGER;
	(** Класс текселя (i, j); за краем — ближайший к краю. *)
	BEGIN
		IF cols = 0 THEN RETURN 0 END;
		IF i < 0 THEN i := 0 ELSIF i >= cols THEN i := cols - 1 END;
		IF j < 0 THEN j := 0 ELSIF j >= rows THEN j := rows - 1 END;
		RETURN U8(cls[j * cols + i])
	END Class;

END ObxTrafficLc.
