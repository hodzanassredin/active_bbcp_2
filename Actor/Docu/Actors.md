# Actors

The subsystem `Actor` builds a program from objects that exchange messages and share no state. Each
actor changes its state only itself, in the letter handler; letters wait in its mailbox and are
handled one at a time, so nobody interferes between a check of the state and its change. A trap in a
handler does not kill the program: the actor's parent catches it and decides whether to resume,
restart or stop the failed actor. Tasks, monitors and switch points are defined in `Docu/CP-Lang.md`
and `Docu/Tasks.md`, messages and channels in `Docu/Async.md`.

The core of the subsystem is four modules. `ActorV` gives local actors: mailboxes, supervision,
watching, requests and timers; letters and mailboxes live outside the heap, and the hot path
allocates nothing. `ActorVGrain` gives virtual actors on top of `ActorV`: the address is a kind and a
key, an actor is raised by its first letter and unloaded when idle, and its state lives in a journal.
`ActorVNet` spreads the same actors over the nodes of a cluster. `ActorVTask` gives the sequential
style: an actor's code waits for letters and answers in the middle of its work and reads top down.

Order of the chapters. Section 1 describes the `ActorV` core and the actor task `ActorVTask`,
section 2 virtual actors, the batched journal, the network and reminders. Section 3 covers the dense
actors `ActorDense` for hundreds of millions of actors of one type. Section 4 is the reference of the
event journals `ActorJournal`, `ActorFileJournal` and `ActorKvJournal` that hold the state of virtual
actors.
The subsystem builds for AMD64 and i386, like `Async`.

## 1. Local actors without allocations

The interface of `ActorV` was approved by the owner on 03.12.2026 (plan — `docs/vactors-plan.md`, decision — ADR 0045, measurements — `docs/measurements.md`,
section 23).

`ActorV` is a step from dense actors to a full kernel: each actor has its own mailbox, a letter is
a user record of any type without pointers, there is supervision, watching, a request without
waiting and timers, and the hot path creates no heap object.

- A *letter* extends `ActorV.Msg` and has no pointers. `Tell(to, m)` copies the bytes of the
  record into a *block* from a pool outside the heap (classes of 64 … 4096 bytes); `Receive` gets
  `IN m: Msg` right in the block and recognises the type with `WITH`. The letter type is checked
  at the first letter (or in advance with `RegisterMsg`): a pointer — `hasPointers`; the layout on
  i386 and amd64 differs — `notPortable`; larger than `maxMsg` — `tooBig`. A field of 8 bytes or
  more (`LONGINT`, `REAL`, `Ref`, a string of 8 bytes or more) must sit at an offset that is a
  multiple of 8, otherwise amd64 and i386 lay the record out differently. Padding is zeroed.
- *Used length*: the variable part of a letter is the last field; an `ARRAY OF CHAR` is copied up
  to `0X`, for another part the record gives the method `Used`.
- The *mailbox* is a chain of blocks of the actor's cell; service letters (`Started`, `Stopping`,
  `Terminated`) are in a second chain and are handled first. `Stash(m)` puts the current letter
  aside, `Unstash` returns the stashed letters to the front of the mailbox. `SetCapacity` sets a
  limit: a full mailbox refuses `Tell` (`mailboxFull`, counter `full`).
- The *address* `Ref` is four numbers (node, kind, cell, generation); names are in a local
  directory (`Register`, `Lookup`).
- A *kind* (`RegisterKind`) keeps states without pointers outside the heap and states with
  pointers in heap arrays of the same type, chosen by the type descriptor. `SpawnWith` passes an
  argument record (it arrives as a letter after `Started`) and, for a kind with pointers, an owner
  object to `State.Init`.
- *Supervision*: a trap in `Receive` loses the letter, and the strategy of the parent
  (`SetStrategy`: `resume`, `restart`, `stop`, `escalate`) or of the root (`SetRootStrategy`)
  decides; a restart zeroes the state and sends `Started` and the argument again. `Watch` gives
  `Terminated`; stopping a parent stops its children.
- A *request without waiting* `Request(to, m, ms, id)` from `Receive`: the answer (`Reply`) is an
  ordinary letter with `RequestId = id`, on expiry — `Timeout(id)`. A *timer* `After(to, ms, m,
  id)`, cancelled by `Cancel(id)`.
- The *executor* is `Run(max)` (at most `quantum` letters to one actor in a row) or a `Services`
  action after `Attach`.
- The *main-thread batch* (worker-thread mode `StartWorkers`, ADR 0079 and 0094). Between `BeginBatch`
  and `EndBatch` letters from the main thread go into mailboxes at once, while the actors they make ready
  wait in the batch and enter the worker queues in one pass. Therefore cell cache lines do not move
  between cores on every letter. The batch is published by the outermost `EndBatch`, by `Flush`, by a
  full batch (4096 actors) and by a wait of the main thread: `Quiesce`, `Drain`, `Claim` of a busy actor,
  `Yield`, a busy lock. Before publication `Tell` has already returned `TRUE` and the letter is in flight
  (`InFlight`) but not processed; `Batched` is the number of actors in the batch. Outside worker mode
  and off the main thread the calls do nothing.

```
MODULE ObxActor13;
	IMPORT Console, Strings, ActorV;

	TYPE
		Count = RECORD (ActorV.Msg) n: INTEGER END;
		Total = RECORD (ActorV.Msg) n: INTEGER END;
		Hello = RECORD (ActorV.Msg) from: ActorV.Ref; text: ARRAY 32 OF CHAR END;

		Counter = RECORD (ActorV.State) sum: INTEGER END;

	VAR
		counters: ActorV.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR c: Counter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Total;
	BEGIN
		WITH m: ActorV.Started DO Console.WriteStr("started"); Console.WriteLn
		| m: Count DO
			INC(c.sum, m.n);
			IF ActorV.RequestId(m) # 0 THEN t.n := c.sum; IF ActorV.Reply(t) THEN END END
		| m: Hello DO Console.WriteStr("hello: "); Console.WriteStr(m.text); Console.WriteLn
		| m: ActorV.Stopping DO Say("stopping, sum = ", c.sum)
		ELSE
		END
	END Receive;

	PROCEDURE Do*;
		VAR sample: Counter; r, none: ActorV.Ref; m: Count; h: Hello; i, res, n: INTEGER;
	BEGIN
		ActorV.RegisterKind(sample, counters, res);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(counters, none, r), 100);
		FOR i := 1 TO 10 DO m.n := i; ASSERT(ActorV.Tell(r, m), 101) END;
		h.from := none; h.text := "only the used part is copied";
		ASSERT(ActorV.Tell(r, h), 102);
		n := ActorV.Run(-1);
		Say("letters delivered: ", n);
		ASSERT(ActorV.Stop(r), 103);
		n := ActorV.Run(-1);
		IF ~ActorV.Tell(r, m) THEN Console.WriteStr("a stopped actor takes no letters"); Console.WriteLn END
	END Do;

END ObxActor13.
```

