MODULE DemoFixCFloatWinCrt ["msvcrt.dll"];
(** Привязка к msvcrt.dll для DemoFixCFloatWin: вариадическая _snprintf под тремя сигнатурами
	(double дублируется в целый регистр той же позиции) и frexpf (float в xmm0, адрес в rdx). *)

	IMPORT SYSTEM;

	PROCEDURE [ms64] Snp1* ["_snprintf"] (buf: SYSTEM.ADDRESS; n: INTEGER; fmt: SYSTEM.ADDRESS; a: REAL): INTEGER;
	PROCEDURE [ms64] Snp10* ["_snprintf"] (buf: SYSTEM.ADDRESS; n: INTEGER; fmt: SYSTEM.ADDRESS;
		a, b, c, d, e, f, g, h, i, j: REAL): INTEGER;
	PROCEDURE [ms64] SnpMix* ["_snprintf"] (buf: SYSTEM.ADDRESS; n: INTEGER; fmt: SYSTEM.ADDRESS;
		a: INTEGER; x: REAL; b: INTEGER; y: REAL): INTEGER;
	PROCEDURE [ms64] frexpf* (x: SHORTREAL; VAR e: INTEGER): SHORTREAL;

END DemoFixCFloatWinCrt.
