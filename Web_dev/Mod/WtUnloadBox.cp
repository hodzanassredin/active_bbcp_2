MODULE Web_devWtUnloadBox;
(** Модуль договора Web_devWtUnload: тест кладёт сюда приёмщик HTTP/3, тело мишени Web_devWtUnloadH3 ставит на него
	расширение WebTransport со своим слушателем — тест не импортирует мишень, и та выгружается. *)

	IMPORT WebH3;

	VAR acc*: WebH3.Acceptor;

END Web_devWtUnloadBox.
