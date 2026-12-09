MODULE Web_devReloadLib;
(** Библиотека приложения, версия 2 (ADR 0201): тот же интерфейс, другой ответ. Код — в Web_dev/Code/ReloadLibB
	(tools/env.sh compile_alt). *)

	PROCEDURE Text* (OUT s: ARRAY OF SHORTCHAR);
	BEGIN
		s := "lib2"
	END Text;

END Web_devReloadLib.