The output is on the page [ObxActor13](../../Obx/Docu/Actor13.md).

### 1.1. Supervision: stopping, groups, backoff, dead letters

Decision — ADR 0052 (Russian). A parent owns its children: a connection server and its parsers, an
account and its transfers. When the parent goes, its children must finish before it. When one child
fails, sometimes more than that child must restart. And a child that fails right after each restart
only burns the processor if it is restarted at once.

- *Stopping.* `Stop(r)` of an actor with children stops the children first (and theirs). The actor
  itself takes no more mailbox letters and receives `Stopping` when its last child has finished, but
  no later than `SetStopWait(k, ms)` of its kind (5 s by default; 0 — no limit). On the deadline
  `Stopping` comes without the children and `stopTimeouts` grows. Letters left in the mailbox
  become dead letters.
- *Groups.* `SetStrategy(k, oneForAll, n)` restarts the failed child and all its siblings;
  `restForOne` — the failed child and the siblings created after it. Only the failed child counts a
  failure. More than `n` failures (in the `SetWindow` window) stop the whole group.
- *Backoff.* `SetBackoff(k, min, max, factor, reset)`: the first restart of a child comes after
  `min` ms, each next one `factor` times later, at most `max`. A failure more than `reset` ms after
  the previous one starts again from `min`. While the delay runs, the actor takes no letters; they
  wait in the mailbox for the new state. `Stop` during the delay gives `Stopping` at once. For
  actors without a parent — `SetRootBackoff`. `Backoff(r)` is the last delay.
- *Dead letters.* `SetDeadLetters(w, perSec)`: each undelivered letter comes to actor `w` as a
  letter `DeadLetter` — receiver `to`, sender `from`, type number `mtype` (the name comes from
  `TypeName`) and reason: `deadActor`, `mailboxFull`, `lateReply`, `remoteLost`. At most `perSec`
  letters a second; the rest are counted in `deadDropped`. The counters `dead`, `full`, `late`
  stay.
- *Failure outside `Receive`.* `Failed(r)` decides the actor's fate as a trap in its `Receive`
  would. Work on OS worker threads uses it: `LinKernel.SetWorkerTrap` catches the worker's trap, the
  main thread gets a "failed" answer and calls `Failed` (experiment `tools/vworkers-probe.sh`).
- *Restart of a journaled virtual actor* (`ActorVGrain`) loads the snapshot and replays the tail:
  the key's letters from the journal after the snapshot and from the unflushed batch, in order,
  right after `Started` (`ActorV.Replay`). Letters sent from handlers during the tail are not sent,
  and the tail is not written to the batch again.

The backoff and the wait for children are `ActorV` timers, a dead letter is a pool block: these
paths allocate nothing (`Actor_devVSup.TestProcSupervisionNoAllocations`). Tests — `Actor_devVSup`.

### 1.3. Actor profile and sampling on the worker threads

`ActorV.ProfileOn(TRUE)` turns on per-kind counters; when off, the profile costs one flag test per message (ADR 0086).

- `ProfileOn(on): BOOLEAN`, `Profiling()`; the first call maps memory outside the heap (135 KB per kind table, 264 KB per message-type table, plus 4 bytes of send stamp per message place), after that nothing is allocated.
- `ProfileOf(k, p)`, `ProfileTotal(p)` fill a `ProfileRec`: `msgs` (including `Started` and `Stopping`), `handlerNs`/`handlerMaxNs` (time inside `Receive`, ns), `mailN`, `mailSum`, `mailMax`
  (mailbox length when the message is taken, the message included; mean = `mailSum / mailN`), `delaySumNs`/`delayMaxNs` (from `Tell` to the start of `Receive`). Summed over all threads, exact at quiescence; `ProfileReset` clears.
- By message type (ADR 0198): `ProfileOfMsg(sample, p)` or `ProfileOfType(mtype, p)` fill the same `ProfileRec` for one message type over all kinds; type numbers are `1 .. ProfileTypes() - 1`, the name is `TypeName(mtype, name)`; `Started`/`Stopping` have their own numbers; types numbered 63 and above share one slot.
- By key of a virtual actor (ADR 0198): `ActorVGrain.ProfileKeys(TRUE)` maps 32 bytes per cell outside the heap; `ProfileOfKey(k, key, p)` gives `msgs`, `handlerNs`, `handlerMaxNs` of a raised key (FALSE — not raised), `ProfileTopKeys(k, top)` fills the caller's array with the busiest raised keys, `ProfileKeysReset` clears. A key's count lives while it is raised.
- Limits: kinds numbered 63 and above share one slot; the delay stamp wraps at 275 s; with worker threads the mailbox length is the chain the executor has already taken (a lower bound), with `Run` it is exact.
- Cost: +70-80 ns per message when on (three `CLOCK_MONOTONIC` reads); when off, within noise (measurements in ADR 0086).

For where the CPU time goes use the sampling profiler `DevProfiler__Lin` (`Dev/Docu/ru/Profiler__Lin.md`): SIGPROF interrupts any worker thread, the sample stack reaches `ActorV.WorkerMain`, output is the folded
stack format for flamegraph (`tools/profile.sh`).

### 1.4. Actor task `ActorVTask`

Sequential style of the core (ADR 0091): a `Tasks` task with its own stack and a mailbox cell of `ActorV`. `Wait(ms)` and `Ask(to, q, ms, VAR a)` park the task
(`Tasks.ParkExternal`), so the main loop, the executor and other tasks keep running. `Start(t, parent, mailCap)`, `Self`, `Get(VAR m)`, `Sender`, `RequestId`, `Reply`, `Tell`,
`After`, `Stop`. With worker threads the letters arrive through a ring under a spin lock and a Services action on the main thread wakes the task. A trap in `Main` stops the
mailbox (watchers get `Terminated`); there is no restart by strategy. Tests: `Actor_devVTask`. Details: `Actor/Docu/ru/Actors.md`, section 1.4.

