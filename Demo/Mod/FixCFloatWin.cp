MODULE DemoFixCFloatWin;
(** Проверка: вещественные аргументы и результат процедур [ms64] (Windows x64, Microsoft x64 calling convention):
	float и double в xmm0..xmm3 по номеру позиции (не по порядку среди вещественных), целые — в rcx, rdx, r8, r9;
	аргументы после четвёртого — на стек; у вариадической _snprintf вещественное дублируется в целый регистр;
	результат float/double — xmm0. Библиотеки — ucrtbase.dll и msvcrt.dll, своих C-модулей не нужно.
	Запуск (tools/fix-examples-win.sh): PE-приложение под wine; в каждой строке ожидается "ok".
	Модуль — парный к DemoFixCFloat (SysV, Linux); без правки генератора (FIXES.md, А12) не компилируется
	(ошибка 200 в Ms64PreCall). *)

	IMPORT S := SYSTEM, Kernel, WinKernel, U := DemoFixCFloatWinUcrt, C := DemoFixCFloatWinCrt;

	VAR fails: INTEGER;

	PROCEDURE Out (IN s: ARRAY OF CHAR);
		VAR t: ARRAY 200 OF CHAR;
	BEGIN
		t := s$; WinKernel.WkWrite(S.ADR(t), LEN(t$))
	END Out;

	PROCEDURE Num (x: REAL; VAR s: ARRAY OF CHAR);	(* x с тремя знаками после точки *)
		VAR n, i, j: INTEGER; d: ARRAY 24 OF CHAR;
	BEGIN
		i := 0;
		IF x < 0 THEN s[i] := "-"; INC(i); x := -x END;
		n := SHORT(ENTIER(x * 1000 + 0.5)); j := 0;
		REPEAT d[j] := CHR(ORD("0") + n MOD 10); n := n DIV 10; INC(j);
			IF j = 3 THEN d[j] := "."; INC(j) END
		UNTIL (n = 0) & (j > 4);
		WHILE j > 0 DO DEC(j); s[i] := d[j]; INC(i) END;
		s[i] := 0X
	END Num;

	PROCEDURE Check (IN name: ARRAY OF CHAR; got, want: REAL);
		VAR line, v: ARRAY 200 OF CHAR;
	BEGIN
		line := name$; line := line + " = "; Num(got, v); line := line + v;
		IF ABS(got - want) < 1.0E-4 * (1 + ABS(want)) THEN line := line + ": ok"
		ELSE line := line + ": FAILED, want "; Num(want, v); line := line + v; INC(fails)
		END;
		line := line + 0AX; Out(line)
	END Check;

	PROCEDURE CheckStr (IN name: ARRAY OF CHAR; IN got, want: ARRAY OF SHORTCHAR);
		VAR line: ARRAY 200 OF CHAR;
	BEGIN
		line := name$; line := line + ' = "' + LONG(got$) + '"';
		IF got = want THEN line := line + ": ok"
		ELSE line := line + ": FAILED, want " + LONG(want$); INC(fails)
		END;
		line := line + 0AX; Out(line)
	END CheckStr;

	PROCEDURE Run (a1, a2, a3: S.ADDRESS);
		VAR a, b: SHORTREAL; e: INTEGER; buf: ARRAY 160 OF SHORTCHAR; fmt: ARRAY 80 OF SHORTCHAR; n: INTEGER;
	BEGIN
		a := 2.25; b := 7.25;
		Check("sqrtf(2.25): SHORTREAL -> SHORTREAL", U.sqrtf(a), 1.5);
		Check("powf(2, 0.5): xmm0, xmm1", U.powf(2, 0.5), 1.4142135);
		Check("powf(0.5, 2): порядок", U.powf(0.5, 2), 0.25);
		Check("fmaxf(2.5, 7.25)", U.fmaxf(2.5, b), 7.25);
		Check("fmaxf(7.25, 2.5) (порядок)", U.fmaxf(b, 2.5), 7.25);
		Check("fmaf(2, 3, 4): три SHORTREAL, xmm0..2", U.fmaf(2, 3, 4), 10);
		Check("fmaf(a, b, 0.5)", U.fmaf(a, b, 0.5), 16.8125);
		Check("scalbnf(1.5, 3): SHORTREAL xmm0, INTEGER edx", U.scalbnf(1.5, 3), 12);
		Check("_jn(1, 2.0): INTEGER ecx, REAL xmm1", U._jn(1, 2.0), 0.5767248);
		Check("_jn(0, 1.0)", U._jn(0, 1.0), 0.7651977);
		Check("pow(2, 10): REAL, REAL", U.pow(2, 10), 1024);
		Check("ldexp(1.5, 3): REAL xmm0, INTEGER edx", U.ldexp(1.5, 3), 12);
		Check("fma(2, 3, 4): три REAL", U.fma(2, 3, 4), 10);
		Check("frexpf(12, e): SHORTREAL xmm0, адрес rdx", C.frexpf(12, e), 0.75);
		Check("  e", e, 4);
		fmt := "%.1f";
		n := C.Snp1(S.ADR(buf), LEN(buf), S.ADR(fmt), 1.5);
		CheckStr("_snprintf(%.1f): REAL в позиции 3 (xmm3 и r9)", buf, "1.5");
		fmt := "%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f";
		n := C.Snp10(S.ADR(buf), LEN(buf), S.ADR(fmt), 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
		CheckStr("_snprintf, 10 REAL (первый в xmm3, остальные на стеке)", buf, "1 2 3 4 5 6 7 8 9 10");
		fmt := "%d %.1f %d %.1f";
		n := C.SnpMix(S.ADR(buf), LEN(buf), S.ADR(fmt), 7, 3.5, 9, 0.5);
		CheckStr("_snprintf(%d %.1f %d %.1f): целые и REAL вперемешку", buf, "7 3.5 9 0.5")
	END Run;

BEGIN
	Kernel.Try(Run, 0, 0, 0);
	IF (Kernel.trapCount # 0) OR (fails # 0) THEN Out("FAILED"); Kernel.Quit(1) END;
	Out("all ok"); Kernel.Quit(0)
END DemoFixCFloatWin.
