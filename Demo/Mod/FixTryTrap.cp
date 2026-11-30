MODULE DemoFixTryTrap;
(** Проверка: трап внутри Kernel.Try не завершает консольный процесс, а отчёт
	о трапе показывает всю цепочку вызовов.
	Ожидается отчёт о трапе с процедурами Inner, Outer, Handler и затем строка
	"after Try: process is alive". *)

IMPORT SYSTEM, Kernel, Log;

PROCEDURE Inner (x: INTEGER);
BEGIN
	IF x > 0 THEN HALT(77) END
END Inner;

PROCEDURE Outer;
	VAR big: LONGINT;	(* одна LONGINT: кадр вызываемой Inner получает FP ≡ 4 (mod 8) *)
BEGIN
	big := 1; Inner(SHORT(big))
END Outer;

PROCEDURE Handler (a, b, c: SYSTEM.ADDRESS);
BEGIN
	Outer
END Handler;

PROCEDURE Do*;
BEGIN
	Kernel.Try(Handler, 0, 0, 0);
	Log.String("after Try: process is alive"); Log.Ln
END Do;

END DemoFixTryTrap.
