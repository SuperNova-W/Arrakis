----------------------------- MODULE HybridCheckpointReplay -----------------------------
EXTENDS Naturals, Integers, FiniteSets, Sequences, TLC

CONSTANTS InputVariant, StoreExactIds, BarWidth, AllowedLateness, InitialNextOffset,
          MaxCrashes, PgFenceEnabled, KafkaFenceEnabled, TrustNegativeBloom

InputLog == IF InputVariant = 1
            THEN <<[id |-> "A", time |-> 10], [id |-> "A", time |-> 10],
                    [id |-> "B", time |-> 100], [id |-> "C", time |-> 30]>>
            ELSE <<[id |-> "X", time |-> 45], [id |-> "Y", time |-> 10],
                    [id |-> "Z", time |-> 80], [id |-> "Y", time |-> 10],
                    [id |-> "W", time |-> 20]>>
ASSUME InputVariant \in {1, 2}
ASSUME StoreExactIds \in BOOLEAN
ASSUME PgFenceEnabled \in BOOLEAN
ASSUME KafkaFenceEnabled \in BOOLEAN
ASSUME TrustNegativeBloom \in BOOLEAN
ASSUME MaxCrashes \in Nat

Offsets == 0..(Len(InputLog) - 1)
EventIdSet == {InputLog[i].id : i \in 1..Len(InputLog)}
WindowSet == {InputLog[i].time \div BarWidth : i \in 1..Len(InputLog)}
Actors == {"old", "new"}
NoOwner == "none"
NoPending == -1
DispositionNames == {"admitted_to_bar", "late_side_output", "exact_duplicate"}
Max2(a, b) == IF a > b THEN a ELSE b
Min2(a, b) == IF a < b THEN a ELSE b
EventAt(o) == InputLog[o + 1]
IdAt(o) == EventAt(o).id
TimeAt(o) == EventAt(o).time
WindowAt(o) == TimeAt(o) \div BarWidth
WatermarkFor(maxTime) == IF maxTime = 0 THEN 0 ELSE maxTime - AllowedLateness

(* A pure, failure-free fold over the selected fixture. This is intentionally
   independent of the state machine and supplies its expected physical output. *)
RECURSIVE RefRun(_, _, _, _, _, _, _)
RefRun(i, maxTime, watermark, exactIds, members, finalized, outputs) ==
  IF i > Len(InputLog) THEN outputs
  ELSE
    LET ev == InputLog[i]
        nextMax == Max2(maxTime, ev.time)
        candidate == WatermarkFor(nextMax)
        duplicate == StoreExactIds /\ ev.id \in exactIds
        late == ~duplicate /\ ev.time <= watermark
        disp == IF duplicate THEN "exact_duplicate"
               ELSE IF late THEN "late_side_output" ELSE "admitted_to_bar"
        w == ev.time \div BarWidth
        nextMembers == IF disp = "admitted_to_bar"
                       THEN [members EXCEPT ![w] = @ \cup {ev.id}] ELSE members
        newlyFinalized == {win \in DOMAIN members : members[win] # {} /\
                             win \notin finalized /\
                             win * BarWidth + BarWidth <= candidate}
        nextFinalized == finalized \cup newlyFinalized
        barOutputs == {"bar/" \o ToString(win) : win \in newlyFinalized}
        lateOutputs == IF disp = "late_side_output" THEN {"late/" \o ToString(i - 1)} ELSE {}
        nextExact == IF StoreExactIds /\ ~duplicate THEN exactIds \cup {ev.id} ELSE exactIds
    IN RefRun(i + 1, nextMax, Max2(watermark, candidate), nextExact,
              nextMembers, nextFinalized, outputs \cup barOutputs \cup lateOutputs)

FailureFreeOutputs == RefRun(1, 0, 0, {}, [w \in WindowSet |-> {}], {}, {})

RECURSIVE FoldAppend(_, _)
FoldAppend(seq, ids) == IF ids = {} THEN seq
                          ELSE LET e == CHOOSE x \in ids : TRUE
                               IN FoldAppend(Append(seq, e), ids \ {e})

