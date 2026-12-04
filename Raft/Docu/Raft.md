# Raft: a replicated log

## Why

An account lives in an event journal, and the journal lives on one machine. The machine dies and the
account is gone. Put the journal on three machines and write to all three. Now the network splits: two
machines see each other, the third sees nobody, and its client writes too. When the network heals, one
position of the journal has two different values. Without agreement, under a partition a key gets two
incarnations, and nothing tells which one is right.

Raft solves it this way: at any moment only the leader writes, and an entry counts as done (committed)
when a majority of the nodes has stored it. Two majorities of three (or five) always intersect, so two
leaders cannot commit different entries at one position: the one left in the minority has no majority,
and its entries stay uncommitted. The `Raft` subsystem follows the extended Raft paper (Ongaro,
Ousterhout, "In Search of an Understandable Consensus Algorithm") and its author's dissertation.

## How it works

### The core is a state machine without I/O

`RaftCore.Node` is a node as an automaton. It writes no disk, sends nothing and knows no clock. Three
inputs change it:

- `Step(nd, m)` — a message from another node arrived;
- `Tick(nd)` — a clock tick; the leader sends a heartbeat on every tick, a follower starts an election
  after a random number of ticks without the leader (`electionTicks` to `2*electionTicks - 1`);
- `Propose(nd, data)` — a client command; only the leader accepts it.

Everything the node wants done in the world goes to a `Ready`. The owner takes it with `GetReady`, does
it and reports `Advance`:

```
WHILE RaftCore.HasReady(nd) DO
	RaftCore.GetReady(nd, r);
	storage.Save(nd, r, res);	(* term, vote, new entries; fsync before return *)
	send r.msgs;
	apply entries r.applyLo .. r.applyHi to the state machine;
	answer the reads r.reads;
	RaftCore.Advance(nd, r)
END
```

The order matters: save first, send second (`r.syncFirst`). A node that voted, sent the vote and crashed
before saving forgets the vote after restart and votes a second time in the same term — the term gets two
leaders. The test `Raft_devSim.TestMutLostVote` plays exactly this.

The automaton is deterministic: the random election timeout comes from the node's seed. A simulation
run with the same inputs repeats step for step, and the core runs without network and disk.

### Elections and the log

Time is divided into terms. A follower that hears no leader increments its term, votes for itself and
asks the others. A node gives one vote per term, and only to a candidate whose log is at least as
up to date as its own (§5.4.1 of the paper). Without this rule a node that never saw a committed entry
could become leader and erase that entry elsewhere.

The leader sends `AppendEntries` with the index and term of the previous entry (`prevIndex`,
`prevTerm`). A follower accepts only if it has that previous entry; otherwise it refuses with a hint where
to start, and the leader backs off. If a new entry conflicts with an existing one (same index, other
term), the follower drops its own entry and the whole tail after it. So logs converge to the leader's.

The leader commits an entry when a majority holds it — but only an entry of its own term; entries of
earlier terms are committed together with it (§5.4.2, figure 8 of the paper). Otherwise an old-term
entry copied to a majority could be erased by the next leader with a newer last term. A new leader
writes an empty entry of its term at once; it commits what was inherited. `TestMutFigure8` plays
figure 8 and catches commitment by counting replicas.

### Elections under partitions

A node cut off from the leader times out, raises its term and asks for votes. When the network heals, that
higher term deposes a leader that was working all along, and the cluster loses a round of elections for
nothing. An old leader in a minority has the opposite problem: it believes it still leads until it hears a
higher term, though it can neither commit nor read.

PreVote (§9.6 of the dissertation) closes both. A node whose election timeout expired first asks for
*pre-votes* with the term it would use, one above its own, but does not adopt that term and does not vote
for itself in it. A server grants a pre-vote if the candidate's log is at least as up to date as its own
and it has not heard from a leader within an election timeout; a leader never grants. Only after a majority
of pre-votes does the candidate raise its term and hold a real election. A node returning from a partition
collects no pre-votes while the others hear the leader, so its term stays where it was and the leader
stays. A candidate that times out repeats the pre-vote instead of raising its term again.

CheckQuorum makes the old leader step down. The leader remembers the tick of the last answer from every
voter; on each tick it counts those heard within an election timeout, itself included. If the count is
below a majority, the leader becomes a follower in the same term. It stops sending heartbeats and its
pending reads are dropped; a higher term is not needed for this.

PreVote protects the leader only from nodes that run it. A node without PreVote, or a node removed from
the configuration that has not learned of it, raises its term by itself and asks for votes in it. By the
rules of Raft a message with a higher term makes the receiver adopt that term; the receiver then answers
the leader with it, and the leader steps down. Hence the *vote lease* (§4.2.3 and §6.2 of the
dissertation): a node that heard from a leader within its election timeout, and the leader itself, drop a
vote request of a higher term — no answer, no term change. The lease is on together with CheckQuorum:
without it a leader in a minority does not step down by itself, and the lease would keep it from being
replaced. A leader that the majority no longer hears holds no lease: the followers time out, grant
pre-votes and then votes. The lease does not delay an election with PreVote: the majority that granted
the pre-votes no longer hears the leader and accepts the vote request.

A node grants a vote by the freshness of the candidate's log, not by its own place in the configuration.
The candidate counts only voters of its effective configuration, so a vote from a learner or from a removed
node does not make a majority. The rule also lets a server vote before it has learned that it is a voter:
when the entry that promotes it is committed but the node has not yet heard the commit, it still thinks it
is a learner, and without the rule it would refuse the vote a majority needs.

