MODULE ActorVOs;
(** Платформа под исполнителем акторов ActorV и его надстройками (ADR 0085): память вне кучи, нити ОС, замок и
	условная переменная, точка отката после трапа нити, часы. Фасад без платформенного кода: делегат
	(ActorVOs__Lin, ActorVOs__Win) подгружается телом модуля по Dialog.platform и ставит себя вызовом Set — тот же
	приём, что у CommTCP.

	Все методы без выделений в куче: их зовут из горячего пути исполнителя. Вызов — через `hook`.

	Guard/Unwind (откат после трапа): Guard(slot, body, arg) выполняет body(arg); TRUE — тело прервано Unwind(slot)
	из обработчика трапа нити (SetTrap), FALSE — тело вернулось само. Unwind на Linux не возвращается (siglongjmp),
	на Windows — возвращается (откат делает обработчик исключений сразу после): вызывающий обязан сразу выйти. *)

	IMPORT S := SYSTEM, Kernel, Dialog;

	CONST
		evIn* = 1; evOut* = 4;	(* события NetPoll *)
		maxSlots* = 64;	(* слотов Guard: по числу рабочих нитей исполнителя *)

	TYPE
		Mutex* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;	(* pthread_mutex_t / CRITICAL_SECTION с запасом *)
		Cond* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;
		Thread* = S.ADDRESS;
		Body* = PROCEDURE (arg: S.ADDRESS);
		TrapProc* = PROCEDURE (pc, sp, fp: S.ADDRESS);	(* место трапа этой нити: адрес команды, указатель стека, база кадра *)

		PollItem* = RECORD
			fd*: INTEGER;	(* дескриптор сокета (NetListen, NetConnect, NetAccept) *)
			events*, revents*: SHORTINT	(* evIn, evOut; revents # 0 — событие или ошибка *)
		END;

		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) Map* (bytes: S.ADDRESS): S.ADDRESS, NEW, ABSTRACT;
	(** Пост: страницы памяти, занулённые, вне кучи; 0 — не вышло. *)

	PROCEDURE (h: Hook) Unmap* (a, bytes: S.ADDRESS), NEW, ABSTRACT;
	(** Pre: a и bytes — как у Map. *)

	PROCEDURE (h: Hook) Yield* (), NEW, ABSTRACT;

	PROCEDURE (h: Hook) SleepUs* (us: INTEGER), NEW, ABSTRACT;
	(** Спит не меньше us мкс (на Windows с точностью таймера ОС). *)

	PROCEDURE (h: Hook) NowMs* (): LONGINT, NEW, ABSTRACT;
	(** Пост: настенные часы, мс от 1.1.1970 UTC. *)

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

	(* --- часы, окружение, память процесса (проверки и замеры) --- *)

	PROCEDURE (h: Hook) NowNs* (): LONGINT, NEW, ABSTRACT;
	(** Пост: монотонные часы машины, нс. *)
	PROCEDURE (h: Hook) RssKb* (): LONGINT, NEW, ABSTRACT;
	(** Пост: резидентная память процесса, КБ; 0 — платформа не отвечает. *)
	PROCEDURE (h: Hook) EnvInt* (IN name: ARRAY OF SHORTCHAR): LONGINT, NEW, ABSTRACT;
	(** Пост: значение переменной окружения name как неотрицательное десятичное число; -1 — нет переменной или не число. *)

	PROCEDURE (h: Hook) EnvStr* (IN name: ARRAY OF SHORTCHAR; OUT val: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Значение переменной окружения name; пусто, если нет переменной. *)

	(* --- процессы (ObxAntsView, кластер муравьёв; ADR 0085) --- *)

	PROCEDURE (h: Hook) ProcLaunch* (IN exe, args, cmd, log: ARRAY OF CHAR; OUT pid: INTEGER), NEW, ABSTRACT;
	(** Запустить программу exe отдельным процессом. args — аргументы, по одному в строке (разделитель 0AX), не больше
		32; cmd — текст, который процесс прочтёт со stdin, после него — конец файла; log — файл, куда дописываются
		stdout и stderr ("" — как у родителя). Каталог и окружение — как у родителя.
		Пред: exe # "" — 20; длины exe, args, cmd в UTF-8 меньше 512, 4096 и 60000 — 21.
		Пост: pid > 0 — номер процесса; pid <= 0 — не запущен. Процесс не ждут; гасит его владелец (ProcKill). *)
	PROCEDURE (h: Hook) ProcAlive* (pid: INTEGER): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) ProcKill* (pid: INTEGER), NEW, ABSTRACT;
	(** Немедленно (SIGKILL, TerminateProcess). Нет такого процесса — не ошибка. *)
	PROCEDURE (h: Hook) SelfExe* (OUT path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Полный путь исполняемого файла этого процесса (Linux — /proc/self/exe, Windows — GetModuleFileNameW). *)
	PROCEDURE (h: Hook) MakeDir* (IN path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Каталог (Linux — права 0755); уже есть или не вышло — без последствий. *)

	(* --- файлы журнала (ActorVJournal, ADR 0085): дескрипторы — числа; -1 — нет --- *)

	PROCEDURE (h: Hook) FOpen* (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER, NEW, ABSTRACT;
	(** Читать и писать, создать, trunc — обнулить. Пост: дескриптор >= 0 или -1. Разделение с другими процессами не
		запрещается; rename и удаление открытого файла Windows допускает. *)
	PROCEDURE (h: Hook) FOpenRead* (IN path: ARRAY OF CHAR): INTEGER, NEW, ABSTRACT;
	(** Только чтение, файл не создаётся. Пост: дескриптор >= 0 или -1. *)
	PROCEDURE (h: Hook) TempDir* (OUT dir: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Временный каталог ОС без замыкающего разделителя: Linux — TMPDIR или /tmp, Windows — GetTempPathW. *)
	PROCEDURE (h: Hook) FClose* (fd: INTEGER), NEW, ABSTRACT;
	PROCEDURE (h: Hook) FWriteAt* (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) FReadAt* (fd: INTEGER; off: LONGINT; a: S.ADDRESS; n: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: прочитано байт (меньше n — конец файла или ошибка). *)
	PROCEDURE (h: Hook) FLength* (fd: INTEGER): LONGINT, NEW, ABSTRACT;
	PROCEDURE (h: Hook) FSync* (fd: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Данные и размер файла на носителе (fsync / FlushFileBuffers). *)
	PROCEDURE (h: Hook) FSyncData* (fd: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Только данные (fdatasync; на Windows — то же, что FSync). *)
	PROCEDURE (h: Hook) FSyncDir* (IN path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Каталог файла path на носитель: rename стоек (на Windows rename идёт со сквозной записью, здесь пусто). *)
	PROCEDURE (h: Hook) FRename* (IN from, to: ARRAY OF CHAR): BOOLEAN, NEW, ABSTRACT;
	(** Поверх существующего to. *)
	PROCEDURE (h: Hook) FRemove* (IN path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Нет файла — не ошибка. *)

	(* --- TCP без ожидания (ActorVNetTcp, ADR 0085): IPv4, адрес — четыре байта в порядке сети как INTEGER --- *)

	PROCEDURE (h: Hook) NetListen* (ip, port, backlog: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Слушающий сокет (повторное использование адреса). Пост: дескриптор >= 0; -2 — сокет не создан; -3 — bind или listen. *)
	PROCEDURE (h: Hook) NetConnect* (ip, port: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Соединение (connect с ожиданием), без задержки Нейгла, дальше — без ожидания. Пост: дескриптор >= 0 или -1. *)
	PROCEDURE (h: Hook) NetAccept* (ls: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Принять одно соединение (без задержки Нейгла, без ожидания). Пост: дескриптор >= 0 или -1. *)
	PROCEDURE (h: Hook) NetSend* (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: отправлено байт (> 0); 0 — сейчас нельзя (буфер ОС полон); -1 — ошибка. Сигнал обрыва не приходит. *)
	PROCEDURE (h: Hook) NetRecv* (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: прочитано байт (> 0); 0 — собеседник закрыл; -1 — сейчас нечего; -2 — ошибка. *)
	PROCEDURE (h: Hook) NetClose* (fd: INTEGER), NEW, ABSTRACT;
	PROCEDURE (h: Hook) NetPoll* (VAR items: ARRAY OF PollItem; n, ms: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Ждать до ms мс события на первых n элементах. Пост: число элементов с событием; 0 — тишина или ошибка. *)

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
