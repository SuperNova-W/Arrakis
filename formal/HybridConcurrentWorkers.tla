-------------------------- MODULE HybridConcurrentWorkers --------------------------
EXTENDS Naturals, FiniteSets, Sequences, TLC

CONSTANTS RecordCount, QueueCapacity, AllowOutOfOrder

Partitions == {0, 1}
Workers == {"worker-0", "worker-1"}
NoCommitterWork == 2
NoRecord == [partition |-> 0 - 1, offset |-> 0 - 1, epoch |-> 0 - 1]
NoEpoch == 0 - 1
WorkerFor(p) == IF p = 0 THEN "worker-0" ELSE "worker-1"
RecordOffsets == 0..(RecordCount - 1)
Epochs == {0, 1}
NextEpoch(epoch) == IF epoch = 0 THEN 1 ELSE 0

ASSUME RecordCount \in Nat \ {0}
ASSUME QueueCapacity \in Nat \ {0}
ASSUME AllowOutOfOrder \in BOOLEAN

VARIABLES assignmentEpoch, delivered, workerQueues, retained, paused,
          processed, processedEpochs, committed, committedEpochs, kafkaOutputs,
          committerBusy, committerEpoch

vars == <<assignmentEpoch, delivered, workerQueues, retained, paused,
          processed, processedEpochs, committed, committedEpochs, kafkaOutputs,
          committerBusy, committerEpoch>>

EmptyQueues == [w \in Workers |-> <<>>]
EmptyPartitionSeq == [p \in Partitions |-> <<>>]
EmptyRetained == [p \in Partitions |-> NoRecord]

Init ==
  /\ assignmentEpoch = 0
  /\ delivered = [p \in Partitions |-> 0]
  /\ workerQueues = EmptyQueues
  /\ retained = EmptyRetained
  /\ paused = {}
  /\ processed = EmptyPartitionSeq
  /\ processedEpochs = EmptyPartitionSeq
  /\ committed = [p \in Partitions |-> 0]
  /\ committedEpochs = EmptyPartitionSeq
  /\ kafkaOutputs = EmptyPartitionSeq
  /\ committerBusy = NoCommitterWork
  /\ committerEpoch = NoEpoch

Poll(p) ==
  /\ p \in Partitions
  /\ p \notin paused
  /\ delivered[p] < RecordCount
  /\ LET item == [partition |-> p, offset |-> delivered[p],
                   epoch |-> assignmentEpoch]
     IN
       IF Len(workerQueues[WorkerFor(p)]) < QueueCapacity
       THEN
         /\ workerQueues' = [workerQueues EXCEPT
              ![WorkerFor(p)] = Append(@, item)]
         /\ retained' = retained
         /\ paused' = paused
       ELSE
         /\ retained[p] \in {NoRecord}
         /\ workerQueues' = workerQueues
         /\ retained' = [retained EXCEPT ![p] = item]
         /\ paused' = paused \cup {p}
  /\ delivered' = [delivered EXCEPT ![p] = @ + 1]
  /\ UNCHANGED <<assignmentEpoch, processed, processedEpochs, committed,
                 committedEpochs, kafkaOutputs, committerBusy, committerEpoch>>

DrainRetained(p) ==
  /\ p \in Partitions
  /\ retained[p] \notin {NoRecord}
  /\ Len(workerQueues[WorkerFor(p)]) < QueueCapacity
  /\ workerQueues' = [workerQueues EXCEPT
       ![WorkerFor(p)] = Append(@, retained[p])]
  /\ retained' = [retained EXCEPT ![p] = NoRecord]
  /\ paused' = paused \ {p}
  /\ UNCHANGED <<assignmentEpoch, delivered, processed, processedEpochs,
                 committed, committedEpochs, kafkaOutputs, committerBusy,
                 committerEpoch>>

Process(w) ==
  /\ w \in Workers
  /\ Len(workerQueues[w]) > 0
  /\ LET selected == IF AllowOutOfOrder
                       THEN workerQueues[w][Len(workerQueues[w])]
                       ELSE Head(workerQueues[w])
         rest == IF AllowOutOfOrder
                 THEN SubSeq(workerQueues[w], 1, Len(workerQueues[w]) - 1)
                 ELSE Tail(workerQueues[w])
     IN
       /\ workerQueues' = [workerQueues EXCEPT ![w] = rest]
       /\ processed' = [processed EXCEPT
            ![selected.partition] = Append(@, selected.offset)]
       /\ processedEpochs' = [processedEpochs EXCEPT
            ![selected.partition] = Append(@, selected.epoch)]
  /\ UNCHANGED <<assignmentEpoch, delivered, retained, paused, committed,
                 committedEpochs, kafkaOutputs, committerBusy, committerEpoch>>

