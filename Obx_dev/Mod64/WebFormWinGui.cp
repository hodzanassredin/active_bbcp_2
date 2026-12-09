MODULE Obx_devWebFormWinGui;
(** Живой показ окон ObxWebFormWin в BlackBox на экране (п.28, ADR 0108, 0126): tools/test-webform-live.sh.

	Команда Run (хук --BB_RUN) открывает два окна регистрации и окно профиля (привязка к записи), вводит значения
	теми же процедурами, что зовут уведомители элементов, отправляет, закрывает окна через каталог окон хоста и
	проверяет, что места освобождены (Windows.SubscribeClosed). После каждого шага — строка «ObxWebFormWinGui: shot
	<шаг>» и выдержка --HOLD мс (по умолчанию 1500): снимок окна делает скрипт. Итог — «ObxWebFormWinGui: ok=1». *)

	IMPORT Kernel, Services, Dialog, Console, Strings, Views, Windows, ObxWebFormWin;

	CONST
		fName = 0; fEmail = 1; fAge = 2; fPass = 3; fPass2 = 4; fType = 5; fTerms = 8;

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		phase, hold: INTEGER;

	PROCEDURE Say (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr("ObxWebFormWinGui: " + s); Console.WriteLn
	END Say;

	PROCEDURE Fail (IN what: ARRAY OF CHAR);
	BEGIN
		Say("fail " + what); Say("ok=0"); Kernel.Quit(1)
	END Fail;

	PROCEDURE Check (c: BOOLEAN; IN what: ARRAY OF CHAR);
	BEGIN
		IF ~c THEN Fail(what) END
	END Check;

	PROCEDURE Count (IN title: ARRAY OF CHAR): INTEGER;
		(* окон хоста с этим заголовком *)
		VAR w: Windows.Window; t: Views.Title; n: INTEGER;
	BEGIN
		n := 0; w := Windows.dir.First();
		WHILE w # NIL DO
			w.GetTitle(t); IF t = title THEN INC(n) END;
			w := Windows.dir.Next(w)
		END;
		RETURN n
	END Count;

	PROCEDURE CloseAll (IN title: ARRAY OF CHAR);
		VAR w, nx: Windows.Window; t: Views.Title;
	BEGIN
		w := Windows.dir.First();
		WHILE w # NIL DO
			nx := Windows.dir.Next(w); w.GetTitle(t);
			IF t = title THEN Windows.dir.Close(w) END;
			w := nx
		END
	END CloseAll;

	PROCEDURE Front (IN title: ARRAY OF CHAR);
		(* первое окно с этим заголовком — вперёд, для снимка *)
		VAR w: Windows.Window; t: Views.Title;
	BEGIN
		w := Windows.dir.First();
		WHILE w # NIL DO
			w.GetTitle(t); IF t = title THEN Windows.dir.Select(w, Windows.eager); RETURN END;
			w := Windows.dir.Next(w)
		END
	END Front;

	PROCEDURE Fill (w: INTEGER);
	BEGIN
		ObxWebFormWin.SetText(w, fName, "Boris"); ObxWebFormWin.SetText(w, fEmail, "b@c.de"); ObxWebFormWin.SetText(w, fAge, "41");
		ObxWebFormWin.SetText(w, fPass, "secret12"); ObxWebFormWin.SetText(w, fPass2, "secret12");
		ObxWebFormWin.SetOption(w, fType, 0); ObxWebFormWin.SetCheck(w, fTerms, TRUE)
	END Fill;

	PROCEDURE (a: Script) Do;
		VAR e: ARRAY 64 OF CHAR; w: INTEGER;
	BEGIN
		CASE phase OF
		| 0:
			ObxWebFormWin.OpenRegistration; ObxWebFormWin.OpenRegistration; ObxWebFormWin.OpenProfile;
			Check(ObxWebFormWin.Live(0) & ObxWebFormWin.Live(1) & ObxWebFormWin.Live(2), "three slots");
			Check(Count("Registration") = 2, "two registration windows on screen");
			Check(Count("Profile") = 1, "profile window on screen");
			Check(ObxWebFormWin.win[2].txt[0] = "Anna", "profile window shows the record");
			Say("shot three-windows")
		| 1:
			ObxWebFormWin.SetText(0, fName, "a"); ObxWebFormWin.SetText(0, fEmail, "nope");
			ObxWebFormWin.Error(0, fName, e); Check(e = "at least 2 characters", "name error in window 0");
			ObxWebFormWin.Error(1, fName, e); Check(e = "", "window 1 does not see it");
			Fill(1); ObxWebFormWin.SendWin(0); ObxWebFormWin.SendWin(1);
			Check(~ObxWebFormWin.win[0].accepted & (ObxWebFormWin.win[0].status = "fix the errors"), "window 0 rejected");
			Check(ObxWebFormWin.win[1].accepted & (ObxWebFormWin.win[1].status = "accepted"), "window 1 accepted");
			ObxWebFormWin.SetOption(0, fType, 1);
			Check(ObxWebFormWin.Rows(0) = 9, "company group shown in window 0");
			Front("Registration"); Say("shot errors-and-accept")
		| 2:
			ObxWebFormWin.SetText(2, 0, "Vera"); ObxWebFormWin.SendWin(2);
			Check(ObxWebFormWin.win[2].accepted & (ObxWebFormWin.profile.name = "Vera"), "profile saved to the record");
			Front("Profile"); Say("shot profile-saved")
		| 3:
			CloseAll("Registration"); CloseAll("Profile");
			Check((Count("Registration") = 0) & (Count("Profile") = 0), "windows closed");
			FOR w := 0 TO 2 DO Check(~ObxWebFormWin.Live(w), "slot freed on close") END;
			Say("shot closed")
		ELSE
			Say("ok=1"); Kernel.Quit(0)
		END;
		INC(phase);
		Services.DoLater(a, Services.Ticks() + hold)
	END Do;

	PROCEDURE Run*;
		(** Сценарий; вызывается хуком --BB_RUN до главного цикла. *)
		VAR a: Script; s: ARRAY 32 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("HOLD", s, res); hold := 1500;
		IF res = 0 THEN Strings.StringToInt(s, hold, res); IF res # 0 THEN hold := 1500 END END;
		phase := 0;
		NEW(a); Services.DoLater(a, Services.Ticks() + 500)
	END Run;

END Obx_devWebFormWinGui.
