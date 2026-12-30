---- MODULE CommandStreamRefinement ----
EXTENDS Naturals, Sequences, FiniteSets, TLC

(*
  Independent finite projections of an ordered stream. Serial observations are
  the concatenation of published and pending records, the binding and parameters
  at each draw, the constants read by that shader, and the bytes at GPU use.
  No change to doorbell progress, visibility scopes or completion ordering.
  Existing ring models cover the queue protocol. Here a slot is a whole aligned
  slice. Native tests cover byte arithmetic, actual capacities and failure paths.
*)
CONSTANT Mutation
VARIABLES lane, s
vars == <<lane, s>>
Bits == {0, 1}
Regs == {1, 2}
Zeros == [i \in Regs |-> 0]
Slots == {1, 2}
Init ==
  \/ /\ lane = "Mapping"
     /\ s = [phase |-> "Open", aliases |-> 0, reserved |-> FALSE, installed |-> FALSE,
             stale |-> FALSE, capture |-> FALSE, stamped |-> FALSE, pendingGpu |-> FALSE,
             original |-> TRUE, oldStamp |-> FALSE]
  \/ /\ lane = "Prefix"
     /\ s = [first |-> TRUE, group |-> FALSE, cuts |-> 0, bad |-> FALSE,
             cpuStreak |-> 0, serial |-> <<>>, sent |-> <<>>, pending |-> <<>>]
  \/ /\ lane = "Repeat"
     /\ s = [valid |-> FALSE, binding |-> 0, cached |-> 0, base |-> 0, bad |-> FALSE]
  \/ /\ lane = "Constants"
     /\ s = [cpu |-> Zeros, gpu |-> Zeros, dirty |-> {}, observed |-> {}]
  \/ /\ lane = "UpBindings"
     /\ s = [live |-> Regs, saved |-> {}, serial |-> Regs, selection |-> {}]
  \/ /\ lane \in {"Slab", "UP"}
     /\ s = [active |-> 0, head |-> 1, bytes |-> Zeros, refs |-> <<>>, bad |-> FALSE]

(* A packed replacement can be mapped while admission captures the original.
   A later stamp names the old backing until the GPU retires its use. An
   unpacked candidate can fail after one of two mappings. Both cases must
   leave the old backing and the address budget intact on a failed attempt. *)
Mapping ==
  /\ lane = "Mapping"
  /\ \/ /\ s.phase = "Open"
        /\ s' = [s EXCEPT !.phase = "Prepare", !.reserved = TRUE]
     \/ /\ s.phase = "Prepare" /\ s.aliases < 2
        /\ s' = [s EXCEPT !.aliases = @ + 1]
     \/ /\ s.phase = "Prepare"
        /\ s' = [s EXCEPT !.stale = TRUE]
     \/ /\ s.phase = "Prepare"
        /\ LET install == s.aliases = 2 /\ (~s.stale \/ Mutation = "StaleMapping")
           IN s' = [s EXCEPT !.phase = IF install THEN "Live" ELSE "Aborted",
                      !.installed = install \/ Mutation = "EarlyInstall",
                      !.aliases = IF install THEN @ ELSE 0, !.reserved = install,
                      !.original = ~install \/ s.capture \/ s.oldStamp]
     \/ /\ s.phase \in {"Open", "Prepare"} /\ ~s.capture /\ ~s.stamped
        /\ s' = [s EXCEPT !.capture = TRUE]
     \/ /\ s.capture /\ ~s.stamped
        /\ s' = [s EXCEPT !.stamped = TRUE, !.pendingGpu = TRUE,
                 !.oldStamp = ~s.installed \/ Mutation # "LoseLateStamp"]
     \/ /\ s.capture /\ s.stamped
        /\ s' = [s EXCEPT !.capture = FALSE]
     \/ /\ s.pendingGpu
        /\ s' = [s EXCEPT !.pendingGpu = FALSE, !.oldStamp = FALSE]
     \/ /\ s.installed /\ ~s.capture /\ ~s.oldStamp
        /\ s' = [s EXCEPT !.original = FALSE]
MappingSound == lane # "Mapping" \/
  /\ s.installed = (s.phase = "Live")
  /\ (s.installed => ~s.stale /\ s.aliases = 2)
  /\ s.reserved = (s.phase \in {"Prepare", "Live"})
  /\ (~s.reserved => s.aliases = 0)
  /\ ((~s.installed \/ s.capture \/ s.pendingGpu) => s.original)

