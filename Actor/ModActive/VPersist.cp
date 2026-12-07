MODULE ActorVPersist;
(** Персистентный актор на ядре ActorV (ADR 0105; продолжает ActorPersist, удалённый ADR 0091).

	Состояние актора — журнал событий и снимки. Обработчик команды не меняет
	состояние сам: он записывает событие (Persist), и только затем состояние
	меняет Apply. Apply — чистое изменение состояния без писем и записей; его же
	зовёт восстановление. Поэтому состояние после перезапуска равно состоянию до
	него: снимок (если есть) плюс события после снимка, применённые тем же Apply.

	Событие — запись без указателей, расширение Event (то есть ActorV.Msg:
	раскладка одинакова на i386 и amd64, длина не больше ActorV.maxMsg). В журнал
	событие идёт кадром: длина имени типа, имя «Модуль.Тип» по два байта на знак
	и байты записи (ActorV.Pack). Восстановление по имени находит тип
	(Kernel.ThisType) и разбирает кадр в Apply. Тип события, которого нет в
	образе или который не расширяет Event, кадр не читается — decodeTrap.
	Версии кадра (ADR 0125): кадр начинается с целого -v, v — версия раскладки кадра (сейчас frameVersion = 1), за ним
	длина имени, имя и запись. Кадр прежней раскладки (версия 0) начинается сразу с длины имени (положительной) и
	читается как раньше; кадр версии, которой этот модуль не знает (v > frameVersion), не читается, и причина —
	whyVersion (lastWhy, Why) — называет версию. Новое поле события — по-прежнему новый тип события.

	Версии типов событий (ADR 0130). Новая раскладка события — новый тип (ИмяV2); старый тип остаётся в образе, пока в
	журнале есть его кадры, а перевод старого в новый регистрирует Upgrade: Converter получает старую запись и заполняет
	новую. Decode (а с ним Apply, Restore, читатель Read) переводит кадр старого типа в новый до того, как его увидит
	состояние: Apply знает только последний тип. Цепочка V1 -> V2 -> V3 идёт переводом за переводом (не больше maxUpgrades
	подряд, цикл — отказ whyUpgrade); отказ Converter тоже whyUpgrade. Журнал не переписывается: старые кадры читаются
	переводом каждый раз, новые события пишутся новым типом. Upgrade зовут при загрузке модуля, до первого актора:
	таблица читается без замка.

	Состояние — расширение State (запись с указателями допустима: вид актора
	«в куче»). Актор создаётся процедурой Spawn с Config: журнал (NIL —
	ActorJournal.dir), имя потока (обязательно), частота снимков, свежесть.
	Config отдаётся в State.Init и после каждого перезапуска.

	Запись идёт через ActorJournal.Submit: журнал отвечает сразу (память, файл,
	Kv) или позже (журнал поверх Raft — после фиксации большинством). Ответил
	сразу — Persist применяет событие и зовёт Persisted до возврата. Ответит
	позже — Persist возвращается сразу, событие применяется, когда придёт ответ
	(письмо актору самому себе), и тогда же зовётся Persisted; до ответа актор не
	берёт новых писем: каждое пришедшее откладывается (ActorV.Stash) и после
	ответа возвращается в начало ящика. Отвечать на команду поэтому надо в
	Persisted, где Origin — отправитель команды и номер запроса (Reply); состояние
	там уже включает событие; код после Persist видит новое состояние только при
	ответе сразу.

	Восстановление идёт в обработке Started — и после создания, и после
	перезапуска надзором: ActorJournal.Replay отдаёт снимок и события после него.
	Письма, пришедшие до конца восстановления, откладываются так же. Конец
	восстановления обработчик узнаёт письмом ReplayComplete (записью, не письмом
	из ящика: ActorV.Sender к ней звать нельзя).

	Отказы. Запись, получившая conflict (поток дописал кто-то другой), трапует
	conflictTrap; ошибка среды или неизвестный итог — storeTrap; кадр, который не
	читается, — decodeTrap. Событие при этом не применено. Трап — отказ актора,
	его судьбу решает надзор ActorV (стратегия родителя или корня): restart
	перечитывает журнал; письма, отложенные до трапа, остаются отложенными и
	возвращаются в ящик по окончании восстановления.

	Ответ журнала приходит письмом в ящик актора. Ящик с пределом
	(ActorV.SetCapacity) может его не принять — тогда актор ждёт вечно; журналу с
	ответом позже нужен ящик без предела.

	Свежесть. Актор с Config.fresh = TRUE перед каждым пользовательским письмом
	спрашивает у журнала последний номер потока (SubmitLast) и, если поток ушёл
	вперёд, догоняет его чтением (Replay). Письмо ждёт ответа в отложенных. Так
	ответ, в том числе повтор команды, не может быть старше подтверждённой записи:
	у журнала поверх Raft Last идёт через ReadIndex, и отрезанная от большинства
	копия не отвечает вовсе (storeTrap). Цена — один запрос к журналу на письмо.

	Автор события в метаданных (Meta.author) — адрес отправителя команды
	«узел.вид.ячейка.поколение», без отправителя — адрес самого актора.

	Небезопасный код (SYSTEM) — только разбор кадра в запись события. Нити: актор
	исполняется не больше чем на одной нити сразу; журнал отвечает письмом, а
	письмо можно заказать с любой нити. *)

	IMPORT S := SYSTEM, Kernel, ActorV, ActorJournal;

	CONST
		conflictTrap* = 70;	(** ожидаемый номер не совпал: поток дописан другим *)
		storeTrap* = 71;	(** ошибка хранилища *)
		decodeTrap* = 72;	(** кадр не читается: тип не найден, не событие, не та длина *)
		encodeTrap* = 73;	(** Persist: событие не кодируется (указатель в записи, длина) *)
		(** переключатели мутаций — только для тестов *)
		mutNoStash* = 0;	(** письмо, пришедшее во время записи, обрабатывается, не дожидаясь ответа журнала *)
		mutNoFresh* = 1;	(** fresh: письмо обрабатывается без проверки свежести состояния *)
		mutKeepOnConflict* = 2;	(** конфликт журнала не останавливает актора: событие применяется и подтверждается *)
		mutNoCatchUp* = 3;	(** Last видит отставший поток, но догона нет: ответ по старому состоянию *)
		mutAnyVersion* = 4;	(** версия кадра не проверяется: кадр новее известной читается как текущая раскладка *)
		mutNoUpgrade* = 5;	(** перевод старых типов событий не применяется: состояние получает старый тип *)

		kEvent = 0; kSnap = 1; kReplay = 2; kLast = 3; kRefresh = 4;	(* вид запроса *)
		nameMax = 2 * Kernel.nameLen;
		frameVersion* = 1;	(** версия раскладки кадра, которую пишет Put; читаются 0 (прежняя, без номера) и она сама *)
		(** причины отказа читать кадр (lastWhy, Why) *)
		whyNone* = 0; whyShort* = 1; whyName* = 2; whyType* = 3; whySize* = 4; whyVersion* = 5; whyUpgrade* = 6;
		maxUpgrades* = 16;	(** переводов типов в таблице и подряд в одной цепочке *)
		(** итог Upgrade *)
		upOk* = 0; upBadType* = 1; upFull* = 2;
		frameMax* = 8 + 2 * nameMax + ActorV.maxMsg;	(** наибольший кадр события или снимка, байт *)

	TYPE
		(** Событие и снимок: запись без указателей, расширение этого типа. *)
		Event* = ABSTRACT RECORD (ActorV.Msg) END;

		Probe = RECORD (Event) END;

		(** Перевод старого типа события в новый: old — запись старого типа, new — нулевая запись нового (тип — тот, что
			назван в Upgrade). FALSE — запись не переводится (отказ whyUpgrade). Без писем, записей и выделений. *)
		Converter* = PROCEDURE (IN old: Event; VAR new: Event): BOOLEAN;

		(** Письмо обработчику после восстановления; в ящик не кладётся. *)
		ReplayComplete* = RECORD (ActorV.Msg) END;

		Written = RECORD (ActorV.Msg) id: INTEGER END;	(* ответ журнала, пришедший позже *)
		Arg = RECORD (ActorV.Msg) END;

		(** Откуда пришла команда: отправитель и номер запроса (0 — обычное письмо). *)
		Origin* = RECORD
			from-: ActorV.Ref;
			rid-: INTEGER
		END;

		(** Кадр события или снимка: заполняется Put. *)
		Frame* = RECORD
			len-: INTEGER;
			b*: ARRAY frameMax OF BYTE
		END;

		(** Параметры создания актора. *)
		Config* = POINTER TO RECORD
			journal*: ActorJournal.Journal;	(** NIL — ActorJournal.dir *)
			stream*: ActorJournal.Name;	(** поток журнала; обязателен *)
			snapEvery*: INTEGER;	(** снимок каждые snapEvery событий; 0 — только по SaveSnapshot *)
			fresh*: BOOLEAN	(** перед каждым письмом сверять seq с последним номером потока (Last) и догонять *)
		END;

		Buf = POINTER TO ARRAY OF LONGINT;	(* запись события: выровнена по 8 *)
		Req = POINTER TO ReqDesc;

		(* событие, принятое Replay до ответа *)
		Rec = POINTER TO RECORD m: ActorJournal.Meta; b: ActorJournal.Bytes; len: INTEGER; next: Rec END;

		ReqDesc = RECORD (ActorJournal.Request)
			id: INTEGER;
			self: ActorV.Ref;	(* кому придёт ответ *)
			org: Origin;
			kind: INTEGER;
			sa, st: S.ADDRESS;	(* состояние актора и его тип: пока идёт вызов журнала, ответ применяется сразу *)
			lastSeq: LONGINT;	(* ответ SubmitLast *)
			meta: ActorJournal.Meta;
			data: ActorJournal.Bytes; len: INTEGER;
			calling, done, bad, hasSnap: BOOLEAN;	(* calling — идёт вызов журнала *)
			res: INTEGER;
			snapSeq: LONGINT; snap: ActorJournal.Bytes; snapLen: INTEGER;
			first, last: Rec;
			next: Req;
			dec: Buf
		END;

		(** Состояние персистентного актора. Наследник реализует Apply и Handle. *)
		State* = ABSTRACT RECORD (ActorV.State)
			seq-: LONGINT;	(** номер последнего применённого события *)
			checked-: BOOLEAN;	(** отложенное письмо уже прошло проверку свежести *)
			recovering-: BOOLEAN;
			cfg: Config;
			req: Req;	(* запрос у журнала без ответа; NIL — нет *)
			head, tail: Req;	(* запросы, ждущие за ним *)
			nev: INTEGER	(* событий в req и в очереди *)
		END;

		(** Посетитель событий потока (читатель-представление, CQRS). *)
		Visitor* = POINTER TO ABSTRACT RECORD END;

		Replayer = POINTER TO RECORD (ActorJournal.Sink)
			v: Visitor; res: INTEGER; last: LONGINT; dec: Buf
		END;

	VAR
		mutations*: SET;	(** включённые мутации; пусто в рабочем пути *)
		replayComplete: ReplayComplete; probe: Probe;
		eventBase: Kernel.Type;
		lastWhy-: INTEGER;	(** причина последнего отказа читать кадр (whyNone — отказов не было); для диагностики, не для выбора пути *)
		lastBadVersion-: INTEGER;	(** версия кадра, отвергнутого последним с whyVersion *)
		idLock, nextId: INTEGER;
		upFrom, upTo: ARRAY maxUpgrades OF Kernel.Type; upConv: ARRAY maxUpgrades OF Converter; nUp: INTEGER;

	PROCEDURE (VAR s: State) Apply* (IN e: Event; IN m: ActorJournal.Meta), NEW, ABSTRACT;
	(** Пост: состояние s изменено событием e (m — его метаданные). Без писем, записей и трапов. *)

	PROCEDURE (VAR s: State) Handle* (IN self: ActorV.Ref; IN m: ActorV.Msg), NEW, ABSTRACT;
	(** Обработчик команд; первым получает ReplayComplete, Started не получает. *)

	PROCEDURE (VAR s: State) Persisted* (IN self: ActorV.Ref; IN e: Event; IN m: ActorJournal.Meta; IN o: Origin),
		NEW, EMPTY;
	(** После записи: e записано, применено, s.seq = m.seq. o — откуда пришла команда, записавшая e (Reply).
		Здесь отвечают на команду; можно звать PersistFor. *)

	PROCEDURE (VAR s: State) Snapshot* (VAR f: Frame), NEW, EMPTY;
	(** Пост: f — снимок состояния (Put записи расширения Event), либо f.len = 0 — снимка нет. *)

	PROCEDURE (VAR s: State) Restore* (IN e: Event), NEW, EMPTY;
	(** Пост: состояние s взято из e — записи, прочитанной из снимка. *)

	PROCEDURE (v: Visitor) Visit* (IN e: Event; IN m: ActorJournal.Meta), NEW, ABSTRACT;
	(** Пост: событие e (с метаданными m) учтено. *)

	PROCEDURE (VAR s: State) Busy* (): BOOLEAN, NEW;
	(** Пост: идёт восстановление или запись без ответа журнала — новые письма откладываются. *)
	BEGIN
		RETURN s.recovering OR (s.req # NIL)
	END Busy;

	(* --- кадр ----------------------------------------------------------------------------------- *)

	PROCEDURE TypeName (t: Kernel.Type; OUT full: ARRAY OF CHAR);
		VAR mn, tn: Kernel.Name; i, j: INTEGER;
	BEGIN
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		j := 0; i := 0; WHILE mn[i] # 0X DO full[j] := mn[i]; INC(i); INC(j) END;
		full[j] := "."; INC(j); i := 0; WHILE tn[i] # 0X DO full[j] := tn[i]; INC(i); INC(j) END; full[j] := 0X
	END TypeName;

	PROCEDURE Put* (VAR f: Frame; IN e: Event): BOOLEAN;
	(** Пост: TRUE — в f кадр события e (f.len > 0); FALSE — запись не кодируется (указатель, раскладка, длина),
		f.len = 0. Подробность отказа — ActorV.lastRes. *)
		VAR t: Kernel.Type; full: ARRAY nameMax OF CHAR; n, i, at, len: INTEGER; c: CHAR;
	BEGIN
		f.len := 0;
		t := Kernel.TypeOf(e); TypeName(t, full); n := LEN(full$);
		S.PUT(S.ADR(f.b[0]), -frameVersion); S.PUT(S.ADR(f.b[0]) + 4, n);
		FOR i := 0 TO n - 1 DO c := full[i]; S.PUT(S.ADR(f.b[0]) + 8 + 2 * i, c) END;
		at := 8 + 2 * n;
		IF ~ActorV.Pack(e, f.b, at, len) THEN RETURN FALSE END;
		f.len := at + len;
		RETURN TRUE
	END Put;

	PROCEDURE FindType (IN full: ARRAY OF CHAR): Kernel.Type;
	(* "Модуль.Тип" -> описатель события или NIL *)
		VAR mn, tn: Kernel.Name; i, j, dot: INTEGER; m: Kernel.Module; t: Kernel.Type;
	BEGIN
		dot := -1; i := 0; WHILE full[i] # 0X DO IF full[i] = "." THEN dot := i END; INC(i) END;
		IF (dot <= 0) OR (dot >= LEN(mn)) OR (i - dot >= LEN(tn)) THEN RETURN NIL END;
		FOR j := 0 TO dot - 1 DO mn[j] := full[j] END; mn[dot] := 0X;
		j := 0; i := dot + 1; WHILE full[i] # 0X DO tn[j] := full[i]; INC(i); INC(j) END; tn[j] := 0X;
		m := Kernel.ThisMod(mn); IF m = NIL THEN RETURN NIL END;
		t := Kernel.ThisType(m, tn);
		IF (t = NIL) OR (Kernel.LevelOf(t) < 2) OR (t.base[1] # eventBase) OR (t.size > ActorV.maxMsg) THEN RETURN NIL END;
		RETURN t
	END FindType;

	PROCEDURE Upgrade* (IN old, new: Event; conv: Converter; OUT res: INTEGER);
	(** Тип записи old переводится в тип записи new процедурой conv (old и new — образцы, любые значения этих типов). Тот же
		old второй раз — перевод заменяется. Пред: conv # NIL — 20. Пост: res = upOk; upBadType — типы одинаковы или не события
		(или длиннее ActorV.maxMsg); upFull — таблица на maxUpgrades переводов полна. *)
		VAR a, b: Kernel.Type; i: INTEGER;
	BEGIN
		ASSERT(conv # NIL, 20);
		a := Kernel.TypeOf(old); b := Kernel.TypeOf(new);
		IF (a = b) OR (Kernel.LevelOf(a) < 2) OR (a.base[1] # eventBase) OR (a.size > ActorV.maxMsg)
			OR (Kernel.LevelOf(b) < 2) OR (b.base[1] # eventBase) OR (b.size > ActorV.maxMsg) THEN res := upBadType; RETURN END;
		i := 0; WHILE (i < nUp) & (upFrom[i] # a) DO INC(i) END;
		IF (i = nUp) & (nUp = maxUpgrades) THEN res := upFull; RETURN END;
		upFrom[i] := a; upTo[i] := b; upConv[i] := conv;
		IF i = nUp THEN INC(nUp) END;
		res := upOk
	END Upgrade;

	PROCEDURE Why* (code: INTEGER; OUT text: ARRAY OF CHAR);
	(** Пост: text — причина отказа читать кадр словами (по-русски; для журнала и трапа). *)
	BEGIN
		CASE code OF
		| whyNone: text := "отказа не было"
		| whyShort: text := "кадр короче заголовка"
		| whyName: text := "длина имени типа в кадре неверна"
		| whyType: text := "тип события не найден в образе или не расширяет Event"
		| whySize: text := "запись длиннее типа события"
		| whyVersion: text := "версия кадра новее, чем знает этот модуль"
		| whyUpgrade: text := "перевод старого типа события в новый отказал или зациклился"
		ELSE text := "неизвестная причина"
		END
	END Why;

	PROCEDURE FrameVersion* (IN b: ARRAY OF BYTE; len: INTEGER): INTEGER;
	(** Пост: версия раскладки кадра b[0..len-1]: 0 — прежняя, без номера; v >= 1 — с номером; -1 — кадр короче заголовка. *)
		VAR n: INTEGER;
	BEGIN
		IF len < 4 THEN RETURN -1 END;
		S.GET(S.ADR(b[0]), n);
		IF n < 0 THEN RETURN -n ELSE RETURN 0 END
	END FrameVersion;

	PROCEDURE Refuse (why: INTEGER): BOOLEAN;
	BEGIN
		lastWhy := why; RETURN FALSE
	END Refuse;

	PROCEDURE Upgraded (VAR dec: Buf; VAR t: Kernel.Type): BOOLEAN;
	(* Запись типа t в dec переводится по таблице Upgrade, пока для её типа есть перевод. Пост: TRUE — в dec запись
		последнего типа t; иначе t = NIL, lastWhy = whyUpgrade. Выделяет буфер только для переведённой записи. *)
		VAR i, hops: INTEGER; nb: Buf;
	BEGIN
		hops := 0;
		LOOP
			i := 0; WHILE (i < nUp) & (upFrom[i] # t) DO INC(i) END;
			IF i = nUp THEN RETURN TRUE END;
			IF hops >= maxUpgrades THEN t := NIL; RETURN Refuse(whyUpgrade) END;
			NEW(nb, upTo[i].size DIV 8 + 2);
			IF ~upConv[i](S.THISRECORD(S.ADR(dec[0]), S.VAL(S.ADDRESS, t)),
				S.THISRECORD(S.ADR(nb[0]), S.VAL(S.ADDRESS, upTo[i]))) THEN t := NIL; RETURN Refuse(whyUpgrade) END;
			dec := nb; t := upTo[i]; INC(hops)
		END
	END Upgraded;

	PROCEDURE Decode (VAR dec: Buf; IN b: ARRAY OF BYTE; len: INTEGER; OUT t: Kernel.Type): BOOLEAN;
	(* Пост: TRUE — запись события лежит в dec (выровнена, хвост — нули), t — её тип; иначе lastWhy — причина. *)
		VAR n, i, at, body, ver, hdr: INTEGER; c: CHAR; full: ARRAY nameMax OF CHAR; a: S.ADDRESS;
	BEGIN
		t := NIL;
		IF len < 4 THEN RETURN Refuse(whyShort) END;
		a := S.ADR(b[0]); S.GET(a, n);
		IF n < 0 THEN
			ver := -n;
			IF (ver > frameVersion) & ~(mutAnyVersion IN mutations) THEN lastBadVersion := ver; RETURN Refuse(whyVersion) END;
			IF len < 8 THEN RETURN Refuse(whyShort) END;
			S.GET(a + 4, n); hdr := 8
		ELSE ver := 0; hdr := 4
		END;
		IF (n <= 0) OR (n >= nameMax) OR (hdr + 2 * n > len) THEN RETURN Refuse(whyName) END;
		FOR i := 0 TO n - 1 DO S.GET(a + hdr + 2 * i, c); full[i] := c END;
		full[n] := 0X;
		t := FindType(full);
		IF t = NIL THEN RETURN Refuse(whyType) END;
		at := hdr + 2 * n; body := len - at;
		IF body > t.size THEN t := NIL; RETURN Refuse(whySize) END;
		IF (dec = NIL) OR (LEN(dec^) * 8 < t.size) THEN NEW(dec, t.size DIV 8 + 2) END;
		FOR i := 0 TO LEN(dec^) - 1 DO dec[i] := 0 END;
		IF body > 0 THEN S.MOVE(a + at, S.ADR(dec[0]), body) END;
		IF (nUp > 0) & ~(mutNoUpgrade IN mutations) THEN RETURN Upgraded(dec, t) END;
		RETURN TRUE
	END Decode;

	PROCEDURE Copy (IN data: ARRAY OF BYTE; len: INTEGER): ActorJournal.Bytes;
		VAR b: ActorJournal.Bytes; i: INTEGER;
	BEGIN
		NEW(b, MAX(len, 1)); FOR i := 0 TO len - 1 DO b[i] := data[i] END;
		RETURN b
	END Copy;

	(* --- помощники ------------------------------------------------------------------------------ *)

	PROCEDURE (VAR s: State) Stream (OUT st: ActorJournal.Name), NEW;
	BEGIN
		st := s.cfg.stream$
	END Stream;

	PROCEDURE (VAR s: State) J (): ActorJournal.Journal, NEW;
	BEGIN
		IF s.cfg.journal # NIL THEN RETURN s.cfg.journal ELSE RETURN ActorJournal.dir END
	END J;

	PROCEDURE PutInt (VAR str: ARRAY OF CHAR; VAR n: INTEGER; x: INTEGER);
		VAR d: ARRAY 12 OF CHAR; k: INTEGER;
	BEGIN
		IF x < 0 THEN x := 0 END;
		k := 0; REPEAT d[k] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(k) UNTIL x = 0;
		WHILE (k > 0) & (n < LEN(str) - 1) DO DEC(k); str[n] := d[k]; INC(n) END;
		str[n] := 0X
	END PutInt;

	PROCEDURE Author (IN r: ActorV.Ref; OUT a: ActorJournal.Name);
	(* «узел.вид.ячейка.поколение» *)
		VAR n: INTEGER;
	BEGIN
		n := 0; a[0] := 0X;
		PutInt(a, n, r.node); a[n] := "."; INC(n); PutInt(a, n, r.kind); a[n] := "."; INC(n);
		PutInt(a, n, r.i); a[n] := "."; INC(n); PutInt(a, n, r.gen)
	END Author;

	PROCEDURE NewId (): INTEGER;
		VAR id: INTEGER;
	BEGIN
		ActorV.SpinLock(idLock);
		nextId := nextId MOD 40000000H + 1; id := nextId;
		ActorV.SpinUnlock(idLock);
		RETURN id
	END NewId;

	PROCEDURE NoOrigin* (OUT o: Origin);
	(** Пост: o — «ниоткуда»: без отправителя, не запрос. *)
	BEGIN
		ActorV.Clear(o.from); o.rid := 0
	END NoOrigin;

	PROCEDURE OriginOf* (IN m: ActorV.Msg; OUT o: Origin);
	(** Пред: m — письмо, которое сейчас в Receive/Handle — 20 (как ActorV.Sender). Пост: откуда пришло m. *)
	BEGIN
		ActorV.Sender(m, o.from); o.rid := ActorV.RequestId(m)
	END OriginOf;

	PROCEDURE Reply* (IN self: ActorV.Ref; IN o: Origin; IN answer: ActorV.Msg): BOOLEAN;
	(** Ответ на команду, записавшую событие: запрос — ответом (ActorV.ReplyTo), обычное письмо — письмом
		отправителю от self; без отправителя — FALSE. *)
	BEGIN
		IF o.from.kind = 0 THEN RETURN FALSE END;
		IF o.rid # 0 THEN RETURN ActorV.ReplyTo(o.from, o.rid, answer) END;
		RETURN ActorV.TellFrom(o.from, answer, self)
	END Reply;

	(* --- запрос к журналу ------------------------------------------------------------------------ *)

	PROCEDURE ApplyAt (VAR s: State; r: Req; IN m: ActorJournal.Meta; IN body: ARRAY OF BYTE; len: INTEGER);
	(* Кадр события — в Apply; не читается — r.bad. *)
		VAR t: Kernel.Type;
	BEGIN
		IF (r.kind = kRefresh) & (m.seq <= s.seq) THEN RETURN END;	(* догон: уже применённое пропускается *)
		IF ~Decode(r.dec, body, len, t) THEN r.bad := TRUE
		ELSE s.Apply(S.THISRECORD(S.ADR(r.dec[0]), S.VAL(S.ADDRESS, t)), m); s.seq := m.seq
		END
	END ApplyAt;

	PROCEDURE RestoreAt (VAR s: State; r: Req; seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER);
		VAR t: Kernel.Type;
	BEGIN
		IF (r.kind = kRefresh) & (seq <= s.seq) THEN RETURN END;
		IF ~Decode(r.dec, data, len, t) THEN r.bad := TRUE
		ELSE s.seq := seq; s.Restore(S.THISRECORD(S.ADR(r.dec[0]), S.VAL(S.ADDRESS, t)))	(* Restore видит номер снимка *)
		END
	END RestoreAt;

	PROCEDURE (r: Req) Event (IN m: ActorJournal.Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(* во время вызова журнала — применить сразу; позже — запомнить: актор применит по ответу *)
		VAR x: Rec;
	BEGIN
		IF r.bad THEN RETURN FALSE END;
		IF r.calling THEN ApplyAt(S.THISRECORD(r.sa, r.st), r, m, body, len)
		ELSE
			NEW(x); x.m := m; x.b := Copy(body, len); x.len := len;
			IF r.last = NIL THEN r.first := x ELSE r.last.next := x END;
			r.last := x
		END;
		RETURN ~r.bad
	END Event;

	PROCEDURE (r: Req) Snapshot (seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF r.calling THEN RestoreAt(S.THISRECORD(r.sa, r.st), r, seq, data, len)
		ELSE r.hasSnap := TRUE; r.snapSeq := seq; r.snap := Copy(data, len); r.snapLen := len
		END
	END Snapshot;

	PROCEDURE (r: Req) Done (res: INTEGER);
		VAR w: Written; ok: BOOLEAN;
	BEGIN
		r.res := res; r.done := TRUE;
		IF ~r.calling THEN w.id := r.id; ok := ActorV.Tell(r.self, w) END
	END Done;

	PROCEDURE (r: Req) Last (seq: LONGINT);
	BEGIN
		r.lastSeq := seq
	END Last;

	PROCEDURE (VAR s: State) NewReq (IN self: ActorV.Ref; kind: INTEGER): Req, NEW;
		VAR r: Req;
	BEGIN
		NEW(r);
		r.id := NewId(); r.self := self; r.kind := kind; NoOrigin(r.org);
		r.sa := S.ADR(s); r.st := S.VAL(S.ADDRESS, Kernel.TypeOf(s));
		r.res := ActorJournal.ok;
		RETURN r
	END NewReq;

	(* --- восстановление ------------------------------------------------------------------------- *)

	PROCEDURE (VAR s: State) Recovered (IN self: ActorV.Ref; r: Req), NEW;
	(* Ответ Replay: применить запомненное, сообщить обработчику ReplayComplete. *)
		VAR x: Rec;
	BEGIN
		s.req := NIL;
		IF r.hasSnap THEN RestoreAt(s, r, r.snapSeq, r.snap^, r.snapLen) END;
		x := r.first;
		WHILE (x # NIL) & ~r.bad DO ApplyAt(s, r, x.m, x.b^, x.len); x := x.next END;
		IF r.res # ActorJournal.ok THEN HALT(storeTrap) END;
		IF r.bad THEN HALT(decodeTrap) END;
		s.recovering := FALSE;
		s.Handle(self, replayComplete)
	END Recovered;

	PROCEDURE (VAR s: State) Recover (IN self: ActorV.Ref), NEW;
	(* Пост: Replay начат; ответил сразу — состояние = снимок + события после него. *)
		VAR r: Req; st: ActorJournal.Name;
	BEGIN
		s.seq := 0; s.recovering := TRUE; s.head := NIL; s.tail := NIL; s.nev := 0; s.checked := FALSE;
		r := s.NewReq(self, kReplay); s.req := r;
		s.Stream(st);
		r.calling := TRUE; s.J().Replay(st, r); r.calling := FALSE;
		IF r.done THEN s.Recovered(self, r) END
	END Recover;

	(* --- свежесть ------------------------------------------------------------------------------- *)

	PROCEDURE (VAR s: State) Refreshed (IN self: ActorV.Ref; r: Req), NEW;
	(* Ответ Replay для догона: применить недостающие события, письмо — дальше. *)
		VAR x: Rec;
	BEGIN
		s.req := NIL;
		IF ~r.bad & r.hasSnap & (r.snapSeq > s.seq) THEN RestoreAt(s, r, r.snapSeq, r.snap^, r.snapLen) END;
		x := r.first;
		WHILE (x # NIL) & ~r.bad DO
			IF x.m.seq > s.seq THEN ApplyAt(s, r, x.m, x.b^, x.len) END;
			x := x.next
		END;
		IF r.res # ActorJournal.ok THEN HALT(storeTrap) END;
		IF r.bad THEN HALT(decodeTrap) END;
		s.checked := TRUE
	END Refreshed;

	PROCEDURE (VAR s: State) Checked (IN self: ActorV.Ref; r: Req), NEW;
	(* Ответ Last: если поток ушёл вперёд, догнать его чтением через журнал. *)
		VAR r2: Req; st: ActorJournal.Name;
	BEGIN
		s.req := NIL;
		IF r.res # ActorJournal.ok THEN HALT(storeTrap) END;
		IF (r.lastSeq > s.seq) & ~(mutNoCatchUp IN mutations) THEN
			r2 := s.NewReq(self, kRefresh); s.req := r2;
			s.Stream(st); r2.calling := TRUE; s.J().Replay(st, r2); r2.calling := FALSE;
			IF r2.done THEN s.Refreshed(self, r2) END
		ELSE s.checked := TRUE
		END
	END Checked;

	PROCEDURE (VAR s: State) Check (IN self: ActorV.Ref), NEW;
	(* Начать проверку свежести; отложенное письмо вернётся после ответа. *)
		VAR r: Req; st: ActorJournal.Name;
	BEGIN
		r := s.NewReq(self, kLast); s.req := r;
		s.Stream(st); r.calling := TRUE; s.J().SubmitLast(st, r); r.calling := FALSE;
		IF r.done THEN s.Checked(self, r) END
	END Check;

	(* --- запись --------------------------------------------------------------------------------- *)

	PROCEDURE^ (VAR s: State) SaveSnapshot* (IN self: ActorV.Ref), NEW;

	PROCEDURE (VAR s: State) Complete (IN self: ActorV.Ref; r: Req), NEW;
	(* Ответ журнала на запись r: применить событие и позвать Persisted; отказ — трап. *)
		VAR t: Kernel.Type;
	BEGIN
		s.req := NIL;
		IF r.kind = kSnap THEN
			IF r.res # ActorJournal.ok THEN HALT(storeTrap) END
		ELSE
			DEC(s.nev);
			IF r.res = ActorJournal.conflict THEN
				IF mutKeepOnConflict IN mutations THEN r.res := ActorJournal.ok ELSE HALT(conflictTrap) END
			ELSIF r.res # ActorJournal.ok THEN HALT(storeTrap)
			END;
			IF ~Decode(r.dec, r.data^, r.len, t) THEN HALT(decodeTrap) END;
			s.Apply(S.THISRECORD(S.ADR(r.dec[0]), S.VAL(S.ADDRESS, t)), r.meta); s.seq := r.meta.seq;
			s.Persisted(self, S.THISRECORD(S.ADR(r.dec[0]), S.VAL(S.ADDRESS, t)), r.meta, r.org);
			IF (s.cfg.snapEvery > 0) & (s.seq MOD s.cfg.snapEvery = 0) THEN s.SaveSnapshot(self) END
		END
	END Complete;

	PROCEDURE (VAR s: State) Next (IN self: ActorV.Ref), NEW;
	(* Отдать журналу ждущие запросы по одному; ответивших сразу — завершить. *)
		VAR r: Req; st: ActorJournal.Name; j: ActorJournal.Journal;
	BEGIN
		j := s.J();
		WHILE (s.req = NIL) & (s.head # NIL) DO
			r := s.head; s.head := r.next; IF s.head = NIL THEN s.tail := NIL END; r.next := NIL;
			s.req := r; s.Stream(st);
			r.calling := TRUE;
			IF r.kind = kSnap THEN j.SubmitSnapshot(st, r.meta.seq, r.data^, r.len, r)
			ELSE j.Submit(st, r.meta.seq - 1, r.meta, r.data^, r.len, r)
			END;
			r.calling := FALSE;
			IF r.done THEN s.Complete(self, r) END
		END
	END Next;

	PROCEDURE (VAR s: State) Enqueue (IN self: ActorV.Ref; r: Req), NEW;
	BEGIN
		IF s.tail = NIL THEN s.head := r ELSE s.tail.next := r END;
		s.tail := r;
		s.Next(self)
	END Enqueue;

	PROCEDURE (VAR s: State) SaveSnapshot* (IN self: ActorV.Ref), NEW;
	(** Пред: вызов из обработчика s (не проверяется); s.seq > 0 — 20.
		Пост: снимок состояния после события seq (State.Snapshot) отдан журналу после ждущих записей;
		State.Snapshot не дал кадра — ничего; отказ журнала — трап storeTrap (по его ответу). *)
		VAR r: Req; f: Frame;
	BEGIN
		ASSERT(s.seq > 0, 20);
		f.len := 0; s.Snapshot(f);
		IF f.len = 0 THEN RETURN END;
		r := s.NewReq(self, kSnap); r.meta.seq := s.seq;
		r.data := Copy(f.b, f.len); r.len := f.len;
		s.Enqueue(self, r)
	END SaveSnapshot;

	PROCEDURE (VAR s: State) PersistFor* (IN self: ActorV.Ref; IN o: Origin; IN e: Event; cause: LONGINT), NEW;
	(** Записать событие и применить его; o — откуда пришла команда (Origin из Persisted или OriginOf).
		Пред: вызов из обработчика s (не проверяется); событие кодируется (Put) — иначе трап encodeTrap.
		Пост: e отдано журналу в поток cfg.stream с номером seq + 1 + число событий, ещё ждущих ответа, автором —
		отправителем команды (без отправителя — self), причиной cause и временем записи. По ответу журнала:
		Apply(e), seq увеличен, Persisted, снимок, если seq делится на snapEvery. Журнал ответил сразу — всё это
		до возврата. Поток дописан другим — трап conflictTrap, ошибка хранилища или неизвестный итог — storeTrap;
		в обоих случаях e не применено. *)
		VAR r: Req; f: Frame;
	BEGIN
		IF ~Put(f, e) THEN HALT(encodeTrap) END;
		r := s.NewReq(self, kEvent); r.org := o;
		r.meta.seq := s.seq + 1 + s.nev; r.meta.time := ActorJournal.Now(); r.meta.cause := cause;
		IF o.from.kind # 0 THEN Author(o.from, r.meta.author) ELSE Author(self, r.meta.author) END;
		r.data := Copy(f.b, f.len); r.len := f.len;
		INC(s.nev);
		s.Enqueue(self, r)
	END PersistFor;

	PROCEDURE (VAR s: State) Persist* (IN self: ActorV.Ref; IN m: ActorV.Msg; IN e: Event; cause: LONGINT), NEW;
	(** То же для команды m — письма, которое сейчас в Handle (из него берутся отправитель и номер запроса). *)
		VAR o: Origin;
	BEGIN
		OriginOf(m, o);
		s.PersistFor(self, o, e, cause)
	END Persist;

	PROCEDURE (VAR s: State) Init* (IN self: ActorV.Ref; obj: ANYPTR), EXTENSIBLE;
	BEGIN
		ASSERT(obj # NIL, 20);
		s.cfg := obj(Config)
	END Init;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR r: Req;
	BEGIN
		WITH m: ActorV.Started DO s.Recover(self)
		| m: Arg DO
		| m: Written DO
			r := s.req;
			IF (r # NIL) & (r.id = m.id) & r.done THEN	(* иначе — ответ прежнему воплощению *)
				IF r.kind = kReplay THEN s.Recovered(self, r)
				ELSIF r.kind = kLast THEN s.Checked(self, r)
				ELSIF r.kind = kRefresh THEN s.Refreshed(self, r)
				ELSE s.Complete(self, r)
				END;
				s.Next(self)
			END
		| m: ActorV.Stopping DO s.Handle(self, m); RETURN
		ELSE
			IF s.recovering OR s.Busy() & ~(mutNoStash IN mutations) THEN ActorV.Stash(m); RETURN
			ELSIF s.cfg.fresh & ~s.checked & ~(mutNoFresh IN mutations) THEN	(* свежесть: Last, затем при необходимости догон *)
				s.Check(self);
				IF s.Busy() THEN ActorV.Stash(m); RETURN	(* Stash действует после возврата из Receive *)
				ELSE s.checked := FALSE; s.Handle(self, m)
				END
			ELSE s.checked := FALSE; s.Handle(self, m)
			END
		END;
		IF ~s.Busy() THEN ActorV.Unstash(self) END
	END Receive;

	PROCEDURE Spawn* (k: ActorV.Kind; IN parent: ActorV.Ref; cfg: Config; OUT r: ActorV.Ref): BOOLEAN;
	(** Создаёт персистентного актора вида k (состояние — расширение State, регистрация — ActorV.RegisterKind).
		Пред: cfg # NIL — 20; cfg.stream # "" — 21. Пост: как ActorV.SpawnWith; актор сам восстанавливается
		(Started) и обработчик получает ReplayComplete. *)
		VAR a: Arg;
	BEGIN
		ASSERT(cfg # NIL, 20); ASSERT(cfg.stream # "", 21);
		RETURN ActorV.SpawnWith(k, parent, a, cfg, r)
	END Spawn;

	PROCEDURE NewConfig* (j: ActorJournal.Journal; IN stream: ARRAY OF CHAR; snapEvery: INTEGER; fresh: BOOLEAN): Config;
		VAR c: Config;
	BEGIN
		NEW(c); c.journal := j; c.stream := stream$; c.snapEvery := snapEvery; c.fresh := fresh;
		RETURN c
	END NewConfig;

	(* --- читатель ------------------------------------------------------------------------------- *)

	PROCEDURE (r: Replayer) Event (IN m: ActorJournal.Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR t: Kernel.Type;
	BEGIN
		IF ~Decode(r.dec, body, len, t) THEN r.res := ActorJournal.corrupt; RETURN FALSE END;
		r.v.Visit(S.THISRECORD(S.ADR(r.dec[0]), S.VAL(S.ADDRESS, t)), m);
		r.last := m.seq;
		RETURN TRUE
	END Event;

	PROCEDURE Read* (j: ActorJournal.Journal; IN stream: ARRAY OF CHAR; from: LONGINT; v: Visitor;
		OUT last: LONGINT; OUT res: INTEGER);
	(** События потока для читателя (CQRS): каждое событие с номером >= from разобрано и отдано v.Visit по порядку.
		Пред: j # NIL — 20; v # NIL — 21.
		Пост: res = ActorJournal.ok — last — номер последнего отданного события (from - 1, если новых нет); иначе res —
		ошибка журнала или ActorJournal.corrupt (кадр не читается), last — номер последнего удачного. *)
		VAR r: Replayer;
	BEGIN
		ASSERT(j # NIL, 20); ASSERT(v # NIL, 21);
		NEW(r); r.v := v; r.res := ActorJournal.ok; r.last := from - 1;
		j.Read(stream, from, r, res);
		last := r.last;
		IF (res = ActorJournal.ok) & (r.res # ActorJournal.ok) THEN res := r.res END
	END Read;

	PROCEDURE Append* (j: ActorJournal.Journal; IN stream: ARRAY OF CHAR; IN e: Event; IN author: ARRAY OF CHAR;
		OUT res: INTEGER);
	(** Дописывает событие e в поток мимо актора (второй писатель, перенос данных, тесты).
		Пост: res — итог ActorJournal.Append; номер — последний + 1; кадр не кодируется — ActorJournal.corrupt. *)
		VAR m: ActorJournal.Meta; f: Frame;
	BEGIN
		IF ~Put(f, e) THEN res := ActorJournal.corrupt; RETURN END;
		m.seq := j.Last(stream) + 1; m.time := ActorJournal.Now(); m.cause := 0; m.author := author$;
		j.Append(stream, m.seq - 1, m, f.b, f.len, res)
	END Append;

BEGIN
	eventBase := Kernel.TypeOf(probe).base[1]
END ActorVPersist.
