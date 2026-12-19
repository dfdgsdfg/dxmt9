---- MODULE DirectBindingShadowRefinement ----
(*
 * Refinement model for dxmt9::direct_wire::DirectBindingShadow
 * (src/dxmt9/metal/dxmt9_direct_binding_shadow.hpp).
 *
 * Models per-pass encoder shadow invalidation, SetBuffer / SetOffset / Skip
 * transitions for stream0 & constant buffers, texture/PSO shadow dedup, and
 * DrawUP stream-0 invalidation against an uncached Metal pass reference.
 *)
EXTENDS Integers

CONSTANT Mode
ASSUME Mode \in {"Normal", "StalePassReopen", "StaleUpStream0"}

Handles == {"Null", "B1", "B2"}
StreamHandles == {"Null", "B1", "B2", "UP"}
RefStreamHandles == {"Unbound", "Null", "B1", "B2", "UP"}
RefHandles == {"Unbound", "Null", "B1", "B2"}
Offsets == {0, 1}
Psos == {"Null", "P1", "P2"}
RefPsos == {"Unbound", "P1", "P2"}
Texs == {"Null", "X1", "X2"}
RefTexs == {"Unbound", "Null", "X1", "X2"}

VARIABLE s

Init ==
  s = [
    passOpen |-> FALSE,
    pso |-> "Null",
    s0Valid |-> FALSE,
    s0H |-> "Null",
    s0Off |-> 0,
    cValid |-> FALSE,
    cH |-> "Null",
    cOff |-> 0,
    texValid |-> FALSE,
    texH |-> "Null",
    refPso |-> "Unbound",
    refS0H |-> "Unbound",
    refS0Off |-> 0,
    refCH |-> "Unbound",
    refCOff |-> 0,
    refTexH |-> "Unbound",
    nullOffsetIssued |-> FALSE,
    drawMismatch |-> FALSE
  ]

TypeOK ==
  /\ s.passOpen \in BOOLEAN
  /\ s.pso \in Psos
  /\ s.s0Valid \in BOOLEAN
  /\ s.s0H \in StreamHandles
  /\ s.s0Off \in Offsets
  /\ s.cValid \in BOOLEAN
  /\ s.cH \in Handles
  /\ s.cOff \in Offsets
  /\ s.texValid \in BOOLEAN
  /\ s.texH \in Texs
  /\ s.refPso \in RefPsos
  /\ s.refS0H \in RefStreamHandles
  /\ s.refS0Off \in Offsets
  /\ s.refCH \in RefHandles
  /\ s.refCOff \in Offsets
  /\ s.refTexH \in RefTexs
  /\ s.nullOffsetIssued \in BOOLEAN
  /\ s.drawMismatch \in BOOLEAN

OpenPass ==
  /\ ~s.passOpen
  /\ IF Mode = "StalePassReopen"
       THEN s' = [s EXCEPT
         !.passOpen = TRUE,
         !.refPso = "Unbound",
         !.refS0H = "Unbound",
         !.refS0Off = 0,
         !.refCH = "Unbound",
         !.refCOff = 0,
         !.refTexH = "Unbound"
       ]
       ELSE s' = [s EXCEPT
         !.passOpen = TRUE,
         !.pso = "Null",
         !.s0Valid = FALSE,
         !.s0H = "Null",
         !.s0Off = 0,
         !.cValid = FALSE,
         !.cH = "Null",
         !.cOff = 0,
         !.texValid = FALSE,
         !.texH = "Null",
         !.refPso = "Unbound",
         !.refS0H = "Unbound",
         !.refS0Off = 0,
         !.refCH = "Unbound",
         !.refCOff = 0,
         !.refTexH = "Unbound"
       ]

ClosePass ==
  /\ s.passOpen
  /\ s' = [s EXCEPT
       !.passOpen = FALSE,
       !.refPso = "Unbound",
       !.refS0H = "Unbound",
       !.refS0Off = 0,
       !.refCH = "Unbound",
       !.refCOff = 0,
       !.refTexH = "Unbound"
     ]

BindPsoAndDraw(p) ==
  /\ s.passOpen
  /\ p \in {"P1", "P2"}
  /\ LET skip == (s.pso = p)
         nextRef == IF skip THEN s.refPso ELSE p
         mismatch == (nextRef /= p)
     IN s' = [s EXCEPT
          !.pso = p,
          !.refPso = nextRef,
          !.drawMismatch = s.drawMismatch \/ mismatch
        ]

