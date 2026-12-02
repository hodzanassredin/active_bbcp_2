MODULE Gl3dProbe;
(**
	Проба: окно SDL2 с контекстом OpenGL из консольного BlackBox (amd64).
	Привязки Sdl2Lin/OglOpenGL32 — сторонние (пакеты Paket Sdl2 и Ogl), ставятся tools/paket-sdl.sh.
	Gl3dProbe.Run  — вращающийся цветной куб, выход по Esc/закрытию окна/через 6 с; кадр 30 сохраняется
	                  в Gl3d/frame.ppm (glReadPixels), число кадров и среднее время кадра печатаются.
	Gl3dProbe.Bench — стоимость кадра (мс) на N треугольников: непосредственный режим и вершинный массив.
	Всё идёт на главной нити процесса: SDL требует создавать окно и качать события на той же нити.
**)

	IMPORT SYSTEM, Kernel, Services, Console, Strings, Files, Log, Sdl2Lin, Sdl2CTypes, Sdl2Const, Sdl2Utf, GL := OglOpenGL32, Flt := Gl3dFlt, Gl3dSdl;

	CONST
		W = 640; H = 480;
		Esc = 27;
		MaxTris = 200000;

	TYPE
		Frame = POINTER TO RECORD (Services.Action) END;

	VAR
		win: Sdl2CTypes.Window;
		ctx: Sdl2CTypes.GLContext;
		verts: POINTER TO ARRAY OF REAL;
		cols: POINTER TO ARRAY OF REAL;
		info: ARRAY 160 OF CHAR;
		gframes: INTEGER; gang: REAL; gt0: LONGINT;

	PROCEDURE Bits (x: SHORTREAL): REAL;
	(* float в младших 32 битах REAL — так его читает libGL из xmm (см. Gl3dFlt) *)
		VAR r: REAL; i: INTEGER;
	BEGIN
		i := SYSTEM.VAL(INTEGER, x);
		r := 0; SYSTEM.PUT(SYSTEM.ADR(r), i);
		RETURN r
	END Bits;

	PROCEDURE ErrorText;
		VAR p: Sdl2CTypes.pchar;
	BEGIN
		p := Sdl2Lin.GetError();
		IF p # NIL THEN Log.String("SDL: " + p$); Log.Ln END
	END ErrorText;

	PROCEDURE Ms (ticks: LONGINT): REAL;
	BEGIN
		RETURN 1000.0 * ticks / Sdl2Lin.GetPerformanceFrequency()
	END Ms;

	PROCEDURE Open (title: ARRAY OF CHAR; vsync: BOOLEAN): BOOLEAN;
		VAR t0: ARRAY [align16] 64 OF SHORTCHAR; res: INTEGER; r: Sdl2CTypes.int; s: POINTER TO ARRAY [untagged] OF GL.Ubyte; str: ARRAY 256 OF CHAR;
	BEGIN
		IF Sdl2Lin.Init(ORD(Sdl2Const.INIT_VIDEO + Sdl2Const.INIT_EVENTS)) # 0 THEN ErrorText; RETURN FALSE END;
		r := Sdl2Lin.GL_SetAttribute(SHORT(CHR(Sdl2Const.GL_DOUBLEBUFFER)), 1);
		r := Sdl2Lin.GL_SetAttribute(SHORT(CHR(Sdl2Const.GL_DEPTH_SIZE)), 24);
		Sdl2Utf.StringToUtf8(title, t0, res);
		win := Sdl2Lin.CreateWindow(t0, Sdl2Const.WINDOWPOS_UNDEFINED, Sdl2Const.WINDOWPOS_UNDEFINED, W, H,
			ORD(Sdl2Const.WINDOW_OPENGL + Sdl2Const.WINDOW_SHOWN));
		IF win = NIL THEN ErrorText; RETURN FALSE END;
		ctx := Sdl2Lin.GL_CreateContext(win);
		IF ctx = NIL THEN ErrorText; RETURN FALSE END;
		Sdl2Lin.GL_MakeCurrent(win, ctx);
		IF vsync THEN r := Gl3dSdl.SwapInterval(1) ELSE r := Gl3dSdl.SwapInterval(0) END;
		Log.String("vsync "); Log.Int(r); Log.Ln;
		Log.String('context ok'); Log.Ln;
		s := GL.GetString(GL.GL_VERSION);
		IF s = NIL THEN Log.String('GetString = NIL, glGetError ' ); Log.Int(GL.GetError()); Log.Ln; RETURN FALSE END;
		str := s$;
		Log.String("GL_VERSION: " + str); Log.Ln;
		s := GL.GetString(GL.GL_RENDERER); str := s$;
		Log.String("GL_RENDERER: " + str); Log.Ln;
		RETURN TRUE
	END Open;

	PROCEDURE Close;
	BEGIN
		IF ctx # NIL THEN Sdl2Lin.GL_DeleteContext(ctx); ctx := NIL END;
		IF win # NIL THEN Sdl2Lin.DestroyWindow(win); win := NIL END;
		Sdl2Lin.Quit
	END Close;

	PROCEDURE Setup;
		VAR a: REAL;
	BEGIN
		GL.Viewport(0, 0, W, H);
		GL.MatrixMode(GL.GL_PROJECTION); GL.LoadIdentity;
		a := W / H;
		GL.Frustum(-0.5 * a, 0.5 * a, -0.5, 0.5, 1.0, 100.0);
		GL.MatrixMode(GL.GL_MODELVIEW); GL.LoadIdentity;
		GL.Enable(GL.GL_DEPTH_TEST);
		Flt.ClearColor(Bits(0.1), Bits(0.1), Bits(0.25), Bits(1.0))
	END Setup;

	PROCEDURE Face (r, g, b: REAL; x0, y0, z0, x1, y1, z1, x2, y2, z2, x3, y3, z3: REAL);
	BEGIN
		GL.Color3d(r, g, b);
		GL.Vertex3d(x0, y0, z0); GL.Vertex3d(x1, y1, z1); GL.Vertex3d(x2, y2, z2); GL.Vertex3d(x3, y3, z3)
	END Face;

	PROCEDURE Cube;
	BEGIN
		GL.Begin(GL.GL_QUADS);
		Face(1, 0, 0, -1, -1, 1, 1, -1, 1, 1, 1, 1, -1, 1, 1);
		Face(0, 1, 0, 1, -1, -1, -1, -1, -1, -1, 1, -1, 1, 1, -1);
		Face(0, 0, 1, -1, -1, -1, -1, -1, 1, -1, 1, 1, -1, 1, -1);
		Face(1, 1, 0, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1, 1, 1);
		Face(0, 1, 1, -1, 1, 1, 1, 1, 1, 1, 1, -1, -1, 1, -1);
		Face(1, 0, 1, -1, -1, -1, 1, -1, -1, 1, -1, 1, -1, -1, 1);
		GL.End
	END Cube;

	PROCEDURE Str (w: Files.Writer; IN s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO w.WriteByte(SHORT(SHORT(ORD(s[i])))); INC(i) END
	END Str;

	PROCEDURE SavePPM (name: ARRAY OF CHAR);
		VAR buf: POINTER TO ARRAY OF BYTE; f: Files.File; w: Files.Writer; loc: Files.Locator;
			x, y, res: INTEGER; fn: Files.Name;
	BEGIN
		NEW(buf, W * H * 3);
		GL.PixelStorei(GL.GL_PACK_ALIGNMENT, 1);
		GL.ReadPixels(0, 0, W, H, GL.GL_RGB, GL.GL_UNSIGNED_BYTE, SYSTEM.ADR(buf[0]));
		loc := Files.dir.This("Gl3d");
		f := Files.dir.New(loc, Files.ask); w := f.NewWriter(NIL);
		Str(w, "P6"); w.WriteByte(10); Str(w, "640 480"); w.WriteByte(10); Str(w, "255"); w.WriteByte(10);
		FOR y := H - 1 TO 0 BY -1 DO
			FOR x := 0 TO W * 3 - 1 DO w.WriteByte(buf[y * W * 3 + x]) END
		END;
		fn := name$; f.Register(fn, "ppm", FALSE, res);
		Log.String("ppm: "); Log.Int(res); Log.Ln
	END SavePPM;

	PROCEDURE Mat (name: ARRAY OF CHAR; m: ARRAY OF SHORTREAL);
		VAR i: INTEGER;
	BEGIN
		Log.String(name); Log.String(":");
		FOR i := 0 TO 15 DO Log.Char(" "); Log.RealForm(m[i], 6, 0, -3, " ") END;
		Log.Ln
	END Mat;

	PROCEDURE Diag*;
		VAR m: ARRAY 16 OF SHORTREAL; a, b, c: SHORTREAL;
	BEGIN
		IF ~Open("Gl3dDiag", TRUE) THEN Close; RETURN END;
		Setup;
		GL.GetFloatv(GL.GL_PROJECTION_MATRIX, m[0]); Mat("proj", m);
		GL.LoadIdentity; GL.Translatef(0, 0, -6);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv translate(0,0,-6)", m);
		GL.LoadIdentity; GL.Rotatef(30, 1, 1, 0);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv rotate(30,1,1,0)", m);
		a := 0; b := 0; c := -6;
		GL.LoadIdentity; GL.Translatef(a, b, c);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv translate(vars 0,0,-6)", m);
		a := 2; b := 3; c := 4;
		GL.LoadIdentity; GL.Translatef(a, b, c);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv translate(vars 2,3,4)", m);
		GL.LoadIdentity; GL.Scalef(a, b, c);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv scale(vars 2,3,4)", m);
		GL.LoadIdentity; GL.Translated(2, 3, 4);
		GL.GetFloatv(GL.GL_MODELVIEW_MATRIX, m[0]); Mat("mv translated(2,3,4)", m);
		Close
	END Diag;

	PROCEDURE Run*;
		VAR ev: Sdl2CTypes.Event; t0, t1, now: LONGINT; frames: INTEGER; str: ARRAY 32 OF CHAR; stop: BOOLEAN; ang: REAL; saved: BOOLEAN;
	BEGIN
		IF ~Open("Gl3dProbe", TRUE) THEN Close; RETURN END;
		Setup; frames := 0; stop := FALSE; ang := 0; saved := FALSE;
		t0 := Sdl2Lin.GetPerformanceCounter(); t1 := Sdl2Lin.GetTicks();
		WHILE ~stop & (Sdl2Lin.GetTicks() - t1 < 6000) DO
			WHILE Sdl2Lin.PollEvent(ev) = 1 DO
				IF ev.type = Sdl2Const.QUIT THEN stop := TRUE
				ELSIF (ev.type = Sdl2Const.KEYDOWN) & (ev.key.keysym.sym = Esc) THEN stop := TRUE
				END
			END;
			GL.Clear(GL.GL_COLOR_BUFFER_BIT + GL.GL_DEPTH_BUFFER_BIT);
			GL.LoadIdentity; GL.Translated(0, 0, -6);
			GL.Rotated(ang, 1, 1, 0); GL.Rotated(ang * 0.5, 0, 0, 1);
			Cube;
			INC(frames); ang := ang + 2;
			IF (frames = 30) & ~saved THEN SavePPM("frame"); saved := TRUE END;
			Sdl2Lin.GL_SwapWindow(win)
		END;
		now := Sdl2Lin.GetPerformanceCounter();
		Strings.IntToString(frames, info); info := "frames " + info;
		Strings.IntToString(SHORT(ENTIER(Ms(now - t0) / frames * 1000)), str); info := info + ", us/frame " + str;
		Log.String("frames "); Log.Int(frames); Log.String(", ms/frame ");
		Log.RealForm(Ms(now - t0) / frames, 6, 0, -3, " "); Log.String(", GL error "); Log.Int(GL.GetError()); Log.Ln;
		Close
	END Run;

	PROCEDURE (a: Frame) Do;
	(* Один кадр за вызов: так просмотрщик встанет в главный цикл BlackBox, не отдавая ему нить надолго. *)
		VAR ev: Sdl2CTypes.Event; now: LONGINT; str: ARRAY 32 OF CHAR;
	BEGIN
		WHILE Sdl2Lin.PollEvent(ev) = 1 DO
			IF (ev.type = Sdl2Const.QUIT) OR (ev.type = Sdl2Const.KEYDOWN) & (ev.key.keysym.sym = Esc) THEN gframes := 1000000 END
		END;
		GL.Clear(GL.GL_COLOR_BUFFER_BIT + GL.GL_DEPTH_BUFFER_BIT);
		GL.LoadIdentity; GL.Translated(0, 0, -6);
		GL.Rotated(gang, 1, 1, 0); GL.Rotated(gang * 0.5, 0, 0, 1);
		Cube; INC(gframes); gang := gang + 2;
		Sdl2Lin.GL_SwapWindow(win);
		IF gframes < 120 THEN Services.DoLater(a, Services.Ticks() + 1)
		ELSE
			now := Sdl2Lin.GetPerformanceCounter();
			Strings.IntToString(SHORT(ENTIER(Ms(now - gt0) / gframes * 1000)), str);
			Close;
			Console.WriteStr("Gl3dProbe: frames-by-action 120, us/frame " + str); Console.WriteLn;
			Kernel.Quit(0)
		END
	END Do;

	PROCEDURE RunGuiAction*;
	(* Из GUI-версии: кадры — действиями Services в главном цикле GTK (цикл не замирает между кадрами). *)
		VAR f: Frame;
	BEGIN
		IF ~Open("Gl3dProbe", TRUE) THEN Close; Kernel.Quit(1); RETURN END;
		Setup; gframes := 0; gang := 0; gt0 := Sdl2Lin.GetPerformanceCounter();
		NEW(f); Services.DoLater(f, Services.now)
	END RunGuiAction;

	PROCEDURE RunGui*;
	(* Из GUI-версии (--BB_RUN): итог — в консоль процесса, затем выход. *)
	BEGIN
		info := "no frames";
		Run;
		Console.WriteStr("Gl3dProbe: " + info); Console.WriteLn;
		Kernel.Quit(0)
	END RunGui;

	PROCEDURE Fill (n: INTEGER);
		VAR i, k, side: INTEGER; x, y, z: REAL;
	BEGIN
		IF verts = NIL THEN NEW(verts, MaxTris * 9); NEW(cols, MaxTris * 9) END;
		side := 1; WHILE side * side < n DO INC(side) END;
		FOR i := 0 TO n - 1 DO
			x := (i MOD side) * 0.05 - side * 0.025; y := (i DIV side) * 0.05 - side * 0.025; z := -3.0;
			FOR k := 0 TO 2 DO
				verts[i * 9 + k * 3] := x + 0.04 * (k MOD 2);
				verts[i * 9 + k * 3 + 1] := y + 0.04 * (k DIV 2);
				verts[i * 9 + k * 3 + 2] := z;
				cols[i * 9 + k * 3] := (i MOD 7) / 7; cols[i * 9 + k * 3 + 1] := (i MOD 5) / 5; cols[i * 9 + k * 3 + 2] := k / 2
			END
		END
	END Fill;

	PROCEDURE Immediate (n: INTEGER);
		VAR i, k: INTEGER;
	BEGIN
		GL.Begin(GL.GL_TRIANGLES);
		FOR i := 0 TO n - 1 DO
			FOR k := 0 TO 2 DO
				GL.Color3d(cols[i * 9 + k * 3], cols[i * 9 + k * 3 + 1], cols[i * 9 + k * 3 + 2]);
				GL.Vertex3d(verts[i * 9 + k * 3], verts[i * 9 + k * 3 + 1], verts[i * 9 + k * 3 + 2])
			END
		END;
		GL.End
	END Immediate;

	PROCEDURE Arrays (n: INTEGER);
	BEGIN
		GL.EnableClientState(GL.GL_VERTEX_ARRAY); GL.EnableClientState(GL.GL_COLOR_ARRAY);
		GL.VertexPointer(3, GL.GL_DOUBLE, 0, SYSTEM.ADR(verts[0]));
		GL.ColorPointer(3, GL.GL_DOUBLE, 0, SYSTEM.ADR(cols[0]));
		GL.DrawArrays(GL.GL_TRIANGLES, 0, n * 3);
		GL.DisableClientState(GL.GL_VERTEX_ARRAY); GL.DisableClientState(GL.GL_COLOR_ARRAY)
	END Arrays;

	PROCEDURE Bench*;
		VAR n, rep, k, mode: INTEGER; t: LONGINT; ev: Sdl2CTypes.Event;
	BEGIN
		IF ~Open("Gl3dBench", FALSE) THEN Close; RETURN END;
		Setup;
		FOR mode := 0 TO 1 DO
			n := 100;
			WHILE n <= MaxTris DO
				Fill(n); rep := 60;
				IF n >= 100000 THEN rep := 10 END;
				FOR k := 1 TO 3 DO (* прогрев *)
					GL.Clear(GL.GL_COLOR_BUFFER_BIT + GL.GL_DEPTH_BUFFER_BIT); GL.LoadIdentity;
					IF mode = 0 THEN Immediate(n) ELSE Arrays(n) END; Sdl2Lin.GL_SwapWindow(win)
				END;
				GL.Finish; t := Sdl2Lin.GetPerformanceCounter();
				FOR k := 1 TO rep DO
					WHILE Sdl2Lin.PollEvent(ev) = 1 DO END;
					GL.Clear(GL.GL_COLOR_BUFFER_BIT + GL.GL_DEPTH_BUFFER_BIT); GL.LoadIdentity;
					IF mode = 0 THEN Immediate(n) ELSE Arrays(n) END;
					Sdl2Lin.GL_SwapWindow(win)
				END;
				GL.Finish;
				IF mode = 0 THEN Log.String("immediate ") ELSE Log.String("arrays    ") END;
				Log.Int(n); Log.String(" tri: "); Log.RealForm(Ms(Sdl2Lin.GetPerformanceCounter() - t) / rep, 6, 0, -3, " ");
				Log.String(" ms/frame"); Log.Ln;
				IF n < 1000 THEN n := n * 10 ELSE n := n * 10 END
			END
		END;
		Close
	END Bench;

END Gl3dProbe.
