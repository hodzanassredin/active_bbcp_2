MODULE Lin_devForeignNew;
(** NEW на чужой нити ОС (pthread; так зовёт обратные вызовы C-библиотека) не портит кучу
	молча (FIXES.md, Б10): ядро даёт трап 124 до того, как куча тронута, печатает одну строку
	«TRAP in non-main OS thread: ... err=124» в stderr и завершает процесс кодом 3.
	Выход процесса из теста не проверить, поэтому TestProcForeignNew запускает дочерний
	blackbox-console из каталога установки (там идёт и Unit) командой Child и проверяет
	код 3 и строку в stderr. Дочерний процесс гибнет сам, тест — нет.
	На исходном ядре процесс падает по-разному (повторный трап, выход 1 или 2) или молча
	идёт дальше: код 3 и строки 124 нет. *)

	IMPORT S := SYSTEM, Kernel, Dl := LinDl, LinLibc, UnitAssert;

	CONST n = 1000000;

	TYPE
		Node = POINTER TO RECORD next: Node; v: INTEGER END;
		Start = PROCEDURE [ccall] (arg: S.ADDRESS): S.ADDRESS;
		Create = PROCEDURE [ccall] (VAR th: S.ADDRESS; attr: S.ADDRESS; start: Start; arg: S.ADDRESS): INTEGER;
		Join = PROCEDURE [ccall] (th: S.ADDRESS; ret: S.ADDRESS): INTEGER;

	VAR workerList, mainList: Node;

	PROCEDURE Build (VAR list: Node);
		VAR i: INTEGER; p: Node;
	BEGIN
		list := NIL;
		FOR i := 1 TO n DO NEW(p); p.v := i; p.next := list; list := p END
	END Build;

	PROCEDURE [ccall] Worker (arg: S.ADDRESS): S.ADDRESS;
	BEGIN
		Build(workerList);
		RETURN 0
	END Worker;

	PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
		VAR s: ARRAY 64 OF SHORTCHAR;
	BEGIN
		s := name$;
		RETURN Dl.dlsym(lib, S.VAL(Dl.PtrSTR, S.ADR(s)))
	END Sym;

	PROCEDURE Child*;
	(** Для дочернего процесса: рабочая нить строит список из NEW, пока главная тоже выделяет память. *)
		VAR lib: Dl.HANDLE; create: Create; join: Join; th: S.ADDRESS; res: INTEGER; name: ARRAY 16 OF SHORTCHAR;
	BEGIN
		name := "libc.so.6";
		lib := Dl.dlopen(S.VAL(Dl.PtrSTR, S.ADR(name)), Dl.RTLD_NOW);
		create := S.VAL(Create, Sym(lib, "pthread_create"));
		join := S.VAL(Join, Sym(lib, "pthread_join"));
		res := create(th, 0, Worker, 0);
		Build(mainList); Kernel.Collect;
		res := join(th, 0);
		Kernel.Collect
	END Child;

	PROCEDURE TestProcMainThreadNew*;
		VAR p: Node;
	BEGIN
		NEW(p); p.v := 7;
		UnitAssert.EqualInt(7, p.v, "NEW on the main thread")
	END TestProcMainThreadNew;

	PROCEDURE TestProcForeignNew*;
	(* Ядро ставит SIGCHLD в SIG_IGN, поэтому код возврата system не годится: итог — файл-флаг. *)
		VAR cmd: ARRAY 512 OF SHORTCHAR; flag: ARRAY 64 OF SHORTCHAR; rc: INTEGER; f: LinLibc.PtrFILE;
	BEGIN
		flag := "/tmp/Lin_devForeignNew.ok";
		rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)));
		cmd := "f=$(mktemp); (printf 'Lin_devForeignNew.Child\nquit\n' | ./blackbox-console >/dev/null 2>$f); rc=$?; if [ $rc -eq 3 ] && grep -q 'err=124' $f; then : > /tmp/Lin_devForeignNew.ok; fi; rm -f $f";
		rc := LinLibc.system(S.VAL(LinLibc.PtrSTR, S.ADR(cmd)));
		f := LinLibc.fopen(S.VAL(LinLibc.PtrSTR, S.ADR(flag)), "r");
		UnitAssert.True(f # LinLibc.NULL, "child: exit code 3 and the line err=124 in stderr");
		IF f # LinLibc.NULL THEN
			rc := LinLibc.fclose(f); rc := LinLibc.remove(S.VAL(LinLibc.PtrSTR, S.ADR(flag)))
		END
	END TestProcForeignNew;

END Lin_devForeignNew.
