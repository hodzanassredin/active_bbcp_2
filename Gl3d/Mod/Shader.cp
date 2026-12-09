MODULE Gl3dShader;
(**
	Сборка программы шейдеров (вершинный + фрагментный) поверх расширений Gl3dGlx. Общий для Linux и Windows: платформенная
	часть (адреса функций, соглашение вызова) — в Gl3dGlx своего каталога (Mod или ModWin, ADR 0127), здесь только порядок
	вызовов GL. Раньше BuildProgram жил в обоих Gl3dGlx одинаковым текстом (ADR 0195).
	Без загруженных расширений (Gl3dGlx.loaded = FALSE) BuildProgram отказывает с записью в журнал, функций GL не зовёт.
**)

	IMPORT SYSTEM, Glx := Gl3dGlx, Log;

	PROCEDURE Compile (type: INTEGER; IN src: ARRAY OF SHORTCHAR; OUT shader: INTEGER): BOOLEAN;
		VAR p: ARRAY 1 OF SYSTEM.ADDRESS; ok, len: INTEGER; log: ARRAY 2048 OF SHORTCHAR;
	BEGIN
		shader := Glx.CreateShader(type);
		p[0] := SYSTEM.ADR(src);
		Glx.ShaderSource(shader, 1, SYSTEM.ADR(p), 0);
		Glx.CompileShader(shader);
		Glx.GetShaderiv(shader, Glx.GL_COMPILE_STATUS, SYSTEM.ADR(ok));
		IF ok = 0 THEN
			Glx.GetShaderInfoLog(shader, LEN(log), SYSTEM.ADR(len), SYSTEM.ADR(log));
			Log.String("шейдер не собрался: "); Log.String(log$); Log.Ln;
			Glx.DeleteShader(shader)
		END;
		RETURN ok # 0
	END Compile;

	PROCEDURE BuildProgram* (IN vsrc, fsrc: ARRAY OF SHORTCHAR; OUT prog: INTEGER): BOOLEAN;
	(** Вершинный + фрагментный шейдер → программа; при ошибке в журнал идёт текст компилятора шейдеров. Без Gl3dGlx.Load —
		FALSE, prog = 0. *)
		VAR vs, fs, ok, len: INTEGER; log: ARRAY 2048 OF SHORTCHAR;
	BEGIN
		prog := 0;
		IF ~Glx.loaded THEN Log.String("Gl3dShader: расширения не загружены (Gl3dGlx.Load)"); Log.Ln; RETURN FALSE END;
		IF ~Compile(Glx.GL_VERTEX_SHADER, vsrc, vs) THEN RETURN FALSE END;
		IF ~Compile(Glx.GL_FRAGMENT_SHADER, fsrc, fs) THEN Glx.DeleteShader(vs); RETURN FALSE END;
		prog := Glx.CreateProgram();
		Glx.AttachShader(prog, vs); Glx.AttachShader(prog, fs);
		Glx.LinkProgram(prog);
		Glx.DeleteShader(vs); Glx.DeleteShader(fs);
		Glx.GetProgramiv(prog, Glx.GL_LINK_STATUS, SYSTEM.ADR(ok));
		IF ok = 0 THEN
			Glx.GetProgramInfoLog(prog, LEN(log), SYSTEM.ADR(len), SYSTEM.ADR(log));
			Log.String("программа не собралась: "); Log.String(log$); Log.Ln;
			Glx.DeleteProgram(prog); prog := 0
		END;
		RETURN ok # 0
	END BuildProgram;

END Gl3dShader.
