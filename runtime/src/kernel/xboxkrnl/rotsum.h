// RotSum (XeCryptRotSum / XeCryptRotSumSha), d'après src/excrypt_rotsum.c d'ExCrypt (https://github.com/emoose/ExCrypt).
//
// Copyright (c) 2020, emoose. All rights reserved.
//
// Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following
// conditions are met:
// 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
//    disclaimer in the documentation and/or other materials provided with the distribution.
// 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products
//    derived from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
// INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
// LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
// SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace runtime::kernel::xboxkrnl {

// État en ordre hôte ; sur la console les 4 mots de 64 bits sont gros-boutistes, comme les données d'entrée.
struct RotSum {
  uint64_t q[4] = {};

  void Update(const uint8_t* input, size_t size) {
    for (size_t i = 0; i + 8 <= size; i += 8) {
      uint64_t data = 0;
      for (int b = 0; b < 8; ++b) data = (data << 8) | input[i + b];
      q[1] += data;
      q[3] -= data;
      if (q[1] < data) ++q[0];
      if (q[3] > data) --q[2];
      q[1] = std::rotl(q[1], 29);
      q[3] = std::rotl(q[3], 31);
    }
  }

  void Store(uint8_t out[32]) const {
    for (int w = 0; w < 4; ++w)
      for (int b = 0; b < 8; ++b) out[w * 8 + b] = static_cast<uint8_t>(q[w] >> (56 - 8 * b));
  }
};

}  // namespace runtime::kernel::xboxkrnl
