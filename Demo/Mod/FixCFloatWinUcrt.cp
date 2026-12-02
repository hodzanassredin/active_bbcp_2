MODULE DemoFixCFloatWinUcrt ["ucrtbase.dll"];
(** Привязка к вещественным функциям ucrtbase.dll для DemoFixCFloatWin (Windows x64, [ms64]). *)

	PROCEDURE [ms64] sqrtf* (x: SHORTREAL): SHORTREAL;
	PROCEDURE [ms64] powf* (x, y: SHORTREAL): SHORTREAL;
	PROCEDURE [ms64] fmaxf* (x, y: SHORTREAL): SHORTREAL;
	PROCEDURE [ms64] fmaf* (x, y, z: SHORTREAL): SHORTREAL;
	PROCEDURE [ms64] scalbnf* (x: SHORTREAL; n: INTEGER): SHORTREAL;
	PROCEDURE [ms64] _jn* (n: INTEGER; x: REAL): REAL;
	PROCEDURE [ms64] pow* (x, y: REAL): REAL;
	PROCEDURE [ms64] ldexp* (x: REAL; n: INTEGER): REAL;
	PROCEDURE [ms64] fma* (x, y, z: REAL): REAL;

END DemoFixCFloatWinUcrt.