### State machine and clients

Committed entries are applied to a state machine (`RaftSm.StateMachine`: `Apply(index, command)` →
result, `Snapshot`, `Restore`) on every node in the same order, so the copies agree.

A client that got no answer retries — perhaps with a new leader — while the first attempt may already be
in the log. `RaftSm.Sessions` prevents double application: a command carries a client number and an
operation number (`RaftSm.Encode`); the session remembers the client's last applied number and result and
answers a retry with the same result. A client sends one operation at a time.

Sessions do not live forever. A session also remembers the term of the last entry it applied. Before
applying an entry of term `t`, `Sessions` removes every session whose term is more than `expiry` terms
below `t` (`Sessions.SetExpiry`; 0 disables expiry). `RaftVNode.Config.sessionExpiry` sets the term for the
driver and is 1000 by default. The rule is the one of §6.3 of the dissertation with the term as the clock:
the cluster cannot tell whether a silent client is gone, so it forgets it after a long silence. A client
that returns after its session was removed may have an old operation applied a second time; a new client
incarnation uses a new client number. The session snapshot stores the term, so a restored node evicts by
the same rule as the others.

Reads do not go through the log; they use ReadIndex (§6.4 of the dissertation): the leader remembers its
`commit`, sends a heartbeat and waits until a majority answers — then it is surely still the leader; the
read may proceed once the state machine has applied up to the remembered index.
`RaftCore.ReadIndex(nd, ctx)` accepts a read, `Ready.reads` returns the confirmed ones. A leader cut off
by a partition gathers no majority and returns nothing stale. A leader that has not committed an entry of
its own term refuses reads: its `commit` may lag.

### Snapshots

The log grows without end. `RaftCore.Compact(nd, index, snap)` replaces the applied and committed prefix
with a snapshot of the state machine; a node's snapshot is `Sessions.Snapshot` (sessions together with
the machine: without them a retry after a snapshot would apply again). To a lagging node that needs
discarded entries the leader sends the snapshot (`snapReq`, InstallSnapshot); the follower returns it in
`Ready.snap`, and the owner saves it and restores the machine from it.

### Changing the cluster

The composition is a set of voters and learners stored in the log. A change is an entry of kind
`entryAddLearner`, `entryAddVoter` or `entryRemove` (`RaftCore.AddServer`, `RemoveServer`); the node
number is in the entry. One server changes at a time, and the leader starts a change only when the
previous one is committed and it has committed an entry of its own term. The second rule is the fix of the
2015 bug in single-server changes: without it, a leader that inherited an uncommitted configuration could
append another one, and two configurations with disjoint majorities could commit different entries across
a change of term.

A new server enters as a learner. Learners receive `AppendEntries` and snapshots but do not vote and do
not count in a majority. When the learner has caught up to the leader's `commit`, the leader appends
`entryAddVoter`; the learner becomes a voter when that entry commits. A server that is far behind catches
up by snapshot first; a voter added without catch-up would make a majority harder to reach and could be
elected with a log that misses committed entries.

A configuration entry takes effect when it is committed by a majority of the configuration in force, not
when it is appended. The dissertation applies a configuration as soon as it is in the log; that leaves a
window in which a leader that crashes after appending a change leaves one server removed from its own
configuration, or a new voter that does not yet know it is a voter, and the cluster has no quorum. Ongaro
names the committed variant safer; etcd uses it. The 2015 barrier is kept with it. When the removal entry
of the leader commits, the leader steps down; until then it is still a voter and still sends the entry to
the server being removed.

The effective configuration is `voters` and `learners`; a majority is a majority of `voters`. A server
that has an uncommitted configuration entry keeps the old configuration: the entry is pending, and
`confDirty` blocks the next change. The term, vote, log and the known commit index survive a restart.
The commit index never decreases, and a node that forgot it would fall back to a configuration older than
its log — two such nodes could then form a majority of the old configuration and elect a leader without
committed entries. A snapshot stores the configuration at its index; after a restart the effective
configuration is rebuilt from the snapshot and the log up to the restored commit.

### Storage

`RaftStorage.Storage`: `Save(nd, ready)`, `Compact`, `Load`. `RaftStorage.NewMem()` keeps state in memory
for tests. `RaftKvStorage.New(db)` keeps it in a Kv database: one write transaction per `Ready`, and
`KvDb.Tx.Commit` does fsync. Everything the leader accepted between two `Ready`s goes in one commit
(group commit). An interrupted commit is invisible: after a power cut `Load` sees the previous state
whole.

### Node actor

The core writes nothing and sends nothing; someone has to execute its `Ready`. `RaftVNode` is that driver
on top of the `ActorV` actor kernel. A Raft node is an actor of a kind with pointers: its state holds the
Raft core, the state machine and the waiting clients, and its inputs arrive as messages without pointers.
The `Config` (`RaftVNode.NewConfig(id, n, wire, storage, newSm)`) gives the node number, the initial
number of voters, the wire, the storage and the state-machine factory; `Start(c, parent)` brings the
actor up, with the state taken from the storage.

After every input the driver executes `Ready` in the order "save (`RaftStorage.Save`) → send → apply
(`RaftSm.Sessions`) → answer clients → `Advance`". A node that gave its vote before saving and crashed
does not remember the promise after restart and may vote again in the same term. There are three
inputs:

- a tick: with `tickMs > 0` the timer `ActorV.After` sends it, with 0 the owner calls `Tick`;
- a peer's frame: the wire calls `Deliver`, the frame is copied into the node's queue under a lock and
  the actor is woken by a message, so `Deliver` may be called from any thread;
