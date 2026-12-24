/**
******************************************************************************
* Xenia : Xbox 360 Emulator Research Project                                 *
******************************************************************************
* Copyright 2022 Ben Vanik. All rights reserved.                             *
* Released under the BSD license - see LICENSE in the root for more details. *
******************************************************************************
*
* @modified    Tom Clay, 2026 - Adapted for Runtime runtime
*/

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <algorithm>
#include <cstring>

#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/platform.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>


#include "bignum.h"
#include "rotsum.h"
#include "crypto/TinySHA1.hpp"
#include "crypto/des/des.cpp"
#include "crypto/des/des.h"
#include "crypto/des/des3.h"
#include "crypto/des/descbc.h"
#include "crypto/sha256.cpp"
#include "crypto/sha256.h"

extern "C" {
#include "aes_128/aes.h"
}

namespace runtime::kernel::xboxkrnl {

typedef struct {
  uint8_t S[256];  // 0x0
  uint8_t i;       // 0x100
  uint8_t j;       // 0x101
} XECRYPT_RC4_STATE;
static_assert_size(XECRYPT_RC4_STATE, 0x102);

void XeCryptRc4Key_entry(ppc_ptr_t<XECRYPT_RC4_STATE> rc4_ctx, mapped_void key, u32 key_size) {
  // Setup RC4 state
  rc4_ctx->i = rc4_ctx->j = 0;
  for (uint32_t x = 0; x < 0x100; x++) {
    rc4_ctx->S[x] = (uint8_t)x;
  }
  if (!key_size) {
    return;
  }

  // XAM signe ses réglages réseau avec une clé de 20 octets (HMAC-SHA1 entier), les jeux ont les leurs.
  uint32_t idx = 0;
  for (uint32_t x = 0; x < 0x100; x++) {
    idx = (idx + rc4_ctx->S[x] + key[x % key_size]) % 0x100;
    uint8_t temp = rc4_ctx->S[idx];
    rc4_ctx->S[idx] = rc4_ctx->S[x];
    rc4_ctx->S[x] = temp;
  }
}

void XeCryptRc4Ecb_entry(ppc_ptr_t<XECRYPT_RC4_STATE> rc4_ctx, mapped_void data, u32 size) {
  // Crypt data
  for (uint32_t idx = 0; idx < size; idx++) {
    rc4_ctx->i = (rc4_ctx->i + 1) % 0x100;
    rc4_ctx->j = (rc4_ctx->j + rc4_ctx->S[rc4_ctx->i]) % 0x100;
    uint8_t temp = rc4_ctx->S[rc4_ctx->i];
    rc4_ctx->S[rc4_ctx->i] = rc4_ctx->S[rc4_ctx->j];
    rc4_ctx->S[rc4_ctx->j] = temp;

    uint8_t a = data[idx];
    uint8_t b = rc4_ctx->S[(rc4_ctx->S[rc4_ctx->i] + rc4_ctx->S[rc4_ctx->j]) % 0x100];
    data[idx] = (uint8_t)(a ^ b);
  }
}

void XeCryptRc4_entry(mapped_void key, u32 key_size, mapped_void data, u32 size) {
  XECRYPT_RC4_STATE rc4_ctx;
  XeCryptRc4Key_entry(ppc_ptr_t<XECRYPT_RC4_STATE>::from_host(&rc4_ctx), key, key_size);
  XeCryptRc4Ecb_entry(ppc_ptr_t<XECRYPT_RC4_STATE>::from_host(&rc4_ctx), data, size);
}

typedef struct {
  runtime::be<uint32_t> count;     // 0x0
  runtime::be<uint32_t> state[5];  // 0x4
  uint8_t buffer[64];          // 0x18
} XECRYPT_SHA_STATE;
static_assert_size(XECRYPT_SHA_STATE, 0x58);

void InitSha1(sha1::SHA1* sha, const XECRYPT_SHA_STATE* state) {
  uint32_t digest[5];
  std::copy(std::begin(state->state), std::end(state->state), digest);

  sha->init(digest, state->buffer, state->count);
}

void StoreSha1(const sha1::SHA1* sha, XECRYPT_SHA_STATE* state) {
  std::copy_n(sha->getDigest(), runtime::countof(state->state), state->state);

  state->count = static_cast<uint32_t>(sha->getByteCount());
  std::copy_n(sha->getBlock(), sha->getBlockByteIndex(), state->buffer);
}

void XeCryptShaInit_entry(ppc_ptr_t<XECRYPT_SHA_STATE> sha_state) {
  sha_state.Zero();

  sha_state->state[0] = 0x67452301;
  sha_state->state[1] = 0xEFCDAB89;
  sha_state->state[2] = 0x98BADCFE;
  sha_state->state[3] = 0x10325476;
  sha_state->state[4] = 0xC3D2E1F0;
}

void XeCryptShaUpdate_entry(ppc_ptr_t<XECRYPT_SHA_STATE> sha_state, mapped_void input,
                            u32 input_size) {
  sha1::SHA1 sha;
  InitSha1(&sha, sha_state);

  sha.processBytes(input, input_size);

  StoreSha1(&sha, sha_state);
}

void XeCryptShaFinal_entry(ppc_ptr_t<XECRYPT_SHA_STATE> sha_state, ppc_ptr_t<uint8_t> out,
                           u32 out_size) {
  sha1::SHA1 sha;
  InitSha1(&sha, sha_state);

  uint8_t digest[0x14];
  sha.finalize(digest);

  std::copy_n(digest, std::min<size_t>(runtime::countof(digest), out_size), static_cast<uint8_t*>(out));
  std::copy_n(sha.getDigest(), runtime::countof(sha_state->state), sha_state->state);
}

void XeCryptSha_entry(mapped_void input_1, u32 input_1_size, mapped_void input_2, u32 input_2_size,
                      mapped_void input_3, u32 input_3_size, mapped_void output, u32 output_size) {
  sha1::SHA1 sha;

  if (input_1 && input_1_size) {
    sha.processBytes(input_1, input_1_size);
  }
  if (input_2 && input_2_size) {
    sha.processBytes(input_2, input_2_size);
  }
  if (input_3 && input_3_size) {
    sha.processBytes(input_3, input_3_size);
  }

  uint8_t digest[0x14];
  sha.finalize(digest);
  std::copy_n(digest, std::min<size_t>(runtime::countof(digest), output_size), output.as<uint8_t*>());
}

// TODO: Size of this struct hasn't been confirmed yet.
typedef struct {
  runtime::be<uint32_t> count;     // 0x0
  runtime::be<uint32_t> state[8];  // 0x4
  uint8_t buffer[64];          // 0x24
} XECRYPT_SHA256_STATE;

void XeCryptSha256Init_entry(ppc_ptr_t<XECRYPT_SHA256_STATE> sha_state) {
  sha_state.Zero();

  sha_state->state[0] = 0x6a09e667;
  sha_state->state[1] = 0xbb67ae85;
  sha_state->state[2] = 0x3c6ef372;
  sha_state->state[3] = 0xa54ff53a;
  sha_state->state[4] = 0x510e527f;
  sha_state->state[5] = 0x9b05688c;
  sha_state->state[6] = 0x1f83d9ab;
  sha_state->state[7] = 0x5be0cd19;
}

void XeCryptSha256Update_entry(ppc_ptr_t<XECRYPT_SHA256_STATE> sha_state, mapped_void input,
                               u32 input_size) {
  sha256::SHA256 sha;
  std::copy(std::begin(sha_state->state), std::end(sha_state->state), sha.getHashValues());
  std::copy(std::begin(sha_state->buffer), std::end(sha_state->buffer), sha.getBuffer());
  sha.setTotalSize(sha_state->count);

  sha.add(input, input_size);

  std::copy_n(sha.getHashValues(), runtime::countof(sha_state->state), sha_state->state);
  std::copy_n(sha.getBuffer(), runtime::countof(sha_state->buffer), sha_state->buffer);
  sha_state->count = static_cast<uint32_t>(sha.getTotalSize());
}

void XeCryptSha256Final_entry(ppc_ptr_t<XECRYPT_SHA256_STATE> sha_state, ppc_ptr_t<uint8_t> out,
                              u32 out_size) {
  sha256::SHA256 sha;
  std::copy(std::begin(sha_state->state), std::end(sha_state->state), sha.getHashValues());
  std::copy(std::begin(sha_state->buffer), std::end(sha_state->buffer), sha.getBuffer());
  sha.setTotalSize(sha_state->count);

  uint8_t hash[32];
  sha.getHash(hash);

  std::copy_n(hash, std::min<size_t>(runtime::countof(hash), out_size), static_cast<uint8_t*>(out));
  std::copy(std::begin(hash), std::end(hash), sha_state->buffer);
}

// Byteswaps each 8 bytes
void XeCryptBnQw_SwapDwQwLeBe_entry(ppc_ptr_t<uint64_t> qw_inp, ppc_ptr_t<uint64_t> qw_out,
                                    u32 size) {
  memory::copy_and_swap<uint64_t>(qw_out, qw_inp, size);
}

typedef struct {
  runtime::be<uint32_t> size;  // size of modulus in 8 byte units
  runtime::be<uint32_t> public_exponent;
  runtime::be<uint64_t> pad_8;

  // followed by modulus, followed by any private-key data
} XECRYPT_RSA;
static_assert_size(XECRYPT_RSA, 0x10);

// Nombres « Ne » : tableau de qwords, poids faible d'abord, chaque qword stocké en gros-boutiste dans la mémoire invitée.
static bn::Num BnLoad(const uint8_t* p, uint32_t qwords) {
  bn::Num r(qwords);
  for (uint32_t i = 0; i < qwords; ++i) {
    uint64_t v = 0;
    for (int k = 0; k < 8; ++k) v = (v << 8) | p[i * 8 + k];
    r[i] = v;
  }
  return r;
}

static void BnStore(uint8_t* p, const bn::Num& n) {
  for (size_t i = 0; i < n.size(); ++i) {
    for (int k = 0; k < 8; ++k) p[i * 8 + k] = uint8_t(n[i] >> (56 - 8 * k));
  }
}

static uint32_t BnBe32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// Blob XECRYPT_RSA : u32 taille (en qwords), u32 exposant public, u64 réservé, module, puis (clé privée) p, q, dp, dq, cr
// de taille/2 qwords chacun. Garde-fous : taille 1..64 qwords (4096 bits), module impair.
static bool BnRsaModulus(const uint8_t* rsa, uint32_t& n, bn::Num& mod) {
  n = BnBe32(rsa);
  if (n == 0 || n > 64) return false;
  mod = BnLoad(rsa + 0x10, n);
  return (mod[0] & 1) != 0;
}

// 0 = échec (pas un BOOL). b = a^e mod n.
u32 XeCryptBnQwNeRsaPubCrypt_entry(mapped_void qw_a, mapped_void qw_b, mapped_void rsa_ptr) {
  const uint8_t* rsa = reinterpret_cast<const uint8_t*>(rsa_ptr.host_address());
  uint32_t n;
  bn::Num mod;
  if (!BnRsaModulus(rsa, n, mod)) return 0;
  const bn::Num e = {BnBe32(rsa + 4)};
  BnStore(reinterpret_cast<uint8_t*>(qw_b.host_address()),
          bn::ModExp(BnLoad(reinterpret_cast<const uint8_t*>(qw_a.host_address()), n), e, mod));
  return 1;
}

// b = a^d mod n par restes chinois (p, q, dp, dq, cr à la suite du module).
u32 XeCryptBnQwNeRsaPrvCrypt_entry(mapped_void qw_a, mapped_void qw_b, mapped_void rsa_ptr) {
  const uint8_t* rsa = reinterpret_cast<const uint8_t*>(rsa_ptr.host_address());
  uint32_t n;
  bn::Num mod;
  if (!BnRsaModulus(rsa, n, mod) || n % 2) return 0;
  const uint32_t h = n / 2;
  const uint8_t* k = rsa + 0x10 + n * 8;
  const bn::Num p = BnLoad(k, h), q = BnLoad(k + h * 8, h), dp = BnLoad(k + h * 16, h),
                dq = BnLoad(k + h * 24, h), cr = BnLoad(k + h * 32, h);
  if (!(p[0] & 1) || !(q[0] & 1)) return 0;
  BnStore(reinterpret_cast<uint8_t*>(qw_b.host_address()),
          bn::RsaCrt(BnLoad(reinterpret_cast<const uint8_t*>(qw_a.host_address()), n), p, q, dp, dq, cr));
  return 1;
}

// (src, dst, nombre de qwords/dwords)
void XeCryptBnQw_Copy_entry(mapped_void src, mapped_void dst, u32 count) {
  std::memmove(dst, src, size_t(count) * 8);
}
void XeCryptBnQw_Zero_entry(mapped_void dst, u32 count) {
  std::memset(dst, 0, size_t(count) * 8);
}
void XeCryptBnDw_Copy_entry(mapped_void src, mapped_void dst, u32 count) {
  std::memmove(dst, src, size_t(count) * 4);
}
void XeCryptBnDw_Zero_entry(mapped_void dst, u32 count) {
  std::memset(dst, 0, size_t(count) * 4);
}

u32 XeCryptBnDwLePkcs1Verify_entry(mapped_void hash, mapped_void sig, u32 size) {
  // BOOL return value
  return 1;
}

void XeCryptRandom_entry(mapped_void buf, u32 buf_size) {
  std::memset(buf, 0xFD, buf_size);
}

struct XECRYPT_DES_STATE {
  uint32_t keytab[16][2];
};

// Sets bit 0 to make the parity odd
void XeCryptDesParity_entry(mapped_void inp, u32 inp_size, mapped_void out_ptr) {
  DES::set_parity(inp, inp_size, out_ptr);
}

struct XECRYPT_DES3_STATE {
  XECRYPT_DES_STATE des_state[3];
};

// DES simple : même état (16 sous-clés de 64 bits) que 3DES, une seule clé.
void XeCryptDesKey_entry(ppc_ptr_t<XECRYPT_DES_STATE> state_ptr, mapped_u64 key) {
  DES des(key[0]);
  std::memcpy(state_ptr->keytab, des.get_sub_key(), 128);
}

void XeCryptDesEcb_entry(ppc_ptr_t<XECRYPT_DES_STATE> state_ptr, mapped_u64 inp, mapped_u64 out,
                         u32 encrypt) {
  DES des((ui64*)state_ptr->keytab);
  *out = encrypt ? des.encrypt(*inp) : des.decrypt(*inp);
}

void XeCryptDesCbc_entry(ppc_ptr_t<XECRYPT_DES_STATE> state_ptr, mapped_u64 inp, u32 inp_size,
                         mapped_u64 out, mapped_u64 feed, u32 encrypt) {
  DES des((ui64*)state_ptr->keytab);
  uint64_t last_block = *feed;
  for (uint32_t i = 0; i < inp_size / 8; i++) {
    uint64_t block = inp[i];
    if (encrypt) {
      last_block = des.encrypt(block ^ last_block);
      out[i] = last_block;
    } else {
      out[i] = des.decrypt(block) ^ last_block;
      last_block = block;
    }
  }
  *feed = last_block;
}

void XeCryptDes3Key_entry(ppc_ptr_t<XECRYPT_DES3_STATE> state_ptr, mapped_u64 key) {
  DES3 des3(key[0], key[1], key[2]);
  DES* des = des3.getDES();

  // Store our DES state into the state.
  for (int i = 0; i < 3; i++) {
    std::memcpy(state_ptr->des_state[i].keytab, des[i].get_sub_key(), 128);
  }
}

void XeCryptDes3Ecb_entry(ppc_ptr_t<XECRYPT_DES3_STATE> state_ptr, mapped_u64 inp, mapped_u64 out,
                          u32 encrypt) {
  DES3 des3((ui64*)state_ptr->des_state[0].keytab, (ui64*)state_ptr->des_state[1].keytab,
            (ui64*)state_ptr->des_state[2].keytab);

  if (encrypt) {
    *out = des3.encrypt(*inp);
  } else {
    *out = des3.decrypt(*inp);
  }
}

void XeCryptDes3Cbc_entry(ppc_ptr_t<XECRYPT_DES3_STATE> state_ptr, mapped_u64 inp, u32 inp_size,
                          mapped_u64 out, mapped_u64 feed, u32 encrypt) {
  DES3 des3((ui64*)state_ptr->des_state[0].keytab, (ui64*)state_ptr->des_state[1].keytab,
            (ui64*)state_ptr->des_state[2].keytab);

  // DES can only do 8-byte chunks at a time!
  assert_true(inp_size % 8 == 0);

  uint64_t last_block = *feed;
  for (uint32_t i = 0; i < inp_size / 8; i++) {
    uint64_t block = inp[i];
    if (encrypt) {
      last_block = des3.encrypt(block ^ last_block);
      out[i] = last_block;
    } else {
      out[i] = des3.decrypt(block) ^ last_block;
      last_block = block;
    }
  }

  *feed = last_block;
}

struct XECRYPT_AES_STATE {
  uint8_t keytabenc[11][4][4];  // 0x0
  uint8_t keytabdec[11][4][4];  // 0xB0
};
static_assert_size(XECRYPT_AES_STATE, 0x160);

static inline uint8_t xeXeCryptAesMul2(uint8_t a) {
  return (a & 0x80) ? ((a << 1) ^ 0x1B) : (a << 1);
}

void XeCryptAesKey_entry(ppc_ptr_t<XECRYPT_AES_STATE> state_ptr, mapped_void key) {
  aes_key_schedule_128(key, reinterpret_cast<uint8_t*>(state_ptr->keytabenc));
  // Decryption key schedule not needed by openluopworld/aes_128, but generated
  // to fill the context structure properly.
  std::memcpy(state_ptr->keytabdec[0], state_ptr->keytabenc[10], 16);
  // Inverse MixColumns.
  for (uint32_t i = 1; i < 10; ++i) {
    const uint8_t* enc = reinterpret_cast<const uint8_t*>(state_ptr->keytabenc[10 - i]);
    uint8_t* dec = reinterpret_cast<uint8_t*>(state_ptr->keytabdec[i]);
    uint8_t t, u, v;
    t = enc[0] ^ enc[1] ^ enc[2] ^ enc[3];
    dec[0] = t ^ enc[0] ^ xeXeCryptAesMul2(enc[0] ^ enc[1]);
    dec[1] = t ^ enc[1] ^ xeXeCryptAesMul2(enc[1] ^ enc[2]);
    dec[2] = t ^ enc[2] ^ xeXeCryptAesMul2(enc[2] ^ enc[3]);
    dec[3] = t ^ enc[3] ^ xeXeCryptAesMul2(enc[3] ^ enc[0]);
    u = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[0] ^ enc[2]));
    v = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[1] ^ enc[3]));
    t = xeXeCryptAesMul2(u ^ v);
    dec[0] ^= t ^ u;
    dec[1] ^= t ^ v;
    dec[2] ^= t ^ u;
    dec[3] ^= t ^ v;
    t = enc[4] ^ enc[5] ^ enc[6] ^ enc[7];
    dec[4] = t ^ enc[4] ^ xeXeCryptAesMul2(enc[4] ^ enc[5]);
    dec[5] = t ^ enc[5] ^ xeXeCryptAesMul2(enc[5] ^ enc[6]);
    dec[6] = t ^ enc[6] ^ xeXeCryptAesMul2(enc[6] ^ enc[7]);
    dec[7] = t ^ enc[7] ^ xeXeCryptAesMul2(enc[7] ^ enc[4]);
    u = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[4] ^ enc[6]));
    v = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[5] ^ enc[7]));
    t = xeXeCryptAesMul2(u ^ v);
    dec[4] ^= t ^ u;
    dec[5] ^= t ^ v;
    dec[6] ^= t ^ u;
    dec[7] ^= t ^ v;
    t = enc[8] ^ enc[9] ^ enc[10] ^ enc[11];
    dec[8] = t ^ enc[8] ^ xeXeCryptAesMul2(enc[8] ^ enc[9]);
    dec[9] = t ^ enc[9] ^ xeXeCryptAesMul2(enc[9] ^ enc[10]);
    dec[10] = t ^ enc[10] ^ xeXeCryptAesMul2(enc[10] ^ enc[11]);
    dec[11] = t ^ enc[11] ^ xeXeCryptAesMul2(enc[11] ^ enc[8]);
    u = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[8] ^ enc[10]));
    v = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[9] ^ enc[11]));
    t = xeXeCryptAesMul2(u ^ v);
    dec[8] ^= t ^ u;
    dec[9] ^= t ^ v;
    dec[10] ^= t ^ u;
    dec[11] ^= t ^ v;
    t = enc[12] ^ enc[13] ^ enc[14] ^ enc[15];
    dec[12] = t ^ enc[12] ^ xeXeCryptAesMul2(enc[12] ^ enc[13]);
    dec[13] = t ^ enc[13] ^ xeXeCryptAesMul2(enc[13] ^ enc[14]);
    dec[14] = t ^ enc[14] ^ xeXeCryptAesMul2(enc[14] ^ enc[15]);
    dec[15] = t ^ enc[15] ^ xeXeCryptAesMul2(enc[15] ^ enc[12]);
    u = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[12] ^ enc[14]));
    v = xeXeCryptAesMul2(xeXeCryptAesMul2(enc[13] ^ enc[15]));
    t = xeXeCryptAesMul2(u ^ v);
    dec[12] ^= t ^ u;
    dec[13] ^= t ^ v;
    dec[14] ^= t ^ u;
    dec[15] ^= t ^ v;
  }
  std::memcpy(state_ptr->keytabdec[10], state_ptr->keytabenc[0], 16);
  // TODO(Triang3l): Verify the order in keytabenc and everything in keytabdec.
}

