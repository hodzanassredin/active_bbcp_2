MODULE WebQuicWire;
(** Проводные примитивы QUIC (RFC 9000): целые переменной длины (16), множества отрезков (принятые номера пакетов для
	ACK, принятые и подтверждённые смещения потоков, потерянные отрезки), числа в байтах. Отрезок [lo, hi], hi
	включительно; множество хранит несливающиеся отрезки по возрастанию. *)

	IMPORT S := SYSTEM;

	CONST
		maxVar* = 4611686018427387903;		(* 2^62 - 1 *)

	TYPE
		Ranges* = POINTER TO RECORD
			n-: INTEGER;
			lo, hi: POINTER TO ARRAY OF LONGINT
		END;

	(* --- целые переменной длины --- *)

	PROCEDURE VarLen* (v: LONGINT): INTEGER;
	BEGIN
		IF v < 64 THEN RETURN 1 ELSIF v < 16384 THEN RETURN 2 ELSIF v < 1073741824 THEN RETURN 4 ELSE RETURN 8 END
	END VarLen;

	PROCEDURE Pow256 (k: INTEGER): LONGINT;
		VAR r: LONGINT; i: INTEGER;
	BEGIN
		r := 1; FOR i := 1 TO k DO r := r * 256 END;
		RETURN r
	END Pow256;

	PROCEDURE PutVar* (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; v: LONGINT);
		(** Целое в b с позиции pos (место обеспечивает вызывающий). *)
		VAR n, i: INTEGER;
	BEGIN
		n := VarLen(v);
		CASE n OF
			1: b[pos] := S.VAL(BYTE, SHORT(v))
		| 2: b[pos] := S.VAL(BYTE, 64 + SHORT(v DIV 256)); b[pos + 1] := S.VAL(BYTE, SHORT(v MOD 256))
		| 4: b[pos] := S.VAL(BYTE, 128 + SHORT(v DIV 16777216));
			b[pos + 1] := S.VAL(BYTE, SHORT((v DIV 65536) MOD 256)); b[pos + 2] := S.VAL(BYTE, SHORT((v DIV 256) MOD 256));
			b[pos + 3] := S.VAL(BYTE, SHORT(v MOD 256))
		| 8: b[pos] := S.VAL(BYTE, 192 + SHORT(v DIV 72057594037927936));
			FOR i := 1 TO 7 DO b[pos + i] := S.VAL(BYTE, SHORT((v DIV Pow256(7 - i)) MOD 256)) END
		END;
		INC(pos, n)
	END PutVar;

	PROCEDURE PutVar2* (VAR b: ARRAY OF BYTE; pos: INTEGER; v: LONGINT);
		(** Ровно два байта (v < 16384): поле Length, место под которое резервируется до сборки нагрузки. *)
	BEGIN
		b[pos] := S.VAL(BYTE, 64 + SHORT(v DIV 256)); b[pos + 1] := S.VAL(BYTE, SHORT(v MOD 256))
	END PutVar2;

	PROCEDURE GetVar* (IN b: ARRAY OF BYTE; VAR pos: INTEGER; end: INTEGER; OUT v: LONGINT): BOOLEAN;
		(** Целое с позиции pos до end; FALSE — не поместилось (pos не меняется). *)
		VAR n, i: INTEGER;
	BEGIN
		v := 0;
		IF pos >= end THEN RETURN FALSE END;
		n := SHORT(ASH(1, (b[pos] MOD 256) DIV 64));
		IF pos + n > end THEN RETURN FALSE END;
		v := (b[pos] MOD 256) MOD 64;
		FOR i := 1 TO n - 1 DO v := v * 256 + (b[pos + i] MOD 256) END;
		INC(pos, n);
		RETURN TRUE
	END GetVar;

	PROCEDURE PutU32* (VAR b: ARRAY OF BYTE; pos: INTEGER; v: LONGINT);
	BEGIN
		b[pos] := S.VAL(BYTE, SHORT((v DIV 16777216) MOD 256)); b[pos + 1] := S.VAL(BYTE, SHORT((v DIV 65536) MOD 256));
		b[pos + 2] := S.VAL(BYTE, SHORT((v DIV 256) MOD 256)); b[pos + 3] := S.VAL(BYTE, SHORT(v MOD 256))
	END PutU32;

	PROCEDURE GetU32* (IN b: ARRAY OF BYTE; pos: INTEGER): LONGINT;
	BEGIN
		RETURN ((b[pos] MOD 256) * 16777216) + ((b[pos + 1] MOD 256) * 65536) + ((b[pos + 2] MOD 256) * 256) + (b[pos + 3] MOD 256)
	END GetU32;

	(* --- множества отрезков --- *)

	PROCEDURE NewRanges* (): Ranges;
		VAR r: Ranges;
	BEGIN
		NEW(r); NEW(r.lo, 8); NEW(r.hi, 8); r.n := 0;
		RETURN r
	END NewRanges;

	PROCEDURE (r: Ranges) Lo* (i: INTEGER): LONGINT, NEW;
	BEGIN
		RETURN r.lo[i]
	END Lo;

	PROCEDURE (r: Ranges) Hi* (i: INTEGER): LONGINT, NEW;
	BEGIN
		RETURN r.hi[i]
	END Hi;

	PROCEDURE (r: Ranges) Clear*, NEW;
	BEGIN
		r.n := 0
	END Clear;

	PROCEDURE (r: Ranges) Grow (), NEW;
		VAR nl, nh: POINTER TO ARRAY OF LONGINT; i: INTEGER;
	BEGIN
		NEW(nl, 2 * LEN(r.lo^)); NEW(nh, 2 * LEN(r.lo^));
		FOR i := 0 TO r.n - 1 DO nl[i] := r.lo[i]; nh[i] := r.hi[i] END;
		r.lo := nl; r.hi := nh
	END Grow;

	PROCEDURE (r: Ranges) Find (x: LONGINT): INTEGER, NEW;
		(* индекс первого отрезка с hi >= x (n, если нет) *)
		VAR a, b, m: INTEGER;
	BEGIN
		a := 0; b := r.n;
		WHILE a < b DO
			m := (a + b) DIV 2;
			IF r.hi[m] >= x THEN b := m ELSE a := m + 1 END
		END;
		RETURN a
	END Find;

	PROCEDURE (r: Ranges) Add* (lo, hi: LONGINT), NEW;
		(** Добавить [lo, hi] со слиянием соседних и пересекающихся отрезков. *)
		VAR i, j, k: INTEGER;
	BEGIN
		IF hi < lo THEN RETURN END;
		i := r.Find(lo - 1);			(* первый отрезок, касающийся или правее *)
		j := i;
		WHILE (j < r.n) & (r.lo[j] <= hi + 1) DO
			IF r.lo[j] < lo THEN lo := r.lo[j] END;
			IF r.hi[j] > hi THEN hi := r.hi[j] END;
			INC(j)
		END;
		(* [i, j) заменяется одним отрезком *)
		IF j = i THEN
			IF r.n = LEN(r.lo^) THEN r.Grow() END;
			FOR k := r.n TO i + 1 BY -1 DO r.lo[k] := r.lo[k - 1]; r.hi[k] := r.hi[k - 1] END;
			INC(r.n)
		ELSE
			FOR k := j TO r.n - 1 DO r.lo[i + 1 + k - j] := r.lo[k]; r.hi[i + 1 + k - j] := r.hi[k] END;
			DEC(r.n, j - i - 1)
		END;
		r.lo[i] := lo; r.hi[i] := hi
	END Add;

	PROCEDURE (r: Ranges) Contains* (x: LONGINT): BOOLEAN, NEW;
		VAR i: INTEGER;
	BEGIN
		i := r.Find(x);
		RETURN (i < r.n) & (r.lo[i] <= x)
	END Contains;

	PROCEDURE (r: Ranges) CoveredTo* (x: LONGINT): LONGINT, NEW;
		(** Конец непрерывного покрытия, начинающегося в x: наибольшее y, что [x, y] покрыт; x - 1, если x не покрыт. *)
		VAR i: INTEGER;
	BEGIN
		i := r.Find(x);
		IF (i < r.n) & (r.lo[i] <= x) THEN RETURN r.hi[i] END;
		RETURN x - 1
	END CoveredTo;

	PROCEDURE (r: Ranges) Max* (): LONGINT, NEW;
	BEGIN
		IF r.n = 0 THEN RETURN -1 END;
		RETURN r.hi[r.n - 1]
	END Max;

	PROCEDURE (r: Ranges) Min* (): LONGINT, NEW;
	BEGIN
		IF r.n = 0 THEN RETURN -1 END;
		RETURN r.lo[0]
	END Min;

	PROCEDURE (r: Ranges) Remove* (lo, hi: LONGINT), NEW;
		(** Убрать [lo, hi] из множества. *)
		VAR i, k: INTEGER; l, h: LONGINT;
	BEGIN
		IF hi < lo THEN RETURN END;
		i := r.Find(lo);
		WHILE (i < r.n) & (r.lo[i] <= hi) DO
			l := r.lo[i]; h := r.hi[i];
			IF (l < lo) & (h > hi) THEN
				(* делится надвое *)
				IF r.n = LEN(r.lo^) THEN r.Grow() END;
				FOR k := r.n TO i + 2 BY -1 DO r.lo[k] := r.lo[k - 1]; r.hi[k] := r.hi[k - 1] END;
				INC(r.n);
				r.hi[i] := lo - 1; r.lo[i + 1] := hi + 1; r.hi[i + 1] := h;
				RETURN
			ELSIF l < lo THEN r.hi[i] := lo - 1; INC(i)
			ELSIF h > hi THEN r.lo[i] := hi + 1; RETURN
			ELSE
				FOR k := i TO r.n - 2 DO r.lo[k] := r.lo[k + 1]; r.hi[k] := r.hi[k + 1] END;
				DEC(r.n)
			END
		END
	END Remove;

	PROCEDURE (r: Ranges) DropBelow* (x: LONGINT), NEW;
		(** Забыть всё, что меньше x. *)
	BEGIN
		IF x > 0 THEN r.Remove(0, x - 1) END
	END DropBelow;

	PROCEDURE (r: Ranges) Trim* (keep: INTEGER), NEW;
		(** Оставить не больше keep старших отрезков (множество номеров для ACK не растёт без предела). *)
		VAR i, d: INTEGER;
	BEGIN
		IF r.n > keep THEN
			d := r.n - keep;
			FOR i := 0 TO keep - 1 DO r.lo[i] := r.lo[i + d]; r.hi[i] := r.hi[i + d] END;
			r.n := keep
		END
	END Trim;

END WebQuicWire.
