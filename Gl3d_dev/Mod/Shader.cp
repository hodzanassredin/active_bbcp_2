MODULE Gl3d_devShader;
(** Тесты Gl3dShader без окна и контекста (ADR 0195): сборка программы до Gl3dGlx.Load отказывает, не зовя функций GL
	(их адреса ещё NIL). Рисование с настоящими шейдерами проверяют tools/test-gl3d.sh (Gl3dTest.Info, нужен экран) и
	Gl3d_devWin.TestWindowGl. *)

	IMPORT Glx := Gl3dGlx, Shader := Gl3dShader, UnitAssert;

	PROCEDURE TestNotLoaded*;
		VAR prog: INTEGER;
	BEGIN
		UnitAssert.True(~Glx.loaded, "расширения не загружены");
		prog := 7;
		UnitAssert.True(~Shader.BuildProgram("void main(){}", "void main(){}", prog), "BuildProgram без Load — FALSE");
		UnitAssert.EqualInt(0, prog, "prog = 0")
	END TestNotLoaded;

END Gl3d_devShader.
