MODULE ObxTrafficDem;
(** Рельеф Калуги для 3D-вида «Машины-акторы на дорогах» (ADR 0071): читает Obx/Rsrc/Traffic/kaluga.dem
	(tools/traffic-dem-fetch.py; Copernicus DEM GLO-30, © DLR e.V. 2010-2014 и © Airbus Defence and Space GmbH 2014-2018,
	предоставлено в рамках COPERNICUS Евросоюзом и ЕКА; формат DEM1 — в заголовке скрипта). Сетка шагом step метров от юго-западного
	угла карты, высота int16 в дециметрах; 0 в GroundAt — самая низкая точка карты (минимум из заголовка).

	GroundAt даёт высоту по тем же треугольникам, из которых рисуется поверхность: клетка (i, j) делится диагональю от (i + 1, j)
	до (i, j + 1), поэтому дороги и здания, посаженные через GroundAt, лежат на рисованной поверхности без зазоров.

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT S := SYSTEM, Libc := LinLibc;

	CONST
		ok* = 0; noFile* = 1; badFile* = 2;
		defPath* = "Obx/Rsrc/Traffic/kaluga.dem";
		magic = 314D4544H;	(* "DEM1" *)
		headLen = 20;

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		cols-, rows-, step-, minDm-: INTEGER;
		hdm-: Ints;	(** высоты узлов в дециметрах от минимума, строка j (с юга) по столбцам i (с запада): hdm[j * cols + i] *)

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
	(** Читает файл рельефа (путь от каталога процесса, затем от корня репозитория на два каталога выше).
		Пост: res = ok и cols, rows, step, hdm; noFile — файла нет; badFile — не тот формат. *)
		VAR p: ARRAY 512 OF SHORTCHAR; q: ARRAY 520 OF CHAR; fd, i, n, v, cp: INTEGER; head: ARRAY 20 OF BYTE;
			body: POINTER TO ARRAY OF BYTE;
	BEGIN
		cols := 0; rows := 0; res := noFile;
		p := SHORT(path$);
		fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN q := "../../" + path; p := SHORT(q$); fd := Libc.open(p, Libc.O_RDONLY, {}) END;
		IF fd < 0 THEN RETURN END;
		res := badFile;
		IF ReadAll(fd, head, headLen) & (Word(head, 0) = magic) THEN
			cols := Word(head, 4); rows := Word(head, 8); step := Word(head, 12); minDm := Word(head, 16);
			n := cols * rows;
			IF (cols > 1) & (rows > 1) & (cols < 4000) & (rows < 4000) & (step > 0) THEN
				NEW(body, 2 * n);
				IF ReadAll(fd, body^, 2 * n) THEN
					NEW(hdm, n);
					FOR i := 0 TO n - 1 DO
						v := U8(body[2 * i]) + 256 * U8(body[2 * i + 1]); IF v >= 32768 THEN DEC(v, 65536) END;
						hdm[i] := v - minDm
					END;
					res := ok
				END
			END
		END;
		IF res # ok THEN cols := 0; rows := 0 END;
		cp := Libc.close(fd)
	END Load;

	PROCEDURE Node* (i, j: INTEGER): REAL;
	(** Высота узла (i, j) в метрах над минимумом карты; индексы за краем прижимаются к краю. *)
	BEGIN
		IF i < 0 THEN i := 0 ELSIF i >= cols THEN i := cols - 1 END;
		IF j < 0 THEN j := 0 ELSIF j >= rows THEN j := rows - 1 END;
		RETURN hdm[j * cols + i] * 0.1
	END Node;

	PROCEDURE GroundAt* (x, y: REAL): REAL;
	(** Высота земли в точке (x, y) карты (метры от юго-западного угла, y — на север) над минимумом карты; нет рельефа — 0. *)
		VAR fx, fy, st: REAL; i, j: INTEGER; h00, h10, h01, h11: REAL;
	BEGIN
		IF cols = 0 THEN RETURN 0 END;
		st := step; fx := x / st; fy := y / st;
		IF fx < 0 THEN fx := 0 ELSIF fx > cols - 1.001 THEN fx := cols - 1.001 END;
		IF fy < 0 THEN fy := 0 ELSIF fy > rows - 1.001 THEN fy := rows - 1.001 END;
		i := SHORT(ENTIER(fx)); j := SHORT(ENTIER(fy)); fx := fx - i; fy := fy - j;
		h00 := Node(i, j); h10 := Node(i + 1, j); h01 := Node(i, j + 1); h11 := Node(i + 1, j + 1);
		IF fx + fy <= 1 THEN RETURN h00 + fx * (h10 - h00) + fy * (h01 - h00)
		ELSE RETURN h11 + (1 - fx) * (h01 - h11) + (1 - fy) * (h10 - h11)
		END
	END GroundAt;

END ObxTrafficDem.
