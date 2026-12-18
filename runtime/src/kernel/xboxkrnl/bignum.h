// Grands nombres du noyau (XeCryptBnQwNe*) : tableaux de limbes 64 bits, poids faible d'abord (« Ne »).
// Exponentiation de Montgomery (module impair : RSA, DH). Pas de temps constant : HLE, pas de secret à protéger.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace runtime::kernel::xboxkrnl::bn {

using Limb = uint64_t;
using Num = std::vector<Limb>;
using u128 = unsigned __int128;

// a >= b (même taille)
inline bool Ge(const Num& a, const Num& b) {
  for (size_t i = a.size(); i-- > 0;) {
    if (a[i] != b[i]) return a[i] > b[i];
  }
  return true;
}

// a -= b (même taille), renvoie l'emprunt
inline Limb SubInPlace(Num& a, const Num& b) {
  Limb borrow = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const Limb bi = b[i] + borrow;
    const Limb nb = (bi < borrow) || (a[i] < bi);
    a[i] -= bi;
    borrow = nb;
  }
  return borrow;
}

// a += b (même taille), renvoie la retenue
inline Limb AddInPlace(Num& a, const Num& b) {
  Limb carry = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const u128 s = u128(a[i]) + b[i] + carry;
    a[i] = Limb(s);
    carry = Limb(s >> 64);
  }
  return carry;
}

// x mod m, x de taille quelconque, résultat de la taille de m. m != 0.
inline Num Reduce(const Num& x, const Num& m) {
  const size_t n = m.size();
  Num r(n, 0);
  for (size_t i = x.size(); i-- > 0;) {
    for (int b = 63; b >= 0; --b) {
      const Limb top = r[n - 1] >> 63;
      for (size_t k = n; k-- > 0;) r[k] = (r[k] << 1) | (k ? r[k - 1] >> 63 : (x[i] >> b) & 1);
      if (top || Ge(r, m)) SubInPlace(r, m);
    }
  }
  return r;
}

struct Mont {
  Num m;
  Limb n0inv = 0;  // -m^-1 mod 2^64
  Num r2;          // R^2 mod m, R = 2^(64 n)

  explicit Mont(const Num& mod) : m(mod) {
    Limb inv = m[0];  // Newton : m*inv = 1 mod 2^k
    for (int i = 0; i < 6; ++i) inv *= 2 - m[0] * inv;
    n0inv = Limb(0) - inv;
    const size_t n = m.size();
    // R mod m par doublements, puis R^2 mod m
    Num x(n, 0);
    x[0] = 1;
    x = Reduce(x, m);
    for (size_t i = 0; i < 2 * 64 * n; ++i) {
      const Limb top = x[n - 1] >> 63;
      for (size_t k = n; k-- > 0;) x[k] = (x[k] << 1) | (k ? x[k - 1] >> 63 : 0);
      if (top || Ge(x, m)) SubInPlace(x, m);
    }
    r2 = x;
  }

  // CIOS : a*b*R^-1 mod m
  Num Mul(const Num& a, const Num& b) const {
    const size_t n = m.size();
    std::vector<Limb> t(n + 2, 0);
    for (size_t i = 0; i < n; ++i) {
      Limb c = 0;
      for (size_t j = 0; j < n; ++j) {
        const u128 s = u128(t[j]) + u128(a[j]) * b[i] + c;
        t[j] = Limb(s);
        c = Limb(s >> 64);
      }
      u128 s = u128(t[n]) + c;
      t[n] = Limb(s);
      t[n + 1] = Limb(s >> 64);
      const Limb q = t[0] * n0inv;
      s = u128(t[0]) + u128(q) * m[0];
      c = Limb(s >> 64);
      for (size_t j = 1; j < n; ++j) {
        s = u128(t[j]) + u128(q) * m[j] + c;
        t[j - 1] = Limb(s);
        c = Limb(s >> 64);
      }
      s = u128(t[n]) + c;
      t[n - 1] = Limb(s);
      t[n] = t[n + 1] + Limb(s >> 64);
    }
    Num r(t.begin(), t.begin() + n);
    if (t[n] || Ge(r, m)) SubInPlace(r, m);
    return r;
  }
};

// base^exp mod m (m impair, non nul). Résultat de la taille de m.
inline Num ModExp(const Num& base, const Num& exp, const Num& m) {
  Mont mt(m);
  const size_t n = m.size();
  Num b = Reduce(base, m);
  Num bm = mt.Mul(b, mt.r2);
  Num one(n, 0);
  one[0] = 1;
  Num acc = mt.Mul(one, mt.r2);  // 1 en forme de Montgomery
  for (size_t i = exp.size(); i-- > 0;) {
    for (int bit = 63; bit >= 0; --bit) {
      acc = mt.Mul(acc, acc);
      if ((exp[i] >> bit) & 1) acc = mt.Mul(acc, bm);
    }
  }
  return mt.Mul(acc, one);
}

// a*b mod m (m impair)
inline Num ModMul(const Num& a, const Num& b, const Num& m) {
  Mont mt(m);
  return mt.Mul(mt.Mul(Reduce(a, m), mt.r2), Reduce(b, m));
}

// Produit complet a*b (taille a + b)
inline Num Mul(const Num& a, const Num& b) {
  Num r(a.size() + b.size(), 0);
  for (size_t i = 0; i < a.size(); ++i) {
    Limb c = 0;
    for (size_t j = 0; j < b.size(); ++j) {
      const u128 s = u128(r[i + j]) + u128(a[i]) * b[j] + c;
      r[i + j] = Limb(s);
      c = Limb(s >> 64);
    }
    r[i + b.size()] = c;
  }
  return r;
}

// RSA privé par restes chinois : c^d mod pq avec p, q (n/2 limbes), dp, dq, cr = q^-1 mod p.
inline Num RsaCrt(const Num& c, const Num& p, const Num& q, const Num& dp, const Num& dq, const Num& cr) {
  const Num m1 = ModExp(c, dp, p);
  const Num m2 = ModExp(c, dq, q);
  Num m2p = Reduce(m2, p);
  Num diff = m1;
  if (Ge(m1, m2p)) {
    SubInPlace(diff, m2p);
  } else {
    AddInPlace(diff, p);  // m1 + p - m2p, tient dans n limbes tant que p < 2^(64n) - carry ignoré par construction
    SubInPlace(diff, m2p);
  }
  const Num h = ModMul(cr, diff, p);
  Num r = Mul(h, q);
  r.resize(p.size() + q.size() + 1, 0);
  Num m2x = m2;
  m2x.resize(r.size(), 0);
  AddInPlace(r, m2x);
  r.resize(p.size() + q.size());
  return r;
}

}  // namespace runtime::kernel::xboxkrnl::bn
