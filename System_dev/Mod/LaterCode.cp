MODULE System_devLaterCode;
(** Мишень System_devLater, соблюдающая правило ADR 0167: в теле ставит своё действие (DoLater на час вперёд) и свою
	работу (Post) в очереди Services, в CLOSE снимает их сама (RemoveAction, RemovePosted). Ядро о очередях не знает. *)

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
	IF H.later THEN NEW(a); Services.DoLater(a, Services.Ticks() + 3600 * Services.resolution) END;
	IF H.post THEN Services.Post(Work) END
CLOSE
	Services.RemoveAction(a); Services.RemovePosted(Work)
END System_devLaterCode.