## 2. Virtual actors without allocations

The interface of `ActorVGrain` was approved by the owner on 03.12.2026 (plan — `docs/vactors-plan.md`, step 3; decision — ADR 0046; measurements —
`docs/measurements.md`, section 24).

`ActorVGrain` gives virtual actors on top of `ActorV` (section 1) in one process: the address is a
kind and a key, an actor does not exist until somebody writes to it, an idle one is passivated
into a snapshot and activated again by the next letter.

- The *address* `Id` is a kind and a `LONGINT` key, 16 bytes; it may be put into letters.
  `IdOf(k, key, id)`; `KeyOf` turns a string into a key (FNV-1a 64; two strings may collide, with a
  probability of about n²/2⁶⁵).
- The *state* is two records without pointers. The kept part extends `ActorVGrain.State` and has
  the method `Handle(self, t, m)`; it goes into the snapshot as a copy of its bytes. The transient
  part extends `Temp` (or is `NoTemp`): it is not in the snapshot and is zero after each
  activation. A pointer in either of them, or a layout that differs on i386 and amd64, is refused
  by `RegisterKind`.
- *Activation*: `Tell(id, m)` to a key that is not up reads the snapshot from the store, takes an
  `ActorV` cell and queues the letter; the first letter is `ActorV.Started`, with the state
  already loaded.
- *Passivation*: `SetIdle(k, n)`; `Tick(k, max)` walks the cells of the kind: an actor with an
  empty mailbox that got no letters for `n` passes writes its snapshot and stops (`Stopping` comes
  last; changes made in it do not reach the snapshot). `Passivate(id)` does it at once. A kind with
  `store = NIL` has no journal: passivation simply forgets the actor.
- The *snapshot* is a header (the number of the type name in the store's dictionary, the version
  `SetVersion`, the length) and the bytes. Another version is converted by
  `AddConverter(k, version, a sample of the old type, Converter)`; without a converter, or with a
  foreign type name, the actor is an *alien*: the letter is refused (`lastRes = alien`), the bytes
  stay in the store. The store is the abstract `Store`; `NewMemStore()` keeps snapshots in process
  memory outside the heap.
- A *restart* after a trap (the root strategy of `ActorV`) loads the last snapshot again.
- *Requests*: from a handler — `Request(id, m, ms, rid)`, the answer is `ActorV.Reply`, the timeout
  is `ActorV.Timeout`. `Ask(id, q, ms, answer)` waits for the answer only outside `Run`; from a
  handler it traps with `askInHandler`.
- The *executor* is the same `ActorV.Run`.

```
MODULE ObxActor14;
	IMPORT Console, Strings, ActorV, ActorVGrain;

	TYPE
		Deposit = RECORD (ActorV.Msg) sum: INTEGER END;
		Balance = RECORD (ActorV.Msg) END;
		Answer = RECORD (ActorV.Msg) sum, seen: INTEGER END;

		Account = RECORD (ActorVGrain.State) sum, deposits: INTEGER END;
		Cache = RECORD (ActorVGrain.Temp) seen: INTEGER END;

	VAR
		accounts: ActorVGrain.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR a: Account) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
		VAR ans: Answer;
	BEGIN
		WITH m: ActorV.Started DO Say("up, sum = ", a.sum)
		| m: Deposit DO INC(a.sum, m.sum); INC(a.deposits); INC(t(Cache).seen)
		| m: Balance DO ans.sum := a.sum; ans.seen := t(Cache).seen; IF ActorV.Reply(ans) THEN END
		| m: ActorV.Stopping DO Say("down, sum = ", a.sum)
		ELSE
		END
	END Handle;

	PROCEDURE Show (IN who: ActorVGrain.Id);
		VAR q: Balance; ans: Answer;
	BEGIN
		ASSERT(ActorVGrain.Ask(who, q, 1000, ans), 100);
		Say("balance = ", ans.sum); Say("deposits since up = ", ans.seen)
	END Show;

	PROCEDURE Do*;
		VAR sample: Account; cache: Cache; alice: ActorVGrain.Id; d: Deposit; res, n, k: INTEGER;
	BEGIN
		ActorVGrain.RegisterKind("account", sample, cache, ActorVGrain.NewMemStore(), accounts, res);
		ActorVGrain.SetIdle(accounts, 1);
		ActorVGrain.IdOf(accounts, ActorVGrain.KeyOf("alice"), alice);
		d.sum := 10; ASSERT(ActorVGrain.Tell(alice, d), 101);
		d.sum := 5; ASSERT(ActorVGrain.Tell(alice, d), 102);
		n := ActorV.Run(-1);
		Show(alice);
		k := ActorVGrain.Tick(accounts, -1);
		n := ActorV.Run(-1);
		Say("passivated: ", k);
		Show(alice)
	END Do;

END ObxActor14.
```

The output is on the page [ObxActor14](../../Obx/Docu/Actor14.md).

### 2.2. Network and cluster

`ActorVNet` (ADR 0049) spreads virtual actors over nodes, one node per process.

```
VG.RegisterKind("account", sample, none, VG.NewMemStore(), accs, res);
ActorVNetTcp.New("10.0.0.1:7100", w, res);
ActorVNetTcp.Peer(w, "B", "10.0.0.2:7100");
ActorVNet.Join("A", w);	(* the module becomes the ActorVGrain router *)
ok := ActorVNet.SetAlive("B", TRUE); moved := ActorVNet.Rebalance();
LOOP	(* the node's main loop *)
	k := ActorVNetTcp.Poll(w, 1); n := ActorV.Run(-1);
	ok := VG.Flush(); k := ActorVNet.Flush()
END
```

- **Route.** A key falls into one of 4096 buckets. A bucket belongs to the live member with the
  largest rendezvous-hash weight `ActorVHash.Weight` (the same weight on every node). Membership is
  set with `SetAlive` (a new member is added); whoever knows node liveness runs the membership service. `VG.Tell` to another node's key puts the letter's bytes into that
  node's batch. `VG.Request` and `VG.Ask` to such a key are refused with `remote`.
- **Frame.** At the end of a pass, `ActorVNet.Flush` hands one frame per node to the wire. A frame
  carries a dictionary of kinds and letter types with their layout fingerprints. When the receiver's
  fingerprint differs, letters of that type are rejected (`badLayout`).
- **Handshake.** A node with a different fingerprint of kinds (and of types from `Declare`) is not
  connected. i386 and amd64 nodes connect: portable records have one layout.
