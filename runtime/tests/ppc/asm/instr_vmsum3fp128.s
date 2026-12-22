test_vmsum3fp128_1:
  # v3 = [1.0,  1.5,  1.1, 0.0]
  # v4 = [2.0, 3.75, 2.31, 0.0]
  #_ REGISTER_IN v3 [3f800000, 3fc00000, 3f8ccccd, 01020304]
  #_ REGISTER_IN v4 [40000000, 40700000, 4013d70a, 01020304]
  vmsum3fp128 v5, v3, v4
  blr
  #_ REGISTER_OUT v3 [3f800000, 3fc00000, 3f8ccccd, 01020304]
  #_ REGISTER_OUT v4 [40000000, 40700000, 4013d70a, 01020304]
  #_ REGISTER_OUT v5 [4122A7F0, 4122A7F0, 4122A7F0, 4122A7F0]

test_vmsum3fp128_overflow:
  #_ REGISTER_IN v3 [7f7fffff, 7f7fffff, 00000000, 00000000]
  #_ REGISTER_IN v4 [7f7fffff, 7f7fffff, 00000000, 00000000]
  vmsum3fp128 v5, v3, v4
  blr
  #_ REGISTER_OUT v3 [7f7fffff, 7f7fffff, 00000000, 00000000]
  #_ REGISTER_OUT v4 [7f7fffff, 7f7fffff, 00000000, 00000000]
  #_ REGISTER_OUT v5 [7FC00000, 7FC00000, 7FC00000, 7FC00000]

test_vmsum3fp128_unit_vector_1:
  # normalized accelerometer reading: rounding every step gives 3F800001
  #_ REGISTER_IN v3 [3c0c16a1, 3f7f7945, 3d821503, 00000000]
  vmsum3fp128 v5, v3, v3
  blr
  #_ REGISTER_OUT v3 [3c0c16a1, 3f7f7945, 3d821503, 00000000]
  #_ REGISTER_OUT v5 [3F800000, 3F800000, 3F800000, 3F800000]

test_vmsum3fp128_unit_vector_2:
  #_ REGISTER_IN v3 [3bf0354a, 3f7f88b1, 3d753667, 00000000]
  vmsum3fp128 v5, v3, v3
  blr
  #_ REGISTER_OUT v3 [3bf0354a, 3f7f88b1, 3d753667, 00000000]
  #_ REGISTER_OUT v5 [3F800000, 3F800000, 3F800000, 3F800000]
