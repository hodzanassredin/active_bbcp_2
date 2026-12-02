MODULE LinPace;
(**
	Ожидание главного цикла GTK с точностью до срока (ADR 0069).

	Раньше цикл ждал события GTK блокирующе (g_main_context_iteration(TRUE)), а будил его только таймер
	на Dialog.idlePeriod (50 мс): действие Services с notBefore ближе чем через 50 мс всё равно
	выполнялось на следующем «ударе» — исполнитель ActorV, акторы и демо в окне упирались в 20
	порций в секунду.

	Iterate заменяет блокирующий вызов в LinInit.FetchEvent. Правило:
	  - Loop.quantum не ниже Dialog.idlePeriod (обычный режим): как раньше, ждём событие GTK с
	    сердцебиением в idlePeriod мс — кроме действий Services чаще раза в quantum цикл всё равно
	    не выполняет, ждать точнее нечего;
	  - Loop.quantum ниже idlePeriod (его держит исполнитель ActorV, пока у него работа или срок
	    ближе 100 мс): срок действия ближайший по Services.NextDeadline. Срок наступил — GTK
	    опрашивается без ожидания (цикл тут же выполняет действие, не чаще quantum); срок впереди,
	    но ближе idlePeriod — ставится одноразовый таймер GLib ровно на оставшиеся мс и цикл
	    ждёт событие блокирующе: таймер выводит его из ожидания в срок;
	  - срока нет или он дальше idlePeriod — как в обычном режиме.
	Таймер одноразовый: функция возвращает 0, GLib снимает источник сам (g_source_remove не нужен).
	Пока поставленный таймер не сработал и не позже нужного срока, новый не ставится.

	Почему не g_idle_add и не g_main_context_wakeup. Письмо актору шлёт нить цикла (в обработчике
	события GTK, таймере, действии): GLib после обработчика и так возвращает управление циклу, значит
	будить нечего, нужно лишь не ждать дольше срока — это и делают «срок наступил» (опрос без
	ожидания) и таймер на остаток. g_idle_add заставил бы GLib крутиться вхолостую на полном
	процессоре, пока источник стоит. g_main_context_wakeup нужен письму из чужой нити
	(Services.Wake); ActorV однонитевой, такого письма нет, и привязку g_main_context_wakeup (она не
	экспортирована из LinGtk2GLib) ради него не вводим.

	Порча (только для проверки tools/test-pace-gui.sh): параметр командной строки --PACE_MUT=1 —
	«таймер GLib не ставится на срок», цикл просыпается только на сердцебиение. *)

	IMPORT SYSTEM, Services, Loop, Dialog, GLib := LinGtk2GLib, GU := LinGtk4Util;

	VAR
		pending: BOOLEAN;	(* таймер на срок стоит и не сработал *)
		pendAt: LONGINT;	(* срок поставленного таймера, Services.Ticks *)
		mut: INTEGER;	(* 0 — ещё не читали параметр, 1 — нет порчи, 2 — порча *)

	PROCEDURE [ccall] Fire (data: GLib.gpointer): GLib.gboolean;
	BEGIN
		pending := FALSE;
		RETURN 0	(* одноразовый: GLib снимает источник *)
	END Fire;

	PROCEDURE Mutated (): BOOLEAN;
		VAR s: ARRAY 8 OF CHAR; res: INTEGER;
	BEGIN
		IF mut = 0 THEN
			Dialog.GetPar("PACE_MUT", s, res);
			IF (res = 0) & (s = "1") THEN mut := 2 ELSE mut := 1 END
		END;
		RETURN mut = 2
	END Mutated;

	PROCEDURE Iterate*;
	(** Один проход GTK: событие или срок действия Services (см. описание модуля). *)
		VAR dl, now, wait: LONGINT; res: INTEGER;
	BEGIN
		IF Loop.quantum < Dialog.idlePeriod THEN
			dl := Services.NextDeadline();
			IF dl >= 0 THEN
				now := Services.Ticks(); wait := dl - now;
				IF wait <= 0 THEN
					IF ~Mutated() THEN res := GU.Iterate(0); RETURN END
				ELSIF wait < Dialog.idlePeriod THEN
					IF ~Mutated() & (~pending OR (pendAt > dl)) THEN
						pending := TRUE; pendAt := dl;
						res := GLib.g_timeout_add(SHORT(wait), Fire, 0)
					END
				END
			END
		END;
		res := GU.Iterate(1)
	END Iterate;

END LinPace.