Prefix ==
  /\ lane = "Prefix"
  /\ \/ /\ s.serial = <<>> /\ s.cpuStreak < 2
        /\ s' = [s EXCEPT !.cpuStreak = @ + 1]
     \/ /\ s.serial = <<>> /\ s.cpuStreak > 0
        /\ s' = [s EXCEPT !.cpuStreak = 0]
     \/ /\ Len(s.serial) < 5
        /\ \E r \in Bits, idle \in BOOLEAN :
             LET allowCpu == s.cpuStreak < 2 \/ Mutation = "IgnoreCpuBound"
                 cut == (s.first \/ Mutation = "EveryWriter") /\ idle /\ allowCpu /\
                        Len(s.pending) = 1 /\ (~s.group \/ Mutation = "SplitGroup")
             IN s' = [s EXCEPT
               !.serial = Append(@, r),
               !.bad = @ \/ (cut /\ s.group) \/ (cut /\ s.cpuStreak >= 2),
               !.cuts = IF cut THEN @ + 1 ELSE @, !.first = @ /\ ~cut,
               !.sent = IF cut THEN @ \o s.pending ELSE @,
               !.pending = IF cut THEN <<r>> ELSE Append(@, r)]
     \/ s' = [s EXCEPT !.group = ~@]
     \/ s' = [s EXCEPT !.sent = @ \o s.pending, !.pending = <<>>,
                       !.first = FALSE, !.group = FALSE]
PrefixSound == lane # "Prefix" \/
  (s.serial = s.sent \o s.pending /\ ~s.bad /\ s.cuts <= 1)

Repeat ==
  /\ lane = "Repeat"
  /\ \/ s' = [s EXCEPT !.binding = 1 - @, !.valid = Mutation = "StaleBinding"]
     \/ \E base \in Bits, safe \in BOOLEAN :
          LET reuse == s.valid /\ safe
              binding == IF reuse THEN s.cached ELSE s.binding
              actual == IF reuse /\ Mutation = "StaleBase" THEN s.base ELSE base
          IN s' = [s EXCEPT !.cached = binding, !.valid = safe, !.base = actual,
                            !.bad = binding # s.binding \/ actual # base]
DrawSound == lane # "Repeat" \/ ~s.bad

Constants ==
  /\ lane = "Constants"
  /\ \/ \E i \in Regs : s' = [s EXCEPT !.cpu[i] = 1 - @, !.dirty = @ \cup {i},
                                      !.observed = {}]
     \/ \E live \in SUBSET Regs, accepted \in BOOLEAN :
          LET emit == s.dirty \cap live # {}
          IN s' = [s EXCEPT
            !.gpu = IF emit /\ accepted THEN s.cpu ELSE @,
            !.dirty = IF (emit /\ accepted) \/ Mutation = "DropDirty" THEN {} ELSE @,
            !.observed = IF accepted THEN live ELSE {}]
ConstantsSound == lane # "Constants" \/ \A i \in s.observed : s.cpu[i] = s.gpu[i]

Backing ==
  /\ lane \in {"Slab", "UP"}
  /\ \/ /\ Len(s.refs) < 3
        /\ \E slot \in Slots, value \in Bits, accept \in BOOLEAN :
             LET free == \A i \in 1..Len(s.refs) : s.refs[i].slot # slot
                 direct == IF lane = "UP"
                           THEN slot = s.head /\ (free \/ Mutation = "EarlyRetire")
                           ELSE slot # s.active /\ (free \/ Mutation = "OverwriteSlab")
                 chosen == IF direct THEN slot ELSE 0
             IN s' = [s EXCEPT
               !.bytes[slot] = IF direct THEN value ELSE @,
               !.active = IF accept /\ lane = "Slab" THEN chosen ELSE @,
               !.head = IF accept /\ direct /\ lane = "UP" THEN 3 - @ ELSE @,
               !.refs = IF accept THEN Append(@, [slot |-> chosen, expected |-> value])
                        ELSE @]
     \/ /\ s.refs # <<>>
        /\ LET r == Head(s.refs)
           IN s' = [s EXCEPT !.refs = Tail(@),
                             !.bad = IF r.slot = 0 THEN FALSE ELSE s.bytes[r.slot] # r.expected]
BackingSound == lane \notin {"Slab", "UP"} \/ ~s.bad

(* Slot 1 abstracts the stream-0 tuple, slot 2 the index binding. Explicit
   StateBlock setters can record nulls. The implicit UP reset affects only
   live state and does not enter the selection applied by a later Apply. *)
UpBindings ==
  /\ lane = "UpBindings"
  /\ \/ \E indexed \in BOOLEAN, accepted \in BOOLEAN :
          LET clear == IF accepted THEN (IF indexed THEN Regs ELSE {1}) ELSE {}
          IN s' = [s EXCEPT !.serial = @ \ clear,
                            !.live = IF Mutation = "KeepUp" THEN @ ELSE @ \ clear,
                            !.saved = IF Mutation = "RecordUp" THEN @ \cup clear ELSE @]
     \/ \E bound \in SUBSET Regs : s' = [s EXCEPT !.live = bound, !.serial = bound]
     \/ \E selected \in SUBSET Regs : s' = [s EXCEPT !.saved = selected, !.selection = selected]
     \/ s' = [s EXCEPT !.live = @ \ s.saved, !.serial = @ \ s.selection]
UpBindingsSound == lane # "UpBindings" \/ s.live = s.serial

Next == UNCHANGED lane /\ (Mapping \/ Prefix \/ Repeat \/ Constants \/ Backing \/ UpBindings)
Spec == Init /\ [][Next]_vars
====
