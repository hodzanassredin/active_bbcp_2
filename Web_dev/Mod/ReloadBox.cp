MODULE Web_devReloadBox;
(** Модуль договора для Web_devReloadSrc (ADR 0154): тело приложения кладёт сюда свой источник тела ответа, тест его
	берёт — тест не импортирует модуль приложения, и тот выгружается. *)

	IMPORT WebServer;

	VAR src*: WebServer.Source;

END Web_devReloadBox.