void XeCryptAesEcb_entry(ppc_ptr_t<XECRYPT_AES_STATE> state_ptr, mapped_void inp_ptr,
                         mapped_void out_ptr, u32 encrypt) {
  const uint8_t* keytab = reinterpret_cast<const uint8_t*>(state_ptr->keytabenc);
  if (encrypt) {
    aes_encrypt_128(keytab, inp_ptr, out_ptr);
  } else {
    aes_decrypt_128(keytab, inp_ptr, out_ptr);
  }
}

void XeCryptAesCbc_entry(ppc_ptr_t<XECRYPT_AES_STATE> state_ptr, mapped_void inp_ptr, u32 inp_size,
                         mapped_void out_ptr, mapped_void feed_ptr, u32 encrypt) {
  const uint8_t* keytab = reinterpret_cast<const uint8_t*>(state_ptr->keytabenc);
  const uint8_t* inp = inp_ptr.as<const uint8_t*>();
  uint8_t* out = out_ptr.as<uint8_t*>();
  uint8_t* feed = feed_ptr.as<uint8_t*>();
  if (encrypt) {
    for (uint32_t i = 0; i < inp_size; i += 16) {
      for (uint32_t j = 0; j < 16; ++j) {
        feed[j] ^= inp[j];
      }
      aes_encrypt_128(keytab, feed, feed);
      std::memcpy(out, feed, 16);
      inp += 16;
      out += 16;
    }
  } else {
    for (uint32_t i = 0; i < inp_size; i += 16) {
      // In case inp == out.
      uint8_t tmp[16];
      std::memcpy(tmp, inp, 16);
      aes_decrypt_128(keytab, inp, out);
      for (uint32_t j = 0; j < 16; ++j) {
        out[j] ^= feed[j];
      }
      std::memcpy(feed, tmp, 16);
      inp += 16;
      out += 16;
    }
  }
}