- **Moving.** After a membership change, `Rebalance` passivates the keys of buckets that moved and
  sends their snapshots to the new owner (`TakeOut`/`PutIn`). The next letter activates the actor
  there.
- **Node loss.** The ant-cluster example (`Actor_dev/Mod/VAntsNet.cp`, ADR 0062): keys are grouped
  into zones of about 170 buckets; a live node adopts the lost one - it reads its snapshots as a
  layer and hands keys over through `Rebalance`. A snapshot on every pass before letters leave the
  node; moves are at-least-once. Do not make a zone of a single bucket: `Bucket` equals the hash of
  the `ActorVGrain` key table, the keys land in one place and the table degenerates.
- Delivery is at most once. There are no requests and no supervision between nodes yet.

Checked over TCP by `tools/test-vcluster.sh` (`--mixed` runs one node on i386).

### 2.3. TLS between nodes

`ActorVTls` (ADR 0100, 0103, 0104) runs the wires of `ActorVNetTcp` and `RaftVNodeTcp` over TLS 1.3 with mutual
certificate checks. A node has a certificate issued by the cluster root; its name is a DNS name in the SAN.
Certificates and keys for a test cluster come from `tools/vtls-certs.sh` (it needs `openssl` to issue, not to run).

```
ActorVTls.Load("ca.pem", "a.pem", "a.key", FALSE, cfg, res);	(* res = ActorVTls.ok *)
ActorVNetTcp.Secure(w, cfg);	(* every connection of the wire now goes through ActorVSec *)
ActorVNetTcp.Peer(w, "B", "10.0.0.2:7100")	(* the server must show a certificate named B *)
```

- **Handshake and names.** Both sides present a certificate and check the chain up to the cluster root; the server
  requires the client certificate. An outgoing connection to node `X` is accepted only when the server certificate
  names `X` (the name goes into SNI and is checked again). For an accepted connection the name in the certificate must
  equal the name the peer announces in the wire handshake, otherwise the connection is closed (`forged`). The default
  key exchange is the hybrid X25519MLKEM768; `cnsa` selects CNSA mode (`TLS_AES_256_GCM_SHA384`, SecP384r1MLKEM1024,
  P-384 certificates). In steady state (`Write`, `Flush`, `Recv`) the channel allocates nothing.
- **Validity period.** The handshake checks `notBefore` and `notAfter` of the peer's certificate chain against the
  host clock: an expired certificate and a certificate that is not yet valid end the handshake (`cfg.failed`), the
  channel never opens. The check runs at the handshake only; a connection opened before the expiry lives on.
- **Rotation without restart.** `ActorVTls.Rotate(cfg, res)` rereads the root, certificate and key from the files
  `Load` remembered and swaps in a new context: new connections use the new certificate, open ones keep the old one.
  The change is checked before the swap: the key must belong to the new certificate and the certificate must be
  inside its validity period; otherwise `res` is `badKey`, `badRoot`, `badCertificate` or `noFiles` and the previous
  context stays. `RotatePem` does the same with PEM texts, `Signal(cfg, file, acted)` rotates when the content of a
  signal file changes.
- **Revocation.** A revoked certificate is refused at the handshake and an open connection with it is closed at the
  next access of the wire (`cfg.revoked` counts both). The list has three sources: serial numbers added with
  `Revoke(cfg, hex)`, a file of serial numbers (`RevokeFile`, one hex number per line, `#` starts a comment) and a CRL.
- **CRL.** `RevokeCrl(cfg, pem, res)` and `RevokeCrlFile(cfg, path, res)` accept certificate revocation lists (PEM,
  RFC 5280). A list must name as its issuer the cluster root or an intermediate CA the config trusts, that CA must be
  allowed to sign lists (`cRLSign`), the signature (ECDSA, RSA) and the period (`thisUpdate`, `nextUpdate`) must be
  valid, and an unknown critical extension rejects the list. A text may carry several lists (one per issuer): all are
  accepted or none. A number in the list of issuer X revokes only a certificate issued by X. A new CRL text replaces the
  previous ones; a rejected one (`badCrl`, `crlUntrusted`, `crlStale`) leaves the previous ones in place. `Rescan` and
  `Signal` reread the CRL file too. Intermediate CAs come from the chain in the node's own certificate file (leaf first,
  then the CA; ADR 0111) or from `AddIssuers(cfg, pem, res)` (the CA must lead to a root of the config). Delta CRLs,
  indirect CRLs and OCSP are not supported.
- **Revoked CAs leave the issuer set (ADR 0134).** A CA covered by the revocation lists (its serial or the serial of a CA above it, in `Revoke`/the file or in its issuer's CRL) no longer counts as a CRL issuer: `issuerCount` is the CAs in force, `issuerRevoked` the removed ones; a CRL signed by a removed CA is refused (`crlDropped`; `crlUntrusted` when it is the only one). Prior CRLs of issuers absent from the new text count during that check. The removal is reversible: an empty root CRL brings the CA back. Administrator calls (`AddIssuers`, `Revoke*`, `Rescan`, `Rotate*`, `Signal`, `SetMaxDepth`) on one config are serialized by a mutex and may come from several threads (ADR 0146).
- **Validity on an open connection (ADR 0111).** A verified connection compares the validity of the peer's chain (leaf
  and intermediates) with the host clock every 250 ms; an expired certificate closes the connection (`cfg.expired`,
  part of `failed`). The check allocates nothing.
- **Raft.** The same channel protects `RaftVNodeTcp` (`Secure`, `PeerAs`). A node whose certificate is revoked,
  expired or revoked by a CRL does not join: the other two nodes of a three-node service elect a leader and commit
  commands, the excluded node applies nothing and never leads (`Raft_devVNodeTcp`, `TestTls*Excluded`,
  `TestTlsRevokedLive`).

Checked by `Actor_devVTls` and `Raft_devVNodeTcp` in one process, and on live processes by
`tools/test-ants.sh --rotate|--revoke` and `tools/test-raftv-net.sh --rotate|--revoke`.

## 3. Dense actors

Module `ActorDense` is experimental: its interface is not agreed and may change.

An anthill of a hundred million ants is expensive to build from ordinary actors. An `ActorV` actor
has its own mailbox, a named address, a parent and watchers; an ant with three numbers of state
needs none of that, yet it costs room and time on every letter. The herd of the example `ObxAnts` avoids this by letting
one actor lead ten thousand ants in its own array — but then an ant stops being an actor: it has
neither an address nor a mailbox, and the programmer routes the letters between ants by hand.

