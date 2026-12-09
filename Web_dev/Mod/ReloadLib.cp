MODULE Web_devReloadLib;
(** Библиотека приложения, которую импортирует Web_devReloadUse (refcnt > 0), версия 1 (ADR 0201). Версия 2 —
	ReloadLibB.cp, тот же MODULE и тот же интерфейс, код в Web_dev/Code/ReloadLibB. *)

	PROCEDURE Text* (OUT s: ARRAY OF SHORTCHAR);
	BEGIN
		s := "lib1"
	END Text;

END Web_devReloadLib.
