MODULE Gl3dGlx;
(**
	Расширения OpenGL после 1.1 — буферы вершин (1.5), шейдеры (2.0), VAO (3.0). Адреса функций берёт Load через
	SDL_GL_GetProcAddress (libGL.so.1 их не экспортирует обязательно); вызов — процедурные переменные [ccall].
	Имена функций, значения констант и подписи — по спецификации OpenGL 3.3 core и gl.xml (Khronos, Apache-2.0);
	значения констант сверяет tools/gl3d-check-consts.py. Указатели — SYSTEM.ADDRESS, GLsizeiptr — LONGINT.
	Процедурные переменные доступны только для чтения; пока Load не вернул TRUE, звать их нельзя.
	Скалярные аргументы float (Uniform1f ...) здесь в «сыром» виде REAL — обход дыры компилятора, см. Gl3dGlRaw; пользователю
	нужны обёртки Gl3dGlf.Uniform1f и др. Векторы и матрицы (Uniform3fv, UniformMatrix4fv) идут по адресу и дыры не касаются.
**)

	IMPORT SYSTEM, Sdl := Gl3dSdl, Log;

	CONST
		GL_ARRAY_BUFFER* = 8892H; GL_ELEMENT_ARRAY_BUFFER* = 8893H;
		GL_STREAM_DRAW* = 88E0H; GL_STATIC_DRAW* = 88E4H; GL_DYNAMIC_DRAW* = 88E8H;
		GL_FRAGMENT_SHADER* = 8B30H; GL_VERTEX_SHADER* = 8B31H;
		GL_COMPILE_STATUS* = 8B81H; GL_LINK_STATUS* = 8B82H; GL_INFO_LOG_LENGTH* = 8B84H;
		GL_VERTEX_ARRAY_BINDING* = 85B5H; GL_TEXTURE0* = 84C0H;
		GL_CONTEXT_PROFILE_MASK* = 9126H; GL_CONTEXT_CORE_PROFILE_BIT* = 1;

	TYPE
		PGenIds = PROCEDURE [ccall] (n: INTEGER; ids: SYSTEM.ADDRESS);
		PBind = PROCEDURE [ccall] (target, id: INTEGER);
		PBufferData = PROCEDURE [ccall] (target: INTEGER; size: LONGINT; data: SYSTEM.ADDRESS; usage: INTEGER);
		PBufferSubData = PROCEDURE [ccall] (target: INTEGER; offset, size: LONGINT; data: SYSTEM.ADDRESS);
		PCreateShader = PROCEDURE [ccall] (type: INTEGER): INTEGER;
		PShaderSource = PROCEDURE [ccall] (shader, count: INTEGER; strings, lengths: SYSTEM.ADDRESS);
		PId = PROCEDURE [ccall] (id: INTEGER);
		PGetiv = PROCEDURE [ccall] (id, pname: INTEGER; params: SYSTEM.ADDRESS);
		PGetInfoLog = PROCEDURE [ccall] (id, bufSize: INTEGER; length, log: SYSTEM.ADDRESS);
		PCreateProgram = PROCEDURE [ccall] (): INTEGER;
		PAttach = PROCEDURE [ccall] (program, shader: INTEGER);
		PGetLocation = PROCEDURE [ccall] (program: INTEGER; IN name: ARRAY [untagged] OF SHORTCHAR): INTEGER;
		PUniform1i = PROCEDURE [ccall] (loc, v: INTEGER);
		PUniformv = PROCEDURE [ccall] (loc, count: INTEGER; v: SYSTEM.ADDRESS);
		PUniformMatrix = PROCEDURE [ccall] (loc, count: INTEGER; transpose: BOOLEAN; v: SYSTEM.ADDRESS);
		PVertexAttribPointer = PROCEDURE [ccall] (index, size, type: INTEGER; normalized: BOOLEAN; stride: INTEGER;
			ptr: SYSTEM.ADDRESS);
		PAttribArray = PROCEDURE [ccall] (index: INTEGER);
		PActiveTexture = PROCEDURE [ccall] (texture: INTEGER);
		PUniform1fR = PROCEDURE [ccall] (loc: INTEGER; x: REAL);
		PUniform3fR = PROCEDURE [ccall] (loc: INTEGER; x, y, z: REAL);
		PUniform4fR = PROCEDURE [ccall] (loc: INTEGER; x, y, z, w: REAL);
		PDrawArraysInstanced = PROCEDURE [ccall] (mode, first, count, instances: INTEGER);
		PAttribDivisor = PROCEDURE [ccall] (index, divisor: INTEGER);

	VAR
		GenBuffers-, DeleteBuffers-, GenVertexArrays-, DeleteVertexArrays-: PGenIds;
		BindBuffer-: PBind; BindVertexArray-: PAttribArray;
		BufferData-: PBufferData; BufferSubData-: PBufferSubData;
		CreateShader-: PCreateShader; ShaderSource-: PShaderSource;
		CompileShader-, DeleteShader-, LinkProgram-, UseProgram-, DeleteProgram-: PId;
		GetShaderiv-, GetProgramiv-: PGetiv; GetShaderInfoLog-, GetProgramInfoLog-: PGetInfoLog;
		CreateProgram-: PCreateProgram; AttachShader-: PAttach;
		GetUniformLocation-, GetAttribLocation-: PGetLocation;
		Uniform1i-: PUniform1i; Uniform3fv-, Uniform4fv-: PUniformv; UniformMatrix4fv-: PUniformMatrix;
		VertexAttribPointer-: PVertexAttribPointer;
		EnableVertexAttribArray-, DisableVertexAttribArray-: PAttribArray;
		ActiveTexture-: PActiveTexture;
		Uniform1fR-: PUniform1fR; Uniform3fR-: PUniform3fR; Uniform4fR-: PUniform4fR;
		DrawArraysInstanced-: PDrawArraysInstanced; VertexAttribDivisor-: PAttribDivisor;
		loaded-: BOOLEAN; missing-: INTEGER;

	PROCEDURE P (IN name: ARRAY OF SHORTCHAR): SYSTEM.ADDRESS;
		VAR a: SYSTEM.ADDRESS;
	BEGIN
		a := Sdl.GL_GetProcAddress(name);
		IF a = 0 THEN INC(missing); Log.String("Gl3dGlx: нет функции "); Log.String(name$); Log.Ln END;
		RETURN a
	END P;

	PROCEDURE Load* (): BOOLEAN;
	(** Адреса функций из текущего контекста (после Gl3dWin.Open); FALSE — какой-то нет (печатается имя). *)
	BEGIN
		missing := 0;
		GenBuffers := SYSTEM.VAL(PGenIds, P("glGenBuffers")); DeleteBuffers := SYSTEM.VAL(PGenIds, P("glDeleteBuffers"));
		GenVertexArrays := SYSTEM.VAL(PGenIds, P("glGenVertexArrays"));
		DeleteVertexArrays := SYSTEM.VAL(PGenIds, P("glDeleteVertexArrays"));
		BindBuffer := SYSTEM.VAL(PBind, P("glBindBuffer")); BindVertexArray := SYSTEM.VAL(PAttribArray, P("glBindVertexArray"));
		BufferData := SYSTEM.VAL(PBufferData, P("glBufferData")); BufferSubData := SYSTEM.VAL(PBufferSubData, P("glBufferSubData"));
		CreateShader := SYSTEM.VAL(PCreateShader, P("glCreateShader")); ShaderSource := SYSTEM.VAL(PShaderSource, P("glShaderSource"));
		CompileShader := SYSTEM.VAL(PId, P("glCompileShader")); DeleteShader := SYSTEM.VAL(PId, P("glDeleteShader"));
		LinkProgram := SYSTEM.VAL(PId, P("glLinkProgram")); UseProgram := SYSTEM.VAL(PId, P("glUseProgram"));
		DeleteProgram := SYSTEM.VAL(PId, P("glDeleteProgram"));
		GetShaderiv := SYSTEM.VAL(PGetiv, P("glGetShaderiv")); GetProgramiv := SYSTEM.VAL(PGetiv, P("glGetProgramiv"));
		GetShaderInfoLog := SYSTEM.VAL(PGetInfoLog, P("glGetShaderInfoLog"));
		GetProgramInfoLog := SYSTEM.VAL(PGetInfoLog, P("glGetProgramInfoLog"));
		CreateProgram := SYSTEM.VAL(PCreateProgram, P("glCreateProgram")); AttachShader := SYSTEM.VAL(PAttach, P("glAttachShader"));
		GetUniformLocation := SYSTEM.VAL(PGetLocation, P("glGetUniformLocation"));
		GetAttribLocation := SYSTEM.VAL(PGetLocation, P("glGetAttribLocation"));
		Uniform1i := SYSTEM.VAL(PUniform1i, P("glUniform1i"));
		Uniform3fv := SYSTEM.VAL(PUniformv, P("glUniform3fv")); Uniform4fv := SYSTEM.VAL(PUniformv, P("glUniform4fv"));
		UniformMatrix4fv := SYSTEM.VAL(PUniformMatrix, P("glUniformMatrix4fv"));
		VertexAttribPointer := SYSTEM.VAL(PVertexAttribPointer, P("glVertexAttribPointer"));
		EnableVertexAttribArray := SYSTEM.VAL(PAttribArray, P("glEnableVertexAttribArray"));
		DisableVertexAttribArray := SYSTEM.VAL(PAttribArray, P("glDisableVertexAttribArray"));
		ActiveTexture := SYSTEM.VAL(PActiveTexture, P("glActiveTexture"));
		Uniform1fR := SYSTEM.VAL(PUniform1fR, P("glUniform1f")); Uniform3fR := SYSTEM.VAL(PUniform3fR, P("glUniform3f"));
		Uniform4fR := SYSTEM.VAL(PUniform4fR, P("glUniform4f"));
		DrawArraysInstanced := SYSTEM.VAL(PDrawArraysInstanced, P("glDrawArraysInstanced"));
		VertexAttribDivisor := SYSTEM.VAL(PAttribDivisor, P("glVertexAttribDivisor"));
		loaded := missing = 0;
		RETURN loaded
	END Load;

	PROCEDURE Compile (type: INTEGER; IN src: ARRAY OF SHORTCHAR; OUT shader: INTEGER): BOOLEAN;
		VAR p: ARRAY 1 OF SYSTEM.ADDRESS; ok, n, len: INTEGER; log: ARRAY 2048 OF SHORTCHAR;
	BEGIN
		shader := CreateShader(type);
		p[0] := SYSTEM.ADR(src);
		ShaderSource(shader, 1, SYSTEM.ADR(p), 0);
		CompileShader(shader);
		GetShaderiv(shader, GL_COMPILE_STATUS, SYSTEM.ADR(ok));
		IF ok = 0 THEN
			GetShaderInfoLog(shader, LEN(log), SYSTEM.ADR(len), SYSTEM.ADR(log));
			Log.String("шейдер не собрался: "); Log.String(log$); Log.Ln;
			DeleteShader(shader)
		END;
		RETURN ok # 0
	END Compile;

	PROCEDURE BuildProgram* (IN vsrc, fsrc: ARRAY OF SHORTCHAR; OUT prog: INTEGER): BOOLEAN;
	(** Вершинный + фрагментный шейдер → программа; при ошибке в журнал идёт текст компилятора шейдеров. *)
		VAR vs, fs, ok, len: INTEGER; log: ARRAY 2048 OF SHORTCHAR;
	BEGIN
		prog := 0;
		IF ~Compile(GL_VERTEX_SHADER, vsrc, vs) THEN RETURN FALSE END;
		IF ~Compile(GL_FRAGMENT_SHADER, fsrc, fs) THEN DeleteShader(vs); RETURN FALSE END;
		prog := CreateProgram();
		AttachShader(prog, vs); AttachShader(prog, fs);
		LinkProgram(prog);
		DeleteShader(vs); DeleteShader(fs);
		GetProgramiv(prog, GL_LINK_STATUS, SYSTEM.ADR(ok));
		IF ok = 0 THEN
			GetProgramInfoLog(prog, LEN(log), SYSTEM.ADR(len), SYSTEM.ADR(log));
			Log.String("программа не собралась: "); Log.String(log$); Log.Ln;
			DeleteProgram(prog); prog := 0
		END;
		RETURN ok # 0
	END BuildProgram;

END Gl3dGlx.
