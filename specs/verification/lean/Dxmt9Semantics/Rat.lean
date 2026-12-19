/-!
# Exact Rational Arithmetic (`Dxmt9Semantics.Rat`, pure `Init`/`Std`, zero `Mathlib`)

Provides a minimal exact rational type `RatQ` with cross-multiplication
equivalence (`RatQ.eqv`), avoiding floating-point axioms while supporting exact
algebraic proofs for coordinate transforms (`R-VERIF-18`) and shader ALU
semantics (`R-VERIF-19`).
-/

namespace Dxmt9Semantics

structure RatQ where
  num : Int
  den : Nat
  den_pos : 0 < den

namespace RatQ

def eqv (a b : RatQ) : Prop :=
  a.num * (b.den : Int) = b.num * (a.den : Int)

infix:50 " ≈ " => eqv

def le (a b : RatQ) : Prop :=
  a.num * (b.den : Int) ≤ b.num * (a.den : Int)

def lt (a b : RatQ) : Prop :=
  a.num * (b.den : Int) < b.num * (a.den : Int)

def ofInt (n : Int) : RatQ :=
  ⟨n, 1, by omega⟩

def ofNat (n : Nat) : RatQ :=
  ⟨(n : Int), 1, by omega⟩

def zero : RatQ := ofInt 0
def one : RatQ := ofInt 1
def half : RatQ := ⟨1, 2, by omega⟩

def neg (a : RatQ) : RatQ :=
  ⟨-a.num, a.den, a.den_pos⟩

def add (a b : RatQ) : RatQ :=
  ⟨a.num * (b.den : Int) + b.num * (a.den : Int),
   a.den * b.den,
   Nat.mul_pos a.den_pos b.den_pos⟩

def sub (a b : RatQ) : RatQ :=
  add a (neg b)

def mul (a b : RatQ) : RatQ :=
  ⟨a.num * b.num, a.den * b.den, Nat.mul_pos a.den_pos b.den_pos⟩

def divPosNat (a : RatQ) (d : Nat) (hd : 0 < d) : RatQ :=
  ⟨a.num, a.den * d, Nat.mul_pos a.den_pos hd⟩

def divPos (a b : RatQ) (hb : b.num ≠ 0) : RatQ :=
  if hpos : 0 < b.num then
    ⟨a.num * (b.den : Int), a.den * b.num.toNat,
     Nat.mul_pos a.den_pos (by omega)⟩
  else
    ⟨-(a.num * (b.den : Int)), a.den * (-b.num).toNat,
     Nat.mul_pos a.den_pos (by omega)⟩

theorem eqv_refl (a : RatQ) : a ≈ a := rfl

theorem eqv_symm {a b : RatQ} (h : a ≈ b) : b ≈ a := h.symm

theorem eqv_trans {a b c : RatQ} (hab : a ≈ b) (hbc : b ≈ c) : a ≈ c := by
  unfold eqv at *
  have hb_ne : (b.den : Int) ≠ 0 := by have := b.den_pos; omega
  have h1 : a.num * (c.den : Int) * (b.den : Int) = c.num * (a.den : Int) * (b.den : Int) := by
    calc
      a.num * (c.den : Int) * (b.den : Int)
          = (a.num * (b.den : Int)) * (c.den : Int) := by
            rw [Int.mul_right_comm]
      _ = (b.num * (a.den : Int)) * (c.den : Int) := by rw [hab]
      _ = (b.num * (c.den : Int)) * (a.den : Int) := by
            rw [Int.mul_right_comm]
      _ = (c.num * (b.den : Int)) * (a.den : Int) := by rw [hbc]
      _ = c.num * (a.den : Int) * (b.den : Int) := by
            rw [Int.mul_right_comm]
  exact Int.eq_of_mul_eq_mul_right hb_ne h1

def le_dec (a b : RatQ) : Decidable (le a b) :=
  inferInstanceAs (Decidable (a.num * (b.den : Int) ≤ b.num * (a.den : Int)))

def lt_dec (a b : RatQ) : Decidable (lt a b) :=
  inferInstanceAs (Decidable (a.num * (b.den : Int) < b.num * (a.den : Int)))

instance : DecidableRel le := le_dec
instance : DecidableRel lt := lt_dec

end RatQ

end Dxmt9Semantics
