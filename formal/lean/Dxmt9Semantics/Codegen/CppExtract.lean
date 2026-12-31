import Lean

/-!
# Lean 4 Kernel-`Expr` → C++23 `constexpr` Direct Extractor (`R-VERIF-22`, Option 1)

Eliminates hand-transcribed C++ string templates in `Dxmt9Semantics/Codegen/*.lean`
by compiling **actual Lean kernel `ConstantInfo.defnInfo.value` (`Lean.Expr`)**
directly into `[[nodiscard]] inline constexpr` C++23 functions at `lake build`
elaboration time.

Guarantees:
1. **Single kernel definition**: The exact `Lean.Expr` over which Lean theorems
   are proved is compiled into the emitted C++ header. Editing the Lean `def`
   automatically updates the generated C++ header on regeneration.
2. **Compile-time arity & definition check**: Missing constants, non-`def` names,
   arity mismatches, or unsupported constructs fail `lake build` immediately.
3. **Zero runtime overhead**: Emits pure header-only C++23 `constexpr` code with
   zero `libInit` / `lean_object*` dependency (safe for WoW64 PE `d3d9.dll` and
   per-draw hot paths).
4. **Audit traceability**: Every extracted function is stamped with
   `// @lean-extracted: <FullLeanConstName>` for `binding_audit.py`.
-/

namespace Dxmt9Semantics.Codegen.CppExtract

open Lean Meta Elab Term

structure ExtractOptions where
  callMap : List (Name × String) := []
  callParamTypes : List (Name × List String) := []
  ctorMap : List (Name × String) := []
  structMap : List (Name × String × List String) := []
  wideUint64 : Bool := false
  defaultExpr : Option String := none

private structure CompileCtx where
  vars : List (FVarId × String × String) := []
  opts : ExtractOptions := {}
  retType : String := ""
  depth : Nat := 0

private def isSignedCppType (ty : String) : Bool :=
  ty == "std::int8_t" || ty == "std::int16_t" || ty == "std::int32_t" ||
  ty == "std::int64_t" || ty == "int" || ty == "long"

private def isScalarIntCppType (ty : String) : Bool :=
  ty == "std::uint8_t" || ty == "std::uint16_t" || ty == "std::uint32_t" ||
  ty == "std::uint64_t" || ty == "std::int8_t" || ty == "std::int16_t" ||
  ty == "std::int32_t" || ty == "std::int64_t"

private def isUint64CppType (ty : String) : Bool :=
  ty == "std::uint64_t"

private def toPascalCase (s : String) : String :=
  match s.toList with
  | [] => s
  | c :: cs => String.ofList (c.toUpper :: cs)

private def isDoNotUnfoldBuiltin (fn : Name) : Bool :=
  fn == ``Bool.true || fn == ``Bool.false || fn == ``Bool.not || fn == ``not ||
  fn == ``Bool.and || fn == ``and || fn == ``Bool.or || fn == ``or ||
  fn == ``Decidable.decide || fn == ``BEq.beq || fn == ``bne ||
  fn == ``Nat.beq || fn == ``Nat.ble || fn == ``Nat.blt ||
  fn == ``HAdd.hAdd || fn == ``HSub.hSub || fn == ``HMul.hMul ||
  fn == ``HDiv.hDiv || fn == ``HMod.hMod ||
  fn == ``Int.ediv || fn == ``Int.emod || fn == ``Int.shiftRight ||
  fn == ``HAnd.hAnd || fn == ``HOr.hOr || fn == ``HXor.hXor ||
  fn == ``HShiftLeft.hShiftLeft || fn == ``HShiftRight.hShiftRight ||
  fn == ``Min.min || fn == ``Max.max ||
  fn == ``OfNat.ofNat || fn == ``Int.ofNat || fn == ``Int.negSucc ||
  fn == ``Int.toNat || fn == ``Neg.neg ||
  fn == ``Option.none || fn == ``Option.some || fn == ``Option.isSome ||
  fn == ``Fin.val || fn == ``Fin.foldl ||
  fn == ``Array.size || fn == ``Array.getInternal || fn == ``GetElem.getElem ||
  fn == ``Complement.complement || fn == ``Nat.testBit ||
  fn == ``UInt8.ofNat || fn == ``UInt16.ofNat || fn == ``UInt32.ofNat || fn == ``UInt64.ofNat ||
  fn == ``UInt8.toNat || fn == ``UInt16.toNat || fn == ``UInt32.toNat || fn == ``UInt64.toNat

private def defaultCppInitForType (cppTy : String) : String :=
  if cppTy == "bool" then "false"
  else if cppTy == "std::uint64_t" then "0ull"
  else if cppTy == "std::int64_t" then "0ll"
  else if cppTy == "std::uint8_t" || cppTy == "std::uint16_t" || cppTy == "std::uint32_t" then "0u"
  else if cppTy == "std::int8_t" || cppTy == "std::int16_t" || cppTy == "std::int32_t" ||
          cppTy == "int" || cppTy == "long" then "0"
  else "{}"

private def inferCppFieldType (ty : Expr) (wide64 : Bool) (typeMap : List (Name × String)) :
    MetaM String := do
  let t := ty.consumeMData
  if t.isConstOf ``Bool then return "bool"
  if t.isConstOf ``UInt8 then return "std::uint8_t"
  if t.isConstOf ``UInt16 then return "std::uint16_t"
  if t.isConstOf ``UInt32 then return "std::uint32_t"
  if t.isConstOf ``UInt64 then return "std::uint64_t"
  if t.isConstOf ``Int8 then return "std::int8_t"
  if t.isConstOf ``Int16 then return "std::int16_t"
  if t.isConstOf ``Int32 then return "std::int32_t"
  if t.isConstOf ``Int64 then return "std::int64_t"
  if t.isConstOf ``Int then return "std::int64_t"
  if t.isConstOf ``Nat then return if wide64 then "std::uint64_t" else "std::uint32_t"
  if let .const nm _ := t then
    if let some (_, mapped) := typeMap.find? (fun p => p.1 == nm) then
      return mapped
  throwError "dxmt9_cpp_struct%: cannot infer C++ type for Lean field type `{t}`; pass explicit field override or `types(...)` entry"

private def formatNatLit (n : Nat) (signed : Bool) (wide64 : Bool) : String :=
  if signed then
    s!"{n}ll"
  else if wide64 || n > 0xFFFFFFFF then
    s!"{n}ull"
  else
    s!"{n}u"

private partial def extractRawNatLit? (e : Expr) : Option Nat :=
  match e.consumeMData with
  | .lit (.natVal n) => some n
  | _ =>
    let (fn, args) := e.consumeMData.getAppFnArgs
    if fn == ``OfNat.ofNat && args.size >= 2 && args[0]!.consumeMData.isConstOf ``Nat then
      match args[1]!.consumeMData with
      | .lit (.natVal n) => some n
      | _ => none
    else if fn == ``Nat.zero then
      some 0
    else if fn == ``Nat.succ && args.size == 1 then
      (extractRawNatLit? args[0]!).map (· + 1)
    else
      none

private partial def extractRawIntLit? (e : Expr) : Option Int :=
  let (fn, args) := e.consumeMData.getAppFnArgs
  if fn == ``OfNat.ofNat && args.size >= 2 && args[0]!.consumeMData.isConstOf ``Int then
    (extractRawNatLit? args[1]!).map Int.ofNat
  else if fn == ``Int.ofNat && args.size == 1 then
    (extractRawNatLit? args[0]!).map Int.ofNat
  else if fn == ``Int.negSucc && args.size == 1 then
    (extractRawNatLit? args[0]!).map fun n => Int.negSucc n
  else if fn == ``Neg.neg && args.size >= 3 && args[0]!.consumeMData.isConstOf ``Int then
    (extractRawIntLit? args[2]!).map (- ·)
  else
    none

private def kInt64Min : Int := -9223372036854775808
private def kInt64Max : Int := 9223372036854775807

private def formatSignedIntLit (k : Int) : MetaM String := do
  if k < kInt64Min || k > kInt64Max then
    throwError "dxmt9_cpp_fn%: Int literal {k} exceeds std::int64_t range"
  if k == kInt64Min then
    return "(-9223372036854775807ll - 1ll)"
  else if k < 0 then
    return s!"({k}ll)"
  else
    return s!"{k}ll"

private def lookupFVar (vars : List (FVarId × String × String)) (id : FVarId) :
    Option (String × String) :=
  match vars.find? (fun p => p.1 == id) with
  | some (_, name, ty) => some (name, ty)
  | none => none

private def sanitizeLocalName (n : Name) (depth : Nat) : String :=
  let base := match n with
    | .str _ s => s
    | _ => "v"
  let clean := base.replace "'" "_" |>.replace "." "_" |>.replace "\n" "_" |>.replace "\r" "_"
  let clean := if clean.isEmpty || clean == "_" then "v" else clean
  let cppKeywords := [
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor",
    "bool", "break", "case", "catch", "char", "class", "compl", "concept",
    "const", "consteval", "constexpr", "constinit", "continue", "default",
    "delete", "do", "double", "else", "enum", "explicit", "export", "extern",
    "false", "float", "for", "friend", "goto", "if", "inline", "int", "long",
    "mutable", "namespace", "new", "noexcept", "not", "nullptr", "operator",
    "or", "private", "protected", "public", "register", "requires", "return",
    "short", "signed", "sizeof", "static", "struct", "switch", "template",
    "this", "throw", "true", "try", "typedef", "typename", "union", "unsigned",
    "using", "virtual", "void", "volatile", "while", "xor"
  ]
  let stem := if cppKeywords.contains clean then s!"kw_{clean}" else clean
  s!"{stem}_{depth}"

private def isCasesOnName (n : Name) : Bool :=
  match n with
  | .str _ "casesOn" => true
  | _ => false

/-- Lightweight constructor/projection reduction without unfolding user helpers in `callMap`. -/
private partial def reduceProjAndBeta (ctx : CompileCtx) (fuel : Nat) (e : Expr) : MetaM Expr := do
  if fuel == 0 then return e
  let e := e.consumeMData.headBeta
  match e with
  | .app .. =>
    let (fnName, args) := e.getAppFnArgs
    if (fnName == ``Eq.ndrec || fnName == ``Eq.rec || fnName == ``Eq.ndrec_symm) && args.size >= 6 then
      let inner := args[3]!
      let extra := args.extract 6 args.size
      return ← reduceProjAndBeta ctx (fuel - 1) (inner.beta extra)
    let fn := e.getAppFn.consumeMData
    if fn.isProj then
      let fn' ← reduceProjAndBeta ctx (fuel - 1) fn
      if fn' != fn then
        return ← reduceProjAndBeta ctx (fuel - 1) (fn'.beta e.getAppArgs)
    return e
  | .proj structName idx s =>
    let s' ← reduceProjAndBeta ctx (fuel - 1) s
    let (fn, args) := s'.consumeMData.getAppFnArgs
    let env ← getEnv
    if let some (.ctorInfo ci) := env.find? fn then
      if ci.induct == structName && ci.numParams + idx < args.size then
        return ← reduceProjAndBeta ctx (fuel - 1) args[ci.numParams + idx]!
    -- Try unfolding `s'` if it is a definition not in `callMap`
    if ctx.opts.callMap.all (fun p => p.1 != fn) &&
       ctx.opts.ctorMap.all (fun p => p.1 != fn) &&
       ctx.opts.structMap.all (fun p => p.1 != fn) then
      if let some (.defnInfo di) := env.find? fn then
        let unfolded := di.value.beta args
        let s'' ← reduceProjAndBeta ctx (fuel - 1) unfolded
        let (fn2, args2) := s''.consumeMData.getAppFnArgs
        if let some (.ctorInfo ci2) := env.find? fn2 then
          if ci2.induct == structName && ci2.numParams + idx < args2.size then
            return ← reduceProjAndBeta ctx (fuel - 1) args2[ci2.numParams + idx]!
    return .proj structName idx s'
  | _ =>
    return e

private def fixedUnsignedInfo? (ty : Expr) : Option (String × Nat) :=
  let t := ty.consumeMData
  if t.isConstOf ``UInt8 then some ("std::uint8_t", 8)
  else if t.isConstOf ``UInt16 then some ("std::uint16_t", 16)
  else if t.isConstOf ``UInt32 then some ("std::uint32_t", 32)
  else if t.isConstOf ``UInt64 then some ("std::uint64_t", 64)
  else none

private def isBitVecType (ty : Expr) : Bool :=
  ty.consumeMData.isAppOf ``BitVec

private def isUnsupportedScalarProj (structName : Name) : Bool :=
  structName == ``UInt8 || structName == ``UInt16 || structName == ``UInt32 ||
  structName == ``UInt64 || structName == ``Int8 || structName == ``Int16 ||
  structName == ``Int32 || structName == ``Int64 || structName == ``BitVec

private def isFixedSignedLeanType (ty : Expr) : Bool :=
  let t := ty.consumeMData
  t.isConstOf ``Int8 || t.isConstOf ``Int16 || t.isConstOf ``Int32 || t.isConstOf ``Int64

private def isSignedLeanType (ty : Expr) : Bool :=
  ty.consumeMData.isConstOf ``Int

private def rejectUnsupportedScalarType (ctxMsg : String) (ty : Expr) : MetaM Unit := do
  if isBitVecType ty then
    throwError "dxmt9_cpp_fn%: unsupported BitVec in {ctxMsg}: `{ty}`"
  if isFixedSignedLeanType ty then
    throwError "dxmt9_cpp_fn%: unsupported fixed-width signed type in {ctxMsg}: `{ty}` (fail-closed)"

/-- Strip a single pair of balanced enclosing parentheses `( ... )`, e.g. to
    avoid Clang `-Wparentheses-equality` inside `if (...)`. -/
private def stripOuterParens (s : String) : String :=
  let cs := s.toList
  match cs with
  | '(' :: rest =>
    match rest.reverse with
    | ')' :: innerRev =>
      let inner := innerRev.reverse
      let rec balanced (depth : Int) : List Char → Bool
        | [] => depth == 0
        | c :: tail =>
          let d := if c == '(' then depth + 1 else if c == ')' then depth - 1 else depth
          if d < 0 then false else balanced d tail
      if balanced 0 inner then String.ofList inner else s
    | _ => s
  | _ => s

private def formatIfCond (c : String) : String :=
  let s := stripOuterParens c
  let s2 := stripOuterParens s
  s2

private def wrapReturnExpr (retType : String) (expr : String) : String :=
  if expr == "std::nullopt" then
    expr
  else if isScalarIntCppType retType then
    s!"static_cast<{retType}>({expr})"
  else if retType.startsWith "std::optional<" && retType.endsWith ">" then
    let innerTy := (retType.drop 14).dropEnd 1 |>.toString
    if isScalarIntCppType innerTy && !expr.startsWith "std::optional" then
      s!"std::optional<{innerTy}>\{static_cast<{innerTy}>({expr})}"
    else
      expr
  else
    expr

mutual

/-- Compile a Lean `Prop` (inside `Decidable.decide` or `ite`/`dite`) to a C++ `bool` expression. -/
private partial def compileProp (ctx : CompileCtx) (fuel : Nat) (e : Expr) : MetaM String := do
  if fuel == 0 then
    throwError "dxmt9_cpp_fn%: fuel exhausted compiling Prop: {e}"
  let e ← reduceProjAndBeta ctx fuel e
  let (fn, args) := e.getAppFnArgs
  if fn == ``True then return "true"
  if fn == ``False then return "false"
  if let .fvar id := e then
    if let some (name, _) := lookupFVar ctx.vars id then
      return name
  if fn == ``Not && args.size == 1 then
    return s!"(!({← compileProp ctx (fuel - 1) args[0]!}))"
  if fn == ``And && args.size == 2 then
    let a ← compileProp ctx (fuel - 1) args[0]!
    let b ← compileProp ctx (fuel - 1) args[1]!
    return s!"(({a}) && ({b}))"
  if fn == ``Or && args.size == 2 then
    let a ← compileProp ctx (fuel - 1) args[0]!
    let b ← compileProp ctx (fuel - 1) args[1]!
    return s!"(({a}) || ({b}))"
  if fn == ``Eq && args.size == 3 then
    rejectUnsupportedScalarType "Prop Eq" args[0]!
    if args[0]!.consumeMData.isConstOf ``Bool then
      if args[2]!.consumeMData.isConstOf ``Bool.true then
        return ← compileExpr ctx (fuel - 1) false args[1]!
      if args[2]!.consumeMData.isConstOf ``Bool.false then
        return s!"(!({← compileExpr ctx (fuel - 1) false args[1]!}))"
      if args[1]!.consumeMData.isConstOf ``Bool.true then
        return ← compileExpr ctx (fuel - 1) false args[2]!
      if args[1]!.consumeMData.isConstOf ``Bool.false then
        return s!"(!({← compileExpr ctx (fuel - 1) false args[2]!}))"
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[1]!
    let b ← compileExpr ctx (fuel - 1) signed args[2]!
    return s!"(({a}) == ({b}))"
  if fn == ``Ne && args.size == 3 then
    rejectUnsupportedScalarType "Prop Ne" args[0]!
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[1]!
    let b ← compileExpr ctx (fuel - 1) signed args[2]!
    return s!"(({a}) != ({b}))"
  if fn == ``LT.lt && args.size == 4 then
    rejectUnsupportedScalarType "Prop LT" args[0]!
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[2]!
    let b ← compileExpr ctx (fuel - 1) signed args[3]!
    return s!"(({a}) < ({b}))"
  if fn == ``LE.le && args.size == 4 then
    rejectUnsupportedScalarType "Prop LE" args[0]!
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[2]!
    let b ← compileExpr ctx (fuel - 1) signed args[3]!
    return s!"(({a}) <= ({b}))"
  if fn == ``GT.gt && args.size == 4 then
    rejectUnsupportedScalarType "Prop GT" args[0]!
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[2]!
    let b ← compileExpr ctx (fuel - 1) signed args[3]!
    return s!"(({a}) > ({b}))"
  if fn == ``GE.ge && args.size == 4 then
    rejectUnsupportedScalarType "Prop GE" args[0]!
    let signed := isSignedLeanType args[0]!
    let a ← compileExpr ctx (fuel - 1) signed args[2]!
    let b ← compileExpr ctx (fuel - 1) signed args[3]!
    return s!"(({a}) >= ({b}))"
  if fn == ``Nat.lt && args.size == 2 then
    let a ← compileExpr ctx (fuel - 1) false args[0]!
    let b ← compileExpr ctx (fuel - 1) false args[1]!
    return s!"(({a}) < ({b}))"
  if fn == ``Nat.le && args.size == 2 then
    let (lfn, largs) := args[0]!.consumeMData.getAppFnArgs
    if lfn == ``Nat.succ && largs.size == 1 then
      let a ← compileExpr ctx (fuel - 1) false largs[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) < ({b}))"
    let a ← compileExpr ctx (fuel - 1) false args[0]!
    let b ← compileExpr ctx (fuel - 1) false args[1]!
    return s!"(({a}) <= ({b}))"
  if fn == ``Int.lt && args.size == 2 then
    let a ← compileExpr ctx (fuel - 1) true args[0]!
    let b ← compileExpr ctx (fuel - 1) true args[1]!
    return s!"(({a}) < ({b}))"
  if fn == ``Int.le && args.size == 2 then
    let a ← compileExpr ctx (fuel - 1) true args[0]!
    let b ← compileExpr ctx (fuel - 1) true args[1]!
    return s!"(({a}) <= ({b}))"
  -- Unfold predicate definitions if present
  let env ← getEnv
  if let some (.defnInfo di) := env.find? fn then
    return ← compileProp ctx (fuel - 1) (di.value.beta args)
  throwError "dxmt9_cpp_fn%: unsupported Prop construct `{fn}` in: {e}"