BindStream0AndDraw(h, off) ==
  /\ s.passOpen
  /\ h \in Handles
  /\ off \in Offsets
  /\ LET action ==
           IF s.s0Valid /\ s.s0H = h /\ s.s0Off = off THEN "Skip"
           ELSE IF s.s0Valid /\ s.s0H = h /\ h /= "Null" THEN "SetOffset"
           ELSE "SetBuffer"
         badNullOff == (action = "SetOffset") /\ (h = "Null" \/ s.refS0H = "Null" \/ s.refS0H = "Unbound")
         nextRefH == IF action = "SetBuffer" THEN h ELSE s.refS0H
         nextRefOff == IF action = "Skip" THEN s.refS0Off ELSE off
         mismatch == (nextRefH /= h) \/ (h /= "Null" /\ nextRefOff /= off)
     IN s' = [s EXCEPT
          !.s0Valid = TRUE,
          !.s0H = h,
          !.s0Off = off,
          !.refS0H = nextRefH,
          !.refS0Off = nextRefOff,
          !.nullOffsetIssued = s.nullOffsetIssued \/ badNullOff,
          !.drawMismatch = s.drawMismatch \/ mismatch
        ]

BindConstAndDraw(h, off) ==
  /\ s.passOpen
  /\ h \in Handles
  /\ off \in Offsets
  /\ LET action ==
           IF s.cValid /\ s.cH = h /\ s.cOff = off THEN "Skip"
           ELSE IF s.cValid /\ s.cH = h /\ h /= "Null" THEN "SetOffset"
           ELSE "SetBuffer"
         badNullOff == (action = "SetOffset") /\ (h = "Null" \/ s.refCH = "Null" \/ s.refCH = "Unbound")
         nextRefH == IF action = "SetBuffer" THEN h ELSE s.refCH
         nextRefOff == IF action = "Skip" THEN s.refCOff ELSE off
         mismatch == (nextRefH /= h) \/ (h /= "Null" /\ nextRefOff /= off)
     IN s' = [s EXCEPT
          !.cValid = TRUE,
          !.cH = h,
          !.cOff = off,
          !.refCH = nextRefH,
          !.refCOff = nextRefOff,
          !.nullOffsetIssued = s.nullOffsetIssued \/ badNullOff,
          !.drawMismatch = s.drawMismatch \/ mismatch
        ]

BindTexAndDraw(t) ==
  /\ s.passOpen
  /\ t \in Texs
  /\ LET skip == (s.texValid /\ s.texH = t)
         nextRef == IF skip THEN s.refTexH ELSE t
         mismatch == (nextRef /= t)
     IN s' = [s EXCEPT
          !.texValid = TRUE,
          !.texH = t,
          !.refTexH = nextRef,
          !.drawMismatch = s.drawMismatch \/ mismatch
        ]

UpDraw(off) ==
  /\ s.passOpen
  /\ off \in Offsets
  /\ IF Mode = "StaleUpStream0"
       THEN s' = [s EXCEPT
         !.refS0H = "UP",
         !.refS0Off = off
       ]
       ELSE LET action ==
                  IF s.s0Valid /\ s.s0H = "UP" /\ s.s0Off = off THEN "Skip"
                  ELSE IF s.s0Valid /\ s.s0H = "UP" THEN "SetOffset"
                  ELSE "SetBuffer"
                badNullOff == (action = "SetOffset") /\ (s.refS0H = "Null" \/ s.refS0H = "Unbound")
                nextRefH == IF action = "SetBuffer" THEN "UP" ELSE s.refS0H
                nextRefOff == IF action = "Skip" THEN s.refS0Off ELSE off
                mismatch == (nextRefH /= "UP") \/ (nextRefOff /= off)
            IN s' = [s EXCEPT
              !.s0Valid = TRUE,
              !.s0H = "UP",
              !.s0Off = off,
              !.refS0H = nextRefH,
              !.refS0Off = nextRefOff,
              !.nullOffsetIssued = s.nullOffsetIssued \/ badNullOff,
              !.drawMismatch = s.drawMismatch \/ mismatch
            ]

Next ==
  \/ OpenPass
  \/ ClosePass
  \/ \E p \in {"P1", "P2"}: BindPsoAndDraw(p)
  \/ \E h \in Handles, off \in Offsets: BindStream0AndDraw(h, off)
  \/ \E h \in Handles, off \in Offsets: BindConstAndDraw(h, off)
  \/ \E t \in Texs: BindTexAndDraw(t)
  \/ \E off \in Offsets: UpDraw(off)

Spec == Init /\ [][Next]_s

NoNullSetOffset == ~s.nullOffsetIssued
DrawBindingsMatchReference == ~s.drawMismatch
Safety == TypeOK /\ NoNullSetOffset /\ DrawBindingsMatchReference
====