VARIABLES pgNext, kafkaNext, consumerNext, exactIds, disposition, members, maximumTime, watermark,
          finalized, outbox, kafkaOutputs, published, pgBars, ownerEpoch, owner,
          alive, localEpoch, phase, pendingOffset, pendingOwner, pendingBloomHint,
          pendingOutputs, crashes, takeovers, stalePgWrites, staleKafkaWrites

vars == <<pgNext, kafkaNext, consumerNext, exactIds, disposition, members, maximumTime, watermark,
          finalized, outbox, kafkaOutputs, published, pgBars, ownerEpoch, owner,
          alive, localEpoch, phase, pendingOffset, pendingOwner, pendingBloomHint,
          pendingOutputs, crashes, takeovers, stalePgWrites, staleKafkaWrites>>

Init ==
  /\ InitialNextOffset = 0
  /\ pgNext = InitialNextOffset
  /\ kafkaNext = InitialNextOffset
  /\ consumerNext = InitialNextOffset
  /\ exactIds = {}
  /\ disposition = [o \in Offsets |-> "unseen"]
  /\ members = [w \in WindowSet |-> {}]
  /\ maximumTime = 0
  /\ watermark = 0
  /\ finalized = {}
  /\ outbox = {}
  /\ kafkaOutputs = <<>>
  /\ published = {}
  /\ pgBars = [id \in EventIdSet |-> 0]
  /\ ownerEpoch = 1
  /\ owner = "old"
  /\ alive = Actors
  /\ localEpoch = [p \in Actors |-> IF p = "old" THEN 1 ELSE 0]
  /\ phase = [p \in Actors |-> "ready"]
  /\ pendingOffset = [p \in Actors |-> NoPending]
  /\ pendingOwner = [p \in Actors |-> 0]
  /\ pendingBloomHint = [p \in Actors |-> FALSE]
  /\ pendingOutputs = [p \in Actors |-> {}]
  /\ crashes = 0
  /\ takeovers = 0
  /\ stalePgWrites = 0
  /\ staleKafkaWrites = 0

