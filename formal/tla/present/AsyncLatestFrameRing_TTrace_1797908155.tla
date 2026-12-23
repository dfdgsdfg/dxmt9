---- MODULE AsyncLatestFrameRing_TTrace_1797908155 ----
EXTENDS Sequences, TLCExt, Toolbox, Naturals, TLC, AsyncLatestFrameRing

_expression ==
    LET AsyncLatestFrameRing_TEExpression == INSTANCE AsyncLatestFrameRing_TEExpression
    IN AsyncLatestFrameRing_TEExpression!expression
----

_trace ==
    LET AsyncLatestFrameRing_TETrace == INSTANCE AsyncLatestFrameRing_TETrace
    IN AsyncLatestFrameRing_TETrace!trace
----

_inv ==
    ~(
        TLCGet("level") = Len(_TETrace)
        /\
        currentGen = (1)
        /\
        readySlot = (0)
        /\
        stopped = (FALSE)
        /\
        prevAnchorSlot = (1)
        /\
        everPresentedStaleGen = (FALSE)
        /\
        slotSerial = (<<2, 1, 0>>)
        /\
        latestPublishedSerial = (2)
        /\
        everViolatedAnchorRecycle = (TRUE)
        /\
        nextSerial = (3)
        /\
        everViolatedRecycle = (FALSE)
        /\
        presentingSlot = (0)
        /\
        slotGen = (<<1, 1, 1>>)
        /\
        slotState = (<<"Free", "Acquired", "Free">>)
    )
----

_init ==
    /\ currentGen = _TETrace[1].currentGen
    /\ slotSerial = _TETrace[1].slotSerial
    /\ everPresentedStaleGen = _TETrace[1].everPresentedStaleGen
    /\ latestPublishedSerial = _TETrace[1].latestPublishedSerial
    /\ prevAnchorSlot = _TETrace[1].prevAnchorSlot
    /\ slotState = _TETrace[1].slotState
    /\ everViolatedRecycle = _TETrace[1].everViolatedRecycle
    /\ readySlot = _TETrace[1].readySlot
    /\ slotGen = _TETrace[1].slotGen
    /\ everViolatedAnchorRecycle = _TETrace[1].everViolatedAnchorRecycle
    /\ presentingSlot = _TETrace[1].presentingSlot
    /\ nextSerial = _TETrace[1].nextSerial
    /\ stopped = _TETrace[1].stopped
----

_next ==
    /\ \E i,j \in DOMAIN _TETrace:
        /\ \/ /\ j = i + 1
              /\ i = TLCGet("level")
        /\ currentGen  = _TETrace[i].currentGen
        /\ currentGen' = _TETrace[j].currentGen
        /\ slotSerial  = _TETrace[i].slotSerial
        /\ slotSerial' = _TETrace[j].slotSerial
        /\ everPresentedStaleGen  = _TETrace[i].everPresentedStaleGen
        /\ everPresentedStaleGen' = _TETrace[j].everPresentedStaleGen
        /\ latestPublishedSerial  = _TETrace[i].latestPublishedSerial
        /\ latestPublishedSerial' = _TETrace[j].latestPublishedSerial
        /\ prevAnchorSlot  = _TETrace[i].prevAnchorSlot
        /\ prevAnchorSlot' = _TETrace[j].prevAnchorSlot
        /\ slotState  = _TETrace[i].slotState
        /\ slotState' = _TETrace[j].slotState
        /\ everViolatedRecycle  = _TETrace[i].everViolatedRecycle
        /\ everViolatedRecycle' = _TETrace[j].everViolatedRecycle
        /\ readySlot  = _TETrace[i].readySlot
        /\ readySlot' = _TETrace[j].readySlot
        /\ slotGen  = _TETrace[i].slotGen
        /\ slotGen' = _TETrace[j].slotGen
        /\ everViolatedAnchorRecycle  = _TETrace[i].everViolatedAnchorRecycle
        /\ everViolatedAnchorRecycle' = _TETrace[j].everViolatedAnchorRecycle
        /\ presentingSlot  = _TETrace[i].presentingSlot
        /\ presentingSlot' = _TETrace[j].presentingSlot
        /\ nextSerial  = _TETrace[i].nextSerial
        /\ nextSerial' = _TETrace[j].nextSerial
        /\ stopped  = _TETrace[i].stopped
        /\ stopped' = _TETrace[j].stopped

\* Uncomment the ASSUME below to write the states of the error trace
\* to the given file in Json format. Note that you can pass any tuple
\* to `JsonSerialize`. For example, a sub-sequence of _TETrace.
    \* ASSUME
    \*     LET J == INSTANCE Json
    \*         IN J!JsonSerialize("AsyncLatestFrameRing_TTrace_1797908155.json", _TETrace)