void XeCryptHmacSha_entry(mapped_void key, u32 key_size_in, mapped_void inp_1, u32 inp_1_size,
                          mapped_void inp_2, u32 inp_2_size, mapped_void inp_3, u32 inp_3_size,
                          mapped_void out, u32 out_size) {
  uint32_t key_size = key_size_in;
  sha1::SHA1 sha;
  uint8_t kpad_i[0x40];
  uint8_t kpad_o[0x40];
  uint8_t tmp_key[0x40];
  std::memset(kpad_i, 0x36, 0x40);
  std::memset(kpad_o, 0x5C, 0x40);

  // Setup HMAC key
  // If > block size, use its hash
  if (key_size > 0x40) {
    sha1::SHA1 sha_key;
    sha_key.processBytes(key, key_size);
    sha_key.finalize((uint8_t*)tmp_key);

    key_size = 0x14u;
  } else {
    std::memcpy(tmp_key, key, key_size);
  }

  for (uint32_t i = 0; i < key_size; i++) {
    kpad_i[i] = tmp_key[i] ^ 0x36;
    kpad_o[i] = tmp_key[i] ^ 0x5C;
  }

  // Inner
  sha.processBytes(kpad_i, 0x40);

  if (inp_1_size) {
    sha.processBytes(inp_1, inp_1_size);
  }

  if (inp_2_size) {
    sha.processBytes(inp_2, inp_2_size);
  }

  if (inp_3_size) {
    sha.processBytes(inp_3, inp_3_size);
  }

  uint8_t digest[0x14];
  sha.finalize(digest);
  sha.reset();

  // Outer
  sha.processBytes(kpad_o, 0x40);
  sha.processBytes(digest, 0x14);
  sha.finalize(digest);

  std::memcpy(out, digest, std::min((uint32_t)out_size, 0x14u));
}

