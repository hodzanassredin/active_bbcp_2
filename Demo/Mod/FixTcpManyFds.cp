MODULE DemoFixTcpManyFds;
(** Проверка: CommTCP работает с дескриптором сокета не меньше 1024 (Linux).
	Модуль открывает 1100 дескрипторов /dev/null, после чего сокет получает
	номер больше 1023. Нужен предел открытых файлов больше 1200 (ulimit -n).
	Ожидается "socket above 1023: ok". Исходный CommTCP__Lin ставит бит
	сокета в fd_set на 1024 дескриптора (select) и получает трап выхода
	индекса за границы в FD_SET. *)

IMPORT CommStreams, LinLibc, Log;

CONST
	adr = "127.0.0.1:47812";
	nofFds = 1100;

PROCEDURE Do*;
	VAR l: CommStreams.Listener; s: CommStreams.Stream; res, i: INTEGER;
		fds: ARRAY nofFds OF INTEGER;
BEGIN
	FOR i := 0 TO nofFds - 1 DO fds[i] := LinLibc.open("/dev/null", LinLibc.O_RDONLY, {}) END;
	IF fds[nofFds - 1] < 1024 THEN
		Log.String("cannot open enough descriptors, check ulimit -n"); Log.Ln
	ELSE
		CommStreams.NewListener("CommTCP", adr, l, res);
		IF l = NIL THEN Log.String("cannot listen, res = "); Log.Int(res); Log.Ln
		ELSE
			l.Accept(s);	(* соединений нет: s = NIL, но select/poll уже вызван *)
			Log.String("socket above 1023: ok"); Log.Ln;
			l.Close
		END
	END;
	FOR i := 0 TO nofFds - 1 DO
		IF fds[i] >= 0 THEN res := LinLibc.close(fds[i]) END
	END
END Do;

END DemoFixTcpManyFds.