- a `Propose` command (a `RaftSm` session: `client > 0`, `seq > 0`) or a `Query` read — a client's
  message sent from its `Receive`.

The client receives a `Reply`:

- `ok` to `Propose` — the entry is committed and applied on this node, the state machine's result in
  `data`, the entry index in `index`; `ok` to `Query` — ReadIndex is confirmed, `data` holds the answer
  of `StateMachine.Query`;
- `notLeader` with the leader's number in `leader` — the node is not the leader, ask the one named;
- `lost` — another entry ended up at the command's index (the leader changed): repeat the same operation
  with the same number, the session will not apply it twice. A lost answer is cured by the same retry;
- `tooBig` — the answer is longer than `bodyCap` = 3968 bytes.

The node hands a frame to the wire `Config.wire` by `Wire.Send(from, to, b, len)`. The wire is an abstract
type: in tests it is a queue in memory, between processes it is `RaftVNodeTcp`. The node rejects a corrupt
or foreign frame (wrong `to`, a kind outside Raft, truncated, length 0) and counts it in `badFrames`.

A storage failure stops the node (`broken`): it stops answering, and `Start` brings it back from the same
storage. `Stop` drops the node the way a process dies: the core's memory is lost, the storage stays.
The leader executes `AddServer` and `RemoveServer`. `Status` gives the role, term, leader hint, and the
commit and applied indexes; a process driver reads it to follow an election.

### TCP wire and a client in another process

The nodes of one service live in different processes, and so do its clients. `RaftVNodeTcp.Wire` is the
process wire, one per process. The nodes of this process (`AddNode`) receive peers' frames directly via
`RaftVNode.Deliver`; nodes of other processes (`Peer`: number and address `"a.b.c.d:port"`) receive them
over TCP. Each peer has one outgoing connection; `Poll` opens it when there is something to send to that
peer. Connections are two-way: client requests and answers travel over them too. A record on the wire is
a 28-byte header (length, kind, five numbers) and the bytes; the kinds are a Raft frame, `Propose`,
`Query` and an answer. A record whose length or kind is out of range closes the connection and is
counted in `bad`.

The wire delivers a record at most once. A full buffer, a silent peer, a broken connection — records are
lost, and Raft and the clients repeat them. Handlers of nodes and clients only put records into buffers
under the wire's spin lock; only `Poll`, called by the process main loop, touches the sockets. The node
wire is separate from `ActorVNetTcp`: that one delivers messages to grains by key, while a Raft frame is
addressed to a node number (ADR 0096).

A service client in another process comes in two kinds. A stub (`StubRef(w, id)`) is an actor per
service node: `Propose` and `Query` messages sent to it go to node `id`, and the `Reply` comes back to the
sender. So a client actor does not know which process the service is in. The synchronous `Call` serves
code outside a handler: it sends a command or a read to the node it believes is the leader, spins `Poll`
and the owner's `pump` procedure until the answer, follows the leader hint, retries after `timeoutMs`
with the same number and gives up after `giveUpMs` (300 and 10 000 ms by default).

On the service side the requests of one connection reach the node through a relay actor. Two clients of
one connection may use the same command numbers, so the relay recognises a command's answer by session
and number (`Reply.client` and `tag`), and replaces a read's tag with its own. Matching the tag alone
would hand one client's answer to another.

### Membership service

An `ActorVNet` cluster needs one list of its nodes. A joining node must be found by the others; a node
that left or crashed must lose its keys; a node that came back must be accepted again.

`RaftVMembers` keeps this list in a separate Raft cluster of `RaftVNode` nodes. The state machine
(`RaftVMembers.Machine`) holds a record per member: the `ActorVNet` node name, the incarnation number
`inc` and the end of the lease `leaseUntil`. Joining and renewing (`Join`), leaving (`Leave`) and cleanup
(`Purge`) are log commands; the list is read by a query through ReadIndex and so sees the state confirmed
by a majority. The state machine is deterministic: the time `now` comes in the command and in the query,
not from a clock, so all copies apply the same bytes and answer with the same list.

Liveness is a lease. A member is alive while `leaseUntil > now`. A node that stops renewing dies for the
others when the lease runs out, and its keys move to the living. The list does not grow: `Leave` removes
the record of a member that left, and `Purge(now, grace)` removes records whose lease ended at least
`grace` ago. The list holds at most `maxMembers` (32) records at once, and any number of joins and
leaves over the service's life.

A record carries the incarnation number `inc` — the value of the service's join counter when the record
was created. Renewal and a repeated `Join` of a live record keep the number. A member whose record was
removed joins again and gets a number greater than all before it: the number shows that this is another
join of the same node. The counter is part of the snapshot.

A member (`RaftVMembers.Participant`) is an `ActorV` actor driven by the owner's ticks (`Tick(p, now)`,
time in the same units as the lease). It runs one operation at a time: renews the lease (by default a
lease of 30, renewed every 5 ticks), reads the list every tick, follows the leader hint and retries after
a timeout with the same number, so the Raft session applies a retry once. `SetService` gives the service
nodes: a local `RaftVNode` address or a stub `RaftVNodeTcp.StubRef`. The live member with the smallest
name, seeing a dead record in the list, sends `Purge(now, purgeAfter)` (30 by default, a negative value
disables cleanup). An early command is harmless: the state machine removes only records whose lease
ended `purgeAfter` ago.