// XECRYPT_HMACSHA_STATE : deux états SHA-1 consécutifs (interne, externe), 0xB0 octets.
// Init(state, clé, taille) / Update(state, données, taille) / Final(state, sortie, taille).
void XeCryptHmacShaInit_entry(ppc_ptr_t<XECRYPT_SHA_STATE> state, mapped_void key, u32 key_size) {
  uint8_t tmp_key[0x40] = {};
  uint8_t kpad_i[0x40], kpad_o[0x40];
  if (key_size > 0x40) {
    sha1::SHA1 sha_key;
    sha_key.processBytes(key, key_size);
    sha_key.finalize(tmp_key);
  } else if (key_size) {
    std::memcpy(tmp_key, key, key_size);
  }
  for (uint32_t i = 0; i < 0x40; i++) {
    kpad_i[i] = tmp_key[i] ^ 0x36;
    kpad_o[i] = tmp_key[i] ^ 0x5C;
  }
  XECRYPT_SHA_STATE* inner = state;
  XECRYPT_SHA_STATE* outer = inner + 1;
  XeCryptShaInit_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(inner));
  XeCryptShaUpdate_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(inner),
                         mapped_void::from_host(kpad_i), 0x40);
  XeCryptShaInit_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(outer));
  XeCryptShaUpdate_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(outer),
                         mapped_void::from_host(kpad_o), 0x40);
}

void XeCryptHmacShaUpdate_entry(ppc_ptr_t<XECRYPT_SHA_STATE> state, mapped_void input,
                                u32 input_size) {
  XeCryptShaUpdate_entry(state, input, input_size);
}

