MODULE WebMultipart;
(** Разбор multipart/form-data (RFC 7578) потоком, без выделений и без копий тела (ADR 0126): кусок за куском, как
	приходят из сокета; байты частей отдаются получателю (Sink) срезами того же буфера. Парсер — запись без указателей
	(один на соединение, в Work сервера), состояние между кусками — несколько чисел.

	Разделитель CR LF «--» граница может прийти разрезанным на куски: совпавшая часть помнится числом m и,
	если дальше не совпало, уходит получателю как данные (из самого разделителя, не из буфера). В разделителе CR
	стоит только первым, поэтому после несовпадения заново разбирается лишь сам несовпавший байт.

	Состояния: до первой границы (преамбула, отбрасывается) → после границы («--» — конец, CR LF — заголовок части)
	→ заголовок части (до пустой строки, не длиннее maxHead) → данные части → граница ... → конец. Из заголовка части
	берутся name, filename (путь до последнего «/» или «\» отрезается), Content-Type; без name часть — 400.

	Пределы: размер файла и размер текстового поля — отдельно (413), число частей (413), длина имён и заголовка
	части (400). Получатель отвергает часть (Begin = FALSE → 422) или останавливает приём (Data = FALSE → 422).

	Байты — BYTE со знаком: сравнивать через MOD 256. *)

	IMPORT S := SYSTEM;

	CONST
		more* = 0; done* = 1; error* = 2;

		maxBnd* = 70;		(* знаков в границе (RFC 2046) *)
		maxHead = 1024;	(* заголовок части *)
		nameLen = 64; fileLen = 192; typeLen = 96;

		CR = 13; LF = 10;

		(* состояния *)
		sPre = 0; sAfter = 1; sHead = 2; sData = 3; sEnd = 4;

		(** порчи — только для тестов (mutations) *)
		mutNoCarry* = 0;		(** совпавшее начало разделителя на границе кусков теряется *)
		mutNoFlush* = 1;		(** несовпавшее начало разделителя не отдаётся как данные *)
		mutNoLimit* = 2;		(** пределы не проверяются *)
		mutKeepPath* = 3;		(** путь в имени файла не отрезается *)

	TYPE
		Sink* = POINTER TO ABSTRACT RECORD END;

		Parser* = RECORD
			state: INTEGER;
			m: INTEGER;				(* совпало байт разделителя *)
			after: INTEGER;			(* sAfter: 0 — первый байт, 1 — после «-», 2 — после CR *)
			delim: ARRAY maxBnd + 4 OF BYTE;	(* CR LF - - граница *)
			dl: INTEGER;
			hdr: ARRAY maxHead OF BYTE; hl: INTEGER;
			maxFile, maxField, maxParts: INTEGER;
			name-: ARRAY nameLen OF SHORTCHAR;		(** поле формы текущей части *)
			file-: ARRAY fileLen OF SHORTCHAR;		(** имя файла (пусто у текстового поля) *)
			ctype-: ARRAY typeLen OF SHORTCHAR;	(** Content-Type части (пусто — нет) *)
			isFile-: BOOLEAN;
			partBytes-: INTEGER;	(** байт текущей части принято *)
			total-: INTEGER;		(** байт данных всех частей *)
			parts-: INTEGER;		(** частей начато *)
			status-: INTEGER		(** при error: статус ответа *)
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	PROCEDURE (s: Sink) Begin* (IN p: Parser): BOOLEAN, NEW, ABSTRACT;
	(** Началась часть p.name (p.isFile — файл p.file, тип p.ctype). FALSE — отвергнуть (422). *)

	PROCEDURE (s: Sink) Data* (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Байты x[beg, end) текущей части; срез живёт до возврата. FALSE — остановить приём (422). *)

	PROCEDURE (s: Sink) End* (): BOOLEAN, NEW, ABSTRACT;
	(** Часть кончилась (получены все её байты). FALSE — остановить приём (422). *)

	(* --- граница из Content-Type ------------------------------------------------------------------------- *)

	PROCEDURE Low (b: INTEGER): INTEGER;
	BEGIN
		b := b MOD 256;
		IF (b >= 65) & (b <= 90) THEN RETURN b + 32 END;
		RETURN b
	END Low;

	PROCEDURE At (IN x: ARRAY OF BYTE; beg, len, k: INTEGER; IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		(* x[beg + k ..] начинается с pat без учёта регистра *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE pat[i] # 0X DO
			IF (k + i >= len) OR (Low(x[beg + k + i]) # ORD(pat[i])) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN TRUE
	END At;

	PROCEDURE Boundary* (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT b: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Граница из значения Content-Type x[beg, beg + len): «multipart/form-data; boundary=…» (значение — в
			кавычках или без). FALSE — не multipart/form-data, нет границы или она не годится (пустая, длиннее
			maxBnd, знак вне набора RFC 2046). *)
		VAR k, n, c: INTEGER; quoted: BOOLEAN;
	BEGIN
		b[0] := 0X;
		IF ~At(x, beg, len, 0, "multipart/form-data") THEN RETURN FALSE END;
		k := 19;
		WHILE (k < len) & (x[beg + k] # 59) DO INC(k) END;	(* до «;» *)
		LOOP
			WHILE (k < len) & ((x[beg + k] = 59) OR (x[beg + k] = 32) OR (x[beg + k] = 9)) DO INC(k) END;
			IF k >= len THEN RETURN FALSE END;
			IF At(x, beg, len, k, "boundary=") THEN INC(k, 9); EXIT END;
			WHILE (k < len) & (x[beg + k] # 59) DO INC(k) END
		END;
		quoted := (k < len) & (x[beg + k] = 34);
		IF quoted THEN INC(k) END;
		n := 0;
		LOOP
			IF k >= len THEN EXIT END;
			c := x[beg + k] MOD 256;
			IF quoted & (c = 34) THEN EXIT END;
			IF ~quoted & ((c = 59) OR (c = 32) OR (c = 9)) THEN EXIT END;
			IF (n >= maxBnd) OR (n >= LEN(b) - 1) THEN RETURN FALSE END;
			(* 0-9 A-Z a-z ' ( ) + _ , - . / : = ? и пробел внутри кавычек *)
			IF ~(((c >= 48) & (c <= 57)) OR ((c >= 65) & (c <= 90)) OR ((c >= 97) & (c <= 122))
					OR (c = 39) OR (c = 40) OR (c = 41) OR (c = 43) OR (c = 95) OR (c = 44) OR (c = 45) OR (c = 46)
					OR (c = 47) OR (c = 58) OR (c = 61) OR (c = 63) OR (quoted & (c = 32))) THEN RETURN FALSE END;
			b[n] := SHORT(CHR(c)); INC(n); INC(k)
		END;
		IF quoted & ((k >= len) OR (n = 0)) THEN RETURN FALSE END;
		b[n] := 0X;
		RETURN n > 0
	END Boundary;

	(* --- разбор --------------------------------------------------------------------------------------- *)

	PROCEDURE (VAR p: Parser) Init* (IN boundary: ARRAY OF SHORTCHAR; maxFile, maxField, maxParts: INTEGER): BOOLEAN, NEW;
		(** Новый разбор. maxFile — байт в файле, maxField — в текстовом поле, maxParts — частей. FALSE — граница не годится. *)
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE boundary[n] # 0X DO INC(n) END;
		IF (n = 0) OR (n > maxBnd) THEN RETURN FALSE END;
		p.delim[0] := CR; p.delim[1] := LF; p.delim[2] := 45; p.delim[3] := 45;
		FOR i := 0 TO n - 1 DO p.delim[4 + i] := S.VAL(BYTE, ORD(boundary[i])) END;
		p.dl := n + 4;
		p.state := sPre; p.m := 2;	(* первая граница может стоять в самом начале тела, без CR LF перед ней *)
		p.after := 0; p.hl := 0;
		p.maxFile := maxFile; p.maxField := maxField; p.maxParts := maxParts;
		p.name[0] := 0X; p.file[0] := 0X; p.ctype[0] := 0X; p.isFile := FALSE;
		p.partBytes := 0; p.total := 0; p.parts := 0; p.status := 0;
		RETURN TRUE
	END Init;

	PROCEDURE (VAR p: Parser) Fail (status: INTEGER), NEW;
	BEGIN
		IF p.status = 0 THEN p.status := status END
	END Fail;

	PROCEDURE (VAR p: Parser) Emit (IN x: ARRAY OF BYTE; beg, end: INTEGER; sink: Sink): BOOLEAN, NEW;
		(* байты данных части; FALSE — ошибка (статус поставлен) *)
		VAR lim: INTEGER;
	BEGIN
		IF (end <= beg) OR (p.state # sData) THEN RETURN TRUE END;
		IF p.isFile THEN lim := p.maxFile ELSE lim := p.maxField END;
		IF ~(mutNoLimit IN mutations) & (p.partBytes > lim - (end - beg)) THEN p.Fail(413); RETURN FALSE END;
		INC(p.partBytes, end - beg); INC(p.total, end - beg);
		IF ~sink.Data(x, beg, end) THEN p.Fail(422); RETURN FALSE END;
		RETURN TRUE
	END Emit;

	PROCEDURE Quoted (IN h: ARRAY OF BYTE; VAR k: INTEGER; hl: INTEGER; VAR dst: ARRAY OF SHORTCHAR): BOOLEAN;
		(* значение параметра с k: в кавычках (\" — кавычка) или до «;»; FALSE — не поместилось *)
		VAR n, c: INTEGER; q: BOOLEAN;
	BEGIN
		n := 0; q := (k < hl) & (h[k] = 34);
		IF q THEN INC(k) END;
		WHILE k < hl DO
			c := h[k] MOD 256;
			IF q THEN
				IF c = 34 THEN INC(k); dst[n] := 0X; RETURN TRUE END;
				IF (c = 92) & (k + 1 < hl) & (h[k + 1] = 34) THEN INC(k); c := 34 END	(* только \" ; путь с «\» остаётся как есть *)
			ELSIF (c = 59) OR (c = 13) THEN dst[n] := 0X; RETURN TRUE END;
			IF n >= LEN(dst) - 1 THEN RETURN FALSE END;
			dst[n] := SHORT(CHR(c)); INC(n); INC(k)
		END;
		dst[n] := 0X;
		RETURN ~q
	END Quoted;

	PROCEDURE (VAR p: Parser) ParseHead (): BOOLEAN, NEW;
		(* name, file, ctype из заголовка части p.hdr[0, hl) *)
		VAR k, ls, le, c, a, b: INTEGER; gotName, ok: BOOLEAN; tmp: ARRAY fileLen OF SHORTCHAR;
	BEGIN
		p.name[0] := 0X; p.file[0] := 0X; p.ctype[0] := 0X; p.isFile := FALSE; gotName := FALSE;
		ls := 0;
		WHILE ls < p.hl DO
			le := ls; WHILE (le < p.hl) & (p.hdr[le] # CR) DO INC(le) END;
			IF At(p.hdr, 0, le, ls, "content-disposition:") THEN
				k := ls + 20;
				WHILE k < le DO
					WHILE (k < le) & ((p.hdr[k] = 32) OR (p.hdr[k] = 9) OR (p.hdr[k] = 59)) DO INC(k) END;
					IF At(p.hdr, 0, le, k, "name=") THEN
						INC(k, 5); IF ~Quoted(p.hdr, k, le, p.name) THEN RETURN FALSE END; gotName := TRUE
					ELSIF At(p.hdr, 0, le, k, "filename=") THEN
						INC(k, 9); IF ~Quoted(p.hdr, k, le, tmp) THEN RETURN FALSE END;
						p.isFile := TRUE;
						(* без пути: до последнего «/» или «\» *)
						a := 0; b := 0;
						WHILE tmp[b] # 0X DO
							IF ~(mutKeepPath IN mutations) & ((tmp[b] = "/") OR (tmp[b] = "\")) THEN a := b + 1 END;
							INC(b)
						END;
						b := 0; WHILE tmp[a + b] # 0X DO p.file[b] := tmp[a + b]; INC(b) END; p.file[b] := 0X
					ELSE
						WHILE (k < le) & (p.hdr[k] # 59) DO INC(k) END
					END
				END
			ELSIF At(p.hdr, 0, le, ls, "content-type:") THEN
				k := ls + 13;
				WHILE (k < le) & ((p.hdr[k] = 32) OR (p.hdr[k] = 9)) DO INC(k) END;
				a := 0;
				WHILE (k < le) & (a < typeLen - 1) DO p.ctype[a] := SHORT(CHR(p.hdr[k] MOD 256)); INC(a); INC(k) END;
				p.ctype[a] := 0X
			END;
			ls := le + 2
		END;
		RETURN gotName & (p.name[0] # 0X)
	END ParseHead;

	PROCEDURE (VAR p: Parser) Delimiter (sink: Sink): BOOLEAN, NEW;
		(* граница найдена: часть, если шла, кончилась *)
	BEGIN
		IF p.state = sData THEN
			IF ~sink.End() THEN p.Fail(422); RETURN FALSE END
		END;
		p.state := sAfter; p.after := 0; p.m := 0;
		RETURN TRUE
	END Delimiter;

	PROCEDURE (VAR p: Parser) Feed* (IN x: ARRAY OF BYTE; beg, end: INTEGER; sink: Sink): INTEGER, NEW;
		(** Очередной кусок тела x[beg, end). more — ещё; done — последняя граница («--») принята, остаток отброшен;
			error — отказ, статус в status (400 — неверное тело, 413 — предел, 422 — отверг получатель). Повторные вызовы
			после done или error ничего не делают. *)
		VAR i, runBeg, b, bound: INTEGER; hit: BOOLEAN;
	BEGIN
		IF p.status # 0 THEN RETURN error END;
		IF p.state = sEnd THEN RETURN done END;
		IF (mutNoCarry IN mutations) & (p.state = sData) & (p.m > 0) & (p.m < p.dl) THEN p.m := 0 END;
		i := beg;
		WHILE i < end DO
			CASE p.state OF
			| sPre, sData:
				runBeg := i; hit := FALSE;
				WHILE (i < end) & ~hit DO
					b := x[i] MOD 256;
					IF p.m > 0 THEN
						IF b = p.delim[p.m] MOD 256 THEN
							INC(p.m); INC(i);
							IF p.m = p.dl THEN hit := TRUE ELSE runBeg := i END
						ELSE
							(* несовпало: совпавшее начало — данные; сам байт разберётся заново *)
							IF ~(mutNoFlush IN mutations) THEN
								IF ~p.Emit(p.delim, 0, p.m, sink) THEN RETURN error END
							END;
							p.m := 0; runBeg := i
						END
					ELSIF b = CR THEN
						IF ~p.Emit(x, runBeg, i, sink) THEN RETURN error END;
						p.m := 1; INC(i); runBeg := i
					ELSE INC(i) END
				END;
				IF hit THEN
					IF ~p.Delimiter(sink) THEN RETURN error END
				ELSIF ~p.Emit(x, runBeg, i, sink) THEN RETURN error END
			| sAfter:
				b := x[i] MOD 256; INC(i);
				IF p.after = 0 THEN
					IF b = 45 THEN p.after := 1
					ELSIF b = CR THEN p.after := 2
					ELSIF (b # 32) & (b # 9) THEN p.Fail(400); RETURN error END
				ELSIF p.after = 1 THEN
					IF b = 45 THEN p.state := sEnd; RETURN done ELSE p.Fail(400); RETURN error END
				ELSE
					IF b = LF THEN p.state := sHead; p.hl := 0 ELSE p.Fail(400); RETURN error END
				END
			| sHead:
				b := x[i] MOD 256; INC(i);
				IF p.hl >= maxHead THEN p.Fail(400); RETURN error END;
				p.hdr[p.hl] := S.VAL(BYTE, b); INC(p.hl);
				IF (b = LF) & (p.hl >= 2) & (p.hdr[p.hl - 2] = CR)
						& ((p.hl = 2) OR (p.hdr[p.hl - 3] = LF)) THEN
					IF ~p.ParseHead() THEN p.Fail(400); RETURN error END;
					INC(p.parts);
					IF ~(mutNoLimit IN mutations) & (p.parts > p.maxParts) THEN p.Fail(413); RETURN error END;
					IF ~sink.Begin(p) THEN p.Fail(422); RETURN error END;
					p.state := sData; p.partBytes := 0; p.m := 0
				END
			ELSE RETURN done
			END
		END;
		RETURN more
	END Feed;

	PROCEDURE (IN p: Parser) Complete* (): BOOLEAN, NEW;
		(** Тело кончилось: последняя граница была (иначе тело оборвано). *)
	BEGIN
		RETURN (p.state = sEnd) & (p.status = 0)
	END Complete;

BEGIN
	mutations := {}
END WebMultipart.