Outside a handler the owner calls `Sync`: the fresh list goes into `ActorVNet.SetAlive` (alive and dead
by lease, whoever is missing from the list is dead), and when the membership changed the owner calls
`ActorVNet.Rebalance` so that the keys move.

### Batch log on Raft

The journal kind of `ActorVGrain` writes message batches into an `ActorVGrain.Log`. `RaftVLog.Log` is
such a log on a Raft service: a batch is durable once a majority of the service nodes has committed it.
The owner installs it with `ActorVGrain.SetLog`.

The state machine `RaftVLog.Machine` holds the base `base` and the records `base+1 .. last`. A Raft
command body is at most `bodyCap` bytes, and a batch can be larger, so the client sends it in pieces.
`Frag` (session, offset, bytes) accumulates the batch at the session, `Commit` (session, length) turns it
into the next record and answers with its number. The `RaftSm` session cuts off a repeated piece with the
same command number, the state machine itself cuts off a repeated offset. `Trim(upto)` cuts records up to
`upto`; `Read` reads record after record in pieces through ReadIndex. The state machine's snapshot is the
base, the records and the unfinished batches.

The `Log` client is synchronous: it works through `RaftVNodeTcp.Call`, so `ActorVGrain` calls `Append`,
`Read` and `Trim` outside handlers. The session number is new for each incarnation of the client.
`Append = FALSE` means "not written or unknown", and `ActorVGrain` treats it as a log failure.

## Testing

`Raft_devSim` is a deterministic simulation of 3 and 5 nodes. Messages are lost, duplicated and
reordered (within a window of the eight oldest), nodes crash — in the middle of a `Ready` between saving
and sending, and in Kv mode in the middle of a commit with a `KvFault` power cut; the network splits into
islands (minority and majority) and in one direction; node clocks run at different rates; counter
clients retry and read. PreVote and CheckQuorum are on. After every step the test checks:

- at most one leader per term;
- log matching: the same term at index i on two nodes means the same entries 1 .. i;
- leader completeness: a new leader holds all committed entries;
- what is committed and applied at index i is the same entry on all nodes and never changes;
- a committed entry is not replaced in a node's log: the entry under the highest decided index up to
  `commit` is the decided one, and a message that shortens the log below `commit` is a violation;
- at the end, with the network healed, the cluster commits again;
- the client history is linearizable (a counter: increment returns the new value, read the current one).

The membership mode (`RunM`) starts 5 nodes with 3 voters, or 7 with 5, and changes the composition while
the faults run: a leader adds a node (learner, catch-up, voter), removes a node, or removes itself. The
effective configuration is checked through the log: every committed entry is decided once, and a node
that is not in its own configuration does not campaign.

The regular run is 500 seeds on 3 nodes and 500 on 5, 200 seeds with membership on 5 nodes (3 voters),
60 with membership on 7 nodes (5 voters), 40 + 20 seeds on Kv and 20 with membership on Kv, 2000 steps
each (1500 on Kv; about 10 s). The long ones are `Raft_devSim.Long` (3000 + 3000 seeds of 3000 steps) and
`Raft_devSim.LongMembership` (1000 + 300 seeds of 3000 steps with membership). A failure prints the seed;
a step-for-step replay, from the install directory (`tools/run64.sh` passes no parameters):

```
echo 'Raft_devSim.Replay' | ./blackbox-console --RAFT_SEED=<seed> --RAFT_N=5 --RAFT_STEPS=3000
echo 'Raft_devSim.ReplayM' | ./blackbox-console --RAFT_SEED=<seed> --RAFT_N=5 --RAFT_INIT=3 --RAFT_STEPS=3000
```

Twenty-three mutations of the algorithm are switched on by `RaftCore.mutations` (tests only) and must be
caught. The original eight: a vote without the up-to-date check, committing an old-term entry by counting
replicas, answering before saving, keeping a conflicting tail, two votes in a term, applying uncommitted
entries, reading without confirming leadership, retrying without a session. The new ones: elections
without PreVote, a pre-vote granted against a heard leader, a pre-vote term adopted as one's own; a
leader in a minority that does not step down, CheckQuorum that counts any past answer, CheckQuorum that
demands every voter; a higher-term vote accepted against the lease; a configuration change without the current-term barrier, a voter added without
catch-up, a removed leader that keeps leading, a removal that changes nothing, a commit forgotten on
restart; sessions that never expire, a session of the current term expired, and a session term not
updated. Two old mutations (two votes in a term, a stale read) are checked in a run with PreVote off:
with PreVote they do not show.

The scenarios isolate the mechanisms on hand-delivered messages: `TestPreVoteKeepsLeader` (a node returns
from a partition and does not depose the leader), `TestCheckQuorumStepsDown` and
`TestCheckQuorumMajority`, `TestConfBarrier` (a leader refuses a change until it commits an entry of its
term), `TestLearnerCatchUp`, `TestRemoveLeaderStepsDown`, and the session tests (`TestSessionsExpire`,
`TestSessionsRetry`, `TestSessionTermUpdated`, `TestSessionsSnapshotTerm`). Each has a mutation twin
that must fail: `TestMutNoPreVote`, `TestMutPreVoteIgnoreLeader`, `TestMutPreVoteAdoptTerm`,
`TestMutNoCheckQuorum`, `TestMutCheckQuorumEver`, `TestMutCheckQuorumStrict`, `TestMutNoConfBarrier`,
`TestMutNoLearner`, `TestMutNoStepDownRemoved`, `TestMutRemoveNoEffect`, `TestMutNoCommitRestore`,
`TestMutNoSessionExpire`, `TestMutExpireCurrent`, `TestMutSessionTermStale`.
The vote lease is checked by `TestVoteLeaseKeepsLeader`: a node without PreVote raised its term while
partitioned, its vote requests reach a follower, and the leader does not hear it; the follower keeps its
term and the leader stays. The twin `TestMutNoVoteLease` must fail.

