MODULE Actor_devVDebugGui;
(** GUI-сценарий отладчика акторов без участия человека (tools/test-gui.sh Actor_devVDebugGui, под broadwayd).
	Действие в главном цикле заводит акторов с трассой, роняет одного (трап под надзором), открывает окна команд
	ActorVDebugView и считает окна; итог «Actor_devVDebugGui: ok=1 windows=N» — все семь окон открылись, трап не
	убил процесс. *)

	IMPORT Kernel, Services, Console, Strings, Windows, ActorV, ActorVDebug, ActorVDebugView;

	TYPE
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Op = RECORD (ActorV.Msg) op: INTEGER END;
		Echo = RECORD (ActorV.State) n: INTEGER END;
		Go = POINTER TO RECORD (Services.Action) END;

	PROCEDURE Crash;
	BEGIN
		HALT(77)
	END Crash;

	PROCEDURE (VAR s: Echo) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Num DO INC(s.n) | m: Op DO Crash ELSE END
	END Receive;

	PROCEDURE Windows0 (): INTEGER;
		VAR w: Windows.Window; n: INTEGER;
	BEGIN
		n := 0; w := Windows.dir.First();
		WHILE w # NIL DO INC(n); w := Windows.dir.Next(w) END;
		RETURN n
	END Windows0;

	PROCEDURE (a: Go) Do;
		VAR k: ActorV.Kind; sample: Echo; res, i, w0, w1, n: INTEGER; r, none: ActorV.Ref; m: Num; o: Op; ok: BOOLEAN;
			s: ARRAY 16 OF CHAR;
	BEGIN
		ActorV.RegisterKind(sample, k, res); ASSERT(res = ActorV.ok, 100);
		IF ActorVDebug.Enable(0) THEN END;
		ActorV.Clear(none); ok := ActorV.Spawn(k, none, r);
		FOR i := 1 TO 20 DO m.x := i; ok := ActorV.Tell(r, m) END;
		o.op := 1; ok := ActorV.Tell(r, o);
		FOR i := 1 TO 5 DO m.x := i; ok := ActorV.Tell(r, m) END;
		n := ActorV.Run(-1);
		w0 := Windows0();
		ActorVDebugView.Actors; ActorVDebugView.Traps; ActorVDebugView.Dead; ActorVDebugView.Graph;
		ActorVDebugView.Stuck; ActorVDebugView.LettersTop;
		Strings.IntToString(r.kind, s);
		ActorVDebugView.Letters(s + ":" + "0:1");
		w1 := Windows0();
		IF w1 - w0 >= 7 THEN Console.WriteStr("Actor_devVDebugGui: ok=1") ELSE Console.WriteStr("Actor_devVDebugGui: ok=0") END;
		Strings.IntToString(w1 - w0, s); Console.WriteStr(" windows="); Console.WriteStr(s); Console.WriteLn;
		IF w1 - w0 >= 7 THEN Kernel.Quit(0) ELSE Kernel.Quit(1) END
	END Do;

	PROCEDURE Run*;
		VAR a: Go;
	BEGIN
		NEW(a); Services.DoLater(a, Services.Ticks() + 300)
	END Run;

END Actor_devVDebugGui.
