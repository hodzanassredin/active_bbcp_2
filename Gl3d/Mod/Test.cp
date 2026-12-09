MODULE Gl3dTest;
(**
	Проверки привязок Gl3d на живом контексте (нужны DISPLAY, libSDL2, libGL).
	  Gl3dTest.Info   — версия/производитель, загрузка расширений в контексте core 3.3, сборка шейдера, VBO, VAO.
	  Gl3dTest.Floats — матрица после Translatef/Rotatef/Scalef через Gl3dGlf (контекст совместимости): красная — нужен
	                    обход Gl3dGlRaw (дыра компилятора, SHORTREAL в [ccall]); зелёная — обход работает или снят.
	  Gl3dTest.HiDpi  — окно с Gl3dWin.HiDpi(TRUE): поверхность = окно x scale, кадр заполняет всю поверхность (угол и центр);
	                    на Linux свой EGL (GL3D_PATH=egl) берёт масштаб из GDK_SCALE или Xft.dpi (ADR 0136, п.53).
	  Gl3dTest.Raw    — то же БЕЗ обхода (прямой вызов glTranslatef с SHORTREAL): показывает, исправлен ли компилятор.
	Итог — строки «OK ...»/«FAIL ...» и «Gl3dTest: ok|fail», и result (для тестов: Gl3d_devWin).
	Модуль один для Linux и Windows (ADR 0153): соглашение прямого вызова — тип Gl3dGlGlRaw.PTranslatef своей платформы
	([ccall] или [ms64]), адрес — Gl3dSdl.GL_GetProcAddress.
**)

	IMPORT SYSTEM, Log, Sdl := Gl3dSdl, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Shader := Gl3dShader, Win := Gl3dWin, Mem := Gl3dMem,
		GlRaw := Gl3dGlRaw;

	CONST ok* = 0; fail* = 1; noWindow* = 2;	(** значения result *)

	VAR
		failed: BOOLEAN;
		result-: INTEGER;	(** итог последней команды: ok, fail или noWindow (окно не открылось, причина в Gl3dWin.error) *)

	PROCEDURE Done;
	BEGIN
		IF failed THEN Log.String("Gl3dTest: fail"); result := fail ELSE Log.String("Gl3dTest: ok"); result := ok END; Log.Ln
	END Done;

	PROCEDURE NoWindow;
	BEGIN
		Log.String("Gl3dTest: fail (окно)"); Log.Ln; result := noWindow
	END NoWindow;

	PROCEDURE Check (ok: BOOLEAN; IN what: ARRAY OF CHAR);
	BEGIN
		IF ok THEN Log.String("OK   ") ELSE Log.String("FAIL "); failed := TRUE END;
		Log.String(what); Log.Ln
	END Check;

	PROCEDURE Str (t: POINTER [untagged] TO ARRAY [untagged] OF SHORTCHAR; VAR s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; IF t # NIL THEN WHILE (i < LEN(s) - 1) & (t[i] # 0X) DO s[i] := t[i]; INC(i) END END; s[i] := 0X
	END Str;

	PROCEDURE Near (a, b: SHORTREAL): BOOLEAN;
	BEGIN
		RETURN ABS(a - b) < 0.0001
	END Near;

	PROCEDURE Info*;
		VAR s: ARRAY 160 OF CHAR; prog, vao, vbo, n, loc, i: INTEGER; mem: SYSTEM.ADDRESS; f: Mem.Floats; mask: INTEGER;
	BEGIN
		failed := FALSE;
		IF ~Win.Open("Gl3dTest", 320, 240, TRUE, FALSE) THEN NoWindow; RETURN END;
		Str(Gl.GetString(Gl.GL_VERSION), s); Log.String("GL_VERSION  " + s); Log.Ln;
		Str(Gl.GetString(Gl.GL_RENDERER), s); Log.String("GL_RENDERER " + s); Log.Ln;
		Gl.GetIntegerv(Gl.GL_MAJOR_VERSION, SYSTEM.ADR(n)); Check(n >= 3, "GL_MAJOR_VERSION >= 3");
		Gl.GetIntegerv(Glx.GL_CONTEXT_PROFILE_MASK, SYSTEM.ADR(mask)); Check(ODD(mask), "профиль core");
		Check(Glx.Load(), "Gl3dGlx.Load: все функции найдены");
		IF Glx.loaded THEN
			Check(Shader.BuildProgram(
				"#version 330 core" + 0AX + "layout(location=0) in vec3 p; void main(){gl_Position=vec4(p,1.0);}",
				"#version 330 core" + 0AX + "out vec4 o; void main(){o=vec4(1.0);}", prog), "шейдеры собраны и связаны");
			Glx.UseProgram(prog);
			loc := Glx.GetAttribLocation(prog, "p"); Check(loc = 0, "GetAttribLocation(p) = 0");
			Glx.GenVertexArrays(1, SYSTEM.ADR(vao)); Glx.BindVertexArray(vao);
			Glx.GenBuffers(1, SYSTEM.ADR(vbo)); Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, vbo);
			mem := Mem.Alloc(4096); f := Mem.AsFloats(mem);
			f[0] := -0.5; f[1] := -0.5; f[2] := 0; f[3] := 0.5; f[4] := -0.5; f[5] := 0; f[6] := 0; f[7] := 0.5; f[8] := 0;
			Glx.BufferData(Glx.GL_ARRAY_BUFFER, 36, mem, Glx.GL_STATIC_DRAW);
			Glx.VertexAttribPointer(0, 3, Gl.GL_FLOAT, FALSE, 12, 0); Glx.EnableVertexAttribArray(0);
			Gl.Viewport(0, 0, 320, 240);
			Glf.ClearColor(0, 0, 0, 1); Gl.Clear(Gl.GL_COLOR_BUFFER_BIT);
			Gl.DrawArrays(Gl.GL_TRIANGLES, 0, 3);
			f[0] := 0; f[1] := 0; f[2] := 0;
			Gl.PixelStorei(Gl.GL_PACK_ALIGNMENT, 1);
			Gl.ReadPixels(160, 120, 1, 1, Gl.GL_RGB, Gl.GL_UNSIGNED_BYTE, mem);
			SYSTEM.GET(mem, i);
			Check(i MOD 1000000H = 0FFFFFFH, "центр кадра белый после DrawArrays (VBO + VAO + шейдер)");
			Mem.Free(mem, 4096)
		END;
		Check(Gl.GetError() = Gl.GL_NO_ERROR, "glGetError = 0");
		Win.Close;
		Done
	END Info;

	PROCEDURE Pixel (x, y: INTEGER; mem: SYSTEM.ADDRESS): INTEGER;
		VAR i: INTEGER;
	BEGIN
		SYSTEM.PUT(mem, 0); Gl.ReadPixels(x, y, 1, 1, Gl.GL_RGB, Gl.GL_UNSIGNED_BYTE, mem); SYSTEM.GET(mem, i);
		RETURN i MOD 1000000H
	END Pixel;

	PROCEDURE HiDpi*;
		VAR s: ARRAY 160 OF CHAR; mem: SYSTEM.ADDRESS;
	BEGIN
		failed := FALSE;
		Win.HiDpi(TRUE);
		IF ~Win.Open("Gl3dTest", 320, 240, TRUE, FALSE) THEN Win.HiDpi(FALSE); NoWindow; RETURN END;
		Win.HiDpi(FALSE);
		Str(Gl.GetString(Gl.GL_RENDERER), s); Log.String("GL_RENDERER " + s); Log.Ln;
		Log.String("окно "); Log.Int(Win.winWidth); Log.String("x"); Log.Int(Win.winHeight); Log.String(", поверхность ");
		Log.Int(Win.width); Log.String("x"); Log.Int(Win.height); Log.String(", масштаб "); Log.Int(Win.scale); Log.Ln;
		Check((Win.winWidth = 320) & (Win.winHeight = 240), "окно 320x240 логических пикселей");
		Check((Win.width = Win.winWidth * Win.scale) & (Win.height = Win.winHeight * Win.scale), "поверхность = окно x масштаб");
		mem := Mem.Alloc(64); Gl.PixelStorei(Gl.GL_PACK_ALIGNMENT, 1);
		Gl.Viewport(0, 0, Win.width, Win.height);
		Glf.ClearColor(1, 0, 0, 1); Gl.Clear(Gl.GL_COLOR_BUFFER_BIT);
		Check(Pixel(Win.width - 1, Win.height - 1, mem) = 0FFH, "дальний угол поверхности закрашен (буфер в пикселях экрана)");
		Check(Pixel(Win.width DIV 2, Win.height DIV 2, mem) = 0FFH, "центр поверхности закрашен");
		Win.Swap;
		Mem.Free(mem, 64);
		Check(Gl.GetError() = Gl.GL_NO_ERROR, "glGetError = 0");
		Win.Close;
		Done
	END HiDpi;

	PROCEDURE Floats*;
		VAR m: ARRAY 16 OF SHORTREAL; v: ARRAY 4 OF INTEGER;
	BEGIN
		failed := FALSE;
		IF ~Win.Open("Gl3dTest", 320, 240, FALSE, FALSE) THEN NoWindow; RETURN END;
		Gl.MatrixMode(Gl.GL_MODELVIEW);
		Gl.LoadIdentity; Glf.Translatef(2, 3, 4); Gl.GetFloatv(Gl.GL_MODELVIEW_MATRIX, SYSTEM.ADR(m));
		Check(Near(m[12], 2) & Near(m[13], 3) & Near(m[14], 4), "Translatef(2,3,4)");
		Gl.LoadIdentity; Glf.Scalef(2, 3, 4); Gl.GetFloatv(Gl.GL_MODELVIEW_MATRIX, SYSTEM.ADR(m));
		Check(Near(m[0], 2) & Near(m[5], 3) & Near(m[10], 4), "Scalef(2,3,4)");
		Gl.LoadIdentity; Glf.Rotatef(90, 0, 0, 1); Gl.GetFloatv(Gl.GL_MODELVIEW_MATRIX, SYSTEM.ADR(m));
		Check(Near(m[0], 0) & Near(m[1], 1) & Near(m[4], -1) & Near(m[5], 0), "Rotatef(90,0,0,1)");
		Gl.LoadIdentity; Gl.Translated(5, 6, 7); Gl.GetFloatv(Gl.GL_MODELVIEW_MATRIX, SYSTEM.ADR(m));
		Check(Near(m[12], 5) & Near(m[13], 6) & Near(m[14], 7), "Translated(5,6,7) (double, без обхода)");
		Glf.ClearColor(0.25, 0.5, 0.75, 1);
		Gl.GetFloatv(0C22H (* GL_COLOR_CLEAR_VALUE *), SYSTEM.ADR(m));
		Check(Near(m[0], 0.25) & Near(m[1], 0.5) & Near(m[2], 0.75) & Near(m[3], 1), "ClearColor(0.25,0.5,0.75,1)");
		Check(Gl.GetError() = Gl.GL_NO_ERROR, "glGetError = 0");
		Win.Close;
		Done
	END Floats;

	PROCEDURE Raw*;
	(** glTranslatef, объявленный напрямую с SHORTREAL, без обхода: «дыра есть» — компилятор ещё не исправлен (result = fail;
		на Windows, [ms64], дыры нет — result = ok). *)
		VAR m: ARRAY 16 OF SHORTREAL; tr: GlRaw.PTranslatef;
	BEGIN
		failed := FALSE;
		IF ~Win.Open("Gl3dTest", 320, 240, FALSE, FALSE) THEN NoWindow; RETURN END;
		tr := SYSTEM.VAL(GlRaw.PTranslatef, Sdl.GL_GetProcAddress("glTranslatef"));
		Gl.MatrixMode(Gl.GL_MODELVIEW); Gl.LoadIdentity; tr(2, 3, 4);
		Gl.GetFloatv(Gl.GL_MODELVIEW_MATRIX, SYSTEM.ADR(m));
		IF Near(m[12], 2) & Near(m[13], 3) & Near(m[14], 4) THEN
			Log.String("Gl3dTest.Raw: SHORTREAL в [ccall] работает — компилятор исправлен, обход Gl3dGlRaw можно снять")
		ELSE
			Log.String("Gl3dTest.Raw: дыра есть — translate(2,3,4) дал сдвиг ");
			Log.RealForm(m[12], 6, 0, -3, " "); Log.Char(" "); Log.RealForm(m[13], 6, 0, -3, " "); Log.Char(" ");
			Log.RealForm(m[14], 6, 0, -3, " "); Log.String("; обход Gl3dGlRaw нужен"); failed := TRUE
		END;
		Log.Ln;
		Win.Close;
		IF failed THEN result := fail ELSE result := ok END
	END Raw;

END Gl3dTest.