Three liveness properties are checked over seeds, with no message loss but with client commands and a
random choice of nodes and duration. `TestReturnKeepsTerm` cuts off a minority without the leader for
30–330 rounds and brings it back: the leader is the same and every node keeps the old term (200 seeds on
3 nodes, 100 on 5). `TestCutLeaderStepsDown` cuts off the leader, alone or with a minority: it steps down
within two election timeouts and does not lead again while cut off, the majority elects a leader in a new
term, and after healing the cluster commits commands (the same seed counts). `TestLossyLiveness` drops
every fifth message under skewed clocks, with no crashes and no partitions: the cluster must commit 30
entries (100 seeds on 3 nodes, 50 on 5). The twins `TestMutReturnNoPreVote` and
`TestMutCutNoCheckQuorum` fail on the first seed.

`Raft_devVNode` tests the driver on a wire in memory: elections, writes and reads; a command repeated with
the same number is applied once; the leader crashes and comes back from storage; a new node joins the
cluster; a storage failure stops the node; the node's own clock; corrupt frames are rejected; on a leader
change the client receives `lost`; without a majority a command is not confirmed. The driver mutations
`RaftVNode.mutations` are caught: answering the client before commit (`mutEarlyReply`), reading the
local copy without ReadIndex (`mutLocalQuery`), a frame without the check of recipient and kind
(`mutFrameNoCheck`).

`Raft_devVPort` runs five nodes on a wire in memory over seeds with faults: a partition, a crash and a
restart from storage, a write to a cut-off leader. What was confirmed is applied exactly once, the copies
agree. The `mutEarlyReply` mutation is caught by the seeds, and `mutSendFirst` is safe with storage in
memory, which the test confirms. The membership service is there too: five times `maxMembers` joins and
leaves in a row (`TestChurn`), a full list and cleanup no earlier than `grace` (`TestPurgeGraceAndFull`),
garbage commands (`TestCorrupt`: a command with a huge `now` or term is rejected and does not overflow
`LONGINT`), removal of a node from the cluster (`TestRemoveServer`).

`Raft_devVMembers` tests the membership state machine and members on service nodes in one process:
joining and leaving, death by lease, a crash of the service leader, transfer of the list to `ActorVNet`.
The mutations `mutNoExpire`, `mutSameInc` and `mutKeepAbsent` are caught.

`Raft_devVNodeTcp` brings nodes up on `RaftVNodeTcp` in one process over loopback TCP: elections, commands
and reads over the wire, a retry with the same number applied once, the client follows the new leader
after the old one dies, a corrupt record closes the connection (mutation `mutNoRecCheck`), a member works
with the service through stubs (mutation `mutNoPurge`). The `RaftVLog` log: append, read and trim;
surviving the leader's death; without a majority a write is not confirmed; mutations `mutNoOffCheck` and
`mutTrimKeep`. The journal kind of `ActorVGrain` on `RaftVLog` (`TestGrainJournalOnRaft`,
`TestGrainJournalSeeds`) crashes the actor node and the service nodes in rounds: every message is
applied once.

`tools/test-raftv-net.sh` runs the services in separate `blackbox-console` processes (module
`Raft_devVNet`) in their own network namespace: three nodes of the membership service, three nodes of the
log service, two members and two log clients. The services elect leaders; members from different
processes see each other; the client appends batches larger than a command body; `kill -9` of both
services' leaders, appending goes on; `kill -9` of a member, and the live one's `Purge` removes its
record; a new client reads all batches and compares the bytes.
## Cost

`Raft_devBench.Run` was measured on 26.11.2026: 3 nodes in one process, a FIFO network without faults,
amd64 Linux, one OS thread; PreVote and CheckQuorum are on, and other test stands also ran on the
machine. Build and run:

```sh
tools/go64.sh System_devCRaw System_devClock RaftCore RaftSm RaftStorage RaftKvStorage KvPages KvStore KvFault KvLin KvTree KvDb Raft_devBench
echo 'Raft_devBench.Run' | tools/run64.sh
```

Three runs gave 0.41–0.52 million commands per
second in memory with one client, 0.46–0.68 with 8 and 0.45–0.47 with 64; on Kv with fsync 186–204
commands per second with one client (each waits for three commits of two fsyncs), 1.4–1.6 thousand with
8 and 8.9–10.9 thousand with 64, because 64 commands go in one commit per node (0.047 saves per command
against 3). An election after a leader crash takes 19 ticks on average, at most 34 (timeout 10..19; the
pre-vote round is included); with a 10 ms tick that is about 190 ms (derived). A node
100 000 commands behind catches up by a snapshot in 2.4–2.7 ms in memory. Membership changes were not
measured.

## What is missing

- A process run (`tools/test-raftv-net.sh`) does not partition the network: its faults are `kill -9`.
  Partitions are checked in the model (`Raft_devSim`) and on a wire in memory (`Raft_devVPort`).
- The snapshot of the `RaftVLog` state machine travels as one wire record of at most `recCap` = 4 MB, so
  the log must be trimmed: `ActorVGrain` calls `Trim` at snapshots.
- `Config.n` is the initial number of voters; node numbers go up to `RaftCore.maxNodes`. The list of
  `ActorVNet` members is a state machine of a separate Raft cluster, not Raft's own configuration. The
  wire neither encrypts nor authenticates the peer.
