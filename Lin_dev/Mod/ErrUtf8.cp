MODULE Lin_devErrUtf8;
(** Журнал ошибок LinKernel (ErrString, им печатается отчёт о трапе в консоли) пишет
	не-ASCII символы в UTF-8 (FIXES.md, А24). Было: SHORT(str[i]) — младший байт, имя
	процедуры CrashТест в стеке отчёта выходило как Crash"5AB. Тест запускает дочерний
	blackbox-console с трапом в CrashТест и ищет в выводе байты UTF-8 «Тест». *)

	IMPORT S := SYSTEM, LinLibc, UnitAssert;

	PROCEDURE CrashТест;
	BEGIN
		HALT(77)
	END CrashТест;

	PROCEDURE Crash*;
	BEGIN
		CrashТест
	END Crash;

	PROCEDURE TestProcUtf8InTrap*;
		VAR cmd: ARRAY 512 OF SHORTCHAR; flag: ARRAY 64 OF SHORTCHAR; rc: INTEGER; f: LinLibc.PtrFILE;
	BEGIN
		flag := "/tmp/Lin_devErrUtf8.ok";
		rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)));
		cmd := "f=$(mktemp); p=$(printf '\320\242\320\265\321\201\321\202'); (printf 'Lin_devErrUtf8.Crash\nquit\n' | ./blackbox-console >$f 2>&1); if grep -qF -e Crash$p $f && grep -q 'TRAP REPORT' $f; then : > /tmp/Lin_devErrUtf8.ok; fi; rm -f $f";
		rc := LinLibc.system(S.VAL(LinLibc.PtrSTR, S.ADR(cmd)));
		f := LinLibc.fopen(S.VAL(LinLibc.PtrSTR, S.ADR(flag)), "r");
		UnitAssert.True(f # LinLibc.NULL, "trap report does not print CrashТест in UTF-8");
		IF f # LinLibc.NULL THEN
			rc := LinLibc.fclose(f); rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)))
		END
	END TestProcUtf8InTrap;

END Lin_devErrUtf8.
