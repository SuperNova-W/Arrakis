----------------------------- MODULE HybridCheckpointBatch -----------------------------
EXTENDS Naturals, FiniteSets, Sequences, TLC

CONSTANTS BatchSize, IgnoreIntraBatchDedup, MaxCrashes

InputIds == <<"A", "A", "B">>
EventIds == {InputIds[i] : i \in 1..Len(InputIds)}
Offsets == 0..(Len(InputIds) - 1)
DispositionNames == {"admitted_to_bar", "exact_duplicate"}
NoDisposition == "unseen"
OutputId(id) == "bar/" \o id

ASSUME BatchSize \in {2, 3}
ASSUME IgnoreIntraBatchDedup \in BOOLEAN
ASSUME MaxCrashes \in Nat

RECURSIVE AppendAll(_, _)
AppendAll(prefix, suffix) ==
  IF Len(suffix) = 0 THEN prefix
  ELSE AppendAll(Append(prefix, Head(suffix)), Tail(suffix))

RECURSIVE AppendUnpublished(_, _, _)
AppendUnpublished(prefix, candidates, publishedIds) ==
  IF Len(candidates) = 0 THEN prefix
  ELSE LET candidate == Head(candidates)
       IN AppendUnpublished(
            IF candidate \in publishedIds THEN prefix
            ELSE Append(prefix, candidate),
            Tail(candidates), publishedIds)

SequenceSet(sequence) == {sequence[i] : i \in 1..Len(sequence)}
OutputCount(sequence, outputId) ==
  Cardinality({i \in 1..Len(sequence) : sequence[i] = outputId})

VARIABLES pgNext, kafkaNext, localNext, phase, buffer, batchIds,
          pendingBars, pendingOutputs, durableIds, pgBars, disposition,
          outbox, kafkaOutputs, published, crashes

vars == <<pgNext, kafkaNext, localNext, phase, buffer, batchIds,
          pendingBars, pendingOutputs, durableIds, pgBars, disposition,
          outbox, kafkaOutputs, published, crashes>>

Init ==
  /\ pgNext = 0
  /\ kafkaNext = 0
  /\ localNext = 0
  /\ phase = "reading"
  /\ buffer = <<>>
  /\ batchIds = {}
  /\ pendingBars = [id \in EventIds |-> 0]
  /\ pendingOutputs = <<>>
  /\ durableIds = {}
  /\ pgBars = [id \in EventIds |-> 0]
  /\ disposition = [o \in Offsets |-> NoDisposition]
  /\ outbox = <<>>
  /\ kafkaOutputs = <<>>
  /\ published = {}
  /\ crashes = 0

Read ==
  /\ phase = "reading"
  /\ localNext < Len(InputIds)
  /\ Len(buffer) < BatchSize
  /\ LET id == InputIds[localNext + 1]
         duplicate == id \in durableIds \/
           (~IgnoreIntraBatchDedup /\ id \in batchIds)
         decision == IF duplicate THEN "exact_duplicate" ELSE "admitted_to_bar"
     IN
       /\ buffer' = Append(buffer,
            [offset |-> localNext, id |-> id, disposition |-> decision])
       /\ localNext' = localNext + 1
       /\ batchIds' = IF duplicate THEN batchIds ELSE batchIds \cup {id}
       /\ pendingBars' = IF duplicate THEN pendingBars
            ELSE [pendingBars EXCEPT ![id] = @ + 1]
       /\ pendingOutputs' = IF duplicate THEN pendingOutputs
            ELSE Append(pendingOutputs, OutputId(id))
       /\ UNCHANGED <<pgNext, kafkaNext, phase, durableIds, pgBars,
            disposition, outbox, kafkaOutputs, published, crashes>>