void XeCryptHmacShaFinal_entry(ppc_ptr_t<XECRYPT_SHA_STATE> state, ppc_ptr_t<uint8_t> out,
                               u32 out_size) {
  XECRYPT_SHA_STATE* inner = state;
  XECRYPT_SHA_STATE* outer = inner + 1;
  uint8_t digest[0x14];
  XeCryptShaFinal_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(inner),
                        ppc_ptr_t<uint8_t>::from_host(digest), 0x14);
  XeCryptShaUpdate_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(outer),
                         mapped_void::from_host(digest), 0x14);
  XeCryptShaFinal_entry(ppc_ptr_t<XECRYPT_SHA_STATE>::from_host(outer), out, out_size);
}

// Keys
// TODO: Array of keys we need

// Retail key 0x19
static const uint8_t key19[] = {0xE1, 0xBC, 0x15, 0x9C, 0x73, 0xB1, 0xEA, 0xE9,
                                0xAB, 0x31, 0x70, 0xF3, 0xAD, 0x47, 0xEB, 0xF3};

// XeCryptHmacShaVerify(clé, tailleClé, e1, t1, e2, t2, e3, t3, attendu, tailleAttendue) : TRUE si le HMAC-SHA1 recalculé
// (tronqué à tailleAttendue, 20 octets max) égale `attendu`.
u32 XeCryptHmacShaVerify_entry(mapped_void key, u32 key_size, mapped_void inp_1, u32 inp_1_size,
                               mapped_void inp_2, u32 inp_2_size, mapped_void inp_3,
                               u32 inp_3_size, mapped_void expected, u32 expected_size) {
  uint8_t digest[0x14];
  XeCryptHmacSha_entry(key, key_size, inp_1, inp_1_size, inp_2, inp_2_size, inp_3, inp_3_size,
                       mapped_void::from_host(digest), 0x14);
  const uint32_t n = std::min<uint32_t>(expected_size, 0x14u);
  return n && std::memcmp(digest, expected, n) == 0 ? 1 : 0;
}

// Signature RSA : acceptée, comme XeCryptBnDwLePkcs1Verify (HLE, pas de clé Microsoft embarquée).
u32 XeCryptBnQwBeSigVerify_entry(mapped_void sig, mapped_void hash, u32 size, mapped_void key) {
  return 1;
}

u32 XeKeysHmacSha_entry(u32 key_num, mapped_void inp_1, u32 inp_1_size, mapped_void inp_2,
                        u32 inp_2_size, mapped_void inp_3, u32 inp_3_size, mapped_void out,
                        u32 out_size) {
  const uint8_t* key = nullptr;
  if (key_num == 0x19) {
    key = key19;
  }

  if (key) {
    XeCryptHmacSha_entry(mapped_void::from_host((void*)key), 0x10, inp_1, inp_1_size, inp_2,
                         inp_2_size, inp_3, inp_3_size, out, out_size);

    return X_STATUS_SUCCESS;
  }

  return X_STATUS_UNSUCCESSFUL;
}

static const uint8_t xe_key_obfuscation_key[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

u32 XeKeysAesCbcUsingKey_entry(mapped_void obscured_key, mapped_void inp_ptr, u32 inp_size,
                               mapped_void out_ptr, mapped_void feed_ptr, u32 encrypt) {
  uint8_t key[16];

  // Deobscure key
  XECRYPT_AES_STATE aes;
  XeCryptAesKey_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes),
                      mapped_void::from_host((void*)xe_key_obfuscation_key));
  XeCryptAesEcb_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes), obscured_key,
                      mapped_void::from_host(key), 0);

  // Run CBC using deobscured key
  XeCryptAesKey_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes), mapped_void::from_host(key));
  XeCryptAesCbc_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes), inp_ptr, inp_size, out_ptr,
                      feed_ptr, encrypt);

  return X_STATUS_SUCCESS;
}

u32 XeKeysObscureKey_entry(mapped_void input, mapped_void output) {
  // Based on HvxKeysObscureKey
  // Seems to encrypt input with per-console KEY_OBFUSCATION_KEY (key 0x18)

  XECRYPT_AES_STATE aes;
  XeCryptAesKey_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes),
                      mapped_void::from_host((void*)xe_key_obfuscation_key));
  XeCryptAesEcb_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes), input, output, 1);

  return X_STATUS_SUCCESS;
}

u32 XeKeysHmacShaUsingKey_entry(mapped_void obscured_key, mapped_void inp_1, u32 inp_1_size,
                                mapped_void inp_2, u32 inp_2_size, mapped_void inp_3,
                                u32 inp_3_size, mapped_void out, u32 out_size) {
  if (!obscured_key) {
    return X_STATUS_INVALID_PARAMETER;
  }

  uint8_t key[16];

  // Deobscure key
  XECRYPT_AES_STATE aes;
  XeCryptAesKey_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes),
                      mapped_void::from_host((void*)xe_key_obfuscation_key));
  XeCryptAesEcb_entry(ppc_ptr_t<XECRYPT_AES_STATE>::from_host(&aes), obscured_key,
                      mapped_void::from_host(key), 0);

  XeCryptHmacSha_entry(mapped_void::from_host(key), 0x10, inp_1, inp_1_size, inp_2, inp_2_size,
                       inp_3, inp_3_size, out, out_size);
  return X_STATUS_SUCCESS;
}

u32 XeKeysConsolePrivateKeySign_entry(mapped_void hash, mapped_void signature) {
  RTKRNL_DEBUG("XeKeysConsolePrivateKeySign - stub");
  return 0;  // Success
}

u32 XeKeysConsoleSignatureVerification_entry(mapped_void hash, mapped_void signature,
                                             mapped_void pubkey) {
  RTKRNL_DEBUG("XeKeysConsoleSignatureVerification - stub");
  return 0;  // Success (signature valid)
}


