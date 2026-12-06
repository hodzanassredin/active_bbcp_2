MODULE Actor_devSwapSameUse;
(** Импортёр модуля Actor_devSwapSame (ADR 0115): загруженный после замены видит новую версию, загруженный до —
	держит прежнюю (замена отказывает, swapInUse). *)

	IMPORT Actor_devSwapSame;

	VAR version*: INTEGER;

BEGIN
	version := Actor_devSwapSame.Version()
END Actor_devSwapSameUse.