- A process holds two TCP wires: `ActorVNetTcp` for grain messages and `RaftVNodeTcp` for Raft; they share
  only address parsing and the buffer scheme.
- No joint consensus: only one server changes at a time, and a change is not batched with another.
- A configuration entry takes effect when it is committed, not when it is appended as in the
  dissertation. The 2015 barrier is kept. The model shows no loss with this order; the exact choice is
  in ADR 0032.
- Session expiry counts Raft terms, not wall-clock time. `RaftVNode.Config.sessionExpiry` is 1000 terms by
  default; a client that returns after its session expired may have an old operation applied twice
  (§6.3 accepts this risk).
- The cost of elections and writes was measured on a fixed cluster; membership changes were not.

## Interface

`RaftCore`: `New`, `Tick`, `Step`, `Propose`, `ReadIndex`, `HasReady`, `GetReady`, `Advance`, `Compact`,
`SetBatch`, `TermAt`, `EntryAt`, `SetConfig`, `SetCommit`, `SetFeatures`, `AddServer`, `RemoveServer`,
`CountVoters`, `IsVoter`, `IsLearner`; roles `follower`, `preCandidate`, `candidate`, `leader`; message
kinds `prevoteReq`, `prevoteResp`; entry kinds `entryAddLearner`, `entryAddVoter`, `entryRemove`; node
fields `id`, `n`, `term`, `vote`, `role`, `leader`, `last`, `commit`, `applied`, `snapIndex`, `snapTerm`,
`voters`, `learners`, `snapVoters`, `snapLearners`, `confIndex`, `confDirty`, `preVote`, `checkQuorum`.
`RaftSm`: `StateMachine` (`Apply`, `Snapshot`, `Restore`), `Sessions` (`Apply`, `Snapshot`, `Restore`,
`SetExpiry`, `Count`, `Has`), `New`, `Encode`, `Decode`.
`RaftStorage`: `Storage` (`Save`, `Compact`, `Load`), `NewMem`. `RaftKvStorage`: `New(db)`.
`RaftSm.StateMachine.Query` is the read for `RaftVNode.Query`.

```
DEFINITION RaftVNode;

	IMPORT ActorV, RaftCore, RaftSm, RaftStorage;

	CONST
		ok = 0; notLeader = 1; lost = 2; tooBig = 3;
		bodyCap = 3968;
		mutSendFirst = 0; mutEarlyReply = 1; mutLocalQuery = 2; mutFrameNoCheck = 3;

	TYPE
		Bytes = RaftCore.Bytes;
		Wire = POINTER TO ABSTRACT RECORD
			(w: Wire) Send (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER), NEW, ABSTRACT
		END;
		Tracer = POINTER TO ABSTRACT RECORD
			(t: Tracer) Applied (id, index: INTEGER; IN e: RaftCore.Entry), NEW, ABSTRACT
		END;
		Config = POINTER TO ConfigDesc;
		ConfigDesc = RECORD
			ref-: ActorV.Ref;
			id-, n-: INTEGER;
			wire: Wire;
			storage: RaftStorage.Storage;
			newSm: PROCEDURE (): RaftSm.StateMachine;
			electionTicks, tickMs, sessionExpiry, compactEvery: INTEGER;
			seed: LONGINT;
			tracer: Tracer;
			nd-: RaftCore.Node;
			sm-: RaftSm.Sessions;
			broken-, running-: BOOLEAN;
			starts-, frames-, badFrames-: INTEGER
		END;
		Propose = RECORD (ActorV.Msg)
			client, seq, len: INTEGER;
			body: ARRAY bodyCap OF BYTE;
			(IN m: Propose) Used (): INTEGER
		END;
		Query = RECORD (ActorV.Msg)
			tag, len: INTEGER;
			body: ARRAY bodyCap OF BYTE;
			(IN m: Query) Used (): INTEGER
		END;
		Reply = RECORD (ActorV.Msg)
			res, tag, leader, index, len, client: INTEGER;
			data: ARRAY bodyCap OF BYTE;
			(IN m: Reply) Used (): INTEGER
		END;

	VAR
		mutations: SET;
		tracer: Tracer;

	PROCEDURE NewConfig (id, n: INTEGER; wire: Wire; storage: RaftStorage.Storage;
		newSm: PROCEDURE (): RaftSm.StateMachine): Config;
	PROCEDURE Start (c: Config; IN parent: ActorV.Ref): BOOLEAN;
	PROCEDURE Stop (c: Config);
	PROCEDURE Deliver (c: Config; IN b: ARRAY OF BYTE; len: INTEGER);
	PROCEDURE Tick (c: Config);
	PROCEDURE AddServer (c: Config; id: INTEGER);
	PROCEDURE RemoveServer (c: Config; id: INTEGER);
	PROCEDURE Status (c: Config; OUT role, term, leader, commit, applied: INTEGER);

END RaftVNode.
```

`Wire.Send` hands frame `b[0 .. len-1]` from node `from` to node `to`; the wire may lose it.
`Tracer.Applied` learns of every applied entry; `Config.tracer` observes one node, `RaftVNode.tracer` is
shared. A message's `Used` is the number of bytes in use; the actor kernel copies the message by it.
`Reply.tag` is `Propose.seq` or `Query.tag`; `Reply.client` is `Propose.client`, 0 for a read. The
`mutations` switches are for tests only.