// ---- Palier B : coffre de clés (« keyvault ») absent, rien n'est fabriqué ----
// Clés 20 et 21 : numéro de série de la console, 12 octets (dash.xex 9225F210 et 928A614C, XAM 818B3818 et 81891FD8 ; l'appelant fixe *taille = 12).
// Sans coffre : 12 octets à zéro (chaîne vide), succès. ⚠ Les autres clés (57 = clé publique RSA 272 octets de XeCryptBnDwLePkcs1Verify, 65, 66, 56)
// ne sont PAS servies : r3 = identifiant (> 0, jamais un échec : un échec de la clé 57 = signature invalide, XAM 8196CE84/81AB7728/81A628CC) et
// aucune écriture, comportement identique au stub d'origine ; l'avertissement « STUB » reste le témoin (clé publique Microsoft absente).
// SHA-1 de : la somme RotSum des deux entrées (2 fois), les deux entrées, puis son complément (2 fois).
void XeCryptRotSumSha_entry(mapped_void input_1, u32 input_1_size, mapped_void input_2, u32 input_2_size, mapped_void output,
                            u32 output_size) {
  const uint8_t* in1 = input_1 ? input_1.as<uint8_t*>() : nullptr;
  const uint8_t* in2 = input_2 ? input_2.as<uint8_t*>() : nullptr;
  const size_t n1 = in1 ? static_cast<uint32_t>(input_1_size) : 0;
  const size_t n2 = in2 ? static_cast<uint32_t>(input_2_size) : 0;

  RotSum sum;
  sum.Update(in1, n1);
  sum.Update(in2, n2);
  uint8_t state[32];
  sum.Store(state);

  sha1::SHA1 sha;
  sha.processBytes(state, sizeof(state));
  sha.processBytes(state, sizeof(state));
  if (n1) sha.processBytes(in1, n1);
  if (n2) sha.processBytes(in2, n2);
  for (uint8_t& b : state) b = static_cast<uint8_t>(~b);
  sha.processBytes(state, sizeof(state));
  sha.processBytes(state, sizeof(state));

  uint8_t digest[0x14];
  sha.finalize(digest);
  if (output) {
    std::copy_n(digest, std::min<size_t>(sizeof(digest), static_cast<uint32_t>(output_size)), output.as<uint8_t*>());
  }
}

u32 XeKeysGetKey_entry(u32 key_id, mapped_void buffer, mapped_u32 length) {
  if ((key_id == 20 || key_id == 21) && buffer && length) {
    if (length.value() < 12) {
      *length = 12;
      return 0xC0000023;  // STATUS_BUFFER_TOO_SMALL
    }
    std::memset(buffer.host_address(), 0, 12);
    *length = 12;
    return 0;
  }
  // Clé 57 (XeKeys du démarrage, vérification RSA toujours acceptée) : absente à dessein, jamais fabriquée. Les autres restent signalées.
  if (key_id == 57) {
    RTKRNL_DEBUG("XeKeysGetKey : clé 57 absente (non fabriquée)");
  } else {
    RTKRNL_WARN("XeKeysGetKey STUB - clé {} absente (non fabriquée) : succès sans écriture", key_id);
  }
  return key_id;
}

// XeKeysGetKeyProperties(clé) : mots de poids faible = taille de la clé (XAM 81891FB4, 81B52D68 : `clrlwi r3,16`).
u32 XeKeysGetKeyProperties_entry(u32 key_id) {
  if (key_id == 20 || key_id == 21) {
    return 12;
  }
  RTKRNL_WARN("XeKeysGetKeyProperties STUB - clé {} (taille inconnue)", key_id);
  return key_id;
}

// XeKeysGetMediaID(&identifiant, 1) : ni disque ni authentification de disque (lecteur vide) → échec ; les sites 9229BD98, 922A63B4, 8186EFA0,
// 81879218 (`blt` = ignorent le disque) et 8188ACB0 (retour ignoré, global à zéro) sont tous cohérents avec « aucun média ».
u32 XeKeysGetMediaID_entry(mapped_void media_id, u32 flag) {
  return 0xC0000013;  // STATUS_NO_MEDIA_IN_DEVICE
}

// XeKeysExGetKey(256|257|258, tampon, &taille) : zone étendue du coffre (hachage 40 octets, 20 octets, bloc) écrite par XeKeysExSetKey au
// moment de la mise à jour système (XAM 81A63640-81A63694). Non persistée : jamais présente → introuvable (`blt` aux 3 sites 81A646B8/
// 81A64718/81A647A0 = chemin « rien d'enregistré », identique au tampon à zéro que laissait le stub).
u32 XeKeysExGetKey_entry(u32 key_id, mapped_void buffer, mapped_u32 length) {
  return 0xC0000225;  // STATUS_NOT_FOUND
}

// DevAuthGetStatistics(type, tampon, taille, &nombre) : statistiques d'authentification de disque (enregistrements de 56 octets), aucun disque
// → 0 enregistrement, succès (XAM 8188C2D4 type 1 lit *nombre ; type 2, 819DAC50/819DB114, ignore le retour).
u32 DevAuthGetStatistics_entry(u32 type, mapped_void buffer, u32 size, mapped_u32 count) {
  if (count) {
    *count = 0;
  }
  return 0;
}

