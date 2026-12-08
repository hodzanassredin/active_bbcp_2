MODULE Obx_devIfaces;
(** Интерфейс через регистрацию процедур: печать, чужой номер, не тот объект, горячая замена, выделения. *)

	IMPORT Kernel, UnitAssert, Ifaces := IfaceIfaces, Printables := ObxPrintables,
		Comparables := ObxComparables, Points := ObxPoints;

	TYPE
		Other = RECORD a, b, c: INTEGER END;
		Heap = POINTER TO RECORD (Points.Point) tag: INTEGER END;	(* куча, база — чужой модуль *)

	VAR p, q: Points.Point; o: Other; h: Heap; altCalls: INTEGER;

	PROCEDURE TestStack*;
	BEGIN
		p.x := 3; p.y := -4; Printables.Print(Points.kind, p);
		UnitAssert.EqualStr("(3,-4)", Points.out, "точка на стеке модуля")
	END TestStack;

	PROCEDURE TestLocal*;
		VAR l: Points.Point;
	BEGIN
		l.x := 11; l.y := 12; Printables.Print(Points.kind, l);
		UnitAssert.EqualStr("(11,12)", Points.out, "точка на стеке процедуры")
	END TestLocal;

	PROCEDURE TestHeap*;
	BEGIN
		NEW(h); h.x := 5; h.y := 6; h.tag := 99; Printables.Print(Points.kind, h^);
		UnitAssert.EqualStr("(5,6)", Points.out, "объект в куче через ptr^")
	END TestHeap;

	PROCEDURE TestCompare*;
	BEGIN
		p.x := 1; p.y := 2; q.x := 1; q.y := 5;
		UnitAssert.True(Comparables.Compare(Points.cmpKind, p, q) < 0, "p < q")
	END TestCompare;

	PROCEDURE CmpWithPrintKind;
		VAR r: INTEGER;
	BEGIN
		r := Comparables.Compare(Points.kind, p, q)
	END CmpWithPrintKind;

	PROCEDURE TestForeignKind*;
	BEGIN
		UnitAssert.True(Points.kind.slot = Points.cmpKind.slot, "слоты совпадают — различает только iface");
		Points.calls := 0;
		UnitAssert.Traps(CmpWithPrintKind, "номер Printables в Comparables");
		UnitAssert.EqualInt(21, Kernel.err, "ловушка 21");
		UnitAssert.EqualInt(0, Points.calls, "чужая процедура не вызвана")
	END TestForeignKind;

	PROCEDURE PrintOther;
	BEGIN
		Printables.Print(Points.kind, o)
	END PrintOther;

	PROCEDURE TestWrongObject*;
	BEGIN
		Points.calls := 0;
		UnitAssert.Traps(PrintOther, "не тот объект");
		UnitAssert.True(Kernel.err # 21, "ловушка не из Alive");
		UnitAssert.EqualInt(0, Points.calls, "тело WITH не выполнено");
		UnitAssert.EqualInt(129, Kernel.err, "код ловушки WITH")
	END TestWrongObject;


	PROCEDURE PrintAlt (VAR self: ANYREC);
	BEGIN
		WITH self: Points.Point DO INC(altCalls) END
	END PrintAlt;

	PROCEDURE TestReRegister*;
		VAR k: Ifaces.Kind;
	BEGIN
		altCalls := 0;
		Printables.Register("Points.Point", PrintAlt, k);	(* новая версия при живом слоте *)
		UnitAssert.EqualInt(Points.kind.iface, k.iface, "тот же реестр");
		UnitAssert.EqualInt(Points.kind.slot, k.slot, "тот же слот");
		UnitAssert.EqualInt(Points.kind.gen, k.gen, "то же поколение");
		p.x := 0; p.y := 0; Printables.Print(Points.kind, p);
		UnitAssert.EqualInt(1, altCalls, "старый kind зовёт новую процедуру");
		Printables.Register("Points.Point", Points.Print, k);
		Printables.Print(Points.kind, p); UnitAssert.EqualStr("(0,0)", Points.out, "возврат")
	END TestReRegister;

	PROCEDURE TestNoAlloc*;
		VAR a0, a1: LONGINT; i: INTEGER; l: Points.Point;
	BEGIN
		NEW(h); l.x := 1; l.y := 2;
		Printables.Print(Points.kind, l); Printables.Print(Points.kind, h^);
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 10000 DO Printables.Print(Points.kind, l); Printables.Print(Points.kind, h^) END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "выделений при Print")
	END TestNoAlloc;

END Obx_devIfaces.
