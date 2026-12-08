MODULE System_devLaterBad;
(** Мишень System_devLater, нарушающая правило ADR 0167: ставит действие и работу, CLOSE нет. Записи отдаёт в
	System_devLaterHold, чтобы тест снял их сам после того, как поймал нарушение. *)

	IMPORT Services, H := System_devLaterHold;

	TYPE A = POINTER TO RECORD (Services.Action) END;

	VAR a: A;

	PROCEDURE (a: A) Do;
	BEGIN
		H.ran := TRUE
	END Do;

	PROCEDURE Work;
	BEGIN
		H.ran := TRUE
	END Work;

BEGIN
	IF H.later THEN NEW(a); H.act := a; Services.DoLater(a, Services.Ticks() + 3600 * Services.resolution) END;
	IF H.post THEN H.work := Work; Services.Post(Work) END
END System_devLaterBad.
