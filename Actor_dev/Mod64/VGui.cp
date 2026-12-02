MODULE Actor_devVGui;
(** Проверка исполнителя ActorV в окне BlackBox (ADR 0069): tools/test-pace-gui.sh.

	Команда Run (хук --BB_RUN) в живом главном цикле GTK меряет три вещи и печатает строки
	«ActorVGui: …»:
	  fps      — кадры актора с таймером ActorV.After(16 мс), письмо «Кадр» шлёт сам актор себе: сколько
	             кадров в секунду успевает исполнитель (цель около 60);
	  latency  — письмо «извне»: таймер GLib на 37 мс (не кратен 50 мс) шлёт актору письмо с временем
	             отправки; задержка = время разбора минус время отправки, мс (до ADR 0069 — до 50 мс,
	             после — около миллисекунды);
	  heap_allocs — выделений кучи за время кадров (исполнитель и таймеры не выделяют: 0);
	  idle_cpu — процессорное время процесса в простое (ни писем, ни сроков ближе 3 с), в процентах от
	             стенных часов: цикл должен спать.
	Пороги и вердикт — в сценарии: модуль только меряет. Мышь не эмулируется. *)

	IMPORT SYSTEM, Kernel, Services, Console, Strings, ActorV, Libc := LinLibc, GLib := LinGtk2GLib;

	CONST
		frameMs = 16; fpsMs = 3000; pings = 60; pingMs = 37; idleMs = 3000;

	TYPE
		Frame = RECORD (ActorV.Msg) pad: INTEGER END;
		Ping = RECORD (ActorV.Msg) sent: LONGINT END;
		Probe = RECORD (ActorV.State) frames: INTEGER END;

		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		kind: ActorV.Kind; me: ActorV.Ref;
		phase: INTEGER;
		t0, cpu0, allocs0: LONGINT;
		frames: INTEGER;
		pinged, got: INTEGER; latSum, latMax: LONGINT;
		pingTimer: INTEGER; timerOn: BOOLEAN;
		script: Script;

	PROCEDURE Say (IN what: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr("ActorVGui: " + what + "="); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR s: Probe) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR f: Frame; id: INTEGER; ok: BOOLEAN; d: LONGINT;
	BEGIN
		WITH m: Frame DO
			IF phase = 1 THEN INC(frames); f.pad := 0; ok := ActorV.After(self, frameMs, f, id) END
		| m: Ping DO
			d := Services.Ticks() - m.sent; INC(got); INC(latSum, d); IF d > latMax THEN latMax := d END
		ELSE
		END
	END Receive;

	PROCEDURE [ccall] PingTick (data: GLib.gpointer): GLib.gboolean;
		VAR p: Ping; ok: BOOLEAN;
	BEGIN
		IF (phase = 2) & (pinged < pings) THEN
			p.sent := Services.Ticks(); ok := ActorV.Tell(me, p); INC(pinged)
		END;
		IF timerOn & (phase = 2) THEN RETURN 1 ELSE timerOn := FALSE; RETURN 0 END
	END PingTick;

	PROCEDURE Quit (code: INTEGER);
	BEGIN
		ActorV.Detach; Kernel.Quit(code)
	END Quit;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; f: Frame; id, res: INTEGER; ok: BOOLEAN;
	BEGIN
		now := Services.Ticks();
		IF phase = 1 THEN
			IF now - t0 >= fpsMs THEN
				Say("fps_x10", frames * 10000 DIV SHORT(now - t0)); Say("frames", frames);
				Say("heap_allocs", Kernel.AllocCount() - allocs0);
				phase := 2; pinged := 0; got := 0; latSum := 0; latMax := 0; timerOn := TRUE;
				res := GLib.g_timeout_add(pingMs, PingTick, 0);
				Services.DoLater(a, now + 200)
			ELSE Services.DoLater(a, now + 100)
			END
		ELSIF phase = 2 THEN
			IF got >= pings THEN
				Say("latency_avg_x10", latSum * 10 DIV got); Say("latency_max", latMax); Say("pings", got);
				phase := 3; t0 := now; cpu0 := Libc.clock();
				Services.DoLater(a, now + idleMs)
			ELSIF now - t0 > 60000 THEN Console.WriteStr("ActorVGui: ok=0 timeout"); Console.WriteLn; Quit(1)
			ELSE Services.DoLater(a, now + 100)
			END
		ELSE
			Say("idle_cpu_x10", (Libc.clock() - cpu0) DIV SHORT(now - t0));
			Console.WriteStr("ActorVGui: done=1"); Console.WriteLn; Quit(0)
		END
	END Do;

	PROCEDURE Run*;
		VAR s: Probe; f: Frame; p: Ping; ok: BOOLEAN; res, id: INTEGER; none: ActorV.Ref;
	BEGIN
		ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
		ActorV.RegisterMsg(f, res); ASSERT(res = ActorV.ok, 101);
		ActorV.RegisterMsg(p, res); ASSERT(res = ActorV.ok, 102);
		ActorV.Clear(none); ok := ActorV.Spawn(kind, none, me); ASSERT(ok, 103);
		ActorV.Attach;
		phase := 1; frames := 0; t0 := Services.Ticks(); allocs0 := Kernel.AllocCount();
		f.pad := 0; ok := ActorV.After(me, frameMs, f, id);
		NEW(script); Services.DoLater(script, t0 + 100)
	END Run;

END Actor_devVGui.