RT_EXPORT_STUB(__imp__XeKeysGetConsoleCertificate);
RT_EXPORT_STUB(__imp__XeCryptBnDwLeDhEqualBase);
RT_EXPORT_STUB(__imp__XeCryptBnDwLeDhInvalBase);
RT_EXPORT_STUB(__imp__XeCryptBnDwLeDhModExp);
RT_EXPORT_STUB(__imp__XeCryptBnDw_SwapLeBe);
RT_EXPORT_STUB(__imp__XeCryptBnDwLePkcs1Format);
RT_EXPORT_STUB(__imp__XeCryptBnQwBeSigCreate);
RT_EXPORT_STUB(__imp__XeCryptBnQwBeSigFormat);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeModExp);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeModExpRoot);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeModInv);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeModMul);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeRsaKeyGen);
RT_EXPORT_STUB(__imp__XeCryptBnQw_SwapDwQw);
RT_EXPORT_STUB(__imp__XeCryptBnQw_SwapLeBe);
RT_EXPORT_STUB(__imp__XeCryptChainAndSumMac);
RT_EXPORT_STUB(__imp__XeCryptHmacMd5Init);
RT_EXPORT_STUB(__imp__XeCryptHmacMd5Update);
RT_EXPORT_STUB(__imp__XeCryptHmacMd5Final);
RT_EXPORT_STUB(__imp__XeCryptHmacMd5);
RT_EXPORT_STUB(__imp__XeCryptMd5Init);
RT_EXPORT_STUB(__imp__XeCryptMd5Update);
RT_EXPORT_STUB(__imp__XeCryptMd5Final);
RT_EXPORT_STUB(__imp__XeCryptMd5);
RT_EXPORT_STUB(__imp__XeCryptParveEcb);
RT_EXPORT_STUB(__imp__XeCryptParveCbcMac);
RT_EXPORT_STUB(__imp__XeCryptSha256);
RT_EXPORT_STUB(__imp__XeCryptSha384Init);
RT_EXPORT_STUB(__imp__XeCryptSha384Update);
RT_EXPORT_STUB(__imp__XeCryptSha384Final);
RT_EXPORT_STUB(__imp__XeCryptSha384);
RT_EXPORT_STUB(__imp__XeCryptSha512Init);
RT_EXPORT_STUB(__imp__XeCryptSha512Update);
RT_EXPORT_STUB(__imp__XeCryptSha512Final);
RT_EXPORT_STUB(__imp__XeCryptSha512);
RT_EXPORT_STUB(__imp__XeCryptBnQwNeCompare);
RT_EXPORT_STUB(__imp__XeKeysGetFactoryChallenge);
RT_EXPORT_STUB(__imp__XeKeysSetFactoryResponse);
RT_EXPORT_STUB(__imp__XeKeysInitializeFuses);
RT_EXPORT_STUB(__imp__XeKeysSaveBootLoader);
RT_EXPORT_STUB(__imp__XeKeysSaveKeyVault);
RT_EXPORT_STUB(__imp__XeKeysGetStatus);
RT_EXPORT_STUB(__imp__XeKeysGeneratePrivateKey);
RT_EXPORT_STUB(__imp__XeKeysSetKey);
RT_EXPORT_STUB(__imp__XeKeysGenerateRandomKey);
RT_EXPORT_STUB(__imp__XeKeysGetDigest);
RT_EXPORT_STUB(__imp__XeKeysGetConsoleID);
RT_EXPORT_STUB(__imp__XeKeysGetConsoleType);
RT_EXPORT_STUB(__imp__XeKeysQwNeRsaPrvCrypt);
RT_EXPORT_STUB(__imp__XeKeysAesCbc);
RT_EXPORT_STUB(__imp__XeKeysDes2Cbc);
RT_EXPORT_STUB(__imp__XeKeysDesCbc);
RT_EXPORT_STUB(__imp__XeKeysSaveBootLoaderEx);
RT_EXPORT_STUB(__imp__XeKeysDes2CbcUsingKey);
RT_EXPORT_STUB(__imp__XeKeysDesCbcUsingKey);
RT_EXPORT_STUB(__imp__XeKeysObfuscate);
RT_EXPORT_STUB(__imp__XeKeysUnObfuscate);
RT_EXPORT_STUB(__imp__XeKeysVerifyRSASignature);
RT_EXPORT_STUB(__imp__XeKeysSaveSystemUpdate);
RT_EXPORT_STUB(__imp__XeKeysLockSystemUpdate);
RT_EXPORT_STUB(__imp__XeKeysExecute);
RT_EXPORT_STUB(__imp__XeKeysGetVersions);
RT_EXPORT_STUB(__imp__XeKeysSetRevocationList);
RT_EXPORT_STUB(__imp__XeKeysSecurityInitialize);
RT_EXPORT_STUB(__imp__XeKeysSecurityLoadSettings);
RT_EXPORT_STUB(__imp__XeKeysSecuritySaveSettings);
RT_EXPORT_STUB(__imp__XeKeysSecuritySetDetected);
RT_EXPORT_STUB(__imp__XeKeysSecuritySetActivated);
RT_EXPORT_STUB(__imp__XeKeysDvdAuthAP25InstallTable);
RT_EXPORT_STUB(__imp__XeKeysDvdAuthAP25GetTableVersion);
RT_EXPORT_STUB(__imp__XeKeysGetProtectedFlag);
RT_EXPORT_STUB(__imp__XeKeysGetUpdateSequence);
RT_EXPORT_STUB(__imp__XeKeysDvdAuthExActivate);
RT_EXPORT_STUB(__imp__XeKeysRevokeSaveSettings);
RT_EXPORT_STUB(__imp__XeKeysLoadKeyVault);
RT_EXPORT_STUB(__imp__XeKeysRevokeUpdateDynamic);
RT_EXPORT_STUB(__imp__XeKeysSecuritySetStat);
RT_EXPORT_STUB(__imp__XeKeysFcrtLoad);
RT_EXPORT_STUB(__imp__XeKeysFcrtSave);
RT_EXPORT_STUB(__imp__XeKeysFcrtSet);
RT_EXPORT_STUB(__imp__XeKeysRevokeIsDeviceRevoked);
RT_EXPORT_STUB(__imp__XeKeysDvdAuthExSave);
RT_EXPORT_STUB(__imp__XeKeysDvdAuthExInstall);
RT_EXPORT_STUB(__imp__XeKeysObfuscateEx);
RT_EXPORT_STUB(__imp__XeKeysUnObfuscateEx);
RT_EXPORT_STUB(__imp__XeKeysVerifyPIRSSignature);
RT_EXPORT_STUB(__imp__XeCryptAesCtr);
RT_EXPORT_STUB(__imp__XeCryptAesCbcMac);
RT_EXPORT_STUB(__imp__XeCryptAesDmMac);
RT_EXPORT_STUB(__imp__XeKeysGetTruncatedSecondaryConsoleId);
RT_EXPORT_STUB(__imp__XeCryptSha224Init);
RT_EXPORT_STUB(__imp__XeCryptAesCreateKeySchedule);
RT_EXPORT_STUB(__imp__XeCryptAesEncryptOne);
RT_EXPORT_STUB(__imp__XeCryptAesDecryptOne);
RT_EXPORT_STUB(__imp__XeCryptAesCbcEncrypt);
RT_EXPORT_STUB(__imp__XeCryptAesCbcDecrypt);
RT_EXPORT_STUB(__imp__XeCryptAesGcmInitialize);
RT_EXPORT_STUB(__imp__XeCryptAesGcmUpdate);
RT_EXPORT_STUB(__imp__XeCryptAesGcmFinalize);
RT_EXPORT_STUB(__imp__XeCryptEccGetCurveParameters);
RT_EXPORT_STUB(__imp__XeCryptEccEcdhGenerateKeypair);
RT_EXPORT_STUB(__imp__XeCryptEccEcdhExponentiate);
RT_EXPORT_STUB(__imp__XeCryptEccEcdsaGenerateSignature);
RT_EXPORT_STUB(__imp__XeCryptEccEcdsaVerifySignature);

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__XeKeysGetKey, runtime::kernel::xboxkrnl::XeKeysGetKey_entry)
RT_EXPORT(__imp__XeKeysGetKeyProperties, runtime::kernel::xboxkrnl::XeKeysGetKeyProperties_entry)
RT_EXPORT(__imp__XeKeysGetMediaID, runtime::kernel::xboxkrnl::XeKeysGetMediaID_entry)
RT_EXPORT(__imp__XeKeysExGetKey, runtime::kernel::xboxkrnl::XeKeysExGetKey_entry)
RT_EXPORT(__imp__DevAuthGetStatistics, runtime::kernel::xboxkrnl::DevAuthGetStatistics_entry)
// Zone étendue du coffre : XeKeysExSetKey (3 appels par démarrage, XAM 81A6363x) puis XeKeysExSaveKeyVault ; les 3 sites testent `blt` : 0 = écrit.
// Rien n'est conservé (coffre absent ; XeKeysExGetKey ne retrouve rien).
RT_EXPORT_NOEFFECT(__imp__XeKeysExSetKey, 0);
RT_EXPORT_NOEFFECT(__imp__XeKeysExSaveKeyVault, 0);
// XeKeysSetProtectedFlag(0, drapeau) : retour ignoré aux 5 sites de XAM (sub_81944890, 8185F56C, 81878804, 81876950, 818763B4).
RT_EXPORT_NOEFFECT(__imp__XeKeysSetProtectedFlag, 0);
// Masques 64 bits de violations de sécurité détectées / activées : 0 = aucune (XAM 81892300, 81892368, 8189245C, 818924B4, 81A14AF8 ; le test
// `& 0x1000` de 81A14AF8 ne s'arme pas).
RT_EXPORT_NOEFFECT(__imp__XeKeysSecurityGetDetected, 0);
RT_EXPORT_NOEFFECT(__imp__XeKeysSecurityGetActivated, 0);