/-- Compile a Lean value `Expr` into a C++23 `constexpr` expression string. -/
private partial def compileExpr (ctx : CompileCtx) (fuel : Nat) (signedHint : Bool) (e : Expr) :
    MetaM String := do
  if fuel == 0 then
    throwError "dxmt9_cpp_fn%: fuel exhausted compiling Expr: {e}"
  let e ← reduceProjAndBeta ctx fuel e
  match e with
  | .fvar id =>
    match lookupFVar ctx.vars id with
    | some (name, _) => return name
    | none => throwError "dxmt9_cpp_fn%: unbound fvar in expression: {e}"
  | .lit (.natVal n) =>
    return formatNatLit n signedHint ctx.opts.wideUint64
  | .proj structName idx s =>
    let env ← getEnv
    let fields := getStructureFields env structName
    if isUnsupportedScalarProj structName then
      let fieldName := if idx < fields.size then toString fields[idx]! else toString idx
      throwError "dxmt9_cpp_fn%: unsupported scalar/BitVec projection `{structName}.{fieldName}`"
    if idx < fields.size then
      let sCpp ← compileExpr ctx (fuel - 1) false s
      return s!"({sCpp}).{fields[idx]!}"
    throwError "dxmt9_cpp_fn%: structure projection index {idx} out of range for {structName}"
  | .letE n ty val body _ =>
    -- In expression position, substitute lightweight bindings directly or via lambda IIFE.
    let vName := sanitizeLocalName n ctx.depth
    let valCpp ←
      if ty.isProp then compileProp ctx (fuel - 1) val
      else compileExpr ctx (fuel - 1) (isSignedLeanType ty) val
    withLocalDeclD n ty fun fv => do
      let bodyInst := body.instantiate1 fv
      let ctx' := { ctx with
        vars := (fv.fvarId!, vName, if ty.isProp then "bool" else if isSignedLeanType ty then "std::int64_t" else "auto") :: ctx.vars
        depth := ctx.depth + 1
      }
      let bodyCpp ← compileExpr ctx' (fuel - 1) signedHint bodyInst
      return s!"([&]() constexpr noexcept \{ const auto {vName} = {valCpp}; return {bodyCpp}; }())"
  | _ =>
    -- Fast typed literal recognition (only matches `Nat` or `Int` explicitly)
    if signedHint then
      if let some k := extractRawIntLit? e then
        return ← formatSignedIntLit k
    else
      if let some n := extractRawNatLit? e then
        return formatNatLit n false ctx.opts.wideUint64

    let (fn, args) := e.getAppFnArgs
    let env ← getEnv

    -- Direct constructor mapping override
    if let some (_, mapped) := ctx.opts.ctorMap.find? (fun p => p.1 == fn) then
      return mapped

    -- Direct structure aggregate mapping (with optional per-field static_cast types)
    if let some (_, structCpp, fieldCasts) := ctx.opts.structMap.find? (fun p => p.1 == fn) then
      let numParams := match env.find? fn with
        | some (.ctorInfo ci) => ci.numParams
        | _ => 0
      let mut fieldExprs : List String := []
      for i in [numParams:args.size] do
        let fieldIdx := i - numParams
        let castOpt := fieldCasts[fieldIdx]? |>.filter (fun t => !t.isEmpty)
        let argTy ← inferType args[i]!
        let signed := match castOpt with
          | some ct => isSignedCppType ct
          | none => isSignedLeanType argTy
        let fCpp ← compileExpr ctx (fuel - 1) signed args[i]!
        let castCpp := match castOpt with
          | some ct => s!"static_cast<{ct}>({fCpp})"
          | none => fCpp
        fieldExprs := fieldExprs ++ [castCpp]
      return s!"{structCpp}\{{String.intercalate ", " fieldExprs}}"

    -- Direct helper call mapping (with explicit scalar-int casts when parameter types are known)
    if let some (_, cppFn) := ctx.opts.callMap.find? (fun p => p.1 == fn) then
      let pTypes := (ctx.opts.callParamTypes.find? (fun p => p.1 == fn)).map (·.2) |>.getD []
      let mut callArgs : List String := []
      let mut runtimeIdx := 0
      for arg in args do
        let argTy ← inferType arg
        if argTy.isProp || argTy.isType then
          continue
        let pTyOpt := pTypes[runtimeIdx]?
        let signed := match pTyOpt with
          | some pt => isSignedCppType pt
          | none => isSignedLeanType argTy
        let aCpp ← compileExpr ctx (fuel - 1) signed arg
        let wrapped := match pTyOpt with
          | some pt =>
            if isScalarIntCppType pt then s!"static_cast<{pt}>({aCpp})" else aCpp
          | none => aCpp
        callArgs := callArgs ++ [wrapped]
        runtimeIdx := runtimeIdx + 1
      return s!"{cppFn}({String.intercalate ", " callArgs})"

    -- Booleans & Decidable
    if fn == ``Bool.true then return "true"
    if fn == ``Bool.false then return "false"
    if fn == ``Bool.not && args.size == 1 then
      return s!"(!({← compileExpr ctx (fuel - 1) false args[0]!}))"
    if fn == ``not && args.size == 1 then
      return s!"(!({← compileExpr ctx (fuel - 1) false args[0]!}))"
    if (fn == ``Bool.and || fn == ``and) && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) && ({b}))"
    if (fn == ``Bool.or || fn == ``or) && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) || ({b}))"
    if fn == ``Decidable.decide && args.size >= 1 then
      return ← compileProp ctx (fuel - 1) args[0]!

    -- Int / Nat / Fixed-width unsigned literals & conversions (fail-closed on others)
    if fn == ``OfNat.ofNat && args.size >= 2 then
      rejectUnsupportedScalarType "OfNat" args[0]!
      if let some (cTy, bits) := fixedUnsignedInfo? args[0]! then
        if let some n := extractRawNatLit? args[1]! then
          let wrapped := n % (1 <<< bits)
          let suffix := if bits == 64 then "ull" else "u"
          return s!"static_cast<{cTy}>({wrapped}{suffix})"
      if args[0]!.consumeMData.isConstOf ``Int then
        if let some n := extractRawNatLit? args[1]! then
          return ← formatSignedIntLit (Int.ofNat n)
      if args[0]!.consumeMData.isConstOf ``Nat then
        if let some n := extractRawNatLit? args[1]! then
          return formatNatLit n false ctx.opts.wideUint64
      throwError "dxmt9_cpp_fn%: unsupported OfNat literal type `{args[0]!}` in `{e}`"
    if fn == ``Int.ofNat && args.size == 1 then
      if let some n := extractRawNatLit? args[0]! then
        return ← formatSignedIntLit (Int.ofNat n)
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::int64_t>({x})"
    if fn == ``Int.negSucc && args.size == 1 then
      if let some n := extractRawNatLit? args[0]! then
        return ← formatSignedIntLit (Int.negSucc n)
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::int64_t>(0ull - static_cast<std::uint64_t>({x}) - 1ull)"
    if fn == ``Int.toNat && args.size == 1 then
      let x ← compileExpr ctx (fuel - 1) true args[0]!
      if ctx.opts.wideUint64 then
        return s!"(([&](std::int64_t v) constexpr noexcept -> std::uint64_t \{ return v <= 0ll ? 0ull : static_cast<std::uint64_t>(v); })(static_cast<std::int64_t>({x})))"
      else
        return s!"(([&](std::int64_t v) constexpr noexcept -> std::uint32_t \{ return v <= 0ll ? 0u : (v >= 0xFFFFFFFFll ? 0xFFFFFFFFu : static_cast<std::uint32_t>(v)); })(static_cast<std::int64_t>({x})))"
    if fn == ``Neg.neg && args.size >= 3 then
      rejectUnsupportedScalarType "Neg" args[0]!
      let x ← compileExpr ctx (fuel - 1) true args[2]!
      return s!"static_cast<std::int64_t>(0ull - static_cast<std::uint64_t>(static_cast<std::int64_t>({x})))"

    -- Equality & ordering
    if fn == ``BEq.beq && args.size == 4 then
      rejectUnsupportedScalarType "BEq" args[0]!
      let s := isSignedLeanType args[0]!
      let a ← compileExpr ctx (fuel - 1) s args[2]!
      let b ← compileExpr ctx (fuel - 1) s args[3]!
      return s!"(({a}) == ({b}))"
    if fn == ``bne && args.size == 4 then
      rejectUnsupportedScalarType "bne" args[0]!
      let s := isSignedLeanType args[0]!
      let a ← compileExpr ctx (fuel - 1) s args[2]!
      let b ← compileExpr ctx (fuel - 1) s args[3]!
      return s!"(({a}) != ({b}))"
    if fn == ``Nat.beq && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) == ({b}))"
    if fn == ``Nat.ble && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) <= ({b}))"
    if fn == ``Nat.blt && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(({a}) < ({b}))"

    -- Arithmetic & bitwise operators
    if fn == ``HAdd.hAdd && args.size == 6 then
      rejectUnsupportedScalarType "add" args[2]!
      if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
        let a ← compileExpr ctx (fuel - 1) false args[4]!
        let b ← compileExpr ctx (fuel - 1) false args[5]!
        return s!"static_cast<{cTy}>(static_cast<std::uint64_t>(static_cast<{cTy}>({a})) + static_cast<std::uint64_t>(static_cast<{cTy}>({b})))"
      let s := isSignedLeanType args[2]!
      let a ← compileExpr ctx (fuel - 1) s args[4]!
      let b ← compileExpr ctx (fuel - 1) s args[5]!
      if s then
        return s!"static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>({a})) + static_cast<std::uint64_t>(static_cast<std::int64_t>({b})))"
      return s!"(static_cast<std::uint64_t>({a}) + static_cast<std::uint64_t>({b}))"
    if fn == ``Nat.succ && args.size == 1 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"(static_cast<std::uint64_t>({a}) + 1ull)"
    if fn == ``Nat.add && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(static_cast<std::uint64_t>({a}) + static_cast<std::uint64_t>({b}))"
    if fn == ``Int.add && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) true args[0]!
      let b ← compileExpr ctx (fuel - 1) true args[1]!
      return s!"static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>({a})) + static_cast<std::uint64_t>(static_cast<std::int64_t>({b})))"
    if fn == ``HSub.hSub && args.size == 6 then
      rejectUnsupportedScalarType "sub" args[2]!
      if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
        let a ← compileExpr ctx (fuel - 1) false args[4]!
        let b ← compileExpr ctx (fuel - 1) false args[5]!
        return s!"static_cast<{cTy}>(static_cast<std::uint64_t>(static_cast<{cTy}>({a})) - static_cast<std::uint64_t>(static_cast<{cTy}>({b})))"
      let s := isSignedLeanType args[2]!
      let a ← compileExpr ctx (fuel - 1) s args[4]!
      let b ← compileExpr ctx (fuel - 1) s args[5]!
      if s then
        return s!"static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>({a})) - static_cast<std::uint64_t>(static_cast<std::int64_t>({b})))"
      else
        return s!"(static_cast<std::uint64_t>({a}) > static_cast<std::uint64_t>({b}) ? (static_cast<std::uint64_t>({a}) - static_cast<std::uint64_t>({b})) : 0ull)"
    if fn == ``Nat.sub && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(static_cast<std::uint64_t>({a}) > static_cast<std::uint64_t>({b}) ? (static_cast<std::uint64_t>({a}) - static_cast<std::uint64_t>({b})) : 0ull)"
    if fn == ``Int.sub && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) true args[0]!
      let b ← compileExpr ctx (fuel - 1) true args[1]!
      return s!"static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>({a})) - static_cast<std::uint64_t>(static_cast<std::int64_t>({b})))"
    if fn == ``HMul.hMul && args.size == 6 then
      rejectUnsupportedScalarType "mul" args[2]!
      if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
        let a ← compileExpr ctx (fuel - 1) false args[4]!
        let b ← compileExpr ctx (fuel - 1) false args[5]!
        return s!"static_cast<{cTy}>(static_cast<std::uint64_t>(static_cast<{cTy}>({a})) * static_cast<std::uint64_t>(static_cast<{cTy}>({b})))"
      let s := isSignedLeanType args[2]!
      let a ← compileExpr ctx (fuel - 1) s args[4]!
      let b ← compileExpr ctx (fuel - 1) s args[5]!
      if s then
        return s!"static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>({a})) * static_cast<std::uint64_t>(static_cast<std::int64_t>({b})))"
      return s!"(static_cast<std::uint64_t>({a}) * static_cast<std::uint64_t>({b}))"
    if fn == ``Nat.mul && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(static_cast<std::uint64_t>({a}) * static_cast<std::uint64_t>({b}))"
    if (fn == ``HDiv.hDiv && args.size == 6) || (fn == ``Int.ediv && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "div" args[2]!
      if args.size == 6 then
        if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
          let a ← compileExpr ctx (fuel - 1) false args[4]!
          let b ← compileExpr ctx (fuel - 1) false args[5]!
          return s!"(static_cast<{cTy}>({b}) == static_cast<{cTy}>(0) ? static_cast<{cTy}>(0) : static_cast<{cTy}>(static_cast<{cTy}>({a}) / static_cast<{cTy}>({b})))"
      let s := fn == ``Int.ediv || isSignedLeanType args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      let a ← compileExpr ctx (fuel - 1) s ae
      let b ← compileExpr ctx (fuel - 1) s be
      if s then
        return s!"(([&](std::int64_t da, std::int64_t db) constexpr noexcept -> std::int64_t \{ if (db == 0ll) return 0ll; if (da == (-9223372036854775807ll - 1ll) && db == -1ll) return da; const std::int64_t q = da / db; const std::int64_t r = da % db; return r < 0ll ? (db > 0ll ? (q - 1ll) : (q + 1ll)) : q; })(static_cast<std::int64_t>({a}), static_cast<std::int64_t>({b})))"
      return s!"((static_cast<std::uint64_t>({b})) == 0ull ? 0ull : (static_cast<std::uint64_t>({a}) / static_cast<std::uint64_t>({b})))"
    if (fn == ``HMod.hMod && args.size == 6) || (fn == ``Int.emod && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "mod" args[2]!
      if args.size == 6 then
        if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
          let a ← compileExpr ctx (fuel - 1) false args[4]!
          let b ← compileExpr ctx (fuel - 1) false args[5]!
          return s!"(static_cast<{cTy}>({b}) == static_cast<{cTy}>(0) ? static_cast<{cTy}>({a}) : static_cast<{cTy}>(static_cast<{cTy}>({a}) % static_cast<{cTy}>({b})))"
      let s := fn == ``Int.emod || isSignedLeanType args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      let a ← compileExpr ctx (fuel - 1) s ae
      let b ← compileExpr ctx (fuel - 1) s be
      if s then
        return s!"(([&](std::int64_t da, std::int64_t db) constexpr noexcept -> std::int64_t \{ if (db == 0ll) return da; if (da == (-9223372036854775807ll - 1ll) && db == -1ll) return 0ll; const std::int64_t r = da % db; if (r >= 0ll) return r; const std::uint64_t abs_db = db > 0ll ? static_cast<std::uint64_t>(db) : (0ull - static_cast<std::uint64_t>(db)); return static_cast<std::int64_t>(static_cast<std::uint64_t>(r) + abs_db); })(static_cast<std::int64_t>({a}), static_cast<std::int64_t>({b})))"
      return s!"((static_cast<std::uint64_t>({b})) == 0ull ? static_cast<std::uint64_t>({a}) : (static_cast<std::uint64_t>({a}) % static_cast<std::uint64_t>({b})))"
    if (fn == ``HAnd.hAnd && args.size == 6) || (fn == ``Nat.land && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "and" args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      let a ← compileExpr ctx (fuel - 1) false ae
      let b ← compileExpr ctx (fuel - 1) false be
      if args.size == 6 then
        if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
          return s!"static_cast<{cTy}>(static_cast<{cTy}>({a}) & static_cast<{cTy}>({b}))"
      return s!"(({a}) & ({b}))"
    if (fn == ``HOr.hOr && args.size == 6) || (fn == ``Nat.lor && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "or" args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      let a ← compileExpr ctx (fuel - 1) false ae
      let b ← compileExpr ctx (fuel - 1) false be
      if args.size == 6 then
        if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
          return s!"static_cast<{cTy}>(static_cast<{cTy}>({a}) | static_cast<{cTy}>({b}))"
      return s!"(({a}) | ({b}))"
    if (fn == ``HXor.hXor && args.size == 6) || (fn == ``Nat.xor && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "xor" args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      let a ← compileExpr ctx (fuel - 1) false ae
      let b ← compileExpr ctx (fuel - 1) false be
      if args.size == 6 then
        if let some (cTy, _) := fixedUnsignedInfo? args[2]! then
          return s!"static_cast<{cTy}>(static_cast<{cTy}>({a}) ^ static_cast<{cTy}>({b}))"
      return s!"(({a}) ^ ({b}))"
    if (fn == ``HShiftLeft.hShiftLeft && args.size == 6) || (fn == ``Nat.shiftLeft && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "shl" args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      if args.size == 6 && isSignedLeanType args[2]! then
        let a ← compileExpr ctx (fuel - 1) true ae
        let b ← compileExpr ctx (fuel - 1) false be
        return s!"(([&](std::int64_t sh_a, std::uint64_t sh_b) constexpr noexcept -> std::int64_t \{ return sh_b >= 64ull ? 0ll : static_cast<std::int64_t>(static_cast<std::uint64_t>(sh_a) << sh_b); })(static_cast<std::int64_t>({a}), static_cast<std::uint64_t>({b})))"
      let a ← compileExpr ctx (fuel - 1) false ae
      if args.size == 6 then
        if let some (cTy, bits) := fixedUnsignedInfo? args[2]! then
          let b ← compileExpr ctx (fuel - 1) false be
          return s!"static_cast<{cTy}>(static_cast<std::uint64_t>(static_cast<{cTy}>({a})) << (static_cast<std::uint64_t>({b}) & {bits - 1}ull))"
      if let some k := extractRawNatLit? be then
        if k < 64 then
          return s!"(static_cast<std::uint64_t>({a}) << {k}u)"
        else
          throwError "Nat.shiftLeft literal shift {k} >= 64 exceeds uint64_t extraction width"
      let b ← compileExpr ctx (fuel - 1) false be
      return s!"(([&](std::uint64_t sh_a, std::uint64_t sh_b) constexpr noexcept -> std::uint64_t \{ return sh_b >= 64ull ? 0ull : static_cast<std::uint64_t>(sh_a << sh_b); })(static_cast<std::uint64_t>({a}), static_cast<std::uint64_t>({b})))"
    if (fn == ``HShiftRight.hShiftRight && args.size == 6) || (fn == ``Nat.shiftRight && args.size == 2) ||
       (fn == ``Int.shiftRight && args.size == 2) then
      if args.size == 6 then
        rejectUnsupportedScalarType "shr" args[2]!
      let (ae, be) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
      if (args.size == 6 && isSignedLeanType args[2]!) || fn == ``Int.shiftRight then
        let a ← compileExpr ctx (fuel - 1) true ae
        let b ← compileExpr ctx (fuel - 1) false be
        return s!"(([&](std::int64_t sh_a, std::uint64_t sh_b) constexpr noexcept -> std::int64_t \{ return sh_b >= 64ull ? (sh_a < 0ll ? -1ll : 0ll) : (sh_a >> sh_b); })(static_cast<std::int64_t>({a}), static_cast<std::uint64_t>({b})))"
      let a ← compileExpr ctx (fuel - 1) false ae
      if args.size == 6 then
        if let some (cTy, bits) := fixedUnsignedInfo? args[2]! then
          let b ← compileExpr ctx (fuel - 1) false be
          return s!"static_cast<{cTy}>(static_cast<{cTy}>({a}) >> (static_cast<std::uint64_t>({b}) & {bits - 1}ull))"
      if let some k := extractRawNatLit? be then
        if k < 64 then
          return s!"(static_cast<std::uint64_t>({a}) >> {k}u)"
        else
          return "0ull"
      let b ← compileExpr ctx (fuel - 1) false be
      return s!"(([&](std::uint64_t sh_a, std::uint64_t sh_b) constexpr noexcept -> std::uint64_t \{ return sh_b >= 64ull ? 0ull : static_cast<std::uint64_t>(sh_a >> sh_b); })(static_cast<std::uint64_t>({a}), static_cast<std::uint64_t>({b})))"
    if fn == ``Min.min && args.size == 4 then
      let s := isSignedLeanType args[0]!
      let a ← compileExpr ctx (fuel - 1) s args[2]!
      let b ← compileExpr ctx (fuel - 1) s args[3]!
      return s!"(({a}) < ({b}) ? ({a}) : ({b}))"
    if fn == ``Max.max && args.size == 4 then
      let s := isSignedLeanType args[0]!
      let a ← compileExpr ctx (fuel - 1) s args[2]!
      let b ← compileExpr ctx (fuel - 1) s args[3]!
      return s!"(({a}) > ({b}) ? ({a}) : ({b}))"

    -- Conditionals in expression position
    if fn == ``ite && args.size == 5 then
      let c ← compileProp ctx (fuel - 1) args[1]!
      let s := signedHint || isSignedLeanType args[0]!
      let t ← compileExpr ctx (fuel - 1) s args[3]!
      let f ← compileExpr ctx (fuel - 1) s args[4]!
      return s!"(({c}) ? ({t}) : ({f}))"
    if fn == ``cond && args.size == 4 then
      let c ← compileExpr ctx (fuel - 1) false args[1]!
      let s := signedHint || isSignedLeanType args[0]!
      let t ← compileExpr ctx (fuel - 1) s args[2]!
      let f ← compileExpr ctx (fuel - 1) s args[3]!
      return s!"(({c}) ? ({t}) : ({f}))"
    if fn == ``dite && args.size == 5 then
      let c ← compileProp ctx (fuel - 1) args[1]!
      let s := signedHint || isSignedLeanType args[0]!
      let t ← withLocalDeclD `_hT args[1]! fun h =>
        compileExpr ctx (fuel - 1) s (args[3]!.beta #[h])
      let f ← withLocalDeclD `_hF (mkApp (mkConst ``Not) args[1]!) fun h =>
        compileExpr ctx (fuel - 1) s (args[4]!.beta #[h])
      return s!"(({c}) ? ({t}) : ({f}))"

    if fn == ``Fin.val && args.size == 2 then
      return ← compileExpr ctx (fuel - 1) false args[1]!
    if fn == ``Array.size && args.size == 2 then
      let arrCpp ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"static_cast<std::uint64_t>(({arrCpp}).size())"
    if fn == ``Array.getInternal && args.size == 4 then
      let arrCpp ← compileExpr ctx (fuel - 1) false args[1]!
      let idxCpp ← compileExpr ctx (fuel - 1) false args[2]!
      return s!"({arrCpp})[static_cast<std::size_t>({idxCpp})]"
    if fn == ``GetElem.getElem && args.size == 8 then
      if args[0]!.consumeMData.isAppOf ``Array then
        let arrCpp ← compileExpr ctx (fuel - 1) false args[5]!
        let idxCpp ← compileExpr ctx (fuel - 1) false args[6]!
        return s!"({arrCpp})[static_cast<std::size_t>({idxCpp})]"
      throwError "dxmt9_cpp_fn%: unsupported GetElem collection `{args[0]!}` in `{e}`"
    if fn == ``Fin.foldl && args.size == 4 then
      let accTy := args[0]!.consumeMData
      rejectUnsupportedScalarType "Fin.foldl accumulator" accTy
      let accSigned := isSignedLeanType accTy
      let accWide := ctx.opts.wideUint64 || accTy.isConstOf ``Nat
      let accCppTy :=
        if accTy.isConstOf ``Bool then "bool"
        else if accTy.isConstOf ``Nat then "std::uint64_t"
        else if accTy.isConstOf ``Int then "std::int64_t"
        else match fixedUnsignedInfo? accTy with
          | some (cTy, _) => cTy
          | none => "auto"
      let accOpts := { ctx.opts with wideUint64 := accWide }
      let accCtx := { ctx with opts := accOpts }
      let nCpp ← compileExpr ctx (fuel - 1) false args[1]!
      let initRaw ← compileExpr accCtx (fuel - 1) accSigned args[3]!
      let initCpp :=
        if isScalarIntCppType accCppTy then s!"static_cast<{accCppTy}>({initRaw})" else initRaw
      let accVar := s!"fold_acc_{ctx.depth}"
      let boundVar := s!"fold_n_{ctx.depth}"
      let idxVar := s!"fold_i_{ctx.depth}"
      let stepRaw ← lambdaBoundedTelescope args[2]! 2 fun fvs body => do
        if fvs.size != 2 then
          throwError "dxmt9_cpp_fn%: Fin.foldl step must take 2 arguments (acc, idx)"
        let ctx' := { accCtx with
          vars := (fvs[0]!.fvarId!, accVar, accCppTy) ::
                  (fvs[1]!.fvarId!, idxVar, "std::uint64_t") :: ctx.vars
          depth := ctx.depth + 1
        }
        compileExpr ctx' (fuel - 1) accSigned body
      let stepCpp :=
        if isScalarIntCppType accCppTy then s!"static_cast<{accCppTy}>({stepRaw})" else stepRaw
      return s!"([&]() constexpr noexcept \{ {accCppTy} {accVar} = {initCpp}; const std::uint64_t {boundVar} = static_cast<std::uint64_t>({nCpp}); for (std::uint64_t {idxVar} = 0ull; {idxVar} < {boundVar}; ++{idxVar}) \{ {accVar} = {stepCpp}; } return {accVar}; }())"
    if fn == ``Complement.complement && args.size == 3 then
      let x ← compileExpr ctx (fuel - 1) false args[2]!
      if let some (cTy, _) := fixedUnsignedInfo? args[0]! then
        return s!"static_cast<{cTy}>(~static_cast<{cTy}>({x}))"
      return s!"(~({x}))"
    if fn == ``UInt8.ofNat && args.size == 1 then
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::uint8_t>({x})"
    if fn == ``UInt16.ofNat && args.size == 1 then
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::uint16_t>({x})"
    if fn == ``UInt32.ofNat && args.size == 1 then
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::uint32_t>({x})"
    if fn == ``UInt64.ofNat && args.size == 1 then
      let x ← compileExpr ctx (fuel - 1) false args[0]!
      return s!"static_cast<std::uint64_t>({x})"
    if fn == ``UInt8.toNat && args.size == 1 then
      return ← compileExpr ctx (fuel - 1) false args[0]!
    if fn == ``UInt16.toNat && args.size == 1 then
      return ← compileExpr ctx (fuel - 1) false args[0]!
    if fn == ``UInt32.toNat && args.size == 1 then
      return ← compileExpr ctx (fuel - 1) false args[0]!
    if fn == ``UInt64.toNat && args.size == 1 then
      return ← compileExpr { ctx with opts := { ctx.opts with wideUint64 := true } } (fuel - 1) false args[0]!
    if fn == ``BitVec.ofNat then
      throwError "dxmt9_cpp_fn%: unsupported BitVec.ofNat in `{e}`"
    if fn == ``Nat.testBit && args.size == 2 then
      let a ← compileExpr ctx (fuel - 1) false args[0]!
      if let some k := extractRawNatLit? args[1]! then
        if k < 64 then
          return s!"(((static_cast<std::uint64_t>({a}) >> {k}u) & 1ull) != 0ull)"
        else
          throwError "Nat.testBit literal bit index {k} >= 64 exceeds uint64_t extraction width"
      let b ← compileExpr ctx (fuel - 1) false args[1]!
      return s!"(([&](std::uint64_t tb_a, std::uint64_t tb_b) constexpr noexcept -> bool \{ return tb_b < 64ull && (((tb_a >> tb_b) & 1ull) != 0ull); })(static_cast<std::uint64_t>({a}), static_cast<std::uint64_t>({b})))"

    -- Option primitives
    if fn == ``Option.none then
      return "std::nullopt"
    if fn == ``Option.some && args.size == 2 then
      let s := isSignedLeanType args[0]!
      let innerCpp ← compileExpr ctx (fuel - 1) s args[1]!
      if ctx.retType.startsWith "std::optional<" && ctx.retType.endsWith ">" then
        let innerTy := (ctx.retType.drop 14).dropEnd 1 |>.toString
        if isScalarIntCppType innerTy then
          return s!"std::optional<{innerTy}>\{static_cast<{innerTy}>({innerCpp})}"
      return innerCpp
    if fn == ``Option.isSome && args.size == 2 then
      -- Push `Option.isSome` into `ite` / `dite` / `Option.some` / `Option.none`
      let inner ← reduceProjAndBeta ctx (fuel - 1) args[1]!
      let (ifn, iargs) := inner.getAppFnArgs
      if ifn == ``Option.some then return "true"
      if ifn == ``Option.none then return "false"
      if ifn == ``ite && iargs.size == 5 then
        let c ← compileProp ctx (fuel - 1) iargs[1]!
        let t ← compileExpr ctx (fuel - 1) false (mkApp2 (mkConst ``Option.isSome [Level.zero]) args[0]! iargs[3]!)
        let f ← compileExpr ctx (fuel - 1) false (mkApp2 (mkConst ``Option.isSome [Level.zero]) args[0]! iargs[4]!)
        if t == "true" && f == "false" then return c
        return s!"(({c}) ? ({t}) : ({f}))"
      if let some (.defnInfo di) := env.find? ifn then
        return ← compileExpr ctx (fuel - 1) false
          (mkApp2 (mkConst ``Option.isSome [Level.zero]) args[0]! (di.value.beta iargs))
      let x ← compileExpr ctx (fuel - 1) false inner
      return s!"(({x}).has_value())"

    -- `casesOn` in expression position (push through `ite`, handle `Bool`/`Option`/enum)
    if isCasesOnName fn then
      let indName := fn.getPrefix
      if let some (.inductInfo indInfo) := env.find? indName then
        let majorIdx := indInfo.numParams + 1 + indInfo.numIndices
        if majorIdx < args.size then
          let scrut ← reduceProjAndBeta ctx (fuel - 1) args[majorIdx]!
          let (sfn, sargs) := scrut.getAppFnArgs
          -- Beta-reduce known constructor scrutinization immediately
          if let some ctorPos := indInfo.ctors.idxOf? sfn then
            let minorIdx := majorIdx + 1 + ctorPos
            if minorIdx < args.size then
              let ctorFields := sargs.extract indInfo.numParams sargs.size
              return ← compileExpr ctx (fuel - 1) signedHint (args[minorIdx]!.beta ctorFields)
          -- Push `casesOn` through `ite` on scrutinee
          if sfn == ``ite && sargs.size == 5 then
            let c ← compileProp ctx (fuel - 1) sargs[1]!
            let tScrut := sargs[3]!
            let fScrut := sargs[4]!
            let tApp := mkAppN (e.getAppFn) (args.set! majorIdx tScrut)
            let fApp := mkAppN (e.getAppFn) (args.set! majorIdx fScrut)
            let tCpp ← compileExpr ctx (fuel - 1) signedHint tApp
            let fCpp ← compileExpr ctx (fuel - 1) signedHint fApp
            return s!"(({c}) ? ({tCpp}) : ({fCpp}))"
          -- Unfold helper definition in scrutinee if not in `callMap`
          if ctx.opts.callMap.all (fun p => p.1 != sfn) &&
             ctx.opts.ctorMap.all (fun p => p.1 != sfn) then
            if let some (.defnInfo di) := env.find? sfn then
              let unfoldedScrut := di.value.beta sargs
              let newApp := mkAppN (e.getAppFn) (args.set! majorIdx unfoldedScrut)
              return ← compileExpr ctx (fuel - 1) signedHint newApp
          -- `Decidable.casesOn` (generated by Lean `match` on Nat literals)
          if indName == ``Decidable && majorIdx + 2 < args.size then
            let propExpr := args[0]!
            let c ← compileProp ctx (fuel - 1) propExpr
            let fCpp ← lambdaBoundedTelescope args[majorIdx + 1]! 1 fun _ fb =>
              compileExpr ctx (fuel - 1) signedHint fb
            let tCpp ← lambdaBoundedTelescope args[majorIdx + 2]! 1 fun _ tb =>
              compileExpr ctx (fuel - 1) signedHint tb
            return s!"(({c}) ? ({tCpp}) : ({fCpp}))"
          -- Single-constructor structure destructuring (`casesOn` -> bind non-fvar scrutinee once)
          let fields := getStructureFields env indName
          if indInfo.ctors.length == 1 && !fields.isEmpty && majorIdx + 1 < args.size then
            let scrutCpp ← compileExpr ctx (fuel - 1) false scrut
            if scrut.isFVar then
              return ← lambdaBoundedTelescope args[majorIdx + 1]! fields.size fun fvs body => do
                let mut nextVars := ctx.vars
                for k in [0:fvs.size] do
                  let fTy ← inferType fvs[k]!
                  let cppHint := if isSignedLeanType fTy then "std::int64_t" else "auto"
                  nextVars := (fvs[k]!.fvarId!, s!"({scrutCpp}).{fields[k]!}", cppHint) :: nextVars
                compileExpr { ctx with vars := nextVars } (fuel - 1) signedHint body
            else
              let scrutVar := s!"scrut_{ctx.depth}"
              let bodyCpp ← lambdaBoundedTelescope args[majorIdx + 1]! fields.size fun fvs body => do
                let mut nextVars := ctx.vars
                for k in [0:fvs.size] do
                  let fTy ← inferType fvs[k]!
                  let cppHint := if isSignedLeanType fTy then "std::int64_t" else "auto"
                  nextVars := (fvs[k]!.fvarId!, s!"({scrutVar}).{fields[k]!}", cppHint) :: nextVars
                compileExpr { ctx with vars := nextVars, depth := ctx.depth + 1 } (fuel - 1) signedHint body
              return s!"([&]() constexpr noexcept \{ const auto {scrutVar} = {scrutCpp}; return {bodyCpp}; }())"
          -- `Bool.casesOn`
          if indName == ``Bool && majorIdx + 2 < args.size then
            let c ← compileExpr ctx (fuel - 1) false scrut
            let fCpp ← compileExpr ctx (fuel - 1) signedHint args[majorIdx + 1]!
            let tCpp ← compileExpr ctx (fuel - 1) signedHint args[majorIdx + 2]!
            return s!"(({c}) ? ({tCpp}) : ({fCpp}))"
          -- Enum `casesOn` as nested ternary (fail-closed default arm)
          let mappedCount := indInfo.ctors.foldl (fun acc cn =>
            if ctx.opts.ctorMap.any (fun p => p.1 == cn) then acc + 1 else acc) 0
          if mappedCount > 0 && mappedCount < indInfo.ctors.length then
            throwError "dxmt9_cpp_fn%: partial ctorMap for enum `{indName}` ({mappedCount}/{indInfo.ctors.length} constructors mapped)"
          let resTy ← inferType e
          let resTyClean := resTy.consumeMData.headBeta
          let defaultVal ←
            if resTyClean.isConstOf ``Bool then
              pure "false"
            else if resTyClean.isAppOf ``Option then
              pure "std::nullopt"
            else if resTyClean.isConstOf ``Nat || isSignedLeanType resTyClean ||
                    resTyClean.isConstOf ``UInt8 || resTyClean.isConstOf ``UInt16 ||
                    resTyClean.isConstOf ``UInt32 || resTyClean.isConstOf ``UInt64 then
              pure (formatNatLit 0 (isSignedLeanType resTyClean) ctx.opts.wideUint64)
            else if let some d := ctx.opts.defaultExpr then
              pure d
            else
              throwError "dxmt9_cpp_fn%: enum expression switch on `{indName}` returning non-scalar type '{resTy}' requires explicit `default \"...\"` clause"
          let scrutCpp ← compileExpr ctx (fuel - 1) false scrut
          let mut branches : List (String × String) := []
          let mut ctorIdx := 0
          for ctorName in indInfo.ctors do
            let minorIdx := majorIdx + 1 + ctorIdx
            if minorIdx < args.size then
              let tagCpp := match ctx.opts.ctorMap.find? (fun p => p.1 == ctorName) with
                | some (_, m) => m
                | none => s!"{ctorIdx}u"
              let armCpp ← compileExpr ctx (fuel - 1) signedHint args[minorIdx]!
              branches := branches ++ [(tagCpp, armCpp)]
            ctorIdx := ctorIdx + 1
          if branches.isEmpty then
            throwError "dxmt9_cpp_fn%: empty casesOn for {indName}"
          let expr := branches.reverse.foldl (fun acc (tag, arm) =>
            s!"((({scrutCpp}) == {tag}) ? ({arm}) : ({acc}))") defaultVal
          return expr

    -- Unfold Lean helper definitions, constants, and compiler-generated `*.match_*` matchers
    if let some (.defnInfo di) := env.find? fn then
      return ← compileExpr ctx (fuel - 1) signedHint (di.value.beta args)

    throwError "dxmt9_cpp_fn%: unsupported Expr head `{fn}` in: {e}"

/-- Compile a Lean body `Expr` into idiomatic indented C++23 statements returning `ctx.retType`. -/
private partial def compileReturn (ctx : CompileCtx) (fuel : Nat) (indent : String) (e : Expr) :
    MetaM (List String) := do
  if fuel == 0 then
    throwError "dxmt9_cpp_fn%: fuel exhausted compiling return body: {e}"
  let e ← reduceProjAndBeta ctx fuel e
  match e with
  | .letE n ty val body _ =>
    let vName := sanitizeLocalName n ctx.depth
    let valCpp ←
      if ty.isProp then compileProp ctx (fuel - 1) val
      else compileExpr ctx (fuel - 1) (isSignedLeanType ty) val
    withLocalDeclD n ty fun fv => do
      let bodyInst := body.instantiate1 fv
      let ctx' := { ctx with
        vars := (fv.fvarId!, vName, if ty.isProp then "bool" else if isSignedLeanType ty then "std::int64_t" else "auto") :: ctx.vars
        depth := ctx.depth + 1
      }
      let rest ← compileReturn ctx' (fuel - 1) indent bodyInst
      return (s!"{indent}const auto {vName} = {valCpp};") :: rest
  | _ =>
    let (fn, args) := e.getAppFnArgs
    let env ← getEnv
    -- Emit idiomatic `if (...) { ... } else { ... }` for top-level `ite`/`dite`/`cond`
    if fn == ``ite && args.size == 5 then
      let c ← compileProp ctx (fuel - 1) args[1]!
      let tLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[3]!
      let fLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[4]!
      return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
    if fn == ``cond && args.size == 4 then
      let c ← compileExpr ctx (fuel - 1) false args[1]!
      let tLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[2]!
      let fLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[3]!
      return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
    if fn == ``dite && args.size == 5 then
      let c ← compileProp ctx (fuel - 1) args[1]!
      let tLines ← withLocalDeclD `_hT args[1]! fun h =>
        compileReturn ctx (fuel - 1) (indent ++ "  ") (args[3]!.beta #[h])
      let fLines ← withLocalDeclD `_hF (mkApp (mkConst ``Not) args[1]!) fun h =>
        compileReturn ctx (fuel - 1) (indent ++ "  ") (args[4]!.beta #[h])
      return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
    -- Push `casesOn` through `ite` / helper definitions in return position
    if isCasesOnName fn then
      let indName := fn.getPrefix
      if let some (.inductInfo indInfo) := env.find? indName then
        let majorIdx := indInfo.numParams + 1 + indInfo.numIndices
        if majorIdx < args.size then
          let scrut ← reduceProjAndBeta ctx (fuel - 1) args[majorIdx]!
          let (sfn, sargs) := scrut.getAppFnArgs
          if let some ctorPos := indInfo.ctors.idxOf? sfn then
            let minorIdx := majorIdx + 1 + ctorPos
            if minorIdx < args.size then
              let ctorFields := sargs.extract indInfo.numParams sargs.size
              return ← compileReturn ctx (fuel - 1) indent (args[minorIdx]!.beta ctorFields)
          if sfn == ``ite && sargs.size == 5 then
            let c ← compileProp ctx (fuel - 1) sargs[1]!
            let tApp := mkAppN (e.getAppFn) (args.set! majorIdx sargs[3]!)
            let fApp := mkAppN (e.getAppFn) (args.set! majorIdx sargs[4]!)
            let tLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") tApp
            let fLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") fApp
            return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
          if ctx.opts.callMap.all (fun p => p.1 != sfn) &&
             ctx.opts.ctorMap.all (fun p => p.1 != sfn) then
            if let some (.defnInfo di) := env.find? sfn then
              let newApp := mkAppN (e.getAppFn) (args.set! majorIdx (di.value.beta sargs))
              return ← compileReturn ctx (fuel - 1) indent newApp
          -- `Decidable.casesOn` (generated by Lean `match` on Nat literals)
          if indName == ``Decidable && majorIdx + 2 < args.size then
            let propExpr := args[0]!
            let c ← compileProp ctx (fuel - 1) propExpr
            let fLines ← lambdaBoundedTelescope args[majorIdx + 1]! 1 fun _ fb =>
              compileReturn ctx (fuel - 1) (indent ++ "  ") fb
            let tLines ← lambdaBoundedTelescope args[majorIdx + 2]! 1 fun _ tb =>
              compileReturn ctx (fuel - 1) (indent ++ "  ") tb
            return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
          -- Single-constructor structure destructuring (`casesOn` -> bind non-fvar scrutinee once)
          let fields := getStructureFields env indName
          if indInfo.ctors.length == 1 && !fields.isEmpty && majorIdx + 1 < args.size then
            let scrutCpp ← compileExpr ctx (fuel - 1) false scrut
            if scrut.isFVar then
              return ← lambdaBoundedTelescope args[majorIdx + 1]! fields.size fun fvs body => do
                let mut nextVars := ctx.vars
                for k in [0:fvs.size] do
                  let fTy ← inferType fvs[k]!
                  let cppHint := if isSignedLeanType fTy then "std::int64_t" else "auto"
                  nextVars := (fvs[k]!.fvarId!, s!"({scrutCpp}).{fields[k]!}", cppHint) :: nextVars
                compileReturn { ctx with vars := nextVars } (fuel - 1) indent body
            else
              let scrutVar := s!"scrut_{ctx.depth}"
              let bodyLines ← lambdaBoundedTelescope args[majorIdx + 1]! fields.size fun fvs body => do
                let mut nextVars := ctx.vars
                for k in [0:fvs.size] do
                  let fTy ← inferType fvs[k]!
                  let cppHint := if isSignedLeanType fTy then "std::int64_t" else "auto"
                  nextVars := (fvs[k]!.fvarId!, s!"({scrutVar}).{fields[k]!}", cppHint) :: nextVars
                compileReturn { ctx with vars := nextVars, depth := ctx.depth + 1 } (fuel - 1) indent body
              return (s!"{indent}const auto {scrutVar} = {scrutCpp};") :: bodyLines
          -- `Bool.casesOn`
          if indName == ``Bool && majorIdx + 2 < args.size then
            let c ← compileExpr ctx (fuel - 1) false scrut
            let fLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[majorIdx + 1]!
            let tLines ← compileReturn ctx (fuel - 1) (indent ++ "  ") args[majorIdx + 2]!
            return [s!"{indent}if ({formatIfCond c}) \{"] ++ tLines ++ [s!"{indent}} else \{"] ++ fLines ++ [s!"{indent}}"]
          -- `Option.casesOn` (must precede generic enum switch)
          if indName == ``Option && majorIdx + 2 < args.size then
            let scrutCpp ← compileExpr ctx (fuel - 1) false scrut
            let optVar := s!"opt_{ctx.depth}"
            let noneLines ← compileReturn { ctx with depth := ctx.depth + 1 } (fuel - 1) (indent ++ "  ") args[majorIdx + 1]!
            let someLines ← lambdaBoundedTelescope args[majorIdx + 2]! 1 fun fvs body => do
              let someVar := s!"(*{optVar})"
              let ctx' := { ctx with
                vars := (fvs[0]!.fvarId!, someVar, "auto") :: ctx.vars
                depth := ctx.depth + 1
              }
              compileReturn ctx' (fuel - 1) (indent ++ "  ") body
            return [s!"{indent}if (const auto {optVar} = {scrutCpp}; {optVar}.has_value()) \{"] ++
                   someLines ++ [s!"{indent}} else \{"] ++ noneLines ++ [s!"{indent}}"]
          -- Enum `casesOn` -> C++ `switch` (fail-closed default arm)
          let mappedCount := indInfo.ctors.foldl (fun acc cn =>
            if ctx.opts.ctorMap.any (fun p => p.1 == cn) then acc + 1 else acc) 0
          if mappedCount > 0 && mappedCount < indInfo.ctors.length then
            throwError "dxmt9_cpp_fn%: partial ctorMap for enum `{indName}` ({mappedCount}/{indInfo.ctors.length} constructors mapped)"
          let defaultReturn ←
            if let some d := ctx.opts.defaultExpr then
              pure d
            else if ctx.retType == "bool" then
              pure "false"
            else if ctx.retType.startsWith "std::optional<" then
              pure "std::nullopt"
            else if isScalarIntCppType ctx.retType then
              pure s!"static_cast<{ctx.retType}>(0)"
            else
              throwError "dxmt9_cpp_fn%: enum switch returning non-scalar type '{ctx.retType}' requires explicit `default \"...\"` clause"
          let scrutCpp ← compileExpr ctx (fuel - 1) false scrut
          let mut switchLines : List String := [s!"{indent}switch ({scrutCpp}) \{"]
          let mut ctorIdx := 0
          for ctorName in indInfo.ctors do
            let minorIdx := majorIdx + 1 + ctorIdx
            if minorIdx < args.size then
              let tagCpp := match ctx.opts.ctorMap.find? (fun p => p.1 == ctorName) with
                | some (_, m) => m
                | none => s!"{ctorIdx}u"
              let armLines ← compileReturn ctx (fuel - 1) (indent ++ "    ") args[minorIdx]!
              if armLines.length > 1 then
                switchLines := switchLines ++ [s!"{indent}  case {tagCpp}: \{"] ++ armLines ++ [s!"{indent}  }"]
              else
                switchLines := switchLines ++ [s!"{indent}  case {tagCpp}:"] ++ armLines
            ctorIdx := ctorIdx + 1
          switchLines := switchLines ++ [s!"{indent}  default:", s!"{indent}    return {defaultReturn};"]
          return switchLines ++ [s!"{indent}}"]
    -- Unfold top-level helper/matcher `def` not in `callMap`/`ctorMap`/`structMap`
    if ctx.opts.callMap.all (fun p => p.1 != fn) &&
       ctx.opts.ctorMap.all (fun p => p.1 != fn) &&
       ctx.opts.structMap.all (fun p => p.1 != fn) &&
       !isDoNotUnfoldBuiltin fn then
      if let some (.defnInfo di) := env.find? fn then
        return ← compileReturn ctx (fuel - 1) indent (di.value.beta args)

    let exprCpp ← compileExpr ctx fuel (isSignedCppType ctx.retType) e
    return [s!"{indent}return {wrapReturnExpr ctx.retType exprCpp};"]

end

private def containsSubstr (haystack needle : String) : Bool :=
  (haystack.splitOn needle).length > 1

private def validateCppParamCompat (fnName : Name) (pName : String) (leanTy : Expr)
    (cppTy : String) : MetaM Unit := do
  let t := leanTy.consumeMData
  rejectUnsupportedScalarType s!"param `{pName}` of `{fnName}`" t
  if t.isConstOf ``Bool && cppTy != "bool" then
    throwError "dxmt9_cpp_fn%: `{fnName}` param `{pName}` is Lean Bool but C++ type is '{cppTy}'"
  if t.isConstOf ``Int && !isSignedCppType cppTy then
    throwError "dxmt9_cpp_fn%: `{fnName}` param `{pName}` is Lean Int but C++ type '{cppTy}' is not signed"
  if t.isAppOf ``Array && !containsSubstr cppTy "std::span<" then
    throwError "dxmt9_cpp_fn%: `{fnName}` param `{pName}` is Lean Array but C++ type '{cppTy}' is not std::span<...>"
  if let some (expectedTy, _) := fixedUnsignedInfo? t then
    if cppTy != expectedTy then
      throwError "dxmt9_cpp_fn%: `{fnName}` param `{pName}` is Lean '{t}' but C++ type is '{cppTy}' (expected '{expectedTy}')"

/-- Extract a Lean `def` from the kernel `Environment` into a C++23 `constexpr` function. -/
def extractCppFunction (leanName : Name) (cppName : String)
    (params : List (String × String × Option String)) (retType : String)
    (opts : ExtractOptions := {}) : MetaM String := do
  let env ← getEnv
  let some (.defnInfo di) := env.find? leanName
    | throwError "dxmt9_cpp_fn%: `{leanName}` is not a Lean definition in the current environment"
  -- Validate ctorMap entries: real ctors, no duplicate keys, no duplicate RHS within one inductive.
  let mut seenCtorKeys : List Name := []
  let mut seenCtorRhs : List (Name × String) := []
  for (cn, rhs) in opts.ctorMap do
    if seenCtorKeys.contains cn then
      throwError "dxmt9_cpp_fn%: duplicate ctorMap key `{cn}` in `{cppName}`"
    let some (.ctorInfo ci) := env.find? cn
      | throwError "dxmt9_cpp_fn%: ctorMap key `{cn}` is not a constructor in `{cppName}`"
    if seenCtorRhs.contains (ci.induct, rhs) then
      throwError "dxmt9_cpp_fn%: duplicate ctorMap RHS '{rhs}' for inductive `{ci.induct}` in `{cppName}`"
    seenCtorKeys := cn :: seenCtorKeys
    seenCtorRhs := (ci.induct, rhs) :: seenCtorRhs
  -- Validate callMap entries: real definitions, no duplicate keys.
  let mut seenCallKeys : List Name := []
  for (fnKey, _) in opts.callMap do
    if seenCallKeys.contains fnKey then
      throwError "dxmt9_cpp_fn%: duplicate callMap key `{fnKey}` in `{cppName}`"
    let some (.defnInfo _) := env.find? fnKey
      | throwError "dxmt9_cpp_fn%: callMap key `{fnKey}` is not a definition in `{cppName}`"
    seenCallKeys := fnKey :: seenCallKeys
  let wide64 := opts.wideUint64 || isUint64CppType retType ||
                params.any (fun p => isUint64CppType p.2.1)
  let effOpts := { opts with wideUint64 := wide64 }
  lambdaBoundedTelescope di.value params.length fun fvars body => do
    if fvars.size != params.length then
      throwError "dxmt9_cpp_fn%: `{leanName}` arity mismatch: expected {params.length} params, found {fvars.size}"
    let mut varBindings : List (FVarId × String × String) := []
    for i in [0:params.length] do
      let (pName, pTy, _) := params[i]!
      let fTy ← inferType fvars[i]!
      validateCppParamCompat leanName pName fTy pTy
      varBindings := varBindings ++ [(fvars[i]!.fvarId!, pName, pTy)]
    let ctx : CompileCtx := {
      vars := varBindings
      opts := effOpts
      retType := retType
      depth := 0
    }
    let bodyLines ← compileReturn ctx 192 "  " body
    let paramDecls := params.map fun (pName, pTy, dflt) =>
      match dflt with
      | some d => s!"{pTy} {pName} = {d}"
      | none => s!"{pTy} {pName}"
    let sig := s!"[[nodiscard]] inline constexpr {retType} {cppName}({String.intercalate ", " paramDecls}) noexcept \{"
    let lines :=
      [ s!"// @lean-extracted: {leanName}"
      , sig
      ] ++ bodyLines ++ [ "}" ]
    return String.intercalate "\n" lines

/-- Extract a finite nullary Lean `inductive` into a closed C++23 `enum class`. -/
def extractCppEnum (indName : Name) (cppName : String)
    (underlyingTy : String := "std::uint8_t") : MetaM String := do
  let env ← getEnv
  let some (.inductInfo indInfo) := env.find? indName
    | throwError "dxmt9_cpp_enum%: `{indName}` is not an inductive type"
  if indInfo.ctors.isEmpty then
    throwError "dxmt9_cpp_enum%: `{indName}` has no constructors"
  let mut lines : List String :=
    [ s!"// @lean-extracted-type: {indName}"
    , s!"enum class {cppName} : {underlyingTy} \{"
    ]
  let mut idx := 0
  for ctorName in indInfo.ctors do
    let some (.ctorInfo ci) := env.find? ctorName
      | throwError "dxmt9_cpp_enum%: missing constructor info for `{ctorName}`"
    if ci.numFields != 0 then
      throwError "dxmt9_cpp_enum%: constructor `{ctorName}` has {ci.numFields} field(s); only nullary enums are supported"
    let leaf := match ctorName with
      | .str _ s => s
      | _ => toString ctorName
    lines := lines ++ [s!"  {toPascalCase leaf} = {idx}u,"]
    idx := idx + 1
  lines := lines ++ ["};"]
  return String.intercalate "\n" lines

/-- Extract a Lean `structure` into a standard-layout C++23 POD `struct` with default initializers. -/
def extractCppStruct (structName : Name) (cppName : String)
    (overrides : List (String × String × Option String) := [])
    (typeMap : List (Name × String) := [])
    (wide64 : Bool := false) : MetaM String := do
  let env ← getEnv
  if !isStructure env structName then
    throwError "dxmt9_cpp_struct%: `{structName}` is not a Lean structure"
  let fields := getStructureFields env structName
  let ctorInfo := getStructureCtor env structName
  for (ovName, _, _) in overrides do
    if fields.all (fun f => f.toString != ovName) then
      throwError "dxmt9_cpp_struct%: unknown field override `{ovName}` for structure `{structName}`"
  let fieldLines ← forallTelescope ctorInfo.type fun fvars _ => do
    if fvars.size < ctorInfo.numParams + fields.size then
      throwError "dxmt9_cpp_struct%: constructor arity mismatch for `{structName}`"
    let mut out : List String := []
    for i in [0:fields.size] do
      let fName := fields[i]!.toString
      let fTy ← inferType fvars[ctorInfo.numParams + i]!
      let (cppTy, dflt) ← match overrides.find? (fun p => p.1 == fName) with
        | some (_, ovTy, some ovDef) => pure (ovTy, ovDef)
        | some (_, ovTy, none) => pure (ovTy, defaultCppInitForType ovTy)
        | none =>
          let inferred ← inferCppFieldType fTy wide64 typeMap
          pure (inferred, defaultCppInitForType inferred)
      out := out ++ [s!"  {cppTy} {fName} = {dflt};"]
    return out
  let lines :=
    [ s!"// @lean-extracted-type: {structName}"
    , s!"struct {cppName} \{"
    ] ++ fieldLines ++ ["};"]
  return String.intercalate "\n" lines

-- ============================================================================
-- Compile-time Term Elaborator Syntax: `dxmt9_cpp_fn%`, `dxmt9_cpp_enum%`, `dxmt9_cpp_struct%`
-- ============================================================================

declare_syntax_cat dxmt9CppParam
syntax ident ":" str ("=" str)? : dxmt9CppParam

declare_syntax_cat dxmt9CppMapEntry
syntax ident "=>" str : dxmt9CppMapEntry

declare_syntax_cat dxmt9CppStructEntry
syntax ident "=>" str ("[" str,* "]")? : dxmt9CppStructEntry

declare_syntax_cat dxmt9CppClause
syntax "using" "(" dxmt9CppMapEntry,* ")" : dxmt9CppClause
syntax "ctors" "(" dxmt9CppMapEntry,* ")" : dxmt9CppClause
syntax "structs" "(" dxmt9CppStructEntry,* ")" : dxmt9CppClause
syntax "auto_enums" "(" dxmt9CppMapEntry,* ")" : dxmt9CppClause
syntax "auto_structs" "(" dxmt9CppStructEntry,* ")" : dxmt9CppClause
syntax "wide64" : dxmt9CppClause
syntax "default" str : dxmt9CppClause

syntax "dxmt9_cpp_fn%" ident "as" str "(" dxmt9CppParam,* ")" "->" str dxmt9CppClause* : term
syntax "dxmt9_cpp_enum%" ident "as" str (":" str)? : term
syntax "dxmt9_cpp_struct%" ident "as" str ("(" dxmt9CppParam,* ")")? ("types" "(" dxmt9CppMapEntry,* ")")? ("wide64")? : term

private def parseMapEntries (entries : Array (TSyntax `dxmt9CppMapEntry)) :
    TermElabM (List (Name × String)) := do
  let mut out : List (Name × String) := []
  for entry in entries do
    match entry with
    | `(dxmt9CppMapEntry| $id:ident => $cpp:str) =>
      let nm ← realizeGlobalConstNoOverloadWithInfo id
      out := out ++ [(nm, cpp.getString)]
    | _ => throwUnsupportedSyntax
  return out

private def parseStructEntries (entries : Array (TSyntax `dxmt9CppStructEntry)) :
    TermElabM (List (Name × String × List String)) := do
  let mut out : List (Name × String × List String) := []
  for entry in entries do
    match entry with
    | `(dxmt9CppStructEntry| $id:ident => $cpp:str) =>
      let nm ← realizeGlobalConstNoOverloadWithInfo id
      out := out ++ [(nm, cpp.getString, [])]
    | `(dxmt9CppStructEntry| $id:ident => $cpp:str [ $casts,* ]) =>
      let nm ← realizeGlobalConstNoOverloadWithInfo id
      let castList := casts.getElems.toList.map (·.getString)
      out := out ++ [(nm, cpp.getString, castList)]
    | _ => throwUnsupportedSyntax
  return out

elab_rules : term
  | `(dxmt9_cpp_fn% $fnId:ident as $cppName:str ( $ps,* ) -> $retTy:str $clauses:dxmt9CppClause*) => do
    let leanName ← realizeGlobalConstNoOverloadWithInfo fnId
    let mut params : List (String × String × Option String) := []
    for p in ps.getElems do
      match p with
      | `(dxmt9CppParam| $pId:ident : $pTy:str) =>
        params := params ++ [(pId.getId.toString, pTy.getString, none)]
      | `(dxmt9CppParam| $pId:ident : $pTy:str = $dflt:str) =>
        params := params ++ [(pId.getId.toString, pTy.getString, some dflt.getString)]
      | _ => throwUnsupportedSyntax
    let mut callMap : List (Name × String) := []
    let mut ctorMap : List (Name × String) := []
    let mut structMap : List (Name × String × List String) := []
    let mut wideUint64 := false
    let mut defaultExpr : Option String := none
    for clause in clauses do
      match clause with
      | `(dxmt9CppClause| using ( $entries,* )) =>
        callMap := callMap ++ (← parseMapEntries entries.getElems)
      | `(dxmt9CppClause| ctors ( $entries,* )) =>
        ctorMap := ctorMap ++ (← parseMapEntries entries.getElems)
      | `(dxmt9CppClause| structs ( $entries,* )) =>
        structMap := structMap ++ (← parseStructEntries entries.getElems)
      | `(dxmt9CppClause| auto_enums ( $entries,* )) =>
        let env ← getEnv
        for (indName, cppEnum) in (← parseMapEntries entries.getElems) do
          let some (.inductInfo indInfo) := env.find? indName
            | throwError "dxmt9_cpp_fn%: auto_enums `{indName}` is not an inductive type"
          for cn in indInfo.ctors do
            let some (.ctorInfo ci) := env.find? cn
              | throwError "dxmt9_cpp_fn%: missing constructor info for `{cn}`"
            if ci.numFields != 0 then
              throwError "dxmt9_cpp_fn%: auto_enums constructor `{cn}` has {ci.numFields} field(s); only nullary enums are supported"
            let leaf := match cn with
              | .str _ s => s
              | _ => toString cn
            ctorMap := ctorMap ++ [(cn, s!"{cppEnum}::{toPascalCase leaf}")]
      | `(dxmt9CppClause| auto_structs ( $entries,* )) =>
        let env ← getEnv
        for (structName, cppStruct, casts) in (← parseStructEntries entries.getElems) do
          if !isStructure env structName then
            throwError "dxmt9_cpp_fn%: auto_structs `{structName}` is not a Lean structure"
          let ci := getStructureCtor env structName
          structMap := structMap ++ [(ci.name, cppStruct, casts)]
      | `(dxmt9CppClause| wide64) =>
        wideUint64 := true
      | `(dxmt9CppClause| default $d:str) =>
        defaultExpr := some d.getString
      | _ => throwUnsupportedSyntax
    let extracted ← extractCppFunction leanName cppName.getString params retTy.getString
      { callMap, ctorMap, structMap, wideUint64, defaultExpr }
    return mkStrLit extracted
  | `(dxmt9_cpp_enum% $indId:ident as $cppName:str $[: $underlyingTy:str]?) => do
    let indName ← realizeGlobalConstNoOverloadWithInfo indId
    let uTy := match underlyingTy with
      | some s => s.getString
      | none => "std::uint8_t"
    let extracted ← extractCppEnum indName cppName.getString uTy
    return mkStrLit extracted
  | `(dxmt9_cpp_struct% $stId:ident as $cppName:str $[( $ovParams:dxmt9CppParam,* )]? $[types ( $tyEntries:dxmt9CppMapEntry,* )]? $[wide64%$w64]?) => do
    let stName ← realizeGlobalConstNoOverloadWithInfo stId
    let mut overrides : List (String × String × Option String) := []
    if let some ps := ovParams then
      for p in ps.getElems do
        match p with
        | `(dxmt9CppParam| $pId:ident : $pTy:str) =>
          overrides := overrides ++ [(pId.getId.toString, pTy.getString, none)]
        | `(dxmt9CppParam| $pId:ident : $pTy:str = $dflt:str) =>
          overrides := overrides ++ [(pId.getId.toString, pTy.getString, some dflt.getString)]
        | _ => throwUnsupportedSyntax
    let typeMap ← match tyEntries with
      | some es => parseMapEntries es.getElems
      | none => pure []
    let extracted ← extractCppStruct stName cppName.getString overrides typeMap w64.isSome
    return mkStrLit extracted

private def f20U32SubWrap (a b : UInt32) : Bool := (a - b) == 0
private def f20U32AddWrap (a b : UInt32) : Bool := (a + b) < b
private def f20U32MulWrap (a b : UInt32) : Bool := (a * b) == 0
private def f20NatShr32 (a : Nat) : Nat := (a + 1) >>> 1
private def f20NatTestBit32 (a : Nat) : Bool := (a + 1).testBit 32
private def f20NatShl32 (a : Nat) : Bool := (a <<< 32) == 0
private def f20IntEdiv (a b : Int) : Int := a / b
private def f20IntEmod (a b : Int) : Int := a % b
private def f20IntShr (a : Int) (n : Nat) : Int := a >>> n

private theorem f20_cpp_extract_boundary_regression :
    (dxmt9_cpp_fn% f20U32SubWrap as "f20U32SubWrap"
      (a : "std::uint32_t", b : "std::uint32_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20U32SubWrap\n[[nodiscard]] inline constexpr bool f20U32SubWrap(std::uint32_t a, std::uint32_t b) noexcept {\n  return ((static_cast<std::uint32_t>(static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) - static_cast<std::uint64_t>(static_cast<std::uint32_t>(b)))) == (static_cast<std::uint32_t>(0u)));\n}" ∧
    (dxmt9_cpp_fn% f20U32AddWrap as "f20U32AddWrap"
      (a : "std::uint32_t", b : "std::uint32_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20U32AddWrap\n[[nodiscard]] inline constexpr bool f20U32AddWrap(std::uint32_t a, std::uint32_t b) noexcept {\n  return ((static_cast<std::uint32_t>(static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) + static_cast<std::uint64_t>(static_cast<std::uint32_t>(b)))) < (b));\n}" ∧
    (dxmt9_cpp_fn% f20U32MulWrap as "f20U32MulWrap"
      (a : "std::uint32_t", b : "std::uint32_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20U32MulWrap\n[[nodiscard]] inline constexpr bool f20U32MulWrap(std::uint32_t a, std::uint32_t b) noexcept {\n  return ((static_cast<std::uint32_t>(static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) * static_cast<std::uint64_t>(static_cast<std::uint32_t>(b)))) == (static_cast<std::uint32_t>(0u)));\n}" ∧
    (dxmt9_cpp_fn% f20NatShr32 as "f20NatShr32"
      (a : "std::uint64_t") -> "std::uint64_t") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20NatShr32\n[[nodiscard]] inline constexpr std::uint64_t f20NatShr32(std::uint64_t a) noexcept {\n  return static_cast<std::uint64_t>((static_cast<std::uint64_t>((static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(1ull))) >> 1u));\n}" ∧
    (dxmt9_cpp_fn% f20NatTestBit32 as "f20NatTestBit32"
      (a : "std::uint64_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20NatTestBit32\n[[nodiscard]] inline constexpr bool f20NatTestBit32(std::uint64_t a) noexcept {\n  return (((static_cast<std::uint64_t>((static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(1ull))) >> 32u) & 1ull) != 0ull);\n}" ∧
    (dxmt9_cpp_fn% f20NatShl32 as "f20NatShl32"
      (a : "std::uint64_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20NatShl32\n[[nodiscard]] inline constexpr bool f20NatShl32(std::uint64_t a) noexcept {\n  return (((static_cast<std::uint64_t>(a) << 32u)) == (0ull));\n}" ∧
    (dxmt9_cpp_fn% f20IntEdiv as "f20IntEdiv"
      (a : "std::int64_t", b : "std::int64_t") -> "std::int64_t") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20IntEdiv\n[[nodiscard]] inline constexpr std::int64_t f20IntEdiv(std::int64_t a, std::int64_t b) noexcept {\n  return static_cast<std::int64_t>((([&](std::int64_t da, std::int64_t db) constexpr noexcept -> std::int64_t { if (db == 0ll) return 0ll; if (da == (-9223372036854775807ll - 1ll) && db == -1ll) return da; const std::int64_t q = da / db; const std::int64_t r = da % db; return r < 0ll ? (db > 0ll ? (q - 1ll) : (q + 1ll)) : q; })(static_cast<std::int64_t>(a), static_cast<std::int64_t>(b))));\n}" ∧
    (dxmt9_cpp_fn% f20IntEmod as "f20IntEmod"
      (a : "std::int64_t", b : "std::int64_t") -> "std::int64_t") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20IntEmod\n[[nodiscard]] inline constexpr std::int64_t f20IntEmod(std::int64_t a, std::int64_t b) noexcept {\n  return static_cast<std::int64_t>((([&](std::int64_t da, std::int64_t db) constexpr noexcept -> std::int64_t { if (db == 0ll) return da; if (da == (-9223372036854775807ll - 1ll) && db == -1ll) return 0ll; const std::int64_t r = da % db; if (r >= 0ll) return r; const std::uint64_t abs_db = db > 0ll ? static_cast<std::uint64_t>(db) : (0ull - static_cast<std::uint64_t>(db)); return static_cast<std::int64_t>(static_cast<std::uint64_t>(r) + abs_db); })(static_cast<std::int64_t>(a), static_cast<std::int64_t>(b))));\n}" ∧
    (dxmt9_cpp_fn% f20IntShr as "f20IntShr"
      (a : "std::int64_t", n : "std::uint64_t") -> "std::int64_t") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.f20IntShr\n[[nodiscard]] inline constexpr std::int64_t f20IntShr(std::int64_t a, std::uint64_t n) noexcept {\n  return static_cast<std::int64_t>((([&](std::int64_t sh_a, std::uint64_t sh_b) constexpr noexcept -> std::int64_t { return sh_b >= 64ull ? (sh_a < 0ll ? -1ll : 0ll) : (sh_a >> sh_b); })(static_cast<std::int64_t>(a), static_cast<std::uint64_t>(n))));\n}" :=
  ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩

private def r22U8WrapLit (x : UInt8) : Bool := x == (256 : UInt8)
private def r22Int64MinLit (x : Int) : Bool := x == (-9223372036854775808 : Int)
private def r22FoldIntInBool (n : Nat) : Bool :=
  (Fin.foldl n (fun (acc : Int) (i : Fin n) => acc - (Int.ofNat i.val)) 0) < 0

private theorem r22_cpp_extract_soundness_regression :
    (dxmt9_cpp_fn% r22U8WrapLit as "r22U8WrapLit" (x : "std::uint8_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22U8WrapLit\n[[nodiscard]] inline constexpr bool r22U8WrapLit(std::uint8_t x) noexcept {\n  return ((x) == (static_cast<std::uint8_t>(0u)));\n}" ∧
    (dxmt9_cpp_fn% r22Int64MinLit as "r22Int64MinLit" (x : "std::int64_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22Int64MinLit\n[[nodiscard]] inline constexpr bool r22Int64MinLit(std::int64_t x) noexcept {\n  return ((x) == ((-9223372036854775807ll - 1ll)));\n}" ∧
    (dxmt9_cpp_fn% r22FoldIntInBool as "r22FoldIntInBool" (n : "std::uint32_t") -> "bool") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22FoldIntInBool\n[[nodiscard]] inline constexpr bool r22FoldIntInBool(std::uint32_t n) noexcept {\n  return ((([&]() constexpr noexcept { std::int64_t fold_acc_0 = static_cast<std::int64_t>(0ll); const std::uint64_t fold_n_0 = static_cast<std::uint64_t>(n); for (std::uint64_t fold_i_0 = 0ull; fold_i_0 < fold_n_0; ++fold_i_0) { fold_acc_0 = static_cast<std::int64_t>(static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>(fold_acc_0)) - static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int64_t>(fold_i_0))))); } return fold_acc_0; }())) < (0ll));\n}" :=
  ⟨rfl, rfl, rfl⟩

private inductive R22TestTag where
  | idle
  | activeItem

private structure R22TestItem where
  tag : R22TestTag
  count : Nat
  flag : Bool

private def r22SumFlags (items : Array R22TestItem) : Nat :=
  Fin.foldl items.size (fun acc idx =>
    let item := items[idx.val]'idx.isLt
    if item.flag then acc + item.count else acc) 0

private def r22ReadTag (item : R22TestItem) : R22TestTag :=
  match item with
  | { tag := t, .. } => t

private theorem r22_cpp_extract_structured_regression :
    (dxmt9_cpp_enum% R22TestTag as "R22TestTag") =
      "// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22TestTag\nenum class R22TestTag : std::uint8_t {\n  Idle = 0u,\n  ActiveItem = 1u,\n};" ∧
    (dxmt9_cpp_struct% R22TestItem as "R22TestItem" types (R22TestTag => "R22TestTag") wide64) =
      "// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22TestItem\nstruct R22TestItem {\n  R22TestTag tag = {};\n  std::uint64_t count = 0ull;\n  bool flag = false;\n};" ∧
    (dxmt9_cpp_fn% r22SumFlags as "r22SumFlags" (items : "std::span<const R22TestItem>") -> "std::uint64_t") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22SumFlags\n[[nodiscard]] inline constexpr std::uint64_t r22SumFlags(std::span<const R22TestItem> items) noexcept {\n  return static_cast<std::uint64_t>(([&]() constexpr noexcept { std::uint64_t fold_acc_0 = static_cast<std::uint64_t>(0ull); const std::uint64_t fold_n_0 = static_cast<std::uint64_t>(static_cast<std::uint64_t>((items).size())); for (std::uint64_t fold_i_0 = 0ull; fold_i_0 < fold_n_0; ++fold_i_0) { fold_acc_0 = static_cast<std::uint64_t>(([&]() constexpr noexcept { const auto item_1 = (items)[static_cast<std::size_t>(fold_i_0)]; return (((item_1).flag) ? ((static_cast<std::uint64_t>(fold_acc_0) + static_cast<std::uint64_t>((item_1).count))) : (fold_acc_0)); }())); } return fold_acc_0; }()));\n}" ∧
    (dxmt9_cpp_fn% r22ReadTag as "r22ReadTag" (item : "const R22TestItem&") -> "R22TestTag"
      auto_enums (R22TestTag => "R22TestTag") default "R22TestTag::Idle") =
      "// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22ReadTag\n[[nodiscard]] inline constexpr R22TestTag r22ReadTag(const R22TestItem& item) noexcept {\n  return (item).tag;\n}" :=
  ⟨rfl, rfl, rfl, rfl⟩

-- ============================================================================
-- Declarative Header Compilation Unit: `dxmt9_cpp_header%` (`R-VERIF-22.10`)
-- ============================================================================

private def mergeMapByKey (base overrides : List (Name × String)) : List (Name × String) :=
  let filtered := base.filter fun p => overrides.all fun q => q.1 != p.1
  filtered ++ overrides

private def mergeStructMapByKey (base overrides : List (Name × String × List String)) :
    List (Name × String × List String) :=
  let filtered := base.filter fun p => overrides.all fun q => q.1 != p.1
  filtered ++ overrides

private def upsertMapEntry (entries : List (Name × String)) (k : Name) (v : String) :
    List (Name × String) :=
  (entries.filter fun p => p.1 != k) ++ [(k, v)]

private def upsertStrEntry (entries : List (String × String)) (k v : String) :
    List (String × String) :=
  (entries.filter fun p => p.1 != k) ++ [(k, v)]

private def upsertStructEntry (entries : List (Name × String × List String))
    (k : Name) (cpp : String) (casts : List String) :
    List (Name × String × List String) :=
  (entries.filter fun p => p.1 != k) ++ [(k, cpp, casts)]

private partial def evalNatConstExpr (fuel : Nat) (e : Expr) : MetaM Nat := do
  if fuel == 0 then
    throwError "dxmt9_cpp_header%: fuel exhausted evaluating Nat constant: {e}"
  let e := e.consumeMData.headBeta
  let eTy ← inferType e
  if !eTy.consumeMData.isConstOf ``Nat then
    throwError "dxmt9_cpp_header%: export_const expression must have type Nat, got `{eTy}` in: {e}"
  if let some n := extractRawNatLit? e then
    return n
  let (fn, args) := e.getAppFnArgs
  if fn == ``Nat.zero then return 0
  if fn == ``Nat.succ && args.size == 1 then
    return (← evalNatConstExpr (fuel - 1) args[0]!) + 1
  if (fn == ``Nat.add && args.size == 2) || (fn == ``HAdd.hAdd && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) + (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.sub && args.size == 2) || (fn == ``HSub.hSub && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) - (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.mul && args.size == 2) || (fn == ``HMul.hMul && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) * (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.div && args.size == 2) || (fn == ``HDiv.hDiv && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) / (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.mod && args.size == 2) || (fn == ``HMod.hMod && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) % (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.shiftLeft && args.size == 2) || (fn == ``HShiftLeft.hShiftLeft && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) <<< (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.shiftRight && args.size == 2) || (fn == ``HShiftRight.hShiftRight && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) >>> (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.lor && args.size == 2) || (fn == ``HOr.hOr && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) ||| (← evalNatConstExpr (fuel - 1) b)
  if (fn == ``Nat.land && args.size == 2) || (fn == ``HAnd.hAnd && args.size == 6) then
    let (a, b) := if args.size == 6 then (args[4]!, args[5]!) else (args[0]!, args[1]!)
    return (← evalNatConstExpr (fuel - 1) a) &&& (← evalNatConstExpr (fuel - 1) b)
  let env ← getEnv
  if let some (.defnInfo di) := env.find? fn then
    return ← evalNatConstExpr (fuel - 1) (di.value.beta args)
  throwError "dxmt9_cpp_header%: unsupported Nat constant expression `{fn}` in: {e}"

structure CppEnumEntry where
  name : String
  value : Nat

structure CppFieldDecl where
  cppType : String
  name : String
  defaultInit : String

inductive CppDecl where
  | constDecl (cppType name valueLit : String)
  | enumDecl (leanName cppName underlyingTy : String) (entries : List CppEnumEntry)
      (abiCount : Option Nat := none)
  | structDecl (leanName cppName : String) (fields : List CppFieldDecl)
      (abiSize : Option Nat := none)

private def renderCppDecl : CppDecl → List String
  | .constDecl cppType name valueLit =>
    [s!"inline constexpr {cppType} {name} = {valueLit};"]
  | .enumDecl leanName cppName underlyingTy entries abiCount =>
    let body := entries.map fun e => s!"  {e.name} = {e.value}u,"
    let trailing := match abiCount with
      | some count =>
        [ s!"static_assert(sizeof({cppName}) == sizeof({underlyingTy}));"
        , s!"inline constexpr std::size_t k{cppName}Count = {count}u;"
        ]
      | none => []
    [s!"// @lean-extracted-type: {leanName}", s!"enum class {cppName} : {underlyingTy} \{"] ++
      body ++ ["};"] ++ trailing
  | .structDecl leanName cppName fields abiSize =>
    let body := fields.map fun f => s!"  {f.cppType} {f.name} = {f.defaultInit};"
    let asserts :=
      [ s!"static_assert(std::is_trivially_copyable_v<{cppName}>);"
      , s!"static_assert(std::is_standard_layout_v<{cppName}>);"
      ] ++ match abiSize with
        | some sz => [s!"static_assert(sizeof({cppName}) == {sz}u);"]
        | none => []
    [s!"// @lean-extracted-type: {leanName}", s!"struct {cppName} \{"] ++
      body ++ ["};"] ++ asserts

private def inferStdIncludes (chunks : List String) (extra : List String) :
    (List String × List String) := Id.run do
  let allText := String.intercalate "\n" chunks
  let addInc (acc : List String) (hdr : String) : List String :=
    if acc.contains hdr then acc else acc ++ [hdr]
  let mut localIncs : List String := []
  let mut stdIncs : List String := []
  for hdr in extra do
    if hdr.startsWith "\"" then
      localIncs := addInc localIncs hdr
    else
      stdIncs := addInc stdIncs hdr
  if containsSubstr allText "std::min" || containsSubstr allText "std::max" then
    stdIncs := addInc stdIncs "<algorithm>"
  if containsSubstr allText "std::array" then
    stdIncs := addInc stdIncs "<array>"
  if containsSubstr allText "std::size_t" || containsSubstr allText "std::byte" then
    stdIncs := addInc stdIncs "<cstddef>"
  if containsSubstr allText "std::uint" || containsSubstr allText "std::int" then
    stdIncs := addInc stdIncs "<cstdint>"
  if containsSubstr allText "std::optional" || containsSubstr allText "std::nullopt" then
    stdIncs := addInc stdIncs "<optional>"
  if containsSubstr allText "std::span" then
    stdIncs := addInc stdIncs "<span>"
  if containsSubstr allText "std::string_view" then
    stdIncs := addInc stdIncs "<string_view>"
  if containsSubstr allText "std::is_trivially_copyable_v" ||
     containsSubstr allText "std::is_standard_layout_v" ||
     containsSubstr allText "std::underlying_type_t" then
    stdIncs := addInc stdIncs "<type_traits>"
  return (localIncs, (stdIncs.toArray.qsort (fun a b => a < b)).toList)

private structure HeaderSymTab where
  ctorMap : List (Name × String) := []
  structMap : List (Name × String × List String) := []
  typeMap : List (Name × String) := []
  callMap : List (Name × String) := []
  callParamTypes : List (Name × List String) := []
  fieldDefaultByType : List (String × String) := []

private def buildCppEnumDecl (indName : Name) (cppName underlyingTy : String)
    (renamePairs : List (Name × String) := [])
    (abiCount : Option Nat := none) :
    MetaM (CppDecl × List (Name × String) × Option String) := do
  let env ← getEnv
  let some (.inductInfo indInfo) := env.find? indName
    | throwError "dxmt9_cpp_header%: `{indName}` is not an inductive type"
  if indInfo.ctors.isEmpty then
    throwError "dxmt9_cpp_header%: `{indName}` has no constructors"
  if let some expectedCount := abiCount then
    if indInfo.ctors.length != expectedCount then
      throwError "dxmt9_cpp_header%: enum `{indName}` ({cppName}) abi_count mismatch: expected {expectedCount}, found {indInfo.ctors.length}"
  for (rk, _) in renamePairs do
    if !indInfo.ctors.contains rk then
      throwError "dxmt9_cpp_header%: rename key `{rk}` is not a constructor of `{indName}`"
  let mut entries : List CppEnumEntry := []
  let mut ctorEntries : List (Name × String) := []
  let mut firstVariant : Option String := none
  let mut idx := 0
  for ctorName in indInfo.ctors do
    let some (.ctorInfo ci) := env.find? ctorName
      | throwError "dxmt9_cpp_header%: missing constructor info for `{ctorName}`"
    if ci.numFields != 0 then
      throwError "dxmt9_cpp_header%: constructor `{ctorName}` has {ci.numFields} field(s); only nullary enums are supported"
    let variant := match renamePairs.find? (fun p => p.1 == ctorName) with
      | some (_, renamed) => renamed
      | none =>
        let leaf := match ctorName with
          | .str _ s => s
          | _ => toString ctorName
        toPascalCase leaf
    if firstVariant.isNone then
      firstVariant := some s!"{cppName}::{variant}"
    entries := entries ++ [{ name := variant, value := idx }]
    ctorEntries := ctorEntries ++ [(ctorName, s!"{cppName}::{variant}")]
    idx := idx + 1
  return (.enumDecl indName.toString cppName underlyingTy entries abiCount, ctorEntries, firstVariant)

private def buildCppStructDecl (structName : Name) (cppName : String)
    (overrides : List (String × String × Option String))
    (symTab : HeaderSymTab) (useWide64 : Bool)
    (abiSize : Option Nat := none) :
    MetaM (CppDecl × Name × List String) := do
  let env ← getEnv
  if !isStructure env structName then
    throwError "dxmt9_cpp_header%: `{structName}` is not a Lean structure"
  let fields := getStructureFields env structName
  let ctorInfo := getStructureCtor env structName
  for (ovName, _, _) in overrides do
    if fields.all (fun f => f.toString != ovName) then
      throwError "dxmt9_cpp_header%: unknown field override `{ovName}` for structure `{structName}`"
  let (fieldDecls, fieldCasts) ← forallTelescope ctorInfo.type fun fvars _ => do
    if fvars.size < ctorInfo.numParams + fields.size then
      throwError "dxmt9_cpp_header%: constructor arity mismatch for `{structName}`"
    let mut outDecls : List CppFieldDecl := []
    let mut outCasts : List String := []
    for i in [0:fields.size] do
      let fName := fields[i]!.toString
      let fTy ← inferType fvars[ctorInfo.numParams + i]!
      let (cppTy, dflt) ← match overrides.find? (fun p => p.1 == fName) with
        | some (_, ovTy, some ovDef) => pure (ovTy, ovDef)
        | some (_, ovTy, none) =>
          let d := match symTab.fieldDefaultByType.find? (fun p => p.1 == ovTy) with
            | some (_, v) => v
            | none => defaultCppInitForType ovTy
          pure (ovTy, d)
        | none =>
          let inferred ← inferCppFieldType fTy useWide64 symTab.typeMap
          let d := match symTab.fieldDefaultByType.find? (fun p => p.1 == inferred) with
            | some (_, v) => v
            | none => defaultCppInitForType inferred
          pure (inferred, d)
      outDecls := outDecls ++ [{ cppType := cppTy, name := fName, defaultInit := dflt }]
      let castTy := if isScalarIntCppType cppTy || cppTy == "bool" then cppTy else ""
      outCasts := outCasts ++ [castTy]
    return (outDecls, outCasts)
  return (.structDecl structName.toString cppName fieldDecls abiSize, ctorInfo.name, fieldCasts)

declare_syntax_cat dxmt9CppHeaderItem
syntax "heading" str : dxmt9CppHeaderItem
syntax "export_const" ident "as" str (":" str)? : dxmt9CppHeaderItem
syntax "export_enum" ident "as" str (":" str)? ("renames" "(" dxmt9CppMapEntry,* ")")? ("abi_count" num)? : dxmt9CppHeaderItem
syntax "export_struct" ident "as" str ("(" dxmt9CppParam,* ")")? ("wide64")? ("abi_size" num)? : dxmt9CppHeaderItem
syntax "export_fn" ident "as" str "(" dxmt9CppParam,* ")" "->" str dxmt9CppClause* : dxmt9CppHeaderItem
syntax "verbatim" str : dxmt9CppHeaderItem
syntax "raw_expr" term : dxmt9CppHeaderItem

syntax "dxmt9_cpp_header%" "namespace" str "source" str ("includes" "(" str,* ")")? "{" dxmt9CppHeaderItem* "}" : term

private def parseParamList (ps : Array (TSyntax `dxmt9CppParam)) :
    TermElabM (List (String × String × Option String)) := do
  let mut params : List (String × String × Option String) := []
  for p in ps do
    match p with
    | `(dxmt9CppParam| $pId:ident : $pTy:str) =>
      params := params ++ [(pId.getId.toString, pTy.getString, none)]
    | `(dxmt9CppParam| $pId:ident : $pTy:str = $dflt:str) =>
      params := params ++ [(pId.getId.toString, pTy.getString, some dflt.getString)]
    | _ => throwUnsupportedSyntax
  return params

private inductive HeaderChunk where
  | static (text : String)
  | dynamic (expr : Expr)

elab_rules : term
  | `(dxmt9_cpp_header% namespace $ns:str source $src:str $[includes ( $extraIncs,* )]? { $items:dxmt9CppHeaderItem* }) => do
    let mut symTab : HeaderSymTab := {}
    let mut bodyChunks : List HeaderChunk := []
    let mut staticTexts : List String := []
    let extraIncList : List String := match extraIncs with
      | some es => es.getElems.toList.map (·.getString)
      | none => []
    let mut firstItem := true
    let pushStatic (chunks : List HeaderChunk) (texts : List String) (s : String) :
        (List HeaderChunk × List String) :=
      (chunks ++ [.static s], texts ++ [s])

    for item in items do
      match item with
      | `(dxmt9CppHeaderItem| heading $title:str) =>
        let lines :=
          [ "// ============================================================================"
          , s!"// {title.getString}"
          , "// ============================================================================"
          ]
        let txt := String.intercalate "\n" (if firstItem then lines else "" :: lines)
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| export_const $cId:ident as $cppName:str $[: $explicitTy:str]?) =>
        let cName ← realizeGlobalConstNoOverloadWithInfo cId
        let env ← getEnv
        let some (.defnInfo di) := env.find? cName
          | throwError "dxmt9_cpp_header%: export_const `{cName}` is not a definition"
        let val ← evalNatConstExpr 64 di.value
        let cppTy := match explicitTy with
          | some t => t.getString
          | none => if val > 0xFFFFFFFF then "std::uint64_t" else "std::uint32_t"
        let lit := formatNatLit val (isSignedCppType cppTy) (cppTy == "std::uint64_t")
        let decl : CppDecl := .constDecl cppTy cppName.getString lit
        let txt := String.intercalate "\n" (renderCppDecl decl)
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| export_enum $indId:ident as $cppName:str $[: $underlyingTy:str]? $[renames ( $renEntries,* )]? $[abi_count $abiCountNum:num]?) =>
        let indName ← realizeGlobalConstNoOverloadWithInfo indId
        let uTy := match underlyingTy with
          | some t => t.getString
          | none => "std::uint8_t"
        let renamePairs ← match renEntries with
          | some es => parseMapEntries es.getElems
          | none => pure []
        let abiCountOpt := abiCountNum.map (·.getNat)
        let (decl, ctorEntries, firstVar) ← buildCppEnumDecl indName cppName.getString uTy renamePairs abiCountOpt
        symTab := { symTab with
          typeMap := upsertMapEntry symTab.typeMap indName cppName.getString
          ctorMap := mergeMapByKey symTab.ctorMap ctorEntries
          fieldDefaultByType := match firstVar with
            | some d => upsertStrEntry symTab.fieldDefaultByType cppName.getString d
            | none => symTab.fieldDefaultByType
        }
        let rendered := renderCppDecl decl
        let txt := String.intercalate "\n" (if firstItem then rendered else "" :: rendered)
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| export_struct $stId:ident as $cppName:str $[( $ovParams:dxmt9CppParam,* )]? $[wide64%$w64]? $[abi_size $abiSizeNum:num]?) =>
        let stName ← realizeGlobalConstNoOverloadWithInfo stId
        let overrides ← match ovParams with
          | some ps => parseParamList ps.getElems
          | none => pure []
        let abiSizeOpt := abiSizeNum.map (·.getNat)
        let (decl, ctorName, fieldCasts) ← buildCppStructDecl stName cppName.getString overrides symTab w64.isSome abiSizeOpt
        symTab := { symTab with
          typeMap := upsertMapEntry symTab.typeMap stName cppName.getString
          structMap := upsertStructEntry symTab.structMap ctorName cppName.getString fieldCasts
          fieldDefaultByType := upsertStrEntry symTab.fieldDefaultByType cppName.getString (cppName.getString ++ "{}")
        }
        let rendered := renderCppDecl decl
        let txt := String.intercalate "\n" (if firstItem then rendered else "" :: rendered)
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| export_fn $fnId:ident as $cppName:str ( $ps,* ) -> $retTy:str $clauses:dxmt9CppClause*) =>
        let leanName ← realizeGlobalConstNoOverloadWithInfo fnId
        let params ← parseParamList ps.getElems
        let mut fnCallMap : List (Name × String) := []
        let mut fnCtorMap : List (Name × String) := []
        let mut fnStructMap : List (Name × String × List String) := []
        let mut fnWide64 := false
        let mut fnDefault : Option String := none
        for clause in clauses do
          match clause with
          | `(dxmt9CppClause| using ( $entries,* )) =>
            fnCallMap := mergeMapByKey fnCallMap (← parseMapEntries entries.getElems)
          | `(dxmt9CppClause| ctors ( $entries,* )) =>
            fnCtorMap := mergeMapByKey fnCtorMap (← parseMapEntries entries.getElems)
          | `(dxmt9CppClause| structs ( $entries,* )) =>
            fnStructMap := mergeStructMapByKey fnStructMap (← parseStructEntries entries.getElems)
          | `(dxmt9CppClause| auto_enums ( $entries,* )) =>
            let env ← getEnv
            for (indName, cppEnum) in (← parseMapEntries entries.getElems) do
              let some (.inductInfo indInfo) := env.find? indName
                | throwError "dxmt9_cpp_header%: auto_enums `{indName}` is not an inductive type"
              let mut autoEntries : List (Name × String) := []
              for cn in indInfo.ctors do
                let some (.ctorInfo ci) := env.find? cn
                  | throwError "dxmt9_cpp_header%: missing constructor info for `{cn}`"
                if ci.numFields != 0 then
                  throwError "dxmt9_cpp_header%: auto_enums constructor `{cn}` has {ci.numFields} field(s); only nullary enums are supported"
                let leaf := match cn with
                  | .str _ s => s
                  | _ => toString cn
                autoEntries := autoEntries ++ [(cn, s!"{cppEnum}::{toPascalCase leaf}")]
              fnCtorMap := mergeMapByKey fnCtorMap autoEntries
          | `(dxmt9CppClause| auto_structs ( $entries,* )) =>
            let env ← getEnv
            for (structName, cppStruct, casts) in (← parseStructEntries entries.getElems) do
              if !isStructure env structName then
                throwError "dxmt9_cpp_header%: auto_structs `{structName}` is not a Lean structure"
              let ci := getStructureCtor env structName
              fnStructMap := upsertStructEntry fnStructMap ci.name cppStruct casts
          | `(dxmt9CppClause| wide64) =>
            fnWide64 := true
          | `(dxmt9CppClause| default $d:str) =>
            fnDefault := some d.getString
          | _ => throwUnsupportedSyntax
        let effCtorMap := mergeMapByKey symTab.ctorMap fnCtorMap
        let effStructMap := mergeStructMapByKey symTab.structMap fnStructMap
        let effCallMap := mergeMapByKey symTab.callMap fnCallMap
        -- Fail-closed (R-VERIF-22.11): NEVER inherit `fieldDefaultByType` into
        -- switch `default:` arms; non-scalar enum returns must declare `default "..."`.
        let extracted ← extractCppFunction leanName cppName.getString params retTy.getString
          { callMap := effCallMap, callParamTypes := symTab.callParamTypes,
            ctorMap := effCtorMap, structMap := effStructMap,
            wideUint64 := fnWide64, defaultExpr := fnDefault }
        let paramTypeList := params.map (·.2.1)
        symTab := { symTab with
          callMap := upsertMapEntry symTab.callMap leanName cppName.getString
          callParamTypes := (symTab.callParamTypes.filter fun p => p.1 != leanName) ++
                            [(leanName, paramTypeList)]
        }
        let txt := if firstItem then extracted else "\n" ++ extracted
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| verbatim $rawText:str) =>
        let s := rawText.getString
        let txt := if firstItem || s.isEmpty then s else "\n" ++ s
        (bodyChunks, staticTexts) := pushStatic bodyChunks staticTexts txt
        firstItem := false
      | `(dxmt9CppHeaderItem| raw_expr $termExpr:term) =>
        let expr ← elabTermEnsuringType termExpr (mkConst ``String)
        bodyChunks := bodyChunks ++ [.dynamic expr]
        firstItem := false
      | _ => throwUnsupportedSyntax

    let (localIncs, stdIncs) := inferStdIncludes staticTexts extraIncList
    let localIncLines := localIncs.map fun h => s!"#include {h}"
    let stdIncLines := stdIncs.map fun h => s!"#include {h}"
    let incLines :=
      if !localIncLines.isEmpty && !stdIncLines.isEmpty then
        localIncLines ++ [""] ++ stdIncLines
      else
        localIncLines ++ stdIncLines
    let incBlock := if incLines.isEmpty then [] else [""] ++ incLines
    let preambleLines :=
      [ "#pragma once"
      , ""
      , "// GENERATED BY dxmt9-semantics-codegen (R-VERIF-22)."
      , s!"// Source of truth: {src.getString}"
      , "// DO NOT EDIT BY HAND. Regenerate via: bash scripts/run_python.sh formal/generator/generate.py --write --lean"
      ] ++ incBlock ++
      [ ""
      , "namespace " ++ ns.getString ++ " {"
      , ""
      ]
    let footer := "\n\n}  // namespace " ++ ns.getString ++ "\n"
    let preamble := String.intercalate "\n" preambleLines
    let hasDynamic := bodyChunks.any fun
      | .dynamic _ => true
      | .static _ => false
    if !hasDynamic then
      let bodyStr := String.intercalate "\n" <| bodyChunks.map fun
        | .static s => s
        | .dynamic _ => ""
      return mkStrLit (preamble ++ "\n" ++ bodyStr ++ footer)
    else
      -- Coalesce adjacent static chunks into minimal String literals around dynamic splices.
      let mut exprs : List Expr := []
      let mut accStatic : List String := [preamble]
      for ch in bodyChunks do
        match ch with
        | .static s => accStatic := accStatic ++ [s]
        | .dynamic e =>
          exprs := exprs ++ [mkStrLit (String.intercalate "\n" accStatic), e]
          accStatic := []
      let tailStr := if accStatic.isEmpty then footer else String.intercalate "\n" accStatic ++ footer
      exprs := exprs ++ [mkStrLit tailStr]
      let listExpr ← mkListLit (mkConst ``String) exprs
      return mkApp2 (mkConst ``String.intercalate) (mkStrLit "\n") listExpr

private inductive R22HdrMode where
  | off
  | fastMode

private structure R22HdrPacket where
  mode : R22HdrMode
  count : Nat

private def r22HdrBaseLimit : Nat := 4 * 2

private def r22HdrIsFast (m : R22HdrMode) : Bool :=
  match m with
  | .off => false
  | .fastMode => true

private def r22HdrMakePacket (m : R22HdrMode) (n : Nat) : R22HdrPacket :=
  if r22HdrIsFast m then { mode := m, count := n + 1 }
  else { mode := .off, count := 0 }

private theorem r22_cpp_header_unit_regression :
    (dxmt9_cpp_header%
      namespace "dxmt9::test::generated"
      source "formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean"
      {
        export_const r22HdrBaseLimit as "kBaseLimit"
        export_enum R22HdrMode as "HdrMode" renames (R22HdrMode.fastMode => "Fast")
        export_struct R22HdrPacket as "HdrPacket" (count : "std::uint32_t" = "0u")
        export_fn r22HdrIsFast as "isFast" (m : "HdrMode") -> "bool"
        export_fn r22HdrMakePacket as "makePacket" (m : "HdrMode", n : "std::uint32_t") -> "HdrPacket"
      }) =
    "#pragma once\n\n// GENERATED BY dxmt9-semantics-codegen (R-VERIF-22).\n// Source of truth: formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean\n// DO NOT EDIT BY HAND. Regenerate via: bash scripts/run_python.sh formal/generator/generate.py --write --lean\n\n#include <cstdint>\n#include <type_traits>\n\nnamespace dxmt9::test::generated {\n\ninline constexpr std::uint32_t kBaseLimit = 8u;\n\n// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22HdrMode\nenum class HdrMode : std::uint8_t {\n  Off = 0u,\n  Fast = 1u,\n};\n\n// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22HdrPacket\nstruct HdrPacket {\n  HdrMode mode = HdrMode::Off;\n  std::uint32_t count = 0u;\n};\nstatic_assert(std::is_trivially_copyable_v<HdrPacket>);\nstatic_assert(std::is_standard_layout_v<HdrPacket>);\n\n// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22HdrIsFast\n[[nodiscard]] inline constexpr bool isFast(HdrMode m) noexcept {\n  switch (m) {\n    case HdrMode::Off:\n      return false;\n    case HdrMode::Fast:\n      return true;\n    default:\n      return false;\n  }\n}\n\n// @lean-extracted: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.r22HdrMakePacket\n[[nodiscard]] inline constexpr HdrPacket makePacket(HdrMode m, std::uint32_t n) noexcept {\n  if (isFast(m)) {\n    return HdrPacket{m, static_cast<std::uint32_t>((static_cast<std::uint64_t>(n) + static_cast<std::uint64_t>(1u)))};\n  } else {\n    return HdrPacket{HdrMode::Off, static_cast<std::uint32_t>(0u)};\n  }\n}\n\n}  // namespace dxmt9::test::generated\n" := rfl

private theorem r22_cpp_header_abi_and_local_inc_regression :
    (dxmt9_cpp_header%
      namespace "dxmt9::test::abi"
      source "formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean"
      includes ("\"dxmt9/z_local.hpp\"", "\"dxmt9/a_local.hpp\"", "\"dxmt9/z_local.hpp\"", "<array>")
      {
        export_enum R22HdrMode as "HdrMode" : "std::uint16_t"
          renames (R22HdrMode.fastMode => "Fast") abi_count 2
        export_struct R22HdrPacket as "HdrPacket" (count : "std::uint32_t" = "0u") abi_size 8
      }) =
    "#pragma once\n\n// GENERATED BY dxmt9-semantics-codegen (R-VERIF-22).\n// Source of truth: formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean\n// DO NOT EDIT BY HAND. Regenerate via: bash scripts/run_python.sh formal/generator/generate.py --write --lean\n\n#include \"dxmt9/z_local.hpp\"\n#include \"dxmt9/a_local.hpp\"\n\n#include <array>\n#include <cstddef>\n#include <cstdint>\n#include <type_traits>\n\nnamespace dxmt9::test::abi {\n\n// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22HdrMode\nenum class HdrMode : std::uint16_t {\n  Off = 0u,\n  Fast = 1u,\n};\nstatic_assert(sizeof(HdrMode) == sizeof(std::uint16_t));\ninline constexpr std::size_t kHdrModeCount = 2u;\n\n// @lean-extracted-type: _private.Dxmt9Semantics.Codegen.CppExtract.0.Dxmt9Semantics.Codegen.CppExtract.R22HdrPacket\nstruct HdrPacket {\n  HdrMode mode = HdrMode::Off;\n  std::uint32_t count = 0u;\n};\nstatic_assert(std::is_trivially_copyable_v<HdrPacket>);\nstatic_assert(std::is_standard_layout_v<HdrPacket>);\nstatic_assert(sizeof(HdrPacket) == 8u);\n\n}  // namespace dxmt9::test::abi\n" := rfl

end Dxmt9Semantics.Codegen.CppExtract
