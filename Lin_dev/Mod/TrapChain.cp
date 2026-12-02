MODULE Lin_devTrapChain;
(** Отчёт о трапе содержит всю цепочку вызовов (FIXES.md, А4). Генератор amd64 выделяет область
	локальных переменных кратной 4, и указатель кадра процедуры бывает ≡ 4 (mod 8). Исходное ядро
	считало такой кадр битым и обрывало отчёт на нём: видны две-четыре верхние процедуры.
	Тест запускает дочерний blackbox-console, где трап случается на дне цепочки нечётных кадров, и
	ищет в выводе нижнюю процедуру цепочки. *)

	IMPORT S := SYSTEM, LinLibc, UnitAssert;

	TYPE R = RECORD x: INTEGER END;

	PROCEDURE Crash (n: INTEGER);
		VAR p: POINTER TO R; a: INTEGER;
	BEGIN
		a := n; p := NIL; p.x := a
	END Crash;

	PROCEDURE Level3 (n: INTEGER);
		VAR a: INTEGER;
	BEGIN
		a := n + 1; Crash(a)
	END Level3;

	PROCEDURE Level2 (n: INTEGER);
		VAR a, b, c: INTEGER;
	BEGIN
		a := n; b := a + 1; c := b + 1; Level3(c)
	END Level2;

	PROCEDURE Level1 (n: INTEGER);
		VAR a, b: INTEGER;
	BEGIN
		a := n; b := a + 1; Level2(b)
	END Level1;

	PROCEDURE Bottom*;
	(** Нижний кадр цепочки: его имя должно быть в отчёте дочернего процесса. *)
	BEGIN
		Level1(1)
	END Bottom;

	PROCEDURE TestProcFullFrameChain*;
		VAR cmd: ARRAY 512 OF SHORTCHAR; flag: ARRAY 64 OF SHORTCHAR; rc: INTEGER; f: LinLibc.PtrFILE;
	BEGIN
		flag := "/tmp/Lin_devTrapChain.ok";
		rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)));
		cmd := "f=$(mktemp); (printf 'Lin_devTrapChain.Bottom\nquit\n' | ./blackbox-console >$f 2>&1); if grep -q 'Lin_devTrapChain.Bottom' $f && grep -q 'Lin_devTrapChain.Level3' $f; then : > /tmp/Lin_devTrapChain.ok; fi; rm -f $f";
		rc := LinLibc.system(S.VAL(LinLibc.PtrSTR, S.ADR(cmd)));
		f := LinLibc.fopen(S.VAL(LinLibc.PtrSTR, S.ADR(flag)), "r");
		UnitAssert.True(f # LinLibc.NULL, "trap report lost the bottom of the call chain");
		IF f # LinLibc.NULL THEN
			rc := LinLibc.fclose(f); rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)))
		END
	END TestProcFullFrameChain;

END Lin_devTrapChain.