CommitPostgres ==
  /\ phase = "reading"
  /\ Len(buffer) > 0
  /\ (Len(buffer) >= BatchSize \/ localNext = Len(InputIds))
  /\ pgNext' = localNext
  /\ durableIds' = durableIds \cup batchIds
  /\ pgBars' = [id \in EventIds |-> pgBars[id] + pendingBars[id]]
  /\ disposition' = [o \in Offsets |->
       IF o < pgNext THEN disposition[o]
       ELSE IF o < localNext THEN buffer[o - pgNext + 1].disposition
       ELSE NoDisposition]
  /\ outbox' = AppendAll(outbox, pendingOutputs)
  /\ phase' = "pgAhead"
  /\ buffer' = <<>>
  /\ batchIds' = {}
  /\ pendingBars' = [id \in EventIds |-> 0]
  /\ pendingOutputs' = <<>>
  /\ UNCHANGED <<kafkaNext, localNext, kafkaOutputs, published, crashes>>

KafkaTransaction ==
  /\ phase = "pgAhead"
  /\ kafkaNext < pgNext
  /\ kafkaOutputs' = AppendUnpublished(kafkaOutputs, outbox, published)
  /\ kafkaNext' = pgNext
  /\ phase' = "kafkaDone"
  /\ UNCHANGED <<pgNext, localNext, buffer, batchIds, pendingBars,
       pendingOutputs, durableIds, pgBars, disposition, outbox, published,
       crashes>>

MarkOutbox ==
  /\ phase = "kafkaDone"
  /\ kafkaNext = pgNext
  /\ published' = SequenceSet(outbox)
  /\ phase' = "reading"
  /\ localNext' = pgNext
  /\ UNCHANGED <<pgNext, kafkaNext, buffer, batchIds, pendingBars,
       pendingOutputs, durableIds, pgBars, disposition, outbox, kafkaOutputs,
       crashes>>

Crash ==
  /\ crashes < MaxCrashes
  /\ phase \in {"reading", "pgAhead", "kafkaDone", "recovery"}
  /\ crashes' = crashes + 1
  /\ IF phase = "reading"
       THEN /\ phase' = "reading"
            /\ localNext' = pgNext
       ELSE /\ phase' = "recovery"
            /\ localNext' = pgNext
  /\ buffer' = <<>>
  /\ batchIds' = {}
  /\ pendingBars' = [id \in EventIds |-> 0]
  /\ pendingOutputs' = <<>>
  /\ UNCHANGED <<pgNext, kafkaNext, durableIds, pgBars, disposition,
       outbox, kafkaOutputs, published>>

Recover ==
  /\ phase = "recovery"
  /\ IF kafkaNext < pgNext
       THEN /\ kafkaOutputs' = AppendUnpublished(kafkaOutputs, outbox, published)
            /\ kafkaNext' = pgNext
       ELSE /\ UNCHANGED <<kafkaOutputs, kafkaNext>>
  /\ phase' = "kafkaDone"
  /\ UNCHANGED <<pgNext, localNext, buffer, batchIds, pendingBars,
       pendingOutputs, durableIds, pgBars, disposition, outbox, published,
       crashes>>

Completed ==
  /\ phase = "reading"
  /\ pgNext = Len(InputIds)
  /\ localNext = pgNext
  /\ kafkaNext = pgNext
  /\ published = SequenceSet(outbox)

Quiescent ==
  /\ Completed
  /\ UNCHANGED vars

Next == Read \/ CommitPostgres \/ KafkaTransaction \/ MarkOutbox \/ Crash \/ Recover \/ Quiescent
Spec == Init /\ [][Next]_vars

NoOccurrenceDoubleCount == \A id \in EventIds : pgBars[id] <= 1
EveryCheckpointedOffsetHasDisposition ==
  \A o \in Offsets : (o < pgNext) = (disposition[o] \in DispositionNames)
NoUncommittedDisposition ==
  \A o \in Offsets : (o >= pgNext) => disposition[o] = NoDisposition
ReadCommittedOutputsAtMostOnce ==
  \A id \in SequenceSet(kafkaOutputs) : OutputCount(kafkaOutputs, id) <= 1
CompletedMatchesFailureFreeFold ==
  Completed =>
    /\ \A id \in EventIds : pgBars[id] = 1
    /\ \A id \in EventIds : OutputCount(outbox, OutputId(id)) = 1
    /\ kafkaOutputs = outbox

=============================================================================
