MODULE Obx_devVisitor;
(** ObxVisitor: два визитора (свой Area и печать из этого модуля), ноль выделений, неизвестный тип — ловушка. *)

	IMPORT Kernel, UnitAssert, Visitor := ObxVisitor;

	TYPE
		Printer = RECORD (Visitor.Visitor) out: ARRAY 64 OF CHAR; n: INTEGER END;
		Other = RECORD a: INTEGER END;
		HeapRect = POINTER TO Visitor.Rect;

	VAR c: Visitor.Circle; o: Other; calls: INTEGER;

	PROCEDURE (VAR p: Printer) Put (ch: CHAR), NEW;
	BEGIN
		p.out[p.n] := ch; INC(p.n); p.out[p.n] := 0X
	END Put;

	PROCEDURE (VAR p: Printer) PutInt (x: INTEGER), NEW;
	BEGIN
		IF x >= 10 THEN p.PutInt(x DIV 10) END;
		p.Put(CHR(ORD("0") + x MOD 10))
	END PutInt;

	PROCEDURE (VAR p: Printer) DoCircle (VAR s: Visitor.Circle);
	BEGIN
		p.Put("C"); p.PutInt(s.r); p.Put(" "); INC(calls)
	END DoCircle;

	PROCEDURE (VAR p: Printer) DoRect (VAR s: Visitor.Rect);
	BEGIN
		p.Put("R"); p.PutInt(s.w); p.Put("x"); p.PutInt(s.h); p.Put(" "); INC(calls)
	END DoRect;

	PROCEDURE TestPrint*;
		VAR p: Printer; r: Visitor.Rect; h: HeapRect;
	BEGIN
		p.n := 0; p.out := "";
		c.r := 2; r.w := 3; r.h := 4; NEW(h); h.w := 5; h.h := 6;
		Visitor.Visit(p, c); Visitor.Visit(p, r); Visitor.Visit(p, h^);
		UnitAssert.EqualStr("C2 R3x4 R5x6 ", p.out, "вывод визитора")
	END TestPrint;

	PROCEDURE TestArea*;
		VAR a: Visitor.Area; r: Visitor.Rect;
	BEGIN
		a.sum := 0; c.r := 2; r.w := 3; r.h := 4;
		Visitor.Visit(a, c); Visitor.Visit(a, r);
		UnitAssert.EqualInt(12 + 12, a.sum, "площадь")
	END TestArea;

	PROCEDURE TestNoAlloc*;
		VAR a: Visitor.Area; p: Printer; r: Visitor.Rect; a0, a1: LONGINT; i: INTEGER;
	BEGIN
		a.sum := 0; c.r := 1; r.w := 1; r.h := 1;
		Visitor.Visit(a, c); Visitor.Visit(a, r);
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 10000 DO
			Visitor.Visit(a, c); Visitor.Visit(a, r);
			p.n := 0; Visitor.Visit(p, r)
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "выделений при Visit");
		UnitAssert.EqualInt(4 * 10001, a.sum, "все визиты дошли")
	END TestNoAlloc;

	PROCEDURE VisitOther;
		VAR p: Printer;
	BEGIN
		p.n := 0; Visitor.Visit(p, o)
	END VisitOther;

	PROCEDURE TestUnknownTraps*;
	BEGIN
		calls := 0;
		UnitAssert.Traps(VisitOther, "неизвестный тип");
		UnitAssert.EqualInt(129, Kernel.err, "код ловушки WITH");
		UnitAssert.EqualInt(0, calls, "ни один метод не вызван")
	END TestUnknownTraps;

END Obx_devVisitor.
