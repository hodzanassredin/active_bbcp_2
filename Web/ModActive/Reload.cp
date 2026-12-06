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

		maxPending = 16;
		pollMs = 100;

	TYPE
		Retry = POINTER TO RECORD (Services.Action) END;

	VAR
		res-, loadRes-, swapRes-: INTEGER;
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

	PROCEDURE Reload* (IN name, file: ARRAY OF CHAR; timeoutMs: INTEGER): BOOLEAN;
		(** Заменить загруженный модуль name кодом из файла file (имя-путь, как у StdLoader.ThisModAs), не
			останавливая сервер. timeoutMs — срок тихой точки сессий (ActorV.Swap). Пост: TRUE — новая версия под
			именем name (res = done или oldKept); FALSE — res: notLoaded, loadFailed, swapFailed, full; прежняя
			версия работает как была. Пред: главная нить — 22. *)
		VAR old, m: Kernel.Module; tmp: Kernel.Name; num: ARRAY 12 OF CHAR;
	BEGIN
		ASSERT(Kernel.InMainThread(), 22);
		loadRes := 0; swapRes := 0;
		old := Kernel.ThisLoadedMod(name);
		IF old = NIL THEN res := notLoaded; RETURN FALSE END;
		IF npending = maxPending THEN
			IF Poll() = maxPending THEN res := full; RETURN FALSE END
		END;
		REPEAT
			INC(seq); Strings.IntToString(seq, num); tmp := name + "~r" + num
		UNTIL Kernel.ThisLoadedMod(tmp) = NIL;
		m := StdLoader.ThisModAs(name, file, tmp);
		IF m = NIL THEN res := loadFailed; loadRes := StdLoader.res; RETURN FALSE END;
		IF WebElm.PendingSwaps() > 0 THEN
			(* ActorV.Swap переносит сессии и передаёт имя; при отказе выгружает новую версию — её CLOSE
			   возвращает прежние обработчики маршрутов *)
			IF ~WebElm.CommitSwaps(timeoutMs, swapRes) THEN res := swapFailed; RETURN FALSE END
		ELSE
			TakeName(m, old)
		END;
		IF TryUnload(tmp) THEN res := done
		ELSE
			pending[npending] := tmp$; INC(npending); res := oldKept;
			IF ~scheduled THEN scheduled := TRUE; Services.DoLater(retry, Services.Ticks() + pollMs) END
		END;
		RETURN TRUE
	END Reload;

BEGIN
	NEW(retry)
CLOSE
	IF scheduled THEN Services.RemoveAction(retry) END
END WebReload.