`NewConfig` builds a node's configuration: ten ticks to an election, sessions for 1000 terms, no own clock
and no snapshots.

    Pre: 0 <= id < RaftCore.maxNodes, 0 < n <= RaftCore.maxNodes — 20
    Pre: storage # NIL, newSm # NIL — 21

`Start` brings the node up as an actor — a child of `parent`, or a root when `parent` is empty. The state
comes from `c.storage`.

    Pre: c # NIL — 20
    Pre: the node is not running — 21
    Post: TRUE — the actor is created, its address in c.ref

`Stop` stops the node the way a process dies: the core's memory is lost, the storage stays.

    Pre: c # NIL — 20

`Deliver` hands the node a frame from the wire. The frame is copied, the actor is woken by a message; it
may be called from any thread.

    Pre: c # NIL — 20
    Pre: 0 <= len <= LEN(b) — 21

`Tick` is the owner's clock tick when `tickMs = 0`.

    Pre: c # NIL — 20

`AddServer` brings node `id` into the cluster (as a learner, then a voter), `RemoveServer` takes it out.
The leader executes the command, other nodes skip it.

    Pre: c # NIL — 20

`Status` gives the role (`RaftCore.none` — the node is not up), term, leader hint, and the commit and
applied indexes. Read it while the executor is quiet, between calls of `ActorV.Run`.

    Pre: c # NIL — 20

```
DEFINITION RaftVNodeTcp;

	IMPORT ActorV, RaftVNode;

	CONST
		recCap = 400000H;
		mutNoRecCheck = 0;

	TYPE
		Wire = POINTER TO LIMITED RECORD (RaftVNode.Wire)
			sent-, received-, dropped-, bad-, accepted-, lost-: LONGINT;
			calls-, retries-, gaveUp-: LONGINT;
			timeoutMs, giveUpMs: INTEGER;
			pump: PROCEDURE
		END;

	VAR
		mutations: SET;

	PROCEDURE ParseAdr (IN s: ARRAY OF CHAR; OUT ip, port: INTEGER): BOOLEAN;
	PROCEDURE New (IN listen: ARRAY OF CHAR; OUT w: Wire; OUT res: INTEGER);
	PROCEDURE Peer (w: Wire; id: INTEGER; IN adr: ARRAY OF CHAR);
	PROCEDURE AddNode (w: Wire; c: RaftVNode.Config);
	PROCEDURE StubRef (w: Wire; id: INTEGER; OUT r: ActorV.Ref);
	PROCEDURE Poll (w: Wire; ms: INTEGER): INTEGER;
	PROCEDURE Call (w: Wire; write: BOOLEAN; client, seq: INTEGER; IN body: ARRAY OF BYTE; len: INTEGER;
		VAR r: RaftVNode.Reply): BOOLEAN;
	PROCEDURE Pending (w: Wire): INTEGER;
	PROCEDURE Shutdown (w: Wire);

END RaftVNodeTcp.
```

Wire counters: records sent (`sent`), received (`received`), lost (`dropped`), bad (`bad`), connections
accepted (`accepted`), breaks (`lost`); synchronous calls (`calls`), retries (`retries`), give-ups
(`gaveUp`). `timeoutMs` and `giveUpMs` are the retry and give-up times of `Call`, 300 and 10 000 ms by
default; `pump` is what else to spin while waiting for an answer (for example `ActorV.Run`), `NIL` —
nothing. `recCap` is the largest record in bytes. `mutNoRecCheck` is for tests only: the record kind is
not checked.

`ParseAdr` parses `"a.b.c.d:port"`: the four address bytes in network order (the first is the lowest) and
the port.

`New` creates the process wire listening on `listen`; an empty `listen` means outgoing connections only
(a client).

    Post: res = 0 — w is ready; otherwise w = NIL: 1 — address, 2 — socket, 3 — bind or listen

`Peer` sets the address of the process of node `id`.

    Pre: 0 <= id < RaftCore.maxNodes — 20
    Pre: the address parses — 21

`AddNode` declares a node of this process: frames to it go directly, client requests go to its actor.

    Pre: c.wire = w — 20

`StubRef` returns the address of the stub of service node `id`; the stub is created on the first call.

    Pre: the node's address is set (Peer) — 20

`Poll` waits on the sockets up to `ms` ms: opens outgoing connections, accepts incoming ones, reads
records and writes out the outgoing buffers. Not from a handler.

    Post: the number of events handled

`Call` synchronously sends a command (`write`: session `client`, number `seq`) or a read (tag `seq`) to the
node it believes is the leader and waits for the answer, spinning `Poll` and `pump`. On `notLeader` it
goes to the hint or to the next node, on `lost` it repeats with the same number. Not from a handler.

    Pre: 0 <= len <= RaftVNode.bodyCap — 20
    Pre: the nodes are set (Peer) — 21
    Post: TRUE — r.res = ok; FALSE — no answer within giveUpMs or r.res = tooBig

`Pending` returns the number of bytes in the outgoing buffers. `Shutdown` closes all sockets; to the peers
it looks like a process crash.

