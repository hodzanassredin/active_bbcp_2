MODULE Web_devWtUnload;
(** Слушатель WebTransport приложения за обработчиками фреймворка держит модуль приложения (очередь «Не сделано» п. 13,
	ADR 0163): маршрут WebTransportH2.Endpoint — через Delegates у сторожа WebServer (Web_devWtUnloadH2); расширение
	WebH3Transport на приёмщике HTTP/3 — через сторож WebH3 (Web_devWtUnloadH3). Обе мишени без CLOSE. *)

	IMPORT Kernel, WebServer, WebH3, Box := Web_devWtUnloadBox, UnitAssert;

	CONST h2 = "Web_devWtUnloadH2"; h3 = "Web_devWtUnloadH3";

	VAR srv: WebServer.Server;

	PROCEDURE Unload (IN name: ARRAY OF CHAR);
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(name); IF m # NIL THEN Kernel.UnloadMod(m) END
	END Unload;

	PROCEDURE Setup*;
	BEGIN
		WebServer.mutations := {}; WebH3.mutations := {};
		srv := WebServer.NewServer(); WebServer.SetMain(srv);
		Box.acc := WebH3.NewAcceptor(srv)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WebServer.mutations := {}; WebH3.mutations := {};
		IF srv # NIL THEN IF srv.Unhandle("/wt", srv.Handler("/wt")) THEN END END;
		IF Box.acc # NIL THEN Box.acc.Close; Box.acc := NIL END;
		Unload(h2); Unload(h3);
		IF srv # NIL THEN srv.CloseAll; srv := NIL END
	END Teardown;

	PROCEDURE H2Scenario;
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(h2);
		UnitAssert.True((m # NIL) & (srv.Handler("/wt") # NIL), "мишень загружена, маршрут стоит");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(h2) # NIL, "маршрут со слушателем приложения: выгрузки нет");
		UnitAssert.True(WebServer.refused = "/wt", "отказ с именем маршрута");
		IF srv.Unhandle("/wt", srv.Handler("/wt")) THEN END;
		IF Kernel.ThisLoadedMod(h2) # NIL THEN
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(h2) = NIL, "без маршрута — выгружен")
		END
	END H2Scenario;

	PROCEDURE H3Scenario;
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(h3);
		UnitAssert.True(m # NIL, "мишень загружена");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(h3) # NIL, "расширение со слушателем приложения на приёмщике: выгрузки нет");
		Box.acc.Close;
		IF Kernel.ThisLoadedMod(h3) # NIL THEN
			Kernel.UnloadMod(m);
			UnitAssert.True(Kernel.ThisLoadedMod(h3) = NIL, "приёмщик закрыт — выгружен")
		END
	END H3Scenario;

	PROCEDURE TestProcH2Route*;
	BEGIN H2Scenario
	END TestProcH2Route;

	PROCEDURE TestProcH3Acceptor*;
	BEGIN H3Scenario
	END TestProcH3Acceptor;

	PROCEDURE Red (web, h3m: SET; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Teardown; Setup;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := web; WebH3.mutations := h3m;
		sc;
		WebServer.mutations := {}; WebH3.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	PROCEDURE TestProcMutNoDelegate*;
	BEGIN UnitAssert.True(Red({WebServer.mutNoDelegate}, {}, H2Scenario), "маршрут WebTransport без Delegates ловится")
	END TestProcMutNoDelegate;

	PROCEDURE TestProcMutNoH3Guard*;
	BEGIN UnitAssert.True(Red({}, {WebH3.mutNoGuard}, H3Scenario), "приёмщик HTTP/3 без сторожа ловится")
	END TestProcMutNoH3Guard;

END Web_devWtUnload.
