MODULE ObxPoints;
(** Точка: реализует Printables и Comparables регистрацией процедур. *)

	IMPORT Ifaces := IfaceIfaces, Printables := ObxPrintables, Comparables := ObxComparables;

	TYPE Point* = EXTENSIBLE RECORD x*, y*: INTEGER END;

	VAR
		kind-, cmpKind-: Ifaces.Kind;
		out*: ARRAY 64 OF CHAR;	(* последний вывод Print: тест сверяет его без выделений *)
		calls*: INTEGER;

	PROCEDURE PutInt (VAR s: ARRAY OF CHAR; VAR n: INTEGER; x: INTEGER);
		VAR d: ARRAY 12 OF CHAR; i: INTEGER;
	BEGIN
		IF x < 0 THEN s[n] := "-"; INC(n); x := -x END;
		i := 0; REPEAT d[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		WHILE i > 0 DO DEC(i); s[n] := d[i]; INC(n) END
	END PutInt;

	PROCEDURE Print* (VAR self: ANYREC);
		VAR n: INTEGER;
	BEGIN
		WITH self: Point DO
			n := 0; out[n] := "("; INC(n); PutInt(out, n, self.x); out[n] := ","; INC(n);
			PutInt(out, n, self.y); out[n] := ")"; INC(n); out[n] := 0X; INC(calls)
		END
	END Print;

	PROCEDURE Compare (VAR a, b: ANYREC): INTEGER;
	BEGIN
		WITH a: Point DO
			WITH b: Point DO
				IF a.x # b.x THEN RETURN a.x - b.x ELSE RETURN a.y - b.y END
			END
		END
	END Compare;

	PROCEDURE Demo*;	(* печать своей точки через текущий kind — для теста выгрузки через Meta *)
		VAR p: Point;
	BEGIN
		p.x := 7; p.y := 8; Printables.Print(kind, p)
	END Demo;

BEGIN
	Printables.Register("Points.Point", Print, kind);
	Comparables.Register("Points.Point", Compare, cmpKind)
CLOSE
	Printables.Unregister(kind);
	Comparables.Unregister(cmpKind)
END ObxPoints.
