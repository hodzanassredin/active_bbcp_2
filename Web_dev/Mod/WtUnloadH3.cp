MODULE Web_devWtUnloadH3;
(** Мишень Web_devWtUnload: свой слушатель WebTransport на приёмщике HTTP/3 (WebH3Transport.NewExt), без CLOSE: сторож
	WebH3 спрашивает Ext.Delegates — модуль не выгружается, пока расширение стоит на открытом приёмщике. *)

	IMPORT T := WebTransport, WebH3Transport, Box := Web_devWtUnloadBox;

	TYPE L = POINTER TO RECORD (T.Listener) END;

	PROCEDURE Init;
		VAR l: L;
	BEGIN
		NEW(l);
		Box.acc.SetExt(WebH3Transport.NewExt(T.NewEndpoint(l)))
	END Init;

BEGIN
	Init
END Web_devWtUnloadH3.