RT_EXPORT(__imp__XeCryptRc4Key, runtime::kernel::xboxkrnl::XeCryptRc4Key_entry)
RT_EXPORT(__imp__XeCryptRc4Ecb, runtime::kernel::xboxkrnl::XeCryptRc4Ecb_entry)
RT_EXPORT(__imp__XeCryptRc4, runtime::kernel::xboxkrnl::XeCryptRc4_entry)
RT_EXPORT(__imp__XeCryptShaInit, runtime::kernel::xboxkrnl::XeCryptShaInit_entry)
RT_EXPORT(__imp__XeCryptShaUpdate, runtime::kernel::xboxkrnl::XeCryptShaUpdate_entry)
RT_EXPORT(__imp__XeCryptShaFinal, runtime::kernel::xboxkrnl::XeCryptShaFinal_entry)
RT_EXPORT(__imp__XeCryptRotSumSha, runtime::kernel::xboxkrnl::XeCryptRotSumSha_entry)
RT_EXPORT(__imp__XeCryptSha, runtime::kernel::xboxkrnl::XeCryptSha_entry)
RT_EXPORT(__imp__XeCryptSha256Init, runtime::kernel::xboxkrnl::XeCryptSha256Init_entry)
RT_EXPORT(__imp__XeCryptSha256Update, runtime::kernel::xboxkrnl::XeCryptSha256Update_entry)
RT_EXPORT(__imp__XeCryptSha256Final, runtime::kernel::xboxkrnl::XeCryptSha256Final_entry)
RT_EXPORT(__imp__XeCryptBnQw_SwapDwQwLeBe, runtime::kernel::xboxkrnl::XeCryptBnQw_SwapDwQwLeBe_entry)
RT_EXPORT(__imp__XeCryptBnQwNeRsaPrvCrypt, runtime::kernel::xboxkrnl::XeCryptBnQwNeRsaPrvCrypt_entry)
RT_EXPORT(__imp__XeCryptBnQw_Copy, runtime::kernel::xboxkrnl::XeCryptBnQw_Copy_entry)
RT_EXPORT(__imp__XeCryptBnQw_Zero, runtime::kernel::xboxkrnl::XeCryptBnQw_Zero_entry)
RT_EXPORT(__imp__XeCryptBnDw_Copy, runtime::kernel::xboxkrnl::XeCryptBnDw_Copy_entry)
RT_EXPORT(__imp__XeCryptBnDw_Zero, runtime::kernel::xboxkrnl::XeCryptBnDw_Zero_entry)
RT_EXPORT(__imp__XeCryptBnQwNeRsaPubCrypt, runtime::kernel::xboxkrnl::XeCryptBnQwNeRsaPubCrypt_entry)
RT_EXPORT(__imp__XeCryptBnDwLePkcs1Verify, runtime::kernel::xboxkrnl::XeCryptBnDwLePkcs1Verify_entry)
RT_EXPORT(__imp__XeCryptRandom, runtime::kernel::xboxkrnl::XeCryptRandom_entry)
RT_EXPORT(__imp__XeCryptDesKey, runtime::kernel::xboxkrnl::XeCryptDesKey_entry)
RT_EXPORT(__imp__XeCryptDesEcb, runtime::kernel::xboxkrnl::XeCryptDesEcb_entry)
RT_EXPORT(__imp__XeCryptDesCbc, runtime::kernel::xboxkrnl::XeCryptDesCbc_entry)
RT_EXPORT(__imp__XeCryptHmacShaVerify, runtime::kernel::xboxkrnl::XeCryptHmacShaVerify_entry)
RT_EXPORT(__imp__XeCryptBnQwBeSigVerify, runtime::kernel::xboxkrnl::XeCryptBnQwBeSigVerify_entry)
RT_EXPORT(__imp__XeCryptDesParity, runtime::kernel::xboxkrnl::XeCryptDesParity_entry)
RT_EXPORT(__imp__XeCryptDes3Key, runtime::kernel::xboxkrnl::XeCryptDes3Key_entry)
RT_EXPORT(__imp__XeCryptDes3Ecb, runtime::kernel::xboxkrnl::XeCryptDes3Ecb_entry)
RT_EXPORT(__imp__XeCryptDes3Cbc, runtime::kernel::xboxkrnl::XeCryptDes3Cbc_entry)
RT_EXPORT(__imp__XeCryptAesKey, runtime::kernel::xboxkrnl::XeCryptAesKey_entry)
RT_EXPORT(__imp__XeCryptAesEcb, runtime::kernel::xboxkrnl::XeCryptAesEcb_entry)
RT_EXPORT(__imp__XeCryptAesCbc, runtime::kernel::xboxkrnl::XeCryptAesCbc_entry)
RT_EXPORT(__imp__XeCryptHmacSha, runtime::kernel::xboxkrnl::XeCryptHmacSha_entry)
RT_EXPORT(__imp__XeCryptHmacShaInit, runtime::kernel::xboxkrnl::XeCryptHmacShaInit_entry)
RT_EXPORT(__imp__XeCryptHmacShaUpdate, runtime::kernel::xboxkrnl::XeCryptHmacShaUpdate_entry)
RT_EXPORT(__imp__XeCryptHmacShaFinal, runtime::kernel::xboxkrnl::XeCryptHmacShaFinal_entry)
RT_EXPORT(__imp__XeKeysHmacSha, runtime::kernel::xboxkrnl::XeKeysHmacSha_entry)
RT_EXPORT(__imp__XeKeysAesCbcUsingKey, runtime::kernel::xboxkrnl::XeKeysAesCbcUsingKey_entry)
RT_EXPORT(__imp__XeKeysObscureKey, runtime::kernel::xboxkrnl::XeKeysObscureKey_entry)
RT_EXPORT(__imp__XeKeysHmacShaUsingKey, runtime::kernel::xboxkrnl::XeKeysHmacShaUsingKey_entry)
RT_EXPORT(__imp__XeKeysConsolePrivateKeySign,
           runtime::kernel::xboxkrnl::XeKeysConsolePrivateKeySign_entry)
RT_EXPORT(__imp__XeKeysConsoleSignatureVerification,
           runtime::kernel::xboxkrnl::XeKeysConsoleSignatureVerification_entry)

RT_EXPORT_STUB(__imp__DevAuthShouldAlwaysEnforce);
