MODULE Lin_devSigTerm;
(** Помощник tools/test-sigterm.sh (ADR 0190): SIGTERM — флаг Kernel.termSignal, консольный цикл выходит, Kernel.Quit
	исполняет CLOSE модулей и выходит с кодом 143. CLOSE этого модуля печатает строку-метку, скрипт её ищет. *)

	IMPORT Kernel, Console, ConsInterp;

	VAR spins: LONGINT;

	PROCEDURE Load*;
	(** Загрузить модуль (его CLOSE — метка в выводе). *)
	BEGIN
		Console.WriteStr("Lin_devSigTerm: loaded"); Console.WriteLn
	END Load;

	PROCEDURE Spin*;
	(** Пакетная команда, которая флаг не опрашивает: крутится, пока не убьют. Выход — только второй SIGTERM (без CLOSE). *)
	BEGIN
		Console.WriteStr("Lin_devSigTerm: spin"); Console.WriteLn;
		LOOP INC(spins) END
	END Spin;

	PROCEDURE Poll*;
	(** Пакетная команда, которая опрашивает флаг, как Gl3dWin.Poll: выходит сама по первому SIGTERM. *)
	BEGIN
		Console.WriteStr("Lin_devSigTerm: poll"); Console.WriteLn;
		WHILE ~Kernel.termSignal DO INC(spins) END
	END Poll;

	PROCEDURE Ready*;
	(** Метка «команды исполнены»: скрипт шлёт сигнал после неё. *)
	BEGIN
		Console.WriteStr("Lin_devSigTerm: ready"); Console.WriteLn
	END Ready;

	PROCEDURE MutNoFlag*;
	(** Порча: консольный цикл не замечает флаг. *)
	BEGIN
		ConsInterp.mutNoTermFlag := TRUE
	END MutNoFlag;

CLOSE
	Console.WriteStr("CLOSE Lin_devSigTerm"); Console.WriteLn
END Lin_devSigTerm.
