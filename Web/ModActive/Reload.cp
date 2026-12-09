MODULE WebReload;
(** Горячая перезагрузка модуля веб-приложения под живым сервером (ADR 0116).

	Модуль приложения ставит маршруты в теле (WebServer.Main().Handle, WebElm.Mount) и снимает в CLOSE
	(Unhandle своим обработчиком, WebElm.Unmount). Reload(name, file):
	1. новая версия name из файла file грузится под временным именем «name~rN» (StdLoader.ThisModAs, ADR 0115), её
	   тело перерегистрирует маршруты: Handle с тем же префиксом заменяет обработчик на месте, прежний помнится;
	   приложения WebElm возвращаются прежние и ждут замены кода сессий;
	2. есть приложения WebElm — WebElm.CommitSwaps: ActorV.Swap переносит модели сессий в новый код и передаёт новой
	   версии имя name; нет — имя передаётся здесь (запись имени с конца, как в ActorV);
	3. прежняя версия (теперь под временным именем) выгружается: её CLOSE снимает только свои обработчики (новые уже
	   на месте). Сторож WebServer отказывает, пока её обработчик ведёт поток (SSE, WebSocket, туннель h2) или
	   отложенный ответ: тогда она ждёт в списке и выгружается позже (Poll, действие Services) — старые потоки
	   дорабатывают на старом коде.
	Модуль, который импортируют (refcnt > 0), меняется вместе со всеми импортёрами: ReloadSet (ADR 0201).
	Откат: замена сессий не удалась — ActorV.Swap выгружает новую версию, её CLOSE возвращает прежние обработчики.
	Только главная нить. *)

	IMPORT S := SYSTEM, Kernel, Services, Strings, StdLoader, WebElm;

	CONST
		(** res *)
		done* = 0;			(** заменено, прежняя версия выгружена *)
		oldKept* = 1;		(** заменено, прежняя версия ждёт конца своих потоков (Pending, Poll) *)
		notLoaded* = 2;		(** модуля name нет среди загруженных *)
		loadFailed* = 3;	(** новая версия не загрузилась (StdLoader.res — loadRes) *)
		swapFailed* = 4;	(** замена кода сессий отказала (ActorV.Swap — swapRes): всё как было *)
		full* = 5;			(** ждущих выгрузки слишком много *)
		importedBy* = 6;	(** модуль импортирует другой, не стоящий в наборе после него (refusedBy, refusedFor) *)

		(** mutations — порчи для тестов (ADR 0201) *)
		mutNoImporters* = 0;	(** не проверять импортёров: refcnt > 0 — прежняя версия ждёт вечно *)
		mutUnloadForward* = 1;	(** прежние версии выгружать в порядке набора, а не с импортёров *)

		maxSet = 16;

		maxPending = 16;
		pollMs = 100;

	TYPE
		Retry = POINTER TO RECORD (Services.Action) END;

	VAR
		res-, loadRes-, swapRes-: INTEGER;
		failedAt-: INTEGER;	(** ReloadSet: номер шага с loadFailed / swapFailed; -1 — нет *)
		refusedBy-, refusedFor-: Kernel.Name;	(** importedBy: импортёр и модуль, который он импортирует *)
		mutations*: SET;
		pending: ARRAY maxPending OF Kernel.Name;	(* временные имена прежних версий, ждущих выгрузки *)
		npending: INTEGER;
		seq: INTEGER;
		retry: Retry; scheduled: BOOLEAN;

	PROCEDURE PutModName (m: Kernel.Module; IN n: Kernel.Utf8Name);
	(* имя записи модуля с конца к началу: Kernel.ThisLoadedMod без замка видит прежнее имя или новое, не смесь *)
		VAR i: INTEGER; a: S.ADDRESS;
	BEGIN
		a := S.ADR(m.name); i := 0; WHILE n[i] # 0X DO INC(i) END;
		WHILE i >= 0 DO S.PUT(a + i, n[i]); DEC(i) END
	END PutModName;

	PROCEDURE TakeName (newM, oldM: Kernel.Module);
		VAR on, tn: Kernel.Utf8Name;
	BEGIN
		on := oldM.name; tn := newM.name;
		PutModName(newM, on); PutModName(oldM, tn)
	END TakeName;

	PROCEDURE TryUnload (IN tmp: ARRAY OF CHAR): BOOLEAN;
		(* TRUE — модуля с временным именем больше нет *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(tmp);
		IF m = NIL THEN RETURN TRUE END;
		IF m.refcnt = 0 THEN Kernel.UnloadMod(m) END;
		RETURN Kernel.ThisLoadedMod(tmp) = NIL
	END TryUnload;

	PROCEDURE Poll* (): INTEGER;
		(** Повторить выгрузку прежних версий, ждущих конца потоков. Пост: сколько ещё ждут. *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0;
		WHILE i < npending DO
			IF TryUnload(pending[i]) THEN
				FOR j := i TO npending - 2 DO pending[j] := pending[j + 1] END;
				DEC(npending)
			ELSE INC(i)
			END
		END;
		RETURN npending
	END Poll;

	PROCEDURE Pending* (): INTEGER;
	BEGIN
		RETURN npending
	END Pending;

	PROCEDURE (r: Retry) Do;
	BEGIN
		scheduled := FALSE;
		IF Poll() > 0 THEN scheduled := TRUE; Services.DoLater(retry, Services.Ticks() + pollMs) END
	END Do;

	PROCEDURE IndexOf (m: Kernel.Module; IN olds: ARRAY OF Kernel.Module; n: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (olds[i] # m) DO INC(i) END;
		IF i = n THEN i := -1 END;
		RETURN i
	END IndexOf;

	PROCEDURE ImportersInSet (IN olds: ARRAY OF Kernel.Module; n: INTEGER): BOOLEAN;
		(* каждый загруженный модуль, импортирующий olds[i], — в наборе после i (иначе его новая версия свяжется с
		   прежней olds[i], а прежняя olds[i] не выгрузится никогда). Отказ — refusedBy, refusedFor. *)
		VAR x: Kernel.Module; j, i, k: INTEGER;
	BEGIN
		IF mutNoImporters IN mutations THEN RETURN TRUE END;
		x := Kernel.modList;
		WHILE x # NIL DO
			IF x.refcnt >= 0 THEN
				k := IndexOf(x, olds, n);
				FOR j := 0 TO x.nofimps - 1 DO
					i := IndexOf(x.imports[j], olds, n);
					IF (i >= 0) & (k <= i) THEN
						Kernel.GetModName(x, refusedBy); Kernel.GetModName(olds[i], refusedFor); RETURN FALSE
					END
				END
			END;
			x := x.next
		END;
		RETURN TRUE
	END ImportersInSet;

	PROCEDURE AddPending (IN tmp: ARRAY OF CHAR);
	BEGIN
		pending[npending] := tmp$; INC(npending);
		IF ~scheduled THEN scheduled := TRUE; Services.DoLater(retry, Services.Ticks() + pollMs) END
	END AddPending;

	PROCEDURE RollBack (IN names: ARRAY OF ARRAY OF CHAR; IN olds: ARRAY OF Kernel.Module; IN tmps: ARRAY OF Kernel.Name; IN named: ARRAY OF BOOLEAN;
		from: INTEGER);
		(* откат шагов from .. 0, где имя передал WebReload (без замены сессий): имя — прежней версии, новая
		   выгружается (её CLOSE возвращает прежние обработчики). Шаг с заменой сессий ActorV не откатывается — на
		   нём откат и кончается (failedAt говорит, докуда дошло). *)
		VAR i: INTEGER; m: Kernel.Module;
	BEGIN
		i := from;
		WHILE (i >= 0) & named[i] DO
			m := Kernel.ThisLoadedMod(names[i]);	(* новая версия под именем модуля *)
			IF m # NIL THEN
				TakeName(olds[i], m);
				IF ~TryUnload(tmps[i]) THEN AddPending(tmps[i]) END
			END;
			DEC(i)
		END
	END RollBack;

	PROCEDURE ReloadSet* (IN names, files: ARRAY OF ARRAY OF CHAR; n, timeoutMs: INTEGER): BOOLEAN;
		(** Заменить загруженные модули names[0 .. n-1] кодом из files (как Reload) одним шагом — так меняется модуль,
			который импортируют (refcnt > 0): вместе с ним в набор входят все его импортёры, после него (импортируемый
			раньше импортёра). Новые версии грузятся по порядку: новая names[i] получает имя до загрузки следующих, и
			их импорт связывается с ней. Прежние версии выгружаются в обратном порядке (сначала импортёры).
			Пред: главная нить — 22; 0 < n <= 16 — 20.
			Пост: TRUE — res = done или oldKept, как у Reload. FALSE — ничего не менялось (res = notLoaded, full,
			importedBy: загруженный модуль refusedBy импортирует refusedFor и не стоит в наборе после него), или
			res = loadFailed / swapFailed на шаге failedAt: шаги до него откатываются, кроме шагов с заменой сессий
			WebElm (они остаются заменёнными, откат останавливается на них). *)
		VAR olds: ARRAY maxSet OF Kernel.Module; tmps: ARRAY maxSet OF Kernel.Name; named: ARRAY maxSet OF BOOLEAN;
			m: Kernel.Module; i, j: INTEGER; num: ARRAY 12 OF CHAR; all: BOOLEAN;
	BEGIN
		ASSERT(Kernel.InMainThread(), 22); ASSERT((n > 0) & (n <= maxSet), 20);
		loadRes := 0; swapRes := 0; failedAt := -1; refusedBy := ""; refusedFor := "";
		FOR i := 0 TO n - 1 DO
			olds[i] := Kernel.ThisLoadedMod(names[i]);
			IF olds[i] = NIL THEN res := notLoaded; refusedFor := names[i]$; RETURN FALSE END;
			FOR j := 0 TO i - 1 DO ASSERT(olds[j] # olds[i], 21) END
		END;
		IF ~ImportersInSet(olds, n) THEN res := importedBy; RETURN FALSE END;
		IF npending + n > maxPending THEN
			IF Poll() + n > maxPending THEN res := full; RETURN FALSE END
		END;
		FOR i := 0 TO n - 1 DO
			REPEAT
				INC(seq); Strings.IntToString(seq, num); tmps[i] := names[i] + "~r" + num
			UNTIL Kernel.ThisLoadedMod(tmps[i]) = NIL;
			named[i] := FALSE;
			m := StdLoader.ThisModAs(names[i], files[i], tmps[i]);
			IF m = NIL THEN
				res := loadFailed; loadRes := StdLoader.res; failedAt := i; RollBack(names, olds, tmps, named, i - 1); RETURN FALSE
			END;
			IF WebElm.PendingSwaps() > 0 THEN
				(* ActorV.Swap переносит сессии и передаёт имя; при отказе выгружает новую версию — её CLOSE
				   возвращает прежние обработчики маршрутов *)
				IF ~WebElm.CommitSwaps(timeoutMs, swapRes) THEN
					res := swapFailed; failedAt := i; RollBack(names, olds, tmps, named, i - 1); RETURN FALSE
				END
			ELSE
				TakeName(m, olds[i]); named[i] := TRUE
			END
		END;
		(* прежние версии: сначала импортёры, тогда refcnt импортируемых падает до 0 *)
		all := TRUE;
		IF mutUnloadForward IN mutations THEN
			FOR i := 0 TO n - 1 DO IF ~TryUnload(tmps[i]) THEN all := FALSE; AddPending(tmps[i]) END END
		ELSE
			FOR i := n - 1 TO 0 BY -1 DO IF ~TryUnload(tmps[i]) THEN all := FALSE; AddPending(tmps[i]) END END
		END;
		IF all THEN res := done ELSE res := oldKept END;
		RETURN TRUE
	END ReloadSet;

	PROCEDURE Reload* (IN name, file: ARRAY OF CHAR; timeoutMs: INTEGER): BOOLEAN;
		(** Заменить загруженный модуль name кодом из файла file (имя-путь, как у StdLoader.ThisModAs), не
			останавливая сервер. timeoutMs — срок тихой точки сессий (ActorV.Swap). Пост: TRUE — новая версия под
			именем name (res = done или oldKept); FALSE — res: notLoaded, loadFailed, swapFailed, full, importedBy
			(name импортирует refusedBy — менять вместе с ним, ReloadSet); прежняя версия работает как была.
			Пред: главная нить — 22. *)
		VAR names, files: ARRAY 1 OF Kernel.Name;
	BEGIN
		names[0] := name$; files[0] := file$;
		RETURN ReloadSet(names, files, 1, timeoutMs)
	END Reload;

BEGIN
	NEW(retry)
CLOSE
	IF scheduled THEN Services.RemoveAction(retry) END
END WebReload.