BeginCommit(p) ==
  /\ p \in Partitions
  /\ committerBusy = NoCommitterWork
  /\ Len(processed[p]) > committed[p]
  /\ committerBusy' = p
  /\ committerEpoch' = processedEpochs[p][committed[p] + 1]
  /\ UNCHANGED <<assignmentEpoch, delivered, workerQueues, retained, paused,
                 processed, processedEpochs, committed, committedEpochs,
                 kafkaOutputs>>

FinishCommit(p) ==
  /\ p \in Partitions
  /\ committerBusy = p
  /\ committerEpoch = assignmentEpoch
  /\ Len(processed[p]) > committed[p]
  /\ kafkaOutputs' = [kafkaOutputs EXCEPT
       ![p] = Append(@, processed[p][committed[p] + 1])]
  /\ committedEpochs' = [committedEpochs EXCEPT
       ![p] = Append(@, committerEpoch)]
  /\ committed' = [committed EXCEPT ![p] = @ + 1]
  /\ committerBusy' = NoCommitterWork
  /\ committerEpoch' = NoEpoch
  /\ UNCHANGED <<assignmentEpoch, delivered, workerQueues, retained, paused,
                 processed, processedEpochs>>

DiscardStaleCommit(p) ==
  /\ p \in Partitions
  /\ committerBusy = p
  /\ committerEpoch # assignmentEpoch
  /\ committerBusy' = NoCommitterWork
  /\ committerEpoch' = NoEpoch
  /\ UNCHANGED <<assignmentEpoch, delivered, workerQueues, retained, paused,
                 processed, processedEpochs, committed, committedEpochs,
                 kafkaOutputs>>

Rebalance ==
  /\ assignmentEpoch \in Epochs
  /\ assignmentEpoch' = NextEpoch(assignmentEpoch)
  /\ delivered' = committed
  /\ workerQueues' = EmptyQueues
  /\ retained' = EmptyRetained
  /\ paused' = {}
  /\ processed' = [p \in Partitions |-> SubSeq(processed[p], 1, committed[p])]
  /\ processedEpochs' = [p \in Partitions |->
       SubSeq(processedEpochs[p], 1, committed[p])]
  /\ UNCHANGED <<committed, committedEpochs, kafkaOutputs, committerBusy,
                 committerEpoch>>

Next ==
  \/ \E p \in Partitions : Poll(p)
  \/ \E p \in Partitions : DrainRetained(p)
  \/ \E w \in Workers : Process(w)
  \/ \E p \in Partitions : BeginCommit(p)
  \/ \E p \in Partitions : FinishCommit(p)
  \/ \E p \in Partitions : DiscardStaleCommit(p)
  \/ Rebalance
  \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars

PerPartitionProcessingOrder ==
  \A p \in Partitions :
    \A i \in 1..Len(processed[p]) : processed[p][i] = i - 1

OnlyDeliveredRecordsAreProcessed ==
  \A p \in Partitions :
    \A i \in 1..Len(processed[p]) : processed[p][i] < delivered[p]

CommitDoesNotPassProcessedFrontier ==
  \A p \in Partitions : committed[p] <= Len(processed[p])

CommittedOutputsAreOrdered ==
  \A p \in Partitions :
    \A i \in 1..Len(kafkaOutputs[p]) : kafkaOutputs[p][i] = i - 1

CommitterSerializesTransactions ==
  committerBusy = NoCommitterWork \/ committerBusy \in Partitions

WorkerQueuesStayBounded ==
  \A w \in Workers : Len(workerQueues[w]) <= QueueCapacity

OneRetainedRecordPerPartition ==
  \A p \in Partitions :
    retained[p] \in {NoRecord} \cup
      [partition : {p}, offset : RecordOffsets, epoch : Epochs]

PausedMatchesRetainedRecords ==
  paused = {p \in Partitions : retained[p] \notin {NoRecord}}

CommitsUseCapturedAssignmentMetadata ==
  \A p \in Partitions :
    /\ Len(committedEpochs[p]) = committed[p]
    /\ \A i \in 1..committed[p] :
         committedEpochs[p][i] = processedEpochs[p][i]

IndependentPartitionProgress ==
  \A p \in Partitions : committed[p] <= delivered[p]

====================================================================================
