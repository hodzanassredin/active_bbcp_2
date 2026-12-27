MODULE System_devLaterHold;
(** Общие переменные System_devLater и мишеней System_devLaterCode (правило соблюдает) и System_devLaterBad (нарушает):
	что мишень ставит в очереди Services, было ли исполнено и чем тест снимает записи нарушителя. *)

	IMPORT Services;

	VAR
		later*, post*: BOOLEAN;	(** мишень в теле: DoLater своего действия на час вперёд; Post своей работы *)
		ran*: BOOLEAN;	(** код мишени исполнен *)
		act*: Services.Action;	(** действие нарушителя: тест снимает его сам после проверки *)
		work*: Services.Work;	(** работа нарушителя: то же *)

END System_devLaterHold.
