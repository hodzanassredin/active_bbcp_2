MODULE Lin_devWaylandProbe;
(** Проверка GTK4-окон BlackBox на Wayland и HiDPI: tools/test-wayland.sh.

	Команда Run (хук --BB_RUN) ждёт, пока главное окно нарисуется, заводит второй документ и печатает
	по строке на окно: масштаб подложки порта (сколько физических пикселей на пиксель BlackBox),
	удалось ли узнать начало окна (GetOrigin), размер. Затем проверяет поиск окна по точке между окнами
	(Windows.dir.GetThisWindow, им пользуется перетаскивание из окна в окно, оно идёт по положению порта на
	экране): окно с известным началом (рамка BlackBox, внутри неё окна документов) должно найтись по точке
	в своей середине, взятой от его же порта.
	Итог — «WaylandProbe: ok=1» и выход из процесса. Мышь не эмулируется. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, Ports, Windows, StdWindows, LinPorts;

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		phase: INTEGER;
		since: LONGINT;
		script: Script;

	PROCEDURE Say (IN s: ARRAY OF CHAR);
	BEGIN Console.WriteStr("WaylandProbe: " + s); Console.WriteLn
	END Say;

	PROCEDURE Add (VAR s: ARRAY OF CHAR; IN text: ARRAY OF CHAR; n: INTEGER);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(n, d); s := s + text + d
	END Add;

	PROCEDURE Report;
		VAR w, a, found: Windows.Window; i, x, y, px, py, fx, fy, pw, ph, scale: INTEGER;
			ok, hit: BOOLEAN; line: ARRAY 160 OF CHAR; port: Ports.Port;
	BEGIN
		a := NIL; i := 0; w := Windows.dir.First();
		WHILE w # NIL DO
			scale := 0; ok := FALSE; x := 0; y := 0; line := "window";
			WITH w: StdWindows.Window DO
				ok := w.backend.GetOrigin(x, y); line := line + " " + w.title$
			END;
			port := w.port;
			WITH port: LinPorts.Port DO scale := port.Scale() ELSE END;
			port.GetSize(pw, ph);
			Add(line, " scale=", scale); Add(line, " size=", pw); Add(line, "x", ph);
			IF ok THEN line := line + " origin=ok" ELSE line := line + " origin=no" END;
			Say(line);
			IF ok & (a = NIL) THEN a := w END;
			INC(i); w := Windows.dir.Next(w)
		END;
		line := ""; Add(line, "windows=", i); Say(line);
		hit := FALSE;
		IF a # NIL THEN
			a.port.GetSize(pw, ph);
			px := pw DIV 2; py := ph DIV 2;
			Windows.dir.GetThisWindow(a.port, px, py, fx, fy, found);
			hit := (found = a) & (fx = px) & (fy = py)
		END;
		IF hit THEN Say("hit=ok") ELSE Say("hit=no") END
	END Report;

	PROCEDURE (s: Script) Do;
		VAR now: LONGINT; res: INTEGER;
	BEGIN
		now := Services.Ticks();
		CASE phase OF
		| 0: IF now - since > 2500 THEN
				Dialog.Call("StdCmds.New", "", res); INC(phase); since := now
			END
		| 1: IF now - since > 2000 THEN
				Report; Say("ok=1"); Kernel.Quit(0)
			END
		END;
		Services.DoLater(s, Services.Ticks() + 100)
	END Do;

	PROCEDURE Run*;
	BEGIN
		NEW(script); phase := 0; since := Services.Ticks();
		Services.DoLater(script, Services.Ticks() + 100)
	END Run;

END Lin_devWaylandProbe.
