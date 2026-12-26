MODULE Lin_devTrapSig;
(** Заголовок отчёта о трапе называет сигнал (FIXES.md, А23). Глобальная sig в LinKernel не
	присваивалась: параметр HandleTrap с тем же именем её заслонял, и PrintHeaderInfo не печатал
	ничего. Тест запускает дочерний blackbox-console с разыменованием NIL и ищет в выводе SIGSEGV. *)

	IMPORT S := SYSTEM, LinLibc, UnitAssert;

	TYPE R = RECORD x: INTEGER END;

	PROCEDURE Crash*;
	(** SIGSEGV: запись по NIL. *)
		VAR p: POINTER TO R;
	BEGIN
		p := NIL; p.x := 1
	END Crash;

	PROCEDURE TestProcSigInHeader*;
		VAR cmd: ARRAY 512 OF SHORTCHAR; flag: ARRAY 64 OF SHORTCHAR; rc: INTEGER; f: LinLibc.PtrFILE;
	BEGIN
		flag := "/tmp/Lin_devTrapSig.ok";
		rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)));
		cmd := "f=$(mktemp); (printf 'Lin_devTrapSig.Crash\nquit\n' | ./blackbox-console >$f 2>&1); if grep -q '^SIGSEGV' $f && grep -q 'TRAP REPORT' $f; then : > /tmp/Lin_devTrapSig.ok; fi; rm -f $f";
		rc := LinLibc.system(S.VAL(LinLibc.PtrSTR, S.ADR(cmd)));
		f := LinLibc.fopen(S.VAL(LinLibc.PtrSTR, S.ADR(flag)), "r");
		UnitAssert.True(f # LinLibc.NULL, "trap header does not name SIGSEGV");
		IF f # LinLibc.NULL THEN
			rc := LinLibc.fclose(f); rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)))
		END
	END TestProcSigInHeader;

END Lin_devTrapSig.
