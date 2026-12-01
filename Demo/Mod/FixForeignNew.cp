MODULE DemoFixForeignNew;
(** Проверка: NEW на чужой нити ОС (pthread; так зовёт обратные вызовы C-библиотека,
	например Gtk4 со своей нити) не портит кучу молча, а даёт трап 124.
	Do: NEW на главной нити — строка "main thread NEW: ok"; затем рабочая pthread-нить строит
	список из NEW, пока главная нить тоже выделяет память. Ожидается: строка в stderr
	"TRAP in non-main OS thread: sig=4 err=124 (NEW or collection outside the main OS thread) ..."
	и код выхода процесса 3. На снимке проверки нет: процесс падает или молча идёт дальше
	с порченой кучей (см. FIXES.md, Б10).
	Cost: цена горячего NEW на главной нити (лучшая из 5 попыток по 10 млн), пс на NEW. *)

IMPORT S := SYSTEM, Kernel, Log, Dl := LinDl;

CONST n = 1000000;

TYPE
	Node = POINTER TO RECORD next: Node; v: INTEGER END;
	Start = PROCEDURE [ccall] (arg: S.ADDRESS): S.ADDRESS;
	Create = PROCEDURE [ccall] (VAR th: S.ADDRESS; attr: S.ADDRESS; start: Start; arg: S.ADDRESS): INTEGER;
	Join = PROCEDURE [ccall] (th: S.ADDRESS; ret: S.ADDRESS): INTEGER;

VAR
	workerList, mainList: Node;

PROCEDURE Build (VAR list: Node);
	VAR i: INTEGER; p: Node;
BEGIN
	list := NIL;
	FOR i := 1 TO n DO NEW(p); p.v := i; p.next := list; list := p END
END Build;

PROCEDURE Count (list: Node): INTEGER;
	VAR k: INTEGER;
BEGIN
	k := 0; WHILE list # NIL DO INC(k); list := list.next END;
	RETURN k
END Count;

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

PROCEDURE Do*;
	VAR lib: Dl.HANDLE; create: Create; join: Join; th: S.ADDRESS; res: INTEGER;
		p: Node; name: ARRAY 16 OF SHORTCHAR;
BEGIN
	NEW(p); p.v := 7;
	IF p.v = 7 THEN Log.String("main thread NEW: ok") ELSE Log.String("main thread NEW: FAILED") END; Log.Ln;
	name := "libc.so.6";
	lib := Dl.dlopen(S.VAL(Dl.PtrSTR, S.ADR(name)), Dl.RTLD_NOW);
	create := S.VAL(Create, Sym(lib, "pthread_create"));
	join := S.VAL(Join, Sym(lib, "pthread_join"));
	res := create(th, 0, Worker, 0);
	Build(mainList); Kernel.Collect;
	res := join(th, 0);
	Kernel.Collect;
	Log.String("worker list = "); Log.Int(Count(workerList));
	Log.String(", main list = "); Log.Int(Count(mainList));
	Log.String(" (на снимке: проверки нити нет)"); Log.Ln
END Do;

PROCEDURE Cost*;
	VAR t, best: LONGINT; i, k: INTEGER; p: Node;
BEGIN
	best := MAX(LONGINT);
	FOR k := 1 TO 5 DO
		t := Kernel.Time(); FOR i := 1 TO 10000000 DO NEW(p) END; t := Kernel.Time() - t;
		IF t < best THEN best := t END
	END;
	Log.String("hot NEW, ps: "); Log.Int(SHORT(best * 100))	(* мс на 10 млн = best * 10^9 / 10^7 пс на NEW *); Log.Ln
END Cost;

END DemoFixForeignNew.
