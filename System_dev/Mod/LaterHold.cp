MODULE System_devLaterHold;
(** Общие переменные System_devLater и мишени System_devLaterCode: что мишень ставит в очереди Services и было ли
	исполнено. *)

	VAR
		later*, post*: BOOLEAN;	(** мишень в теле: DoLater своего действия на час вперёд; Post своей работы *)
		ran*: BOOLEAN;	(** код мишени исполнен *)

END System_devLaterHold.
