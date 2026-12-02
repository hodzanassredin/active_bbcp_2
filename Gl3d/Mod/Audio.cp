MODULE Gl3dAudio;
(**
	Звук 3D-окна города: устройство SDL2 и очередь, расчёт — в Gl3dAudioSynth (всё синтезом, без файлов; слои — в его
	описании). Обратного вызова нет: нить SDL не входит в код Component Pascal, кадр окна сам доливает очередь до 150 мс
	вперёд (SDL_QueueAudio, 22050 Гц, стерео, 16 бит). Без звуковой карты (SDL_AUDIODRIVER=dummy или нет драйвера) Init
	возвращает FALSE, остальные процедуры ничего не делают и ничего не пишут.

	  Init     — открыть устройство; FALSE — звука не будет (молча).
	  Update   — на каждом кадре: камера (x, y, z и единичный взгляд (fx, fz) по горизонту), ближайшие машины IN-массивом
	             (от ближней; id постоянный, скорость м/с), высота солнца (градусы, ObxSun) и dt кадра.
	  Toggle   — выключить или включить звук (в окне — клавиша N); выключенный звук очередь не пополняет.
	  Close    — закрыть устройство.
	Записать звук в файл вместо динамиков: SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE=/tmp/city.raw (сырой s16 стерео 22050).
	Выделений из кучи нет: буфер — глобал модуля.
**)

	IMPORT SYSTEM, Sdl := Gl3dSdl, Syn := Gl3dAudioSynth;

	CONST
		Frame = 4;	(* байт на кадр: два канала по 16 бит *)
		AheadFrames = 3308;	(* 150 мс: запас на долгий кадр окна, чтобы очередь не пустела (треск от недогрузки) *)
		MaxChunk = 1024;

	TYPE
		Car* = Syn.Car;

	VAR
		dev: INTEGER;	(* SDL_AudioDeviceID; 0 — устройства нет *)
		subsys: BOOLEAN;
		muted-: BOOLEAN;
		buf: ARRAY 2 * MaxChunk OF SHORTINT;

	PROCEDURE Active* (): BOOLEAN;
	(** Устройство открыто. *)
	BEGIN
		RETURN dev # 0
	END Active;

	PROCEDURE Nearest* (): REAL;
	(** Расстояние до ближайшей машины последнего Update, м (для строки HUD). *)
	BEGIN
		RETURN Syn.nearest
	END Nearest;

	PROCEDURE Engine* (): REAL;
	(** Наибольшая цель громкости мотора последнего Update, 0..1 (для строки HUD). *)
	BEGIN
		RETURN Syn.engine
	END Engine;

	PROCEDURE Init* (): BOOLEAN;
		VAR want, have: Sdl.AudioSpec; i: INTEGER;
	BEGIN
		IF dev # 0 THEN RETURN TRUE END;
		FOR i := 0 TO Sdl.SpecSize - 1 DO want[i] := 0; have[i] := 0 END;
		IF Sdl.InitSubSystem(Sdl.INIT_AUDIO) # 0 THEN RETURN FALSE END;
		subsys := TRUE;
		SYSTEM.PUT(SYSTEM.ADR(want[0]), Syn.Rate);	(* freq *)
		SYSTEM.PUT(SYSTEM.ADR(want[4]), Sdl.AUDIO_S16 + 2 * 10000H);	(* format (2 байта) и channels (байт 6); silence 0 *)
		SYSTEM.PUT(SYSTEM.ADR(want[8]), 1024);	(* samples; callback = NULL — режим очереди *)
		dev := Sdl.OpenAudioDevice(0, 0, want, have, 0);
		IF dev = 0 THEN Sdl.QuitSubSystem(Sdl.INIT_AUDIO); subsys := FALSE; RETURN FALSE END;
		Syn.Reset(20261202); muted := FALSE;
		Sdl.PauseAudioDevice(dev, 0);
		RETURN TRUE
	END Init;

	PROCEDURE Close*;
	BEGIN
		IF dev # 0 THEN Sdl.ClearQueuedAudio(dev); Sdl.CloseAudioDevice(dev); dev := 0 END;
		IF subsys THEN Sdl.QuitSubSystem(Sdl.INIT_AUDIO); subsys := FALSE END
	END Close;

	PROCEDURE Toggle*;
	BEGIN
		muted := ~muted;
		IF muted & (dev # 0) THEN Sdl.ClearQueuedAudio(dev) END
	END Toggle;

	PROCEDURE Update* (cx, cy, cz, fx, fz: REAL; IN cars: ARRAY OF Car; n: INTEGER; sunElev, dt: REAL);
		VAR need, f, res: INTEGER;
	BEGIN
		IF (dev = 0) OR muted THEN RETURN END;
		Syn.Scene(cx, cy, cz, fx, fz, cars, n, sunElev, dt);
		need := AheadFrames - Sdl.GetQueuedAudioSize(dev) DIV Frame;
		WHILE need > 0 DO
			f := need; IF f > MaxChunk THEN f := MaxChunk END;
			Syn.Render(buf, f);
			res := Sdl.QueueAudio(dev, SYSTEM.ADR(buf[0]), f * Frame);
			IF res # 0 THEN RETURN END;
			DEC(need, f)
		END
	END Update;

	PROCEDURE Demo*;
	(** Звук без окна (Gl3dAudio.Demo, 20 с, реальное время): 0–5 с утро, тихая улица и птицы; 5–10 с машина проезжает слева
		направо; 10–15 с пробка и гудки; 15–20 с та же улица ночью. Для проверки на слух и записи (SDL_AUDIODRIVER=disk). *)
		VAR cars: ARRAY 6 OF Car; t0, t1: INTEGER; t, dt, last, u: REAL; i: INTEGER;
	BEGIN
		IF ~Init() THEN RETURN END;
		t0 := Sdl.GetTicks(); last := 0;
		LOOP
			t := (Sdl.GetTicks() - t0) / 1000.0;
			IF t >= 20 THEN EXIT END;
			dt := t - last; last := t;
			FOR i := 0 TO 5 DO cars[i].id := 0; cars[i].x := 0; cars[i].z := 0; cars[i].v := 0 END;
			IF t < 5 THEN
				cars[0].id := 1; cars[0].x := 60; cars[0].z := -80; cars[0].v := 6;
				Update(0, 3, 0, 0, -1, cars, 1, 25, dt)
			ELSIF t < 10 THEN
				u := t - 5;
				cars[0].id := 2; cars[0].x := -80 + 32 * u; cars[0].z := -15; cars[0].v := 16;
				cars[1].id := 3; cars[1].x := 70 - 20 * u; cars[1].z := -40; cars[1].v := 10;
				Update(0, 2, 0, 0, -1, cars, 2, 25, dt)
			ELSIF t < 15 THEN
				FOR i := 0 TO 5 DO
					cars[i].id := 10 + i; cars[i].x := -14 + 5 * i; cars[i].z := -12 - 4 * (i MOD 2); cars[i].v := 0
				END;
				Update(0, 2, 0, 0, -1, cars, 6, 25, dt)
			ELSE
				FOR i := 0 TO 5 DO
					cars[i].id := 10 + i; cars[i].x := -14 + 5 * i; cars[i].z := -12 - 4 * (i MOD 2); cars[i].v := 0
				END;
				Update(0, 2, 0, 0, -1, cars, 6, -20, dt)
			END;
			Sdl.Delay(16)
		END;
		Sdl.Delay(200);
		Close
	END Demo;

BEGIN
	dev := 0; subsys := FALSE; muted := FALSE
END Gl3dAudio.