The collector does not visit what is not in the heap. Module `ActorDense` keeps actors of one type
in memory taken directly from the system. A *kind* (`Kind`) is one heap object for all actors with
one state type; it owns a region of *cells* and a queue of letters, both outside the heap. Such
actors are called dense: an actor is a cell in a contiguous region, not an object.

Memory that the collector does not see must not hold a pointer into the heap: the collector would
take the object it points to for garbage. Therefore everything a dense actor consists of is
numbers. The *state* is a user record, an extension of `ActorDense.State`, without pointers. A
letter `Msg` is a record with the fields `what`, `a`, `b`, `c` and the sender address `from`; it is
copied into the queue as a whole. An address `Ref` is three numbers: the cell number, the
*generation* of the cell and the kind number. The generation grows when an actor stops and when the
next one occupies the cell, so the address of a stopped actor matches neither the empty cell nor
its new tenant.

`Register` creates a kind. It receives a variable of the state type; the value does not matter,
its type does. From the type descriptor the library learns the record size and reads the list of
pointer offsets — the very list the collector follows. `Spawn` occupies a cell and returns an
address; the state of a new actor is filled with zeros. `Post` puts a copy of a letter into the
queue of the kind, `Run` takes the letters in order and calls `Receive` of the addressee. A kind has
one queue, so letters to one actor arrive in the order they were sent. `Receive` gets the state as
a VAR parameter: it is the cell itself, without a copy. The user writes a record and its `Receive`;
the user module does not import `SYSTEM`.

Outside `Receive` the state is reached by a *visitor* — a record extending `ActorDense.Visitor`
with the method `Do`. `With(ref, v)` calls `v.Do` on the state of one actor, `ForEach(k, v)` on
every live actor of the kind in ascending cell order. The visitor lies on the caller's stack and
carries anything in and out: a counter, a sum, a new field value.

```
MODULE ObxActor12;
	IMPORT Console, Strings, ActorDense;

	CONST
		ants = 1000;
		step = 1;	(* шаг на a клеток вправо; на третьей клетке муравей находит крошку *)
		crumb = 2;	(* крошка для матки *)

	TYPE
		Ant = RECORD (ActorDense.State) x, food: INTEGER END;
		Census = RECORD (ActorDense.Visitor) count, food: INTEGER END;

	VAR
		herd: ActorDense.Kind;

	PROCEDURE (VAR a: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR c: ActorDense.Msg;
	BEGIN
		IF m.what = step THEN
			INC(a.x, m.a);
			IF a.x = 3 THEN
				c.what := crumb; c.a := 1; c.b := 0; c.c := 0; c.from := self;
				IF ActorDense.Post(m.from, c) THEN END
			END
		ELSIF m.what = crumb THEN INC(a.food, m.a)
		END
	END Receive;

	PROCEDURE (VAR v: Census) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.count);
		WITH s: Ant DO INC(v.food, s.food) ELSE END
	END Do;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Do*;
		VAR sample: Ant; r: ARRAY ants OF ActorDense.Ref; m: ActorDense.Msg; v: Census;
			i, round, res, letters: INTEGER;
	BEGIN
		ActorDense.Register(sample, herd, res);
		ASSERT(res = ActorDense.ok, 100);
		FOR i := 0 TO ants - 1 DO ASSERT(ActorDense.Spawn(herd, r[i]), 101) END;
		m.what := step; m.a := 1; m.b := 0; m.c := 0; m.from := r[0];	(* матка — муравей 0 *)
		letters := 0;
		FOR round := 1 TO 3 DO
			FOR i := 1 TO ants - 1 DO
				IF ActorDense.Post(r[i], m) THEN END
			END;
			INC(letters, ActorDense.Run(herd, -1))
		END;
		v.count := 0; v.food := 0; ActorDense.ForEach(herd, v);
		Say("ants: ", v.count);
		Say("letters handled: ", letters);
		Say("crumbs at the queen: ", v.food);
		IF ActorDense.Stop(r[7]) & ActorDense.Post(r[7], m) THEN END;
		letters := ActorDense.Run(herd, -1);
		Say("ants after Stop: ", herd.live);
		Say("letters to the stopped ant: ", herd.dead);
		ActorDense.Close(herd)
	END Do;

END ObxActor12.
```

A thousand ants receive the letter `step` three times. On the third step an ant sends the queen a
`crumb` letter; it enters the same queue, and the same `Run` handles it — so 3996 letters are
handled and the queen has 999 crumbs. The seventh ant is stopped and a letter is sent to its old
address: `Run` compares the generation, does not deliver the letter and counts it in `herd.dead`.
A step-by-step account is on the page [ObxActor12](../../Obx/Docu/Actor12.md).

What happens when the rules are broken. A state type with a pointer — in the state itself, in a
base type, in a nested record or in an array — is rejected by `Register`: `res = hasPointers`, no
kind is created. The compiler does not check this; the library checks it from the type descriptor.
A letter to a stale address is not delivered and is counted (`k.dead`); a letter to an address of a
closed kind is counted in `strays`. A trap in `Receive` does not stop the actor: the letter is lost,
`k.failed` grows, the state stays as it was at the moment of the trap, `Run` goes on; the kernel
prints the trap report. There is no supervision of a single dense actor. `Run`, `Close`, `Load` and
`Reserve` of the same kind, called from `Receive` or from a visitor, trap with code 22 (in `Receive`
such a trap, like any other, is counted in `k.failed`).

One rule comes from the memory layout. The cell region grows by doubling: the library takes a new
region, copies the cells and returns the old one. The cell numbers stay the same, and the addresses
remain valid. But while `Receive` or `Do` is running, its VAR parameter looks into the old region,
and the region cannot move. So a `Spawn` called at that time gets only free cells, and when they
run out it returns `FALSE` and counts the refusal in `k.refused`. Before each letter `Run` keeps a
reserve: `spawnRoom` (16) calls of `Spawn` of the same kind from one `Receive` always succeed.
Whoever needs more orders room beforehand with `Reserve`.

The price of density:

- the state has no pointers: no heap strings, no lists, no references to objects;
- one shape of letter — four numbers and the sender; letters of arbitrary type stay with
  `ActorV`;