=============================================================================

 Note that you can extract this module `AsyncLatestFrameRing_TEExpression`
  to a dedicated file to reuse `expression` (the module in the
  dedicated `AsyncLatestFrameRing_TEExpression.tla` file takes precedence
  over the module `AsyncLatestFrameRing_TEExpression` below).

---- MODULE AsyncLatestFrameRing_TEExpression ----
EXTENDS Sequences, TLCExt, Toolbox, Naturals, TLC, AsyncLatestFrameRing

expression ==
    [
        \* To hide variables of the `AsyncLatestFrameRing` spec from the error trace,
        \* remove the variables below.  The trace will be written in the order
        \* of the fields of this record.
        currentGen |-> currentGen
        ,slotSerial |-> slotSerial
        ,everPresentedStaleGen |-> everPresentedStaleGen
        ,latestPublishedSerial |-> latestPublishedSerial
        ,prevAnchorSlot |-> prevAnchorSlot
        ,slotState |-> slotState
        ,everViolatedRecycle |-> everViolatedRecycle
        ,readySlot |-> readySlot
        ,slotGen |-> slotGen
        ,everViolatedAnchorRecycle |-> everViolatedAnchorRecycle
        ,presentingSlot |-> presentingSlot
        ,nextSerial |-> nextSerial
        ,stopped |-> stopped

        \* Put additional constant-, state-, and action-level expressions here:
        \* ,_stateNumber |-> _TEPosition
        \* ,_currentGenUnchanged |-> currentGen = currentGen'

        \* Format the `currentGen` variable as Json value.
        \* ,_currentGenJson |->
        \*     LET J == INSTANCE Json
        \*     IN J!ToJson(currentGen)

        \* Lastly, you may build expressions over arbitrary sets of states by
        \* leveraging the _TETrace operator.  For example, this is how to
        \* count the number of times a spec variable changed up to the current
        \* state in the trace.
        \* ,_currentGenModCount |->
        \*     LET F[s \in DOMAIN _TETrace] ==
        \*         IF s = 1 THEN 0
        \*         ELSE IF _TETrace[s].currentGen # _TETrace[s-1].currentGen
        \*             THEN 1 + F[s-1] ELSE F[s-1]
        \*     IN F[_TEPosition - 1]
    ]

=============================================================================



Parsing and semantic processing can take forever if the trace below is long.
 In this case, it is advised to uncomment the module below to deserialize the
 trace from a generated binary file.

\*
\*---- MODULE AsyncLatestFrameRing_TETrace ----
\*EXTENDS IOUtils, TLC, AsyncLatestFrameRing
\*
\*trace == IODeserialize("AsyncLatestFrameRing_TTrace_1797908155.bin", TRUE)
\*
\*=============================================================================
\*

---- MODULE AsyncLatestFrameRing_TETrace ----
EXTENDS TLC, AsyncLatestFrameRing

trace ==
    <<
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<0, 0, 0>>,latestPublishedSerial |-> 0,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 1,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Free", "Free", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<0, 1, 0>>,latestPublishedSerial |-> 0,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 2,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Free", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 0,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Acquired", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 0,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Submitted", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 1,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 2,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"ReadyLatest", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 0,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 2,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 1,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Presenting", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 1,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 2,everViolatedAnchorRecycle |-> FALSE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"PrevAnchor", "Acquired", "Free">>]),
    ([currentGen |-> 1,readySlot |-> 0,stopped |-> FALSE,prevAnchorSlot |-> 1,everPresentedStaleGen |-> FALSE,slotSerial |-> <<2, 1, 0>>,latestPublishedSerial |-> 2,everViolatedAnchorRecycle |-> TRUE,nextSerial |-> 3,everViolatedRecycle |-> FALSE,presentingSlot |-> 0,slotGen |-> <<1, 1, 1>>,slotState |-> <<"Free", "Acquired", "Free">>])
    >>
----


=============================================================================

---- CONFIG AsyncLatestFrameRing_TTrace_1797908155 ----
CONSTANTS
    SLOT_COUNT = 3
    MAX_SERIAL = 2
    MAX_GEN = 1
    ANCHOR_PIN_ENABLED = TRUE
    ALLOW_RECYCLE_WHILE_PRESENTING = FALSE
    ALLOW_STALE_SERIAL_OVERWRITE = FALSE
    ALLOW_STALE_GEN_PRESENT = FALSE
    ALLOW_RECYCLE_ANCHOR = TRUE

INVARIANT
    _inv

CHECK_DEADLOCK
    \* CHECK_DEADLOCK off because of PROPERTY or INVARIANT above.
    FALSE

INIT
    _init

NEXT
    _next

CONSTANT
    _TETrace <- _trace

ALIAS
    _expression
=============================================================================
\* Generated on Tue Dec 22 11:55:56 KST 2026