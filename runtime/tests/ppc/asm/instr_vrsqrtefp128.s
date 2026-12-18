test_vrsqrtefp128_xenon_estimate:
  # Estimation de Xenon (table de 32 entrées, runtime::ppc::ppc_vrsqrtefp_bits), pas la racine exacte de Xenia.
  #_ REGISTER_IN v3 [3F800000, 40800000, 3E800000, 41800000]
  vrsqrtefp128 v4, v3
  blr
  #_ REGISTER_OUT v3 [3F800000, 40800000, 3E800000, 41800000]
  #_ REGISTER_OUT v4 [3F7FF400, 3EFFF400, 3FFFF400, 3E7FF400]
