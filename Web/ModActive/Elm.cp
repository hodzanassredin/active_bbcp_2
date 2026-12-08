MODULE WebElm;
(** Сессия в стиле Elm на акторе ActorV (ADR 0099): модель, сообщение, обновление, вид. Слой 2 мини-фреймворка Web
	над WebServer, WebReply, WebWsServer (ADR 0092).

	Сессия браузера — актор ActorV. Его состояние — запись пользователя, расширение Model: поля модели плюс
	служебные поля сессии. Пишет пользователь три метода:
	- Start(self) — начальная модель (Elm: init); зовётся письмом Started, то есть и после перезапуска;
	- Update(self, m): BOOLEAN — письмо m меняет модель (Elm: update); m — любое письмо ActorV: событие
	  браузера Event, срок Due (Debounce, Throttle) или письмо другого актора (подписка, Elm: Sub);
	  TRUE — модель изменилась, вид надо перерисовать; эффекты — письма (Tell, After, Request), не ожидание;
	- View(h) — вид модели разметкой WebReply.Html в буфер модуля (Elm: view).

	Транспорт — WebSocket (по умолчанию) или SSE + POST. Mount(srv, "/x/", app) ставит четыре маршрута:
	страница с корнем <div id="elm"> и сценарием (GET /x/), WebSocket (GET /x/ws), поток SSE (GET /x/sse),
	события для SSE (POST /x/ev; тело — «сессия жетон событие»). Страница с ?t=sse выбирает SSE.

	Протокол. Браузер -> сервер: «e<код> <аргумент>» — событие (Event: code, arg), «a» — подтверждение вида
	(кредит). Сервер -> браузер: вид целиком — HTML корня; первая буква «v» (подтверждать не надо) или «V»
	(подтвердить: режим кредита). В SSE — события «v»/«V» и в начале «s» с «сессия жетон». Сценарий страницы ставит
	слушатели click, input, change, submit на корень; элемент с атрибутом data-click="код" (data-input, data-change,
	data-submit) шлёт событие с кодом; аргумент — data-arg, иначе значение элемента, у формы — значение первого
	поля (поле очищается). Поле выбора файла с data-upload="адрес" и data-change="код" сначала отправляет
	файл само (POST multipart/form-data на адрес, fetch + FormData), затем шлёт событие с кодом: имя файла — принят,
	«!статус» — отказ сервера («!0» — ошибка сети). Вид заменяет содержимое корня (innerHTML); фокус и выделение элемента с id сохраняются.

	Diff (App.SetDiff, до Mount). Вместо вида целиком сервер шлёт разницу с прошлым видом, отправленным этой сессии:
	«d<p> <s>» + перевод строки + середина (в SSE — события «d»/«D», та же полезная нагрузка), где p — байт общего
	начала, s — байт общего конца, середина — новые байты между ними; браузер хранит прошлый вид байтами UTF-8 и
	собирает новый как начало p + середина + конец s. Границы p и s — на границах знаков UTF-8. «D» — как «V»:
	подтвердить. Первый вид сессии и вид, для которого разница не короче его самого, идут целиком («v»/«V»); в SSE
	после вида с символом CR (его отбрасывает построчная отправка) основа сбрасывается и следующий вид идёт целиком.
	Выигрыш — байты в сокете: вид формы с одним изменённым полем — десятки байт вместо килобайт; ноль выделений на
	событие сохраняется (основа — буфер сессии, растёт только до прогрева).

	Обратное давление. По умолчанию — слияние (conflate): обновление только помечает вид грязным и шлёт себе одно
	письмо Render, поэтому пачка событий в ящике даёт один вид; если у соединения в выводе больше hiWater байт
	(медленный клиент), вид откладывается на retryMs и рисуется один раз, когда вывод ушёл. Кредит — явно
	(SetCredit(n)): не больше n неподтверждённых видов, подтверждение «a» добавляет единицу.

	Debounce и Throttle — таймер актора (ActorV.After) с номером: письмо Due(t) приходит в Update; устаревшее Due
	(после него был новый Debounce того же t) отбрасывается сверкой номера, поэтому таймер не отменяется (Cancel по
	номеру ActorV может попасть в чужой таймер после 256 переиспользований слота).

	Ноль выделений на событие: письма — записи на стеке (Tell копирует в блок вне кучи), вид — в буфер модуля
	(WebReply.Body растёт только до прогрева), кадр WebSocket и событие SSE — в буфер модуля, таблица сессий —
	массив модуля. Выделения — на сессию (ячейка ActorV, сессия WebWsServer) и при росте буферов.

	Горячая перезагрузка (ADR 0116). Модуль приложения в теле зовёт NewApp и Mount, в CLOSE — Unmount(app, образец).
	Новая версия того же модуля, загруженная под временным именем «М~…» (StdLoader.ThisModAs), в своём теле получает
	от NewApp прежнее приложение (тип модели с тем же именем, модуль — М), а Mount на том же префиксе ничего не
	ставит: маршруты и открытые сессии остаются. CommitSwaps (WebReload) заменяет код вида сессий ActorV.Swap:
	модель каждой сессии переносится, вкладка не переподключается. Unmount снимает маршруты, только если образец —
	тип текущей модели приложения: CLOSE прежней версии после замены (и новой при откате) ничего не снимает.
	Несколько приложений в модуле (ADR 0117): пара приложения — по имени типа модели и порядку NewApp в теле; все
	приложения новой версии заменяются одним ActorV.SwapKinds.

	Один поток: соединения трогает только главная нить, поэтому исполнитель ActorV — последовательный (Attach или
	Run/Drain в главном цикле, как у WebWsActor); при рабочих нитях (StartWorkers) Mount — трап 22. Модель — запись
	без указателей (состояния вне кучи). *)

	IMPORT S := SYSTEM, Kernel, ActorV, WebHttp, WebServer, WebReply, WebWsServer;

	CONST
		argMax* = 2000;		(** наибольший аргумент события, байт; длиннее — сообщение закрывает соединение (1009) *)
		maxTimers* = 8;		(** таймеров Debounce/Throttle на сессию: t в 0 .. maxTimers - 1 *)

		(** порчи — только для тестов (mutations) *)
		mutNoConflate* = 0;	(** вид рисуется на каждое обновление, без письма Render *)
		mutNoCredit* = 1;		(** кредит не проверяется *)
		mutStaleDue* = 2;		(** Due без сверки номера: Debounce пропускает каждое *)
		mutAnyToken* = 3;		(** POST события без сверки жетона *)
		mutNoBackpressure* = 4;	(** отставание вывода не проверяется *)
		mutDiffByteCut* = 5;	(** Diff режет по байтам, не по границе знака UTF-8 *)
		mutDiffNoBase* = 6;	(** Diff: основа не запоминается после вида целиком — разница не наступает *)

		head = 8;			(* байт Event до arg *)
		defHiWater = 65536; defRetryMs = 20;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		Event* = RECORD (ActorV.Msg)	(** событие браузера *)
			code*, len*: INTEGER;	(** код из data-click и т. п.; длина аргумента *)
			arg*: ARRAY argMax OF BYTE	(** аргумент UTF-8, arg[0 .. len - 1] *)
		END;

		Due* = RECORD (ActorV.Msg)	(** срок таймера t (Debounce, Throttle) *)
			t-: INTEGER;
			seq: INTEGER
		END;

		Bind = RECORD (ActorV.Msg) slot, gen, credit: INTEGER END;	(* аргумент создания: место в таблице сессий *)
		Render = RECORD (ActorV.Msg) END;
		Ack = RECORD (ActorV.Msg) END;

		Timer = RECORD seq, ms: INTEGER; until: LONGINT; pend: BOOLEAN END;

		Model* = ABSTRACT RECORD (ActorV.State)
			slot, gen: INTEGER;
			bound, dirty, pending: BOOLEAN;
			credit: INTEGER;
			views-: INTEGER;	(** видов отправлено *)
			tm: ARRAY maxTimers OF Timer
		END;

		App* = POINTER TO RECORD
			kind: ActorV.Kind;
			typ: Kernel.Type;	(* тип модели текущего кода вида *)
			srv: WebServer.Server;	(* куда смонтировано; NIL — нет *)
			hPage, hSse, hEv: WebServer.Handler;	(* обработчики маршрутов (Unmount) *)
			swapTo: Kernel.Name;	(* временное имя новой версии модуля модели, ждущей CommitSwaps; "" — нет *)
			swapping: BOOLEAN;	(* идёт ActorV.Swap: CLOSE версий модуля Unmount не делает *)
			swapTyp: Kernel.Type;	(* тип модели в новой версии на время CommitSwaps *)
			nextApp: App;
			credit: INTEGER;	(* 0 — слияние *)
			hiWater, retryMs: INTEGER;
			diff: BOOLEAN;
			title: ARRAY 64 OF SHORTCHAR;
			prefix: ARRAY 64 OF SHORTCHAR;
			pageB: Bytes; pageLen: INTEGER;
			listener: Wsl;
			ep: WebWsServer.Endpoint;
			sseSes: SseSes;
			sessions-: INTEGER;	(** живых сессий *)
			events-, refused-: INTEGER;	(** событий принято; отвергнуто (жетон, разбор, письмо не принято) *)
			fulls-, diffs-: INTEGER;	(** видов целиком; видов разницей (Diff) *)
			sentBytes-, fullBytes-: LONGINT	(** байт вида отправлено; сколько было бы целиком *)
		END;

		Wsl = POINTER TO RECORD (WebWsServer.Listener) app: App END;
		SseSes = POINTER TO RECORD (WebServer.Session) app: App END;
		Page = POINTER TO RECORD (WebServer.Handler) app: App END;
		SseH = POINTER TO RECORD (WebServer.Handler) app: App END;
		EvH = POINTER TO RECORD (WebServer.Handler) app: App END;

		Slot = RECORD
			used: BOOLEAN;
			gen, next: INTEGER;	(* next — следующий свободный *)
			app: App;
			ref: ActorV.Ref;
			ws: WebWsServer.Ws;
			conn: WebServer.Conn;	(* поток SSE *)
			token: INTEGER;
			prev: Bytes; prevLen: INTEGER	(* последний отправленный вид (Diff); -1 — основы нет *)
		END;

		Slots = POINTER TO ARRAY OF Slot;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		slots: Slots; hi, free: INTEGER;	(* таблица сессий: занято до hi; свободные — список по next *)
		view: WebReply.Body;	(* вид рисуется сюда *)
		frame: Bytes;			(* кадр к отправке *)
		seed: INTEGER;
		none: ActorV.Ref;
		render: Render; ack: Ack;
		empty: ARRAY 1 OF BYTE;
		apps: App;	(* все приложения (горячая перезагрузка) *)

	(* --- письма ------------------------------------------------------------------------------------- *)

	PROCEDURE (IN e: Event) Used* (): INTEGER;
	BEGIN
		RETURN head + e.len
	END Used;

	PROCEDURE (IN e: Event) Str* (OUT s: ARRAY OF SHORTCHAR), NEW;
		(** Аргумент строкой байтов UTF-8 с 0X; длинный обрезается по границе знака. *)
		VAR n, i: INTEGER;
	BEGIN
		n := e.len;
		IF n > LEN(s) - 1 THEN
			n := LEN(s) - 1;
			WHILE (n > 0) & (e.arg[n] MOD 256 DIV 64 = 2) DO DEC(n) END	(* не резать знак: arg[n] — продолжение 10xxxxxx *)
		END;
		FOR i := 0 TO n - 1 DO s[i] := SHORT(CHR(e.arg[i] MOD 256)) END;
		s[n] := 0X
	END Str;

	PROCEDURE (IN e: Event) Int* (OUT v: INTEGER): BOOLEAN, NEW;
		(** Аргумент целым (знак, до 9 цифр). *)
		VAR i, d: INTEGER; neg: BOOLEAN;
	BEGIN
		v := 0; i := 0; neg := FALSE;
		IF (e.len > 0) & (e.arg[0] = ORD("-")) THEN neg := TRUE; i := 1 END;
		IF (i >= e.len) OR (e.len - i > 9) THEN RETURN FALSE END;
		WHILE i < e.len DO
			d := e.arg[i] - ORD("0");
			IF (d < 0) OR (d > 9) THEN v := 0; RETURN FALSE END;
			v := v * 10 + d; INC(i)
		END;
		IF neg THEN v := -v END;
		RETURN TRUE
	END Int;

	(* --- таблица сессий (главная нить) ---------------------------------------------------------------- *)

	PROCEDURE NewSlot (app: App): INTEGER;
		VAR i: INTEGER; ns: Slots;
	BEGIN
		IF free >= 0 THEN i := free; free := slots[i].next
		ELSE
			IF hi = LEN(slots^) THEN
				NEW(ns, 2 * hi);
				FOR i := 0 TO hi - 1 DO ns[i] := slots[i] END;
				slots := ns
			END;
			i := hi; INC(hi)
		END;
		slots[i].used := TRUE; slots[i].app := app; slots[i].next := -1;
		slots[i].ws := NIL; slots[i].conn := NIL; ActorV.Clear(slots[i].ref); slots[i].prevLen := -1;
		(* жетон: xorshift32; не криптостойкий, только против чужой сессии по ошибке *)
		seed := ORD(BITS(seed) / BITS(ASH(seed, 13))); seed := ORD(BITS(seed) / BITS(ASH(seed, -17) MOD 32768));
		seed := ORD(BITS(seed) / BITS(ASH(seed, 5)));
		slots[i].token := seed MOD 1000000000 + 1;
		INC(app.sessions);
		RETURN i
	END NewSlot;

	PROCEDURE Live (i, gen: INTEGER): BOOLEAN;
	BEGIN
		RETURN (i >= 0) & (i < hi) & slots[i].used & (slots[i].gen = gen)
	END Live;

	PROCEDURE Spawn (i: INTEGER): BOOLEAN;
		VAR b: Bind; app: App;
	BEGIN
		app := slots[i].app;
		b.slot := i; b.gen := slots[i].gen; b.credit := app.credit;
		RETURN ActorV.SpawnWith(app.kind, none, b, NIL, slots[i].ref)
	END Spawn;

	PROCEDURE Drop (i: INTEGER);
		(* сессия кончилась: актор останавливается, место — в свободные под новым поколением *)
	BEGIN
		IF (i < 0) OR (i >= hi) OR ~slots[i].used THEN RETURN END;
		IF ActorV.Alive(slots[i].ref) & ActorV.Stop(slots[i].ref) THEN END;
		DEC(slots[i].app.sessions);
		slots[i].used := FALSE; INC(slots[i].gen);
		slots[i].ws := NIL; slots[i].conn := NIL; slots[i].app := NIL;
		slots[i].next := free; free := i
	END Drop;

	PROCEDURE Backlog (i: INTEGER): INTEGER;
	BEGIN
		IF slots[i].ws # NIL THEN
			IF slots[i].ws.conn # NIL THEN RETURN slots[i].ws.conn.Pending() END
		ELSIF slots[i].conn # NIL THEN RETURN slots[i].conn.Pending()
		END;
		RETURN 0
	END Backlog;

	(* --- приём событий ------------------------------------------------------------------------------- *)

	PROCEDURE Deliver (i: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		(* «e<код> <арг>» или «a» — письмом актору сессии i *)
		VAR e: Event; app: App; k, code, d, j: INTEGER; ok: BOOLEAN;
	BEGIN
		app := slots[i].app;
		IF (len = 1) & (x[beg] = ORD("a")) THEN
			IF ~ActorV.Tell(slots[i].ref, ack) THEN INC(app.refused) END;
			RETURN
		END;
		IF (len < 2) OR (x[beg] # ORD("e")) THEN INC(app.refused); RETURN END;
		k := beg + 1; code := 0; ok := FALSE;
		WHILE (k < beg + len) & (x[k] >= ORD("0")) & (x[k] <= ORD("9")) & (code < 100000000) DO
			code := code * 10 + (x[k] - ORD("0")); INC(k); ok := TRUE
		END;
		IF ~ok THEN INC(app.refused); RETURN END;
		IF (k < beg + len) & (x[k] = ORD(" ")) THEN INC(k) END;
		d := beg + len - k;
		IF d > argMax THEN INC(app.refused); RETURN END;
		e.code := code; e.len := d;
		FOR j := 0 TO d - 1 DO e.arg[j] := x[k + j] END;
		IF ActorV.Tell(slots[i].ref, e) THEN INC(app.events) ELSE INC(app.refused) END
	END Deliver;

	PROCEDURE (l: Wsl) Open* (ws: WebWsServer.Ws);
		VAR i: INTEGER;
	BEGIN
		i := NewSlot(l.app); slots[i].ws := ws; ws.user := i;
		IF ~Spawn(i) THEN Drop(i); ws.user := -1; ws.Close(1011) END
	END Open;

	PROCEDURE (l: Wsl) Message* (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
		VAR i: INTEGER;
	BEGIN
		i := ws.user;
		IF (i >= 0) & (i < hi) & slots[i].used & (slots[i].ws = ws) THEN Deliver(i, data, beg, len) END
	END Message;

	PROCEDURE (l: Wsl) Closed* (ws: WebWsServer.Ws);
		VAR i: INTEGER;
	BEGIN
		i := ws.user;
		IF (i >= 0) & (i < hi) & slots[i].used & (slots[i].ws = ws) THEN Drop(i) END
	END Closed;

	PROCEDURE (s: SseSes) Closed* (c: WebServer.Conn);
		VAR i: INTEGER;
	BEGIN
		i := c.user;
		IF (i >= 0) & (i < hi) & slots[i].used & (slots[i].conn = c) THEN Drop(i) END
	END Closed;

	PROCEDURE Grow (n: INTEGER);
		VAR cap: INTEGER;
	BEGIN
		IF LEN(frame^) >= n THEN RETURN END;
		cap := LEN(frame^); WHILE cap < n DO cap := 2 * cap END;
		NEW(frame, cap)
	END Grow;

	PROCEDURE PutNum (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; v: INTEGER);
		VAR t: ARRAY 12 OF BYTE; k: INTEGER;
	BEGIN
		k := 0;
		REPEAT t[k] := S.VAL(BYTE, ORD("0") + v MOD 10); v := v DIV 10; INC(k) UNTIL v = 0;
		WHILE k > 0 DO DEC(k); b[pos] := t[k]; INC(pos) END
	END PutNum;

	PROCEDURE (h: SseH) Serve* (c: WebServer.Conn);
		VAR i, pos: INTEGER; ok: BOOLEAN;
	BEGIN
		i := NewSlot(h.app); slots[i].conn := c;
		c.AddHeader("Cache-Control", "no-cache");
		c.BeginStream(200, "text/event-stream", h.app.sseSes);
		c.user := i;
		pos := 0; Grow(64);
		ok := WebHttp.Put(frame^, pos, "event: s" + 0AX + "data: ");
		PutNum(frame^, pos, i); frame[pos] := ORD(" "); INC(pos); PutNum(frame^, pos, slots[i].token);
		frame[pos] := 10; frame[pos + 1] := 10; INC(pos, 2);
		c.StreamWrite(frame^, 0, pos);
		IF ~Spawn(i) THEN Drop(i); c.Close END
	END Serve;

	PROCEDURE Num (IN x: ARRAY OF BYTE; VAR k: INTEGER; end: INTEGER; OUT v: INTEGER): BOOLEAN;
		VAR ok: BOOLEAN;
	BEGIN
		v := 0; ok := FALSE;
		WHILE (k < end) & (x[k] >= ORD("0")) & (x[k] <= ORD("9")) & (v < 100000000) DO
			v := v * 10 + (x[k] - ORD("0")); INC(k); ok := TRUE
		END;
		IF ok & (k < end) & (x[k] = ORD(" ")) THEN INC(k); RETURN TRUE END;
		RETURN FALSE
	END Num;

	PROCEDURE (h: EvH) Serve* (c: WebServer.Conn);
		(* тело: «<сессия> <жетон> <событие>» *)
		VAR w: WebServer.Work; k, end, i, tok: INTEGER;
	BEGIN
		w := c.w; k := w.bodyBeg; end := w.bodyBeg + w.bodyLen;
		IF Num(w.in^, k, end, i) & Num(w.in^, k, end, tok) & (i < hi) & slots[i].used & (slots[i].app = h.app)
				& (slots[i].conn # NIL) & ((slots[i].token = tok) OR (mutAnyToken IN mutations)) THEN
			Deliver(i, w.in^, k, end - k);
			c.Reply(204, "", empty, 0)
		ELSE
			INC(h.app.refused);
			c.Reply(403, "", empty, 0)
		END
	END Serve;

	PROCEDURE (h: Page) Serve* (c: WebServer.Conn);
	BEGIN
		c.Reply(200, "text/html; charset=utf-8", h.app.pageB^, h.app.pageLen)
	END Serve;

	(* --- отправка вида ------------------------------------------------------------------------------- *)

	PROCEDURE Cont (b: INTEGER): BOOLEAN;
		(* байт — продолжение знака UTF-8 (10xxxxxx) *)
	BEGIN
		RETURN (b >= 128) & (b < 192)
	END Cont;

	PROCEDURE Remember (i: INTEGER);
		(* view — основа следующей разницы сессии i *)
		VAR n, k, b: INTEGER; nb: Bytes; cr: BOOLEAN;
	BEGIN
		n := view.n;
		IF (slots[i].prev = NIL) OR (LEN(slots[i].prev^) < n) THEN
			k := 1024; WHILE k < n DO k := 2 * k END;
			NEW(nb, k); slots[i].prev := nb
		END;
		cr := FALSE;
		FOR k := 0 TO n - 1 DO
			b := view.Byte(k); slots[i].prev[k] := S.VAL(BYTE, b);
			IF b = 13 THEN cr := TRUE END
		END;
		IF cr & (slots[i].conn # NIL) THEN slots[i].prevLen := -1 ELSE slots[i].prevLen := n END
	END Remember;

	PROCEDURE SendDiff (i: INTEGER; confirm: BOOLEAN): BOOLEAN;
		(* разница view с основой сессии i; FALSE — не короче вида: слать целиком *)
		VAR n, m, p, q, pos, k, b, lines: INTEGER; ok: BOOLEAN;
	BEGIN
		n := view.n; m := slots[i].prevLen;
		p := 0; WHILE (p < n) & (p < m) & (view.Byte(p) = slots[i].prev[p] MOD 256) DO INC(p) END;
		IF ~(mutDiffByteCut IN mutations) THEN WHILE (p > 0) & (p < n) & Cont(view.Byte(p)) DO DEC(p) END END;
		q := 0;
		WHILE (q < n - p) & (q < m - p) & (view.Byte(n - 1 - q) = slots[i].prev[m - 1 - q] MOD 256) DO INC(q) END;
		IF ~(mutDiffByteCut IN mutations) THEN WHILE (q > 0) & Cont(view.Byte(n - q)) DO DEC(q) END END;
		IF n - p - q + 24 >= n THEN RETURN FALSE END;
		lines := 0; FOR k := p TO n - q - 1 DO IF view.Byte(k) = 10 THEN INC(lines) END END;
		Grow(n - p - q + 7 * lines + 64);
		pos := 0;
		IF slots[i].ws # NIL THEN
			IF confirm THEN frame[0] := ORD("D") ELSE frame[0] := ORD("d") END;
			pos := 1; PutNum(frame^, pos, p); frame[pos] := ORD(" "); INC(pos); PutNum(frame^, pos, q); frame[pos] := 10; INC(pos);
			FOR k := p TO n - q - 1 DO frame[pos] := S.VAL(BYTE, view.Byte(k)); INC(pos) END;
			slots[i].ws.SendBytes(frame^, 0, pos, FALSE)
		ELSIF slots[i].conn # NIL THEN
			IF confirm THEN ok := WebHttp.Put(frame^, pos, "event: D" + 0AX + "data: ")
			ELSE ok := WebHttp.Put(frame^, pos, "event: d" + 0AX + "data: ") END;
			PutNum(frame^, pos, p); frame[pos] := ORD(" "); INC(pos); PutNum(frame^, pos, q);
			ok := WebHttp.Put(frame^, pos, 0AX + "data: ");
			FOR k := p TO n - q - 1 DO
				b := view.Byte(k);
				IF b = 10 THEN ok := WebHttp.Put(frame^, pos, 0AX + "data: ")
				ELSIF b # 13 THEN frame[pos] := S.VAL(BYTE, b); INC(pos) END
			END;
			frame[pos] := 10; frame[pos + 1] := 10; INC(pos, 2);
			slots[i].conn.StreamWrite(frame^, 0, pos)
		END;
		INC(slots[i].app.sentBytes, pos);
		RETURN TRUE
	END SendDiff;

	PROCEDURE SendView (i: INTEGER; confirm: BOOLEAN);
		(* view — в браузер сессии i: кадр WebSocket «v»/«V» + HTML или событие SSE; с Diff — по возможности разницей *)
		VAR n, pos, k, b: INTEGER; ok: BOOLEAN; app: App;
	BEGIN
		n := view.n; app := slots[i].app;
		INC(app.fullBytes, n);
		IF app.diff & (slots[i].prevLen >= 0) & SendDiff(i, confirm) THEN
			INC(app.diffs); Remember(i); RETURN
		END;
		INC(app.fulls); INC(app.sentBytes, n + 1);
		IF slots[i].ws # NIL THEN
			Grow(n + 1);
			IF confirm THEN frame[0] := ORD("V") ELSE frame[0] := ORD("v") END;
			view.CopyTo(frame^, 1);
			slots[i].ws.SendBytes(frame^, 0, n + 1, FALSE)
		ELSIF slots[i].conn # NIL THEN
			(* строки HTML — по строке data: *)
			k := 0; FOR pos := 0 TO n - 1 DO IF view.Byte(pos) = 10 THEN INC(k) END END;
			Grow(n + 7 * k + 32);
			pos := 0;
			IF confirm THEN ok := WebHttp.Put(frame^, pos, "event: V" + 0AX + "data: ")
			ELSE ok := WebHttp.Put(frame^, pos, "event: v" + 0AX + "data: ") END;
			FOR k := 0 TO n - 1 DO
				b := view.Byte(k);
				IF b = 10 THEN ok := WebHttp.Put(frame^, pos, 0AX + "data: ")
				ELSIF b # 13 THEN frame[pos] := S.VAL(BYTE, b); INC(pos) END
			END;
			frame[pos] := 10; frame[pos + 1] := 10; INC(pos, 2);
			slots[i].conn.StreamWrite(frame^, 0, pos)
		END;
		IF app.diff & ~(mutDiffNoBase IN mutations) THEN Remember(i) END
	END SendView;

	(* --- актор сессии ------------------------------------------------------------------------------------ *)

	PROCEDURE (VAR s: Model) Start* (IN self: ActorV.Ref), NEW, EMPTY;
	(** Начальная модель; поля модели до Start не обнулены. *)

	PROCEDURE (VAR s: Model) Update* (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN, NEW, ABSTRACT;
	(** Письмо m (Event, Due, письмо другого актора); TRUE — перерисовать вид. Ждать нельзя: ответ — письмом. *)

	PROCEDURE (VAR s: Model) View* (VAR h: WebReply.Html), NEW, ABSTRACT;
	(** Вид модели: разметка содержимого корня. Модель не меняет. *)

	PROCEDURE (VAR s: Model) Stop* (IN self: ActorV.Ref), NEW, EMPTY;
	(** Сессия кончилась (соединение закрыто): последнее письмо актора. *)

	PROCEDURE (VAR s: Model) Paint (IN self: ActorV.Ref), NEW;
		VAR app: App; h: WebReply.Html; id: INTEGER;
	BEGIN
		IF ~s.bound OR ~s.dirty OR ~Live(s.slot, s.gen) THEN RETURN END;
		app := slots[s.slot].app;
		IF app.credit > 0 THEN
			IF (s.credit <= 0) & ~(mutNoCredit IN mutations) THEN RETURN END	(* подтверждение «a» позовёт снова *)
		ELSIF (Backlog(s.slot) > app.hiWater) & ~(mutNoBackpressure IN mutations) THEN
			s.pending := TRUE;
			IF ~ActorV.After(self, app.retryMs, render, id) THEN s.pending := FALSE END;
			RETURN
		END;
		view.Reset; h.Init(view); s.View(h); h.CloseAll;
		SendView(s.slot, app.credit > 0);
		s.dirty := FALSE; INC(s.views);
		IF app.credit > 0 THEN DEC(s.credit) END
	END Paint;

	PROCEDURE (VAR s: Model) Mark (IN self: ActorV.Ref), NEW;
		(* вид грязный; одно письмо Render на пачку *)
	BEGIN
		s.dirty := TRUE;
		IF mutNoConflate IN mutations THEN s.Paint(self); RETURN END;
		IF ~s.pending THEN
			s.pending := TRUE;
			IF ~ActorV.Tell(self, render) THEN s.pending := FALSE END
		END
	END Mark;

	PROCEDURE (VAR s: Model) Debounce* (IN self: ActorV.Ref; t, ms: INTEGER), NEW;
		(** Due(t) придёт через ms мс после последнего вызова Debounce(t): прежние сроки t устаревают.
			Пред: 0 <= t < maxTimers — 20. *)
		VAR d: Due; id: INTEGER;
	BEGIN
		ASSERT((t >= 0) & (t < maxTimers), 20);
		INC(s.tm[t].seq); s.tm[t].pend := FALSE;
		d.t := t; d.seq := s.tm[t].seq;
		IF ActorV.After(self, ms, d, id) THEN END
	END Debounce;

	PROCEDURE (VAR s: Model) Throttle* (IN self: ActorV.Ref; t, ms: INTEGER): BOOLEAN, NEW;
		(** TRUE — действуй сейчас (с прошлого раза прошло ms мс); FALSE — рано: Due(t) придёт в конце окна, один
			раз на окно, и откроет следующее. Пред: 0 <= t < maxTimers — 20. *)
		VAR d: Due; id: INTEGER; now: LONGINT;
	BEGIN
		ASSERT((t >= 0) & (t < maxTimers), 20);
		now := Kernel.Time(); s.tm[t].ms := ms;
		IF ~s.tm[t].pend & (now >= s.tm[t].until) THEN s.tm[t].until := now + ms; RETURN TRUE END;
		IF ~s.tm[t].pend THEN
			s.tm[t].pend := TRUE; INC(s.tm[t].seq);
			d.t := t; d.seq := s.tm[t].seq;
			IF ~ActorV.After(self, SHORT(s.tm[t].until - now), d, id) THEN s.tm[t].pend := FALSE END
		END;
		RETURN FALSE
	END Throttle;

	PROCEDURE (VAR s: Model) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO
			s.bound := FALSE; s.dirty := TRUE; s.pending := FALSE; s.credit := 0; s.views := 0;
			FOR i := 0 TO maxTimers - 1 DO s.tm[i].seq := 0; s.tm[i].ms := 0; s.tm[i].until := 0; s.tm[i].pend := FALSE END;
			s.Start(self)
		| m: Bind DO
			s.slot := m.slot; s.gen := m.gen; s.credit := m.credit; s.bound := TRUE; s.Mark(self)
		| m: Render DO
			s.pending := FALSE; s.Paint(self)
		| m: Ack DO
			INC(s.credit); IF s.dirty THEN s.Mark(self) END
		| m: ActorV.Stopping DO
			s.Stop(self)
		| m: Due DO
			IF (m.seq = s.tm[m.t].seq) OR (mutStaleDue IN mutations) THEN
				IF s.tm[m.t].pend THEN s.tm[m.t].pend := FALSE; s.tm[m.t].until := Kernel.Time() + s.tm[m.t].ms END;
				IF s.Update(self, m) THEN s.Mark(self) END
			END
		ELSE
			IF s.Update(self, m) THEN s.Mark(self) END
		END
	END Receive;

	(* --- приложение ------------------------------------------------------------------------------- *)

	PROCEDURE SameNamed (t: Kernel.Type; a: App): BOOLEAN;
		(* t — тип модели новой версии модуля приложения a: модуль «М~…», где М — модуль модели a, имя типа то же *)
		VAR mn, on, tn, otn: Kernel.Name; i: INTEGER;
	BEGIN
		Kernel.GetModName(t.mod, mn); Kernel.GetModName(a.typ.mod, on);
		i := 0; WHILE (on[i] # 0X) & (mn[i] = on[i]) DO INC(i) END;
		IF (on[i] # 0X) OR (mn[i] # "~") THEN RETURN FALSE END;
		Kernel.GetTypeName(t, tn); Kernel.GetTypeName(a.typ, otn);
		RETURN tn = otn
	END SameNamed;

	PROCEDURE NewApp* (IN sample: Model; IN title: ARRAY OF SHORTCHAR): App;
		(** Приложение: вид акторов-сессий с состоянием типа sample. Пред: sample без указателей — 20.
			Тело новой версии модуля, загруженной под временным именем «М~…» (ADR 0116): есть приложение с моделью того
			же имени из М — возвращается оно, а замена кода его сессий ждёт CommitSwaps. *)
		VAR a, b: App; res: INTEGER; t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(sample);
		(* несколько приложений с моделью того же имени (ADR 0117): тело новой версии зовёт NewApp в том же порядке, что
		   прежнее, — пара — самое раннее ещё не взятое (список apps — от нового к старому, поэтому последнее найденное) *)
		a := apps; b := NIL;
		WHILE a # NIL DO
			IF (a.swapTo = "") & SameNamed(t, a) THEN b := a END;
			a := a.nextApp
		END;
		IF b # NIL THEN Kernel.GetModName(t.mod, b.swapTo); RETURN b END;
		NEW(a); ActorV.RegisterKind(sample, a.kind, res); ASSERT(res = ActorV.ok, 21);
		a.typ := t;
		a.hiWater := defHiWater; a.retryMs := defRetryMs; a.title := title$; a.diff := FALSE;
		a.nextApp := apps; apps := a;
		RETURN a
	END NewApp;

	PROCEDURE PendingSwaps* (): INTEGER;
		(** Приложений, ждущих замены кода (CommitSwaps). *)
		VAR a: App; n: INTEGER;
	BEGIN
		n := 0; a := apps; WHILE a # NIL DO IF a.swapTo # "" THEN INC(n) END; a := a.nextApp END;
		RETURN n
	END PendingSwaps;

	PROCEDURE CommitSwaps* (timeoutMs: INTEGER; OUT res: INTEGER): BOOLEAN;
		(** Заменить код вида сессий каждого ждущего приложения: приложения одной новой версии модуля (одно временное
			имя) — одним ActorV.SwapKinds (ADR 0117): все виды модуля тихие разом, модели сессий переносятся, новая
			версия получает имя модуля один раз. Пост: TRUE — все замены сделаны (res = ActorV.ok или swapOldKept);
			FALSE — res ActorV.SwapKinds первой неудачной (её новая версия выгружена); ожидания сняты в обоих случаях.
			Главная нить, вне Receive. *)
		VAR a: App; t: Kernel.Type; m: Kernel.Module; tn, to: Kernel.Name; r, n, i: INTEGER; ok: BOOLEAN;
			ks: POINTER TO ARRAY OF ActorV.Kind;
	BEGIN
		res := ActorV.ok; ok := TRUE;
		LOOP
			a := apps; WHILE (a # NIL) & (a.swapTo = "") DO a := a.nextApp END;
			IF a = NIL THEN EXIT END;
			to := a.swapTo$;
			n := 0; a := apps; WHILE a # NIL DO IF a.swapTo = to THEN INC(n) END; a := a.nextApp END;
			NEW(ks, n); i := 0; m := Kernel.ThisLoadedMod(to);
			a := apps;
			WHILE a # NIL DO
				IF a.swapTo = to THEN
					ks[i] := a.kind; INC(i); a.swapping := TRUE;
					t := NIL; IF m # NIL THEN Kernel.GetTypeName(a.typ, tn); t := Kernel.ThisType(m, tn) END;
					a.swapTyp := t
				END;
				a := a.nextApp
			END;
			IF ok THEN
				IF ActorV.SwapKinds(ks, n, to, timeoutMs, r) THEN
					IF r # ActorV.ok THEN res := r END;
					a := apps;
					WHILE a # NIL DO IF (a.swapTo = to) & (a.swapTyp # NIL) THEN a.typ := a.swapTyp END; a := a.nextApp END
				ELSE ok := FALSE; res := r
				END
			END;
			a := apps;
			WHILE a # NIL DO
				IF a.swapTo = to THEN a.swapTo := ""; a.swapping := FALSE; a.swapTyp := NIL END;
				a := a.nextApp
			END
		END;
		RETURN ok
	END CommitSwaps;

	PROCEDURE (a: App) SetCredit* (n: INTEGER), NEW;
		(** n > 0 — кредит: не больше n неподтверждённых видов; 0 — слияние (по умолчанию). До Mount. *)
	BEGIN
		ASSERT(n >= 0, 20); a.credit := n
	END SetCredit;

	PROCEDURE (a: App) SetHiWater* (bytes, retryMs: INTEGER), NEW;
		(** Слияние: вид ждёт, пока в выводе соединения больше bytes байт, проверяя каждые retryMs мс. *)
	BEGIN
		ASSERT(retryMs > 0, 20); a.hiWater := bytes; a.retryMs := retryMs
	END SetHiWater;

	PROCEDURE (a: App) SetDiff* (on: BOOLEAN), NEW;
		(** Виды разницей с прошлым видом сессии (см. «Diff» в описании модуля). До Mount: страница несёт сценарий сборки. *)
	BEGIN
		a.diff := on
	END SetDiff;

	PROCEDURE (a: App) Broadcast* (IN m: ActorV.Msg): INTEGER, NEW;
		(** Письмо m каждой живой сессии приложения (подписка: тик города, общий счётчик); число принявших. *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		FOR i := 0 TO hi - 1 DO
			IF slots[i].used & (slots[i].app = a) & ActorV.Tell(slots[i].ref, m) THEN INC(n) END
		END;
		RETURN n
	END Broadcast;

	PROCEDURE (a: App) Pending* (): INTEGER, NEW;
		(** Байт видов в выводе соединений сессий, ещё не ушедших в сокеты (мера отставания). *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		FOR i := 0 TO hi - 1 DO IF slots[i].used & (slots[i].app = a) THEN INC(n, Backlog(i)) END END;
		RETURN n
	END Pending;

	PROCEDURE Put (VAR b: Bytes; VAR n: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR nb: Bytes; k, i: INTEGER;
	BEGIN
		k := 0; WHILE s[k] # 0X DO INC(k) END;
		IF n + k > LEN(b^) THEN
			NEW(nb, 2 * (n + k)); FOR i := 0 TO n - 1 DO nb[i] := b[i] END; b := nb
		END;
		FOR i := 0 TO k - 1 DO b[n + i] := S.VAL(BYTE, ORD(s[i])) END;
		INC(n, k)
	END Put;

	PROCEDURE BuildPage (a: App);
		(* страница: корень и сценарий; в JS нет одинарных кавычек — строки CP в них *)
		VAR b: Bytes; n: INTEGER; t: ARRAY 400 OF SHORTCHAR; i, k: INTEGER;
	BEGIN
		NEW(b, 4096); n := 0;
		Put(b, n, '<!doctype html><html><head><meta charset="utf-8"><title>');
		(* заголовок экранируется *)
		k := 0;
		FOR i := 0 TO LEN(a.title$) - 1 DO
			IF a.title[i] = "<" THEN t[k] := "&"; t[k + 1] := "l"; t[k + 2] := "t"; t[k + 3] := ";"; INC(k, 4)
			ELSIF a.title[i] = "&" THEN t[k] := "&"; t[k + 1] := "a"; t[k + 2] := "m"; t[k + 3] := "p"; t[k + 4] := ";"; INC(k, 5)
			ELSE t[k] := a.title[i]; INC(k) END
		END;
		t[k] := 0X; Put(b, n, t);
		Put(b, n, '</title></head><body><div id="elm"></div><script>(function(){');
		Put(b, n, 'var R=document.getElementById("elm"),B="'); Put(b, n, a.prefix); Put(b, n, '",');
		Put(b, n, 'S=location.search.indexOf("t=sse")>=0,W,T;');
		Put(b, n, 'function ap(h){var a=document.activeElement,id=a&&a.id,s,e;');
		Put(b, n, 'if(id){try{s=a.selectionStart;e=a.selectionEnd}catch(x){}}R.innerHTML=h;');
		Put(b, n, 'if(id){var q=document.getElementById(id);if(q){q.focus();try{q.setSelectionRange(s,e)}catch(x){}}}}');
		Put(b, n, 'var X=');
		IF a.diff THEN Put(b, n, '1') ELSE Put(b, n, '0') END;
		Put(b, n, ',E=new TextEncoder,D=new TextDecoder,P;');
		Put(b, n, 'function got(c,t){var h,i,q,m,N,p,s;if(c=="v"||c=="V"){h=t;if(X)P=E.encode(h)}');
		Put(b, n, 'else{i=t.indexOf("\n");q=t.substring(0,i).split(" ");m=E.encode(t.substring(i+1));p=+q[0];s=+q[1];');
		Put(b, n, 'N=new Uint8Array(p+m.length+s);N.set(P.subarray(0,p));N.set(m,p);N.set(P.subarray(P.length-s),p+m.length);');
		Put(b, n, 'P=N;h=D.decode(N)}ap(h);if(c=="V"||c=="D")snd("a")}');
		Put(b, n, 'function snd(t){if(S){if(T)fetch(B+"ev",{method:"POST",body:T+" "+t})}else if(W&&W.readyState==1)W.send(t)}');
		Put(b, n, 'function on(k,v){var el=v.target.closest("[data-"+k+"]");if(!el||!R.contains(el))return;');
		Put(b, n, 'if(k=="submit")v.preventDefault();var g=el.getAttribute("data-arg");');
		Put(b, n, 'if(g===null){if(k=="submit"){var f=el.querySelector("input,textarea");g=f?f.value:"";if(f)f.value=""}');
		Put(b, n, 'else g=el.value===undefined?"":el.value}var c=el.getAttribute("data-"+k);');
		Put(b, n, 'if(k=="change"&&el.getAttribute("data-upload")!==null){up(el,c);return}snd("e"+c+" "+g)}');
		(* загрузка файла самой страницей (ADR 0180): поле с data-upload отправляет файл на этот адрес (fetch + FormData,
			часть с именем поля), затем шлёт событие поля: имя файла — принят, «!код» — отказ (0 — сеть) *)
		Put(b, n, 'function up(el,c){var f=el.files&&el.files[0],d;if(!f){snd("e"+c+" ");return}');
		Put(b, n, 'd=new FormData;d.append(el.name||"file",f,f.name);');
		Put(b, n, 'fetch(el.getAttribute("data-upload"),{method:"POST",body:d}).then(function(r){');
		Put(b, n, 'snd("e"+c+" "+(r.ok?f.name:"!"+r.status))},function(){snd("e"+c+" !0")})}');
		Put(b, n, '["click","input","change","submit"].forEach(function(k){R.addEventListener(k,function(v){on(k,v)})});');
		Put(b, n, 'if(S){var es=new EventSource(B+"sse");es.addEventListener("s",function(m){T=m.data});');
		Put(b, n, '["v","V","d","D"].forEach(function(c){es.addEventListener(c,function(m){got(c,m.data)})})}');
		Put(b, n, 'else{W=new WebSocket((location.protocol=="https:"?"wss://":"ws://")+location.host+B+"ws");');
		Put(b, n, 'W.onmessage=function(m){var d=m.data;got(d.charAt(0),d.substring(1))}}');
		Put(b, n, '})()</script></body></html>');
		a.pageB := b; a.pageLen := n
	END BuildPage;

	PROCEDURE Mount* (srv: WebServer.Server; IN prefix: ARRAY OF SHORTCHAR; a: App);
		(** Маршруты приложения под prefix (с «/» в конце, до 59 знаков): страница, ws, sse, ev.
			Пред: последовательный исполнитель ActorV (нет рабочих нитей) — 22; prefix кончается «/» — 20. *)
		VAR p: Page; sh: SseH; eh: EvH; path: ARRAY 64 OF SHORTCHAR; n: INTEGER;
	BEGIN
		ASSERT(ActorV.Workers() = 0, 22);
		IF (a.srv = srv) & (a.prefix = prefix) THEN RETURN END;	(* тело новой версии: уже смонтировано *)
		ASSERT(a.srv = NIL, 23);
		n := LEN(prefix$);
		ASSERT((n > 0) & (n < 60) & (prefix[n - 1] = "/"), 20);
		a.prefix := prefix$;
		BuildPage(a);
		NEW(a.listener); a.listener.app := a;
		a.ep := WebWsServer.NewEndpoint(a.listener); a.ep.maxMsg := argMax + 16;
		NEW(a.sseSes); a.sseSes.app := a;
		NEW(p); p.app := a; NEW(sh); sh.app := a; NEW(eh); eh.app := a;
		srv.Handle(prefix, {WebHttp.mGet, WebHttp.mHead}, TRUE, p);
		path := prefix + "ws"; srv.Handle(path, {WebHttp.mGet}, TRUE, a.ep);
		path := prefix + "sse"; srv.Handle(path, {WebHttp.mGet}, TRUE, sh);
		path := prefix + "ev"; srv.Handle(path, {WebHttp.mPost}, TRUE, eh);
		a.srv := srv; a.hPage := p; a.hSse := sh; a.hEv := eh
	END Mount;

	PROCEDURE Unmount* (a: App; IN sample: Model);
		(** Снять маршруты приложения (из CLOSE модуля модели). Ничего не делает, если тип sample — не текущий тип
			модели приложения (CLOSE прежней версии после замены кода) или идёт замена. Открытые сессии дорабатывают:
			их вид держит модуль модели (сторож ActorV). *)
		VAR path: ARRAY 64 OF SHORTCHAR; p, q: App;
	BEGIN
		IF (a = NIL) OR (a.srv = NIL) OR a.swapping OR (Kernel.TypeOf(sample) # a.typ) THEN RETURN END;
		IF a.srv.Unhandle(a.prefix, a.hPage) THEN END;
		path := a.prefix + "ws"; IF a.srv.Unhandle(path, a.ep) THEN END;
		path := a.prefix + "sse"; IF a.srv.Unhandle(path, a.hSse) THEN END;
		path := a.prefix + "ev"; IF a.srv.Unhandle(path, a.hEv) THEN END;
		a.srv := NIL;
		p := NIL; q := apps; WHILE (q # NIL) & (q # a) DO p := q; q := q.nextApp END;
		IF q # NIL THEN IF p = NIL THEN apps := a.nextApp ELSE p.nextApp := a.nextApp END END
	END Unmount;

	PROCEDURE Sessions* (): INTEGER;
		(** Живых сессий всех приложений. *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO hi - 1 DO IF slots[i].used THEN INC(n) END END;
		RETURN n
	END Sessions;

BEGIN
	NEW(slots, 16); hi := 0; free := -1;
	view := WebReply.NewBody(4096); NEW(frame, 4096);
	seed := SHORT(Kernel.Time() MOD 1000000007) + 1;
	ActorV.Clear(none)
END WebElm.
