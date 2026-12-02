MODULE Gl3d_devAudio;
(** Тесты синтеза звука 3D-окна (Gl3dAudioSynth): детерминизм и хеш буфера, слои (гул, моторы, панорама, гудки, птицы),
	зависимость от машин, расстояния и времени суток, диапазон отсчётов, ноль выделений. SDL не нужен. Модуль общий для ядер
	std и active: синтез от ядра не зависит. «Кадр» теста — 1/60 с (367 отсчётов), как при 60 кадрах/с окна. *)

	IMPORT S := Gl3dAudioSynth, Math, Kernel, UnitAssert;

	CONST
		Chunk = 367; FrameDt = 1.0 / 60;
		Golden = 2939604094;	(* хеш 10 секунд (измеряемая часть) сцены TestGoldenHash *)

	VAR
		buf: ARRAY 2 * Chunk OF SHORTINT;
		cars: ARRAY 16 OF S.Car;
		rmsL, rmsR: REAL; peak, maxStep, prevL: INTEGER; hash: LONGINT;

	PROCEDURE SetCar (i, id: INTEGER; x, z, v: REAL);
	BEGIN
		cars[i].id := id; cars[i].x := x; cars[i].z := z; cars[i].v := v
	END SetCar;

	PROCEDURE Run (secs: INTEGER; cy: REAL; n: INTEGER; sun: REAL);
	(* Слушатель в (0, cy, 0), взгляд на север (0, -1). Первые 2 с — прогрев (сглаживание и фильтры), остальное измеряется:
		rmsL, rmsR, peak, hash — по измеряемой части; 2 с до измерения не считаются. *)
		VAR t, i, a, warm: INTEGER; sl, sr: REAL; cnt: LONGINT;
	BEGIN
		warm := 120; sl := 0; sr := 0; cnt := 0; peak := 0; maxStep := 0; prevL := 0; hash := S.HashInit;
		FOR t := 1 TO secs * 60 DO
			S.Scene(0, cy, 0, 0, -1, cars, n, sun, FrameDt);
			S.Render(buf, Chunk);
			IF t > warm THEN
				FOR i := 0 TO Chunk - 1 DO
					sl := sl + buf[2 * i] * 1.0 * buf[2 * i]; sr := sr + buf[2 * i + 1] * 1.0 * buf[2 * i + 1];
					a := ABS(buf[2 * i] - prevL); IF a > maxStep THEN maxStep := a END; prevL := buf[2 * i];
					a := ABS(buf[2 * i]); IF a > peak THEN peak := a END;
					a := ABS(buf[2 * i + 1]); IF a > peak THEN peak := a END
				END;
				INC(cnt, Chunk);
				hash := S.Hash(buf, 2 * Chunk, hash)
			END
		END;
		IF cnt > 0 THEN rmsL := Math.Sqrt(sl / cnt); rmsR := Math.Sqrt(sr / cnt) ELSE rmsL := 0; rmsR := 0 END
	END Run;

	PROCEDURE Level (): REAL;
	BEGIN
		RETURN Math.Sqrt((rmsL * rmsL + rmsR * rmsR) / 2)
	END Level;

	PROCEDURE ScatterFar (n: INTEGER);
	(* n стоящих машин на 140 м: моторы почти не слышны, остаётся «занятость» гула *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO SetCar(i, 100 + i, 140 * (i MOD 2 * 2 - 1) * 0.7, 140 * 0.7, 5) END
	END ScatterFar;

	PROCEDURE TestDeterministic*;
		VAR h1, h2, h3: LONGINT;
	BEGIN
		SetCar(0, 1, 5, -10, 8); SetCar(1, 2, -12, -30, 0); SetCar(2, 3, 30, 5, 14);
		S.Reset(7); Run(4, 20, 3, 20); h1 := hash;
		S.Reset(7); Run(4, 20, 3, 20); h2 := hash;
		S.Reset(8); Run(4, 20, 3, 20); h3 := hash;
		UnitAssert.EqualInt(h1, h2, "одно зерно и одна сцена — один хеш");
		UnitAssert.True(h1 # h3, "другое зерно — другой шум")
	END TestDeterministic;

	PROCEDURE TestGoldenHash*;
	(* десять секунд сцены с шестью машинами, затором и днём: хеш зафиксирован *)
	BEGIN
		SetCar(0, 1, 6, -12, 9); SetCar(1, 2, -14, -40, 0); SetCar(2, 3, -16, -42, 0); SetCar(3, 4, -15, -46, 0);
		SetCar(4, 5, 33, 7, 14); SetCar(5, 6, -3, 25, 4);
		S.Reset(42); Run(12, 8, 6, 30);
		UnitAssert.EqualInt(Golden, hash, "хеш 10 с сцены")
	END TestGoldenHash;

	PROCEDURE TestHumGrowsWithCars*;
		VAR quiet, busy: REAL;
	BEGIN
		S.Reset(3); Run(5, 2, 0, -20); quiet := Level();
		ScatterFar(12); S.Reset(3); Run(5, 2, 12, -20); busy := Level();
		UnitAssert.True(quiet > 1, "ночью без машин не полная тишина (гул)");
		UnitAssert.True(busy > quiet * 1.8, "двенадцать машин рядом — гул заметно громче")
	END TestHumGrowsWithCars;

	PROCEDURE TestQuieterAtNight*;
		VAR dayL, nightL: REAL;
	BEGIN
		SetCar(0, 1, 15, -20, 10); SetCar(1, 2, -20, -30, 6);
		S.Reset(5); Run(8, 3, 2, 35); dayL := Level();
		S.Reset(5); Run(8, 3, 2, -25); nightL := Level();
		UnitAssert.True(nightL < dayL * 0.8, "ночью тише")
	END TestQuieterAtNight;

	PROCEDURE TestDistance*;
		VAR near, far: REAL;
	BEGIN
		SetCar(0, 1, 0, -10, 12);
		S.Reset(9); Run(4, 1, 1, -25); near := Level();
		SetCar(0, 1, 0, -110, 12);
		S.Reset(9); Run(4, 1, 1, -25); far := Level();
		UnitAssert.True(near > far * 1.3, "машина в 10 м слышнее машины в 110 м");
		SetCar(0, 1, 0, -170, 12);
		S.Reset(9); Run(4, 1, 1, -25);
		UnitAssert.EqualInt(0, S.voicesOn, "дальше 160 м мотора нет")
	END TestDistance;

	PROCEDURE TestEngineAudible*;
	(* регресс «слышен только гул»: рядом с машиной мотор явно громче фона; высота камеры — над землёй *)
		VAR bg, withCar: REAL;
	BEGIN
		S.Reset(21); Run(5, 3, 0, 20); bg := Level();
		SetCar(0, 1, 8, -4, 12);
		S.Reset(21); Run(5, 3, 1, 20); withCar := Level();
		UnitAssert.True(withCar > bg * 3, "мотор в 9 м громче фона втрое");
		UnitAssert.True(S.nearest < 10, "ближайшая машина сосчитана");
		UnitAssert.True(S.engine > 0.3, "цель громкости мотора рядом заметна")
	END TestEngineAudible;

	PROCEDURE TestPan*;
	(* взгляд на север: справа — восток (+x) *)
	BEGIN
		SetCar(0, 1, 7, -1, 12);
		S.Reset(11); Run(4, 1, 1, -25);
		UnitAssert.True(rmsR > rmsL * 1.15, "машина справа звучит в правом канале");
		SetCar(0, 1, -7, -1, 12);
		S.Reset(11); Run(4, 1, 1, -25);
		UnitAssert.True(rmsL > rmsR * 1.15, "машина слева звучит в левом канале")
	END TestPan;

	PROCEDURE TestPitchFromSpeed*;
	BEGIN
		SetCar(0, 1, 5, -10, 0); S.Reset(1); Run(1, 1, 1, 20);
		UnitAssert.EqualReal(40, S.VoiceTone(1), 0.01, "на холостом 40 Гц");
		SetCar(0, 1, 5, -10, 20); Run(1, 1, 1, 20);
		UnitAssert.EqualReal(110, S.VoiceTone(1), 0.01, "20 м/с — 110 Гц");
		UnitAssert.EqualReal(-1, S.VoiceTone(77), 0.01, "у чужой машины голоса нет")
	END TestPitchFromSpeed;

	PROCEDURE TestVoiceFollowsId*;
	(* список перемешался — голоса остались за своими машинами, тон не перепутан *)
	BEGIN
		SetCar(0, 10, 5, -10, 4); SetCar(1, 20, -6, -12, 16);
		S.Reset(2); Run(1, 1, 2, 20);
		SetCar(0, 20, -6, -12, 16); SetCar(1, 10, 5, -10, 4);
		Run(1, 1, 2, 20);
		UnitAssert.EqualInt(2, S.voicesOn, "два голоса");
		UnitAssert.EqualReal(40 + 3.5 * 4, S.VoiceTone(10), 0.01, "машина 10");
		UnitAssert.EqualReal(40 + 3.5 * 16, S.VoiceTone(20), 0.01, "машина 20")
	END TestVoiceFollowsId;

	PROCEDURE TestVoiceLimit*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 15 DO SetCar(i, i + 1, 3 + i, -8 - i, 7) END;
		S.Reset(2); Run(3, 1, 16, 20);
		UnitAssert.EqualInt(S.Voices, S.voicesOn, "голосов не больше восьми")
	END TestVoiceLimit;

	PROCEDURE TestJamHorns*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 3 DO SetCar(i, i + 1, -10 + 2 * i, -30 - 3 * i, 0) END;
		S.Reset(4); Run(60, 2, 4, 25);
		UnitAssert.True(S.hornsStarted >= 1, "в пробке за минуту гудят");
		UnitAssert.True(S.hornsStarted <= 25, "гудят редко (не чаще раза в 1,5 с)");
		FOR i := 0 TO 1 DO SetCar(i, i + 1, -10 + 2 * i, -30, 0) END;
		S.Reset(4); Run(60, 2, 2, 25);
		UnitAssert.EqualInt(0, S.hornsStarted, "две стоящие машины — не пробка")
	END TestJamHorns;

	PROCEDURE TestBirds*;
	BEGIN
		S.Reset(6); Run(30, 5, 0, 30);
		UnitAssert.True(S.birdsStarted >= 3, "днём низко — щебет");
		S.Reset(6); Run(30, 5, 0, -20);
		UnitAssert.EqualInt(0, S.birdsStarted, "ночью птиц нет");
		S.Reset(6); Run(40, 5, 0, -4);
		UnitAssert.True(S.birdsStarted >= 1, "на рассвете (солнце -4 градуса) птицы уже есть");
		S.Reset(6); Run(30, 300, 0, 30);
		UnitAssert.EqualInt(0, S.birdsStarted, "с высоты 300 м птиц нет")
	END TestBirds;

	PROCEDURE TestWindGrowsWithHeight*;
		VAR low, high: REAL;
	BEGIN
		S.Reset(12); Run(8, 2, 0, -30); low := Level();
		S.Reset(12); Run(8, 500, 0, 30); high := Level();
		UnitAssert.True(high > low, "на высоте ветер слышнее")
	END TestWindGrowsWithHeight;

	PROCEDURE TestNoClicks*;
	(* моторы на разных скоростях и расстояниях, без гудков: скачка отсчёта нет (регресс: аргумент SinP вне 0..1 давал треск) *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 7 DO SetCar(i, i + 1, -20 + 5 * i, -6 - 3 * i, 2 * i + 1) END;
		S.Reset(15); Run(10, 2, 8, -20);
		UnitAssert.True(peak > 300, "звук есть");
		UnitAssert.True(maxStep * 3 < peak, "соседние отсчёты не скачут: шаг меньше трети пика")
	END TestNoClicks;

	PROCEDURE TestRange*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 15 DO SetCar(i, i + 1, 2 + i * 0.5, -3 - i, 0) END;
		S.Reset(13); Run(20, 1, 16, 30);
		UnitAssert.True(peak < 30000, "отсчёты в пределах 16 бит с запасом");
		UnitAssert.True(peak > 500, "звук есть")
	END TestRange;

	PROCEDURE TestNoAllocation*;
		VAR a0: LONGINT; i: INTEGER;
	BEGIN
		FOR i := 0 TO 5 DO SetCar(i, i + 1, 4 + 3 * i, -9 - 4 * i, 3 * i) END;
		S.Reset(14); Run(3, 2, 6, 30);
		a0 := Kernel.AllocCount();
		Run(20, 2, 6, 30);
		UnitAssert.EqualInt(0, Kernel.AllocCount() - a0, "20 с звука без выделений из кучи")
	END TestNoAllocation;

END Gl3d_devAudio.
