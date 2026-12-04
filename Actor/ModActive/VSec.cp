MODULE ActorVSec;
(** Защищённый канал для проводов ActorVNetTcp и RaftVNodeTcp (ADR 0099): провод не знает криптографии, он
	держит у соединения Link и отдаёт ему сокет. Реализация — ActorVTls (TLS 1.3 со взаимной проверкой
	сертификатов). Провод без Secure работает, как раньше, — открытым TCP.

	Link — одно соединение: открытый текст провода шифруется Write и уходит в сокет Flush; принятое из сокета
	расшифровывает Recv. Рукопожатие идёт само внутри Recv и Flush; Ready — оно завершено и вторая сторона
	проверена (Peer — её имя из сертификата). Link выделяется при открытии соединения; Write, Flush и Recv
	в рабочем режиме не выделяют. *)

	TYPE
		Link* = POINTER TO ABSTRACT RECORD END;

		(** Настройка: из неё провод берёт Link каждого нового соединения. *)
		Config* = POINTER TO ABSTRACT RECORD END;

	PROCEDURE (l: Link) Ready* (): BOOLEAN, NEW, ABSTRACT;
	(** Пост: рукопожатие завершено, вторая сторона проверена; Write принимает данные. *)

	PROCEDURE (l: Link) Failed* (): BOOLEAN, NEW, ABSTRACT;
	(** Пост: канал непригоден (рукопожатие или проверка не прошли, испорченная запись, срок рукопожатия вышел);
		соединение закрыть. *)

	PROCEDURE (l: Link) Peer* (OUT name: ARRAY OF CHAR), NEW, ABSTRACT;
	(** Пост: имя второй стороны из её сертификата; "" — до Ready. *)

	PROCEDURE (l: Link) Write* (IN b: ARRAY OF BYTE; at, len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Открытый текст b[at .. at+len-1] на отправку. Пост: FALSE — не Ready или очередь полна, ничего не взято. *)

	PROCEDURE (l: Link) Pending* (): INTEGER, NEW, ABSTRACT;
	(** Пост: шифрованных байтов ждёт сокета. *)

	PROCEDURE (l: Link) Flush* (fd: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Отдать сокету fd ждущие байты без ожидания. Пост: -2 — ошибка сокета или Failed; иначе байтов осталось. *)

	PROCEDURE (l: Link) Recv* (fd: INTEGER; VAR b: ARRAY OF BYTE; at, cap: INTEGER): INTEGER, NEW, ABSTRACT;
	(** Прочесть сокет fd (без ожидания), продвинуть рукопожатие, отдать открытый текст в b[at ..], не больше cap.
		Пост: > 0 — байтов открытого текста; -1 — пока нечего; 0 — вторая сторона закрыла; -2 — ошибка или Failed. *)

	PROCEDURE (l: Link) Buffered* (): BOOLEAN, NEW, ABSTRACT;
	(** Пост: Recv отдаст данные и без новых байтов сокета (провод зовёт его, не дожидаясь сокета). *)

	PROCEDURE (c: Config) Client* (IN expect: ARRAY OF CHAR): Link, NEW, ABSTRACT;
	(** Канал исходящего соединения к узлу expect: его сертификат обязан нести это имя. *)

	PROCEDURE (c: Config) Server* (): Link, NEW, ABSTRACT;
	(** Канал принятого соединения: имя второй стороны — из её сертификата (Peer). *)

END ActorVSec.