- there is no supervision, no watching, no behaviour stack, no timeouts and no `Ask`;
- a kind has one executor — whoever calls `Run`; usually it is an `ActorV` actor or a task that owns
  the kind;
- an address is valid only inside the process: `Ref.kind` is the number of the kind in this
  process;
- only `Close` returns the memory of a kind; the collector will not remove a kind.

Dense actors are worth taking when there are hundreds of thousands of entities of one type or
more, the state of each is a few numbers, and the letters between them are numbers too. Entities
with a rich state, different letters and supervision need `ActorV` (section 1). Both sorts of actors live in
one process: a dense pool belongs to an ordinary actor, which calls `Run` from its own `Receive`.

`Save` writes a kind into a byte array as a piece of memory: a header and the cells with their
generations. `Load` replaces the actors of a kind with a snapshot and refuses (`badType`) when the
snapshot was made from a type with another name or size. The queue of letters is not part of the
snapshot, so a snapshot is taken between steps, when the queue is empty.

The cost. Measured on 01.12.2026, Linux x86-64, a machine busy with other load (load average 2–7),
three runs per step, command `tools/iso.sh tools/stress-dense.sh`; the tables are in
`docs/measurements.md`, section 22. An ant of three numbers takes 20 bytes: 12 bytes of state and 8 bytes of cell header. Creation costs 19–31 ns per actor. A
hundred million ants are created in 2.5–2.7 s and take 1.9 GB; a billion — in 21.7–22.9 s and
19.1 GB. A full garbage collection lasts 75–156 µs with an empty pool and 75–113 µs with a hundred
million dense actors: the pause does not depend on their number. A letter to each of a hundred
million and a full run take 3.5–3.7 s when sent in batches of 65 536, that is 27–28 million letters
per second; with one queue for all hundred million — 3.9–8.6 s, and the queue takes 4 GB more for
that time. Random pairs, where every letter lands in a cell that is not in the cache, run at
5.5–6.5 million letters per second with a hundred million actors and 7–10 million with one million.
Doubling the region for ten million actors (190 MB) takes 94–115 ms, for a hundred million — a
second; for that time memory for both regions is needed. A snapshot of ten million is written in
14–17 ms and read in 102–118 ms. As many dense actors fit as there is memory at 20 bytes per ant;
the module limits a kind to 2^30 cells.

### 3.1. ActorDense

```
DEFINITION ActorDense;

	CONST
		ok = 0; hasPointers = 1; tooSmall = 2; tooBig = 3; badFormat = 4; badType = 5; noMemory = 6;
		spawnRoom = 16;

	TYPE
		Ref = RECORD
			i-, gen-, kind-: INTEGER
		END;

		Msg = RECORD
			what, a, b, c: INTEGER;
			from: Ref
		END;

		State = ABSTRACT RECORD
			(VAR s: State) Receive (IN self: Ref; IN m: Msg), NEW, ABSTRACT
		END;

		Visitor = ABSTRACT RECORD
			(VAR v: Visitor) Do (IN self: Ref; VAR s: State), NEW, ABSTRACT
		END;

		Kind = POINTER TO LIMITED RECORD
			id-, live-, hi-, cap-: INTEGER;
			delivered-, dead-, failed-, refused-: LONGINT;
			grows-: INTEGER
		END;

	VAR
		strays-: LONGINT;

	PROCEDURE Register (IN sample: State; OUT k: Kind; OUT res: INTEGER);
	PROCEDURE Reserve (k: Kind; cells: INTEGER): BOOLEAN;
	PROCEDURE Close (k: Kind);
	PROCEDURE Clear (OUT r: Ref);
	PROCEDURE Alive (IN r: Ref): BOOLEAN;
	PROCEDURE Spawn (k: Kind; OUT ref: Ref): BOOLEAN;
	PROCEDURE Stop (IN ref: Ref): BOOLEAN;
	PROCEDURE RefAt (k: Kind; i: INTEGER; OUT ref: Ref): BOOLEAN;
	PROCEDURE Post (IN to: Ref; IN m: Msg): BOOLEAN;
	PROCEDURE Pending (k: Kind): INTEGER;
	PROCEDURE Trim (k: Kind);
	PROCEDURE Run (k: Kind; max: INTEGER): INTEGER;
	PROCEDURE With (IN ref: Ref; VAR v: Visitor): BOOLEAN;
	PROCEDURE ForEach (k: Kind; VAR v: Visitor);
	PROCEDURE SnapshotLen (k: Kind): LONGINT;
	PROCEDURE Save (k: Kind; VAR buf: ARRAY OF BYTE; OUT len, res: INTEGER);
	PROCEDURE Load (k: Kind; IN buf: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER);

END ActorDense.
```

**TYPE Ref** — the address of a dense actor: cell number `i`, cell generation `gen`, kind number
`kind`. Valid inside the process. A record of zeros addresses nobody.

**TYPE Msg** — a letter; copied as a whole. The user gives the fields their meaning; the sender
fills `from` when it expects a reply.

**TYPE State** — the state of an actor; an extension is a record without pointers. `Receive`
handles the letter `m`, `self` is the address of this actor. After `Stop(self)` the state must not
be touched; the library does not check this.

**TYPE Visitor** — a visitor; `Do` receives the address and the state of an actor, the state is
valid until `Do` returns.

**TYPE Kind** — a kind: `id` — the kind number, the same as `Ref.kind`; `live` — live actors; `hi`
— cell numbers are less than `hi`; `cap` — cells in the region; `delivered` — letters given to
`Receive`; `dead` — letters to a stale address; `failed` — traps in `Receive`; `refused` — refusals
of `Spawn` and `Post`; `grows` — moves of the cell region.

**VAR strays** — letters to an address without a kind: the kind is closed or the record is not an
address.

**PROCEDURE Register (IN sample: State; OUT k: Kind; OUT res: INTEGER)** — Post: `res = ok` and `k`
is a new empty kind with the state type of `sample`; otherwise `k = NIL`: `hasPointers` — the type
has a pointer, `noMemory` — the system gave no memory. The value of `sample` is not used.

**PROCEDURE Reserve (k: Kind; cells: INTEGER): BOOLEAN** — Pre: `k # NIL` — trap 20; the kind is
open — trap 21; no state of the kind is lent to `Receive` or `Do` — trap 22. Post: `TRUE` —
`k.cap >= cells`; `FALSE` — no memory, the kind is unchanged.

