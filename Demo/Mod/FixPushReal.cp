MODULE DemoFixPushReal;
(** Проверка: 8-байтное вещественное значение из памяти, переданное по значению, доходит целиком
	(amd64). Правка А9 кладёт 4-байтные значения из памяти через mov r11d, m32; push r11, а у REAL
	Size[Real64] = -8, поэтому проверяется, не попадает ли REAL в 4-байтную ветку GenPush.
	Источники: глобальная переменная, поле записи, элемент массива; приёмники: параметр-значение
	процедуры Oberon, процедуры [ccall] (9-й и 10-й REAL — на стеке, вариадическая snprintf),
	LONGINT-параметр [ccall] через SYSTEM.VAL(LONGINT, r). Ожидается "ok" в каждой строке. *)

IMPORT Log, S := SYSTEM, Dl := LinDl;

TYPE
	Rec = RECORD i: INTEGER; x: REAL END;
	Snp10 = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS;
		a, b, c, d, e, f, g, h, i, j: REAL): INTEGER;
	SnpL = PROCEDURE [ccall] (buf: S.ADDRESS; n: INTEGER; fmt: S.ADDRESS; a: LONGINT): INTEGER;

VAR g: REAL; r: Rec; arr: ARRAY 10 OF REAL; gs: SHORTREAL; libc: Dl.HANDLE;

PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
	VAR s: ARRAY 64 OF SHORTCHAR;
BEGIN
	s := name$; RETURN Dl.dlsym(lib, S.VAL(Dl.PtrSTR, S.ADR(s)))
END Sym;

PROCEDURE Id (x: REAL): REAL;
BEGIN RETURN x
END Id;

PROCEDURE IdS (x: SHORTREAL): SHORTREAL;
BEGIN RETURN x
END IdS;

PROCEDURE IdL (x: LONGINT): LONGINT;
BEGIN RETURN x
END IdL;

PROCEDURE Check (IN name: ARRAY OF CHAR; got, want: REAL);
BEGIN
	Log.String(name); Log.String(" = "); Log.Real(got);
	IF got = want THEN Log.String(": ok") ELSE Log.String(": FAILED, want "); Log.Real(want) END;
	Log.Ln
END Check;

PROCEDURE CheckStr (IN name: ARRAY OF CHAR; IN got, want: ARRAY OF SHORTCHAR);
BEGIN
	Log.String(name); Log.String(' = "'); Log.String(LONG(got$)); Log.String('"');
	IF got = want THEN Log.String(": ok") ELSE Log.String(": FAILED, want "); Log.String(LONG(want$)) END;
	Log.Ln
END CheckStr;

PROCEDURE Do*;
	VAR snp10: Snp10; snpL: SnpL; buf: ARRAY 200 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR;
		n, k: INTEGER; l: REAL; p: POINTER TO Rec;
BEGIN
	libc := Dl.dlopen(S.VAL(Dl.PtrSTR, S.ADR("libc.so.6")), Dl.RTLD_NOW);
	snp10 := S.VAL(Snp10, Sym(libc, "snprintf")); snpL := S.VAL(SnpL, Sym(libc, "snprintf"));
	g := 1.0E300 / 3; r.x := 0.1; gs := 1.5; NEW(p); p.x := 0.1; p.x := p.x * 3;
	FOR k := 0 TO 9 DO arr[k] := k + 0.1 END;
	l := 2.0 / 3;
	Check("Id(g) global", Id(g), g);
	Check("Id(r.x) field", Id(r.x), r.x);
	Check("Id(p.x) heap", Id(p.x), p.x);
	k := 9; Check("Id(arr[k]) element", Id(arr[k]), arr[9]);
	Check("Id(l) local", Id(l), l);
	Check("IdS(gs) SHORTREAL", IdS(gs), 1.5);
	Check("IdL(S.VAL(LONGINT, g))", S.VAL(REAL, IdL(S.VAL(LONGINT, g))), g);
	fmt := "%.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g";
	n := snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), arr[0], arr[1], arr[2], arr[3], arr[4],
		arr[5], arr[6], arr[7], r.x, p.x);
	FOR k := 0 TO LEN(buf$) - 1 DO IF buf[k] = "," THEN buf[k] := "." END END;	(* локаль *)
	CheckStr("snprintf 10 REAL from memory (9th, 10th on stack)", buf,
		"0.10000000000000001 1.1000000000000001 2.1000000000000001 3.1000000000000001 4.0999999999999996 5.0999999999999996 6.0999999999999996 7.0999999999999996 0.10000000000000001 0.30000000000000004");
	fmt := "%lx";
	n := snpL(S.ADR(buf), LEN(buf), S.ADR(fmt), S.VAL(LONGINT, r.x));
	CheckStr("[ccall] LONGINT := S.VAL(LONGINT, r.x)", buf, "3fb999999999999a")
END Do;

END DemoFixPushReal.
