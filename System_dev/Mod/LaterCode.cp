MODULE System_devLaterCode;
(** Мишень System_devLater (ADR 0119, очередь «Не сделано» п. 14): в теле ставит своё действие (DoLater на час вперёд) и
	свою работу (Post) в очереди Services; CLOSE нет — снимать их при выгрузке должен сам Services. *)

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
END System_devLaterCode.