**PROCEDURE Close (k: Kind)** — Pre: `k # NIL` — trap 20; no state of the kind is lent — trap 22.
Post: the memory of the kind is returned to the system, the addresses of its actors are not valid;
a repeated call does nothing.

**PROCEDURE Clear (OUT r: Ref)** — Post: `r` addresses nobody.

**PROCEDURE Alive (IN r: Ref): BOOLEAN** — Post: `r` addresses a live actor.

**PROCEDURE Spawn (k: Kind; OUT ref: Ref): BOOLEAN** — Pre: `k # NIL` — trap 20; the kind is open —
trap 21. Post: `TRUE` — `ref` addresses a new actor with a state of zeros; `FALSE` — no actor is
created, `ref` addresses nobody, `k.refused` has grown: there is no memory, or there are no free
cells while a state of the kind is lent to `Receive` or `Do`.

**PROCEDURE Stop (IN ref: Ref): BOOLEAN** — Post: `TRUE` — the actor was live and is stopped, its
cell is free; `FALSE` — the address is stale.

**PROCEDURE RefAt (k: Kind; i: INTEGER; OUT ref: Ref): BOOLEAN** — Pre: `k # NIL` — trap 20; the
kind is open — trap 21. Post: `TRUE` — cell `i` is occupied, `ref` is the address of its actor;
`FALSE` — the cell is free or `i` is outside `0 .. k.hi - 1`, `ref` addresses nobody.

**PROCEDURE Post (IN to: Ref; IN m: Msg): BOOLEAN** — Post: `TRUE` — a copy of the letter is in the
queue of the addressee's kind; whether the addressee is live is checked by `Run`. `FALSE` — the
letter is not accepted: an address without a kind (`strays`), a cell number outside the pool
(`k.dead`) or no memory for the queue (`k.refused`).

**PROCEDURE Pending (k: Kind): INTEGER** — Pre: `k # NIL` — trap 20. Post: letters in the queue of
the kind.

**PROCEDURE Trim (k: Kind)** — Pre: `k # NIL` — trap 20. Post: the memory of an empty queue is
returned to the system; a non-empty queue is untouched. The queue does not shrink by itself.

**PROCEDURE Run (k: Kind; max: INTEGER): INTEGER** — Pre: `k # NIL` — trap 20; the kind is open —
trap 21; no `Run` of this kind is in progress and none of its states is lent — trap 22. Post: the
result is the number of letters taken from the queue; with `max < 0` the queue is empty, otherwise
at most `max` are taken. Letters posted during the run are handled by the same call. Trap 127 (task
cancelled) in `Receive` interrupts the run and reaches the caller.

**PROCEDURE With (IN ref: Ref; VAR v: Visitor): BOOLEAN** — Post: `TRUE` — `v.Do` is called once on
the state of the actor `ref`; `FALSE` — the address is stale, `Do` is not called. A trap in `Do`
reaches the caller as trap 100, a task cancellation as trap 127.

**PROCEDURE ForEach (k: Kind; VAR v: Visitor)** — Pre: `k # NIL` — trap 20; the kind is open —
trap 21. Post: `v.Do` is called for every live actor in ascending cell order. A trap in `Do` — as
with `With`.

**PROCEDURE SnapshotLen (k: Kind): LONGINT** — Pre: `k # NIL` — trap 20; the kind is open —
trap 21. Post: bytes in a snapshot of the kind.

**PROCEDURE Save (k: Kind; VAR buf: ARRAY OF BYTE; OUT len, res: INTEGER)** — Pre: `k # NIL` —
trap 20; the kind is open — trap 21; no state of the kind is lent — trap 22. Post: `res = ok` —
the snapshot is in `buf[0 .. len - 1]`; `tooSmall` — the buffer is small, `len` is the needed
length; `tooBig` — the snapshot is larger than 2 GB, `len = 0`.

**PROCEDURE Load (k: Kind; IN buf: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER)** — Pre:
`k # NIL` — trap 20; the kind is open — trap 21; no state of the kind is lent — trap 22; the queue
of the kind is empty — trap 23. Post: `res = ok` — the actors of the kind are those of the
snapshot, addresses given by this kind before `Save` are valid; otherwise the kind is unchanged:
`badFormat` — the buffer is not a snapshot or is cut short, `badType` — the snapshot was made from
a type with another name or size, `noMemory`.

## 4. Event Journals

A journal keeps events of streams numbered without gaps and state snapshots; the state of virtual actors rests on it (section 2). Three implementations: in memory (`ActorJournal.NewMem`), in a file (`ActorFileJournal`) and in a `KvDb` base (`ActorKvJournal`).

### 4.1. ActorJournal

```
DEFINITION ActorJournal;

	CONST
		ok = 0; conflict = 1; absent = 2; failed = 3; corrupt = 4;
		nameLen = 128;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;
		Name = ARRAY 128 OF CHAR;

		Meta = RECORD
			seq, time, cause: LONGINT;
			author: Name
		END;

		Sink = POINTER TO ABSTRACT RECORD
			(s: Sink) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT
		END;

		Journal = POINTER TO ABSTRACT RECORD
			(j: Journal) Last (IN stream: ARRAY OF CHAR): LONGINT, NEW, ABSTRACT;
			(j: Journal) Append (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: Meta;
				IN body: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) Read (IN stream: ARRAY OF CHAR; from: LONGINT; s: Sink; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) SaveSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT;
				IN data: ARRAY OF BYTE; len: INTEGER; OUT res: INTEGER), NEW, ABSTRACT;
			(j: Journal) LoadSnapshot (IN stream: ARRAY OF CHAR; OUT seq: LONGINT;
				OUT data: Bytes; OUT len, res: INTEGER), NEW, ABSTRACT;
			(j: Journal) Close, NEW, EMPTY;
			(j: Journal) Submit (IN stream: ARRAY OF CHAR; expected: LONGINT; IN m: Meta;
				IN body: ARRAY OF BYTE; len: INTEGER; r: Request), NEW, EXTENSIBLE;
			(j: Journal) SubmitSnapshot (IN stream: ARRAY OF CHAR; seq: LONGINT;
				IN data: ARRAY OF BYTE; len: INTEGER; r: Request), NEW, EXTENSIBLE;
			(j: Journal) SubmitLast (IN stream: ARRAY OF CHAR; r: Request), NEW, EXTENSIBLE;
			(j: Journal) Replay (IN stream: ARRAY OF CHAR; r: Request), NEW, EXTENSIBLE
		END;

		Request = POINTER TO ABSTRACT RECORD (Sink)
			(r: Request) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN, EXTENSIBLE;
			(r: Request) Snapshot (seq: LONGINT; IN data: ARRAY OF BYTE; len: INTEGER), NEW, EMPTY;
			(r: Request) Last (seq: LONGINT), NEW, EMPTY;
			(r: Request) Done (res: INTEGER), NEW, ABSTRACT
		END;

	VAR
		dir-, stdDir-: Journal;

	PROCEDURE NewMem (): Journal;
	PROCEDURE SetDir (j: Journal);
	PROCEDURE Now (): LONGINT;

END ActorJournal.
```