```
DEFINITION RaftVMembers;

	IMPORT ActorV, ActorVNet, RaftSm;

	CONST
		maxMembers = 32;
		mutNoExpire = 0; mutKeepAbsent = 1; mutSameInc = 2; mutNoPurge = 3;

	TYPE
		Name = ActorVNet.Name;
		Member = RECORD
			name: Name;
			alive: BOOLEAN;
			inc: LONGINT;
			leaseUntil: LONGINT
		END;
		List = RECORD
			n: INTEGER;
			m: ARRAY maxMembers OF Member
		END;
		Machine = POINTER TO RECORD (RaftSm.StateMachine) END;
		Participant = POINTER TO RECORD
			name-: Name;
			ref-: ActorV.Ref;
			list-: List;
			lists-, writes-: INTEGER;
			left-: BOOLEAN;
			lease, renewEvery, listEvery: INTEGER;
			purgeAfter: INTEGER;
			purges-: INTEGER
		END;

	VAR
		mutations: SET;

	PROCEDURE JoinCmd (IN name: ARRAY OF CHAR; now, lease: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	PROCEDURE LeaveCmd (IN name: ARRAY OF CHAR; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	PROCEDURE PurgeCmd (now, grace: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	PROCEDURE ListQuery (now: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	PROCEDURE NewMachine (): RaftSm.StateMachine;
	PROCEDURE DecodeList (IN b: ARRAY OF BYTE; len: INTEGER; OUT l: List): BOOLEAN;
	PROCEDURE Apply (IN l: List): BOOLEAN;
	PROCEDURE NewParticipant (IN name: ARRAY OF CHAR; client: INTEGER): Participant;
	PROCEDURE SetService (p: Participant; id: INTEGER; IN node: ActorV.Ref);
	PROCEDURE Start (p: Participant; IN parent: ActorV.Ref): BOOLEAN;
	PROCEDURE Tick (p: Participant; now: LONGINT);
	PROCEDURE Leave (p: Participant);
	PROCEDURE Sync (p: Participant): BOOLEAN;

END RaftVMembers.
```

`Member.alive` means the lease has not expired at the read's `now`. A member's `list` is the last list
read, `lists` and `writes` count lists read and confirmed writes, `purges` counts confirmed `Purge`
commands; `lease`, `renewEvery`, `listEvery` and `purgeAfter` are in units of `now` and in ticks. The
`mutations` switches are for tests only: liveness without the lease (`mutNoExpire`), a node missing from
the list is not considered dead (`mutKeepAbsent`), a repeated join keeps the old number (`mutSameInc`),
the member does not send `Purge` (`mutNoPurge`).

`JoinCmd` encodes a join or a lease renewal up to `now + lease`, `LeaveCmd` a leave, `PurgeCmd` the
cleanup of records whose lease ended `grace` ago, `ListQuery` a read of the list at `now`.

    Pre (JoinCmd, LeaveCmd): the name is Latin, shorter than ActorVNet.nameLen — 20

`NewMachine` creates an empty membership state machine. `DecodeList` parses the answer of `ListQuery`.

    Post: FALSE — the answer is corrupt

`Apply` carries the list into the `ActorVNet` membership: alive and dead by the list, whoever is missing
from it is dead; `ActorVNet` keeps itself alive. Keys move on `ActorVNet.Rebalance`, outside a handler.

    Pre: the node is in the network (ActorVNet.Join) — 20
    Post: TRUE — the membership changed

`NewParticipant` creates member `name` with the Raft session number `client`, new for each incarnation:
lease 30, renewal every 5 ticks, a read every tick, `purgeAfter` = 30.

    Pre: the name is Latin, shorter than ActorVNet.nameLen — 20
    Pre: client > 0 — 21

`SetService` sets service node number `id`: a local `RaftVNode` address or a stub
`RaftVNodeTcp.StubRef`.

    Pre: 0 <= id < RaftCore.maxNodes — 20

`Start` creates the member's actor.

    Pre: the service is set — 20
    Post: TRUE — the actor is created

`Tick` is the owner's tick with the shared time `now`. `Leave` makes leaving the next operation; once it
is confirmed `left = TRUE` and the member falls silent. The owner calls `Sync` outside a handler: the
fresh list goes into `ActorVNet` through `Apply`.

    Post (Sync): TRUE — the membership changed, time for ActorVNet.Rebalance

```
DEFINITION RaftVLog;

	IMPORT RaftSm, RaftVNodeTcp, ActorVGrain;

	CONST
		mutNoOffCheck = 0; mutTrimKeep = 1;

	TYPE
		Machine = POINTER TO RECORD (RaftSm.StateMachine)
			base-, last-: LONGINT
		END;
		Log = POINTER TO LIMITED RECORD (ActorVGrain.Log)
			w-: RaftVNodeTcp.Wire;
			client-: INTEGER;
			appended-, failed-: LONGINT;
			(l: Log) Append (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
			(l: Log) Read (rd: ActorVGrain.LogReader): BOOLEAN;
			(l: Log) Trim (upto: LONGINT): BOOLEAN
		END;

	VAR
		mutations: SET;

	PROCEDURE NewMachine (): RaftSm.StateMachine;
	PROCEDURE New (w: RaftVNodeTcp.Wire; client: INTEGER): Log;

END RaftVLog.
```

`Machine.base` is the base (cut up to it), `last` the number of the last record. The client's `appended`
and `failed` count batches written and not written. The `mutations` switches are for tests only: `Frag`
does not check the offset (`mutNoOffCheck`), `Trim` does not move the base (`mutTrimKeep`).

`NewMachine` creates an empty log state machine. `New` creates a log client on the service behind wire
`w` (nodes set by `RaftVNodeTcp.Peer`); `client` is the Raft session number, new for each incarnation.

    Pre: w # NIL — 20
    Pre: client > 0 — 21

`Append` writes a batch in pieces and returns its number; `FALSE` — not written or unknown. `Read` hands
the records to the reader in order; `Trim` cuts records up to `upto`.

    Pre (Append): 0 < len <= LEN(b) — 20
    Pre (Read): rd # NIL — 20
