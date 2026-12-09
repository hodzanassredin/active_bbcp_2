MODULE WebServer;
(** HTTP/1.1-сервер: соединение — запись-автомат без своего стека.

	Потоки не нужны: соединение — запись Conn (она же Poller.Waiter), её будит
	главный цикл, когда сокет готов. Простаивающее соединение держит только эту
	запись и поток CommStreams: буферов нет, они берутся из пула (Work) на время
	запроса и возвращаются, когда запрос кончился и ответ сброшен
	(docs/adr/0076-http-scale-tasks-or-automata.md, замеры — там же).

	Обработчик (Handler.Serve) идёт на главном стеке: быстрый отвечает сразу
	(Reply), долгий откладывает ответ (Defer) и отвечает позже из задачи или актора
	(Reply на отложенном соединении). Потоковый ответ (BeginStream/StreamWrite/
	StreamEnd, SSE) и «апгрейд» (Session: WebSocket) держат соединение открытым.

	Предельные размеры: строка запроса 414, заголовок 431, тело 413, число
	соединений. Тайм-ауты: простой keep-alive (закрыть молча), чтение запроса
	(408), запись (закрыть). Graceful Stop: слушатель закрыт, простаивающие
	соединения закрыты, занятые доделываются.

	Один процесс, одна нить: Server и Conn трогает только главная нить.

	Горячая перезагрузка (ADR 0116). Модуль приложения ставит маршруты в теле (Handle) и снимает в CLOSE
	(Unhandle со своим обработчиком). Handle с тем же префиксом и exact заменяет обработчик на месте (одной записью
	главной нитью между запросами, без окна 404) и помнит прежний (prev): Unhandle нового возвращает прежний (откат),
	Unhandle прежнего только забывает его (прежняя версия выгружается). Сторож выгрузки (Kernel.AddUnloadGuard):
	модуль не выгружается, пока его обработчик ведёт поток (SSE, WebSocket, туннель h2, отложенный ответ), и пока
	его обработчик в таблице маршрутов, а CLOSE уже отработал или его нет (забытый CLOSE). Причина отказа — refused.
	Объект фреймворка, который зовёт код приложения через свой объект (WebWsServer.Endpoint и его сессия — Listener
	приложения; WebChain.Handler — звенья и условия приложения), отвечает за него методом Delegates (ADR 0117, 0154):
	сторож считает такой обработчик, сессию или источник тела (Source.Delegates) кодом модуля приложения. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, WebHttp, WebEncoding, WebMultipart,
		Os, Strings, Dialog, Console;

	CONST
		(* состояние соединения *)
		sIdle = 0;		(* ждёт запрос; буферов нет *)
		sHead = 1;		(* идёт заголовок *)
		sBody = 2;		(* идёт тело *)
		sServing = 3;	(* обработчик работает *)
		sDeferred = 4;	(* ответ отложен *)
		sStream = 5;	(* потоковый ответ идёт *)
		sUpgraded = 6;	(* соединение передано сессии (WebSocket) *)
		sClosed = 7;
		sLinger = 8;	(* ответ-ошибка отправлен, запись закрыта (FIN): вход читается и выбрасывается до конца или срока *)

		lstNone = 0; lstIdle = 1; lstBusy = 2;

		inInit = 8192; outInit = 16384;
		highWater = 12288;		(* сколько ответа копить до сброса *)
		maxRoutes = 64;
		maxOut = 64 * 1024 * 1024;	(* потолок буфера вывода *)
		batch = 256;			(* принятий за один вызов *)
		streamBuf = 65536;	(* входной буфер потокового тела *)
		lingerMs = 2000;		(* плавное закрытие после ответа-ошибки: срок *)
		lingerMax = 1048576;	(* и сколько входа выбросить *)

		allMethods* = {0..7};

		(** порчи — только для тестов (mutations) *)
		mutRouteAppend* = 0;	(** Handle с тем же префиксом добавляет маршрут, а не заменяет: отвечает прежний *)
		mutNoGuard* = 1;		(** сторож выгрузки молчит: модуль с маршрутом выгружается *)
		mutNoDelegate* = 2;	(** сторож не спрашивает Delegates: Listener приложения на Endpoint фреймворка не держит модуль *)
		mutNoVary* = 4;		(** сжимаемый тип отдаётся без Vary: Accept-Encoding *)
		mutIgnoreQ* = 5;		(** вес q=0 в Accept-Encoding не учитывается: «gzip;q=0» всё равно получает gzip *)
		mutKeepLarger* = 6;	(** сжатое берётся, даже если оно не короче исходного *)
		mutReqNoLimit* = 22;	(** тело запроса распаковывается без предела maxBody (SetRequestDecoding): «бомба» проходит *)
		mutNoLinger* = 7;	(** после ответа-ошибки соединение закрывается сразу, без плавного закрытия *)
		mutEarlyAny* = 3;	(** политика ранних данных не действует: небезопасный метод из 0-RTT обслуживается *)
		mutShortKeep* = 8;	(** источник кончился раньше Content-Length, а соединение остаётся живым: клиент ждёт недостающее *)
		mutTlsAbrupt* = 9;	(** после ответа-ошибки под TLS — закрытие сразу (без close_notify и дочитывания): RST стирает ответ *)
		mutNoTrailerChunk* = 10;	(** заключительные поля потокового тела не доходят до Chunk (нет пустого последнего вызова) *)
		mutNoAltSvc* = 11;	(** ответ HTTP/1.1 и HTTP/2 без Alt-Svc, хотя h3 поднят *)
		mutAltOnH3* = 12;	(** Alt-Svc и в ответе HTTP/3 (NoAltSvc виртуального соединения не действует) *)
		mutAltKeep* = 13;	(** AdvertiseH3(0) не снимает Alt-Svc: после остановки h3 клиентов зовут на мёртвый порт *)
		mutNoAltFrame* = 14;	(** HTTP/2 не шлёт кадр ALTSVC (WebH2) *)
		mutNoTicketSettings* = 15;	(** SetTicketKeys не доходит до обёртки (TLS): настройка тикетов теряется *)
		mutNoParams* = 16;	(** NewServer не читает параметры запуска --WEB_… *)
		mutNoCheck* = 17;	(** команда настройки не проверяет значения: неверное доходит до сервера *)
		mutCmdLost* = 18;	(** команда настройки не доходит до главного сервера *)
		mutConnectOpen* = 19;	(** CONNECT без SetConnect не получает 501, а идёт по маршрутам (запасной обработчик) *)
		mutNoHalfClose* = 20;	(** конец входа туннеля CONNECT закрывает соединение целиком: обратная сторона обрывается *)
		mutNoEndStream* = 21;	(** CloseWrite туннеля по h2 не шлёт END_STREAM (WebH2): клиент не видит конца ответной стороны *)

	TYPE
		Buf = POINTER TO ARRAY OF BYTE;

		Handler* = POINTER TO ABSTRACT RECORD END;

		(** Сессия соединения после BeginStream или Upgrade: данные от клиента и закрытие. *)
		Session* = POINTER TO ABSTRACT RECORD END;

		StreamWrap* = POINTER TO ABSTRACT RECORD END;	(* оборачивает принятый сокет (TLS): точка расширения *)

		(** Переход соединения на HTTP/2, когда ALPN согласовал h2 (StreamWrap.IsH2): Start зовёт c.Upgrade. *)
		H2Starter* = POINTER TO ABSTRACT RECORD END;

		(** Источник тела: сервер берёт куски по мере того, как сокет принимает. *)
		Source* = POINTER TO ABSTRACT RECORD END;

		(** Поток виртуального соединения, умеющий полузакрытие (поток HTTP/2, WebH2): туннель CONNECT узнаёт через него конец
			входа и закрывает свою сторону (ADR 0184). *)
		HalfStream* = POINTER TO ABSTRACT RECORD (CommStreams.Stream) END;

		LogHook* = PROCEDURE (IN line: ARRAY OF CHAR);

		Work* = POINTER TO RECORD
			next: Work;
			in-, out: Buf;
			inBeg, inEnd: INTEGER;
			outLen, outSent: INTEGER;
			req-: WebHttp.Request;
			body: WebHttp.Body;
			mp*: WebMultipart.Parser;	(* разбор multipart потокового тела (WebUpload) *)
			bodyBeg-, bodyLen-: INTEGER;
			bodyOut: INTEGER;
			extra: ARRAY 1024 OF BYTE;	(* дополнительные заголовки ответа *)
			extraLen: INTEGER;
			trail: ARRAY 512 OF BYTE;	(* заключительные поля потокового ответа (AddTrailer) *)
			trailLen: INTEGER
		END;

		Conn* = POINTER TO RECORD (Poller.Waiter)
			srv-: Server;
			s: CommStreams.Stream;
			fd: INTEGER;
			state: INTEGER;
			w-: Work;
			prev, next: Conn;
			list: INTEGER;
			deadline: LONGINT;
			closeAfter: BOOLEAN;
			linger: BOOLEAN;		(* после ответа-ошибки — плавное закрытие (Linger), а не сразу *)
			drained: INTEGER;		(* байт выброшено в sLinger *)
			replied: BOOLEAN;
			decoded-: BOOLEAN;	(** тело запроса пришло сжатым (Content-Encoding) и распаковано сервером (SetRequestDecoding) *)
			inHandler: BOOLEAN;
			virt: BOOLEAN;			(* поток HTTP/2: сокета нет, запрос и ответ идут через CommStreams.Stream сессии *)
			alpnDone: BOOLEAN;		(* протокол по ALPN уже проверен *)
			early: BOOLEAN;			(* в разбираемом сейчас есть байты ранних данных TLS 1.3 (их можно переиграть) *)
			chunked: BOOLEAN;		(* потоковый ответ с кусками *)
			streaming: BOOLEAN;	(* тело запроса отдаётся обработчику кусками (Handler.BodyLimit > 0), не копится *)
			src: Source;
			srcLeft: LONGINT;		(* сколько ещё взять из src; -1 — до eof *)
			session: Session;
			status, sent: INTEGER;	(* для журнала *)
			requests-: INTEGER;
			user*: INTEGER;			(* для сессий: произвольное число *)
			rtr: Buf; rtrLen: INTEGER;	(* заключительные поля запроса HTTP/2: строки «имя: значение» с CRLF *)
			hh: Handler;			(* обработчик маршрута текущего запроса (сторож выгрузки) *)
			hprev, hnext: Conn;		(* список запросов с обработчиком (Server.held) *)
			held: BOOLEAN;
			noAlt: BOOLEAN;		(* ответ без Alt-Svc: виртуальное соединение HTTP/3 (NoAltSvc) *)
			(* туннель CONNECT (Tunnel, ADR 0184): полузакрытие в обе стороны *)
			half: BOOLEAN;			(* соединение — туннель: конец входа — Session.Eof, а не закрытие *)
			rdEof: BOOLEAN;		(* вход кончился (FIN, END_STREAM), Eof уже позван *)
			rdHold: BOOLEAN;		(* HoldInput: вход не читается и сессии не отдаётся *)
			wrEnd: BOOLEAN;		(* CloseWrite позван: после вывода закрыть свою сторону *)
			wrDone: BOOLEAN		(* своя сторона закрыта (FIN, close_notify, END_STREAM) *)
		END;

		Route = RECORD
			prefix: ARRAY 64 OF SHORTCHAR;
			plen: INTEGER;
			methods: SET;
			exact: BOOLEAN;
			h: Handler;
			prev: Handler	(* заменённый Handle обработчик: Unhandle(h) возвращает его *)
		END;

		LWaiter = POINTER TO RECORD (Poller.Waiter)
			srv: Server
		END;

		Server* = POINTER TO RECORD
			l: CommStreams.Listener;
			lw: LWaiter;
			wrap: StreamWrap;
			tkSet-, tkOn-: BOOLEAN;	(* SetTicketKeys вызван; тикеты без хранения *)
			tkRot-: LONGINT;		(* период ротации ключа тикетов, с; 0 — без ротации *)
			h2: H2Starter;
			h2cUp-, h2cPrior-: BOOLEAN;	(* h2c без TLS: по Upgrade и по приглашению клиента *)
			earlyUnsafe-: BOOLEAN;	(* запросы небезопасными методами из ранних данных обслуживаются; по умолчанию — 425 *)
			lfd: INTEGER;
			conns-: INTEGER;
			maxConns-, maxLine-: INTEGER;
			maxHeader-, maxBody-: INTEGER;
			idleMs-, ioMs-: LONGINT;
			routes: ARRAY maxRoutes OF Route;
			nroutes: INTEGER;
			fallback: Handler;
			connect: Handler;		(* обработчик обычного CONNECT (SetConnect); NIL — 501 *)
			pool: Work;
			poolN: INTEGER;
			stopping: BOOLEAN;
			listening: BOOLEAN;
			idleHead, idleTail, busyHead, busyTail: Conn;
			now: LONGINT;
			dateSec: LONGINT;
			date: ARRAY 32 OF SHORTCHAR;
			log: LogHook;
			(* счётчики *)
			accepted-, rejected-, requests-, timeouts-, errors-: INTEGER;
			tick: TickAction;
			cmpMin-, cmpLevel-: INTEGER;	(* сжатие ответов: наименьшая длина тела (0 — выключено) и уровень *)
			encOrder: ARRAY WebEncoding.count OF INTEGER;	(* кодирования ответов по предпочтению (SetEncodings) *)
			nEnc: INTEGER;
			reqDecode-: BOOLEAN;	(* распаковывать тела запросов с Content-Encoding (SetRequestDecoding) *)
			held: Conn;		(* соединения, чей запрос обслуживает обработчик маршрута *)
			altOn-: BOOLEAN;	(* Alt-Svc на h3 разрешён (SetAltSvc), по умолчанию да *)
			altMa-: INTEGER;	(* ma Alt-Svc, секунд *)
			h3Port: INTEGER;	(* порт слушателя HTTP/3 (AdvertiseH3), 0 — не поднят *)
			altSvc-: ARRAY 48 OF SHORTCHAR;	(** значение Alt-Svc («h3=":порт"; ma=N»), собрано при настройке; пусто — не выставляется *)
			altLen-: INTEGER;	(** его длина; 0 — Alt-Svc нет *)
			nextSrv: Server	(* список серверов для сторожа выгрузки *)
		END;

		TickAction = POINTER TO RECORD (Services.Action)
			srv: Server
		END;

	VAR
		scratch: ARRAY 16384 OF BYTE;	(* чтение сокета во временный буфер не нужно: читаем в in *)
		h2pref: ARRAY 32 OF SHORTCHAR;	(* приглашение клиента HTTP/2, 24 байта *)
		mutations*: SET;	(** порчи для тестов *)
		cfgError-: ARRAY 160 OF CHAR;	(** ошибка последней команды настройки или параметров запуска; "" — нет *)
		refused-: ARRAY 64 OF SHORTCHAR;	(** маршрут, из-за которого сторож отказал в выгрузке последним *)
		servers: Server;	(* все серверы (сторож выгрузки) *)
		mainSrv: Server;	(* сервер приложения (SetMain) *)
		codec: WebEncoding.Codec;	(* упаковщик ответов и распаковщик тел запросов: один на главную нить *)

	(* --- абстрактные методы ---------------------------------------------------- *)

	PROCEDURE (h: Handler) Serve* (c: Conn), NEW, ABSTRACT;
	(** Запрос разобран; тело (если есть) целиком в c.w.in[c.w.bodyBeg, bodyBeg+bodyLen).
		Ответить: c.Reply, либо c.Defer и ответить позже. *)

	PROCEDURE (h: Handler) BodyLimit* (c: Conn): INTEGER, NEW, EXTENSIBLE;
	(** Вызывается, когда заголовок запроса разобран, до тела. 0 (по умолчанию) — тело копится в буфере соединения
		до предела сервера (maxBody) и приходит в Serve целиком. Больше 0 — тело потоковое: пределом служит это число
		(413 при превышении, по Content-Length — сразу), принятые байты отдаются в Chunk по мере прихода и в буфере не
		копятся, Serve зовётся после последнего куска с пустым телом (c.Streamed). HTTP/2 отдаёт тело так же: поток запроса
		идёт в Chunk по мере прихода DATA (ADR 0133), у h2c по Upgrade — тело HTTP/1.1 до приглашения (ADR 0144); Serve всё
		равно обязан понимать оба вида. Вызов не должен иметь побочных эффектов, кроме подготовки разбора тела в c.w:
		HTTP/2 спрашивает предел заранее (Server.BodyLimitFor), и потом ещё раз — на самом соединении. ADR 0126. *)
	BEGIN
		RETURN 0
	END BodyLimit;

	PROCEDURE (h: Handler) Chunk* (c: Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER), NEW, EXTENSIBLE;
	(** Очередной кусок потокового тела x[beg, end); срез живёт до возврата. Отказать — c.Abort(статус).
		Пришли заключительные поля (HTTP/1.1 — после нулевого куска chunked, HTTP/2 — заключительный HEADERS) — ещё один,
		последний вызов с пустым срезом (beg = end), поля читаются через c.RequestTrailer; без полей этого вызова нет.
		ADR 0133, 0168. *)
	BEGIN
	END Chunk;

	PROCEDURE (h: Handler) Delegates* (mod: Kernel.Module): BOOLEAN, NEW, EXTENSIBLE;
	(** Обработчик зовёт код модуля mod через свой объект (слушатель, обратный вызов): сторож выгрузки держит mod, пока
		обработчик в таблице или ведёт соединение (ADR 0117). По умолчанию — нет; тип самого обработчика сторож видит сам. *)
	BEGIN
		RETURN FALSE
	END Delegates;

	PROCEDURE (s: Session) Delegates* (mod: Kernel.Module): BOOLEAN, NEW, EXTENSIBLE;
	(** То же для сессии соединения (Upgrade, поток). *)
	BEGIN
		RETURN FALSE
	END Delegates;

	PROCEDURE (w: StreamWrap) IsH2* (s: CommStreams.Stream): BOOLEAN, NEW, EXTENSIBLE;
	(** ALPN этого соединения согласовал h2 (s — поток, созданный Wrap). По умолчанию — нет. *)
	BEGIN
		RETURN FALSE
	END IsH2;

	PROCEDURE (w: StreamWrap) CloseNotify* (s: CommStreams.Stream): BOOLEAN, NEW, EXTENSIBLE;
	(** Плавное закрытие после ответа-ошибки: закрыть запись сеанса (TLS — close_notify) и вывести её в сокет. TRUE — всё
		ушло; FALSE — сокет занят, сервер позовёт снова (повтор только доводит вывод). По умолчанию — нечего слать. *)
	BEGIN
		RETURN TRUE
	END CloseNotify;

	PROCEDURE (w: StreamWrap) Tickets* (stateless: BOOLEAN; rotationSec: LONGINT), NEW, EMPTY;
	(** Настройка тикетов возобновления от Server.SetTicketKeys (TLS: WebTls). Без TLS — ничего. *)

	PROCEDURE (w: StreamWrap) RotateTicketKey*, NEW, EMPTY;
	(** Ручная ротация ключа тикетов от Server.RotateTicketKey. Без TLS — ничего. *)

	PROCEDURE (w: StreamWrap) Early* (s: CommStreams.Stream): BOOLEAN, NEW, EXTENSIBLE;
	(** Байты, возвращённые последним чтением s, пришли как ранние данные TLS 1.3 (0-RTT): их может переиграть злоумышленник
		(RFC 8470). По умолчанию — нет. *)
	BEGIN
		RETURN FALSE
	END Early;

	PROCEDURE (h: H2Starter) Start* (c: Conn), NEW, ABSTRACT;
	(** Соединение c согласовало h2: взять его под HTTP/2 (c.Upgrade(сессия)); байты клиента, уже принятые, пойдут сессии. *)

	PROCEDURE (h: H2Starter) Upgrade* (c: Conn): BOOLEAN, NEW, EXTENSIBLE;
	(** h2c по Upgrade (RFC 7540, 3.2): запрос c целиком разобран и несёт «Upgrade: h2c» и «HTTP2-Settings». TRUE — ответ 101
		записан, запрос стал потоком 1 и соединение отдано HTTP/2; FALSE — запрос идёт обработчику как обычный HTTP/1.1. *)
	BEGIN
		RETURN FALSE
	END Upgrade;

	PROCEDURE (h: H2Starter) UpgradeStream* (c: Conn): BOOLEAN, NEW, EXTENSIBLE;
	(** h2c по Upgrade с телом потоком (ADR 0144): голова запроса c разобрана, обработчик маршрута принимает тело потоком
		(BodyLimit > 0), тело ещё не принято. TRUE — соединение отдано HTTP/2, запрос стал потоком 1, байты тела HTTP/1.1, которые
		клиент шлёт до приглашения HTTP/2, сессия передаёт обработчику по мере прихода, а ответ 101 уходит с началом ответа потока 1;
		FALSE — запрос идёт как обычный HTTP/1.1. *)
	BEGIN
		RETURN FALSE
	END UpgradeStream;

	PROCEDURE (h: H2Starter) Drain* , NEW, EXTENSIBLE;
	(** Server.Stop: сообщить каждому соединению HTTP/2 о закрытии (GOAWAY), не обрывая начатые потоки. *)
	BEGIN
	END Drain;

	PROCEDURE (s: Session) Data* (c: Conn; IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW, EMPTY;
	PROCEDURE (s: Session) Closed* (c: Conn), NEW, EMPTY;

	PROCEDURE^ (c: Conn) CloseWrite*, NEW;

	PROCEDURE (s: Session) Eof* (c: Conn), NEW, EXTENSIBLE;
	(** Туннель (Conn.Tunnel): клиент больше не шлёт (FIN у HTTP/1.1, END_STREAM у HTTP/2), всё принятое уже отдано в Data;
		писать клиенту ещё можно. По умолчанию — закрыть и свою сторону (CloseWrite). Другие сессии Eof не получают: конец
		входа у них — закрытие (Closed). *)
	BEGIN
		c.CloseWrite
	END Eof;

	PROCEDURE (s: HalfStream) InputDone* (): BOOLEAN, NEW, ABSTRACT;
	(** Собеседник закончил свою сторону, и всё принятое прочитано. *)

	PROCEDURE (s: HalfStream) EndOutput* , NEW, ABSTRACT;
	(** Своя сторона кончилась: весь вывод уже записан (WriteBytes), больше записей не будет. *)
	PROCEDURE (s: Session) Flushed* (c: Conn), NEW, EMPTY;
	(** Весь накопленный вывод ушёл в сокет (после Upgrade): сессия может писать дальше. *)

	PROCEDURE (s: Source) Fill* (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER;
			OUT eof: BOOLEAN), NEW, ABSTRACT;
	(** Дать не больше max байт в x[beg...]; eof — источник кончился. *)

	PROCEDURE (s: Source) Release* , NEW, EMPTY;
	(** Источник больше не нужен (кончился или соединение закрыто): закрыть файл. *)

	PROCEDURE (s: Source) Delegates* (mod: Kernel.Module): BOOLEAN, NEW, EXTENSIBLE;
	(** Источник зовёт код модуля mod через свой объект (обёртка над источником приложения: сжатие, склейка): сторож
		выгрузки держит mod, пока тело идёт (ADR 0154). По умолчанию — нет; тип самого источника сторож видит сам. *)
	BEGIN
		RETURN FALSE
	END Delegates;

	(* --- вспомогательное ---------------------------------------------------------- *)

	PROCEDURE NewBuf (n: INTEGER): Buf;
		VAR b: Buf;
	BEGIN
		NEW(b, n);
		RETURN b
	END NewBuf;

	PROCEDURE (srv: Server) GetWork (): Work, NEW;
		VAR w: Work;
	BEGIN
		IF srv.pool # NIL THEN
			w := srv.pool; srv.pool := w.next; w.next := NIL; DEC(srv.poolN)
		ELSE
			NEW(w); w.in := NewBuf(inInit); w.out := NewBuf(outInit)
		END;
		w.inBeg := 0; w.inEnd := 0; w.outLen := 0; w.outSent := 0; w.extraLen := 0; w.trailLen := 0;
		w.bodyBeg := 0; w.bodyLen := 0; w.bodyOut := 0;
		w.req.Reset;
		RETURN w
	END GetWork;

	PROCEDURE (srv: Server) PutWork (w: Work), NEW;
	BEGIN
		(* большие буферы (выросшие под тело или поток) в пул не возвращаем *)
		IF (LEN(w.in^) = inInit) & (LEN(w.out^) = outInit) & (srv.poolN < 4096) THEN
			w.next := srv.pool; srv.pool := w; INC(srv.poolN)
		END
	END PutWork;

	PROCEDURE (srv: Server) Unlink (c: Conn), NEW;
	BEGIN
		IF c.list = lstIdle THEN
			IF c.prev # NIL THEN c.prev.next := c.next ELSE srv.idleHead := c.next END;
			IF c.next # NIL THEN c.next.prev := c.prev ELSE srv.idleTail := c.prev END
		ELSIF c.list = lstBusy THEN
			IF c.prev # NIL THEN c.prev.next := c.next ELSE srv.busyHead := c.next END;
			IF c.next # NIL THEN c.next.prev := c.prev ELSE srv.busyTail := c.prev END
		END;
		c.prev := NIL; c.next := NIL; c.list := lstNone
	END Unlink;

	PROCEDURE (srv: Server) Hold (c: Conn; h: Handler), NEW;
		(* запрос c обслуживает h: в список held (сторож выгрузки видит потоки и отложенные ответы) *)
	BEGIN
		c.hh := h;
		IF ~c.held THEN
			c.held := TRUE; c.hprev := NIL; c.hnext := srv.held;
			IF srv.held # NIL THEN srv.held.hprev := c END;
			srv.held := c
		END
	END Hold;

	PROCEDURE (srv: Server) Release (c: Conn), NEW;
	BEGIN
		c.hh := NIL;
		IF c.held THEN
			IF c.hprev # NIL THEN c.hprev.hnext := c.hnext ELSE srv.held := c.hnext END;
			IF c.hnext # NIL THEN c.hnext.hprev := c.hprev END;
			c.hprev := NIL; c.hnext := NIL; c.held := FALSE
		END
	END Release;

	PROCEDURE (srv: Server) Touch (c: Conn; list: INTEGER), NEW;
		(* поставить в хвост списка со своим тайм-аутом; списки отсортированы по сроку *)
	BEGIN
		IF c.list # lstNone THEN srv.Unlink(c) END;
		c.list := list;
		IF list = lstIdle THEN
			c.deadline := srv.now + srv.idleMs;
			c.prev := srv.idleTail; c.next := NIL;
			IF srv.idleTail # NIL THEN srv.idleTail.next := c ELSE srv.idleHead := c END;
			srv.idleTail := c
		ELSIF list = lstBusy THEN
			c.deadline := srv.now + srv.ioMs;
			c.prev := srv.busyTail; c.next := NIL;
			IF srv.busyTail # NIL THEN srv.busyTail.next := c ELSE srv.busyHead := c END;
			srv.busyTail := c
		END
	END Touch;

	PROCEDURE (srv: Server) Clock, NEW;
	BEGIN
		srv.now := Kernel.Time();
		IF srv.now DIV 1000 # srv.dateSec THEN
			srv.dateSec := srv.now DIV 1000;
			WebHttp.FormatDate(Os.hook.Time(), srv.date)
		END
	END Clock;


	PROCEDURE (c: Conn) DropSrc, NEW;
		VAR s: Source;
	BEGIN
		s := c.src; c.src := NIL;
		IF s # NIL THEN
			s.Release;
			IF c.state = sIdle THEN c.srv.Release(c) END
		END
	END DropSrc;

	PROCEDURE (c: Conn) Arm (ev: SET), NEW;
		(* ждать готовности сокета; у виртуального соединения (поток HTTP/2) сокета нет — его будит сессия *)
	BEGIN
		IF ~c.virt THEN Poller.Add(c.fd, ev, c) END
	END Arm;

	(* --- закрытие -------------------------------------------------------------------- *)

	PROCEDURE (c: Conn) Close*, NEW;
		(** Закрыть соединение; сессия получает Closed. *)
		VAR ses: Session;
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		IF ~c.virt THEN Poller.Remove(c) END;
		c.srv.Unlink(c); c.srv.Release(c);
		ses := c.session; c.session := NIL;
		c.state := sClosed;
		IF c.s # NIL THEN c.s.Close; c.s := NIL END;
		IF c.w # NIL THEN c.srv.PutWork(c.w); c.w := NIL END;
		c.DropSrc;
		DEC(c.srv.conns);
		IF ses # NIL THEN ses.Closed(c) END
	END Close;

	(* --- запись ответа ---------------------------------------------------------------------- *)

	PROCEDURE^ (c: Conn) Pump*, NEW;

	PROCEDURE (c: Conn) Drain, NEW;
		(* sLinger: прочитать и выбросить пришедшее; конец потока или предел — закрыть. Под обёрткой (TLS) сначала уходит
		   close_notify (c.linger — запись ещё не закрыта), затем FIN; вход читается из сокета мимо сеанса: сеанс закрыт,
		   а шифрованные записи клиента выбрасываются, не расшифровываясь *)
		VAR n: INTEGER; eof: BOOLEAN;
	BEGIN
		IF c.linger THEN
			IF ~c.srv.wrap.CloseNotify(c.s) THEN c.Arm(Poller.Out); RETURN END;
			Os.hook.ShutdownWr(c.fd); c.linger := FALSE
		END;
		eof := FALSE;
		IF c.srv.wrap = NIL THEN
			REPEAT
				c.s.ReadBytes(scratch, 0, LEN(scratch), n);
				IF n > 0 THEN INC(c.drained, n) END
			UNTIL (n <= 0) OR (c.drained > lingerMax);
			eof := ~c.s.IsConnected()
		ELSE
			REPEAT
				n := Os.hook.NetRecv(c.fd, S.ADR(scratch[0]), LEN(scratch));
				IF n > 0 THEN INC(c.drained, n) END
			UNTIL (n <= 0) OR (c.drained > lingerMax);
			eof := n # -1	(* 0 — конец потока, -2 — ошибка; -1 — пока пусто *)
		END;
		IF (c.drained > lingerMax) OR eof THEN c.Close ELSE c.Arm(Poller.In) END
	END Drain;

	PROCEDURE (c: Conn) Linger, NEW;
		(* Плавное закрытие после ответа-ошибки (RFC 9112, 9.6): клиент ещё шлёт тело, и close при непрочитанном входе
		   ответил бы RST — клиент (Windows, wine) теряет уже принятый ответ. Запись закрывается (FIN), вход выбрасывается
		   до конца потока, lingerMax байт или lingerMs. *)
	BEGIN
		IF c.srv.wrap = NIL THEN Os.hook.ShutdownWr(c.fd); c.linger := FALSE END;	(* под TLS FIN — после close_notify (Drain) *)
		c.state := sLinger; c.drained := 0;
		IF c.w # NIL THEN c.srv.PutWork(c.w); c.w := NIL END;
		c.srv.Touch(c, lstBusy);
		IF c.deadline > c.srv.now + lingerMs THEN c.deadline := c.srv.now + lingerMs END;
		c.Drain
	END Linger;

	PROCEDURE (c: Conn) CloseAfter, NEW;
		(* ответ ушёл: закрыть; после ответа-ошибки — плавно (под TLS — close_notify, затем FIN и дочитывание) *)
	BEGIN
		IF c.linger & ~c.virt & (c.fd >= 0) & (c.s # NIL) & ~(mutNoLinger IN mutations)
			& ((c.srv.wrap = NIL) OR ~(mutTlsAbrupt IN mutations)) THEN c.Linger ELSE c.Close END
	END CloseAfter;

	PROCEDURE (c: Conn) Reserve (n: INTEGER): BOOLEAN, NEW;
		(* место в буфере вывода для ещё n байт; FALSE — предел, соединение закрыто *)
		VAR w: Work; nb: Buf; cap, i: INTEGER;
	BEGIN
		w := c.w;
		IF w = NIL THEN w := c.srv.GetWork(); c.w := w END;	(* сессия пишет, пока буферы отданы в пул *)
		IF w.outLen + n <= LEN(w.out^) THEN RETURN TRUE END;
		(* сперва выбросить уже отправленное *)
		IF w.outSent > 0 THEN
			FOR i := 0 TO w.outLen - w.outSent - 1 DO w.out[i] := w.out[w.outSent + i] END;
			DEC(w.outLen, w.outSent); w.outSent := 0;
			IF w.outLen + n <= LEN(w.out^) THEN RETURN TRUE END
		END;
		cap := LEN(w.out^);
		WHILE cap < w.outLen + n DO cap := cap * 2 END;
		IF cap > maxOut THEN c.Close; RETURN FALSE END;
		nb := NewBuf(cap);
		FOR i := 0 TO w.outLen - 1 DO nb[i] := w.out[i] END;
		w.out := nb;
		RETURN TRUE
	END Reserve;

	PROCEDURE (c: Conn) AddHeader* (IN name, value: ARRAY OF SHORTCHAR), NEW;
		(** Дополнительный заголовок ответа; до Reply/BeginStream. *)
		VAR w: Work; ok: BOOLEAN;
	BEGIN
		w := c.w;
		ok := WebHttp.Put(w.extra, w.extraLen, name) & WebHttp.Put(w.extra, w.extraLen, ": ")
			& WebHttp.Put(w.extra, w.extraLen, value) & WebHttp.PutCrlf(w.extra, w.extraLen)
	END AddHeader;

	PROCEDURE (c: Conn) AddTrailer* (IN name, value: ARRAY OF SHORTCHAR), NEW;
		(** Заключительное поле потокового ответа (после BeginStream, до StreamEnd): уйдёт после нулевого куска (HTTP/1.1,
			chunked) или заключительным HEADERS (HTTP/2). У ответа с длиной и у HTTP/1.0 полей нет — вызов ничего не делает. *)
		VAR w: Work; ok: BOOLEAN;
	BEGIN
		IF (c.state # sStream) OR ~c.chunked THEN RETURN END;
		w := c.w;
		ok := WebHttp.Put(w.trail, w.trailLen, name) & WebHttp.Put(w.trail, w.trailLen, ": ")
			& WebHttp.Put(w.trail, w.trailLen, value) & WebHttp.PutCrlf(w.trail, w.trailLen)
	END AddTrailer;

	PROCEDURE (c: Conn) Interim* (status: INTEGER), NEW;
		(** Промежуточный ответ 1xx (100, 102, 103; не 101) до окончательного: строка состояния и поля, добавленные AddHeader,
			потом пустая строка. HTTP/1.0 их не получает. До Reply/BeginStream. *)
		VAR w: Work; ok: BOOLEAN;
	BEGIN
		IF (c.state = sClosed) OR c.replied OR (status < 100) OR (status > 199) OR (status = 101) THEN RETURN END;
		w := c.w;
		IF w.req.minor = 0 THEN w.extraLen := 0; RETURN END;
		IF ~c.Reserve(64 + w.extraLen) THEN RETURN END;
		w := c.w;
		ok := WebHttp.PutStatusLine(w.out^, w.outLen, status);
		IF w.extraLen > 0 THEN ok := WebHttp.PutBytes(w.out^, w.outLen, w.extra, 0, w.extraLen); w.extraLen := 0 END;
		ok := WebHttp.PutCrlf(w.out^, w.outLen);
		IF ~c.inHandler THEN c.Pump END
	END Interim;

	PROCEDURE (c: Conn) PutHead (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR; clen: LONGINT;
			chunked: BOOLEAN), NEW;
		(* заголовок ответа в буфер вывода; clen < 0 — длины нет *)
		VAR w: Work; ok: BOOLEAN; srv: Server;
	BEGIN
		srv := c.srv; w := c.w;
		IF srv.stopping OR w.req.closeConn THEN c.closeAfter := TRUE END;
		ok := WebHttp.PutStatusLine(w.out^, w.outLen, status)
			& WebHttp.Put(w.out^, w.outLen, "Server: abb") & WebHttp.PutCrlf(w.out^, w.outLen)
			& WebHttp.Put(w.out^, w.outLen, "Date: ") & WebHttp.Put(w.out^, w.outLen, srv.date)
			& WebHttp.PutCrlf(w.out^, w.outLen);
		IF ctype # "" THEN
			ok := WebHttp.Put(w.out^, w.outLen, "Content-Type: ") & WebHttp.Put(w.out^, w.outLen, ctype)
				& WebHttp.PutCrlf(w.out^, w.outLen)
		END;
		IF chunked THEN
			ok := WebHttp.Put(w.out^, w.outLen, "Transfer-Encoding: chunked") & WebHttp.PutCrlf(w.out^, w.outLen)
		ELSIF clen >= 0 THEN
			ok := WebHttp.Put(w.out^, w.outLen, "Content-Length: ") & WebHttp.PutInt(w.out^, w.outLen, SHORT(clen))
				& WebHttp.PutCrlf(w.out^, w.outLen)
		END;
		IF c.closeAfter THEN
			ok := WebHttp.Put(w.out^, w.outLen, "Connection: close") & WebHttp.PutCrlf(w.out^, w.outLen)
		ELSIF w.req.minor = 0 THEN
			ok := WebHttp.Put(w.out^, w.outLen, "Connection: keep-alive") & WebHttp.PutCrlf(w.out^, w.outLen)
		END;
		IF (srv.altLen > 0) & (~c.noAlt OR (mutAltOnH3 IN mutations)) & ~(mutNoAltSvc IN mutations) THEN
			(* строка собрана при настройке (AdvertiseH3): здесь только копия байтов *)
			ok := WebHttp.Put(w.out^, w.outLen, "Alt-Svc: ") & WebHttp.Put(w.out^, w.outLen, srv.altSvc)
				& WebHttp.PutCrlf(w.out^, w.outLen)
		END;
		IF w.extraLen > 0 THEN
			ok := WebHttp.PutBytes(w.out^, w.outLen, w.extra, 0, w.extraLen); w.extraLen := 0
		END;
		ok := WebHttp.PutCrlf(w.out^, w.outLen);
		c.status := status
	END PutHead;

	PROCEDURE (c: Conn) Finish, NEW;
		(* запрос обслужен: журнал, счётчики, следующий запрос *)
		VAR srv: Server; line: ARRAY 512 OF CHAR; num: ARRAY 12 OF CHAR; i, n: INTEGER; r: CommStreams.Adr; w: Work;
	BEGIN
		srv := c.srv; w := c.w;
		INC(srv.requests); INC(c.requests);
		IF srv.log # NIL THEN
			line := "";
			r := c.s.RemoteAdr();
			IF r # NIL THEN line := r$ END;
			line := line + " ";
			n := 0; WHILE line[n] # 0X DO INC(n) END;
			FOR i := 0 TO w.req.uriLen - 1 DO
				IF (n < LEN(line) - 40) THEN line[n] := CHR(w.in[w.req.uriBeg + i] MOD 256); INC(n) END
			END;
			line[n] := 0X;
			line := line + " ";
			Strings.IntToString(c.status, num);
			line := line + num;
			srv.log(line)
		END;
		IF w.req.closeConn OR srv.stopping THEN c.closeAfter := TRUE END;
		c.replied := FALSE; c.state := sIdle; c.streaming := FALSE;
		IF (w.inBeg = w.inEnd) & (c.session = NIL) THEN c.early := FALSE END;
		IF c.src = NIL THEN srv.Release(c) END;	(* тело из источника ещё идёт — код источника держит модуль *)
		w.extraLen := 0
	END Finish;

	PROCEDURE Contains (IN s, sub: ARRAY OF SHORTCHAR): BOOLEAN;
		(* sub (строчные) есть в s без учёта регистра ASCII *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO
			j := 0;
			WHILE (sub[j] # 0X) & (s[i + j] # 0X) & (WebHttp.Low(ORD(s[i + j])) = ORD(sub[j])) DO INC(j) END;
			IF sub[j] = 0X THEN RETURN TRUE END;
			INC(i)
		END;
		RETURN FALSE
	END Contains;

	PROCEDURE Compressible* (IN ctype: ARRAY OF SHORTCHAR): BOOLEAN;
		(** Тип содержимого, который имеет смысл сжимать: текст, JSON, XML, JavaScript (в том числе SVG). *)
	BEGIN
		RETURN (ctype[0] # 0X) & (Contains(ctype, "text/") OR Contains(ctype, "json") OR Contains(ctype, "xml")
			OR Contains(ctype, "javascript") OR Contains(ctype, "ecmascript"))
	END Compressible;

	PROCEDURE ExtraHas (IN b: ARRAY OF BYTE; len: INTEGER; IN name: ARRAY OF SHORTCHAR): BOOLEAN;
		(* среди строк «Имя: значение» CRLF есть поле с этим именем *)
		VAR i, c: INTEGER;
	BEGIN
		i := 0;
		WHILE i < len DO
			c := i; WHILE (c < len) & (b[c] # 58) & (b[c] # 10) DO INC(c) END;
			IF (c < len) & (b[c] = 58) & WebHttp.NameIs(b, i, c - i, name) THEN RETURN TRUE END;
			WHILE (i < len) & (b[i] # 10) DO INC(i) END;
			INC(i)
		END;
		RETURN FALSE
	END ExtraHas;

	PROCEDURE (c: Conn) PickEncoding (status, len: INTEGER; IN ctype: ARRAY OF SHORTCHAR): INTEGER, NEW;
		(* кодирование ответа по Accept-Encoding запроса (WebEncoding.none — без): наибольший вес больше 0, при равных —
		   порядок сервера (SetEncodings; по умолчанию gzip, br, zstd, deflate) *)
		VAR w: Work; b, n, qa, q, best, bq, i, e: INTEGER; name: ARRAY 16 OF SHORTCHAR;
	BEGIN
		w := c.w;
		IF (status < 200) OR (status = 204) OR (status = 205) OR (status = 206) OR (status = 304) THEN RETURN WebEncoding.none END;
		IF len < c.srv.cmpMin THEN RETURN WebEncoding.none END;
		IF ExtraHas(w.extra, w.extraLen, "content-encoding") OR ExtraHas(w.extra, w.extraLen, "content-range") THEN RETURN WebEncoding.none END;
		IF ~w.req.Header(w.in^, "accept-encoding", b, n) THEN RETURN WebEncoding.none END;
		qa := WebHttp.QValue(w.in^, b, n, "*");
		best := WebEncoding.none; bq := 0;
		FOR i := 0 TO c.srv.nEnc - 1 DO
			e := c.srv.encOrder[i]; WebEncoding.Name(e, name);
			q := WebHttp.QValue(w.in^, b, n, name);
			IF (q < 0) & (e = WebEncoding.gzip) THEN q := WebHttp.QValue(w.in^, b, n, "x-gzip") END;
			IF q < 0 THEN q := qa END;
			IF (q = 0) & (mutIgnoreQ IN mutations) THEN q := 1000 END;
			IF q > bq THEN best := e; bq := q END
		END;
		RETURN best
	END PickEncoding;

	PROCEDURE (c: Conn) ReplyAt* (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR;
			IN body: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Ответить целиком телом body[beg, beg+len). На HEAD тело не пишется, длина остаётся. Можно звать позже
			(после Defer), не из обработчика. Если включено сжатие (Server.SetCompression), тело сжимаемого типа
			идёт в gzip, br, zstd или deflate по Accept-Encoding запроса; в ответе — Content-Encoding и Vary. *)
		VAR w: Work; enc, clen: INTEGER; name: ARRAY 16 OF SHORTCHAR;
	BEGIN
		IF (c.state = sClosed) OR c.replied THEN RETURN END;
		clen := len; enc := 0;
		IF (c.srv.cmpMin > 0) & Compressible(ctype) THEN
			IF ~(mutNoVary IN mutations) THEN c.AddHeader("Vary", "Accept-Encoding") END;
			enc := c.PickEncoding(status, len, ctype);
			IF enc > 0 THEN
				IF codec = NIL THEN codec := WebEncoding.NewCodec() END;
				codec.Encode(enc, c.srv.cmpLevel, body, beg, len);
				IF (codec.outLen < len) OR (mutKeepLarger IN mutations) THEN
					clen := codec.outLen;
					WebEncoding.Name(enc, name); c.AddHeader("Content-Encoding", name)
				ELSE enc := 0 END
			END
		END;
		w := c.w;
		IF ~c.Reserve(512 + w.extraLen + clen) THEN RETURN END;
		w := c.w;
		c.PutHead(status, ctype, clen, FALSE);
		IF (w.req.method # WebHttp.mHead) & (clen > 0) THEN
			IF enc > 0 THEN
				IF WebHttp.PutBytes(w.out^, w.outLen, codec.out^, 0, clen) THEN END
			ELSIF WebHttp.PutBytes(w.out^, w.outLen, body, beg, len) THEN END
		END;
		c.sent := clen;
		c.replied := TRUE;
		IF ~c.inHandler THEN c.Finish; c.Pump END
	END ReplyAt;

	PROCEDURE (c: Conn) Reply* (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR;
			IN body: ARRAY OF BYTE; len: INTEGER), NEW;
	BEGIN
		c.ReplyAt(status, ctype, body, 0, len)
	END Reply;

	PROCEDURE (c: Conn) ReplyStr* (status: INTEGER; IN ctype, text: ARRAY OF SHORTCHAR), NEW;
		VAR b: Buf; n, i: INTEGER;
	BEGIN
		n := 0; WHILE text[n] # 0X DO INC(n) END;
		NEW(b, n + 1);
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, ORD(text[i])) END;
		c.Reply(status, ctype, b^, n)
	END ReplyStr;

	PROCEDURE (c: Conn) Defer*, NEW;
		(** Ответ будет позже: обработчик возвращается, соединение ждёт Reply. *)
	BEGIN
		IF ~c.replied THEN c.state := sDeferred END
	END Defer;

	PROCEDURE (c: Conn) ReplySource* (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR; len: LONGINT;
			src: Source), NEW;
		(** Ответить телом из источника: len байт (Content-Length известен). *)
		VAR w: Work;
	BEGIN
		IF (c.state = sClosed) OR c.replied THEN RETURN END;
		w := c.w;
		IF ~c.Reserve(512 + w.extraLen) THEN RETURN END;
		c.PutHead(status, ctype, len, FALSE);
		IF w.req.method # WebHttp.mHead THEN c.src := src; c.srcLeft := len END;
		c.sent := SHORT(len);
		c.replied := TRUE;
		IF ~c.inHandler THEN c.Finish; c.Pump END
	END ReplySource;

	PROCEDURE (c: Conn) BeginStream* (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR; ses: Session), NEW;
		(** Начать потоковый ответ без длины (HTTP/1.1 — chunked; 1.0 — до закрытия).
			Данные — StreamWrite, конец — StreamEnd. ses (может быть NIL) узнает о закрытии. *)
		VAR w: Work;
	BEGIN
		IF (c.state = sClosed) OR c.replied THEN RETURN END;
		w := c.w;
		IF ~c.Reserve(512 + w.extraLen) THEN RETURN END;
		c.chunked := w.req.minor = 1;
		IF ~c.chunked THEN c.closeAfter := TRUE END;
		c.PutHead(status, ctype, -1, c.chunked);
		c.session := ses;
		c.replied := TRUE;
		c.state := sStream;
		c.srv.Unlink(c);	(* потоки живут без тайм-аута простоя *)
		IF ~c.inHandler THEN c.Pump END
	END BeginStream;

	PROCEDURE (c: Conn) StreamWrite* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR w: Work;
	BEGIN
		IF (c.state # sStream) OR (len <= 0) THEN RETURN END;
		IF ~c.Reserve(len + 16) THEN RETURN END;
		w := c.w;
		IF c.chunked THEN
			IF WebHttp.PutHex(w.out^, w.outLen, len) & WebHttp.PutCrlf(w.out^, w.outLen) THEN END
		END;
		IF WebHttp.PutBytes(w.out^, w.outLen, x, beg, len) THEN END;
		IF c.chunked THEN IF WebHttp.PutCrlf(w.out^, w.outLen) THEN END END;
		IF ~c.inHandler THEN c.Pump END
	END StreamWrite;

	PROCEDURE (c: Conn) StreamEnd*, NEW;
		(** Конец потока: нулевой кусок; соединение — к следующему запросу (или закрыть). *)
	BEGIN
		IF c.state # sStream THEN RETURN END;
		IF c.chunked THEN
			IF c.Reserve(8 + c.w.trailLen) THEN
				IF WebHttp.Put(c.w.out^, c.w.outLen, "0") & WebHttp.PutCrlf(c.w.out^, c.w.outLen) THEN END;
				IF c.w.trailLen > 0 THEN
					IF WebHttp.PutBytes(c.w.out^, c.w.outLen, c.w.trail, 0, c.w.trailLen) THEN END;
					c.w.trailLen := 0
				END;
				IF WebHttp.PutCrlf(c.w.out^, c.w.outLen) THEN END
			END
		END;
		IF c.state = sClosed THEN RETURN END;
		c.session := NIL;
		c.Finish;
		IF ~c.inHandler THEN c.Pump END
	END StreamEnd;

	PROCEDURE (c: Conn) Upgrade* (ses: Session), NEW;
		(** После 101: сырые байты клиента идут сессии (Data). Ответ 101 пишет вызывающий
			через Reply-подобный PutRaw. *)
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		c.session := ses; c.state := sUpgraded; c.replied := TRUE;
		c.srv.Unlink(c);
		(* остаток входного буфера — уже данные протокола *)
		IF ~c.inHandler THEN c.Pump END
	END Upgrade;

	PROCEDURE^ (c: Conn) CloseAfterFlush*, NEW;

	PROCEDURE (c: Conn) EndOutput (): BOOLEAN, NEW;
		(* туннель: вывод ушёл, закрыть свою сторону — FIN (под TLS сначала close_notify), у потока HTTP/2 — END_STREAM.
		   FALSE — close_notify ещё не ушёл, ждём сокет *)
	BEGIN
		IF c.virt THEN
			IF c.s IS HalfStream THEN c.s(HalfStream).EndOutput END
		ELSE
			IF (c.srv.wrap # NIL) & ~c.srv.wrap.CloseNotify(c.s) THEN c.Arm(Poller.Out); RETURN FALSE END;
			Os.hook.ShutdownWr(c.fd)
		END;
		c.wrDone := TRUE;
		RETURN TRUE
	END EndOutput;

	PROCEDURE (c: Conn) CloseWrite*, NEW;
		(** Туннель (Tunnel): своя сторона кончилась — когда весь вывод уйдёт, клиент получит конец (FIN у HTTP/1.1, END_STREAM
			у HTTP/2); вход идёт дальше. Когда кончатся обе стороны, соединение закрывается само. Не туннель — Close после
			вывода (CloseAfterFlush). *)
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		IF ~c.half THEN c.CloseAfterFlush; RETURN END;
		c.wrEnd := TRUE;
		IF ~c.inHandler THEN c.Pump END
	END CloseWrite;

	PROCEDURE (c: Conn) HoldInput* (on: BOOLEAN), NEW;
		(** Туннель: on — не читать вход и не звать Data (сессии некуда девать байты: собеседник по ту сторону не принимает);
			у HTTP/2 окно потока тогда не возвращается, и клиент останавливается сам. off — читать снова. *)
	BEGIN
		IF (c.state = sClosed) OR (c.rdHold = on) THEN RETURN END;
		c.rdHold := on;
		IF ~on & ~c.inHandler THEN c.Pump END
	END HoldInput;

	PROCEDURE (c: Conn) Tunnel* (ses: Session), NEW;
		(** Принять CONNECT (обработчик SetConnect, из Serve или позже, после Defer): ответ 2xx без тела, дальше соединение —
			туннель в обе стороны: байты клиента — ses.Data, конец входа — ses.Eof, свои байты — PutRaw, конец своей стороны —
			CloseWrite, обрыв — Close (ses.Closed). Срока простоя у туннеля нет: его держит приложение. Пред: запрос — CONNECT,
			ответа ещё не было — 20. *)
		VAR w: Work; ok: BOOLEAN;
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		w := c.w;
		ASSERT((w.req.method = WebHttp.mConnect) & ~c.replied, 20);
		IF ~c.Reserve(64) THEN RETURN END;
		ok := WebHttp.Put(w.out^, w.outLen, "HTTP/1.1 200 Connection Established") & WebHttp.PutCrlf(w.out^, w.outLen)
			& WebHttp.PutCrlf(w.out^, w.outLen);
		c.status := 200;
		c.half := TRUE; c.rdEof := FALSE; c.wrEnd := FALSE; c.wrDone := FALSE; c.rdHold := FALSE;
		c.Upgrade(ses)
	END Tunnel;

	PROCEDURE (c: Conn) Target* (OUT host: ARRAY OF SHORTCHAR; OUT port: INTEGER): BOOLEAN, NEW;
		(** Цель запроса CONNECT в виде «хост:порт» (RFC 9110, 9.3.6; у HTTP/2 — :authority): host — имя или адрес (IPv6 без
			скобок), port — 1..65535. FALSE — запрос не CONNECT или цель не такого вида (нет порта, пусто, лишние знаки). *)
		VAR w: Work; b, e, i, colon, hb, he, k, d: INTEGER;
	BEGIN
		host := ""; port := 0;
		w := c.w;
		IF (w = NIL) OR (w.req.method # WebHttp.mConnect) THEN RETURN FALSE END;
		b := w.req.uriBeg; e := b + w.req.uriLen;
		colon := e - 1;
		WHILE (colon > b) & (w.in[colon] # 58) DO DEC(colon) END;
		IF (colon <= b) OR (colon = e - 1) OR (e - colon - 1 > 5) THEN RETURN FALSE END;
		FOR i := colon + 1 TO e - 1 DO
			d := w.in[i] MOD 256 - 48;
			IF (d < 0) OR (d > 9) THEN RETURN FALSE END;
			port := port * 10 + d
		END;
		IF (port < 1) OR (port > 65535) THEN port := 0; RETURN FALSE END;
		hb := b; he := colon;
		IF w.in[b] = 91 THEN	(* [IPv6] *)
			IF w.in[colon - 1] # 93 THEN port := 0; RETURN FALSE END;
			hb := b + 1; he := colon - 1
		END;
		IF (he <= hb) OR (he - hb >= LEN(host)) THEN port := 0; RETURN FALSE END;
		k := 0;
		FOR i := hb TO he - 1 DO
			d := w.in[i] MOD 256;
			(* имя, IPv4, IPv6 (с «:» только в скобках): ни «@», ни «/», ни управляющих *)
			IF ~((d >= 48) & (d <= 57) OR (d >= 65) & (d <= 90) OR (d >= 97) & (d <= 122) OR (d = 45) OR (d = 46) OR (d = 95)
				OR (d = 58) & (hb > b)) THEN host := ""; port := 0; RETURN FALSE END;
			host[k] := SHORT(CHR(d)); INC(k)
		END;
		host[k] := 0X;
		RETURN TRUE
	END Target;

	PROCEDURE (c: Conn) CloseAfterFlush*, NEW;
		(** Закрыть, когда записан весь накопленный вывод (последний кадр Close и т. п.). *)
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		c.closeAfter := TRUE;
		IF ~c.inHandler THEN c.Pump END
	END CloseAfterFlush;

	PROCEDURE (c: Conn) PutRaw* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Сырые байты в вывод (после Upgrade). После CloseWrite туннеля — отбрасываются. *)
	BEGIN
		IF (c.state = sClosed) OR (len <= 0) OR c.wrEnd THEN RETURN END;
		IF ~c.Reserve(len) THEN RETURN END;
		IF WebHttp.PutBytes(c.w.out^, c.w.outLen, x, beg, len) THEN END;
		IF ~c.inHandler THEN c.Pump END
	END PutRaw;

	PROCEDURE (c: Conn) Batch* (on: BOOLEAN), NEW;
		(** Копить вывод без сброса в сокет (PutRaw, Reply не зовут Pump), пока on: сессия разбирает пачку кадров, а
			сервер сбросит вывод после неё. *)
	BEGIN
		c.inHandler := on
	END Batch;

	PROCEDURE (c: Conn) Idle* (on: BOOLEAN), NEW;
		(** Соединение сессии без дела: on — отсчитывать тайм-аут простоя (по истечении закрыть), off — не закрывать. *)
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		IF on THEN c.srv.Touch(c, lstIdle) ELSE c.srv.Unlink(c) END
	END Idle;

	PROCEDURE (c: Conn) Await*, NEW;
		(** Сессия ждёт ответа собеседника (например, PING-ACK при закрытии): соединение на срок записи/ввода (SetTimeouts,
			ioMs), по истечении закрывается; простой keep-alive его не трогает, Stop не закрывает как простаивающее. *)
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		c.srv.Touch(c, lstBusy)
	END Await;

	PROCEDURE (c: Conn) SetRequestTrailers* (IN b: ARRAY OF BYTE; len: INTEGER), NEW;
		(** HTTP/2: заключительные поля запроса — строки «имя: значение» CRLF в b[0, len); для виртуального соединения,
			до его Pump. Обработчик читает их через RequestTrailer. *)
		VAR i: INTEGER;
	BEGIN
		IF len <= 0 THEN RETURN END;
		NEW(c.rtr, len);
		FOR i := 0 TO len - 1 DO c.rtr[i] := b[i] END;
		c.rtrLen := len
	END SetRequestTrailers;

	PROCEDURE FindTrailer (IN b: ARRAY OF BYTE; len: INTEGER; IN name: ARRAY OF SHORTCHAR; OUT value: ARRAY OF SHORTCHAR): BOOLEAN;
		(* b[0, len) — строки «имя: значение» CRLF: первое поле с этим именем *)
		VAR i, ls, le, colon, vs, k: INTEGER;
	BEGIN
		i := 0;
		WHILE i < len DO
			ls := i;
			WHILE (i < len) & (b[i] # 13) DO INC(i) END;
			le := i; i := i + 2;
			colon := ls;
			WHILE (colon < le) & (b[colon] # 58) DO INC(colon) END;
			IF (colon < le) & WebHttp.NameIs(b, ls, colon - ls, name) THEN
				vs := colon + 1;
				WHILE (vs < le) & ((b[vs] = 32) OR (b[vs] = 9)) DO INC(vs) END;
				k := 0;
				WHILE (vs < le) & (k < LEN(value) - 1) DO value[k] := SHORT(CHR(b[vs] MOD 256)); INC(k); INC(vs) END;
				value[k] := 0X;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END FindTrailer;

	PROCEDURE (c: Conn) RequestTrailer* (IN name: ARRAY OF SHORTCHAR; OUT value: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** Значение заключительного поля запроса (имя без учёта регистра; при повторе — первое; значение обрезается по LEN).
			Поля идут после тела: у HTTP/1.1 — после нулевого куска chunked (обработчик видит их в Serve, когда тело
			принято целиком или отдано потоком, а при потоковом теле — и в последнем пустом Chunk), у HTTP/2 — заключительный HEADERS. Поля, которым нельзя быть заключительными
			(длина, адрес, учётные данные, условия, управление кэшем и запросом: RFC 9110, 6.5.1), отброшены. FALSE — поля нет. *)
	BEGIN
		value := "";
		IF (c.rtr # NIL) & FindTrailer(c.rtr^, c.rtrLen, name, value) THEN RETURN TRUE END;
		IF (c.w # NIL) & (c.w.body.trLen > 0) & FindTrailer(c.w.body.tr, c.w.body.trLen, name, value) THEN RETURN TRUE END;
		RETURN FALSE
	END RequestTrailer;

	PROCEDURE (c: Conn) Adr* (): CommStreams.Adr, NEW;
		(** Адрес собеседника (NIL — закрыто). *)
	BEGIN
		IF c.s = NIL THEN RETURN NIL END;
		RETURN c.s.RemoteAdr()
	END Adr;

	PROCEDURE (c: Conn) Pending* (): INTEGER, NEW;
		(** Байт ответа в буфере вывода, ещё не записанных в сокет (0 — всё ушло или соединение закрыто): мера
			отставания медленного клиента для обратного давления потока или сессии. *)
	BEGIN
		IF (c.state = sClosed) OR (c.w = NIL) THEN RETURN 0 END;
		RETURN c.w.outLen - c.w.outSent
	END Pending;

	PROCEDURE (c: Conn) Flush (): BOOLEAN, NEW;
		(* сбросить вывод; TRUE — всё записано (и источник исчерпан), FALSE — упёрлись в сокет
		   (ждём Out) или соединение закрыто *)
		VAR w: Work; n, k: INTEGER; eof: BOOLEAN; take: LONGINT;
	BEGIN
		LOOP
			w := c.w;
			IF w = NIL THEN RETURN TRUE END;
			WHILE w.outSent < w.outLen DO
				c.s.WriteBytes(w.out^, w.outSent, w.outLen - w.outSent, n);
				IF n > 0 THEN INC(w.outSent, n)
				ELSE
					(* после конца входа туннеля сокет TCP «не соединён» по IsConnected (FIN прочитан), а писать в него можно:
					   мёртв он, только если поток закрыт (ошибка записи) *)
					IF ~c.s.IsConnected() & ~(c.rdEof & ~c.virt & (c.s.Handle() >= 0)) THEN c.Close; RETURN FALSE END;
					c.srv.Touch(c, lstBusy);
					c.Arm(Poller.Out);
					RETURN FALSE
				END
			END;
			w.outLen := 0; w.outSent := 0;
			IF c.src = NIL THEN RETURN TRUE END;
			(* следующий кусок источника *)
			take := LEN(w.out^) - 0;
			IF take > 65536 THEN take := 65536 END;
			IF (c.srcLeft >= 0) & (take > c.srcLeft) THEN take := c.srcLeft END;
			k := 0; eof := FALSE;
			IF take > 0 THEN c.src.Fill(w.out^, 0, SHORT(take), k, eof) ELSE eof := TRUE END;
			w.outLen := k;
			IF c.srcLeft >= 0 THEN DEC(c.srcLeft, k); IF c.srcLeft <= 0 THEN eof := TRUE END END;
			IF eof & (c.srcLeft > 0) & ~(mutShortKeep IN mutations) THEN
				(* источник кончился раньше обещанной длины (файл укоротили во время отдачи): тело неполно, клиент ждал бы
				   недостающее до своего срока, а следующий ответ на том же соединении принял бы за хвост тела —
				   отдать, что есть, и закрыть (RFC 9112, 6.3) *)
				c.closeAfter := TRUE
			END;
			IF eof THEN c.DropSrc END;
			IF (k = 0) & (c.src # NIL) THEN RETURN TRUE END	(* источник пока пуст: не крутиться *)
		END
	END Flush;

	(* --- ошибка протокола ------------------------------------------------------------------------ *)

	PROCEDURE (c: Conn) Fail (status: INTEGER), NEW;
		(* ответ-ошибка и закрытие; запрос недоразобран, keep-alive невозможен *)
		VAR w: Work; msg: ARRAY 40 OF SHORTCHAR; n: INTEGER;
	BEGIN
		IF c.state = sClosed THEN RETURN END;
		INC(c.srv.errors);
		c.closeAfter := TRUE; c.linger := TRUE;
		IF c.w = NIL THEN c.w := c.srv.GetWork() END;
		w := c.w;
		IF c.Reserve(512) THEN
			WebHttp.Reason(status, msg);
			n := 0; WHILE msg[n] # 0X DO INC(n) END;
			c.PutHead(status, "text/plain", n, FALSE);
			IF WebHttp.Put(w.out^, w.outLen, msg) THEN END
		END;
		c.replied := TRUE; c.state := sIdle; c.streaming := FALSE; c.DropSrc; c.srv.Release(c)
	END Fail;

	PROCEDURE (c: Conn) Abort* (status: INTEGER), NEW;
		(** Отказать запросу с потоковым телом: ответ-ошибка и закрытие соединения после ответа (недоприня́тое тело
			не пропускается). Зовётся из Handler.Chunk. *)
	BEGIN
		c.Fail(status)
	END Abort;

	PROCEDURE (c: Conn) Streamed* (): BOOLEAN, NEW;
		(** Тело запроса пришло потоком (Handler.BodyLimit > 0) и уже отдано в Chunk: в c.w тела нет. *)
	BEGIN
		RETURN c.streaming
	END Streamed;

	(* --- маршрутизация --------------------------------------------------------------------------- *)

	PROCEDURE (srv: Server) Handle* (IN prefix: ARRAY OF SHORTCHAR; methods: SET; exact: BOOLEAN; h: Handler), NEW;
		(** Маршрут: путь начинается с prefix (exact — совпадает целиком), метод из methods.
			Побеждает самый длинный prefix. Маршрут с тем же prefix и exact уже есть — обработчик заменяется на месте
			(горячая перезагрузка, ADR 0116), прежний запоминается: Unhandle(prefix, h) вернёт его.
			Пред: h # NIL — 20; место есть — 21; главная нить — 22. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(h # NIL, 20); ASSERT(Kernel.InMainThread(), 22);
		i := 0;
		IF ~(mutRouteAppend IN mutations) THEN
			WHILE (i < srv.nroutes) & ((srv.routes[i].prefix # prefix) OR (srv.routes[i].exact # exact)) DO INC(i) END
		ELSE i := srv.nroutes
		END;
		IF i < srv.nroutes THEN
			(* замена: запрос либо уже взял прежний обработчик (Route), либо возьмёт новый — окна без маршрута нет *)
			srv.routes[i].prev := srv.routes[i].h;
			srv.routes[i].methods := methods; srv.routes[i].h := h
		ELSE
			ASSERT(srv.nroutes < maxRoutes, 21);
			i := srv.nroutes;
			srv.routes[i].prefix := prefix$; srv.routes[i].plen := LEN(prefix$);
			srv.routes[i].methods := methods; srv.routes[i].exact := exact; srv.routes[i].h := h;
			srv.routes[i].prev := NIL;
			INC(srv.nroutes)
		END
	END Handle;

	PROCEDURE (srv: Server) Unhandle* (IN prefix: ARRAY OF SHORTCHAR; h: Handler): BOOLEAN, NEW;
		(** Снять обработчик h маршрута prefix (из CLOSE модуля-владельца). h — текущий обработчик: вместо него
			возвращается заменённый (prev), если он есть, иначе маршрут удаляется; h — заменённый (новая версия уже
			поставила свой) — он забывается, маршрут остаётся. Пост: FALSE — у prefix нет обработчика h. Главная нить — 22. *)
		VAR i, j: INTEGER;
	BEGIN
		ASSERT(Kernel.InMainThread(), 22);
		IF h = NIL THEN RETURN FALSE END;
		FOR i := 0 TO srv.nroutes - 1 DO
			IF srv.routes[i].prefix = prefix THEN
				IF srv.routes[i].h = h THEN
					IF srv.routes[i].prev # NIL THEN
						srv.routes[i].h := srv.routes[i].prev; srv.routes[i].prev := NIL
					ELSE
						FOR j := i TO srv.nroutes - 2 DO srv.routes[j] := srv.routes[j + 1] END;
						DEC(srv.nroutes); srv.routes[srv.nroutes].h := NIL; srv.routes[srv.nroutes].prev := NIL
					END;
					RETURN TRUE
				ELSIF srv.routes[i].prev = h THEN
					srv.routes[i].prev := NIL; RETURN TRUE
				END
			END
		END;
		RETURN FALSE
	END Unhandle;

	PROCEDURE (srv: Server) Handler* (IN prefix: ARRAY OF SHORTCHAR): Handler, NEW;
		(** Текущий обработчик маршрута prefix или NIL. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO srv.nroutes - 1 DO
			IF srv.routes[i].prefix = prefix THEN RETURN srv.routes[i].h END
		END;
		RETURN NIL
	END Handler;

	PROCEDURE (srv: Server) SetFallback* (h: Handler), NEW;
	BEGIN srv.fallback := h
	END SetFallback;

	PROCEDURE (srv: Server) SetConnect* (h: Handler), NEW;
		(** Обработчик обычного CONNECT (HTTP/1.1 и HTTP/2, ADR 0184): Serve видит цель (Conn.Target) и решает сам — принять
			(Conn.Tunnel), отказать (Reply) или ответить позже (Defer). NIL (по умолчанию) — CONNECT получает 501. Какие цели
			разрешены, решает только h: сервер открытым прокси не бывает. Главная нить — 22. *)
	BEGIN
		ASSERT(Kernel.InMainThread(), 22);
		srv.connect := h
	END SetConnect;

	PROCEDURE (srv: Server) ConnectOn* (): BOOLEAN, NEW;
		(** Обычный CONNECT принимается (SetConnect не NIL). *)
	BEGIN
		RETURN srv.connect # NIL
	END ConnectOn;

	PROCEDURE (srv: Server) Route (c: Conn; OUT h: Handler; OUT pathMatched: BOOLEAN), NEW;
		VAR i, best, bestLen, plen, j: INTEGER; r: WebHttp.Request; w: Work; ok: BOOLEAN;
	BEGIN
		w := c.w; r := w.req;
		best := -1; bestLen := -1; pathMatched := FALSE; h := NIL;
		FOR i := 0 TO srv.nroutes - 1 DO
			plen := srv.routes[i].plen;
			IF (r.pathLen >= plen) & ((~srv.routes[i].exact) OR (r.pathLen = plen)) THEN
				j := 0;
				WHILE (j < plen) & (w.in[r.uriBeg + j] MOD 256 = ORD(srv.routes[i].prefix[j])) DO INC(j) END;
				IF j = plen THEN
					pathMatched := TRUE;
					IF (r.method IN srv.routes[i].methods) & (plen > bestLen) THEN best := i; bestLen := plen END
				END
			END
		END;
		IF best >= 0 THEN h := srv.routes[best].h
		ELSIF srv.fallback # NIL THEN h := srv.fallback END
	END Route;

	(* --- разбор и обслуживание ----------------------------------------------------------------- *)

	PROCEDURE GrowIn (w: Work; n: INTEGER);
		(* входной буфер — не меньше n байт; смещения сохраняются *)
		VAR nb: Buf; i: INTEGER;
	BEGIN
		IF LEN(w.in^) >= n THEN RETURN END;
		nb := NewBuf(n);
		FOR i := 0 TO w.inEnd - 1 DO nb[i] := w.in[i] END;
		w.in := nb
	END GrowIn;

	PROCEDURE (c: Conn) ReadMore (): BOOLEAN, NEW;
		(* прочитать, что есть; TRUE — получены байты *)
		VAR w: Work; n, i, free, need: INTEGER; nb: Buf;
	BEGIN
		w := c.w;
		IF w = NIL THEN w := c.srv.GetWork(); c.w := w END;
		(* в sBody смещения заголовка и принятого тела живут в буфере: не двигаем, только растим *)
		IF (c.state # sBody) & (w.inBeg = w.inEnd) THEN w.inBeg := 0; w.inEnd := 0 END;
		IF c.streaming & (c.state = sBody) & (w.inBeg > w.req.headEnd) & ((w.inBeg = w.inEnd) OR (w.inEnd = LEN(w.in^))) THEN
			(* потоковое тело отдано обработчику: ниже заголовка буфер освобождается, он не растёт с телом *)
			FOR i := 0 TO w.inEnd - w.inBeg - 1 DO w.in[w.req.headEnd + i] := w.in[w.inBeg + i] END;
			w.inEnd := w.req.headEnd + (w.inEnd - w.inBeg); w.inBeg := w.req.headEnd;
			w.bodyBeg := w.inBeg; w.bodyOut := w.inBeg
		END;
		IF w.inEnd = LEN(w.in^) THEN
			IF (c.state # sBody) & (w.inBeg > 0) THEN
				FOR i := 0 TO w.inEnd - w.inBeg - 1 DO w.in[i] := w.in[w.inBeg + i] END;
				DEC(w.inEnd, w.inBeg);
				IF c.state = sHead THEN w.req.Reset END;
				w.inBeg := 0
			ELSE
				need := LEN(w.in^) * 2;
				IF need > c.srv.maxHeader + c.srv.maxBody + 65536 THEN c.Fail(413); RETURN FALSE END;
				nb := NewBuf(need);
				FOR i := 0 TO w.inEnd - 1 DO nb[i] := w.in[i] END;
				w.in := nb
			END
		END;
		free := LEN(w.in^) - w.inEnd;
		c.s.ReadBytes(w.in^, w.inEnd, free, n);
		IF n > 0 THEN
			INC(w.inEnd, n);
			IF (c.srv.wrap # NIL) & c.srv.wrap.Early(c.s) THEN c.early := TRUE
			ELSIF c.session # NIL THEN c.early := FALSE END;	(* HTTP/2 и туннель: ранними считаются только пришедшие в ранней фазе *)
			RETURN TRUE
		END;
		IF c.half & ~(mutNoHalfClose IN mutations) THEN
			IF c.virt THEN
				IF (c.s IS HalfStream) & c.s(HalfStream).InputDone() THEN c.rdEof := TRUE END
			ELSIF ~c.s.IsConnected() THEN c.rdEof := TRUE END
		ELSIF ~c.s.IsConnected() THEN c.Close END;
		RETURN FALSE
	END ReadMore;

	PROCEDURE H2Preface (IN b: ARRAY OF BYTE; beg, end: INTEGER): INTEGER;
		(* начало соединения — приглашение клиента HTTP/2 («PRI * HTTP/2.0» CRLF CRLF «SM» CRLF CRLF)? 0 — нет, 1 — совпало
		   всё, что пришло, но байтов меньше 24, 2 — приглашение целиком *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < 24) & (beg + i < end) DO
			IF b[beg + i] MOD 256 # ORD(h2pref[i]) THEN RETURN 0 END;
			INC(i)
		END;
		IF i = 24 THEN RETURN 2 ELSE RETURN 1 END
	END H2Preface;

	PROCEDURE (c: Conn) WantsH2c (): BOOLEAN, NEW;
		(* запрос просит h2c (RFC 7540, 3.2): HTTP/1.1, «Upgrade: h2c», «Connection» с upgrade и http2-settings, один HTTP2-Settings *)
		VAR w: Work; b, n, i, k: INTEGER;
	BEGIN
		w := c.w;
		IF (w.req.minor # 1) OR ~w.req.Header(w.in^, "upgrade", b, n) OR ~WebHttp.NameIs(w.in^, b, n, "h2c") THEN RETURN FALSE END;
		IF ~w.req.Header(w.in^, "connection", b, n) OR ~WebHttp.HasToken(w.in^, b, n, "upgrade")
				OR ~WebHttp.HasToken(w.in^, b, n, "http2-settings") THEN RETURN FALSE END;
		k := 0;
		FOR i := 0 TO w.req.nh - 1 DO
			IF WebHttp.NameIs(w.in^, w.req.hnBeg[i], w.req.hnLen[i], "http2-settings") THEN INC(k) END
		END;
		RETURN k = 1
	END WantsH2c;

	PROCEDURE (c: Conn) DecodeBody (b, n: INTEGER): BOOLEAN, NEW;
		(* тело с Content-Encoding (значение w.in[b, b+n)) распаковать на его место: конвейерные байты за телом сдвигаются.
		   Не поддержано — 415 с Accept-Encoding, больше maxBody — 413, испорчено — 400; FALSE — ответ-ошибка отправлен *)
		VAR w: Work; enc, res, k, tail, need, i: INTEGER;
	BEGIN
		w := c.w;
		enc := WebEncoding.Parse(w.in^, b, n);
		IF enc = WebEncoding.none THEN RETURN TRUE END;
		IF enc < 0 THEN c.AddHeader("Accept-Encoding", "gzip, deflate, br, zstd"); c.Fail(415); RETURN FALSE END;
		IF codec = NIL THEN codec := WebEncoding.NewCodec() END;
		IF mutReqNoLimit IN mutations THEN res := codec.Decode(enc, w.in^, w.bodyBeg, w.bodyLen, MAX(INTEGER) DIV 2)
		ELSE res := codec.Decode(enc, w.in^, w.bodyBeg, w.bodyLen, c.srv.maxBody) END;
		IF res = WebEncoding.errTooBig THEN c.Fail(413); RETURN FALSE END;
		IF res # WebEncoding.ok THEN c.Fail(400); RETURN FALSE END;
		k := codec.outLen; tail := w.inEnd - w.inBeg;
		need := w.bodyBeg + k + tail;
		GrowIn(w, need);
		IF w.bodyBeg + k > w.inBeg THEN
			FOR i := tail - 1 TO 0 BY -1 DO w.in[w.bodyBeg + k + i] := w.in[w.inBeg + i] END
		ELSE
			FOR i := 0 TO tail - 1 DO w.in[w.bodyBeg + k + i] := w.in[w.inBeg + i] END
		END;
		IF k > 0 THEN S.MOVE(S.ADR(codec.out[codec.outBeg]), S.ADR(w.in[w.bodyBeg]), k) END;
		w.bodyLen := k; w.inBeg := w.bodyBeg + k; w.inEnd := w.inBeg + tail; w.bodyOut := w.inBeg;
		c.decoded := TRUE;
		RETURN TRUE
	END DecodeBody;

	PROCEDURE (c: Conn) ProcessOne (): BOOLEAN, NEW;
		(* разобрать и обслужить один запрос из входного буфера; TRUE — продвинулись *)
		VAR w: Work; srv: Server; res, used, hres, limit, n, b: INTEGER; h: Handler; matched: BOOLEAN;
			first, up: BOOLEAN;
	BEGIN
		srv := c.srv; w := c.w;
		IF w = NIL THEN RETURN FALSE END;
		IF (c.state = sIdle) OR (c.state = sHead) THEN
			IF w.inEnd = w.inBeg THEN RETURN FALSE END;
			IF ~c.alpnDone THEN
				(* первый ввод на соединении: ALPN мог согласовать h2 — дальше идут кадры, а не запросы *)
				IF (srv.h2 # NIL) & (srv.wrap # NIL) & srv.wrap.IsH2(c.s) THEN
					c.alpnDone := TRUE;
					c.inHandler := TRUE; srv.h2.Start(c); c.inHandler := FALSE;
					RETURN TRUE
				END;
				IF srv.h2cPrior & (srv.h2 # NIL) THEN
					(* h2c с приглашением клиента: соединение начинается с «PRI * HTTP/2.0» *)
					res := H2Preface(w.in^, w.inBeg, w.inEnd);
					IF res = 1 THEN RETURN FALSE END;		(* начало совпало, байтов ещё мало *)
					IF res = 2 THEN
						c.alpnDone := TRUE;
						c.inHandler := TRUE; srv.h2.Start(c); c.inHandler := FALSE;
						RETURN TRUE
					END
				END;
				c.alpnDone := TRUE
			END;
			IF c.state = sIdle THEN w.req.Reset; c.state := sHead; srv.Touch(c, lstBusy) END;
			w.req.Parse(w.in^, w.inBeg, w.inEnd, srv.maxLine, srv.maxHeader, res);
			IF res = WebHttp.more THEN RETURN FALSE END;
			IF res = WebHttp.error THEN c.Fail(w.req.status); RETURN TRUE END;
			(* заголовок целый *)
			IF srv.stopping THEN c.closeAfter := TRUE END;
			limit := srv.maxBody; c.streaming := FALSE;
			IF ((w.req.contentLength # 0) OR w.req.chunked) & (w.req.method # WebHttp.mConnect) THEN
				(* обработчик маршрута может принять тело потоком (WebUpload): ему предел свой, буфер не растёт с телом *)
				srv.Route(c, h, matched);
				IF h # NIL THEN
					srv.Hold(c, h);
					n := h.BodyLimit(c);
					IF n > 0 THEN limit := n; c.streaming := TRUE ELSE srv.Release(c) END
				END
			END;
			IF (w.req.contentLength > limit) THEN c.Fail(413); RETURN TRUE END;
			IF c.streaming & srv.h2cUp & (srv.h2 # NIL) & ~c.virt & c.WantsH2c() THEN
				(* h2c по Upgrade с телом потоком: сессия берёт соединение сразу после головы и принимает тело HTTP/1.1 (ADR 0144) *)
				IF w.req.expect100 & c.Reserve(32) THEN
					IF WebHttp.Put(w.out^, w.outLen, "HTTP/1.1 100 Continue") & WebHttp.PutCrlf(w.out^, w.outLen)
						& WebHttp.PutCrlf(w.out^, w.outLen) THEN END
				END;
				w.inBeg := w.req.headEnd;
				c.inHandler := TRUE; up := srv.h2.UpgradeStream(c); c.inHandler := FALSE;
				IF up THEN c.streaming := FALSE; srv.Release(c); RETURN TRUE END;
			END;
			IF c.streaming & (LEN(w.in^) < streamBuf) THEN GrowIn(w, streamBuf) END;
			w.body.Init(w.req, limit);
			w.inBeg := w.req.headEnd; w.bodyBeg := w.inBeg; w.bodyOut := w.inBeg;
			c.state := sBody;
			IF w.req.expect100 & (w.body.mode # WebHttp.bodyNone) THEN
				IF c.Reserve(32) THEN
					IF WebHttp.Put(w.out^, w.outLen, "HTTP/1.1 100 Continue") & WebHttp.PutCrlf(w.out^, w.outLen)
						& WebHttp.PutCrlf(w.out^, w.outLen) THEN END
				END
			END
		END;
		IF c.state = sBody THEN
			w.body.Feed(w.in^, w.inBeg, w.inEnd, w.bodyOut, used, res);
			INC(w.inBeg, used);
			IF c.streaming & (w.bodyOut > w.bodyBeg) & (res # WebHttp.error) THEN
				(* принятые байты тела — обработчику, не копим; срок запроса продлён: ждём не дольше ioMs между кусками *)
				c.inHandler := TRUE; c.hh.Chunk(c, w.in^, w.bodyBeg, w.bodyOut); c.inHandler := FALSE;
				IF c.state # sBody THEN RETURN TRUE END;	(* Abort или Close *)
				w.bodyOut := w.bodyBeg;
				srv.Touch(c, lstBusy)
			END;
			IF res = WebHttp.more THEN RETURN (used > 0) OR (w.outLen > w.outSent) END;
			IF res = WebHttp.error THEN c.Fail(w.body.status); RETURN TRUE END;
			IF c.streaming & ((w.body.trLen > 0) OR (c.rtr # NIL)) & ~(mutNoTrailerChunk IN mutations) THEN
				(* заключительные поля (HTTP/1.1 — Body.tr, HTTP/2 — SetRequestTrailers до Feed) — обработчику последним
				   вызовом Chunk с пустым срезом; без полей вызова нет *)
				c.inHandler := TRUE; c.hh.Chunk(c, w.in^, w.bodyBeg, w.bodyBeg); c.inHandler := FALSE;
				IF c.state # sBody THEN RETURN TRUE END
			END;
			w.bodyLen := w.bodyOut - w.bodyBeg;
			(* запрос целый. Ранние данные TLS 1.3 переиграть можно: небезопасный метод из них — 425 Too Early (RFC 8470), клиент
			   повторит запрос после рукопожатия; безопасные (GET, HEAD) идут к обработчику, который видит c.EarlyData *)
			IF c.early & ~srv.earlyUnsafe & ~(mutEarlyAny IN mutations) & (w.req.method # WebHttp.mGet) & (w.req.method # WebHttp.mHead) THEN
				c.Fail(425); RETURN TRUE
			END;
			c.decoded := FALSE;
			IF srv.reqDecode & ~c.streaming & (w.bodyLen > 0) & w.req.Header(w.in^, "content-encoding", b, n) THEN
				IF ~c.DecodeBody(b, n) THEN RETURN TRUE END
			END;
			c.state := sServing; c.replied := FALSE; c.inHandler := TRUE;
			IF srv.h2cUp & (srv.h2 # NIL) & ~c.virt & ~c.streaming & c.WantsH2c() & srv.h2.Upgrade(c) THEN
				c.inHandler := FALSE;
				RETURN TRUE
			END;
			IF c.streaming THEN h := c.hh; matched := TRUE
			ELSIF (w.req.method = WebHttp.mConnect) & ~(mutConnectOpen IN mutations) THEN
				(* обычный CONNECT (RFC 9110, 9.3.6) идёт только обработчику SetConnect: маршруты и запасной обработчик его
				   не видят, без SetConnect — 501 (открытого прокси по умолчанию нет; ADR 0184) *)
				h := srv.connect;
				IF h = NIL THEN c.ReplyStr(501, "text/plain", "Not Implemented"); matched := TRUE END
			ELSE srv.Route(c, h, matched) END;
			IF c.replied THEN	(* 501 на CONNECT *)
			ELSIF h = NIL THEN
				IF matched THEN c.ReplyStr(405, "text/plain", "Method Not Allowed")
				ELSE c.ReplyStr(404, "text/plain", "Not Found") END
			ELSE
				srv.Hold(c, h); h.Serve(c)
			END;
			c.inHandler := FALSE;
			IF c.state = sClosed THEN RETURN TRUE END;
			IF c.state = sServing THEN
				IF c.replied THEN c.Finish ELSE c.state := sDeferred; srv.Touch(c, lstBusy) END
			END;
			RETURN TRUE
		END;
		RETURN FALSE
	END ProcessOne;

	PROCEDURE (c: Conn) Process (): BOOLEAN, NEW;
		(* Все целые запросы из буфера (конвейер): ответы копятся в выводе до порога. *)
		VAR any: BOOLEAN;
	BEGIN
		any := FALSE;
		WHILE c.ProcessOne() DO
			any := TRUE;
			IF (c.state # sIdle) OR c.closeAfter OR (c.w = NIL) OR (c.w.outLen >= highWater)
					OR (c.w.inEnd = c.w.inBeg) THEN RETURN TRUE END
		END;
		RETURN any
	END Process;

	PROCEDURE (c: Conn) Park, NEW;
		(* ждать сокет: простаивающее соединение отдаёт буферы *)
		VAR w: Work;
	BEGIN
		w := c.w;
		IF (c.state = sIdle) & (w # NIL) & (w.inBeg = w.inEnd) & (w.outLen = 0) & (c.src = NIL) THEN
			c.srv.PutWork(w); c.w := NIL
		END;
		IF c.state = sIdle THEN c.srv.Touch(c, lstIdle)
		ELSIF (c.state = sHead) OR (c.state = sBody) OR (c.state = sDeferred) THEN
			(* срок уже стоит с начала запроса; не продлеваем на каждый байт *)
			IF c.list = lstNone THEN c.srv.Touch(c, lstBusy) END
		END;
		c.Arm(Poller.In)
	END Park;

	PROCEDURE (c: Conn) Pump*, NEW;
		(** Продвинуть соединение: сбросить вывод, разобрать ввод, прочитать сокет. *)
		VAR loops, k: INTEGER; w: Work; any, produced: BOOLEAN;
	BEGIN
		loops := 0;
		LOOP
			IF c.state = sClosed THEN RETURN END;
			IF c.state = sLinger THEN c.Drain; RETURN END;
			IF ~c.Flush() THEN RETURN END;
			IF c.state = sClosed THEN RETURN END;
			IF c.closeAfter THEN c.CloseAfter; RETURN END;
			IF c.state = sDeferred THEN
				c.Arm(Poller.In); RETURN
			END;
			IF c.state = sStream THEN
				(* клиент в потоке не шлёт; читаем, чтобы заметить закрытие *)
				IF c.ReadMore() THEN
					w := c.w; k := w.inBeg; w.inBeg := w.inEnd;	(* сначала съесть: Data может вызвать Pump вложенно *)
					IF c.session # NIL THEN c.session.Data(c, w.in^, k, w.inEnd - k) END
				END;
				IF c.state # sClosed THEN c.Arm(Poller.In) END;
				RETURN
			END;
			IF c.state = sUpgraded THEN
				w := c.w;
				IF (w # NIL) & (w.inEnd > w.inBeg) & (c.session # NIL) & ~c.rdHold THEN
					k := w.inBeg; w.inBeg := w.inEnd; c.session.Data(c, w.in^, k, w.inEnd - k);
					IF c.state = sClosed THEN RETURN END;
					IF ~c.Flush() THEN RETURN END
				END;
				IF c.state = sClosed THEN RETURN END;
				IF c.session # NIL THEN
					(* сессия дописывает вывод, пока он уходит в сокет: новый вывод — повторить *)
					REPEAT
						c.inHandler := TRUE; c.session.Flushed(c); c.inHandler := FALSE;
						IF c.state = sClosed THEN RETURN END;
						produced := c.Pending() > 0;
						IF ~c.Flush() THEN RETURN END
					UNTIL ~produced
				END;
				IF c.state = sClosed THEN RETURN END;
				IF c.closeAfter THEN c.Close; RETURN END;
				IF c.half THEN
					(* туннель: своя сторона кончилась и вывод ушёл — закрыть её; обе стороны кончились — закрыть соединение *)
					IF c.wrEnd & ~c.wrDone & ~c.EndOutput() THEN RETURN END;
					IF c.wrDone & c.rdEof THEN c.Close; RETURN END;
					IF c.rdEof OR c.rdHold THEN
						(* вход не нужен (кончился) или придержан: сокет на чтение не ставится, буферы отданы, если пусты *)
						w := c.w;
						IF (w # NIL) & (w.inBeg = w.inEnd) & (w.outLen = 0) THEN c.srv.PutWork(w); c.w := NIL END;
						RETURN
					END
				END;
				IF ~c.ReadMore() THEN
					IF c.state # sClosed THEN
						IF c.rdEof THEN
							(* конец входа туннеля: сессия узнаёт о нём, всё принятое уже отдано *)
							c.inHandler := TRUE; IF c.session # NIL THEN c.session.Eof(c) END; c.inHandler := FALSE;
							IF c.state = sClosed THEN RETURN END
						ELSE
							w := c.w;	(* простаивающая сессия отдаёт буферы: миллион тихих WebSocket не держит по 24 КБ *)
							IF (w # NIL) & (w.inBeg = w.inEnd) & (w.outLen = 0) & (c.src = NIL) THEN c.srv.PutWork(w); c.w := NIL END;
							c.Arm(Poller.In); RETURN
						END
					ELSE RETURN END
				ELSE
					w := c.w; k := w.inBeg; w.inBeg := w.inEnd;
					IF c.session # NIL THEN c.session.Data(c, w.in^, k, w.inEnd - k) END;
					IF c.state = sClosed THEN RETURN END;
					IF ~c.Flush() THEN RETURN END;
					IF c.closeAfter THEN c.Close; RETURN END
				END;
				INC(loops);
				(* TLS мог принять больше, чем отдал за раз: остаток в сеансе событием сокета не будится, читаем до пустого *)
				IF loops > 64 THEN c.Arm(Poller.In); RETURN END
			ELSE
				any := c.Process();
				IF c.state = sClosed THEN RETURN END;
				IF ~any THEN
					(* предел чтений за подход (честность между соединениями) проверяется до чтения: всё прочитанное уже
					   разобрано, а остаток ждёт в сокете и будит опрос. После чтения предел оставил бы хвост в буфере
					   неразобранным и без нового события сокета (ADR 0135) *)
					IF loops >= 8 THEN c.Arm(Poller.In); RETURN END;
					IF ~c.ReadMore() THEN
						IF c.state # sClosed THEN c.Park END;
						RETURN
					END;
					INC(loops)
				ELSIF (c.w # NIL) & (c.w.outLen >= highWater) THEN
					(* вывод вырос: сбросить до следующего разбора (начало цикла) *)
				END
			END
		END
	END Pump;

	PROCEDURE (c: Conn) Ready* (events: SET);
	BEGIN
		c.srv.Clock;
		c.Pump
	END Ready;

	(* --- принятие ---------------------------------------------------------------------------- *)

	PROCEDURE SetNoDelay (fd: INTEGER);
	BEGIN
		Os.hook.NoDelay(fd)
	END SetNoDelay;

	PROCEDURE (w: StreamWrap) Wrap* (s: CommStreams.Stream): CommStreams.Stream, NEW, ABSTRACT;

	PROCEDURE (w: LWaiter) Ready* (events: SET);
		VAR s: CommStreams.Stream; c: Conn; i: INTEGER; srv: Server;
	BEGIN
		srv := w.srv;
		IF ~srv.listening THEN RETURN END;
		srv.Clock;
		i := 0;
		LOOP
			s := NIL;
			srv.l.Accept(s);
			IF s = NIL THEN EXIT END;
			IF (srv.conns >= srv.maxConns) OR srv.stopping THEN
				INC(srv.rejected); s.Close
			ELSE
				INC(srv.accepted); INC(srv.conns);
				IF srv.wrap # NIL THEN s := srv.wrap.Wrap(s) END;
				NEW(c); c.srv := srv; c.s := s; c.fd := s.Handle(); c.state := sIdle;
				SetNoDelay(c.fd);
				srv.Touch(c, lstIdle);
				c.Arm(Poller.In)
			END;
			INC(i);
			IF i >= batch THEN EXIT END
		END;
		IF srv.listening THEN Poller.Add(srv.lfd, Poller.In, w) END
	END Ready;

	(* --- таймеры ------------------------------------------------------------------------------- *)

	PROCEDURE (srv: Server) Expire*, NEW;
		(** Закрыть просроченные соединения. Зовётся периодически (Start ставит действие). *)
		VAR c: Conn;
	BEGIN
		srv.Clock;
		c := srv.idleHead;
		WHILE (c # NIL) & (c.deadline <= srv.now) DO
			INC(srv.timeouts); c.Close; c := srv.idleHead
		END;
		c := srv.busyHead;
		WHILE (c # NIL) & (c.deadline <= srv.now) DO
			INC(srv.timeouts);
			IF (c.state = sHead) OR (c.state = sBody) THEN
				srv.Unlink(c);
				c.Fail(408);
				IF c.Flush() THEN END;
				IF c.state # sClosed THEN c.Close END
			ELSE c.Close END;
			c := srv.busyHead
		END
	END Expire;

	PROCEDURE (a: TickAction) Do;
	BEGIN
		a.srv.Expire;
		IF a.srv.listening OR (a.srv.conns > 0) THEN
			Services.DoLater(a, Services.Ticks() + Services.resolution DIV 2)
		END
	END Do;

	(* --- сторож выгрузки (ADR 0116) -------------------------------------------------------------- *)

	PROCEDURE Prune;
		(* остановленные серверы без соединений — из списка сторожа *)
		VAR p, q: Server;
	BEGIN
		p := NIL; q := servers;
		WHILE q # NIL DO
			IF q.stopping & (q.conns = 0) & (q # mainSrv) THEN
				IF p = NIL THEN servers := q.nextSrv ELSE p.nextSrv := q.nextSrv END
			ELSE p := q
			END;
			q := q.nextSrv
		END
	END Prune;

	PROCEDURE Owns (IN r: ANYREC; mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN Kernel.TypeOf(r).mod = mod
	END Owns;

	PROCEDURE OwnsH (h: Handler; mod: Kernel.Module): BOOLEAN;
	(* код модуля: тип обработчика или то, к чему он обращается (Delegates, ADR 0117) *)
	BEGIN
		RETURN (h # NIL) & (Owns(h^, mod) OR ~(mutNoDelegate IN mutations) & h.Delegates(mod))
	END OwnsH;

	PROCEDURE OwnsS (s: Session; mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN (s # NIL) & (Owns(s^, mod) OR ~(mutNoDelegate IN mutations) & s.Delegates(mod))
	END OwnsS;

	PROCEDURE OwnsSrc (s: Source; mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN (s # NIL) & (Owns(s^, mod) OR ~(mutNoDelegate IN mutations) & s.Delegates(mod))
	END OwnsSrc;

	PROCEDURE (srv: Server) Name (h: Handler; c: Conn), NEW;
		(* refused := префикс маршрута обработчика h, иначе путь запроса c *)
		VAR i, n: INTEGER;
	BEGIN
		FOR i := 0 TO srv.nroutes - 1 DO
			IF (srv.routes[i].h = h) OR (srv.routes[i].prev = h) THEN refused := srv.routes[i].prefix$; RETURN END
		END;
		refused := "";
		IF (c # NIL) & (c.w # NIL) THEN
			n := 0;
			WHILE (n < c.w.req.uriLen) & (n < LEN(refused) - 1) DO
				refused[n] := SHORT(CHR(c.w.in[c.w.req.uriBeg + n] MOD 256)); INC(n)
			END;
			refused[n] := 0X
		END
	END Name;

	PROCEDURE Guard (mod: Kernel.Module; desc: BOOLEAN): BOOLEAN;
		(* Kernel.UnloadMod: TRUE — модуль нельзя выгрузить. Поток, отложенный ответ или тело из источника, которые
		   ведёт код модуля, — всегда; маршрут с его обработчиком — когда CLOSE уже отработал или его нет
		   (mod.term = NIL): до CLOSE маршрут снимет сам CLOSE, после — забытый маршрут дал бы висячий код. *)
		VAR srv: Server; c: Conn; i: INTEGER;
	BEGIN
		IF desc OR (mutNoGuard IN mutations) THEN RETURN FALSE END;
		srv := servers;
		WHILE srv # NIL DO
			c := srv.held;
			WHILE c # NIL DO
				IF OwnsH(c.hh, mod) OR OwnsS(c.session, mod) OR OwnsSrc(c.src, mod) THEN
					srv.Name(c.hh, c); RETURN TRUE
				END;
				c := c.hnext
			END;
			IF mod.term = NIL THEN
				FOR i := 0 TO srv.nroutes - 1 DO
					IF OwnsH(srv.routes[i].h, mod) OR OwnsH(srv.routes[i].prev, mod) THEN
						refused := srv.routes[i].prefix$; RETURN TRUE
					END
				END;
				IF OwnsH(srv.fallback, mod) THEN refused := "*"; RETURN TRUE END
			END;
			srv := srv.nextSrv
		END;
		RETURN FALSE
	END Guard;

	(* --- сервер ------------------------------------------------------------------------------- *)

	PROCEDURE ^ ApplyParams (srv: Server);

	PROCEDURE NewServer* (): Server;
		(** Новый сервер; настройки по умолчанию, затем параметры запуска процесса --WEB_… (ApplyParams, ADR 0175). *)
		VAR srv: Server;
	BEGIN
		NEW(srv);
		srv.maxConns := 100000; srv.maxLine := WebHttp.defMaxLine; srv.maxHeader := WebHttp.defMaxHeader;
		srv.maxBody := 1024 * 1024; srv.idleMs := 60000; srv.ioMs := 10000;
		srv.date := "Thu, 01 Jan 1970 00:00:00 GMT";
		srv.altOn := TRUE; srv.altMa := 86400;
		srv.encOrder[0] := WebEncoding.gzip; srv.encOrder[1] := WebEncoding.br; srv.encOrder[2] := WebEncoding.zstd;
		srv.encOrder[3] := WebEncoding.deflate; srv.nEnc := 4;
		Prune; srv.nextSrv := servers; servers := srv;
		IF ~(mutNoParams IN mutations) THEN ApplyParams(srv) END;
		RETURN srv
	END NewServer;

	PROCEDURE SetMain* (srv: Server);
		(** Сервер приложения: модули приложения ставят маршруты на Main() в теле и снимают в CLOSE. *)
	BEGIN
		mainSrv := srv
	END SetMain;

	PROCEDURE Main* (): Server;
	BEGIN
		RETURN mainSrv
	END Main;

	PROCEDURE (srv: Server) SetLimits* (maxConns, maxLine, maxHeader, maxBody: INTEGER), NEW;
		(** Предельные размеры: число соединений, строка запроса (414), заголовок (431), тело (413). *)
	BEGIN
		srv.maxConns := maxConns; srv.maxLine := maxLine; srv.maxHeader := maxHeader; srv.maxBody := maxBody
	END SetLimits;

	PROCEDURE (srv: Server) SetCompression* (minLen, level: INTEGER), NEW;
		(** Сжатие ответов, отданных целиком (Reply, ReplyAt, ReplyStr), для типов Compressible: gzip, br, zstd или deflate
			(SetEncodings), если
			клиент принимает (Accept-Encoding с весом больше нуля), а тело не короче minLen. minLen <= 0 выключает
			(по умолчанию выключено). level 1..9 (6 — обычный). Потоковые ответы (SSE, chunked), ответы из источника
			(статические файлы) и 206 не сжимаются; ответ с Content-Encoding от обработчика остаётся как есть. *)
	BEGIN
		IF minLen < 0 THEN minLen := 0 END;
		IF level < 1 THEN level := 1 ELSIF level > 9 THEN level := 9 END;
		srv.cmpMin := minLen; srv.cmpLevel := level
	END SetCompression;

	PROCEDURE (srv: Server) SetEncodings* (IN order: ARRAY OF SHORTCHAR), NEW;
		(** Кодирования ответов по предпочтению сервера (при равных весах Accept-Encoding): имена через пробел или запятую
			(gzip, br, zstd, deflate); неизвестные пропускаются. По умолчанию «gzip br zstd deflate». Пустой список —
			ответы не сжимаются. *)
		VAR i, j, k, e: INTEGER; v: ARRAY 16 OF BYTE; dup: BOOLEAN;
	BEGIN
		srv.nEnc := 0; i := 0;
		WHILE order[i] # 0X DO
			WHILE (order[i] = " ") OR (order[i] = ",") DO INC(i) END;
			j := 0;
			WHILE (order[i] # 0X) & (order[i] # " ") & (order[i] # ",") DO
				IF j < LEN(v) THEN v[j] := S.VAL(BYTE, order[i]) END; INC(i); INC(j)
			END;
			IF (j > 0) & (j <= LEN(v)) THEN
				e := WebEncoding.Parse(v, 0, j);
				dup := FALSE; FOR k := 0 TO srv.nEnc - 1 DO IF srv.encOrder[k] = e THEN dup := TRUE END END;
				IF (e > 0) & ~dup THEN srv.encOrder[srv.nEnc] := e; INC(srv.nEnc) END
			END
		END
	END SetEncodings;

	PROCEDURE (srv: Server) SetRequestDecoding* (on: BOOLEAN), NEW;
		(** Тела запросов с Content-Encoding (gzip, deflate, br, zstd) распаковываются до обработчика (Conn.decoded; поля
			Content-Encoding и Content-Length остаются как пришли). Неизвестное кодирование — 415 с Accept-Encoding,
			распакованное больше maxBody — 413, испорченное — 400. Потоковые тела (BodyLimit) не трогаются. По умолчанию
			выключено: тело идёт обработчику как пришло. *)
	BEGIN
		srv.reqDecode := on
	END SetRequestDecoding;

	PROCEDURE AltNum (VAR b: ARRAY OF SHORTCHAR; VAR n: INTEGER; v: INTEGER);
		VAR d: ARRAY 12 OF SHORTCHAR; k: INTEGER;
	BEGIN
		k := 0; REPEAT d[k] := SHORT(CHR(48 + v MOD 10)); v := v DIV 10; INC(k) UNTIL v = 0;
		WHILE k > 0 DO DEC(k); b[n] := d[k]; INC(n) END
	END AltNum;

	PROCEDURE AltStr (VAR b: ARRAY OF SHORTCHAR; VAR n: INTEGER; IN t: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE t[i] # 0X DO b[n] := t[i]; INC(n); INC(i) END
	END AltStr;

	PROCEDURE (srv: Server) BuildAlt, NEW;
		(* значение Alt-Svc из порта h3 и ma: один раз при настройке, а не на каждый ответ (48 байт хватает: порт 5 цифр,
		   ma до 10) *)
		VAR n: INTEGER;
	BEGIN
		IF (mutAltKeep IN mutations) & (srv.h3Port = 0) & (srv.altLen > 0) THEN RETURN END;
		n := 0;
		IF srv.altOn & (srv.h3Port > 0) THEN
			AltStr(srv.altSvc, n, 'h3=":'); AltNum(srv.altSvc, n, srv.h3Port);
			AltStr(srv.altSvc, n, '"; ma='); AltNum(srv.altSvc, n, srv.altMa)
		END;
		srv.altSvc[n] := 0X; srv.altLen := n
	END BuildAlt;

	PROCEDURE (srv: Server) SetAltSvc* (on: BOOLEAN; maSec: INTEGER), NEW;
		(** Alt-Svc на HTTP/3 (RFC 7838) в ответах HTTP/1.1 и HTTP/2, пока поднят слушатель h3 (AdvertiseH3): on — выставлять
			(по умолчанию да), maSec — срок «ma» в секундах (по умолчанию 86400; меньше 0 — 0). *)
	BEGIN
		IF maSec < 0 THEN maSec := 0 END;
		srv.altOn := on; srv.altMa := maSec;
		srv.BuildAlt
	END SetAltSvc;

	PROCEDURE (srv: Server) AdvertiseH3* (port: INTEGER), NEW;
		(** Слушатель HTTP/3 этого сервера поднят на UDP-порту port (0 — остановлен): ответы HTTP/1.1 и HTTP/2 несут
			«Alt-Svc: h3=":port"; ma=…» (WebQuicServer зовёт сам при Start и Stop). *)
	BEGIN
		IF (port < 0) OR (port > 65535) THEN port := 0 END;
		srv.h3Port := port;
		srv.BuildAlt
	END AdvertiseH3;

	PROCEDURE (c: Conn) NoAltSvc*, NEW;
		(** Ответы этого соединения без Alt-Svc: виртуальное соединение HTTP/3 (клиент уже на h3). *)
	BEGIN
		c.noAlt := TRUE
	END NoAltSvc;

	PROCEDURE (c: Conn) AltSvc* (): BOOLEAN, NEW;
		(** Понесёт ли ответ этого соединения Alt-Svc. *)
	BEGIN
		RETURN (c.srv.altLen > 0) & (~c.noAlt OR (mutAltOnH3 IN mutations)) & ~(mutNoAltSvc IN mutations)
	END AltSvc;

	PROCEDURE (srv: Server) SetTimeouts* (idleMs, ioMs: INTEGER), NEW;
		(** Простой keep-alive и ожидание запроса/записи, мс. *)
	BEGIN
		srv.idleMs := idleMs; srv.ioMs := ioMs
	END SetTimeouts;

	PROCEDURE (srv: Server) SetLog* (log: LogHook), NEW;
		(** Журнал запросов: строка «адрес путь» на каждый обслуженный запрос. *)
	BEGIN srv.log := log
	END SetLog;

	PROCEDURE (srv: Server) SetH2* (h: H2Starter), NEW;
		(** HTTP/2: соединение, чей ALPN (StreamWrap.IsH2) — h2, переходит к h.Start. До Listen. *)
	BEGIN
		srv.h2 := h
	END SetH2;

	PROCEDURE (srv: Server) SetH2c* (upgrade, prior: BOOLEAN), NEW;
		(** h2c без TLS (после SetH2): upgrade — по заголовкам «Upgrade: h2c» и «HTTP2-Settings» запроса HTTP/1.1; prior —
			по приглашению клиента «PRI * HTTP/2.0» в начале соединения. По умолчанию выключены. До Listen. *)
	BEGIN
		srv.h2cUp := upgrade; srv.h2cPrior := prior
	END SetH2c;

	PROCEDURE (srv: Server) SetWrap* (w: StreamWrap), NEW;
		(** Принятые соединения оборачиваются w.Wrap (HTTPS: WebTls). До Listen. Заданное раньше SetTicketKeys передаётся w. *)
	BEGIN
		srv.wrap := w;
		IF srv.tkSet & (w # NIL) & ~(mutNoTicketSettings IN mutations) THEN w.Tickets(srv.tkOn, srv.tkRot) END
	END SetWrap;

	PROCEDURE (srv: Server) SetTicketKeys* (stateless: BOOLEAN; rotationSec: LONGINT), NEW;
		(** Тикеты возобновления TLS 1.3 без хранения (ADR 0140): stateless — включить (заодно включается выдача тикетов),
			rotationSec — ключ тикетов сменяется сам раньше, чем раз в столько секунд (тикет под прежним ключом годен ещё
			период, потом — полное рукопожатие); 0 — без ротации. До или после SetWrap; без TLS — ничего. Своё хранилище
			ключей (общее для процессов) — WebTls.Wrapper.SetTicketStore. *)
	BEGIN
		IF rotationSec < 0 THEN rotationSec := 0 END;
		srv.tkSet := TRUE; srv.tkOn := stateless; srv.tkRot := rotationSec;
		IF (srv.wrap # NIL) & ~(mutNoTicketSettings IN mutations) THEN srv.wrap.Tickets(stateless, rotationSec) END
	END SetTicketKeys;

	PROCEDURE (srv: Server) RotateTicketKey*, NEW;
		(** Сменить ключ тикетов сейчас (например, по команде оператора): прежний ещё принимается, позапрошлый забыт. *)
	BEGIN
		IF srv.wrap # NIL THEN srv.wrap.RotateTicketKey END
	END RotateTicketKey;

	PROCEDURE (srv: Server) Listen* (IN addr: ARRAY OF CHAR): BOOLEAN, NEW;
		VAR res: INTEGER; ta: TickAction;
	BEGIN
		CommTCP.NewListener(addr, srv.l, res);
		IF (res # CommStreams.done) OR (srv.l = NIL) THEN RETURN FALSE END;
		srv.lfd := srv.l.Handle(); srv.listening := TRUE;
		srv.Clock;
		NEW(srv.lw); srv.lw.srv := srv;
		Poller.Add(srv.lfd, Poller.In, srv.lw);
		NEW(ta); ta.srv := srv; srv.tick := ta;
		Services.DoLater(ta, Services.Ticks() + Services.resolution DIV 2);
		RETURN TRUE
	END Listen;

	PROCEDURE (srv: Server) AllowEarlyUnsafe* (on: BOOLEAN), NEW;
		(** Запросы небезопасными методами (не GET и не HEAD), пришедшие ранними данными TLS 1.3, обслуживать как обычные. По
			умолчанию выключено: такой запрос получает 425 Too Early (RFC 8470), потому что ранние данные можно переиграть. *)
	BEGIN
		srv.earlyUnsafe := on
	END AllowEarlyUnsafe;

	PROCEDURE (c: Conn) EarlyData* (): BOOLEAN, NEW;
		(** Запрос пришёл (хотя бы частично) ранними данными TLS 1.3: обработчик, чей запрос нельзя повторять, должен ответить
			425 Too Early. *)
	BEGIN
		RETURN c.early
	END EarlyData;

	PROCEDURE (c: Conn) MarkEarly* (on: BOOLEAN), NEW;
		(** Виртуальное соединение потока HTTP/2 наследует признак «ранние данные» от соединения, по которому пришёл запрос. *)
	BEGIN
		c.early := on
	END MarkEarly;

	PROCEDURE (srv: Server) NewVirtual* (s: CommStreams.Stream): Conn, NEW;
		(** Виртуальное соединение без сокета: запрос читается из s, ответ (HTTP/1.1 с Connection: close) пишется в s.
			Так поток HTTP/2 идёт теми же обработчиками, что и соединение HTTP/1.1. Продвигает его c.Pump — когда в s
			появился запрос, место для ответа или закрытие. Закрывается само, когда ответ записан (запрос обязан нести «connection: close»). *)
		VAR c: Conn;
	BEGIN
		NEW(c); c.srv := srv; c.s := s; c.fd := -1; c.state := sIdle; c.virt := TRUE; c.alpnDone := TRUE;
		INC(srv.conns);
		RETURN c
	END NewVirtual;

	PROCEDURE (srv: Server) BodyLimitFor* (IN head: ARRAY OF BYTE; hlen: INTEGER; IN tail: ARRAY OF BYTE; tlen: INTEGER): INTEGER, NEW;
		(** HTTP/2: пойдёт ли тело запроса потоком. Запрос — текст HTTP/1.1: head[0, hlen) и tail[0, tlen) подряд (заголовки,
			потом строка длины или chunked и пустая строка; тела нет). Результат — Handler.BodyLimit маршрута запроса:
			0 — тело придёт целиком (обработчика нет, маршрут не принимает поток или запрос не разобран), больше 0 — предел
			потокового тела. Не создаёт соединения и ничего не отвечает. *)
		VAR c: Conn; w: Work; res, n: INTEGER; h: Handler; matched: BOOLEAN;
	BEGIN
		n := 0;
		NEW(c); c.srv := srv; c.virt := TRUE; c.fd := -1; c.state := sBody;
		c.w := srv.GetWork(); w := c.w;
		GrowIn(w, hlen + tlen);
		S.MOVE(S.ADR(head[0]), S.ADR(w.in[0]), hlen);
		IF tlen > 0 THEN S.MOVE(S.ADR(tail[0]), S.ADR(w.in[hlen]), tlen) END;
		w.inBeg := 0; w.inEnd := hlen + tlen;
		w.req.Parse(w.in^, 0, w.inEnd, srv.maxLine, srv.maxHeader, res);
		IF (res = WebHttp.done) & ((w.req.contentLength # 0) OR w.req.chunked) THEN
			srv.Route(c, h, matched);
			IF h # NIL THEN n := h.BodyLimit(c) END
		END;
		srv.PutWork(w); c.w := NIL;
		IF n < 0 THEN n := 0 END;
		RETURN n
	END BodyLimitFor;

	PROCEDURE (srv: Server) Port* (): INTEGER, NEW;
		VAR a: CommStreams.Adr; i, p: INTEGER;
	BEGIN
		IF srv.l = NIL THEN RETURN 0 END;
		a := srv.l.LocalAdr();
		i := LEN(a$);
		WHILE (i > 0) & (a[i - 1] # ":") DO DEC(i) END;
		p := 0;
		WHILE a[i] # 0X DO p := p * 10 + ORD(a[i]) - 48; INC(i) END;
		RETURN p
	END Port;

	PROCEDURE (srv: Server) Stop*, NEW;
		(** Мягкая остановка: слушатель закрыт, простаивающие соединения закрыты, занятые
			доделывают запрос и закрываются. Stopped станет TRUE, когда соединений не останется. *)
		VAR c: Conn;
	BEGIN
		IF srv.stopping THEN RETURN END;
		srv.stopping := TRUE;
		IF srv.listening THEN
			srv.listening := FALSE;
			Poller.Remove(srv.lw);
			srv.l.Close
		END;
		IF srv.h2 # NIL THEN srv.h2.Drain END;	(* GOAWAY: соединения HTTP/2 доделывают начатые потоки *)
		c := srv.idleHead;
		WHILE c # NIL DO
			IF c.closeAfter THEN srv.Touch(c, lstBusy) ELSE c.Close END;	(* закроется само, когда сбросит GOAWAY *)
			c := srv.idleHead
		END
	END Stop;

	PROCEDURE (srv: Server) Stopped* (): BOOLEAN, NEW;
	BEGIN
		RETURN srv.stopping & (srv.conns = 0)
	END Stopped;

	PROCEDURE (srv: Server) CloseAll*, NEW;
		(** Закрыть всё сразу (после Stop, когда ждать нет смысла). *)
		VAR c: Conn;
	BEGIN
		srv.Stop;
		c := srv.busyHead;
		WHILE c # NIL DO c.Close; c := srv.busyHead END
	END CloseAll;

	(* --- удобство для обработчиков ----------------------------------------------------------------- *)

	PROCEDURE (c: Conn) Method* (): INTEGER, NEW;
	BEGIN RETURN c.w.req.method
	END Method;

	PROCEDURE (c: Conn) PathIs* (IN p: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	BEGIN RETURN c.w.req.PathIs(c.w.in^, p)
	END PathIs;

	PROCEDURE (c: Conn) HeaderValue* (IN name: ARRAY OF SHORTCHAR; OUT beg, len: INTEGER): BOOLEAN, NEW;
		(** Значение заголовка запроса: смещение и длина в c.w.in. *)
	BEGIN RETURN c.w.req.Header(c.w.in^, name, beg, len)
	END HeaderValue;

	(* --- настройка без кода: команды и параметры запуска (ADR 0175) ---------------------------------- *)
	(* Команды — тонкие обёртки над методами Server для главного сервера (Main): их зовут из живого процесса
		(DevCommanders, стартовый текст, Dialog.Call). Неверное значение — строка в cfgError и в консоль, сервер не
		меняется. Параметры запуска --WEB_… читает NewServer тем же Dialog.GetPar, что и --THREADS/--CARS примеров. *)

	PROCEDURE Fail (IN msg: ARRAY OF CHAR);
	BEGIN
		cfgError := "WebServer: " + msg; Console.WriteStr(cfgError); Console.WriteLn
	END Fail;

	PROCEDURE Target (): Server;
	BEGIN
		cfgError := "";
		IF mainSrv = NIL THEN Fail("нет главного сервера (WebServer.SetMain)") END;
		RETURN mainSrv
	END Target;

	PROCEDURE CheckLimits (maxConns, maxLine, maxHeader, maxBody: INTEGER): BOOLEAN;
	BEGIN
		IF mutNoCheck IN mutations THEN RETURN TRUE END;
		IF (maxConns <= 0) OR (maxLine <= 0) OR (maxHeader <= 0) OR (maxBody <= 0) THEN
			Fail("SetLimits: все пределы должны быть больше 0"); RETURN FALSE
		END;
		RETURN TRUE
	END CheckLimits;

	PROCEDURE CheckCompression (minLen, level: INTEGER): BOOLEAN;
	BEGIN
		IF mutNoCheck IN mutations THEN RETURN TRUE END;
		IF minLen < 0 THEN Fail("SetCompression: minLen меньше 0"); RETURN FALSE END;
		IF (level < 1) OR (level > 9) THEN Fail("SetCompression: level вне 1..9"); RETURN FALSE END;
		RETURN TRUE
	END CheckCompression;

	PROCEDURE CheckNonNeg (IN what: ARRAY OF CHAR; x: LONGINT): BOOLEAN;
	BEGIN
		IF ~(mutNoCheck IN mutations) & (x < 0) THEN Fail(what + ": значение меньше 0"); RETURN FALSE END;
		RETURN TRUE
	END CheckNonNeg;

	PROCEDURE CheckTimeouts (idleMs, ioMs: INTEGER): BOOLEAN;
	BEGIN
		IF mutNoCheck IN mutations THEN RETURN TRUE END;
		IF (idleMs <= 0) OR (ioMs <= 0) THEN Fail("SetTimeouts: сроки должны быть больше 0"); RETURN FALSE END;
		RETURN TRUE
	END CheckTimeouts;

	PROCEDURE Ready (): Server;
		VAR srv: Server;
	BEGIN
		srv := Target();
		IF mutCmdLost IN mutations THEN srv := NIL END;
		RETURN srv
	END Ready;

	PROCEDURE SetLimits* (maxConns, maxLine, maxHeader, maxBody: INTEGER);
		(** Команда: Main().SetLimits. Пример: WebServer.SetLimits(1000, 8192, 65536, 1048576) *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF (srv # NIL) & CheckLimits(maxConns, maxLine, maxHeader, maxBody) THEN srv.SetLimits(maxConns, maxLine, maxHeader, maxBody) END
	END SetLimits;

	PROCEDURE SetCompression* (minLen, level: INTEGER);
		(** Команда: Main().SetCompression; minLen >= 0 (0 — выключено), level 1..9. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF (srv # NIL) & CheckCompression(minLen, level) THEN srv.SetCompression(minLen, level) END
	END SetCompression;

	PROCEDURE SetAltSvc* (on: BOOLEAN; maSec: INTEGER);
		(** Команда: Main().SetAltSvc; maSec >= 0. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF (srv # NIL) & CheckNonNeg("SetAltSvc", maSec) THEN srv.SetAltSvc(on, maSec) END
	END SetAltSvc;

	PROCEDURE SetTimeouts* (idleMs, ioMs: INTEGER);
		(** Команда: Main().SetTimeouts; оба срока больше 0, мс. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF (srv # NIL) & CheckTimeouts(idleMs, ioMs) THEN srv.SetTimeouts(idleMs, ioMs) END
	END SetTimeouts;

	PROCEDURE SetH2c* (upgrade, prior: BOOLEAN);
		(** Команда: Main().SetH2c. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF srv # NIL THEN srv.SetH2c(upgrade, prior) END
	END SetH2c;

	PROCEDURE AllowEarlyUnsafe* (on: BOOLEAN);
		(** Команда: Main().AllowEarlyUnsafe. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF srv # NIL THEN srv.AllowEarlyUnsafe(on) END
	END AllowEarlyUnsafe;

	PROCEDURE SetTicketKeys* (stateless: BOOLEAN; rotationSec: INTEGER);
		(** Команда: Main().SetTicketKeys; rotationSec >= 0 (0 — без ротации). *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF (srv # NIL) & CheckNonNeg("SetTicketKeys", rotationSec) THEN srv.SetTicketKeys(stateless, rotationSec) END
	END SetTicketKeys;

	PROCEDURE RotateTicketKey*;
		(** Команда: Main().RotateTicketKey. *)
		VAR srv: Server;
	BEGIN
		srv := Ready();
		IF srv # NIL THEN srv.RotateTicketKey END
	END RotateTicketKey;

	(* параметры запуска *)

	PROCEDURE Par (IN key: ARRAY OF CHAR; VAR x: INTEGER; VAR seen, bad: BOOLEAN);
		(* --key=число: seen — задан; bad — не число (x не меняется) *)
		VAR s: ARRAY 32 OF CHAR; v, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN END;
		Strings.StringToInt(s, v, res);
		IF res # 0 THEN Fail("--" + key + "=" + s + ": не целое число"); bad := TRUE
		ELSE x := v; seen := TRUE END
	END Par;

	PROCEDURE ParBool (IN key: ARRAY OF CHAR; VAR b: BOOLEAN; VAR seen, bad: BOOLEAN);
		(* --key=0|1 *)
		VAR x: INTEGER; s0, b0: BOOLEAN;
	BEGIN
		s0 := FALSE; b0 := FALSE; x := 0;
		Par(key, x, s0, b0);
		IF b0 THEN bad := TRUE
		ELSIF s0 THEN
			IF (x = 0) OR (x = 1) THEN b := x = 1; seen := TRUE
			ELSE Fail("--" + key + ": ожидается 0 или 1"); bad := TRUE END
		END
	END ParBool;

	PROCEDURE ApplyParams (srv: Server);
		(* Группа параметров (как один метод Set…) применяется целиком или не применяется: неверное значение — cfgError *)
		VAR a, b, c, d: INTEGER; p, q: BOOLEAN; seen, bad: BOOLEAN;
	BEGIN
		cfgError := "";
		a := srv.maxConns; b := srv.maxLine; c := srv.maxHeader; d := srv.maxBody; seen := FALSE; bad := FALSE;
		Par("WEB_MAXCONNS", a, seen, bad); Par("WEB_MAXLINE", b, seen, bad);
		Par("WEB_MAXHEADER", c, seen, bad); Par("WEB_MAXBODY", d, seen, bad);
		IF seen & ~bad & CheckLimits(a, b, c, d) THEN srv.SetLimits(a, b, c, d) END;

		a := srv.cmpMin; b := srv.cmpLevel; IF b = 0 THEN b := 6 END; seen := FALSE; bad := FALSE;
		Par("WEB_CMPMIN", a, seen, bad); Par("WEB_CMPLEVEL", b, seen, bad);
		IF seen & ~bad & CheckCompression(a, b) THEN srv.SetCompression(a, b) END;

		p := srv.altOn; a := srv.altMa; seen := FALSE; bad := FALSE;
		ParBool("WEB_ALTSVC", p, seen, bad); Par("WEB_ALTMA", a, seen, bad);
		IF seen & ~bad & CheckNonNeg("--WEB_ALTMA", a) THEN srv.SetAltSvc(p, a) END;

		a := SHORT(srv.idleMs); b := SHORT(srv.ioMs); seen := FALSE; bad := FALSE;
		Par("WEB_IDLEMS", a, seen, bad); Par("WEB_IOMS", b, seen, bad);
		IF seen & ~bad & CheckTimeouts(a, b) THEN srv.SetTimeouts(a, b) END;

		p := srv.h2cUp; q := srv.h2cPrior; seen := FALSE; bad := FALSE;
		ParBool("WEB_H2CUP", p, seen, bad); ParBool("WEB_H2CPRIOR", q, seen, bad);
		IF seen & ~bad THEN srv.SetH2c(p, q) END;

		p := srv.earlyUnsafe; seen := FALSE; bad := FALSE;
		ParBool("WEB_EARLYUNSAFE", p, seen, bad);
		IF seen & ~bad THEN srv.AllowEarlyUnsafe(p) END;

		p := srv.tkOn; a := SHORT(srv.tkRot); seen := FALSE; bad := FALSE;
		ParBool("WEB_TICKETS", p, seen, bad); Par("WEB_TICKETROT", a, seen, bad);
		IF seen & ~bad & CheckNonNeg("--WEB_TICKETROT", a) THEN srv.SetTicketKeys(p, a) END
	END ApplyParams;

BEGIN
	Kernel.AddUnloadGuard(Guard);
	h2pref := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX
CLOSE
	Kernel.RemoveUnloadGuard(Guard)
END WebServer.