A journal is a set of streams; a stream is events numbered 1, 2, 3 … without gaps. `res`: `ok`;
`conflict`, the expected number does not match; `absent`, there is no snapshot; `failed`, an
environment error; `corrupt`, the data cannot be read.

`Submit`, `SubmitSnapshot`, `SubmitLast` and `Replay` are the same `Append`, `SaveSnapshot`, `Last`
and reading of the snapshot with its events, but the result goes to the request `r` by `Done(res)` —
exactly once, inside the call or later, from another context; `Replay` gives the snapshot to
`r.Snapshot` and the events to `r.Event` before `Done`, `SubmitLast` gives the number to `r.Last`. By
default they call the synchronous methods and answer at once, so a synchronous journal does not
redefine them; a journal that answers later — for example one on top of a replicated log, where a write is confirmed after it is committed — does. Pre: `r # NIL` — trap 23
(`Replay`: 20).

`Meta` is the event metadata: the number `seq`, the write time `time` (UTC, `YYYYMMDDhhmmss`), the
cause `cause`, the author `author`. The journal keeps them apart from the body and returns them
without parsing the body.

**PROCEDURE (s: Sink) Event (IN m: Meta; IN body: ARRAY OF BYTE; len: INTEGER): BOOLEAN**
The receiver of `Read`. `body[0 .. len-1]` is the event frame. Post: `FALSE` stops reading.

**PROCEDURE (j: Journal) Last (IN stream: ARRAY OF CHAR): LONGINT**
Post: the number of the last event of the stream; 0 for an empty stream.

**PROCEDURE (j: Journal) Append (IN stream; expected: LONGINT; IN m: Meta; IN body; len: INTEGER; OUT res: INTEGER)**
Pre: `stream # ""`, trap 20; `m.seq = expected + 1`, 21; `0 <= len <= LEN(body)`, 22.
Post: `res = ok`, the event is written with number `m.seq`; `res = conflict`,
`Last(stream) # expected`, nothing is written; otherwise `failed`.

**PROCEDURE (j: Journal) Read (IN stream; from: LONGINT; s: Sink; OUT res: INTEGER)**
Pre: `s # NIL`, trap 20. Post: the events numbered `>= from` are given to `s.Event` in ascending
order while `s.Event` answers `TRUE`; `res = ok` or a journal error.

**PROCEDURE (j: Journal) SaveSnapshot (IN stream; seq: LONGINT; IN data; len: INTEGER; OUT res: INTEGER)**
Pre: `0 < seq <= Last(stream)`, trap 20; `0 <= len <= LEN(data)`, 21.
Post: `res = ok`, the snapshot `data[0 .. len-1]` after event `seq` replaced the previous snapshot
of the stream. The events before the snapshot stay.

**PROCEDURE (j: Journal) LoadSnapshot (IN stream; OUT seq: LONGINT; OUT data: Bytes; OUT len, res: INTEGER)**
Post: `res = ok`, the last snapshot of the stream; `seq` is the number of the event after which it
was taken; `res = absent`, there is no snapshot, `seq = 0`.

**PROCEDURE (j: Journal) Close**
Post: the journal resources are released; the journal is not used after `Close`.

**PROCEDURE NewMem (): Journal**
Post: a new empty journal in memory.

**PROCEDURE SetDir (j: Journal)**
Pre: `j # NIL`, trap 20. Post: `dir = j`; the first journal installed stays in `stdDir`. When the
module is loaded, `dir` is a memory journal.

**PROCEDURE Now (): LONGINT**
Post: the current UTC time as `YYYYMMDDhhmmss`.

### 4.2. ActorFileJournal

```
DEFINITION ActorFileJournal;

	IMPORT Files, CasStore, ActorJournal;

	PROCEDURE Open (loc: Files.Locator; IN name: Files.Name; snaps: CasStore.Store;
		OUT res: INTEGER): ActorJournal.Journal;

END ActorFileJournal.
```

A journal in one append-only file: a record is the byte `0A5X`, the body length (4 bytes), the body
(stream, `seq`, `time`, `cause`, author, frame) and an FNV-1a checksum (4 bytes). Snapshots are
blocks of `snaps`: the ref `"s"` plus 40 characters of the hash of the stream name points to the
block "`seq` (8 bytes), frame".

**PROCEDURE Open (loc; IN name; snaps: CasStore.Store; OUT res: INTEGER): ActorJournal.Journal**
Pre: `loc # NIL`, trap 20; `name # ""`, 21; `snaps # NIL`, 22.
Post: `res = ActorJournal.ok`, a journal with the events of all whole records of the file (no file
gives a new empty one); the first unfinished record or record with a wrong checksum and everything
after it are dropped, and the next record takes their place. `res = failed`, the file is not
opened, the result is `NIL`. The file stays open exclusively until `Close`.

Limits: `Flush` without `fsync`; one process per file; the stream index in memory (one entry per
event); opening reads the whole file; the checksum catches a tear and accidental damage, not a
deliberate change.

### 4.3. ActorKvJournal

```
DEFINITION ActorKvJournal;

	IMPORT KvDb, ActorJournal;

	PROCEDURE New (db: KvDb.Db): ActorJournal.Journal;

END ActorKvJournal.
```

A journal in a `KvDb` base: an event is the key `"e" + stream (UTF-8) + 0X + seq` (8 bytes, most
significant first) with the value `time`, `cause`, author and frame; the snapshot is the key
`"s" + stream` with the value `seq` and frame. `Append` is one write transaction (`KvDb.Update`)
committed to the medium; on `conflict` nothing is written. Base errors: `KvDb.corrupt` becomes
`ActorJournal.corrupt`, others `failed`.

**PROCEDURE New (db: KvDb.Db): ActorJournal.Journal**
Pre: `db # NIL`, trap 20.
Post: a journal in the open base `db`; `Close` of the journal closes the base.

