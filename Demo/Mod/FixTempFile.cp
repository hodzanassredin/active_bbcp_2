MODULE DemoFixTempFile;
(** Проверка: временный файл получает своё имя, когда имена
	/tmp/odc00000../tmp/odc99999 заняты (остатки аварийно завершённых процессов
	или файлы живых соседей).
	Запускать в отдельном пространстве имён, чтобы не засорять общий /tmp:
		unshare -rm sh -c 'mount -t tmpfs tmpfs /tmp &&
			seq -f "/tmp/odc%05g" 0 99999 | xargs touch &&
			echo DemoFixTempFile.Do | ./blackbox-console; ls /tmp | grep -c "^odc.....$"'
	Ожидается "temp file: ok, all bytes read back" и число 100000.
	Исходный LinFiles сдаётся после 200 попыток и молча берёт чужой файл с
	последним перебранным именем: пишет в него и удаляет при закрытии —
	остаётся 99999 файлов. *)

IMPORT Files, Log;

CONST size = 1000000;

PROCEDURE Do*;
	VAR f: Files.File; w: Files.Writer; r: Files.Reader; b: BYTE; n: INTEGER;
BEGIN
	f := Files.dir.Temp();
	IF f = NIL THEN Log.String("temp file: FAILED, Temp returned NIL"); Log.Ln; RETURN END;
	w := f.NewWriter(NIL);
	FOR n := 1 TO size DO w.WriteByte(SHORT(SHORT(n MOD 100))) END;	(* больше буферов файла *)
	f.Flush;
	r := f.NewReader(NIL); r.SetPos(0); n := 0;
	r.ReadByte(b);
	WHILE ~r.eof DO INC(n); r.ReadByte(b) END;
	IF (n = size) & (f.Length() = size) THEN Log.String("temp file: ok, all bytes read back")
	ELSE Log.String("temp file: FAILED, bytes read back = "); Log.Int(n)
	END;
	Log.Ln;
	f.Close
END Do;

END DemoFixTempFile.
