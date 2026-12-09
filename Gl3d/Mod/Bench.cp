MODULE Gl3dBench;
(**
	Замер: мс на кадр от числа треугольников при рисовании из одного VBO (контекст 3.3 core, окно 1280x720, без vsync).
	Треугольники мозаикой покрывают весь экран ровно один раз (при 1 млн — меньше пикселя на треугольник: цена вершин
	и установки треугольников, а не заливки). Вершина — 24 байта (положение + цвет), данные собраны в памяти вне кучи.
	  Gl3dBench.Run — таблица: для 10k, 100k и 1M треугольников
	      «статический»  — буфер залит один раз, кадр = Clear + DrawArrays + Swap;
	      «с обновлением» — перед DrawArrays весь буфер перезаливается glBufferSubData (худший случай «все данные меняются»).
	  Для каждой строки: мс на кадр (всего за 200 кадров с glFinish в конце), мс на кадр с glFinish после каждого
	  (задержка от вызова до готовности), выделений из кучи за все кадры (Kernel.AllocCount).
**)

	IMPORT SYSTEM, Kernel, Log, Math, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Shader := Gl3dShader, Win := Gl3dWin, Mem := Gl3dMem;

	CONST
		W = 1280; H = 720; Stride = 24; Frames = 200;
		VS = "#version 330 core" + 0AX
			+ "layout(location=0) in vec3 aPos; layout(location=1) in vec3 aCol; out vec3 vCol;" + 0AX
			+ "void main() { vCol = aCol; gl_Position = vec4(aPos, 1.0); }";
		FS = "#version 330 core" + 0AX + "in vec3 vCol; out vec4 oCol; void main() { oCol = vec4(vCol, 1.0); }";

	VAR
		vao, vbo, prog: INTEGER;
		mem: SYSTEM.ADDRESS; f: Mem.Floats; wi: INTEGER;

	PROCEDURE Vtx (x, y, r, g, b: REAL);
	BEGIN
		f[wi] := SHORT(x); f[wi + 1] := SHORT(y); f[wi + 2] := 0; f[wi + 3] := SHORT(r); f[wi + 4] := SHORT(g); f[wi + 5] := SHORT(b);
		INC(wi, 6)
	END Vtx;

	PROCEDURE Fill (tris: INTEGER);
	(* мозаика cols x rows клеток по две грани; cols * rows * 2 >= tris, лишние грани вне экрана не нужны: tris округляется вниз до чётного *)
		VAR cols, rows, i, j: INTEGER; x0, x1, y0, y1, r, g, b: REAL;
	BEGIN
		rows := SHORT(ENTIER(Math.Sqrt(tris / 2 * 9 / 16)));	(* клеток tris / 2, cols = rows * 16 / 9 *) IF rows < 1 THEN rows := 1 END;
		cols := (tris DIV 2) DIV rows;
		wi := 0;
		FOR j := 0 TO rows - 1 DO
			FOR i := 0 TO cols - 1 DO
				x0 := -1 + 2.0 * i / cols; x1 := -1 + 2.0 * (i + 1) / cols;
				y0 := -1 + 2.0 * j / rows; y1 := -1 + 2.0 * (j + 1) / rows;
				r := (i MOD 7) / 7; g := (j MOD 5) / 5; b := ((i + j) MOD 3) / 3;
				Vtx(x0, y0, r, g, b); Vtx(x1, y0, r, g, b); Vtx(x1, y1, r, g, b);
				Vtx(x0, y0, r, g, b); Vtx(x1, y1, r, g, b); Vtx(x0, y1, r, g, b)
			END
		END
	END Fill;

	PROCEDURE Measure (tris: INTEGER; update: BOOLEAN);
		VAR i, n: INTEGER; bytes: LONGINT; t, t1, worst: LONGINT; a0, a1: LONGINT; tp, lat: REAL;
	BEGIN
		Fill(tris); n := wi DIV 6; bytes := LONG(wi) * 4;
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, vbo);
		Glx.BufferData(Glx.GL_ARRAY_BUFFER, bytes, mem, Glx.GL_DYNAMIC_DRAW);
		FOR i := 1 TO 5 DO	(* прогрев *)
			Gl.Clear(Gl.GL_COLOR_BUFFER_BIT); Gl.DrawArrays(Gl.GL_TRIANGLES, 0, n); Win.Swap
		END;
		Gl.Finish;
		a0 := Kernel.AllocCount(); t := Win.Ticks();
		FOR i := 1 TO Frames DO
			Gl.Clear(Gl.GL_COLOR_BUFFER_BIT);
			IF update THEN Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, 0, bytes, mem) END;
			Gl.DrawArrays(Gl.GL_TRIANGLES, 0, n); Win.Swap
		END;
		Gl.Finish; tp := Win.Ms(Win.Ticks() - t) / Frames; a1 := Kernel.AllocCount();
		t := Win.Ticks();
		FOR i := 1 TO Frames DO
			Gl.Clear(Gl.GL_COLOR_BUFFER_BIT);
			IF update THEN Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, 0, bytes, mem) END;
			Gl.DrawArrays(Gl.GL_TRIANGLES, 0, n); Win.Swap; Gl.Finish
		END;
		lat := Win.Ms(Win.Ticks() - t) / Frames;
		IF update THEN Log.String("с обновлением ") ELSE Log.String("статический    ") END;
		Log.Int(n DIV 3); Log.String(" треугольников: ");
		Log.RealForm(tp, 6, 0, -3, " "); Log.String(" мс/кадр; с glFinish на кадр ");
		Log.RealForm(lat, 6, 0, -3, " "); Log.String(" мс; выделений ");
		Log.Int(a1 - a0); Log.String("; буфер "); Log.Int(bytes DIV 1000000); Log.String(" МБ"); Log.Ln
	END Measure;

	PROCEDURE Run*;
		VAR tris, mode: INTEGER; err: INTEGER;
	BEGIN
		IF ~Win.Open("Gl3dBench", W, H, TRUE, FALSE) THEN Log.String("Gl3dBench: нет окна"); Log.Ln; RETURN END;
		IF ~Glx.Load() OR ~Shader.BuildProgram(VS, FS, prog) THEN Win.Close; RETURN END;
		Glx.GenVertexArrays(1, SYSTEM.ADR(vao)); Glx.BindVertexArray(vao); Glx.GenBuffers(1, SYSTEM.ADR(vbo));
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, vbo);
		Glx.VertexAttribPointer(0, 3, Gl.GL_FLOAT, FALSE, Stride, 0); Glx.EnableVertexAttribArray(0);
		Glx.VertexAttribPointer(1, 3, Gl.GL_FLOAT, FALSE, Stride, 12); Glx.EnableVertexAttribArray(1);
		Glx.UseProgram(prog);
		Gl.Viewport(0, 0, W, H); Glf.ClearColor(0, 0, 0, 1);
		mem := Mem.Alloc(1000000 * 3 * Stride + 4096); f := Mem.AsFloats(mem);
		FOR mode := 0 TO 1 DO
			tris := 10000;
			WHILE tris <= 1000000 DO Measure(tris, mode = 1); tris := tris * 10 END
		END;
		err := Gl.GetError(); Log.String("Gl3dBench: glGetError "); Log.Int(err); Log.Ln;
		Mem.Free(mem, 1000000 * 3 * Stride + 4096);
		Win.Close
	END Run;

END Gl3dBench.
