MODULE ActorVOs;
(** Платформа под исполнителем акторов ActorV и его надстройками (ADR 0085): память вне кучи, нити ОС, замок и
	условная переменная, точка отката после трапа нити. Часы, окружение, файлы, процессы и TCP — общий модуль Os
	(ADR 0093). Фасад без платформенного кода: делегат (ActorVOs__Lin, ActorVOs__Win) подгружается телом модуля по
	Dialog.platform и ставит себя вызовом Set — тот же приём, что у CommTCP.

	Все методы без выделений в куче: их зовут из горячего пути исполнителя. Вызов — через `hook`.

	Guard/Unwind (откат после трапа): Guard(slot, body, arg) выполняет body(arg); TRUE — тело прервано Unwind(slot)
	из обработчика трапа нити (SetTrap), FALSE — тело вернулось само. Unwind на Linux не возвращается (siglongjmp),
	на Windows — возвращается (откат делает обработчик исключений сразу после): вызывающий обязан сразу выйти. *)

	IMPORT S := SYSTEM, Kernel, Dialog;

	CONST
		maxSlots* = 64;	(* слотов Guard: по числу рабочих нитей исполнителя *)

	TYPE
		Mutex* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;	(* pthread_mutex_t / CRITICAL_SECTION с запасом *)
		Cond* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;
		Thread* = S.ADDRESS;
		Body* = PROCEDURE (arg: S.ADDRESS);
		TrapProc* = PROCEDURE (pc, sp, fp: S.ADDRESS);	(* место трапа этой нити: адрес команды, указатель стека, база кадра *)

		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) Map* (bytes: S.ADDRESS): S.ADDRESS, NEW, ABSTRACT;
	(** Пост: страницы памяти, занулённые, вне кучи; 0 — не вышло. *)

	PROCEDURE (h: Hook) Unmap* (a, bytes: S.ADDRESS), NEW, ABSTRACT;
	(** Pre: a и bytes — как у Map. *)

	PROCEDURE (h: Hook) Yield* (), NEW, ABSTRACT;

	PROCEDURE (h: Hook) MutexInit* (VAR m: Mutex): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) Lock* (VAR m: Mutex), NEW, ABSTRACT;
	PROCEDURE (h: Hook) Unlock* (VAR m: Mutex), NEW, ABSTRACT;
	PROCEDURE (h: Hook) CondInit* (VAR c: Cond): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) Wait* (VAR c: Cond; VAR m: Mutex), NEW, ABSTRACT;
	(** Pre: m занят вызывающим. Отпускает m, ждёт Signal/Broadcast, берёт m снова; возможны ложные пробуждения. *)
	PROCEDURE (h: Hook) Signal* (VAR c: Cond), NEW, ABSTRACT;
	PROCEDURE (h: Hook) Broadcast* (VAR c: Cond), NEW, ABSTRACT;

	PROCEDURE (h: Hook) Start* (body: Body; arg: S.ADDRESS; OUT t: Thread): BOOLEAN, NEW, ABSTRACT;
	(** Новая нить ОС выполняет body(arg), нить может звать Kernel.RegisterThread в начале body. *)
	PROCEDURE (h: Hook) Join* (t: Thread), NEW, ABSTRACT;
	PROCEDURE (h: Hook) BlockSignals* (), NEW, ABSTRACT;
	(** Нить не принимает SIGINT/SIGTERM (Linux); на Windows ничего. *)

	PROCEDURE (h: Hook) Guard* (slot: INTEGER; body: Body; arg: S.ADDRESS): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) Unwind* (slot: INTEGER), NEW, ABSTRACT;
	PROCEDURE (h: Hook) SetTrap* (p: TrapProc), NEW, ABSTRACT;
	(** p(pc, sp, fp) зовётся на нити, у которой трап (аппаратное исключение или трап ядра); pc, sp, fp — место трапа
		этой нити (по ним читают её стек; Kernel.pc/fp — главной нити); NIL снимает. Внутри p допустим только
		Unwind и чтение чисел: куча и замки недоступны. *)

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("ActorVOs__Win")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("ActorVOs__Lin")
	END
END ActorVOs.