Prepare(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ phase[p] = "ready"
  /\ pgNext < Len(InputLog)
  /\ phase' = [phase EXCEPT ![p] = "prepared"]
  /\ pendingOffset' = [pendingOffset EXCEPT ![p] = pgNext]
  /\ pendingOwner' = [pendingOwner EXCEPT ![p] = localEpoch[p]]
  /\ \E hint \in BOOLEAN : pendingBloomHint' = [pendingBloomHint EXCEPT ![p] = hint]
  /\ UNCHANGED <<pgNext, kafkaNext, consumerNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, published, pgBars, ownerEpoch,
       owner, alive, localEpoch, pendingOutputs, crashes, takeovers, stalePgWrites, staleKafkaWrites>>

PgFenceAllows(p) == ~PgFenceEnabled \/ (p = owner /\ pendingOwner[p] = ownerEpoch)
KafkaFenceAllows(p) == ~KafkaFenceEnabled \/ (p = owner /\ pendingOwner[p] = ownerEpoch)
ExactSaysDuplicate(p, id) == StoreExactIds /\ id \in exactIds
BloomSaysNegative(p, id) == ~pendingBloomHint[p]
SkipExact(p, id) == TrustNegativeBloom /\ BloomSaysNegative(p, id)

DoCheckpoint(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ phase[p] = "prepared"
  /\ pendingOffset[p] = pgNext
  /\ PgFenceAllows(p)
  /\ LET id == IdAt(pendingOffset[p])
         t == TimeAt(pendingOffset[p])
         nextMax == Max2(maximumTime, t)
         candidate == WatermarkFor(nextMax)
         isExactDuplicate == ExactSaysDuplicate(p, id) /\ ~SkipExact(p, id)
         isLate == ~isExactDuplicate /\ t <= watermark
         disp == IF isExactDuplicate THEN "exact_duplicate"
                 ELSE IF isLate THEN "late_side_output" ELSE "admitted_to_bar"
         w == WindowAt(pendingOffset[p])
         newMembers == IF disp = "admitted_to_bar"
                       THEN [members EXCEPT ![w] = @ \cup {id}] ELSE members
         newlyFinalized == {win \in DOMAIN members : members[win] # {} /\
                             win \notin finalized /\
                             win * BarWidth + BarWidth <= candidate}
         barOutputs == {"bar/" \o ToString(win) : win \in newlyFinalized}
         lateOutputs == IF disp = "late_side_output"
                        THEN {"late/" \o ToString(pendingOffset[p])} ELSE {}
         exactNext == IF StoreExactIds /\ ~isExactDuplicate
                      THEN exactIds \cup {id} ELSE exactIds
         barCounts == IF disp = "admitted_to_bar"
                      THEN [pgBars EXCEPT ![id] = @ + 1] ELSE pgBars
         nextOutbox == outbox \cup barOutputs \cup lateOutputs
         wasStale == p # owner \/ pendingOwner[p] # ownerEpoch
     IN
       /\ disposition' = [disposition EXCEPT ![pendingOffset[p]] = disp]
       /\ members' = newMembers
       /\ maximumTime' = nextMax
       /\ watermark' = Max2(watermark, candidate)
       /\ finalized' = finalized \cup newlyFinalized
       /\ outbox' = nextOutbox
       /\ exactIds' = exactNext
       /\ pgBars' = barCounts
       /\ pgNext' = pgNext + 1
       /\ consumerNext' = pgNext + 1
       /\ phase' = [phase EXCEPT ![p] = "afterPG"]
       /\ pendingOffset' = pendingOffset
       /\ pendingOutputs' = [pendingOutputs EXCEPT ![p] = nextOutbox \ published]
       /\ stalePgWrites' = stalePgWrites + IF wasStale THEN 1 ELSE 0
       /\ UNCHANGED <<kafkaNext, kafkaOutputs, published, ownerEpoch, owner, alive,
                    localEpoch, pendingOwner, pendingBloomHint, crashes, takeovers, staleKafkaWrites>>

KafkaTransaction(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ phase[p] = "afterPG"
  /\ KafkaFenceAllows(p)
  /\ LET toSend == pendingOutputs[p]
         appended == FoldAppend(kafkaOutputs, toSend)
         wasStale == p # owner \/ pendingOwner[p] # ownerEpoch
     IN
       /\ kafkaOutputs' = appended
       /\ kafkaNext' = Max2(kafkaNext, pgNext)
       /\ consumerNext' = pgNext
       /\ phase' = [phase EXCEPT ![p] = "afterKafka"]
       /\ staleKafkaWrites' = staleKafkaWrites + IF wasStale THEN 1 ELSE 0
       /\ UNCHANGED <<pgNext, exactIds, disposition, members, maximumTime, watermark,
            finalized, outbox, published, pgBars, ownerEpoch, owner, alive, localEpoch,
            pendingOffset, pendingOwner, pendingBloomHint, pendingOutputs, crashes, takeovers, stalePgWrites>>

MarkOutbox(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ phase[p] = "afterKafka"
  /\ pendingOwner[p] = ownerEpoch
  /\ p = owner
  /\ published' = outbox
  /\ phase' = [phase EXCEPT ![p] = "ready"]
  /\ pendingOffset' = [pendingOffset EXCEPT ![p] = NoPending]
  /\ UNCHANGED <<pgNext, kafkaNext, consumerNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, pgBars, ownerEpoch, owner, alive,
       localEpoch, pendingOwner, pendingBloomHint, pendingOutputs, crashes, takeovers, stalePgWrites, staleKafkaWrites>>

(* Rebalance/takeover bumps the PostgreSQL owner epoch and updates only the new
   process's local lease. The previous process remains alive and may still try. *)
Takeover(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ p # owner
  /\ (takeovers < MaxCrashes \/ owner = NoOwner)
  /\ ownerEpoch' = IF takeovers < MaxCrashes THEN ownerEpoch + 1 ELSE ownerEpoch
  /\ owner' = p
  /\ localEpoch' = [localEpoch EXCEPT ![p] =
       IF takeovers < MaxCrashes THEN ownerEpoch + 1 ELSE ownerEpoch]
  /\ phase' = [phase EXCEPT ![p] =
       IF kafkaNext < pgNext \/ published # outbox THEN "afterPG" ELSE "ready"]
  /\ pendingOffset' = [pendingOffset EXCEPT ![p] = NoPending]
  /\ pendingOwner' = [pendingOwner EXCEPT ![p] =
       IF takeovers < MaxCrashes THEN ownerEpoch + 1 ELSE ownerEpoch]
  /\ pendingBloomHint' = [pendingBloomHint EXCEPT ![p] = FALSE]
  /\ pendingOutputs' = [pendingOutputs EXCEPT ![p] =
       IF kafkaNext < pgNext THEN outbox \ published ELSE {}]
  /\ takeovers' = Min2(takeovers + 1, MaxCrashes)
  /\ consumerNext' = kafkaNext
  /\ UNCHANGED <<pgNext, kafkaNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, published, pgBars, alive, crashes,
       stalePgWrites, staleKafkaWrites>>

Crash(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ crashes < MaxCrashes
  /\ alive' = alive \ {p}
  /\ owner' = IF p = owner THEN NoOwner ELSE owner
  /\ crashes' = crashes + 1
  /\ phase' = [phase EXCEPT ![p] = "down"]
  /\ pendingOffset' = [pendingOffset EXCEPT ![p] = NoPending]
  /\ consumerNext' = IF p = owner THEN kafkaNext ELSE consumerNext
  /\ UNCHANGED <<pgNext, kafkaNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, published, pgBars, ownerEpoch,
       localEpoch, pendingOwner, pendingBloomHint, pendingOutputs, takeovers, stalePgWrites, staleKafkaWrites>>

Restart(p) ==
  /\ p \in Actors
  /\ p \notin alive
  /\ alive' = alive \cup {p}
  /\ owner' = IF owner = NoOwner THEN p ELSE owner
  /\ ownerEpoch' = IF owner = NoOwner THEN ownerEpoch + 1 ELSE ownerEpoch
  /\ phase' = [phase EXCEPT ![p] =
       IF owner = NoOwner /\ (kafkaNext < pgNext \/ published # outbox)
       THEN "afterPG" ELSE "ready"]
  /\ localEpoch' = [localEpoch EXCEPT ![p] = IF owner = NoOwner THEN ownerEpoch + 1 ELSE 0]
  /\ pendingOwner' = [pendingOwner EXCEPT ![p] = IF owner = NoOwner THEN ownerEpoch + 1 ELSE 0]
  /\ pendingOutputs' = [pendingOutputs EXCEPT ![p] =
       IF owner = NoOwner /\ kafkaNext < pgNext THEN outbox \ published ELSE {}]
  /\ consumerNext' = IF owner = NoOwner THEN kafkaNext ELSE consumerNext
  /\ UNCHANGED <<pgNext, kafkaNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, published, pgBars,
       pendingOffset, pendingBloomHint, crashes, takeovers, stalePgWrites,
       staleKafkaWrites>>

Reconcile(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ p = owner
  /\ phase[p] = "afterPG"
  /\ kafkaNext = pgNext
  /\ published # outbox
  /\ published' = outbox
  /\ phase' = [phase EXCEPT ![p] = "ready"]
  /\ consumerNext' = pgNext
  /\ UNCHANGED <<pgNext, kafkaNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, pgBars, ownerEpoch, owner, alive,
       localEpoch, pendingOffset, pendingOwner, pendingBloomHint, pendingOutputs, crashes,
       takeovers, stalePgWrites, staleKafkaWrites>>

(* An abortable Kafka transaction leaves PostgreSQL's checkpoint/outbox durable
   while Kafka's committed group offset remains behind. Abort and rewind the
   volatile consumer position before startup-style outbox reconciliation. *)
AbortAndRewind(p) ==
  /\ p \in Actors
  /\ p \in alive
  /\ p = owner
  /\ phase[p] = "afterPG"
  /\ kafkaNext < pgNext
  /\ consumerNext' = kafkaNext
  /\ UNCHANGED <<pgNext, kafkaNext, exactIds, disposition, members, maximumTime,
       watermark, finalized, outbox, kafkaOutputs, published, pgBars, ownerEpoch,
       owner, alive, localEpoch, phase, pendingOffset, pendingOwner,
       pendingBloomHint, pendingOutputs, crashes, takeovers, stalePgWrites,
       staleKafkaWrites>>

RecoveryReady ==
  /\ owner \in Actors
  /\ owner \in alive
  /\ phase[owner] = "ready"
  /\ pgNext = Len(InputLog)
  /\ kafkaNext = pgNext
  /\ published = outbox
  /\ UNCHANGED vars

Completed ==
  owner \in Actors /\ owner \in alive /\ phase[owner] = "ready" /\
  pgNext = Len(InputLog) /\ kafkaNext = pgNext /\ published = outbox

OutputIdUniverse ==
  {"bar/" \o ToString(w) : w \in WindowSet} \cup
  {"late/" \o ToString(o) : o \in Offsets}

OutputCount(e) == Cardinality({i \in 1..Len(kafkaOutputs) : kafkaOutputs[i] = e})

ExactlyOnceStyleAtQuiescence ==
  Completed =>
    /\ \A e \in OutputIdUniverse :
         OutputCount(e) = IF e \in FailureFreeOutputs THEN 1 ELSE 0
    /\ \A o \in Offsets :
         (o < pgNext) = (disposition[o] \in DispositionNames)
    /\ \A id \in EventIdSet : pgBars[id] <= 1

Next ==
  \E p \in Actors : Prepare(p) \/ DoCheckpoint(p) \/ KafkaTransaction(p) \/
                         MarkOutbox(p) \/ Takeover(p) \/ Crash(p) \/ Restart(p) \/
                         Reconcile(p) \/ AbortAndRewind(p)
  \/ RecoveryReady

Spec == Init /\ [][Next]_vars
FairSpec == Spec
  /\ WF_vars(\E p \in Actors : Prepare(p) \/ DoCheckpoint(p) \/
                                KafkaTransaction(p) \/ MarkOutbox(p) \/ Reconcile(p) \/
                                AbortAndRewind(p))
  /\ WF_vars(\E p \in Actors : Takeover(p) \/ Restart(p))

DispositionDomain ==
  \A o \in Offsets : (o < pgNext => disposition[o] \in DispositionNames)

EveryCheckpointedOffsetHasOneDisposition ==
  \A o \in Offsets : (o < pgNext) = (disposition[o] \in DispositionNames)

NoOccurrenceDoubleCount == \A id \in EventIdSet : pgBars[id] <= 1

NoStalePgCommit == stalePgWrites = 0
NoStaleKafkaCommit == staleKafkaWrites = 0

BarMembershipUnique ==
  \A w \in DOMAIN members : Cardinality(members[w]) =
      Cardinality({id \in members[w] : pgBars[id] = 1})

ReadCommittedOutputsAtMostOnce ==
  \A e \in {kafkaOutputs[i] : i \in 1..Len(kafkaOutputs)} :
    Cardinality({i \in 1..Len(kafkaOutputs) : kafkaOutputs[i] = e}) <= 1

ReadCommittedOutputsMatchFailureFreeRun ==
  Completed => {kafkaOutputs[i] : i \in 1..Len(kafkaOutputs)} = FailureFreeOutputs

OutputIntentDurable == published \subseteq outbox
CheckpointMonotone == pgNext >= InitialNextOffset
ConsumerPositionWithinDurableFrontiers == kafkaNext <= consumerNext /\ consumerNext <= pgNext
RecoveryProgress == (owner \in Actors /\ phase[owner] = "afterPG" /\ kafkaNext < pgNext) ~> (kafkaNext = pgNext)
Termination == (pgNext = Len(InputLog)) ~> (kafkaNext = Len(InputLog) /\ published = outbox)

=============================================================================
