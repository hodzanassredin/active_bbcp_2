MODULE Os;
(** Общая платформа ядра active (ADR 0093): часы, окружение, процессы, файлы, TCP и UDP. Ниже всех подсистем: им пользуются
	Web, акторы (ActorV и надстройки), Kv, Obx, Async. Память вне кучи, нити ОС, замки и откат после трапа — в ActorVOs.

	Фасад без платформенного кода: делегат (LinOs, WinOs) подгружается телом модуля по Dialog.platform и ставит
	себя вызовом Set — тот же приём, что у CommTCP. Методы без выделений в куче (кроме ProcLaunch): их зовут из горячего
	пути исполнителя акторов и сервера. Вызов — через `hook`.

	Дескрипторы файлов и сокетов — числа (Linux — fd, Windows — значение HANDLE/SOCKET, 32 значащих бита); -1 — нет.
	Пути — CHAR (FOpen и прочие F-процедуры, MakeDir, ProcLaunch) или UTF-8 SHORTCHAR с разделителем «/» (Stat, Open, Create: так их держит WebStatic). *)

	IMPORT S := SYSTEM, Kernel, Dialog;

	CONST
		evIn* = 1; evOut* = 4;	(* события NetPoll *)
		kindNone* = 0; kindFile* = 1; kindDir* = 2;	(* Stat *)

	TYPE
		PollItem* = RECORD
			fd*: INTEGER;	(* дескриптор сокета (NetListen, NetConnect, NetAccept) *)
			events*, revents*: SHORTINT	(* evIn, evOut; revents # 0 — событие или ошибка *)
		END;

		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	(* --- часы --- *)

	PROCEDURE (h: Hook) Time* (): LONGINT, NEW, ABSTRACT;
	(** Пост: настенные часы, секунды от 1.1.1970 UTC. *)
	PROCEDURE (h: Hook) NowMs* (): LONGINT, NEW, ABSTRACT;
	(** Пост: настенные часы, мс от 1.1.1970 UTC. *)
	PROCEDURE (h: Hook) NowNs* (): LONGINT, NEW, ABSTRACT;
	(** Пост: монотонные часы машины, нс. *)
	PROCEDURE (h: Hook) SleepUs* (us: INTEGER), NEW, ABSTRACT;
	(** Спит не меньше us мкс (на Windows с точностью таймера ОС). *)

	(* --- окружение, память процесса --- *)

	PROCEDURE (h: Hook) RssKb* (): LONGINT, NEW, ABSTRACT;
	(** Пост: резидентная память процесса, КБ; 0 — платформа не отвечает. *)
	PROCEDURE (h: Hook) EnvInt* (IN name: ARRAY OF SHORTCHAR): LONGINT, NEW, ABSTRACT;
	(** Пост: значение переменной окружения name как неотрицательное десятичное число; -1 — нет переменной или не число. *)
	PROCEDURE (h: Hook) EnvStr* (IN name: ARRAY OF SHORTCHAR; OUT val: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Значение переменной окружения name; пусто, если нет переменной. *)
	PROCEDURE (h: Hook) TempDir* (OUT dir: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Временный каталог ОС без замыкающего разделителя: Linux — TMPDIR или /tmp, Windows — GetTempPathW. *)
	PROCEDURE (h: Hook) SelfExe* (OUT path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Полный путь исполняемого файла этого процесса (Linux — /proc/self/exe, Windows — GetModuleFileNameW). *)

	(* --- процессы (ObxAntsView, кластер муравьёв, AsyncComputon) --- *)

	PROCEDURE (h: Hook) ProcLaunch* (IN exe, args, cmd, log: ARRAY OF CHAR; OUT pid: INTEGER), NEW, ABSTRACT;
	(** Запустить программу exe отдельным процессом. args — аргументы, по одному в строке (разделитель 0AX), не больше
		32; cmd — текст, который процесс прочтёт со stdin, после него — конец файла; log — файл, куда дописываются
		stdout и stderr ("" — как у родителя). Каталог и окружение — как у родителя.
		Пред: exe # "" — 20; длины exe, args, cmd в UTF-8 меньше 512, 4096 и 60000 — 21.
		Пост: pid > 0 — номер процесса; pid <= 0 — не запущен. Процесс не ждут; гасит его владелец (ProcKill). *)
	PROCEDURE (h: Hook) ProcAlive* (pid: INTEGER): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) ProcKill* (pid: INTEGER), NEW, ABSTRACT;
	(** Немедленно (SIGKILL, TerminateProcess). Нет такого процесса — не ошибка. *)

	(* --- файлы с позицией (журналы, Kv, данные примеров) --- *)

	PROCEDURE (h: Hook) MakeDir* (IN path: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Каталог (Linux — права 0755); уже есть или не вышло — без последствий. *)
	PROCEDURE (h: Hook) FOpen* (IN path: ARRAY OF CHAR; trunc: BOOLEAN): INTEGER, NEW, ABSTRACT;
	(** Читать и писать, создать, trunc — обнулить. Пост: дескриптор >= 0 или -1. Разделение с другими процессами не
		запрещается; rename и удаление открытого файла Windows допускает. *)
	PROCEDURE (h: Hook) FOpenRead* (IN path: ARRAY OF CHAR): INTEGER, NEW, ABSTRACT;
	(** Только чтение, файл не создаётся. Пост: дескриптор >= 0 или -1. *)
	PROCEDURE (h: Hook) FClose* (fd: INTEGER), NEW, ABSTRACT;
	(** Закрыть файл любого из открытий (FOpen, FOpenRead, Open, Create); fd < 0 — ничего. *)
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

	(* --- файлы подряд, пути UTF-8 (WebStatic) --- *)

	PROCEDURE (h: Hook) Stat* (IN path: ARRAY OF SHORTCHAR; OUT kind: INTEGER; OUT size, mtime: LONGINT), NEW, ABSTRACT;
	(** kind — kindNone (нет или не прочесть), kindFile, kindDir; size — байты, mtime — секунды от 1.1.1970 UTC. *)
	PROCEDURE (h: Hook) Open* (IN path: ARRAY OF SHORTCHAR): INTEGER, NEW, ABSTRACT;
	(** Файл на чтение. Пост: дескриптор >= 0; -1 — не открылся. Закрывается FClose. *)
	PROCEDURE (h: Hook) Create* (IN path: ARRAY OF SHORTCHAR): INTEGER, NEW, ABSTRACT;
	(** Файл на запись, пустой. Пост: дескриптор >= 0; -1 — не вышло. Закрывается FClose. *)
	PROCEDURE (h: Hook) Seek* (fd: INTEGER; pos: LONGINT): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (h: Hook) Read* (fd: INTEGER; a: S.ADDRESS; max: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: прочитано байт; 0 — конец или ошибка. *)
	PROCEDURE (h: Hook) Write* (fd: INTEGER; a: S.ADDRESS; n: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Пост: записано байт; меньше n — ошибка. *)

	(* --- TCP: IPv4, адрес — четыре байта в порядке сети как INTEGER --- *)

	PROCEDURE (h: Hook) NoDelay* (fd: INTEGER), NEW, ABSTRACT;
	(** Включить TCP_NODELAY на сокете fd; ошибка игнорируется. *)
	PROCEDURE (h: Hook) ShutdownWr* (fd: INTEGER), NEW, ABSTRACT;
	(** Закрыть сокет fd на запись (FIN), чтение остаётся; ошибка игнорируется. *)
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

	(* --- UDP (ADR 0147): IPv4, адрес — как у TCP; сокет без ожидания, закрывается NetClose, ждётся NetPoll или Poller --- *)

	PROCEDURE (h: Hook) UdpOpen* (ip, port: INTEGER; OUT bound: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Привязать UDP-сокет к ip:port (0 — любой адрес, порт 0 — любой свободный). Пост: дескриптор >= 0 и bound — порт,
		к которому сокет привязан; -2 — сокет не создан; -3 — bind. *)
	PROCEDURE (h: Hook) UdpSend* (fd: INTEGER; a: S.ADDRESS; n, ip, port: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Одна датаграмма n байт на ip:port. Пост: n — ушла; 0 — сейчас нельзя; -1 — ошибка. *)
	PROCEDURE (h: Hook) UdpRecv* (fd: INTEGER; a: S.ADDRESS; n: INTEGER; OUT ip, port: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Одна датаграмма не длиннее n байт. Пост: длина (> 0) и адрес отправителя; -1 — сейчас нечего; -2 — ошибка.
		Длинная датаграмма обрезается до n. *)

	PROCEDURE (h: Hook) UdpRecvTo* (fd: INTEGER; a: S.ADDRESS; n: INTEGER; OUT ip, port, dst: INTEGER): INTEGER, NEW, EXTENSIBLE;
	(** То же, что UdpRecv, и dst — адрес, на который пришла датаграмма (IP_PKTINFO; нужен сокету на 0.0.0.0, ADR 0188).
		dst = 0 — адрес неизвестен (делегат без IP_PKTINFO, здесь — Windows). *)
	BEGIN
		dst := 0;
		RETURN h.UdpRecv(fd, a, n, ip, port)
	END UdpRecvTo;
	PROCEDURE (h: Hook) UdpSendFrom* (fd: INTEGER; a: S.ADDRESS; n, ip, port, src: INTEGER): INTEGER, NEW, EXTENSIBLE;
	(** То же, что UdpSend, с адреса источника src (ответ с того адреса, на который спросили); src = 0 — адрес выбирает ОС.
		Делегат без IP_PKTINFO адрес src не учитывает. *)
	BEGIN
		RETURN h.UdpSend(fd, a, n, ip, port)
	END UdpSendFrom;

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("WinOs")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("LinOs")
	END
END Os.
