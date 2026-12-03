MODULE WinSock ["WS2_32.dll"];
(** WinSock 2 для ActorVOs__Win (ADR 0085): сокеты без ожидания, TCP IPv4. Только объявления; сокет — SYSTEM.ADDRESS
	(UINT_PTR), раскладки — Windows x64. *)

	IMPORT S := SYSTEM;

	CONST
		version* = 514;	(* 2.2 *)
		afInet* = 2; sockStream* = 1;
		IPPROTO_TCP* = 6; TCP_NODELAY* = 1;
		SOL_SOCKET* = 0FFFFH; SO_REUSEADDR* = 4;
		FIONBIO* = 8004667EH;
		WSAEWOULDBLOCK* = 10035;
		invalidSocket* = -1;
		POLLIN* = 300H; POLLOUT* = 10H;	(* POLLRDNORM + POLLRDBAND; POLLWRNORM *)

	TYPE
		WSAData* = RECORD [align8] data: ARRAY 512 OF BYTE END;
		SockAddrIn* = RECORD [align8] family*, port*: SHORTINT; addr*, zero0*, zero1*: INTEGER END;
		PollFd* = RECORD [align8] fd*: S.ADDRESS; events*, revents*: SHORTINT END;

	PROCEDURE [ms64] WSAStartup* (version: INTEGER; VAR data: WSAData): INTEGER;
	PROCEDURE [ms64] WSAGetLastError* (): INTEGER;
	PROCEDURE [ms64] socket* (af, typ, protocol: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] bind* (s: S.ADDRESS; name: S.ADDRESS; len: INTEGER): INTEGER;
	PROCEDURE [ms64] listen* (s: S.ADDRESS; backlog: INTEGER): INTEGER;
	PROCEDURE [ms64] accept* (s: S.ADDRESS; addr: S.ADDRESS; len: S.ADDRESS): S.ADDRESS;
	PROCEDURE [ms64] connect* (s: S.ADDRESS; name: S.ADDRESS; len: INTEGER): INTEGER;
	PROCEDURE [ms64] send* (s: S.ADDRESS; buf: S.ADDRESS; len, flags: INTEGER): INTEGER;
	PROCEDURE [ms64] recv* (s: S.ADDRESS; buf: S.ADDRESS; len, flags: INTEGER): INTEGER;
	PROCEDURE [ms64] closesocket* (s: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] ioctlsocket* (s: S.ADDRESS; cmd: INTEGER; VAR arg: INTEGER): INTEGER;
	PROCEDURE [ms64] setsockopt* (s: S.ADDRESS; level, name: INTEGER; val: S.ADDRESS; len: INTEGER): INTEGER;
	PROCEDURE [ms64] WSAPoll* (fds: S.ADDRESS; n: INTEGER; timeout: INTEGER): INTEGER;

END WinSock.
